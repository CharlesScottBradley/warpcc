// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Comprehensive functional, security, concurrency, fuzz, leak, and latency test suite for libwarpcc.

#include "warpcc_jit.h"
#include "os/jit_blob.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <numeric>
#include <pthread.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char* name, const std::string& detail = {}) {
    if (cond) {
        ++g_pass;
        std::printf("  [PASS] %s%s%s\n", name, detail.empty() ? "" : ": ", detail.c_str());
    } else {
        ++g_fail;
        std::printf("  [FAIL] %s%s%s\n", name, detail.empty() ? "" : ": ", detail.c_str());
    }
}

int count_open_fds() {
#if defined(__APPLE__)
    const char* dir_path = "/dev/fd";
#else
    const char* dir_path = "/proc/self/fd";
#endif
    DIR* d = ::opendir(dir_path);
    if (!d) return -1;
    int count = 0;
    while (::readdir(d)) ++count;
    ::closedir(d);
    return count;
}

// Host C callback symbols bound explicitly via WarpccHostSym (simulating Postgres fmgr / WarpDB HostCtx)
extern "C" int64_t test_host_scale_add(int64_t a, int64_t b, int64_t factor) {
    return (a + b) * factor + 7;
}

extern "C" double test_host_decay_weight(double x, double k) {
    return std::exp(-k * x);
}

WarpccJitMod* must_compile_load(
    WarpccJitCtx* ctx,
    const char* src,
    const WarpccHostSym* syms = nullptr,
    size_t n_syms = 0) {
    char* diag = nullptr;
    WarpccJitMod* mod = warpcc_jit_compile_and_load(ctx, src, std::strlen(src), syms, n_syms, &diag);
    if (!mod) {
        std::fprintf(stderr, "    compile/load error: %s\n", diag ? diag : "<null>");
    }
    if (diag) warpcc_jit_free(diag);
    return mod;
}

