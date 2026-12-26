// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Verification suite for warpcc ARM64 performance & correctness upgrades (Fixes A, B, C).

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using u128 = unsigned __int128;
using i128 = __int128;

// --- Fix A: Non-clobbering native atomics & real memory_order ---
__attribute__((noinline)) uint64_t hot_relaxed_atomic_loop(std::atomic<uint64_t>* counters, int n) {
    uint64_t acc = 0;
    for (int i = 0; i < n; ++i) {
        uint64_t prev = counters[i].fetch_add(1, std::memory_order_relaxed);
        acc += prev + (uint64_t)i * 7ULL + 3ULL;
    }
    return acc;
}

static bool test_atomics() {
    {
        std::atomic<uint8_t> b{10};
        if (b.load(std::memory_order_relaxed) != 10) return false;
        b.store(20, std::memory_order_release);
        if (b.load(std::memory_order_acquire) != 20) return false;
        if (b.fetch_add(5, std::memory_order_relaxed) != 20 || b.load() != 25) return false;
        if (b.fetch_or(0x40, std::memory_order_acq_rel) != 25 || b.load() != (25 | 0x40)) return false;
        if (b.fetch_and(0x0F, std::memory_order_relaxed) != (25 | 0x40) || b.load() != (25 & 0x0F)) return false;
        if (b.fetch_xor(0x03, std::memory_order_release) != (25 & 0x0F) || b.load() != ((25 & 0x0F) ^ 0x03)) return false;
        uint8_t exp = b.load();
        if (!b.compare_exchange_strong(exp, 99, std::memory_order_acq_rel, std::memory_order_acquire)) return false;
        if (b.exchange(7, std::memory_order_relaxed) != 99 || b.load() != 7) return false;
    }
    {
        std::atomic<uint16_t> h{100};
        if (h.fetch_add(50, std::memory_order_acquire) != 100 || h.load() != 150) return false;
        uint16_t exp = 150;
        if (!h.compare_exchange_strong(exp, 300, std::memory_order_relaxed)) return false;
        if (h.exchange(42, std::memory_order_release) != 300 || h.load() != 42) return false;
    }
    {
        std::atomic<uint32_t> w{1000};
        if (w.fetch_sub(100, std::memory_order_relaxed) != 1000 || w.load() != 900) return false;
        uint32_t exp = 999;
        if (w.compare_exchange_strong(exp, 1234, std::memory_order_acquire) || exp != 900) return false;
        if (!w.compare_exchange_strong(exp, 1234, std::memory_order_release) || w.load() != 1234) return false;
    }
    {
        std::atomic<uint64_t> counters[64];
        for (int i = 0; i < 64; ++i) counters[i].store(0, std::memory_order_relaxed);
        uint64_t r = hot_relaxed_atomic_loop(counters, 64);
        // sum_{i=0..63} (7*i + 3) = 7 * 2016 + 192 = 14304
        if (r != 14304) return false;
        uint64_t r2 = hot_relaxed_atomic_loop(counters, 64);
        if (r2 != 14304 + 64) return false;
    }
    // Acquire/Release message passing across threads
    {
        std::atomic<uint64_t> flag{0};
        uint64_t payload = 0;
        std::thread prod([&]() {
            payload = 0x123456789ABCDEF0ULL;
            flag.store(1, std::memory_order_release);
        });
        while (flag.load(std::memory_order_acquire) == 0) {}
        bool ok = (payload == 0x123456789ABCDEF0ULL);
        prod.join();
        if (!ok) return false;
    }
    // 8-thread relaxed increment hammer
    {
        std::atomic<uint64_t> total{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 8; ++t) {
            ts.emplace_back([&]() {
                for (int i = 0; i < 20000; ++i) total.fetch_add(1, std::memory_order_relaxed);
            });
        }
        for (auto& th : ts) th.join();
        if (total.load(std::memory_order_seq_cst) != 160000ULL) return false;
    }
    return true;
}

