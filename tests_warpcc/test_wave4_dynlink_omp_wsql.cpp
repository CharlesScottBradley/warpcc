// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// Wave 4B end-to-end regression suite for warpcc:
// - WCC-P0-12 / WCC-P1-14 / P3: dyn_import.h (ELF64 wrap, cyclic Mach-O trie, sizeofcmds wrap,
//   FAT_MAGIC_64, exact .tbd -macos target matching, GNU ld script comments/quotes/AS_NEEDED,
//   and dynamic Mach-O headers_size > 4 KiB)
// - WCC-P0-13 / WCC-P1-10 / WCC-P1-11 / P2 / P3: OpenMP 4.5 (pointer iterator stride,
//   huge dynamic/guided/static chunks, brace-init / static_cast / auto / multi-term step,
//   hard error on non-canonical omp for, lastprivate+continue, precedence-aware atomic,
//   long double max/min reduction, non-copyable private, schedule(runtime)+continue,
//   if constexpr / try-catch extract_stmt, fork() safety, collision-free named critical,
//   max_active_levels(0), depth-3 ancestor stack, atomic nest_lock, exception unwind across
//   parallel region, -fno-exceptions -fopenmp, and joinable worker shutdown on dlclose)
// - WCC-P1-13 / P2: warpdb_schema & wsql (INT64_MIN without UB, integer overflow rejection,
//   format_version range check, \uXXXX hex validation, trailing JSON garbage rejection,
//   foo$1 identifier, $tag$...$tag$ dollar quotes, nested /* /* */ */ comments,
//   (SELECT 1) UNION (SELECT 2), VALUES, TABLE)

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

void write_bytes(const fs::path& p, const std::vector<uint8_t>& data) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void write_text(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << s;
}

std::vector<uint8_t> read_bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int run_capture(const std::string& cmd, const fs::path& log_path, std::string& out, int& raw_status) {
    std::string full = cmd + " > \"" + log_path.string() + "\" 2>&1";
    raw_status = std::system(full.c_str());
    out = read_text(log_path);
    if (WIFEXITED(raw_status)) return WEXITSTATUS(raw_status);
    if (WIFSIGNALED(raw_status)) return -WTERMSIG(raw_status);
    return -1;
}

