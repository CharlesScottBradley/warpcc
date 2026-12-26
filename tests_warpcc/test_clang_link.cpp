#include <cstdio>
#include <cmath>
extern "C" {
    int get_ctor_val();
    int add_ints(int, int);
    double sum_sorted_sqrt(const double*, int);
    int threaded_sum(int);
}
int main() {
    double a[4] = {16.0, 4.0, 9.0, 1.0};
    if (get_ctor_val() != 1337 || add_ints(19, 23) != 42 || std::fabs(sum_sorted_sqrt(a, 4) - 10.0) > 1e-9 || threaded_sum(100) != 5050) return 1;
    std::printf("PASS_CLANG_DIRECT_LINK\n");
    return 0;
}
