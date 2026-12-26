#include <cstdio>
#include <cmath>
#include <dlfcn.h>

int main(int argc, char** argv) {
    const char* libpath = argc > 1 ? argv[1] : "./tests_warpcc/libmath_cpp.dylib";
    void* h = dlopen(libpath, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        std::printf("dlopen failed: %s\n", dlerror());
        return 1;
    }
    auto get_ctor = reinterpret_cast<int(*)()>(dlsym(h, "get_ctor_val"));
    auto add_ints = reinterpret_cast<int(*)(int, int)>(dlsym(h, "add_ints"));
    auto sum_sqrt = reinterpret_cast<double(*)(const double*, int)>(dlsym(h, "sum_sorted_sqrt"));
    auto th_sum   = reinterpret_cast<int(*)(int)>(dlsym(h, "threaded_sum"));
    if (!get_ctor || !add_ints || !sum_sqrt || !th_sum) {
        std::printf("dlsym failed: %s\n", dlerror());
        return 2;
    }
    int c = get_ctor();
    int s = add_ints(19, 23);
    double arr[4] = {16.0, 4.0, 9.0, 1.0};
    double sq = sum_sqrt(arr, 4);
    int ts = th_sum(100);
    std::printf("ctor=%d add=%d sqrt_sum=%.1f threaded=%d\n", c, s, sq, ts);
    if (c != 1337 || s != 42 || std::fabs(sq - 10.0) > 1e-9 || ts != 5050) return 3;
    if (dlclose(h) != 0) return 4;
    std::printf("PASS_MACOS_DYLIB_DLOPEN\n");
    return 0;
}
