// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Comprehensive ARM64 NEON auto-vectorization, DotProd/Q1.15/smlal, Search, SAD, SLP, and edge-case test.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

uint64_t f32_bits(float x) {
    uint32_t u = 0;
    std::memcpy(&u, &x, sizeof(u));
    return u;
}

uint64_t f64_bits(double x) {
    uint64_t u = 0;
    std::memcpy(&u, &x, sizeof(u));
    return u;
}

[[gnu::noinline]] float fp32_dot(const float* __restrict a, const float* __restrict b, int n) {
    float s = 0.0f;
    for (int i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}

[[gnu::noinline]] double fp64_dot(const double* __restrict a, const double* __restrict b, int n) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}

[[gnu::noinline]] void fp32_fma_saxpy(float* __restrict y, const float* __restrict x, float a, int n) {
    for (int i = 0; i < n; ++i) y[i] = std::fmaf(a, x[i], y[i]);
}

[[gnu::noinline]] void fp64_fma_daxpy(double* __restrict y, const double* __restrict x, double a, int n) {
    for (int i = 0; i < n; ++i) y[i] = std::fma(a, x[i], y[i]);
}

[[gnu::noinline]] void fp32_saxpy(float* __restrict y, const float* __restrict x, float a, int n) {
    for (int i = 0; i < n; ++i) y[i] = a * x[i] + y[i];
}

[[gnu::noinline]] void fp64_daxpy(double* __restrict y, const double* __restrict x, double a, int n) {
    for (int i = 0; i < n; ++i) y[i] = a * x[i] + y[i];
}

[[gnu::noinline]] void fp32_minmax_abs(const float* __restrict a, const float* __restrict b,
                                       float* __restrict out_min, float* __restrict out_max,
                                       float* __restrict out_abs, int n) {
    for (int i = 0; i < n; ++i) {
        out_min[i] = a[i] < b[i] ? a[i] : b[i];
        out_max[i] = a[i] > b[i] ? a[i] : b[i];
        out_abs[i] = std::fabs(a[i]) + (-b[i]);
    }
}

[[gnu::noinline]] double fp64_filtered_sum(const double* __restrict val, const double* __restrict key,
                                           double lo, int n) {
    double s = 0.0;
    for (int i = 0; i < n; ++i) {
        if (key[i] > lo) s += val[i];
    }
    return s;
}

[[gnu::noinline]] int32_t i8_dot(const int8_t* __restrict a, const int8_t* __restrict b, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; ++i) s += int32_t(a[i]) * int32_t(b[i]);
    return s;
}

[[gnu::noinline]] uint32_t u8_dot(const uint8_t* __restrict a, const uint8_t* __restrict b, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) s += uint32_t(a[i]) * uint32_t(b[i]);
    return s;
}

[[gnu::noinline]] int32_t i16_q15_dot(const int16_t* __restrict a, const int16_t* __restrict b, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; ++i) s += int32_t(a[i]) * int32_t(b[i]);
    return s;
}

[[gnu::noinline]] uint32_t u16_dot(const uint16_t* __restrict a, const uint16_t* __restrict b, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) s += uint32_t(a[i]) * uint32_t(b[i]);
    return s;
}

[[gnu::noinline]] int64_t i32_wide_dot(const int32_t* __restrict a, const int32_t* __restrict b, int n) {
    int64_t s = 0;
    for (int i = 0; i < n; ++i) s += int64_t(a[i]) * int64_t(b[i]);
    return s;
}

[[gnu::noinline]] uint64_t u32_wide_dot(const uint32_t* __restrict a, const uint32_t* __restrict b, int n) {
    uint64_t s = 0;
    for (int i = 0; i < n; ++i) s += uint64_t(a[i]) * uint64_t(b[i]);
    return s;
}

[[gnu::noinline]] void i8_dot_4acc(const int8_t* __restrict x,
                                   const int8_t* __restrict w0, const int8_t* __restrict w1,
                                   const int8_t* __restrict w2, const int8_t* __restrict w3,
                                   int n, int32_t out[4]) {
    int32_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int i = 0; i < n; ++i) {
        int32_t xi = x[i];
        s0 += xi * w0[i];
        s1 += xi * w1[i];
        s2 += xi * w2[i];
        s3 += xi * w3[i];
    }
    out[0] = s0; out[1] = s1; out[2] = s2; out[3] = s3;
}

