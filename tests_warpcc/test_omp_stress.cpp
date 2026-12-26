// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Perfection-grade OpenMP 4.5 stress & correctness suite for warpcc.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <omp.h>
#include <thread>
#include <vector>

#include "omp_kernel.hpp"

extern int64_t separate_tu_omp_dot(const int64_t* a, const int64_t* b, int n);

#define WARP_CHUNK 7
#define WARP_OMP_FOR _Pragma("omp parallel for reduction(+:p_sum) num_threads(4)")

int main() {
    // 1. Header #pragma omp + #ifdef _OPENMP guard
    if (header_omp_sum(2000) != 2001000LL) {
        std::printf("FAIL: header_omp_sum\n");
        return 1;
    }

    // 2. Dead #if 0 containing bogus pragma must be ignored by preprocessor
#if 0
#pragma omp totally_invalid_directive(1, 2, 3)
    this is not even valid C++!
#endif

    // 3. _Pragma("omp ...") via macro
    int64_t p_sum = 0;
    WARP_OMP_FOR
    for (int i = 1; i <= 1000; ++i) p_sum += i;
    if (p_sum != 500500LL) {
        std::printf("FAIL: _Pragma macro sum=%lld\n", (long long)p_sum);
        return 2;
    }

    // 4. Macro expansion inside clauses + separate TU (-c)
    {
        constexpr int N = 4000;
        std::vector<int64_t> a(N), b(N);
#pragma omp parallel for schedule(dynamic, WARP_CHUNK) num_threads(4)
        for (int i = 0; i < N; ++i) {
            a[i] = i + 1;
            b[i] = 2;
        }
        int64_t dot = separate_tu_omp_dot(a.data(), b.data(), N);
        if (dot != 16004000LL) {
            std::printf("FAIL: separate_tu_omp_dot=%lld (want 16004000)\n", (long long)dot);
            return 3;
        }
    }

    // 5. TRUE lock-free hardware #pragma omp atomic stress test (int64, double, float, read, write, capture)
    {
        int64_t ai = 0;
        int64_t axor = 0;
        double ad = 0.0;
        float af = 0.0f;
        int64_t cap_sum = 0;
        int64_t cap_pre_sum = 0;
        int64_t cap_blk_sum = 0;
        int64_t cap_ctr1 = 0;
        int64_t cap_ctr2 = 0;
        int64_t cap_ctr3 = 0;
        constexpr int N = 40000;
#pragma omp parallel for reduction(+:cap_sum, cap_pre_sum, cap_blk_sum) num_threads(8)
        for (int i = 0; i < N; ++i) {
#pragma omp atomic
            ai++;
#pragma omp atomic update
            ai += 2;
#pragma omp atomic
            axor ^= (int64_t)(i & 15);
#pragma omp atomic
            ad += 1.0;
#pragma omp atomic
            af += 1.0f;
            int64_t old1 = 0;
#pragma omp atomic capture
            old1 = cap_ctr1++;
            cap_sum += old1;
            int64_t nw2 = 0;
#pragma omp atomic capture
            nw2 = ++cap_ctr2;
            cap_pre_sum += nw2;
            int64_t old3 = 0;
#pragma omp atomic capture
            { old3 = cap_ctr3; cap_ctr3 += 3; }
            cap_blk_sum += old3;
        }
        int64_t rd_ai = 0;
#pragma omp atomic read seq_cst
        rd_ai = ai;
        int64_t wr_target = 0;
#pragma omp atomic write release
        wr_target = 123456;
        int64_t ex_old = 0;
#pragma omp atomic capture seq_cst
        { ex_old = wr_target; wr_target = 777; }

        int64_t want_cap1 = (int64_t)N * (N - 1) / 2;
        int64_t want_cap2 = (int64_t)N * (N + 1) / 2;
        int64_t want_cap3 = 3LL * want_cap1;
        if (rd_ai != 3LL * N || axor != 0 || ad != (double)N || af != (float)N
            || cap_sum != want_cap1 || cap_pre_sum != want_cap2 || cap_blk_sum != want_cap3
            || ex_old != 123456 || wr_target != 777) {
            std::printf("FAIL: atomic stress rd_ai=%lld ad=%.1f af=%.1f cap=%lld/%lld/%lld ex=%lld/%lld\n",
                        (long long)rd_ai, ad, (double)af, (long long)cap_sum, (long long)cap_pre_sum,
                        (long long)cap_blk_sum, (long long)ex_old, (long long)wr_target);
            return 4;
        }
    }

    // 6. collapse(2) and collapse(3)
    {
        int64_t c2 = 0;
#pragma omp parallel for collapse(2) reduction(+:c2) schedule(dynamic, 5) num_threads(4)
        for (int i = 0; i < 40; ++i)
            for (int j = 0; j < 30; ++j)
                c2 += i * 30 + j;
        if (c2 != 1200LL * 1199 / 2) {
            std::printf("FAIL: collapse(2) c2=%lld\n", (long long)c2);
            return 5;
        }

        int64_t c3 = 0;
#pragma omp parallel for collapse(3) reduction(+:c3) num_threads(4)
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 7; ++j) {
                for (int k = 0; k < 6; ++k) {
                    c3 += (i * 7 + j) * 6 + k + 1;
                }
            }
        }
        if (c3 != 336LL * 337 / 2) {
            std::printf("FAIL: collapse(3) c3=%lld\n", (long long)c3);
            return 6;
        }
    }

    // 7. lastprivate + combined firstprivate/lastprivate
    {
        int last_v = -1;
        int fl_v = 100;
#pragma omp parallel for lastprivate(last_v) firstprivate(fl_v) lastprivate(fl_v) num_threads(4)
        for (int i = 0; i < 100; ++i) {
            last_v = i * 3 + 1;
            fl_v = fl_v + 1; // outer fl_v was 100, wait: inside thread it's mutated per iter, check final >= 101
            if (i == 99) fl_v = 999;
        }
        if (last_v != 298 || fl_v != 999) {
            std::printf("FAIL: lastprivate last_v=%d fl_v=%d\n", last_v, fl_v);
            return 7;
        }
    }

    // 8. #pragma omp parallel sections / section + reduction + lastprivate
    {
        int sec_sum = 0;
        int sec_last = 0;
#pragma omp parallel sections reduction(+:sec_sum) lastprivate(sec_last) num_threads(4)
        {
#pragma omp section
            { sec_sum += 10; sec_last = 1; }
#pragma omp section
            { sec_sum += 20; sec_last = 2; }
#pragma omp section
            { sec_sum += 30; sec_last = 3; }
#pragma omp section
            { sec_sum += 40; sec_last = 4; }
        }
        if (sec_sum != 100 || sec_last != 4) {
            std::printf("FAIL: sections sum=%d last=%d\n", sec_sum, sec_last);
            return 8;
        }
    }

    // 9. schedule(runtime) across static/dynamic/guided
    for (omp_sched_t kind : {omp_sched_static, omp_sched_dynamic, omp_sched_guided}) {
        omp_set_schedule(kind, 5);
        omp_sched_t got_k = omp_sched_auto;
        int got_c = -1;
        omp_get_schedule(&got_k, &got_c);
        if (got_k != kind || got_c != 5) {
            std::printf("FAIL: omp_get_schedule mismatch\n");
            return 9;
        }
        int64_t rsum = 0;
#pragma omp parallel for schedule(runtime) reduction(+:rsum) num_threads(4)
        for (int i = 1; i <= 500; ++i) rsum += i;
        if (rsum != 125250LL) {
            std::printf("FAIL: schedule(runtime) kind=%d sum=%lld\n", (int)kind, (long long)rsum);
            return 10;
        }
    }

    // 10. Race-free dynamic work ring stress test (>256 wraparound with nowait!)
    {
        constexpr int ITERS = 320;
        constexpr int M = 64;
        std::vector<int> hits(ITERS * M, 0);
#pragma omp parallel num_threads(8)
        {
            for (int iter = 0; iter < ITERS; ++iter) {
#pragma omp for schedule(dynamic, 2) nowait
                for (int j = 0; j < M; ++j) {
                    hits[iter * M + j] += 1;
                }
            }
        }
        for (int k = 0; k < ITERS * M; ++k) {
            if (hits[k] != 1) {
                std::printf("FAIL: work ring race at k=%d hits=%d\n", k, hits[k]);
                return 11;
            }
        }
    }

    // 11. 10,000-barrier stress test + braceless nested parallel/for + logical reductions
    {
        int bar_total = 0;
#pragma omp parallel num_threads(4)
        {
            for (int b = 0; b < 10000; ++b) {
#pragma omp barrier
            }
#pragma omp atomic
            bar_total++;
        }
        if (bar_total != 4) {
            std::printf("FAIL: 10k barrier bar_total=%d\n", bar_total);
            return 12;
        }

        int64_t bsum = 0;
#pragma omp parallel num_threads(4)
#pragma omp for reduction(+:bsum)
        for (int i = 1; i <= 200; ++i) bsum += i;
        if (bsum != 20100LL) {
            std::printf("FAIL: braceless parallel+for bsum=%lld\n", (long long)bsum);
            return 13;
        }

        bool all_pos = true, any_big = false;
#pragma omp parallel for reduction(&&:all_pos) reduction(||:any_big) num_threads(4)
        for (int i = 1; i <= 100; ++i) {
            all_pos = all_pos && (i > 0);
            any_big = any_big || (i == 99);
        }
        if (!all_pos || !any_big) {
            std::printf("FAIL: logical reductions all_pos=%d any_big=%d\n", (int)all_pos, (int)any_big);
            return 14;
        }
    }

    // 12. OpenMP 4.5 query APIs
    {
        int q_ok = 1;
        if (omp_get_level() != 0 || omp_get_active_level() != 0 || omp_get_team_size(0) != 1
            || omp_get_ancestor_thread_num(0) != 0 || omp_get_thread_limit() < 1)
            q_ok = 0;
#pragma omp parallel num_threads(4) reduction(&:q_ok)
        {
            int ok = (omp_get_level() == 1 && omp_get_active_level() == 1 && omp_get_team_size(1) == 4
                      && omp_get_ancestor_thread_num(1) == omp_get_thread_num()
                      && omp_get_ancestor_thread_num(0) == 0 && omp_get_team_size(0) == 1)
                ? 1
                : 0;
            q_ok &= ok;
        }
        if (!q_ok) {
            std::printf("FAIL: OpenMP 4.5 query APIs\n");
            return 15;
        }
    }

    // 13. 8 concurrent outer std::threads entering #pragma omp parallel for
    {
        std::vector<std::thread> threads;
        std::vector<int64_t> results(8, 0);
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&, t] {
                int64_t local_sum = 0;
#pragma omp parallel for reduction(+:local_sum) num_threads(4)
                for (int i = 1; i <= 500 + t * 10; ++i) local_sum += i;
                results[t] = local_sum;
            });
        }
        for (auto& th : threads) th.join();
        for (int t = 0; t < 8; ++t) {
            int64_t n = 500 + t * 10;
            if (results[t] != n * (n + 1) / 2) {
                std::printf("FAIL: concurrent outer thread %d got %lld\n", t, (long long)results[t]);
                return 16;
            }
        }
    }

    std::printf("OMP_STRESS PASS (all 13 OpenMP 4.5 perfection stress tests passed)\n");
    return 0;
}