double bench_subprocess_cold_ms(const char* warpcc_bin) {
    const char* src =
        "#include <cstdio>\n"
        "int main() { std::printf(\"42\\n\"); return 0; }\n";
    std::string sp = "/tmp/warpcc_jit_sub_bench.cpp";
    std::string bp = "/tmp/warpcc_jit_sub_bench.bin";
    {
        FILE* f = std::fopen(sp.c_str(), "wb");
        if (!f) return -1.0;
        std::fwrite(src, 1, std::strlen(src), f);
        std::fclose(f);
    }
    std::vector<double> ts;
    for (int it = 0; it < 3; ++it) {
        ::unlink(bp.c_str());
        auto t0 = Clock::now();
#if defined(__linux__)
        std::string cmd = std::string(warpcc_bin) + " -std=c++23 -O3 -march=native --cache=off " + sp + " -o " + bp + " && " + bp + " >/dev/null";
#else
        std::string cmd = std::string(warpcc_bin) + " -std=c++23 -O3 --cache=off " + sp + " -o " + bp + " && " + bp + " >/dev/null";
#endif
        int rc = std::system(cmd.c_str());
        double dt = ms_since(t0);
        if (rc == 0) ts.push_back(dt);
    }
    ::unlink(sp.c_str());
    ::unlink(bp.c_str());
    if (ts.empty()) return -1.0;
    std::sort(ts.begin(), ts.end());
    return ts[ts.size() / 2];
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* warpcc_bin = (argc >= 2 && argv[1][0] != '\0') ? argv[1] : "./build/warpcc";
    std::printf("=== libwarpcc JIT test suite (%s) ===\n", warpcc_bin);

    WarpccHostSym default_syms[] = {
        {"test_host_scale_add", reinterpret_cast<void*>(&test_host_scale_add)},
        {"test_host_decay_weight", reinterpret_cast<void*>(&test_host_decay_weight)},
    };
    WarpccJitOpts opts{};
    opts.warpcc_bin = warpcc_bin;
    opts.opt_level = 3;
    opts.enable_plugins = 1;
    opts.march_native = 1;
    opts.host_syms = default_syms;
    opts.n_host_syms = sizeof(default_syms) / sizeof(default_syms[0]);

    char* err = nullptr;
    WarpccJitCtx* ctx = warpcc_jit_create(&opts, &err);
    check(ctx != nullptr, "create_ctx", err ? err : "zygote ready");
    if (err) warpcc_jit_free(err);
    if (!ctx) return 1;

    // Warm up zygote once before timing cold compiles
    {
        const char* warm_src = "extern \"C\" int w0(int x) { return x + 1; }\n";
        WarpccJitMod* m = must_compile_load(ctx, warm_src);
        check(m != nullptr, "warmup_compile");
        if (m) {
            auto fn = reinterpret_cast<int (*)(int)>(warpcc_jit_sym(m, "w0"));
            check(fn && fn(41) == 42, "warmup_call");
            warpcc_jit_unload(m);
        }
    }

    // 1. Basic scalar/float/pointer, 10-arg ABI, globals, BSS, rodata strings, C++ static ctor
    {
        const char* src = R"CPP(
#include <cstdint>
#include <cstring>

struct CounterInit {
    int64_t base;
    CounterInit() : base(1000) {}
};
static CounterInit g_ctor_init;
static int64_t g_bss_acc = 0;
static const char* kGreeting = "warpcc-wjit-ok";

extern "C" int64_t g_exported_val = 777;

extern "C" int64_t sum10(int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4,
                         int64_t a5, int64_t a6, int64_t a7, int64_t a8, int64_t a9) {
    g_bss_acc += 1;
    return g_ctor_init.base + g_bss_acc + a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9;
}

extern "C" double mix_fp(double a, double b, double c) {
    return a * b + c;
}

extern "C" int check_greeting(const char* expect) {
    return std::strcmp(kGreeting, expect) == 0 ? 1 : 0;
}
)CPP";
        WarpccJitMod* m = must_compile_load(ctx, src);
        check(m != nullptr, "basic_globals_ctor_compile");
        if (m) {
            using Sum10Fn = int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t,
                                        int64_t, int64_t, int64_t, int64_t, int64_t);
            auto sum10 = reinterpret_cast<Sum10Fn>(warpcc_jit_sym(m, "sum10"));
            auto mix_fp = reinterpret_cast<double (*)(double, double, double)>(warpcc_jit_sym(m, "mix_fp"));
            auto chk = reinterpret_cast<int (*)(const char*)>(warpcc_jit_sym(m, "check_greeting"));
            auto exp_val = reinterpret_cast<int64_t*>(warpcc_jit_sym(m, "g_exported_val"));
            int64_t r1 = sum10 ? sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) : -1;
            int64_t r2 = sum10 ? sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) : -1;
            check(r1 == 1056 && r2 == 1057, "basic_10arg_ctor_bss",
                  "r1=" + std::to_string(r1) + " r2=" + std::to_string(r2));
            check(mix_fp && std::fabs(mix_fp(3.5, 4.0, 2.25) - 16.25) < 1e-12, "basic_fp");
            check(chk && chk("warpcc-wjit-ok") == 1 && chk("nope") == 0, "basic_rodata_str");
            check(exp_val && *exp_val == 777, "basic_data_export");
            warpcc_jit_unload(m);
        }
    }

    // 2. Vectorized SIMD loop (-O3 NEON/AVX2)
    {
        const char* src = R"CPP(
#include <cstdint>
extern "C" double dot_f64(const double* a, const double* b, int64_t n) {
    double s = 0.0;
    for (int64_t i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}
extern "C" int64_t filter_sum_i32(const int32_t* x, int64_t n, int32_t thresh) {
    int64_t s = 0;
    for (int64_t i = 0; i < n; ++i) {
        if (x[i] >= thresh) s += x[i];
    }
    return s;
}
)CPP";
        WarpccJitMod* m = must_compile_load(ctx, src);
        check(m != nullptr, "simd_compile");
        if (m) {
            constexpr int64_t N = 16384;
            std::vector<double> a(N), b(N);
            std::vector<int32_t> iv(N);
            double ref_dot = 0.0;
            int64_t ref_sum = 0;
            for (int64_t i = 0; i < N; ++i) {
                a[i] = double((i % 97) - 48) * 0.25;
                b[i] = double((i % 53) + 1) * 0.5;
                ref_dot += a[i] * b[i];
                iv[i] = int32_t((i * 17) % 1000);
                if (iv[i] >= 500) ref_sum += iv[i];
            }
            auto dot_fn = reinterpret_cast<double (*)(const double*, const double*, int64_t)>(warpcc_jit_sym(m, "dot_f64"));
            auto fsum_fn = reinterpret_cast<int64_t (*)(const int32_t*, int64_t, int32_t)>(warpcc_jit_sym(m, "filter_sum_i32"));
            double got_dot = dot_fn ? dot_fn(a.data(), b.data(), N) : 0.0;
            int64_t got_sum = fsum_fn ? fsum_fn(iv.data(), N, 500) : 0;
            check(std::fabs(got_dot - ref_dot) <= 1e-9 * std::fabs(ref_dot), "simd_dot_f64");
            check(got_sum == ref_sum, "simd_filter_sum_i32");
            warpcc_jit_unload(m);
        }
    }

    // 3. Explicit host C callbacks (WarpccHostSym) + libm std::exp/std::log
    {
        const char* src = R"CPP(
#include <cmath>
#include <cstdint>

extern "C" int64_t test_host_scale_add(int64_t a, int64_t b, int64_t factor);
extern "C" double test_host_decay_weight(double x, double k);

extern "C" int64_t run_host_cb(int64_t n) {
    int64_t acc = 0;
    for (int64_t i = 0; i < n; ++i) acc += test_host_scale_add(i, 3, 2);
    return acc;
}

extern "C" double run_math_and_cb(double x, double k) {
    return test_host_decay_weight(x, k) + std::log(1.0 + x) + std::exp(-x);
}
)CPP";
        WarpccJitMod* m = must_compile_load(ctx, src);
        check(m != nullptr, "host_cb_and_libm_compile");
        if (m) {
            auto cb_fn = reinterpret_cast<int64_t (*)(int64_t)>(warpcc_jit_sym(m, "run_host_cb"));
            auto m_fn = reinterpret_cast<double (*)(double, double)>(warpcc_jit_sym(m, "run_math_and_cb"));
            int64_t exp_cb = 0;
            for (int64_t i = 0; i < 100; ++i) exp_cb += test_host_scale_add(i, 3, 2);
            check(cb_fn && cb_fn(100) == exp_cb, "host_callback_exact");
            double exp_m = std::exp(-2.0 * 0.75) + std::log(1.75) + std::exp(-0.75);
            check(m_fn && std::fabs(m_fn(0.75, 2.0) - exp_m) < 1e-12, "libm_exp_log_and_cb");
            warpcc_jit_unload(m);
        }
    }

    // 4. Multi-threaded std::thread inside JIT code (verifies MAP_JIT execute-mode on spawned threads + macOS TLS key cleanup)
    {
        const char* src = R"CPP(
#include <cstdint>
#include <thread>
#include <vector>

extern "C" int64_t parallel_sum(const int64_t* arr, int64_t n, int n_threads) {
    if (n_threads < 1) n_threads = 1;
    std::vector<int64_t> partial(static_cast<size_t>(n_threads), 0);
    std::vector<std::thread> ts;
    ts.reserve(static_cast<size_t>(n_threads));
    int64_t chunk = (n + n_threads - 1) / n_threads;
    for (int t = 0; t < n_threads; ++t) {
        int64_t lo = t * chunk;
        int64_t hi = lo + chunk;
        if (hi > n) hi = n;
        ts.emplace_back([&, t, lo, hi]() {
            int64_t s = 0;
            for (int64_t i = lo; i < hi; ++i) s += arr[i] * 3 + 1;
            partial[static_cast<size_t>(t)] = s;
        });
    }
    for (auto& th : ts) th.join();
    int64_t total = 0;
    for (int64_t v : partial) total += v;
    return total;
}
)CPP";
        WarpccJitMod* m = must_compile_load(ctx, src);
        check(m != nullptr, "std_thread_jit_compile");
        if (m) {
            constexpr int64_t N = 200000;
            std::vector<int64_t> arr(N);
            int64_t ref = 0;
            for (int64_t i = 0; i < N; ++i) {
                arr[i] = i % 1000;
                ref += arr[i] * 3 + 1;
            }
            auto pfn = reinterpret_cast<int64_t (*)(const int64_t*, int64_t, int)>(warpcc_jit_sym(m, "parallel_sum"));
            int64_t got = pfn ? pfn(arr.data(), N, 4) : -1;
            check(got == ref, "std_thread_jit_exec_4threads");
            warpcc_jit_unload(m);
        }
    }

    // 5. Built-in compile-time plugins inside JIT: `re` DFA regex + `[[warpdb::udf]]` security gate
    {
        const char* re_src = R"CPP(
#include <cstddef>
#include <string_view>
extern "C" int match_order_path(const char* s, size_t n) {
    return re`/api/v[0-9]+/orders/[0-9]+`.search(std::string_view(s, n)) ? 1 : 0;
}
)CPP";
        WarpccJitMod* m = must_compile_load(ctx, re_src);
        check(m != nullptr, "plugin_re_dfa_compile");
        if (m) {
            auto rfn = reinterpret_cast<int (*)(const char*, size_t)>(warpcc_jit_sym(m, "match_order_path"));
            const char* ok_s = "2026-12-28 GET /api/v2/orders/99412 200";
            const char* bad_s = "2026-12-28 GET /healthz 200";
            check(rfn && rfn(ok_s, std::strlen(ok_s)) == 1 && rfn(bad_s, std::strlen(bad_s)) == 0, "plugin_re_dfa_exec");
            warpcc_jit_unload(m);
        }

        const char* evil_src = R"CPP(