void put_u16_le(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = uint8_t(v & 0xffu);
    b[off + 1] = uint8_t((v >> 8) & 0xffu);
}
void put_u32_le(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[off + k] = uint8_t((v >> (8 * k)) & 0xffu);
}
void put_u64_le(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    for (int k = 0; k < 8; ++k) b[off + k] = uint8_t((v >> (8 * k)) & 0xffu);
}
void put_u32_be(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[off + k] = uint8_t((v >> (24 - 8 * k)) & 0xffu);
}
void put_u64_be(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    for (int k = 0; k < 8; ++k) b[off + k] = uint8_t((v >> (56 - 8 * k)) & 0xffu);
}

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) {
        ++g_pass;
        std::printf("  [PASS] %s\n", name);
    } else {
        ++g_fail;
        std::fprintf(stderr, "  [FAIL] %s%s%s\n", name, detail.empty() ? "" : ": ", detail.c_str());
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string cc = argc > 1 ? argv[1] : "./build/warpcc";
    fs::path tmp = fs::temp_directory_path() / "warpcc_wave4b_test_tmp";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);
    fs::path log = tmp / "cmd.log";

    std::printf("=== Wave 4B Regression Suite (%s) ===\n", cc.c_str());

    fs::path dummy_cpp = tmp / "dummy.cpp";
    write_text(dummy_cpp, "int main() { return 0; }\n");

    // -------------------------------------------------------------------------
    // PART A: dyn_import.h & Mach-O Dynamic Headers (WCC-P0-12, WCC-P1-14, P3)
    // -------------------------------------------------------------------------

    // A1. 128-byte crafted ELF64 .so with 64-bit e_shoff wrap-around must fail cleanly (no SIGSEGV)
    {
        std::vector<uint8_t> elf(128, 0);
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; elf[6] = 1;
        put_u16_le(elf, 16, 3);    // ET_DYN
        put_u16_le(elf, 18, 183);  // EM_AARCH64
        put_u64_le(elf, 40, 0xffffffffffffffc0ULL); // wraps when + shnum * shentsize
        put_u16_le(elf, 58, 64);   // e_shentsize
        put_u16_le(elf, 60, 2);    // e_shnum (2*64 = 128 -> shoff + 128 wraps to 64 <= 128!)
        fs::path bad_so = tmp / "bad_wrap.so";
        write_bytes(bad_so, elf);
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 \"" + dummy_cpp.string() + "\" \"" + bad_so.string()
                             + "\" -o \"" + (tmp / "out_a1").string() + "\"", log, out, raw);
        check(rc > 0 && WIFEXITED(raw), "dyn_import_elf64_128b_wrap_no_sigsegv",
              "rc=" + std::to_string(rc) + " out=" + out);
    }

    // A2. 64-byte cyclic Mach-O export trie must return cleanly without hanging (<1s)
    {
        std::vector<uint8_t> mo(64, 0);
        put_u32_le(mo, 0, 0xfeedfacfu);   // MH_MAGIC_64
        put_u32_le(mo, 4, 0x0100000cu);   // CPU_TYPE_ARM64
        put_u32_le(mo, 12, 6);            // MH_DYLIB
        put_u32_le(mo, 16, 1);            // ncmds = 1
        put_u32_le(mo, 20, 16);           // sizeofcmds = 16
        put_u32_le(mo, 32, 0x80000033u);  // LC_DYLD_EXPORTS_TRIE
        put_u32_le(mo, 36, 16);           // cmdsize = 16
        put_u32_le(mo, 40, 48);           // dataoff = 48
        put_u32_le(mo, 44, 16);           // datasize = 16
        // Cyclic 2-child trie node at offset 0: term_size=0, children=2, "a\0" -> 0, "b\0" -> 0
        mo[48] = 0; // term_size
        mo[49] = 2; // 2 children
        mo[50] = 'a'; mo[51] = 0; mo[52] = 0; // child 0 -> off 0
        mo[53] = 'b'; mo[54] = 0; mo[55] = 0; // child 1 -> off 0
        fs::path cyc = tmp / "cyclic_trie.dylib";
        write_bytes(cyc, mo);
        auto t0 = std::chrono::steady_clock::now();
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 \"" + dummy_cpp.string() + "\" \"" + cyc.string()
                             + "\" -o \"" + (tmp / "out_a2").string() + "\"", log, out, raw);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        check(rc > 0 && WIFEXITED(raw) && ms < 2000, "dyn_import_64b_cyclic_macho_trie_fast_reject",
              "rc=" + std::to_string(rc) + " ms=" + std::to_string(ms));
    }

    // A3. 48-byte sizeofcmds u32-wrap Mach-O .dylib must be rejected (rc > 0)
    {
        std::vector<uint8_t> mo(48, 0);
        put_u32_le(mo, 0, 0xfeedfacfu);
        put_u32_le(mo, 4, 0x0100000cu);
        put_u32_le(mo, 12, 6);
        put_u32_le(mo, 16, 1);
        put_u32_le(mo, 20, 0xffffffe8u); // 32u + 0xffffffe8u wraps to 24u <= 48!
        fs::path bad_mo = tmp / "wrap_sizeofcmds.dylib";
        write_bytes(bad_mo, mo);
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 \"" + dummy_cpp.string() + "\" \"" + bad_mo.string()
                             + "\" -o \"" + (tmp / "out_a3").string() + "\"", log, out, raw);
        check(rc > 0 && WIFEXITED(raw), "dyn_import_48b_sizeofcmds_wrap_rejected",
              "rc=" + std::to_string(rc) + " out=" + out);
    }

    // A4. FAT_MAGIC_64 (0xcafebabf) Mach-O slice parsing (macOS Mach-O target)
#if defined(__APPLE__)
    {
        fs::path src_lib = tmp / "fat64_src.cpp";
        fs::path thin_lib = tmp / "libfat64_thin.dylib";
        write_text(src_lib, "extern \"C\" int fat64_add(int a, int b) { return a + b + 7; }\n");
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O2 -shared -fPIC -install_name \"" + thin_lib.string()
                             + "\" \"" + src_lib.string() + "\" -o \"" + thin_lib.string() + "\"", log, out, raw);
        check(rc == 0, "dyn_import_fat64_build_thin_dylib", out);
        if (rc == 0) {
            auto thin = read_bytes(thin_lib);
            const uint64_t slice_off = 4096;
            std::vector<uint8_t> fat64(slice_off + thin.size(), 0);
            put_u32_be(fat64, 0, 0xcafebabfu); // FAT_MAGIC_64
            put_u32_be(fat64, 4, 1);           // nfat_arch = 1
            // fat_arch_64 at offset 8 (32 bytes)
            put_u32_be(fat64, 8, 0x0100000cu); // CPU_TYPE_ARM64
            put_u32_be(fat64, 12, 0);          // cpusubtype
            put_u64_be(fat64, 16, slice_off);  // offset (64-bit)
            put_u64_be(fat64, 24, thin.size());// size (64-bit)
            put_u32_be(fat64, 32, 12);         // align = 2^12
            put_u32_be(fat64, 36, 0);          // reserved
            std::memcpy(fat64.data() + slice_off, thin.data(), thin.size());
            fs::path fat_path = tmp / "libfat64.dylib";
            write_bytes(fat_path, fat64);

            fs::path use_cpp = tmp / "use_fat64.cpp";
            write_text(use_cpp, "extern \"C\" int fat64_add(int, int);\nint main() { return fat64_add(10, 25) == 42 ? 0 : 1; }\n");
            fs::path use_bin = tmp / "use_fat64";
            rc = run_capture(cc + " -std=c++23 -O2 \"" + use_cpp.string() + "\" \"" + fat_path.string()
                             + "\" -o \"" + use_bin.string() + "\"", log, out, raw);
            check(rc == 0, "dyn_import_fat64_link", out);
            if (rc == 0) {
                rc = run_capture("\"" + use_bin.string() + "\"", log, out, raw);
                check(rc == 0, "dyn_import_fat64_exec", out);
            }
        }
    }