// --- Fix B: 128-bit adds/adc & subs/sbc fusion, sign-shift, csinc, float fcsel ---
__attribute__((noinline)) u128 add_u128(u128 a, u128 b) { return a + b; }
__attribute__((noinline)) u128 sub_u128(u128 a, u128 b) { return a - b; }
__attribute__((noinline)) i128 neg_i128(i128 a) { return -a; }
__attribute__((noinline)) i128 add_i128_i64(i128 a, int64_t b) { return a + (i128)b; }
__attribute__((noinline)) i128 sub_i128_i64(i128 a, int64_t b) { return a - (i128)b; }
__attribute__((noinline)) u128 add_u128_u64(u128 a, uint64_t b) { return a + (u128)b; }
__attribute__((noinline)) u128 sub_u128_u64(u128 a, uint64_t b) { return a - (u128)b; }
__attribute__((noinline)) uint64_t hi_only_add(u128 a, u128 b) { return (uint64_t)((a + b) >> 64); }
__attribute__((noinline)) uint64_t hi_only_sub(u128 a, u128 b) { return (uint64_t)((a - b) >> 64); }
__attribute__((noinline)) u128 add_consts(u128 a) {
    u128 r = a + (u128)0 + (u128)1 + (u128)4095 + (u128)4096
           + (u128)(int64_t)-1 + (u128)(int64_t)-5 + (u128)(int64_t)INT64_MIN;
    r = r - (u128)0 - (u128)1 - (u128)4095 - (u128)4096
      - (u128)(int64_t)-1 - (u128)(int64_t)-7 - (u128)(int64_t)INT64_MIN;
    return r;
}
__attribute__((noinline)) i128 loop_acc_i128(const int64_t* p, int n) {
    i128 s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int i = 0; i < n; ++i) {
        s0 += (i128)p[i];
        s1 -= (i128)p[i];
        s2 += (i128)p[i] * 3;
        if ((p[i] & 1) == 0) s3 += (i128)p[i];
    }
    return s0 + s1 + s2 + s3;
}
__attribute__((noinline)) int64_t count_gt_i64(const int64_t* p, int n, int64_t thresh) {
    int64_t c = 0;
    for (int i = 0; i < n; ++i) c += (p[i] > thresh);
    return c;
}
__attribute__((noinline)) double fselect_sum(const double* a, const double* b, int n) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) s += (a[i] > b[i]) ? (a[i] * 2.0 + 1.0) : (b[i] * 0.5 - 1.0);
    return s;
}

// --- Fix C: Cold-call fast-path register residency (14+ live vars) & malloc cycling ---
__attribute__((noinline)) uint64_t guard3_14_vars(
    const uint8_t* src, const uint32_t* offs, uint8_t* dst, int n,
    uint64_t k0, uint64_t k1, uint64_t k2, uint64_t k3,
    uint64_t k4, uint64_t k5, uint64_t k6, uint64_t k7,
    const uint8_t* src_end, uint8_t* dst_end) {
    uint64_t a0 = k0, a1 = k1, a2 = k2, a3 = k3;
    for (int i = 0; i < n; ++i) {
        uint32_t len = offs[i + 1] - offs[i];
        const uint8_t* s = src + offs[i];
        if (len <= 16 && s + 16 <= src_end && dst + 16 <= dst_end) {
            uint64_t w0, w1;
            std::memcpy(&w0, s, 8);
            std::memcpy(&w1, s + 8, 8);
            std::memcpy(dst, &w0, 8);
            std::memcpy(dst + 8, &w1, 8);
        } else {
            std::memcpy(dst, s, len);
        }
        uint64_t r0, r1;
        std::memcpy(&r0, dst, 8);
        std::memcpy(&r1, dst + 8, 8);
        a0 += (r0 ^ k4) + k5;
        a1 += (r1 ^ k6) + k7;
        a2 ^= (a0 * k4) + len;
        a3 += (a1 ^ a2) + (uint64_t)i;
    }
    return a0 + a1 + a2 + a3;
}