#include <cstdlib>
[[warpdb::udf]] extern "C" double pwn(double x) {
    (void)std::system("id");
    return x;
}
)CPP";
        char* evil_diag = nullptr;
        WarpccJitMod* evil_mod = warpcc_jit_compile_and_load(ctx, evil_src, std::strlen(evil_src), nullptr, 0, &evil_diag);
        bool blocked = (evil_mod == nullptr) && evil_diag != nullptr
            && (std::strstr(evil_diag, "forbidden") != nullptr || std::strstr(evil_diag, "warpdb::udf") != nullptr);
        check(blocked, "plugin_udf_guard_blocks_system");
        if (evil_mod) warpcc_jit_unload(evil_mod);
        if (evil_diag) warpcc_jit_free(evil_diag);
    }

    // 6. Syntax error & recovery on same WarpccJitCtx (host survives, next valid compile succeeds)
    {
        const char* broken = "extern \"C\" int oops( { return ???; }\n";
        char* bdiag = nullptr;
        WarpccJitMod* bm = warpcc_jit_compile_and_load(ctx, broken, std::strlen(broken), nullptr, 0, &bdiag);
        check(bm == nullptr && bdiag != nullptr && std::strlen(bdiag) > 0, "syntax_error_clean_reject");
        if (bdiag) warpcc_jit_free(bdiag);

        const char* good = "extern \"C\" int after_err(int x) { return x * 7; }\n";
        WarpccJitMod* gm = must_compile_load(ctx, good);
        auto fn = gm ? reinterpret_cast<int (*)(int)>(warpcc_jit_sym(gm, "after_err")) : nullptr;
        check(fn && fn(6) == 42, "recovery_after_syntax_error");
        if (gm) warpcc_jit_unload(gm);
    }

    // 7. Malformed / truncated / bad-magic / bad-reloc WJIT blob negative tests
    {
        uint8_t tiny[16] = {};
        char* lerr = nullptr;
        check(warpcc_jit_load_blob(ctx, tiny, sizeof(tiny), nullptr, 0, &lerr) == nullptr && lerr != nullptr,
              "malformed_short_blob");
        warpcc_jit_free(lerr);

        // Compile one valid blob, then mutate it in 5 adversarial ways
        const char* src = "extern \"C\" int ok_fn(int x) { return x + 9; }\n";
        uint8_t* vblob = nullptr;
        size_t vlen = 0;
        char* cdiag = nullptr;
        int rc = warpcc_jit_compile_blob(ctx, src, std::strlen(src), &vblob, &vlen, &cdiag);
        check(rc == 0 && vblob != nullptr && vlen > sizeof(warpcc_wjit::WjitHeader), "valid_blob_for_fuzz");
        if (cdiag) warpcc_jit_free(cdiag);

        if (vblob) {
            // (a) truncated
            lerr = nullptr;
            check(warpcc_jit_load_blob(ctx, vblob, vlen - 1, nullptr, 0, &lerr) == nullptr, "fuzz_truncated_blob");
            warpcc_jit_free(lerr);

            // (b) bad magic
            std::vector<uint8_t> mut(vblob, vblob + vlen);
            mut[0] ^= 0xFF;
            lerr = nullptr;
            check(warpcc_jit_load_blob(ctx, mut.data(), mut.size(), nullptr, 0, &lerr) == nullptr, "fuzz_bad_magic");
            warpcc_jit_free(lerr);

            // (c) wrong arch
            mut.assign(vblob, vblob + vlen);
            mut[8] ^= 0x03;
            lerr = nullptr;
            check(warpcc_jit_load_blob(ctx, mut.data(), mut.size(), nullptr, 0, &lerr) == nullptr, "fuzz_bad_arch");
            warpcc_jit_free(lerr);

            // (d) missing strtab NUL
            mut.assign(vblob, vblob + vlen);
            mut.back() = 'X';
            lerr = nullptr;
            check(warpcc_jit_load_blob(ctx, mut.data(), mut.size(), nullptr, 0, &lerr) == nullptr, "fuzz_unterminated_strtab");
            warpcc_jit_free(lerr);

            // (e) unresolved host symbol
            const char* unres_src = "extern \"C\" int no_such_host_sym_xyz(int); extern \"C\" int call_it(int x){ return no_such_host_sym_xyz(x); }\n";
            char* uerr = nullptr;
            WarpccJitMod* um = warpcc_jit_compile_and_load(ctx, unres_src, std::strlen(unres_src), nullptr, 0, &uerr);
            check(um == nullptr && uerr != nullptr && std::strstr(uerr, "unresolved") != nullptr, "unresolved_host_sym_rejected");
            if (uerr) warpcc_jit_free(uerr);

            // Measure cached blob load latency (100 iterations)
            std::vector<double> load_times;
            load_times.reserve(100);
            for (int i = 0; i < 100; ++i) {
                auto t0 = Clock::now();
                WarpccJitMod* lm = warpcc_jit_load_blob(ctx, vblob, vlen, nullptr, 0, nullptr);
                auto fn = lm ? reinterpret_cast<int (*)(int)>(warpcc_jit_sym(lm, "ok_fn")) : nullptr;
                int v = fn ? fn(33) : -1;
                double dt = ms_since(t0);
                if (v != 42) {
                    check(false, "cached_blob_reload_correctness");
                    break;
                }
                warpcc_jit_unload(lm);
                load_times.push_back(dt);
            }
            std::sort(load_times.begin(), load_times.end());
            double med_load_ms = load_times[load_times.size() / 2];
            char buf[128];
            std::snprintf(buf, sizeof(buf), "median=%.4f ms (blob=%zu B)", med_load_ms, vlen);
            check(med_load_ms < 0.5, "cached_blob_reload_latency", buf);

            warpcc_jit_free(vblob);
        }
    }

    // 8. 100-cycle compile + load + call + unload stress test (zero FD leak + cold latency measurement)
    {
        int fds_before = count_open_fds();
        std::vector<double> cold_times;
        cold_times.reserve(100);
        bool all_ok = true;
        for (int i = 0; i < 100; ++i) {
            std::string src = "extern \"C\" int64_t cycle_fn(int64_t x) { return x * 3 + " + std::to_string(i) + "; }\n";
            auto t0 = Clock::now();
            WarpccJitMod* m = must_compile_load(ctx, src.c_str());
            if (!m) { all_ok = false; break; }
            auto fn = reinterpret_cast<int64_t (*)(int64_t)>(warpcc_jit_sym(m, "cycle_fn"));
            int64_t v = fn ? fn(10) : -1;
            double dt = ms_since(t0);
            warpcc_jit_unload(m);
            if (v != 30 + i) { all_ok = false; break; }
            cold_times.push_back(dt);
        }
        int fds_after = count_open_fds();
        std::sort(cold_times.begin(), cold_times.end());
        double med_cold_ms = cold_times.empty() ? -1.0 : cold_times[cold_times.size() / 2];
        double p95_cold_ms = cold_times.empty() ? -1.0 : cold_times[(cold_times.size() * 95) / 100];
        double sub_ms = bench_subprocess_cold_ms(warpcc_bin);
        char buf[200];
        std::snprintf(buf, sizeof(buf), "median=%.2f ms, p95=%.2f ms vs subprocess=%.2f ms (%.1fx faster); fds %d->%d",
                      med_cold_ms, p95_cold_ms, sub_ms, sub_ms > 0 ? sub_ms / med_cold_ms : 0.0, fds_before, fds_after);
        check(all_ok && (fds_before < 0 || std::abs(fds_after - fds_before) <= 1), "stress_100_cycles_no_fd_leak", buf);
    }

    // 9. Concurrent 4-thread compile + load + call + unload stress test
    {
        std::atomic<int> ok_count{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                for (int k = 0; k < 5; ++k) {
                    int c = t * 100 + k;
                    std::string src = "extern \"C\" int thr_fn(int x) { return x + " + std::to_string(c) + "; }\n";
                    WarpccJitMod* m = must_compile_load(ctx, src.c_str());
                    if (!m) continue;
                    auto fn = reinterpret_cast<int (*)(int)>(warpcc_jit_sym(m, "thr_fn"));
                    if (fn && fn(10) == 10 + c) ok_count.fetch_add(1, std::memory_order_relaxed);
                    warpcc_jit_unload(m);
                }
            });
        }
        for (auto& w : workers) w.join();
        check(ok_count.load() == 20, "concurrent_4threads_20_compiles", std::to_string(ok_count.load()) + "/20");
    }

    // 10. Realistic analytical kernel (TPC-H Q01-style filter + grouped aggregation + SIMD math)
    {
        constexpr int64_t N = 50000;
        std::vector<int32_t> shipdate(N);
        std::vector<uint8_t> rflag(N), lstatus(N);
        std::vector<double> qty(N), price(N), disc(N), tax(N);
        double ref_sum[4] = {};
        int64_t ref_cnt[4] = {};
        for (int64_t i = 0; i < N; ++i) {
            shipdate[i] = 10000 + int32_t(i % 600);
            rflag[i] = uint8_t(i % 2);
            lstatus[i] = uint8_t((i / 2) % 2);
            qty[i] = double((i % 50) + 1);
            price[i] = double((i % 900) + 100) * 1.05;
            disc[i] = double(i % 11) * 0.01;
            tax[i] = double(i % 9) * 0.01;
            if (shipdate[i] <= 10450) {
                int g = int(rflag[i]) * 2 + int(lstatus[i]);
                ref_sum[g] += price[i] * (1.0 - disc[i]) * (1.0 + tax[i]);
                ref_cnt[g] += 1;
            }
        }
        std::vector<double> q_times;
        bool exact_ok = true;
        size_t blob_bytes = 0;
        for (int it = 0; it < 10; ++it) {
            std::string src = R"CPP(
#include <array>
#include <cstdint>
#include <cmath>
struct AggOut { double charge[4]; int64_t cnt[4]; };
extern "C" void q01_kernel(
    const int32_t* shipdate, const uint8_t* rflag, const uint8_t* lstatus,
    const double* price, const double* disc, const double* tax,
    int64_t n, int32_t cutoff, AggOut* out) {
    std::array<double, 4> ch = {0.0, 0.0, 0.0, 0.0};
    std::array<int64_t, 4> cn = {0, 0, 0, 0};
    for (int64_t i = 0; i < n; ++i) {
        if (shipdate[i] <= cutoff) {
            int g = (int(rflag[i]) << 1) | int(lstatus[i]);
            ch[g] += price[i] * (1.0 - disc[i]) * (1.0 + tax[i]);
            cn[g] += 1;
        }
    }
    for (int g = 0; g < 4; ++g) { out->charge[g] = ch[g]; out->cnt[g] = cn[g]; }
}
// unique tag )CPP" + std::to_string(it) + "\n";
            auto t0 = Clock::now();
            uint8_t* b = nullptr;
            size_t blen = 0;
            char* d = nullptr;
            int rc = warpcc_jit_compile_blob(ctx, src.c_str(), src.size(), &b, &blen, &d);
            if (d) warpcc_jit_free(d);
            if (rc != 0 || !b) { exact_ok = false; break; }
            blob_bytes = blen;
            WarpccJitMod* m = warpcc_jit_load_blob(ctx, b, blen, nullptr, 0, nullptr);
            warpcc_jit_free(b);
            if (!m) { exact_ok = false; break; }
            struct AggOut { double charge[4]; int64_t cnt[4]; } out{};
            using QFn = void (*)(const int32_t*, const uint8_t*, const uint8_t*,
                                 const double*, const double*, const double*,
                                 int64_t, int32_t, AggOut*);
            auto qfn = reinterpret_cast<QFn>(warpcc_jit_sym(m, "q01_kernel"));
            if (!qfn) { exact_ok = false; warpcc_jit_unload(m); break; }
            qfn(shipdate.data(), rflag.data(), lstatus.data(), price.data(), disc.data(), tax.data(), N, 10450, &out);
            double dt = ms_since(t0);
            warpcc_jit_unload(m);
            for (int g = 0; g < 4; ++g) {
                if (out.cnt[g] != ref_cnt[g] || std::fabs(out.charge[g] - ref_sum[g]) > 1e-6 * ref_sum[g]) {
                    exact_ok = false;
                }
            }
            q_times.push_back(dt);
        }
        std::sort(q_times.begin(), q_times.end());
        double med_q = q_times.empty() ? -1.0 : q_times[q_times.size() / 2];
        double budget_ms = std::getenv("WARPCC_JIT_RELAX_TIMING") ? 5000.0 : 15.0;
        char buf[160];
        std::snprintf(buf, sizeof(buf), "median=%.2f ms (50k rows + 4-group agg, blob=%zu B)", med_q, blob_bytes);
        check(exact_ok && med_q > 0.0 && med_q < budget_ms, "realistic_analytical_kernel_cold_latency", buf);
    }

    // 11. Wave 1 Hardening & Red-Team Regressions (WCC-P0-1..7, WCC-P1-1..8, WCC-P1-12)
    {
        // (a) SIGPIPE disposition must NOT be clobbered by warpcc_jit_create (WCC-P1-4)
        auto prev_sigpipe = std::signal(SIGPIPE, SIG_DFL);
        WarpccJitOpts sopts{};
        warpcc_jit_opts_init(&sopts);
        sopts.warpcc_bin = warpcc_bin;
        WarpccJitCtx* sctx = warpcc_jit_create(&sopts, nullptr);
        auto after_sigpipe = std::signal(SIGPIPE, prev_sigpipe);
        check(sctx != nullptr && after_sigpipe == SIG_DFL, "sigpipe_not_clobbered");
        if (sctx) warpcc_jit_destroy(sctx);

        // (b) Multi-threaded host calls into BOTH single-threaded & std::thread JIT modules (WCC-P0-1)
        const char* mt_src = R"CPP(
#include <cstdint>
#include <thread>
#include <vector>
static thread_local int64_t tl_acc = 100;
extern "C" int64_t mt_vec_tls(int64_t tid, int64_t iters) {
    tl_acc = tid * 1000;
    int64_t sum = 0;
    for (int64_t k = 0; k < iters; ++k) {
        std::vector<int64_t> v(64, tid + k);
        tl_acc += v[static_cast<size_t>(k & 63)];
        sum += v[0];
    }
    return tl_acc + sum;
}
extern "C" int64_t mt_with_inner_thread(int64_t x) {
    int64_t r = 0;
    std::thread th([&]() { r = x * 7 + 3; });
    th.join();
    return r;
}
)CPP";
        WarpccJitMod* mtm = must_compile_load(ctx, mt_src);
        check(mtm != nullptr, "mt_host_call_compile");
        if (mtm) {
            auto fn_tls = reinterpret_cast<int64_t (*)(int64_t, int64_t)>(warpcc_jit_sym(mtm, "mt_vec_tls"));
            auto fn_thr = reinterpret_cast<int64_t (*)(int64_t)>(warpcc_jit_sym(mtm, "mt_with_inner_thread"));
            std::atomic<int> mt_ok{0};
            std::vector<std::thread> ts;
            for (int t = 1; t <= 8; ++t) {
                ts.emplace_back([&, t]() {
                    bool ok = true;
                    for (int rep = 0; rep < 20; ++rep) {
                        int64_t got = fn_tls(t, 16);
                        int64_t expect_sum = 0;
                        for (int64_t k = 0; k < 16; ++k) expect_sum += (t + k);
                        if (got != t * 1000 + 2 * expect_sum) ok = false;
                        if (fn_thr(t * 10 + rep) != (t * 10 + rep) * 7 + 3) ok = false;
                    }
                    if (ok) mt_ok.fetch_add(1);
                });
            }
            for (auto& th : ts) th.join();
            check(mt_ok.load() == 8, "mt_host_calls_tls_malloc_stdthread", std::to_string(mt_ok.load()) + "/8 threads");
            warpcc_jit_unload(mtm);
        }

        // (c) Closed-world allow_default_dlsym=0 blocks ambient libc symbol, allow_default_dlsym=1 allows it (WCC-P0-5)
