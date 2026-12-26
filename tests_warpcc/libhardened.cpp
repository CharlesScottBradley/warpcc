// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Hardened shared library test: exported data globals (.data/.bss/.rodata), C++ ctors, exceptions,
// thread_local, std::thread, OpenMP, 7-int-arg ABI, and 16-case switch (pure PIC verification).

#include <cmath>
#include <cstdint>
#ifdef _OPENMP
#include <omp.h>
#endif
#include <stdexcept>
#include <thread>
#include <vector>

static std::vector<int> g_init_vec;
struct InitRunner {
    InitRunner() {
        for (int i = 1; i <= 8; ++i) g_init_vec.push_back(i * i);
    }
};
static InitRunner g_runner;

extern "C" {

int g_scale = 10;
int g_bss_acc = 0;
extern const int g_magic = 0x57415250; // "WARP"

int ctor_vec_sum() {
    int s = 0;
    for (int v : g_init_vec) s += v;
    return s; // 1+4+9+16+25+36+49+64 = 204
}

int scale_val(int x) {
    g_bss_acc += x;
    return x * g_scale;
}

int sum7(int a, int b, int c, int d, int e, int f, int g) {
    return a * 1 + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7;
}

double mixed_abi(int a, double x, int b, double y, int c) {
    return a * x + b * y + c;
}

int throw_and_catch(int x) {
    try {
        if (x < 0) throw std::runtime_error("neg");
        return x * 2;
    } catch (const std::runtime_error&) {
        return -x + 1000;
    }
}

thread_local int tl_val = 100;

int tls_and_threads_test(int bump) {
    tl_val += bump;
    int main_seen = tl_val;
    int worker_seen = 0;
    std::thread th([&] {
        tl_val += 7;
        worker_seen = tl_val;
    });
    th.join();
    // Main thread's tl_val must be untouched by worker; worker must see 100 + 7 = 107
    return (main_seen == 100 + bump && tl_val == main_seen && worker_seen == 107) ? 1 : 0;
}

int64_t omp_sum_in_so(int n) {
    int64_t total = 0;
#ifdef _OPENMP
#pragma omp parallel for reduction(+:total) num_threads(4)
#endif
    for (int i = 1; i <= n; ++i) {
        total += i;
    }
    return total;
}

int big_switch(int k) {
    switch (k) {
        case 0: return 11;
        case 1: return 23;
        case 2: return 37;
        case 3: return 41;
        case 4: return 53;
        case 5: return 67;
        case 6: return 71;
        case 7: return 83;
        case 8: return 97;
        case 9: return 101;
        case 10: return 113;
        case 11: return 127;
        case 12: return 131;
        case 13: return 149;
        case 14: return 157;
        case 15: return 163;
        default: return -1;
    }
}

} // extern "C"
