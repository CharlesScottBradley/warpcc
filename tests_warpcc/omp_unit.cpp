// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Separate translation unit compiled with `-fopenmp -c` and linked later.

#include <cstdint>

int64_t separate_tu_omp_dot(const int64_t* a, const int64_t* b, int n) {
    int64_t s = 0;
#pragma omp parallel for reduction(+:s) schedule(guided, 4) num_threads(4)
    for (int i = 0; i < n; ++i) {
        s += a[i] * b[i];
    }
    return s;
}