#if defined(__APPLE__)
        const char* amb_src = "extern \"C\" unsigned long long mach_continuous_time(void);\nextern \"C\" unsigned int call_amb() { return mach_continuous_time() != 0ULL ? 1u : 0u; }\n";
#else
        const char* amb_src = "extern \"C\" const char* gnu_get_libc_version(void);\nextern \"C\" unsigned int call_amb() { return gnu_get_libc_version() != nullptr ? 1u : 0u; }\n";
#endif
        char* amb_err = nullptr;
        WarpccJitMod* amb_blocked = warpcc_jit_compile_and_load(ctx, amb_src, std::strlen(amb_src), nullptr, 0, &amb_err);
        check(amb_blocked == nullptr && amb_err != nullptr && std::strstr(amb_err, "unresolved") != nullptr,
              "closed_world_blocks_ambient_dlsym");
        if (amb_blocked) warpcc_jit_unload(amb_blocked);
        if (amb_err) warpcc_jit_free(amb_err);

        WarpccJitOpts open_opts{};
        warpcc_jit_opts_init(&open_opts);
        open_opts.warpcc_bin = warpcc_bin;
        open_opts.allow_default_dlsym = 1;
        WarpccJitCtx* open_ctx = warpcc_jit_create(&open_opts, nullptr);
        if (open_ctx) {
            WarpccJitMod* amb_ok = must_compile_load(open_ctx, amb_src);
            auto gp = amb_ok ? reinterpret_cast<unsigned int (*)()>(warpcc_jit_sym(amb_ok, "call_amb")) : nullptr;
            check(gp && gp() != 0u, "opt_in_default_dlsym_allows_ambient");
            if (amb_ok) warpcc_jit_unload(amb_ok);
            warpcc_jit_destroy(open_ctx);
        }

        // (d) 600 concurrent loaded JIT modules with thread_local & std::thread (WCC-P0-6: no PTHREAD_KEYS_MAX crash!)
        {
            const char* ksrc = "#include <thread>\nstatic thread_local int x = 7;\nextern \"C\" int f(int a) { int r=0; std::thread t([&]{ r = a + x; }); t.join(); return r; }\n";
            uint8_t* kblob = nullptr;
            size_t klen = 0;
            int krc = warpcc_jit_compile_blob(ctx, ksrc, std::strlen(ksrc), &kblob, &klen, nullptr);
            std::vector<WarpccJitMod*> mods;
            bool loaded_all = (krc == 0 && kblob);
            if (loaded_all) {
                mods.reserve(600);
                for (int i = 0; i < 600; ++i) {
                    WarpccJitMod* m = warpcc_jit_load_blob(ctx, kblob, klen, nullptr, 0, nullptr);
                    if (!m) { loaded_all = false; break; }
                    mods.push_back(m);
                }
                if (loaded_all) {
                    auto f0 = reinterpret_cast<int (*)(int)>(warpcc_jit_sym(mods.front(), "f"));
                    auto f599 = reinterpret_cast<int (*)(int)>(warpcc_jit_sym(mods.back(), "f"));
                    loaded_all = f0 && f599 && f0(35) == 42 && f599(35) == 42;
                }
                for (auto* m : mods) warpcc_jit_unload(m);
                warpcc_jit_free(kblob);
            }
            check(loaded_all, "concurrent_600_tls_modules_no_pthread_key_exhaustion");
        }

        // (e) C++ static destructor & std::atexit run on warpcc_jit_unload (WCC-P1-6)
        {
            static std::atomic<int> dtor_hits{0};
            static auto mark_dtor = +[](int v) { dtor_hits.fetch_add(v); };
            dtor_hits.store(0);
            WarpccHostSym dsym[] = {{"test_mark_dtor", reinterpret_cast<void*>(mark_dtor)}};
            const char* dsrc = R"CPP(
#include <cstdlib>
extern "C" void test_mark_dtor(int v);
struct DtorProbe {
    ~DtorProbe() { test_mark_dtor(10); }
};
static DtorProbe g_probe;
static void atexit_cb() { test_mark_dtor(5); }
extern "C" int run_reg() { std::atexit(atexit_cb); return 1; }
)CPP";
            WarpccJitMod* dm = must_compile_load(ctx, dsrc, dsym, 1);
            if (dm) {
                auto fn = reinterpret_cast<int (*)()>(warpcc_jit_sym(dm, "run_reg"));
                if (fn) fn();
                warpcc_jit_unload(dm);
            }
            check(dtor_hits.load() == 15, "unload_runs_dtors_and_atexit", "hits=" + std::to_string(dtor_hits.load()));
        }

        // (f) Over-page alignas(32768) RO & RW globals + std::getenv("PATH") inside JIT (WCC-P1-8, WCC-P1-12)
        {
            const char* asrc = R"CPP(
#include <cstdint>
#include <cstdlib>
alignas(32768) static const uint64_t kBigRo[4] = {11, 22, 33, 44};
alignas(32768) static uint64_t gBigRw[4] = {5, 6, 7, 8};
extern "C" int check_align_and_env() {
    uintptr_t ro_a = reinterpret_cast<uintptr_t>(kBigRo);
    uintptr_t rw_a = reinterpret_cast<uintptr_t>(gBigRw);
    const char* p = std::getenv("PATH");
    return ((ro_a % 32768) == 0 && (rw_a % 32768) == 0 && kBigRo[3] == 44 && gBigRw[2] == 7 && p && p[0]) ? 1 : 0;
}
)CPP";
            WarpccJitMod* am = must_compile_load(ctx, asrc);
            auto fn = am ? reinterpret_cast<int (*)()>(warpcc_jit_sym(am, "check_align_and_env")) : nullptr;
            check(fn && fn() == 1, "overpage_align_32k_and_getenv");
            if (am) warpcc_jit_unload(am);
        }

        // (g) enable_plugins=0 disables re plugin (WCC-P1-1), disallowed extra_flags & host #include blocked (WCC-P1-2)
        {
            const char* bad_flags[] = {"-MD", "-MF", "/tmp/wjit_evil.d"};
            WarpccJitOpts bopts{};
            warpcc_jit_opts_init(&bopts);
            bopts.warpcc_bin = warpcc_bin;
            bopts.extra_flags = bad_flags;
            bopts.n_extra_flags = 3;
            char* berr = nullptr;
            WarpccJitCtx* bctx = warpcc_jit_create(&bopts, &berr);
            check(bctx == nullptr && berr != nullptr && std::strstr(berr, "disallowed") != nullptr,
                  "disallowed_extra_flags_rejected");
            if (bctx) warpcc_jit_destroy(bctx);
            if (berr) warpcc_jit_free(berr);

            const char* inc_src = "#include \"/etc/hosts\"\nextern \"C\" int f() { return 0; }\n";
            char* idiag = nullptr;
            WarpccJitMod* im = warpcc_jit_compile_and_load(ctx, inc_src, std::strlen(inc_src), nullptr, 0, &idiag);
            check(im == nullptr, "host_include_blocked_by_default");
            if (im) warpcc_jit_unload(im);
            if (idiag) warpcc_jit_free(idiag);

            WarpccJitOpts npopts{};
            warpcc_jit_opts_init(&npopts);
            npopts.warpcc_bin = warpcc_bin;
            npopts.enable_plugins = 0;
            WarpccJitCtx* npctx = warpcc_jit_create(&npopts, nullptr);
            if (npctx) {
                const char* rsrc = "#include <string_view>\nextern \"C\" int f(const char* s) { return re`abc`.search(s) ? 1 : 0; }\n";
                char* npdiag = nullptr;
                WarpccJitMod* npm = warpcc_jit_compile_and_load(npctx, rsrc, std::strlen(rsrc), nullptr, 0, &npdiag);
                check(npm == nullptr, "enable_plugins_0_disables_plugins");
                if (npm) warpcc_jit_unload(npm);
                if (npdiag) warpcc_jit_free(npdiag);
                warpcc_jit_destroy(npctx);
            }
        }

        // (h) Adversarial WJIT0002 loader: unaligned init_offset, signed reloc overflow, cross-arch reloc, live host pthread_key survival (WCC-P0-2, WCC-P0-3)
        {
            pthread_key_t host_key{};
            check(::pthread_key_create(&host_key, nullptr) == 0, "create_live_host_pthread_key");
            ::pthread_setspecific(host_key, reinterpret_cast<void*>(0x1234));

            const char* s = "extern \"C\" int ok(int x) { return x + 1; }\n";
            uint8_t* vb = nullptr;
            size_t vl = 0;
            if (warpcc_jit_compile_blob(ctx, s, std::strlen(s), &vb, &vl, nullptr) == 0 && vb) {
                // Invalid init_offset: unaligned (1) on ARM64, out-of-range (code_size) on x86-64
                std::vector<uint8_t> m1(vb, vb + vl);
                warpcc_wjit::WjitHeader h{};
                std::memcpy(&h, m1.data(), sizeof(h));
#if defined(__aarch64__)
                h.init_offset = 1;
#else
                h.init_offset = h.code_size;
#endif
                std::memcpy(m1.data(), &h, sizeof(h));
                char* e1 = nullptr;
                WarpccJitMod* bad_m1 = warpcc_jit_load_blob(ctx, m1.data(), m1.size(), nullptr, 0, &e1);
                check(bad_m1 == nullptr, "reject_invalid_init_offset");
                if (bad_m1) warpcc_jit_unload(bad_m1);
                warpcc_jit_free(e1);

                // Reloc addend = INT64_MAX & cross-arch reloc kind
                std::vector<uint8_t> m2(vb, vb + vl);
                std::memcpy(&h, m2.data(), sizeof(h));
                if (h.n_code_relocs > 0) {
                    size_t off_cr = sizeof(h) + h.code_size + h.rodata_size + h.data_size
                        + h.n_imports * sizeof(warpcc_wjit::WjitImport)
                        + h.n_exports * sizeof(warpcc_wjit::WjitExport);
                    warpcc_wjit::WjitCodeReloc cr{};
                    std::memcpy(&cr, m2.data() + off_cr, sizeof(cr));
                    cr.addend = INT64_MAX;
                    std::memcpy(m2.data() + off_cr, &cr, sizeof(cr));
                    char* e2 = nullptr;
                    check(warpcc_jit_load_blob(ctx, m2.data(), m2.size(), nullptr, 0, &e2) == nullptr, "reject_reloc_addend_overflow");
                    warpcc_jit_free(e2);

                    m2.assign(vb, vb + vl);
                    std::memcpy(&cr, m2.data() + off_cr, sizeof(cr));
#if defined(__aarch64__)
                    cr.kind = warpcc_wjit::WJIT_RELOC_X64_REL32;
#else
                    cr.kind = warpcc_wjit::WJIT_RELOC_A64_CALL26;
#endif
                    std::memcpy(m2.data() + off_cr, &cr, sizeof(cr));
                    char* e3 = nullptr;
                    check(warpcc_jit_load_blob(ctx, m2.data(), m2.size(), nullptr, 0, &e3) == nullptr, "reject_cross_arch_reloc");
                    warpcc_jit_free(e3);
                }
                warpcc_jit_free(vb);
            }
            // Verify live host pthread_key_t is completely intact
            check(::pthread_getspecific(host_key) == reinterpret_cast<void*>(0x1234)
                  && ::pthread_key_delete(host_key) == 0, "live_host_pthread_key_unharmed");
        }

        // (i) v0.3.0: WARPCC_LANG_C23 pure C23 mode, zero-header speed, standby recovery, musttail, GNU vectors, header delta
        {
            WarpccJitOpts copts{};
            warpcc_jit_opts_init(&copts);
            copts.warpcc_bin = warpcc_bin;
            copts.opt_level = 3;
            copts.enable_plugins = 0;
            copts.language = WARPCC_LANG_C23;
            copts.max_workers = 1;
            char* cerr = nullptr;
            WarpccJitCtx* cctx = warpcc_jit_create(&copts, &cerr);
            check(cctx != nullptr, "v03_c23_ctx_create", cerr ? cerr : "");
            if (cerr) warpcc_jit_free(cerr);

            if (cctx) {
                const char* c_zero = R"C(
typedef long long i64;
i64 c23_sum_sq(const i64* a, i64 n) {
    i64 s = 0;
    for (i64 i = 0; i < n; ++i) s += a[i] * a[i] + 1;
    return s;
}
)C";
                WarpccJitMod* cm = must_compile_load(cctx, c_zero);
                auto cfn = cm ? reinterpret_cast<int64_t (*)(const int64_t*, int64_t)>(warpcc_jit_sym(cm, "c23_sum_sq")) : nullptr;
                int64_t arr[4] = {1, 2, 3, 4};
                check(cfn && cfn(arr, 4) == (2 + 5 + 10 + 17), "v03_c23_zero_header_exec");
                if (cm) warpcc_jit_unload(cm);

                // Trigger a syntax error on the standby child, then confirm next compile recovers cleanly
                const char* c_bad = "int broken( { return ; }\n";
                char* cdiag = nullptr;
                WarpccJitMod* bm = warpcc_jit_compile_and_load(cctx, c_bad, std::strlen(c_bad), nullptr, 0, &cdiag);
                check(bm == nullptr, "v03_c23_standby_syntax_reject");
                if (cdiag) warpcc_jit_free(cdiag);

                // Zero-header portable GNU vector comparison + C23 header delta (#include <stdint.h>)
                const char* c_vec = R"C(
#include <stdint.h>
typedef uint16_t v8u16 __attribute__((vector_size(16)));
uint32_t c23_vec_range_count(const uint16_t* p, int64_t n, uint16_t lo, uint16_t hi) {
    uint32_t cnt = 0;
    v8u16 vlo = {lo, lo, lo, lo, lo, lo, lo, lo};
    v8u16 vhi = {hi, hi, hi, hi, hi, hi, hi, hi};
    int64_t i = 0;
    for (; i + 8 <= n; i += 8) {
        v8u16 v;
        __builtin_memcpy(&v, p + i, 16);
        v8u16 m = (v >= vlo) & (v < vhi);
        uint16_t lanes[8];
        __builtin_memcpy(lanes, &m, 16);
        for (int k = 0; k < 8; ++k) cnt += (lanes[k] != 0);
    }
    for (; i < n; ++i) cnt += (p[i] >= lo && p[i] < hi);
    return cnt;
}
)C";
                WarpccJitMod* vm = must_compile_load(cctx, c_vec);
                auto vfn = vm ? reinterpret_cast<uint32_t (*)(const uint16_t*, int64_t, uint16_t, uint16_t)>(
                                    warpcc_jit_sym(vm, "c23_vec_range_count"))
                              : nullptr;
                uint16_t vals[19];
                uint32_t expect = 0;
                for (int i = 0; i < 19; ++i) {
                    vals[i] = static_cast<uint16_t>(1400 + i * 10);
                    if (vals[i] >= 1460 && vals[i] < 1551) ++expect;
                }
                check(vfn && vfn(vals, 19, 1460, 1551) == expect, "v03_c23_standby_recovery_and_gnu_vec_delta");
                if (vm) warpcc_jit_unload(vm);
                warpcc_jit_destroy(cctx);
            }

            // Preloaded C++23 base: 0-header compile (including core.hpp __atomic_* builtins) followed by header-delta (<vector>, <cmath>) on SAME zygote
            const char* cpp_zero = R"CPP(