[[gnu::noinline]] uint32_t u8_sad(const uint8_t* __restrict a, const uint8_t* __restrict b, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) {
        int d = int(a[i]) - int(b[i]);
        s += uint32_t(d < 0 ? -d : d);
    }
    return s;
}

[[gnu::noinline]] int64_t search_u8(const uint8_t* a, int64_t n, uint8_t target) {
    for (int64_t i = 0; i < n; ++i) {
        if (a[i] == target) return i;
    }
    return -1;
}

[[gnu::noinline]] int64_t search_u8_const(const uint8_t* a, int64_t n) {
    for (int64_t i = 0; i < n; ++i) {
        if (a[i] == 0xEE) return i;
    }
    return -1;
}

[[gnu::noinline]] int64_t search_i32(const int32_t* a, int64_t n, int32_t target) {
    for (int64_t i = 0; i < n; ++i) {
        if (a[i] == target) return i;
    }
    return -1;
}

[[gnu::noinline]] void i32_arith_select(const int32_t* __restrict a, const int32_t* __restrict b,
                                        int32_t* __restrict out, int n) {
    for (int i = 0; i < n; ++i) {
        int32_t x = a[i] * 3 + (b[i] >> 2);
        int32_t y = (a[i] ^ b[i]) - (b[i] & 15);
        out[i] = a[i] > b[i] ? x : y;
    }
}

[[gnu::noinline]] int64_t i64_filter_sum(const int64_t* __restrict val, const int64_t* __restrict key,
                                         int64_t thresh, int n) {
    int64_t s = 0;
    for (int i = 0; i < n; ++i) {
        if (key[i] > thresh) s += val[i] * 5 + 1;
    }
    return s;
}

[[gnu::noinline]] int32_t i32_min_max_sum(const int32_t* __restrict a, int n, int32_t* mn_out, int32_t* mx_out) {
    int32_t sum = 0;
    int32_t mn = 2147483647;
    int32_t mx = -2147483647 - 1;
    for (int i = 0; i < n; ++i) {
        int32_t v = a[i];
        sum += v;
        if (v < mn) mn = v;
        if (v > mx) mx = v;
    }
    *mn_out = mn;
    *mx_out = mx;
    return sum;
}

[[gnu::noinline]] void slp_f32x4(const float* __restrict a, const float* __restrict b, float* __restrict c) {
    c[0] = a[0] * b[0] + 1.5f;
    c[1] = a[1] * b[1] + 2.5f;
    c[2] = a[2] * b[2] + 3.5f;
    c[3] = a[3] * b[3] + 4.5f;
}

[[gnu::noinline]] void slp_f64x2(const double* __restrict a, const double* __restrict b, double* __restrict c) {
    c[0] = a[0] * b[0] - a[0];
    c[1] = a[1] * b[1] - a[1];
}

[[gnu::noinline]] void slp_i32x4(const int32_t* __restrict a, const int32_t* __restrict b, int32_t* __restrict c) {
    c[0] = (a[0] + b[0]) ^ 0x55;
    c[1] = (a[1] + b[1]) ^ 0x55;
    c[2] = (a[2] + b[2]) ^ 0x55;
    c[3] = (a[3] + b[3]) ^ 0x55;
}

[[gnu::noinline]] void alias_add(int32_t* p, const int32_t* q, int n) {
    for (int i = 0; i < n; ++i) p[i] = q[i] + 7;
}

[[gnu::noinline]] void zero_block64(uint64_t* p) {
    p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0;
    p[4] = 0; p[5] = 0; p[6] = 0; p[7] = 0;
}

[[gnu::noinline]] void f32_to_i32_and_back(const float* __restrict src, int32_t* __restrict dst_i,
                                           float* __restrict dst_f, int n) {
    for (int i = 0; i < n; ++i) {
        int32_t iv = static_cast<int32_t>(src[i]);
        dst_i[i] = iv;
        dst_f[i] = static_cast<float>(iv);
    }
}

} // namespace

