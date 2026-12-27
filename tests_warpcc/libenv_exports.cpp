// MIT License, see LICENSE
// Shared library for check_env_exports.py: the host's environment, and exports that are not possible.

#include <cstdint>
#include <cstdlib>

struct Pair {
    double a, b;
};

extern "C" {
// 1 if the variable has this value, 0 if it has another one, -1 if it is not set
int env_is(const char* name, const char* value) {
    const char* v = std::getenv(name);
    if (!v) return -1;
    while (*v && *v == *value) ++v, ++value;
    return *v == *value;
}
int env_set(const char* name, const char* value) { return setenv(name, value, 1); }
int env_unset(const char* name) { return unsetenv(name); }

// Not exported, each with a warning
double by_value(Pair x) { return x.a + x.b; }
Pair returns_struct(double a) { return {a, a}; }
int takes_callback(int (*f)(int)) { return f != nullptr; }
int variadic(int n, ...) { return n; }

// Not meant to be exported: no warning
static double internal(Pair x) { return x.a; }
double uses_internal(double a) { return internal({a, 0}); }
}
double cxx_linkage(Pair x) { return x.b; }
