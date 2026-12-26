// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Header containing #pragma omp directives to test post-preprocess #include handling.

#pragma once
#include <cstdint>

inline int64_t header_omp_sum(int n) {
    int64_t s = 0;
#ifdef _OPENMP
#pragma omp parallel for reduction(+:s) num_threads(4)
#endif
    for (int i = 1; i <= n; ++i) {
        s += i;
    }
    return s;
}
