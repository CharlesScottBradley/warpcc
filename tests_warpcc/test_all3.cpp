#include <cstdio>
#include <cmath>
#include <vector>
extern "C" double omp_dot(const double* a, const double* b, int n);
extern "C" const char* zlibVersion();
int main() {
    constexpr int N = 100000;
    std::vector<double> a(N, 2.0), b(N, 3.0);
    double d = omp_dot(a.data(), b.data(), N);
    if (std::fabs(d - 600000.0) > 1e-6) return 1;
    std::printf("PASS_ALL3_COMBO omp_dot=%.1f zlib=%s\n", d, zlibVersion());
    return 0;
}
