// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Dynamic executable combining -lz + dlopen + thread_local + std::thread + OpenMP!
// On Linux, proves indirect_linux_tls preserves glibc's TCB while FTLC TLS/OpenMP/std::thread all work.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <omp.h>
#include <thread>
#include <vector>

extern "C" {
unsigned long crc32(unsigned long crc, const unsigned char* buf, unsigned int len);
const char* zlibVersion(void);
}

thread_local int g_tl_counter = 50;

int main(int argc, char** argv) {
    const char* lib_path = argc > 1 ? argv[1] : nullptr;

    // 1. External dynamic library call (-lz)
    const char* ver = zlibVersion();
    const char* msg = "warpcc dynamic exe + TLS + OpenMP + zlib";
    unsigned long c1 = crc32(0L, reinterpret_cast<const unsigned char*>(msg), static_cast<unsigned int>(std::strlen(msg)));
    if (!ver || c1 == 0) {
        std::printf("FAIL: zlib failed\n");
        return 1;
    }

    // 2. Main-thread TLS + std::thread TLS
    g_tl_counter += 7;
    int child_tl = 0;
    std::thread th([&] {
        g_tl_counter += 23;
        child_tl = g_tl_counter;
    });
    th.join();
    if (g_tl_counter != 57 || child_tl != 73) {
        std::printf("FAIL: TLS mismatch main=%d child=%d\n", g_tl_counter, child_tl);
        return 2;
    }

    // 3. OpenMP parallel reduction inside dynamic exe
    int64_t sum = 0;
#pragma omp parallel for reduction(+:sum) num_threads(4)
    for (int i = 1; i <= 5000; ++i) sum += i;
    if (sum != 12502500LL) {
        std::printf("FAIL: omp sum=%lld\n", (long long)sum);
        return 3;
    }

    // 4. Optional dlopen inside the same dynamic exe
    if (lib_path) {
        void* h = dlopen(lib_path, RTLD_NOW);
        if (!h) {
            std::printf("FAIL: dlopen(%s): %s\n", lib_path, dlerror());
            return 4;
        }
        auto fn_omp = reinterpret_cast<int64_t (*)(int)>(dlsym(h, "omp_sum_in_so"));
        if (!fn_omp || fn_omp(1000) != 500500LL) {
            std::printf("FAIL: omp_sum_in_so inside dynamic exe failed\n");
            return 5;
        }
        dlclose(h);
    }

    // 5. Repeat zlib call after threads/OpenMP/dlopen to confirm glibc TCB is intact
    unsigned long c2 = crc32(0L, reinterpret_cast<const unsigned char*>(msg), static_cast<unsigned int>(std::strlen(msg)));
    if (c1 != c2) {
        std::printf("FAIL: crc32 changed after threads/omp\n");
        return 6;
    }

    std::printf("DYN_OMP_COMBO PASS (zlib=%s crc=0x%lx tl=%d/%d omp=%lld)\n",
                ver, c1, g_tl_counter, child_tl, (long long)sum);
    return 0;
}
