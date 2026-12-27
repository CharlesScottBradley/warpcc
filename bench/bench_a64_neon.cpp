// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// 11-kernel ARM64 NEON + ccmp shootout benchmark (warpcc vs stock ftlc vs clang++/g++).

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

volatile uint64_t g_sink = 0;

template <class T>
inline T* opaque_ptr(T* p) {
    T* volatile vp = p;
    return vp;
}

template <class T>
inline const T* opaque_cptr(const T* p) {
    const T* volatile vp = p;
    return vp;
}

[[gnu::noinline]] void k_fp32_fma_saxpy(float* __restrict y, const float* __restrict x, float a, int n) {
    for (int i = 0; i < n; ++i) y[i] = std::fmaf(a, x[i], y[i]);
}

[[gnu::noinline]] void k_fp64_fma_daxpy(double* __restrict y, const double* __restrict x, double a, int n) {
    for (int i = 0; i < n; ++i) y[i] = std::fma(a, x[i], y[i]);
}

[[gnu::noinline]] float k_fp32_dot(const float* __restrict a, const float* __restrict b, int n) {
    float s = 0.0f;
    for (int i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}

[[gnu::noinline]] int32_t k_i8_sdot(const int8_t* __restrict a, const int8_t* __restrict b, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; ++i) s += int32_t(a[i]) * int32_t(b[i]);
    return s;
}

[[gnu::noinline]] uint32_t k_u8_udot(const uint8_t* __restrict a, const uint8_t* __restrict b, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) s += uint32_t(a[i]) * uint32_t(b[i]);
    return s;
}

[[gnu::noinline]] int32_t k_i16_q15_mac(const int16_t* __restrict a, const int16_t* __restrict b, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; ++i) s += int32_t(a[i]) * int32_t(b[i]);
    return s;
}

[[gnu::noinline]] int64_t k_i32_wide_mac(const int32_t* __restrict a, const int32_t* __restrict b, int n) {
    int64_t s = 0;
    for (int i = 0; i < n; ++i) s += int64_t(a[i]) * int64_t(b[i]);
    return s;
}

[[gnu::noinline]] uint32_t k_u8_sad(const uint8_t* __restrict a, const uint8_t* __restrict b, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) {
        int d = int(a[i]) - int(b[i]);
        s += uint32_t(d < 0 ? -d : d);
    }
    return s;
}

[[gnu::noinline]] void k_i32_arith_select(const int32_t* __restrict a, const int32_t* __restrict b,
                                          int32_t* __restrict out, int n) {
    for (int i = 0; i < n; ++i) {
        int32_t x = a[i] * 3 + (b[i] >> 2);
        int32_t y = (a[i] ^ b[i]) - (b[i] & 15);
        out[i] = a[i] > b[i] ? x : y;
    }
}

[[gnu::noinline]] int64_t k_u8_search(const uint8_t* a, int64_t n) {
    for (int64_t i = 0; i < n; ++i) {
        if (a[i] == 0xEE) return i;
    }
    return -1;
}

[[gnu::noinline]] int64_t k_q12_predicate_scan(const int32_t* __restrict shipmode,
                                               const int32_t* __restrict shipdate,
                                               const int32_t* __restrict commitdate,
                                               const int32_t* __restrict receiptdate,
                                               int64_t n) {
    int64_t hits = 0;
    for (int64_t i = 0; i < n; ++i) {
        int32_t sm = shipmode[i];
        if ((sm == 1 || sm == 6) && commitdate[i] < receiptdate[i] && shipdate[i] < commitdate[i]
            && receiptdate[i] >= 8766 && receiptdate[i] < 9131) {
            ++hits;
        }
    }
    return hits;
}

template <class Fn>
double bench_median_ms(int warmup, int reps, int inner, Fn&& fn) {
    for (int w = 0; w < warmup; ++w) fn();
    std::vector<double> times;
    times.reserve(static_cast<size_t>(reps));
    for (int r = 0; r < reps; ++r) {
        auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < inner; ++k) fn();
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / double(inner);
        times.push_back(ms);
    }
    for (size_t i = 0; i < times.size(); ++i)
        for (size_t j = i + 1; j < times.size(); ++j)
            if (times[j] < times[i]) std::swap(times[i], times[j]);
    return times[times.size() / 2];
}

} // namespace

