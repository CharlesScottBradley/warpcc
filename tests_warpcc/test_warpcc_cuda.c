/* MIT License, see LICENSE
 * Copyright (c) 2026 Charles Scott Bradley
 *
 * C ABI verification test for libwarpcc_cuda + warpcc-ptx --ptx-server zygote.
 * Runs on any Linux host (CPU-only CI or GPU nodes; does not require libcuda).
 */

#include "warpcc_cuda.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static const char* kSaxpyCu =
    "extern \"C\" __global__ void saxpy(int n, float a, const float* __restrict__ x, float* __restrict__ y) {\n"
    "    int i = blockIdx.x * blockDim.x + threadIdx.x;\n"
    "    if (i < n) y[i] = a * x[i] + y[i];\n"
    "}\n";

static const char* kReduceCu =
    "typedef unsigned long long wu64;\n"
    "extern \"C\" __global__ void reduce_sum(wu64 n, const wu64* __restrict__ a, wu64* __restrict__ out) {\n"
    "    wu64 idx = (wu64)blockIdx.x * blockDim.x + threadIdx.x;\n"
    "    wu64 stride = (wu64)gridDim.x * blockDim.x;\n"
    "    wu64 acc = 0;\n"
    "    for (wu64 i = idx; i < n; i += stride) acc += a[i];\n"
    "    for (int off = 16; off > 0; off >>= 1) acc += __shfl_down_sync(0xffffffffu, acc, off);\n"
    "    if ((threadIdx.x & 31) == 0) atomicAdd(out, acc);\n"
    "}\n";

typedef struct ThreadArg {
    WarpccCudaCtx* ctx;
    uint32_t sm;
    int id;
    int ok;
} ThreadArg;

static void* worker_thread(void* arg) {
    ThreadArg* ta = (ThreadArg*)arg;
    for (int iter = 0; iter < 3; ++iter) {
        char* ptx = NULL;
        size_t ptx_len = 0;
        char* diag = NULL;
        int rc = warpcc_cuda_compile_ptx(
            ta->ctx, kReduceCu, strlen(kReduceCu), ta->sm, 0, &ptx, &ptx_len, &diag);
        if (rc != 0 || !ptx || ptx_len == 0 || strstr(ptx, ".visible .entry reduce_sum") == NULL) {
            fprintf(stderr, "thread %d iter %d failed rc=%d diag=%s\n", ta->id, iter, rc, diag ? diag : "");
            warpcc_cuda_free(ptx);
            warpcc_cuda_free(diag);
            ta->ok = 0;
            return NULL;
        }
        warpcc_cuda_free(ptx);
        warpcc_cuda_free(diag);
    }
    ta->ok = 1;
    return NULL;
}

int main(int argc, char** argv) {
    const char* ptx_bin = (argc > 1) ? argv[1] : "./build/warpcc-ptx";
    assert(warpcc_cuda_abi_version() == WARPCC_CUDA_ABI_VERSION);

    WarpccCudaOpts opts;
    warpcc_cuda_opts_init(&opts);
    opts.warpcc_ptx_bin = ptx_bin;
    opts.max_workers = 2;

    char* err = NULL;
    WarpccCudaCtx* ctx = warpcc_cuda_create(&opts, &err);
    if (!ctx) {
        fprintf(stderr, "warpcc_cuda_create failed: %s\n", err ? err : "(null)");
        warpcc_cuda_free(err);
        return 1;
    }

    /* 1. Multi-SM compilation (sm_80, sm_90, sm_100, sm_121) + latency measurement */
    const uint32_t sms[] = {80u, 90u, 100u, 121u};
    for (size_t i = 0; i < sizeof(sms) / sizeof(sms[0]); ++i) {
        char* ptx = NULL;
        size_t len = 0;
        char* diag = NULL;
        double t0 = now_ms();
        int rc = warpcc_cuda_compile_ptx(
            ctx, kSaxpyCu, strlen(kSaxpyCu), sms[i],
            (i == 3) ? (WARPCC_CUDA_FLAG_FAST_MATH | WARPCC_CUDA_FLAG_FTZ) : 0u,
            &ptx, &len, &diag);
        double dt = now_ms() - t0;
        if (rc != 0 || !ptx || len == 0) {
            fprintf(stderr, "sm_%u failed rc=%d diag=%s\n", sms[i], rc, diag ? diag : "");
            return 1;
        }
        char target_tag[32];
        snprintf(target_tag, sizeof(target_tag), ".target sm_%u", sms[i]);
        assert(strstr(ptx, target_tag) != NULL);
        assert(strstr(ptx, ".visible .entry saxpy") != NULL);
        assert(strstr(ptx, "fma.rn.f32") != NULL || strstr(ptx, "fma.rn.ftz.f32") != NULL);
        printf("[PASS] sm_%u PTX emitted via zygote (%zu bytes, %.2f ms)\n", sms[i], len, dt);
        warpcc_cuda_free(ptx);
        warpcc_cuda_free(diag);
    }

    /* 2. Syntax error returns non-zero with diagnostic and keeps worker healthy */
    {
        const char* bad = "__global__ void broken( { int x = ; }\n";
        char* ptx = NULL;
        size_t len = 0;
        char* diag = NULL;
        int rc = warpcc_cuda_compile_ptx(ctx, bad, strlen(bad), 121u, 0u, &ptx, &len, &diag);
        assert(rc != 0);
        assert(ptx == NULL && len == 0);
        assert(diag != NULL && strlen(diag) > 0);
        printf("[PASS] syntax error rejected cleanly (rc=%d, diag_bytes=%zu)\n", rc, strlen(diag));
        warpcc_cuda_free(diag);
    }

    /* 3. Out-of-range sm_arch rejected before IPC */
    {
        char* ptx = NULL;
        size_t len = 0;
        char* diag = NULL;
        int rc = warpcc_cuda_compile_ptx(ctx, kSaxpyCu, strlen(kSaxpyCu), 50u, 0u, &ptx, &len, &diag);
        assert(rc != 0 && ptx == NULL && diag != NULL);
        printf("[PASS] invalid sm_50 rejected cleanly (rc=%d)\n", rc);
        warpcc_cuda_free(diag);
    }

    /* 4. 4-thread concurrent compilation across 2-worker zygote pool */
    {
        pthread_t th[4];
        ThreadArg ta[4];
        double t0 = now_ms();
        for (int i = 0; i < 4; ++i) {
            ta[i].ctx = ctx;
            ta[i].sm = sms[i];
            ta[i].id = i;
            ta[i].ok = 0;
            assert(pthread_create(&th[i], NULL, worker_thread, &ta[i]) == 0);
        }
        for (int i = 0; i < 4; ++i) {
            pthread_join(th[i], NULL);
            assert(ta[i].ok == 1);
        }
        printf("[PASS] 4 threads x 3 concurrent PTX compiles passed in %.2f ms\n", now_ms() - t0);
    }

    warpcc_cuda_destroy(ctx);
    printf("ALL LIBWARPCC_CUDA TESTS PASSED\n");
    return 0;
}