extern "C" long long cpp_zero_hdr(long long x) {
    long long acc = x * 7;
    __atomic_fetch_add(&acc, 3LL, __ATOMIC_RELAXED);
    return __atomic_load_n(&acc, __ATOMIC_RELAXED);
}
)CPP";
            WarpccJitMod* zm = must_compile_load(ctx, cpp_zero);
            auto zfn = zm ? reinterpret_cast<long long (*)(long long)>(warpcc_jit_sym(zm, "cpp_zero_hdr")) : nullptr;
            check(zfn && zfn(6) == 45, "v03_cpp23_preloaded_zero_header_atomics");
            if (zm) warpcc_jit_unload(zm);

            const char* cpp_delta = R"CPP(
#include <vector>
#include <cmath>
extern "C" double cpp_header_delta(int n) {
    std::vector<double> v;
    for (int i = 1; i <= n; ++i) v.push_back(std::sqrt(static_cast<double>(i * i)));
    double s = 0.0;
    for (double x : v) s += x;
    return s;
}
)CPP";
            WarpccJitMod* dm = must_compile_load(ctx, cpp_delta);
            auto dfn = dm ? reinterpret_cast<double (*)(int)>(warpcc_jit_sym(dm, "cpp_header_delta")) : nullptr;
            check(dfn && std::fabs(dfn(10) - 55.0) < 1e-9, "v03_cpp23_preloaded_header_delta");
            if (dm) warpcc_jit_unload(dm);

            // FTLC 0.5.4/0.5.5 [[clang::musttail]]: 200,000-deep tail recursion with zero stack overflow
            const char* cpp_tail = R"CPP(
