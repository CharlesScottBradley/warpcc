// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Regression test for single-threaded shared libraries (no std::thread / OpenMP):
// exercises TLS-backed __ftl_malloc (including 16 KiB size class), stdio fopen/fprintf,
// errno, and a thread_local variable when loaded by a host process (Python ctypes).

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static thread_local int g_st_tls = 41;

extern "C" int single_threaded_io_and_alloc(const char* path, int n) {
    g_st_tls += 1;
    // Exercise both small and 16 KiB+ allocator paths inside a single-threaded dylib/so
    void* big = std::malloc(16384);
    if (!big) return -1;
    std::memset(big, 0x5A, 16384);
    std::vector<int> v(static_cast<std::size_t>(n), 3);
    int sum = 0;
    for (int x : v) sum += x;
    std::free(big);

    errno = 0;
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return -2;
    std::fprintf(f, "{\"tls\":%d,\"sum\":%d}\n", g_st_tls, sum);
    std::fclose(f);
    return g_st_tls * 1000 + sum;
}