int main() {
    const int lengths[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 257, 1000};
    constexpr int MAXN = 1024;

    std::vector<float> fa(MAXN), fb(MAXN), fy(MAXN), fmin_o(MAXN), fmax_o(MAXN), fabs_o(MAXN), fconv(MAXN);
    std::vector<double> da(MAXN), db(MAXN), dy(MAXN);
    std::vector<int8_t> i8a(MAXN), i8b(MAXN), i8w0(MAXN), i8w1(MAXN), i8w2(MAXN), i8w3(MAXN);
    std::vector<uint8_t> u8a(MAXN), u8b(MAXN);
    std::vector<int16_t> i16a(MAXN), i16b(MAXN);
    std::vector<uint16_t> u16a(MAXN), u16b(MAXN);
    std::vector<int32_t> i32a(MAXN), i32b(MAXN), i32o(MAXN), iconv(MAXN);
    std::vector<uint32_t> u32a(MAXN), u32b(MAXN);
    std::vector<int64_t> i64a(MAXN), i64b(MAXN);

    uint64_t rng = 0x123456789abcdef0ULL;
    auto next_u32 = [&]() -> uint32_t {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<uint32_t>(rng >> 32);
    };

    for (int i = 0; i < MAXN; ++i) {
        int32_t r1 = static_cast<int32_t>(next_u32());
        int32_t r2 = static_cast<int32_t>(next_u32());
        // Exact dyadic floats so FP sums are bit-identical across O0/O3 even with FMA?
        // Note: use small integers for dot products so FMA and mul+add are bit-exact in O0 vs O3!
        fa[i] = static_cast<float>((r1 % 31) - 15);
        fb[i] = static_cast<float>((r2 % 29) - 14);
        da[i] = static_cast<double>((r1 % 101) - 50);
        db[i] = static_cast<double>((r2 % 97) - 48);
        i8a[i] = static_cast<int8_t>(r1);
        i8b[i] = static_cast<int8_t>(r2);
        i8w0[i] = static_cast<int8_t>(r1 ^ 0x5a);
        i8w1[i] = static_cast<int8_t>(r2 ^ 0xa5);
        i8w2[i] = static_cast<int8_t>(r1 + i);
        i8w3[i] = static_cast<int8_t>(r2 - i);
        u8a[i] = static_cast<uint8_t>(r1);
        u8b[i] = static_cast<uint8_t>(r2);
        i16a[i] = static_cast<int16_t>(r1);
        i16b[i] = static_cast<int16_t>(r2);
        u16a[i] = static_cast<uint16_t>(r1);
        u16b[i] = static_cast<uint16_t>(r2);
        i32a[i] = r1 >> 8;
        i32b[i] = r2 >> 8;
        u32a[i] = next_u32() >> 4;
        u32b[i] = next_u32() >> 4;
        i64a[i] = static_cast<int64_t>(r1);
        i64b[i] = static_cast<int64_t>(r2);
    }

    // Plant extreme boundary values in early lanes.
    i8a[0] = -128; i8b[0] = -128;
    i8a[1] = 127;  i8b[1] = -128;
    u8a[0] = 255;  u8b[0] = 255;
    u8a[1] = 0;    u8b[1] = 255;
    i16a[0] = -32768; i16b[0] = -32768;
    i16a[1] = 32767;  i16b[1] = -32768;
    u16a[0] = 65535;  u16b[0] = 65535;
    i32a[0] = -2147483647 - 1; i32b[0] = -2147483647 - 1;
    i32a[1] = 2147483647;      i32b[1] = -2147483647 - 1;

    uint64_t h = 0xcbf29ce484222325ULL;
    for (int off : {0, 1, 3}) {
        for (int n : lengths) {
            // Exact integer-valued FP dot products (zero FMA rounding divergence between O0 and O3)
            h = mix64(h, f32_bits(fp32_dot(fa.data() + off, fb.data() + off, n)));
            h = mix64(h, f64_bits(fp64_dot(da.data() + off, db.data() + off, n)));

            for (int i = 0; i < n; ++i) { fy[i] = fb[i + off]; dy[i] = db[i + off]; }
            fp32_saxpy(fy.data(), fa.data() + off, 2.0f, n);
            fp64_daxpy(dy.data(), da.data() + off, -3.0, n);
            fp32_fma_saxpy(fy.data(), fa.data() + off, 1.5f, n);
            fp64_fma_daxpy(dy.data(), da.data() + off, 0.5, n);
            for (int i = 0; i < n; ++i) {
                h = mix64(h, f32_bits(fy[i]));
                h = mix64(h, f64_bits(dy[i]));
            }

            fp32_minmax_abs(fa.data() + off, fb.data() + off, fmin_o.data(), fmax_o.data(), fabs_o.data(), n);
            for (int i = 0; i < n; ++i) {
                h = mix64(h, f32_bits(fmin_o[i]));
                h = mix64(h, f32_bits(fmax_o[i]));
                h = mix64(h, f32_bits(fabs_o[i]));
            }
            h = mix64(h, f64_bits(fp64_filtered_sum(da.data() + off, db.data() + off, 0.0, n)));

            // DotProd family: int8, uint8, Q1.15 int16, uint16, int32->i64, uint32->u64, 4-acc
            int32_t d_i8 = i8_dot(i8a.data() + off, i8b.data() + off, n);
            uint32_t d_u8 = u8_dot(u8a.data() + off, u8b.data() + off, n);
            int32_t d_i16 = i16_q15_dot(i16a.data() + off, i16b.data() + off, n);
            uint32_t d_u16 = u16_dot(u16a.data() + off, u16b.data() + off, n);
            int64_t d_i32 = i32_wide_dot(i32a.data() + off, i32b.data() + off, n);
            uint64_t d_u32 = u32_wide_dot(u32a.data() + off, u32b.data() + off, n);
            int32_t acc4[4] = {};
            i8_dot_4acc(i8a.data() + off, i8w0.data() + off, i8w1.data() + off,
                        i8w2.data() + off, i8w3.data() + off, n, acc4);
            h = mix64(h, uint64_t(uint32_t(d_i8)));
            h = mix64(h, uint64_t(d_u8));
            h = mix64(h, uint64_t(uint32_t(d_i16)));
            h = mix64(h, uint64_t(d_u16));
            h = mix64(h, uint64_t(d_i32));
            h = mix64(h, d_u32);
            for (int k = 0; k < 4; ++k) h = mix64(h, uint64_t(uint32_t(acc4[k])));

            // SAD & Int arith/select/reductions/conversions
            h = mix64(h, u8_sad(u8a.data() + off, u8b.data() + off, n));
            i32_arith_select(i32a.data() + off, i32b.data() + off, i32o.data(), n);
            for (int i = 0; i < n; ++i) h = mix64(h, uint64_t(uint32_t(i32o[i])));
            h = mix64(h, uint64_t(i64_filter_sum(i64a.data() + off, i64b.data() + off, 0, n)));
            int32_t mn = 0, mx = 0;
            int32_t s32 = i32_min_max_sum(i32a.data() + off, n, &mn, &mx);
            h = mix64(h, uint64_t(uint32_t(s32)));
            h = mix64(h, uint64_t(uint32_t(mn)));
            h = mix64(h, uint64_t(uint32_t(mx)));

            f32_to_i32_and_back(fa.data() + off, iconv.data(), fconv.data(), n);
            for (int i = 0; i < n; ++i) {
                h = mix64(h, uint64_t(uint32_t(iconv[i])));
                h = mix64(h, f32_bits(fconv[i]));
            }

            // SearchVectorizer across hit positions and miss
            std::vector<uint8_t> sbuf(n, 0x11);
            std::vector<int32_t> sibuf(n, 7);
            h = mix64(h, uint64_t(search_u8(sbuf.data(), n, 0xEE)));
            h = mix64(h, uint64_t(search_u8_const(sbuf.data(), n)));
            h = mix64(h, uint64_t(search_i32(sibuf.data(), n, 999)));
            if (n > 0) {
                int hit_pos[] = {0, n / 2, n - 1};
                for (int p : hit_pos) {
                    sbuf[p] = 0xEE;
                    sibuf[p] = 999;
                    int64_t r1 = search_u8(sbuf.data(), n, 0xEE);
                    int64_t r1c = search_u8_const(sbuf.data(), n);
                    int64_t r2 = search_i32(sibuf.data(), n, 999);
                    if (r1 != p || r1c != p || r2 != p) {
                        std::printf("SEARCH FAIL n=%d p=%d r1=%lld r1c=%lld r2=%lld\n",
                                    n, p, static_cast<long long>(r1), static_cast<long long>(r1c),
                                    static_cast<long long>(r2));
                        return 1;
                    }
                    h = mix64(h, uint64_t(r1));
                    h = mix64(h, uint64_t(r1c));
                    h = mix64(h, uint64_t(r2));
                    sbuf[p] = 0x11;
                    sibuf[p] = 7;
                }
            }
        }
    }

    // NaN / -0.0 / +0.0 / inf exactness test on fmin / fmax
    {
        float nanv = std::nanf("");
        float a_spec[8] = {0.0f, -0.0f, nanv, 1.0f, -1.0f, INFINITY, -INFINITY, nanv};
        float b_spec[8] = {-0.0f, 0.0f, 1.0f, nanv, -1.0f, -INFINITY, INFINITY, nanv};
        float o1[8], o2[8], o3[8];
        fp32_minmax_abs(a_spec, b_spec, o1, o2, o3, 8);
        for (int i = 0; i < 8; ++i) {
            // Canonicalize NaN payload bits while keeping sign/value bits of normals/zeros exact.
            auto norm = [](float x) -> uint64_t { return std::isnan(x) ? 0x7fc00000ULL : f32_bits(x); };
            h = mix64(h, norm(o1[i]));
            h = mix64(h, norm(o2[i]));
            h = mix64(h, norm(o3[i]));
        }
    }

    // SLP tests
    {
        float sf[4];
        double sd[2];
        int32_t si[4];
        slp_f32x4(fa.data(), fb.data(), sf);
        slp_f64x2(da.data(), db.data(), sd);
        slp_i32x4(i32a.data(), i32b.data(), si);
        for (int i = 0; i < 4; ++i) h = mix64(h, f32_bits(sf[i]));
        for (int i = 0; i < 2; ++i) h = mix64(h, f64_bits(sd[i]));
        for (int i = 0; i < 4; ++i) h = mix64(h, uint64_t(uint32_t(si[i])));
    }

    // Aliasing overlap test: p = q + 1 (loop-carried dependence must NOT corrupt output!)
    {
        std::vector<int32_t> buf(128);
        for (int i = 0; i < 128; ++i) buf[i] = i;
        alias_add(buf.data() + 1, buf.data(), 96);
        for (int i = 0; i < 97; ++i) {
            if (buf[i] != i * 7) {
                std::printf("ALIAS FAIL at %d: got %d expect %d\n", i, buf[i], i * 7);
                return 1;
            }
            h = mix64(h, uint64_t(uint32_t(buf[i])));
        }
    }

    // Zero-store merging test
    {
        uint64_t blk[10];
        for (int i = 0; i < 10; ++i) blk[i] = 0xdeadbeefcafebabeULL;
        zero_block64(blk + 1);
        if (blk[0] != 0xdeadbeefcafebabeULL || blk[9] != 0xdeadbeefcafebabeULL) {
            std::printf("ZERO_STORE GUARD FAIL\n");
            return 1;
        }
        for (int i = 1; i <= 8; ++i) {
            if (blk[i] != 0) {
                std::printf("ZERO_STORE FAIL at %d\n", i);
                return 1;
            }
        }
        h = mix64(h, blk[0] ^ blk[9]);
    }

    std::printf("A64_NEON PASS hash=%016llx\n", static_cast<unsigned long long>(h));
    return 0;
}
