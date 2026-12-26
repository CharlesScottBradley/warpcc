#include <vector>
#include <algorithm>
#include <cmath>
#include <thread>
#include <atomic>

static int g_ctor_val = 0;
struct Init {
    Init() { g_ctor_val = 1337; }
};
static Init g_init;

extern "C" int get_ctor_val() {
    return g_ctor_val;
}

extern "C" int add_ints(int a, int b) {
    return a + b;
}

extern "C" double sum_sorted_sqrt(const double* data, int n) {
    std::vector<double> v(data, data + n);
    std::sort(v.begin(), v.end());
    double s = 0.0;
    for (double x : v) s += std::sqrt(x);
    return s;
}

extern "C" int threaded_sum(int n) {
    std::atomic<int> acc{0};
    std::thread t1([&]{ for (int i = 1; i <= n / 2; ++i) acc += i; });
    std::thread t2([&]{ for (int i = n / 2 + 1; i <= n; ++i) acc += i; });
    t1.join();
    t2.join();
    return acc.load();
}