static bool test_malloc_big_cache() {
    std::vector<std::thread> ts;
    std::atomic<int> ok{1};
    for (int t = 0; t < 4; ++t) {
        ts.emplace_back([&, t]() {
            size_t szs[4] = {1200000, 1800000, 2400000, 3200000};
            for (int iter = 0; iter < 5; ++iter) {
                void* p[4];
                for (int i = 0; i < 4; ++i) {
                    p[i] = std::malloc(szs[i]);
                    if (!p[i]) { ok.store(0); return; }
                    ((uint8_t*)p[i])[0] = (uint8_t)(t + iter + i);
                    ((uint8_t*)p[i])[szs[i] - 1] = (uint8_t)(t ^ iter ^ i);
                }
                for (int i = 0; i < 4; ++i) {
                    if (((uint8_t*)p[i])[0] != (uint8_t)(t + iter + i)
                        || ((uint8_t*)p[i])[szs[i] - 1] != (uint8_t)(t ^ iter ^ i))
                        ok.store(0);
                    std::free(p[i]);
                }
            }
        });
    }
    for (auto& th : ts) th.join();
    return ok.load() == 1;
}

static uint64_t rng_s = 0x9e3779b97f4a7c15ULL;
static uint64_t nxt() {
    uint64_t x = rng_s;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    rng_s = x;
    return x * 0x2545F4914F6CDD1DULL;
}

int main() {
    if (!test_atomics()) { std::printf("FAIL atomics\n"); return 1; }
    if (!test_malloc_big_cache()) { std::printf("FAIL malloc_big_cache\n"); return 1; }

    uint64_t edge[] = {
        0ULL, 1ULL, 2ULL, 4095ULL, 4096ULL, 4097ULL,
        0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL,
        0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL
    };
    u128 acc = 0;
    for (uint64_t al : edge) for (uint64_t ah : edge) {
        u128 a = ((u128)ah << 64) | al;
        acc ^= add_consts(a);
        acc += (u128)neg_i128((i128)a);
        for (uint64_t bl : edge) {
            u128 b = ((u128)(al ^ bl) << 64) | bl;
            acc ^= add_u128(a, b);
            acc += sub_u128(a, b);
            acc ^= (u128)add_i128_i64((i128)a, (int64_t)bl);
            acc += (u128)sub_i128_i64((i128)a, (int64_t)bl);
            acc ^= add_u128_u64(a, bl);
            acc += sub_u128_u64(a, bl);
            acc += hi_only_add(a, b);
            acc ^= hi_only_sub(a, b);
        }
    }
    int64_t arr[256];
    double da[256], db[256];
    for (int i = 0; i < 256; ++i) {
        arr[i] = (int64_t)nxt();
        da[i] = (double)(arr[i] & 0xFFFF) * 0.125;
        db[i] = (double)((arr[i] >> 16) & 0xFFFF) * 0.125;
    }
    acc += (u128)loop_acc_i128(arr, 256);
    acc += (u128)count_gt_i64(arr, 256, 0);
    double fs = fselect_sum(da, db, 256);

    uint8_t src[256], dst[256] = {};
    for (int i = 0; i < 256; ++i) src[i] = (uint8_t)(i * 13 + 5);
    uint32_t offs[10] = {0, 8, 16, 40, 48, 56, 90, 98, 106, 114};
    volatile int n = 9;
    volatile uint64_t v = 1;
    uint64_t g3 = guard3_14_vars(src, offs, dst, n, v+1, v+2, v+3, v+4, v+5, v+6, v+7, v+8, src + 256, dst + 256);

    // Exact expected 128-bit and float checksums (verified against clang++ -O2 and warpcc -O0)
    if ((uint64_t)(acc >> 64) != 0xfffffffffff2607bULL || (uint64_t)acc != 0x2859a09466dd6a4fULL) {
        std::printf("FAIL i128: %016llx %016llx\n", (unsigned long long)(acc >> 64), (unsigned long long)acc);
        return 1;
    }
    if (fs != 1596401.8125) {
        std::printf("FAIL fselect: %.6f\n", fs);
        return 1;
    }
    std::printf("A64_PERF PASS g3=%llu\n", (unsigned long long)g3);
    return 0;
}
