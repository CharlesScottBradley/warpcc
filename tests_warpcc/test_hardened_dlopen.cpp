// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Host verifier for libhardened: tests dlerror, exported data globals (.data/.bss/.rodata),
// mutation visibility across -O3, dladdr, C++ exceptions, TLS/std::thread, OpenMP, 7-int ABI, switch.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <dlfcn.h>

int main(int argc, char** argv) {
    const char* lib_path = argc > 1 ? argv[1] : "./tests_warpcc/libhardened.dylib";

    // 1. dlerror on missing library
    void* bad = dlopen("./nonexistent_warpcc_lib_xyz.so", RTLD_NOW);
    if (bad != nullptr) {
        std::printf("FAIL: expected null dlopen for missing lib\n");
        return 1;
    }
    const char* err = dlerror();
    if (!err || !*err) {
        std::printf("FAIL: expected non-empty dlerror()\n");
        return 2;
    }

    // 2. Open hardened shared library
    void* h = dlopen(lib_path, RTLD_NOW);
    if (!h) {
        std::printf("FAIL: dlopen(%s): %s\n", lib_path, dlerror());
        return 3;
    }

    // 3. Exported data globals (.data, .bss, .rodata) + host mutation
    int* p_scale = reinterpret_cast<int*>(dlsym(h, "g_scale"));
    int* p_bss = reinterpret_cast<int*>(dlsym(h, "g_bss_acc"));
    const int* p_magic = reinterpret_cast<const int*>(dlsym(h, "g_magic"));
    if (!p_scale || !p_bss || !p_magic) {
        std::printf("FAIL: missing exported data symbols (%p %p %p)\n", (void*)p_scale, (void*)p_bss, (void*)p_magic);
        return 4;
    }
    if (*p_scale != 10 || *p_bss != 0 || *p_magic != 0x57415250) {
        std::printf("FAIL: bad initial data values scale=%d bss=%d magic=0x%x\n", *p_scale, *p_bss, *p_magic);
        return 5;
    }

    auto fn_ctor = reinterpret_cast<int (*)()>(dlsym(h, "ctor_vec_sum"));
    auto fn_scale = reinterpret_cast<int (*)(int)>(dlsym(h, "scale_val"));
    auto fn_sum7 = reinterpret_cast<int (*)(int, int, int, int, int, int, int)>(dlsym(h, "sum7"));
    auto fn_mixed = reinterpret_cast<double (*)(int, double, int, double, int)>(dlsym(h, "mixed_abi"));
    auto fn_exc = reinterpret_cast<int (*)(int)>(dlsym(h, "throw_and_catch"));
    auto fn_tls = reinterpret_cast<int (*)(int)>(dlsym(h, "tls_and_threads_test"));
    auto fn_omp = reinterpret_cast<int64_t (*)(int)>(dlsym(h, "omp_sum_in_so"));
    auto fn_sw = reinterpret_cast<int (*)(int)>(dlsym(h, "big_switch"));
    if (!fn_ctor || !fn_scale || !fn_sum7 || !fn_mixed || !fn_exc || !fn_tls || !fn_omp || !fn_sw) {
        std::printf("FAIL: missing exported function symbols\n");
        return 6;
    }

    if (fn_ctor() != 204) {
        std::printf("FAIL: ctor_vec_sum=%d (want 204)\n", fn_ctor());
        return 7;
    }
    if (fn_scale(7) != 70 || *p_bss != 7) {
        std::printf("FAIL: initial scale_val(7)=%d bss=%d\n", fn_scale(7), *p_bss);
        return 8;
    }
    *p_scale = 25; // Host mutates exported .data global!
    if (fn_scale(4) != 100 || *p_bss != 11) {
        std::printf("FAIL: mutated scale_val(4) failed (scale=%d bss=%d)\n", *p_scale, *p_bss);
        return 9;
    }

    // 4. 7-int-arg ABI & mixed int/fp ABI
    int s7 = fn_sum7(1, 2, 3, 4, 5, 6, 7); // 1+4+9+16+25+36+49 = 140
    if (s7 != 140) {
        std::printf("FAIL: sum7=%d (want 140)\n", s7);
        return 10;
    }
    double mx = fn_mixed(3, 1.5, 4, 2.5, 5); // 4.5 + 10 + 5 = 19.5
    if (std::fabs(mx - 19.5) > 1e-12) {
        std::printf("FAIL: mixed_abi=%f (want 19.5)\n", mx);
        return 11;
    }

    // 5. C++ exceptions thrown & caught inside .dylib/.so
    if (fn_exc(21) != 42 || fn_exc(-7) != 1007) {
        std::printf("FAIL: throw_and_catch failed (%d, %d)\n", fn_exc(21), fn_exc(-7));
        return 12;
    }

    // 6. thread_local + std::thread inside .dylib/.so
    if (fn_tls(13) != 1) {
        std::printf("FAIL: tls_and_threads_test failed\n");
        return 13;
    }

    // 7. OpenMP inside .dylib/.so
    int64_t osum = fn_omp(10000);
    if (osum != 50005000LL) {
        std::printf("FAIL: omp_sum_in_so=%lld (want 50005000)\n", (long long)osum);
        return 14;
    }

    // 8. 16-case switch (pure PIC check)
    int sw_sum = 0;
    for (int k = 0; k < 16; ++k) sw_sum += fn_sw(k);
    if (sw_sum != 1424 || fn_sw(99) != -1) {
        std::printf("FAIL: big_switch sum=%d (want 1424)\n", sw_sum);
        return 15;
    }

    // 9. dladdr
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(fn_sum7), &info) == 0 || !info.dli_fname) {
        std::printf("FAIL: dladdr failed\n");
        return 16;
    }

    std::printf("HARDENED_DLOPEN PASS (ctor=204 mutated_scale=25 sum7=140 exc=OK tls+thread=OK omp=50005000 sw=1424 dladdr=%s)\n",
                info.dli_fname);
    dlclose(h);
    return 0;
}