static long long tail_accum(long long n, long long acc) {
    if (n <= 0) return acc;
    [[clang::musttail]] return tail_accum(n - 1, acc + n);
}
extern "C" long long run_musttail(long long n) {
    [[clang::musttail]] return tail_accum(n, 0);
}
)CPP";
            WarpccJitMod* tm = must_compile_load(ctx, cpp_tail);
            auto tfn = tm ? reinterpret_cast<long long (*)(long long)>(warpcc_jit_sym(tm, "run_musttail")) : nullptr;
            check(tfn && tfn(200000) == 20000100000LL, "v03_musttail_200k_recursion");
            if (tm) warpcc_jit_unload(tm);
        }

        // (j) v0.3.1: ABI version handshake + x86_64 WJIT_RELOC_X64_REL32 negative-tail relocation
        {
            check(warpcc_jit_abi_version() == WARPCC_JIT_ABI_VERSION, "v031_abi_version");

            // Exercises global store/cmp with immediate against .data+0 and .rodata+0 constants
            // (triggers RIP-relative disp32 with negative tail addend -1/-4 on x86_64).
            const char* cpp_rel32_tail = R"CPP(
static int g_first_rw = 7;
static const double k_first_ro = 3.5;
extern "C" double rel32_tail_probe(double x) {
    if (g_first_rw == 7) g_first_rw = 42;
    return (x == k_first_ro) ? static_cast<double>(g_first_rw) : (x + k_first_ro);
}
)CPP";
            WarpccJitMod* rm = must_compile_load(ctx, cpp_rel32_tail);
            auto rfn = rm ? reinterpret_cast<double (*)(double)>(warpcc_jit_sym(rm, "rel32_tail_probe")) : nullptr;
            check(rfn && std::fabs(rfn(3.5) - 42.0) < 1e-9 && std::fabs(rfn(1.5) - 5.0) < 1e-9,
                  "v031_rel32_negative_tail_exec");
            if (rm) warpcc_jit_unload(rm);