int main() {
    constexpr int N1 = 1 << 20;  // 1,048,576
    constexpr int N2 = 1 << 19;  // 524,288
    constexpr int N4 = 1 << 22;  // 4,194,304
    constexpr int N16 = 1 << 21; // 2,097,152

    std::vector<float> fa(N1), fb(N1), fy(N1);
    std::vector<double> da(N2), db(N2), dy(N2);
    std::vector<int8_t> i8a(N4), i8b(N4);
    std::vector<uint8_t> u8a(N4), u8b(N4), sbuf(N4, 0x11);
    std::vector<int16_t> i16a(N16), i16b(N16);
    std::vector<int32_t> i32a(N1), i32b(N1), i32o(N1);
    std::vector<int32_t> q12_sm(N4), q12_sd(N4), q12_cd(N4), q12_rd(N4);

    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    auto nxt = [&]() -> uint32_t {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<uint32_t>(rng >> 32);
    };

    for (int i = 0; i < N1; ++i) {
        int32_t r1 = static_cast<int32_t>(nxt());
        int32_t r2 = static_cast<int32_t>(nxt());
        fa[i] = static_cast<float>((r1 % 17) - 8) * 0.25f;
        fb[i] = static_cast<float>((r2 % 15) - 7) * 0.25f;
        fy[i] = fb[i];
        i32a[i] = r1 >> 10;
        i32b[i] = r2 >> 10;
    }
    for (int i = 0; i < N2; ++i) {
        int32_t r1 = static_cast<int32_t>(nxt());
        int32_t r2 = static_cast<int32_t>(nxt());
        da[i] = static_cast<double>((r1 % 31) - 15) * 0.125;
        db[i] = static_cast<double>((r2 % 29) - 14) * 0.125;
        dy[i] = db[i];
    }
    for (int i = 0; i < N16; ++i) {
        i16a[i] = static_cast<int16_t>((static_cast<int32_t>(nxt()) % 2048) - 1024);
        i16b[i] = static_cast<int16_t>((static_cast<int32_t>(nxt()) % 2048) - 1024);
    }
    for (int i = 0; i < N4; ++i) {
        uint32_t r1 = nxt();
        uint32_t r2 = nxt();
        i8a[i] = static_cast<int8_t>(r1);
        i8b[i] = static_cast<int8_t>(r2);
        u8a[i] = static_cast<uint8_t>(r1);
        u8b[i] = static_cast<uint8_t>(r2);
        q12_sm[i] = static_cast<int32_t>(r1 % 7);
        int32_t base_d = 8035 + static_cast<int32_t>(r2 % 2500);
        q12_sd[i] = base_d;
        q12_cd[i] = base_d + static_cast<int32_t>((r1 >> 8) % 90) - 20;
        q12_rd[i] = q12_cd[i] + static_cast<int32_t>((r2 >> 8) % 60) - 20;
    }
    sbuf[N4 - 7] = 0xEE;

    auto report = [](const char* name, int64_t elems, double ms, uint64_t check) {
        std::printf("KERNEL\t%s\t%lld\t%.6f\t%016llx\n",
                    name, static_cast<long long>(elems), ms, static_cast<unsigned long long>(check));
    };

    // 1. FP32 FMA SAXPY
    {
        for (int i = 0; i < N1; ++i) fy[i] = fb[i];
        k_fp32_fma_saxpy(fy.data(), fa.data(), 1.5f, N1);
        uint32_t chk = 0;
        std::memcpy(&chk, &fy[N1 - 1], 4);
        uint32_t chk0 = 0;
        std::memcpy(&chk0, &fy[0], 4);
        double ms = bench_median_ms(3, 9, 10, [&]() {
            k_fp32_fma_saxpy(opaque_ptr(fy.data()), opaque_cptr(fa.data()), 0.0f, N1);
            g_sink ^= uint64_t(fy[0]);
        });
        report("fp32_fma_saxpy", N1, ms, (uint64_t(chk0) << 32) | chk);
    }

    // 2. FP64 FMA DAXPY
    {
        for (int i = 0; i < N2; ++i) dy[i] = db[i];
        k_fp64_fma_daxpy(dy.data(), da.data(), 1.5, N2);
        uint64_t chk = 0;
        std::memcpy(&chk, &dy[N2 - 1], 8);
        double ms = bench_median_ms(3, 9, 10, [&]() {
            k_fp64_fma_daxpy(opaque_ptr(dy.data()), opaque_cptr(da.data()), 0.0, N2);
            g_sink ^= uint64_t(dy[0]);
        });
        report("fp64_fma_daxpy", N2, ms, chk);
    }

    // 3. FP32 Dot Product
    {
        float res = k_fp32_dot(fa.data(), fb.data(), N1);
        uint32_t chk = 0;
        std::memcpy(&chk, &res, 4);
        double ms = bench_median_ms(3, 9, 8, [&]() {
            float v = k_fp32_dot(opaque_cptr(fa.data()), opaque_cptr(fb.data()), N1);
            uint32_t u = 0;
            std::memcpy(&u, &v, 4);
            g_sink ^= u;
        });
        report("fp32_dot", N1, ms, chk);
    }

    // 4. INT8 Signed Dot Product (sdot.4s)
    {
        int32_t res = k_i8_sdot(i8a.data(), i8b.data(), N4);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(uint32_t(k_i8_sdot(opaque_cptr(i8a.data()), opaque_cptr(i8b.data()), N4)));
        });
        report("i8_sdot", N4, ms, uint64_t(uint32_t(res)));
    }

    // 5. UINT8 Unsigned Dot Product (udot.4s)
    {
        uint32_t res = k_u8_udot(u8a.data(), u8b.data(), N4);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(k_u8_udot(opaque_cptr(u8a.data()), opaque_cptr(u8b.data()), N4));
        });
        report("u8_udot", N4, ms, res);
    }

    // 6. Q1.15 INT16 Widening MAC (smlal.4s + smlal2.4s)
    {
        int32_t res = k_i16_q15_mac(i16a.data(), i16b.data(), N16);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(uint32_t(k_i16_q15_mac(opaque_cptr(i16a.data()), opaque_cptr(i16b.data()), N16)));
        });
        report("i16_q15_mac", N16, ms, uint64_t(uint32_t(res)));
    }

    // 7. INT32 -> INT64 Widening MAC (smlal.2d + smlal2.2d)
    {
        int64_t res = k_i32_wide_mac(i32a.data(), i32b.data(), N1);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(k_i32_wide_mac(opaque_cptr(i32a.data()), opaque_cptr(i32b.data()), N1));
        });
        report("i32_wide_mac", N1, ms, uint64_t(res));
    }

    // 8. UINT8 SAD (uabd + uaddlp)
    {
        uint32_t res = k_u8_sad(u8a.data(), u8b.data(), N4);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(k_u8_sad(opaque_cptr(u8a.data()), opaque_cptr(u8b.data()), N4));
        });
        report("u8_sad", N4, ms, res);
    }

    // 9. INT32 Arith + Conditional Select (cmgt + bsl + mul)
    {
        k_i32_arith_select(i32a.data(), i32b.data(), i32o.data(), N1);
        uint64_t chk = 0;
        for (int i = 0; i < N1; i += 997) chk = chk * 1315423911ULL ^ uint64_t(uint32_t(i32o[i]));
        double ms = bench_median_ms(3, 9, 10, [&]() {
            k_i32_arith_select(opaque_cptr(i32a.data()), opaque_cptr(i32b.data()), opaque_ptr(i32o.data()), N1);
            g_sink ^= uint64_t(uint32_t(i32o[0]));
        });
        report("i32_arith_select", N1, ms, chk);
    }

    // 10. UINT8 Vector Search (cmeq.16b + shrn.8b)
    {
        int64_t res = k_u8_search(sbuf.data(), N4);
        double ms = bench_median_ms(3, 9, 12, [&]() {
            g_sink ^= uint64_t(k_u8_search(opaque_cptr(sbuf.data()), N4));
        });
        report("u8_search", N4, ms, uint64_t(res));
    }

    // 11. TPC-H Q12 6-Predicate Scan (ccmp + unsigned range fold)
    {
        int64_t res = k_q12_predicate_scan(q12_sm.data(), q12_sd.data(), q12_cd.data(), q12_rd.data(), N4);
        double ms = bench_median_ms(3, 9, 6, [&]() {
            g_sink ^= uint64_t(k_q12_predicate_scan(opaque_cptr(q12_sm.data()), opaque_cptr(q12_sd.data()),
                                                    opaque_cptr(q12_cd.data()), opaque_cptr(q12_rd.data()), N4));
        });
        report("q12_predicate_scan", N4, ms, uint64_t(res));
    }

    return 0;
}
