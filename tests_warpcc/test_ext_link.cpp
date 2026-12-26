#include <cstdio>
#include <cmath>
extern "C" {
    double clang_dot(const double* a, const double* b, int n);
    int get_ctor_val();
    int threaded_sum(int n);
}
int main() {
    double a[3] = {1.0, 2.0, 3.0}, b[3] = {4.0, 5.0, 6.0};
    double d = clang_dot(a, b, 3);
    int c = get_ctor_val();
    int s = threaded_sum(100);
    if (std::fabs(d - 32.0) > 1e-9 || c != 1337 || s != 5050) return 1;
    std::printf("PASS_EXT_DYLIB_LINK dot=%.1f ctor=%d threaded=%d\n", d, c, s);
    return 0;
}