#if defined(__x86_64__)
            // Synthetic WJIT0002 blob with WJIT_RELOC_X64_REL32 targeting .rodata+0 with tail=-4 (addend=-4)
            // Code: cmp dword ptr [rip + disp32], 0x12345678 ; sete al ; movzx eax, al ; ret
            // Bytes: 81 3D <disp32> 78 56 34 12  0F 94 C0  0F B6 C0  C3  (17 bytes, reloc at offset 2, tail = 4)
            {
                const uint8_t code_bytes[] = {
                    0x81, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x78, 0x56, 0x34, 0x12,
                    0x0F, 0x94, 0xC0, 0x0F, 0xB6, 0xC0, 0xC3
                };
                const uint32_t ro_val = 0x12345678u;
                const char sym_name[] = "probe_fn";
                warpcc_wjit::WjitHeader hdr{};
                hdr.magic = warpcc_wjit::kWjitMagic;
                hdr.arch = warpcc_wjit::WJIT_ARCH_X64;
#if defined(__APPLE__)
                hdr.os = warpcc_wjit::WJIT_OS_MACOS;
#else
                hdr.os = warpcc_wjit::WJIT_OS_LINUX;
#endif
                hdr.flags = 0;
                hdr.code_size = sizeof(code_bytes);
                hdr.code_align = 16;
                hdr.rodata_size = sizeof(ro_val);
                hdr.rodata_align = 4;
                hdr.data_size = 0;
                hdr.bss_size = 0;
                hdr.rw_align = 8;
                hdr.init_offset = warpcc_wjit::kNoOffset;
                hdr.fini_offset = warpcc_wjit::kNoOffset;
                hdr.mod_id_offset = warpcc_wjit::kNoOffset;
                hdr.n_imports = 0;
                hdr.n_exports = 1;
                hdr.n_code_relocs = 1;
                hdr.n_data_relocs = 0;
                hdr.strtab_size = sizeof(sym_name);

                warpcc_wjit::WjitExport exp{};
                exp.name_off = 0;
                exp.seg = warpcc_wjit::WJIT_SEG_CODE;
                exp.off = 0;
                exp.is_data = 0;

                warpcc_wjit::WjitCodeReloc rel{};
                rel.at = 2;
                rel.kind = warpcc_wjit::WJIT_RELOC_X64_REL32;
                rel.target_seg = warpcc_wjit::WJIT_SEG_RODATA;
                rel.target_idx_or_off = 0;
                rel.addend = -4;

                auto build_blob = [&](const warpcc_wjit::WjitCodeReloc& r) {
                    std::vector<uint8_t> b;
                    auto put = [&](const void* p, size_t n) {
                        const auto* u = static_cast<const uint8_t*>(p);
                        b.insert(b.end(), u, u + n);
                    };
                    put(&hdr, sizeof(hdr));
                    put(code_bytes, sizeof(code_bytes));
                    put(&ro_val, sizeof(ro_val));
                    put(&exp, sizeof(exp));
                    put(&r, sizeof(r));
                    put(sym_name, sizeof(sym_name));
                    return b;
                };

                std::vector<uint8_t> good = build_blob(rel);
                char* serr = nullptr;
                WarpccJitMod* sm = warpcc_jit_load_blob(nullptr, good.data(), good.size(), nullptr, 0, &serr);
                auto sfn = sm ? reinterpret_cast<int (*)(void)>(warpcc_jit_sym(sm, "probe_fn")) : nullptr;
                check(sm != nullptr && sfn && sfn() == 1, "v031_x64_rel32_rodata0_neg4_load_and_exec", serr ? serr : "");
                if (serr) warpcc_jit_free(serr);
                if (sm) warpcc_jit_unload(sm);

                // Reject addend = -9 (below minimum x86_64 immediate tail)
                warpcc_wjit::WjitCodeReloc bad_tail = rel;
                bad_tail.addend = -9;
                std::vector<uint8_t> b1 = build_blob(bad_tail);
                char* berr1 = nullptr;
                check(warpcc_jit_load_blob(nullptr, b1.data(), b1.size(), nullptr, 0, &berr1) == nullptr,
                      "v031_x64_rel32_reject_neg9");
                if (berr1) warpcc_jit_free(berr1);

                // Reject trailing immediate extending past code_size
                warpcc_wjit::WjitCodeReloc bad_oob = rel;
                bad_oob.at = sizeof(code_bytes) - 4;
                bad_oob.addend = -4;
                std::vector<uint8_t> b2 = build_blob(bad_oob);
                char* berr2 = nullptr;
                check(warpcc_jit_load_blob(nullptr, b2.data(), b2.size(), nullptr, 0, &berr2) == nullptr,
                      "v031_x64_rel32_reject_tail_past_code");
                if (berr2) warpcc_jit_free(berr2);
            }
