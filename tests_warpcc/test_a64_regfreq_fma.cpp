// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// Verification for Track 2.1 + 2.2:
// - Real -ffp-contract=off|on|fast and scalar fmadd/fmsub/fnmadd/fnmsub fusion
// - Frequency-weighted register allocation keeping hot outer pointers resident across [[unlikely]] inner loops

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

[[gnu::noinline]] double fma_add(double a, double b, double c) { return a * b + c; }
[[gnu::noinline]] double fma_sub(double a, double b, double c) { return c - a * b; }
[[gnu::noinline]] double fma_nsub(double a, double b, double c) { return a * b - c; }
[[gnu::noinline]] double fma_nadd(double a, double b, double c) { return -(a * b + c); }

[[gnu::noinline]] float fma_addf(float a, float b, float c) { return a * b + c; }
[[gnu::noinline]] float fma_subf(float a, float b, float c) { return c - a * b; }
[[gnu::noinline]] float fma_nsubf(float a, float b, float c) { return a * b - c; }
[[gnu::noinline]] float fma_naddf(float a, float b, float c) { return -(a * b + c); }

// Shift-count mask folding + bics subset-test + live-out branchy unroll + remat constant hoisting.
[[gnu::noinline]] int64_t bloom_filter_probe(
    const uint64_t* __restrict hashes,
    const uint64_t* __restrict bloom,
    uint64_t bmask,
    int64_t n,
    int32_t* __restrict out_idx) {
    int64_t out_n = 0;
    for (int64_t q = 0; q < n; ++q) {
        uint64_t h = hashes[q] * 0x9e3779b97f4a7c15ULL;
        h ^= (h >> 32);
        uint64_t w = (h >> 16) & bmask;
        uint64_t m = (1ULL << (h & 63)) | (1ULL << ((h >> 6) & 63));
        if ((bloom[w] & m) == m) {
            out_idx[out_n++] = static_cast<int32_t>(q);
        }
    }
    return out_n;
}

// Outer hot scan loop with 6 live base pointers wrapping an [[unlikely]] nested hash-collision loop.
[[gnu::noinline]] int64_t hot_outer_cold_inner(
    int64_t n,
    const int32_t* __restrict c0,
    const int32_t* __restrict c1,
    const int32_t* __restrict c2,
    const int64_t* __restrict c3,
    const uint32_t* __restrict head,
    const uint32_t* __restrict next,
    const int64_t* __restrict val,
    uint32_t mask,
    int32_t lo,
    int32_t hi) {
    int64_t total = 0;
    for (int64_t i = 0; i < n; ++i) {
        int32_t x = c0[i];
        if (x < lo || x > hi) [[likely]] continue;
        int32_t y = c1[i];
        int32_t z = c2[i];
        if (((y ^ z) & 31) != 0) [[likely]] continue;
        uint32_t b = (static_cast<uint32_t>(x) * 2654435761u) & mask;
        uint32_t idx = head[b];
        if (idx != 0) [[unlikely]] {
            int64_t w = c3[i];
            for (; idx != 0; idx = next[idx]) {
                total += val[idx] + w + y - z;
            }
        }
    }
    return total;
}

int main() {
    volatile double a = 1.5, b = 2.25, c = 3.75;
    double r1 = fma_add(a, b, c);
    double r2 = fma_sub(a, b, c);
    double r3 = fma_nsub(a, b, c);
    double r4 = fma_nadd(a, b, c);
    if (std::fabs(r1 - 7.125) > 1e-12 || std::fabs(r2 - 0.375) > 1e-12
        || std::fabs(r3 - (-0.375)) > 1e-12 || std::fabs(r4 - (-7.125)) > 1e-12) {
        std::fprintf(stderr, "FAIL double fma: %f %f %f %f\n", r1, r2, r3, r4);
        return 1;
    }

    volatile float af = 1.5f, bf = 2.25f, cf = 3.75f;
    float rf1 = fma_addf(af, bf, cf);
    float rf2 = fma_subf(af, bf, cf);
    float rf3 = fma_nsubf(af, bf, cf);
    float rf4 = fma_naddf(af, bf, cf);
    if (std::fabs(rf1 - 7.125f) > 1e-6f || std::fabs(rf2 - 0.375f) > 1e-6f
        || std::fabs(rf3 - (-0.375f)) > 1e-6f || std::fabs(rf4 - (-7.125f)) > 1e-6f) {
        std::fprintf(stderr, "FAIL float fma\n");
        return 2;
    }

    // Precision check: (1 + 2^-27) * (1 - 2^-27) - 1 = -2^-54 under FMA, 0.0 under unfused rounding.
    volatile double p = 1.0 + 1.0 / double(1ULL << 27);
    volatile double q = 1.0 - 1.0 / double(1ULL << 27);
    double diff = fma_nsub(p, q, 1.0);
    int contracted = (diff != 0.0) ? 1 : 0;

    constexpr int64_t N = 4096;
    std::vector<int32_t> c0(N), c1(N), c2(N);
    std::vector<int64_t> c3(N);
    for (int64_t i = 0; i < N; ++i) {
        c0[i] = static_cast<int32_t>((i * 17) % 1000);
        c1[i] = static_cast<int32_t>(i * 3);
        c2[i] = static_cast<int32_t>(i * 5);
        c3[i] = i * 7;
    }
    std::vector<uint32_t> head(256, 0), next(64, 0);
    std::vector<int64_t> val(64, 0);
    for (uint32_t k = 1; k < 32; ++k) {
        uint32_t bkt = (k * 13) & 255u;
        next[k] = head[bkt];
        head[bkt] = k;
        val[k] = static_cast<int64_t>(k * 11);
    }
    int64_t tot = hot_outer_cold_inner(N, c0.data(), c1.data(), c2.data(), c3.data(),
                                       head.data(), next.data(), val.data(), 255u, 100, 150);
    std::vector<uint64_t> hs(256), blm(64, 0);
    for (int64_t i = 0; i < 256; ++i) {
        hs[i] = static_cast<uint64_t>(i * 131 + 7);
        if ((i & 3) == 0) {
            uint64_t h = hs[i] * 0x9e3779b97f4a7c15ULL;
            h ^= (h >> 32);
            blm[(h >> 16) & 63u] |= (1ULL << (h & 63)) | (1ULL << ((h >> 6) & 63));
        }
    }
    std::vector<int32_t> oidx(256, 0);
    int64_t bcnt = bloom_filter_probe(hs.data(), blm.data(), 63u, 256, oidx.data());
    if (bcnt < 64) {
        std::fprintf(stderr, "FAIL bloom_filter_probe: %lld\n", (long long)bcnt);
        return 3;
    }
    std::printf("A64_REGFREQ_FMA PASS tot=%lld bcnt=%lld contracted=%d\n", (long long)tot, (long long)bcnt, contracted);
    return 0;
}
