#include <omp.h>
extern "C" double omp_dot(const double* a, const double* b, int n) {
    double s = 0.0;
    #pragma omp parallel for reduction(+:s)
    for (int i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}