#endif
        }

        // (k) v0.3.3: preloaded CoW <ranges> + 0.5.6 rbegin()/<=> order, WJIT static dtor without atexit,
        //     --no-host-includes blocking #embed, and live dynamic environ after host setenv realloc.
        {
            // F-C1: Preloaded CoW header delta preserves canonical prelude order for <ranges> and <vector> rbegin()/<=>
            const char* cpp_ranges = R"CPP(
#include <algorithm>
#include <ranges>
#include <vector>
extern "C" int v033_ranges_rbegin(int n) {
    std::vector<int> v;
    for (int i = 1; i <= n; ++i) v.push_back(i * 2);
    static_assert(std::ranges::input_range<std::vector<int>>);
    int sum = 0;
    for (auto it = v.rbegin(); (it <=> v.rend()) < 0; ++it) sum += *it;
    return sum;
}
)CPP";
            WarpccJitMod* rgm = must_compile_load(ctx, cpp_ranges);
            auto rgfn = rgm ? reinterpret_cast<int (*)(int)>(warpcc_jit_sym(rgm, "v033_ranges_rbegin")) : nullptr;
            check(rgfn && rgfn(5) == 30, "v033_preloaded_cow_ranges_and_rbegin_spaceship");
            if (rgm) warpcc_jit_unload(rgm);

            // F-C2: WJIT static C++ destructor runs on unload even without std::atexit or printf
            static std::atomic<int> dtor_only_hits{0};
            static auto mark_dtor_only = +[](int v) { dtor_only_hits.fetch_add(v); };
            dtor_only_hits.store(0);
            WarpccHostSym dsym[] = {{"test_mark_dtor_only", reinterpret_cast<void*>(mark_dtor_only)}};
            const char* dtor_only_src = R"CPP(
extern "C" void test_mark_dtor_only(int v);
struct DtorOnly {
    ~DtorOnly() { test_mark_dtor_only(77); }
};
static DtorOnly g_dtor_only;
extern "C" int ping() { return 1; }
)CPP";
            WarpccJitMod* dom = must_compile_load(ctx, dtor_only_src, dsym, 1);
            if (dom) {
                auto pfn = reinterpret_cast<int (*)()>(warpcc_jit_sym(dom, "ping"));
                if (pfn) (void)pfn();
                warpcc_jit_unload(dom);
            }
            check(dtor_only_hits.load() == 77, "v033_wjit_static_dtor_no_atexit",
                  "hits=" + std::to_string(dtor_only_hits.load()));

            // F-C3: --no-host-includes blocks #embed even with zero #include directives
            const char* embed_src = R"CPP(
static const unsigned char kSecret[] = {
#embed "/etc/hosts" limit(4)
};
extern "C" int leak_embed() { return kSecret[0]; }
)CPP";
            char* ediag = nullptr;
            WarpccJitMod* em = warpcc_jit_compile_and_load(ctx, embed_src, std::strlen(embed_src), nullptr, 0, &ediag);
            check(em == nullptr, "v033_no_host_includes_blocks_embed");
            if (em) warpcc_jit_unload(em);
            if (ediag) warpcc_jit_free(ediag);

            // B-H2: WJIT getenv reads live host environ dynamically after host setenv forces environ realloc
            const char* env_src = R"CPP(
#include <cstdlib>
#include <cstring>
extern "C" int check_live_env(const char* name, const char* expect) {
    const char* v = std::getenv(name);
    return (v && std::strcmp(v, expect) == 0) ? 1 : 0;
}
)CPP";
            WarpccJitMod* evm = must_compile_load(ctx, env_src);
            auto evfn = evm ? reinterpret_cast<int (*)(const char*, const char*)>(warpcc_jit_sym(evm, "check_live_env")) : nullptr;
            bool env_ok = false;
            if (evfn) {
                // Force host environ array reallocation AFTER the WJIT module is already loaded
                for (int k = 0; k < 64; ++k) {
                    std::string kn = "WARPCC_V033_REALLOC_" + std::to_string(k);
                    ::setenv(kn.c_str(), "pad_value_1234567890", 1);
                }
                ::setenv("WARPCC_V033_LIVE_ENV", "reallocated-ok", 1);
                env_ok = (evfn("WARPCC_V033_LIVE_ENV", "reallocated-ok") == 1);
                ::unsetenv("WARPCC_V033_LIVE_ENV");
                for (int k = 0; k < 64; ++k) {
                    std::string kn = "WARPCC_V033_REALLOC_" + std::to_string(k);
                    ::unsetenv(kn.c_str());
                }
            }
            check(env_ok, "v033_wjit_live_environ_after_setenv_realloc");
            if (evm) warpcc_jit_unload(evm);
        }
    }

    warpcc_jit_destroy(ctx);
    std::printf("=== RESULT: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