#endif

    // A5. .tbd exact -macos target matching (must NOT import arm64-ios symbols!)
    {
        fs::path tbd = tmp / "libtargetcheck.tbd";
        write_text(tbd,
R"(--- !tapi-tbd
tbd-version: 4
targets: [ arm64-ios, arm64-macos ]
install-name: '/usr/lib/libSystem.B.dylib'
exports:
  - targets: [ arm64-ios, arm64-maccatalyst ]
    symbols: [ _ios_only_should_not_match ]
  - targets: [ arm64-macos ]
    symbols: [ _getpid ]
...
)");
        fs::path ios_cpp = tmp / "use_ios_sym.cpp";
        write_text(ios_cpp, "extern \"C\" int ios_only_should_not_match();\nint main() { return ios_only_should_not_match(); }\n");
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 \"" + ios_cpp.string() + "\" \"" + tbd.string()
                             + "\" -o \"" + (tmp / "out_ios").string() + "\"", log, out, raw);
        check(rc != 0, "dyn_import_tbd_rejects_arm64_ios_symbol", "unexpectedly linked arm64-ios symbol!");

        fs::path mac_cpp = tmp / "use_mac_sym.cpp";
        write_text(mac_cpp, "extern \"C\" int getpid();\nint main() { return getpid() > 0 ? 0 : 1; }\n");
        fs::path mac_bin = tmp / "out_mac";
        rc = run_capture(cc + " -std=c++23 \"" + mac_cpp.string() + "\" \"" + tbd.string()
                         + "\" -o \"" + mac_bin.string() + "\"", log, out, raw);
        check(rc == 0, "dyn_import_tbd_accepts_arm64_macos_symbol", out);
    }

    // A6. Mach-O dynamic headers_size > 4 KiB (50 long LC_RPATH entries -> >5 KiB load commands)
    {
        std::string rpaths;
        for (int i = 0; i < 50; ++i) {
            rpaths += " -Wl,-rpath,/tmp/warpcc_dynamic_macho_header_sizing_test_directory_padding_entry_"
                + std::to_string(1000 + i);
        }
        fs::path big_hdr_bin = tmp / "big_macho_headers";
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O2 \"" + dummy_cpp.string() + "\"" + rpaths
                             + " -o \"" + big_hdr_bin.string() + "\"", log, out, raw);
        check(rc == 0, "macho_dynamic_headers_over_4kib_link", out);
        if (rc == 0) {
            rc = run_capture("\"" + big_hdr_bin.string() + "\"", log, out, raw);
            check(rc == 0, "macho_dynamic_headers_over_4kib_exec", out);
        }
    }

    // -------------------------------------------------------------------------
    // PART B: OpenMP 4.5 (WCC-P0-13, WCC-P1-10, WCC-P1-11, P2, P3)
    // -------------------------------------------------------------------------

    // B1. Comprehensive runtime correctness & lifecycle test (at -O3 and -O0!)
    {
        fs::path omp_cpp = tmp / "wave4b_omp.cpp";
        write_text(omp_cpp, R"(
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <omp.h>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

struct NonCopyable {
    int v = 7;
    NonCopyable() = default;
    NonCopyable(const NonCopyable&) = delete;
    NonCopyable& operator=(const NonCopyable&) = delete;
};

int main() {
    // 1. Pointer-iterator canonical loop stride (WCC-P0-13)
    {
        int buf[20];
        for (int i = 0; i < 20; ++i) buf[i] = 999;
        int* a = buf + 2;
        #pragma omp parallel for num_threads(4)
        for (int* p = a; p < a + 16; ++p) {
            *p = 1;
        }
        int s = 0;
        for (int i = 0; i < 16; ++i) s += a[i];
        if (s != 16 || buf[0] != 999 || buf[1] != 999 || buf[18] != 999 || buf[19] != 999) {
            std::fprintf(stderr, "FAIL ptr_iter: s=%d guards=%d,%d,%d,%d\n", s, buf[0], buf[1], buf[18], buf[19]);
            return 1;
        }

        // Reverse pointer loop with step -= 2
        double db[10] = {};
        #pragma omp parallel for num_threads(4)
        for (double* p = db + 8; p > db; p -= 2) {
            *p = 2.0;
        }
        double dsum = 0.0;
        for (int i = 0; i < 10; ++i) dsum += db[i];
        if (std::fabs(dsum - 8.0) > 1e-9 || db[0] != 0.0 || db[2] != 2.0 || db[8] != 2.0) {
            std::fprintf(stderr, "FAIL rev_ptr_iter: dsum=%f\n", dsum);
            return 2;
        }

        // std::vector<int>::iterator
        std::vector<int> vec(32, 0);
        #pragma omp parallel for num_threads(4)
        for (auto it = vec.begin(); it < vec.end(); ++it) {
            *it = 3;
        }
        int vsum = 0;
        for (int x : vec) vsum += x;
        if (vsum != 96) {
            std::fprintf(stderr, "FAIL vec_iter: vsum=%d\n", vsum);
            return 3;
        }
    }

    // 2. Huge dynamic / guided / static chunks must not overflow signed long -> SIGBUS (WCC-P0-13)
    {
        long long s_dyn = 0, s_gd = 0, s_st = 0;
        constexpr long huge_chunk = 0x3fffffffffffffffL;
        #pragma omp parallel for schedule(dynamic, huge_chunk) num_threads(4) reduction(+:s_dyn)
        for (int i = 1; i <= 100; ++i) s_dyn += i;
        #pragma omp parallel for schedule(guided, huge_chunk) num_threads(4) reduction(+:s_gd)
        for (int i = 1; i <= 100; ++i) s_gd += i;
        #pragma omp parallel for schedule(static, huge_chunk) num_threads(4) reduction(+:s_st)
        for (int i = 1; i <= 100; ++i) s_st += i;
        if (s_dyn != 5050 || s_gd != 5050 || s_st != 5050) {
            std::fprintf(stderr, "FAIL huge_chunk: dyn=%lld gd=%lld st=%lld\n", s_dyn, s_gd, s_st);
            return 4;
        }
    }

    // 3. Brace-init, static_cast<int>, auto loop var, multi-term step i = a + b + i (WCC-P0-13, WCC-P1-11)
    {
        std::atomic<int> cnt1{0}, cnt2{0};
        #pragma omp parallel num_threads(4)
        {
            #pragma omp for
            for (int i{0}; i < 10; ++i) cnt1.fetch_add(1);

            #pragma omp for
            for (int i = 0; static_cast<int>(10) > i; ++i) cnt2.fetch_add(1);
        }
        if (cnt1.load() != 10 || cnt2.load() != 10) {
            std::fprintf(stderr, "FAIL brace_static_cast: cnt1=%d cnt2=%d\n", cnt1.load(), cnt2.load());
            return 5;
        }

        int s_auto = 0;
        #pragma omp parallel for num_threads(4) reduction(+:s_auto)
        for (auto i = 0; i < 10; ++i) s_auto += i;
        if (s_auto != 45) {
            std::fprintf(stderr, "FAIL auto_loop: s_auto=%d\n", s_auto);
            return 6;
        }

        int s_multi = 0;
        #pragma omp parallel for num_threads(4) reduction(+:s_multi)
        for (int i = 0; i < 20; i = 1 + 1 + i) s_multi += i;
        if (s_multi != 90) {
            std::fprintf(stderr, "FAIL multi_step: s_multi=%d\n", s_multi);
            return 7;
        }
    }

    // 4. lastprivate + continue on last iteration (WCC-P0-13)
    {
        int last = -1;
        #pragma omp parallel for num_threads(4) lastprivate(last)
        for (int i = 0; i < 10; ++i) {
            last = i * 10;
            if (i == 9) continue;
        }
        if (last != 90) {
            std::fprintf(stderr, "FAIL lastprivate_continue: last=%d\n", last);
            return 8;
        }

        // firstprivate + lastprivate combined
        int fplp = 5;
        #pragma omp parallel for num_threads(4) firstprivate(fplp) lastprivate(fplp)
        for (int i = 0; i < 16; ++i) {
            if (i == 15) fplp = fplp + 100;
        }
        if (fplp != 105) {
            std::fprintf(stderr, "FAIL first_last_private: fplp=%d\n", fplp);
            return 9;
        }
    }

    // 5. Precedence-aware #pragma omp atomic (WCC-P0-13)
    {
        int x = 10;
        #pragma omp atomic
        x = x - 3 - 2;
        if (x != 5) {
            std::fprintf(stderr, "FAIL atomic_sub_prec: x=%d\n", x);
            return 10;
        }

        int y = 5000;
        #pragma omp parallel for num_threads(4)
        for (int i = 0; i < 1000; ++i) {
            #pragma omp atomic
            y = y - 3 - 2;
        }
        if (y != 0) {
            std::fprintf(stderr, "FAIL atomic_sub_prec_mt: y=%d\n", y);
            return 11;
        }

        int z = 10;
        #pragma omp atomic
        z = z - (3 - 2);
        if (z != 9) {
            std::fprintf(stderr, "FAIL atomic_sub_paren: z=%d\n", z);
            return 12;
        }

        int cap_old = 0, w = 20;
        #pragma omp atomic capture
        { cap_old = w; w = w - 3 - 2; }
        if (cap_old != 20 || w != 15) {
            std::fprintf(stderr, "FAIL atomic_cap_prec: old=%d w=%d\n", cap_old, w);
            return 13;
        }
    }

    // 6. long double max/min reductions (WCC-P0-13)
    {
        long double arr[4] = {-1.0e25L, -2.0e25L, -3.0e25L, -4.0e25L};
        long double mx = -1.0e30L;
        #pragma omp parallel for num_threads(4) reduction(max:mx)
        for (int i = 0; i < 4; ++i) {
            if (arr[i] > mx) mx = arr[i];
        }
        if (std::fabsl(mx - (-1.0e25L)) > 1.0e20L) {
            std::fprintf(stderr, "FAIL ldbl_max: mx=%.3Le\n", mx);
            return 14;
        }

        long double arr2[4] = {1.0e25L, 2.0e25L, 3.0e25L, 4.0e25L};
        long double mn = 1.0e30L;
        #pragma omp parallel for num_threads(4) reduction(min:mn)
        for (int i = 0; i < 4; ++i) {
            if (arr2[i] < mn) mn = arr2[i];
        }
        if (std::fabsl(mn - 1.0e25L) > 1.0e20L) {
            std::fprintf(stderr, "FAIL ldbl_min: mn=%.3Le\n", mn);
            return 15;
        }
    }

    // 7. C++23 constructs: non-copyable private, schedule(runtime)+continue, if constexpr, try/catch, split_comma < (WCC-P1-11)
    {
        NonCopyable nc;
        int nc_sum = 0;
        #pragma omp parallel num_threads(4) private(nc) reduction(+:nc_sum)
        {
            nc.v += omp_get_thread_num();
            nc_sum += nc.v;
        }
        if (nc_sum != (7 + 8 + 9 + 10)) {
            std::fprintf(stderr, "FAIL noncopy_private: nc_sum=%d\n", nc_sum);
            return 16;
        }

        omp_set_schedule(omp_sched_dynamic, 3);
        int odd_sum = 0;
        #pragma omp parallel for num_threads(4) schedule(runtime) reduction(+:odd_sum)
        for (int i = 0; i < 20; ++i) {
            if (i % 2 == 0) continue;
            odd_sum += i;
        }
        if (odd_sum != 100) {
            std::fprintf(stderr, "FAIL sched_runtime_continue: odd_sum=%d\n", odd_sum);
            return 17;
        }

        int after_if_ce = 0;
        #pragma omp parallel num_threads(4)
        if constexpr (true) {
            (void)omp_get_thread_num();
        }
        after_if_ce += 1; // MUST run ONCE outside parallel!
        if (after_if_ce != 1) {
            std::fprintf(stderr, "FAIL if_constexpr_scope: after=%d\n", after_if_ce);
            return 18;
        }

        int after_try = 0;
        #pragma omp parallel num_threads(4)
        try {
            (void)omp_get_thread_num();
        } catch (...) {
        }
        after_try += 1; // MUST run ONCE outside parallel!
        if (after_try != 1) {
            std::fprintf(stderr, "FAIL try_catch_scope: after=%d\n", after_try);
            return 19;
        }

        int n_lim = 8, sc_sum = 0;
        #pragma omp parallel for num_threads(4) schedule(dynamic, n_lim < 10 ? 1 : 4) reduction(+:sc_sum)
        for (int i = 0; i < 20; ++i) sc_sum += i;
        if (sc_sum != 190) {
            std::fprintf(stderr, "FAIL split_comma_lt: sc_sum=%d\n", sc_sum);
            return 20;
        }
    }

    // 8. Collision-free named critical sections (WCC-P1-10)
    {
        // Previously lock_0 and lock_10 hashed to the same % 60 slot and deadlocked!
        int hits = 0;
        #pragma omp parallel num_threads(4)
        {
            #pragma omp critical(lock_0)
            {
                #pragma omp critical(lock_10)
                {
                    #pragma omp critical(lock_alpha_unique)
                    {
                        hits += 1;
                    }
                }
            }
        }
        if (hits != 4) {
            std::fprintf(stderr, "FAIL named_critical: hits=%d\n", hits);
            return 21;
        }
    }

    // 9. omp_set_max_active_levels(0), omp_set_nested(0), & depth-3 ancestor stack (WCC-P1-10, P2, P3)
    {
        omp_set_max_active_levels(0);
        int seen_nth = 0, seen_inpar = -1;
        #pragma omp parallel num_threads(4)
        {
            seen_nth = omp_get_num_threads();
            seen_inpar = omp_in_parallel();
        }
        if (seen_nth != 1 || seen_inpar != 0) {
            std::fprintf(stderr, "FAIL max_active_0: nth=%d inpar=%d\n", seen_nth, seen_inpar);
            return 22;
        }
        omp_set_max_active_levels(1);
        omp_set_nested(0);

        int depth3_ok = 0;
        #pragma omp parallel num_threads(4) reduction(+:depth3_ok)
        {
            int t1 = omp_get_thread_num();
            #pragma omp parallel num_threads(2)
            {
                #pragma omp parallel num_threads(2)
                {
                    if (omp_get_level() == 3
                        && omp_get_ancestor_thread_num(0) == 0 && omp_get_team_size(0) == 1
                        && omp_get_ancestor_thread_num(1) == t1 && omp_get_team_size(1) == 4
                        && omp_get_ancestor_thread_num(2) == 0 && omp_get_team_size(2) == 1
                        && omp_get_ancestor_thread_num(3) == 0 && omp_get_team_size(3) == 1) {
                        depth3_ok += 1;
                    }
                }
            }
        }
        if (depth3_ok != 4) {
            std::fprintf(stderr, "FAIL depth3_ancestor: ok=%d\n", depth3_ok);
            return 23;
        }
    }

    // 10. Atomic omp_nest_lock_t contention stress (WCC-P1-10)
    {
        omp_nest_lock_t nl;
        omp_init_nest_lock(&nl);
        int acc = 0;
        #pragma omp parallel for num_threads(8)
        for (int i = 0; i < 2000; ++i) {
            omp_set_nest_lock(&nl);
            omp_set_nest_lock(&nl);
            if (omp_test_nest_lock(&nl) == 3) {
                acc += 1;
                omp_unset_nest_lock(&nl);
            }
            omp_unset_nest_lock(&nl);
            omp_unset_nest_lock(&nl);
        }
        omp_destroy_nest_lock(&nl);
        if (acc != 2000) {
            std::fprintf(stderr, "FAIL nest_lock: acc=%d\n", acc);
            return 24;
        }
    }

    // 11. Exception safety across parallel regions (both tid 0 and worker thread!) (WCC-P1-10)
    {
        bool caught0 = false;
        try {
            #pragma omp parallel num_threads(4)
            {
                if (omp_get_thread_num() == 0) throw std::runtime_error("tid0_boom");
            }
        } catch (const std::runtime_error& e) {
            caught0 = (std::string_view(e.what()) == "tid0_boom");
        }
        if (!caught0) {
            std::fprintf(stderr, "FAIL exc_tid0 not caught\n");
            return 25;
        }

        bool caught_w = false;
        try {
            #pragma omp parallel num_threads(4)
            {
                if (omp_get_thread_num() == 2) throw std::runtime_error("worker_boom");
            }
        } catch (const std::runtime_error& e) {
            caught_w = (std::string_view(e.what()) == "worker_boom");
        }
        if (!caught_w) {
            std::fprintf(stderr, "FAIL exc_worker not caught\n");
            return 26;
        }

        // Verify runtime state (__warp_omp_in_par & team_lock) fully recovered!
        int post_nth = 0, post_inpar = 0;
        #pragma omp parallel num_threads(4)
        {
            #pragma omp single
            {
                post_nth = omp_get_num_threads();
                post_inpar = omp_in_parallel();
            }
        }
        if (post_nth != 4 || post_inpar != 1) {
            std::fprintf(stderr, "FAIL post_exc_state: nth=%d inpar=%d\n", post_nth, post_inpar);
            return 27;
        }
    }

    // 12. fork() safety after OpenMP pool initialized (WCC-P1-10)
    {
        int pre = 0;
        #pragma omp parallel for num_threads(4) reduction(+:pre)
        for (int i = 0; i < 100; ++i) pre += i;
        if (pre != 4950) return 28;

        pid_t pid = fork();
        if (pid < 0) return 29;
        if (pid == 0) {
            int child_sum = 0;
            int child_nth = 0;
            #pragma omp parallel num_threads(4) reduction(+:child_sum)
            {
                #pragma omp single
                child_nth = omp_get_num_threads();
                child_sum += omp_get_thread_num() + 1;
            }
            _exit((child_nth == 4 && child_sum == 10) ? 0 : 77);
        }
        int status = 0;
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::fprintf(stderr, "FAIL fork_child: status=%d\n", status);
            return 30;
        }
    }

    std::printf("WAVE4B_OMP_OK\n");
    return 0;
}
)");
        for (const char* opt : {"-O3", "-O0"}) {
            fs::path bin = tmp / (std::string("wave4b_omp_") + (opt + 1));
            std::string out;
            int raw = 0;
            int rc = run_capture(cc + " -std=c++23 " + opt + " -fopenmp \"" + omp_cpp.string() + "\" -o \""
                                 + bin.string() + "\"", log, out, raw);
            check(rc == 0, (std::string("omp_wave4b_compile_") + (opt + 1)).c_str(), out);
            if (rc == 0) {
                rc = run_capture("\"" + bin.string() + "\"", log, out, raw);
                check(rc == 0 && out.find("WAVE4B_OMP_OK") != std::string::npos,
                      (std::string("omp_wave4b_exec_") + (opt + 1)).c_str(),
                      "rc=" + std::to_string(rc) + " out=" + out);
            }
        }
    }

    // B2. Unrecognized/non-canonical #pragma omp for MUST emit a hard compile error (NEVER silently drop!)
    {
        fs::path bad_for = tmp / "bad_omp_for.cpp";
        write_text(bad_for, R"(
#include <omp.h>
int main() {
    int s = 0;
    #pragma omp parallel num_threads(4)
    {
        #pragma omp for
        for (int i = 1; i < 100; i *= 2) s += i;
    }
    return s;
}
)");
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O2 -fopenmp \"" + bad_for.string() + "\" -o \""
                             + (tmp / "bad_omp_for").string() + "\"", log, out, raw);
        check(rc != 0, "omp_non_canonical_for_hard_error", "non-canonical #pragma omp for silently compiled!");
    }

    // B3. -fno-exceptions -fopenmp compiles & executes cleanly
    {
        fs::path noexc = tmp / "omp_noexc.cpp";
        write_text(noexc, R"(
#include <omp.h>
int main() {
    int s = 0;
    #pragma omp parallel for num_threads(4) reduction(+:s)
    for (int i = 1; i <= 100; ++i) s += i;
    return s == 5050 ? 0 : 1;
}
)");
        fs::path bin = tmp / "omp_noexc";
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O3 -fno-exceptions -fopenmp \"" + noexc.string()
                             + "\" -o \"" + bin.string() + "\"", log, out, raw);
        check(rc == 0, "omp_fno_exceptions_compile", out);
        if (rc == 0) {
            rc = run_capture("\"" + bin.string() + "\"", log, out, raw);
            check(rc == 0, "omp_fno_exceptions_exec", out);
        }
    }

    // B4. OpenMP -shared dylib clean worker shutdown + respawn + 5x dlopen/dlclose
    {
        fs::path so_src = tmp / "omp_dlclose_lib.cpp";
        fs::path so_bin = tmp / "libomp_dlclose.dylib";
        write_text(so_src, R"(
#include <omp.h>
extern "C" long long omp_shared_sum(int n) {
    long long s = 0;
    #pragma omp parallel for num_threads(4) reduction(+:s)
    for (int i = 1; i <= n; ++i) s += i;
    return s;
}
extern "C" int omp_shared_shutdown() {
    return omp_pause_resource_all(1);
}
)");
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O3 -shared -fPIC -fopenmp -install_name @rpath/libomp_dlclose.dylib \""
                             + so_src.string() + "\" -o \"" + so_bin.string() + "\"", log, out, raw);
        check(rc == 0, "omp_shared_dlclose_build", out);
        if (rc == 0) {
            bool dl_ok = true;
            for (int iter = 0; iter < 5; ++iter) {
                void* h = dlopen(so_bin.c_str(), RTLD_NOW | RTLD_LOCAL);
                if (!h) { dl_ok = false; break; }
                using Fn = long long (*)(int);
                using Fin = int (*)();
                Fn fn = reinterpret_cast<Fn>(dlsym(h, "omp_shared_sum"));
                Fin fin = reinterpret_cast<Fin>(dlsym(h, "omp_shared_shutdown"));
                if (!fn || !fin) { dl_ok = false; dlclose(h); break; }
                if (fn(1000) != 500500LL) { dl_ok = false; dlclose(h); break; }
                // Shut down worker pool, verify respawn works, then shut down cleanly before dlclose
                if (fin() != 0 || fn(500) != 125250LL || fin() != 0) { dl_ok = false; dlclose(h); break; }
                if (dlclose(h) != 0) { dl_ok = false; break; }
            }
            check(dl_ok, "omp_shared_shutdown_respawn_dlclose_5x");
        }
    }

    // -------------------------------------------------------------------------
    // PART C: warpdb_schema & wsql (WCC-P1-13, P2)
    // -------------------------------------------------------------------------

    // C1. Positive: INT64_MIN num_rows, valid \u0041 escape, foo$1 ident, $tag$...$tag$, nested comments, (SELECT 1) UNION (SELECT 2), VALUES, TABLE
    {
        write_text(tmp / "edge_meta" / "table.meta.json", R"({
  "name": "edge_tbl",
  "format_version": -2147483648,
  "num_rows": -9223372036854775808,
  "note": "hello \u0041\u0042",
  "columns": [
    {"name": "id", "type": "int64", "has_nulls": false}
  ]
})");
        fs::path wsql_pos = tmp / "wsql_pos.cpp";
        write_text(wsql_pos, R"(
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

__import("edge_meta/table.meta.json");

static_assert(edge_tbl_row::num_rows == (-9223372036854775807LL - 1LL));
static_assert(edge_tbl_row::format_version == (-2147483647 - 1));

constexpr auto q_ident = wsql`SELECT foo$1, bar$2$x FROM edge_tbl WHERE id = $1`;
static_assert(q_ident.param_count == 1UL);

constexpr auto q_dtag = wsql`SELECT $body$keep $99 literal$body$, $1 FROM edge_tbl`;
static_assert(q_dtag.param_count == 1UL);

constexpr auto q_nest = wsql`/* outer /* inner $99 */ still comment */ SELECT $1 FROM edge_tbl`;
static_assert(q_nest.param_count == 1UL);

constexpr auto q_union = wsql`(SELECT $1) UNION (SELECT $2)`;
static_assert(q_union.param_count == 2UL);

constexpr auto q_vals = wsql`VALUES (1, $1), (2, $2)`;
static_assert(q_vals.param_count == 2UL);

constexpr auto q_tbl = wsql`TABLE edge_tbl`;
static_assert(q_tbl.param_count == 0UL);

int main() {
    return (q_ident.length > 0 && q_dtag.length > 0 && q_nest.length > 0 && q_union.length > 0) ? 0 : 1;
}
)");
        fs::path bin = tmp / "wsql_pos";
        std::string out;
        int raw = 0;
        int rc = run_capture(cc + " -std=c++23 -O2 \"" + wsql_pos.string() + "\" -o \"" + bin.string() + "\"",
                             log, out, raw);
        check(rc == 0, "warpdb_schema_int64_min_and_wsql_edge_pos_compile", out);
        if (rc == 0) {
            rc = run_capture("\"" + bin.string() + "\"", log, out, raw);
            check(rc == 0, "warpdb_schema_int64_min_and_wsql_edge_pos_exec", out);
        }
    }

    // C2. Negative JSON & wsql edge cases must ALL be rejected at compile time
    {
        struct NegMeta { const char* name; const char* json; };
        std::vector<NegMeta> bad_metas = {
            {"i64_overflow_pos", R"({"name":"t","num_rows":9223372036854775808,"columns":[]})"},
            {"i64_overflow_neg", R"({"name":"t","num_rows":-9223372036854775809,"columns":[]})"},
            {"fmt_ver_overflow", R"({"name":"t","format_version":3000000000,"columns":[]})"},
            {"bad_u_escape",     R"({"name":"t","note":"\u\"\"\"\"","columns":[]})"},
            {"trunc_u_escape",   R"({"name":"t","note":"\u12","columns":[]})"},
            {"trailing_garbage", R"({"name":"t","columns":[]} TRAILING)"},
        };
        for (const auto& bm : bad_metas) {
            fs::path mpath = tmp / bm.name / "table.meta.json";
            write_text(mpath, bm.json);
            fs::path cpp = tmp / (std::string("neg_meta_") + bm.name + ".cpp");
            write_text(cpp, std::string("__import(\"") + bm.name + "/table.meta.json\");\nint main() { return 0; }\n");
            std::string out;
            int raw = 0;
            int rc = run_capture(cc + " -std=c++23 \"" + cpp.string() + "\" -o \""
                                 + (tmp / (std::string("neg_meta_") + bm.name)).string() + "\"", log, out, raw);
            check(rc != 0, (std::string("warpdb_schema_reject_") + bm.name).c_str(), "unexpectedly accepted!");
        }

        struct NegWsql { const char* name; const char* code; };
        std::vector<NegWsql> bad_wsqls = {
            {"unterm_tagged_dollar", "int main() { auto q = wsql`SELECT $tag$abc`; return (int)q.length; }"},
            {"unterm_nested_comment", "int main() { auto q = wsql`/* /* */ SELECT 1`; return (int)q.length; }"},
            {"empty_parens_query", "int main() { auto q = wsql`()`; return (int)q.length; }"},
            {"bogus_paren_head", "int main() { auto q = wsql`(BOGUS 1)`; return (int)q.length; }"},
            {"param_trailing_ident", "int main() { auto q = wsql`SELECT $1abc`; return (int)q.length; }"},
        };
        for (const auto& bw : bad_wsqls) {
            fs::path cpp = tmp / (std::string("neg_wsql_") + bw.name + ".cpp");
            write_text(cpp, bw.code);
            std::string out;
            int raw = 0;
            int rc = run_capture(cc + " -std=c++23 \"" + cpp.string() + "\" -o \""
                                 + (tmp / (std::string("neg_wsql_") + bw.name)).string() + "\"", log, out, raw);
            check(rc != 0, (std::string("wsql_reject_") + bw.name).c_str(), "unexpectedly accepted!");
        }
    }

    fs::remove_all(tmp, ec);
    std::printf("=== Wave 4B Results: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
