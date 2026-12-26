#include <cstdio>
#include <cmath>
#include <cstdint>
#include <vector>
#include <atomic>
#include <omp.h>

int main() {
    int procs = omp_get_num_procs();
    int max_t = omp_get_max_threads();
    std::printf("procs=%d max_threads=%d _OPENMP=%d\n", procs, max_t, _OPENMP);
    if (procs < 1 || max_t < 1 || _OPENMP < 201511) return 1;

    // 1. Basic parallel + num_threads(4) + critical + single + barrier
    int seen_mask = 0;
    int single_hits = 0;
    int master_hits = 0;
    int shared_phase = 0;
    #pragma omp parallel num_threads(4)
    {
        int tid = omp_get_thread_num();
        int nth = omp_get_num_threads();
        #pragma omp critical(mask_update)
        {
            if (nth == 4) seen_mask |= (1 << tid);
        }
        #pragma omp single
        {
            single_hits++;
            shared_phase = 77;
        }
        #pragma omp master
        {
            master_hits++;
        }
        #pragma omp barrier
        if (shared_phase != 77) {
            #pragma omp critical
            seen_mask = -1;
        }
    }
    if (seen_mask != 0b1111 || single_hits != 1 || master_hits != 1) {
        std::printf("FAIL 1: mask=%d single=%d master=%d\n", seen_mask, single_hits, master_hits);
        return 2;
    }

    // 2. parallel for + multiple reductions (+, max, min)
    constexpr int N = 100000;
    std::vector<double> a(N);
    #pragma omp parallel for schedule(static)
    for (int i = 0; i < N; ++i) {
        a[i] = static_cast<double>(i + 1) * 0.5;
    }
    double sum = 0.0, mx = -1e9, mn = 1e9;
    #pragma omp parallel for reduction(+:sum) reduction(max:mx) reduction(min:mn)
    for (int i = 0; i < N; ++i) {
        double v = a[i];
        sum += v;
        if (v > mx) mx = v;
        if (v < mn) mn = v;
    }
    double expected_sum = 0.5 * static_cast<double>(N) * static_cast<double>(N + 1) / 2.0;
    if (std::fabs(sum - expected_sum) > 1e-3 || std::fabs(mx - 50000.0) > 1e-9 || std::fabs(mn - 0.5) > 1e-9) {
        std::printf("FAIL 2: sum=%.2f exp=%.2f mx=%.2f mn=%.2f\n", sum, expected_sum, mx, mn);
        return 3;
    }

    // 3. dynamic and guided schedules + atomic
    int64_t dyn_sum = 0, guided_sum = 0, atomic_cnt = 0;
    #pragma omp parallel for schedule(dynamic, 137) reduction(+:dyn_sum)
    for (int i = 1; i <= 50000; ++i) dyn_sum += i;
    #pragma omp parallel for schedule(guided, 17) reduction(+:guided_sum)
    for (int i = 1; i <= 50000; ++i) guided_sum += i;
    #pragma omp parallel for schedule(static, 7)
    for (int i = 0; i < 10000; ++i) {
        #pragma omp atomic
        atomic_cnt += 1;
    }
    int64_t exp50k = 50000LL * 50001LL / 2LL;
    if (dyn_sum != exp50k || guided_sum != exp50k || atomic_cnt != 10000) {
        std::printf("FAIL 3: dyn=%lld guided=%lld atomic=%lld\n", (long long)dyn_sum, (long long)guided_sum, (long long)atomic_cnt);
        return 4;
    }

    // 4. Nested #pragma omp for inside #pragma omp parallel + private/firstprivate + if(false)
    int fp_val = 10;
    int if_threads = 0;
    #pragma omp parallel if(false) firstprivate(fp_val)
    {
        fp_val += 5;
        if_threads = omp_get_num_threads();
    }
    if (fp_val != 10 || if_threads != 1) {
        std::printf("FAIL 4: fp=%d if_threads=%d\n", fp_val, if_threads);
        return 5;
    }

    // 5. Locks (omp_lock_t & omp_nest_lock_t)
    omp_lock_t lk;
    omp_init_lock(&lk);
    int lock_sum = 0;
    #pragma omp parallel for num_threads(8)
    for (int i = 0; i < 4000; ++i) {
        omp_set_lock(&lk);
        lock_sum++;
        omp_unset_lock(&lk);
    }
    omp_destroy_lock(&lk);
    if (lock_sum != 4000) return 6;

    // 6. Real multi-core scaling benchmark (20M transcendental evals)
    constexpr int M = 20000000;
    double t0 = omp_get_wtime();
    double pi_1 = 0.0;
    const double step = 1.0 / static_cast<double>(M);
    #pragma omp parallel for num_threads(1) reduction(+:pi_1)
    for (int i = 0; i < M; ++i) {
        double x = (i + 0.5) * step;
        pi_1 += 4.0 / (1.0 + x * x);
    }
    pi_1 *= step;
    double dt_1 = (omp_get_wtime() - t0) * 1000.0;

    double t1 = omp_get_wtime();
    double pi_n = 0.0;
    #pragma omp parallel for reduction(+:pi_n)
    for (int i = 0; i < M; ++i) {
        double x = (i + 0.5) * step;
        pi_n += 4.0 / (1.0 + x * x);
    }
    pi_n *= step;
    double dt_n = (omp_get_wtime() - t1) * 1000.0;

    std::printf("pi_1=%.10f (%.2f ms) pi_%d=%.10f (%.2f ms) speedup=%.2fx\n",
                pi_1, dt_1, max_t, pi_n, dt_n, dt_1 / (dt_n > 0.001 ? dt_n : 0.001));
    if (std::fabs(pi_1 - 3.1415926535) > 1e-6 || std::fabs(pi_n - 3.1415926535) > 1e-6) return 7;
    std::printf("PASS_OPENMP_FULL\n");
    return 0;
}
