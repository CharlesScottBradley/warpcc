// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Comprehensive ARM64 ccmp preservation, branch combining, unsigned range-check fusion, and trap-safety tests.

#include <climits>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace {

uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

// Mirrors TPC-H Q12 inner predicate (2-way OR + multi-column AND + date range).
[[gnu::noinline]] int q12_pred(int32_t mode, int32_t ship, int32_t commit, int32_t receipt) {
    if ((mode == 1 || mode == 6) && commit < receipt && ship < commit && receipt >= 8766 && receipt < 9131)
        return 1;
    return 0;
}

// 4-way AND and 4-way OR chains.
[[gnu::noinline]] int chain4_and(int a, int b, int c, int d) {
    if (a > 0 && b < 10 && c == 3 && d != 7) return 11;
    return 22;
}

[[gnu::noinline]] int chain4_or(int a, int b, int c, int d) {
    if (a == 1 || b == 2 || c == 5 || d == 9) return 33;
    return 44;
}

// Mixed AND/OR chain.
[[gnu::noinline]] int chain_mixed(int a, int b, int c) {
    if ((a == 1 || a == 6) && b >= 100 && b <= 200 && c != 0) return 55;
    return 66;
}

// Double range in one conjunction.
[[gnu::noinline]] int double_range(int32_t x, int32_t y) {
    if (x >= 8766 && x < 9131 && y >= -500 && y <= 500) return 1;
    return 0;
}

// Signed 32-bit boundary range checks (must be 100% overflow-free at INT32_MIN/INT32_MAX).
[[gnu::noinline]] int s32_range_lo_min(int32_t x) {
    return (x >= INT32_MIN && x <= 5) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_hi_max(int32_t x) {
    return (x >= -5 && x <= INT32_MAX) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_full(int32_t x) {
    return (x >= INT32_MIN && x <= INT32_MAX) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_single(int32_t x) {
    return (x >= 42 && x <= 42) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_empty(int32_t x) {
    return (x >= 10 && x < 5) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_or(int32_t x) {
    return (x < -100 || x > 100) ? 1 : 0;
}
[[gnu::noinline]] int s32_range_or_min(int32_t x) {
    return (x < INT32_MIN + 2 || x > 10) ? 1 : 0;
}

// Unsigned 32-bit range checks.
[[gnu::noinline]] int u32_range_mid(uint32_t x) {
    return (x >= 1000U && x < 2000U) ? 1 : 0;
}
[[gnu::noinline]] int u32_range_top(uint32_t x) {
    return (x >= 0xFFFFFFF0U && x <= 0xFFFFFFFFU) ? 1 : 0;
}
[[gnu::noinline]] int u32_range_or(uint32_t x) {
    return (x < 10U || x >= 0xFFFFFFF0U) ? 1 : 0;
}

// Signed and unsigned 64-bit boundary range checks.
[[gnu::noinline]] int s64_range_lo_min(int64_t x) {
    return (x >= INT64_MIN && x <= 100LL) ? 1 : 0;
}
[[gnu::noinline]] int s64_range_hi_max(int64_t x) {
    return (x >= -100LL && x <= INT64_MAX) ? 1 : 0;
}
[[gnu::noinline]] int s64_range_or(int64_t x) {
    return (x < -1000000000000LL || x > 1000000000000LL) ? 1 : 0;
}
[[gnu::noinline]] int u64_range_top(uint64_t x) {
    return (x >= 0xFFFFFFFFFFFFFF00ULL && x <= 0xFFFFFFFFFFFFFFFFULL) ? 1 : 0;
}

// Trap-safety tests: combine_ccmp_branches MUST NEVER speculate Loads or Div/Rem!
struct Node {
    int val;
    int next_val;
};

[[gnu::noinline]] int safe_null_load(const Node* p, int k) {
    if (p != nullptr && p->val == k) return 1;
    return 0;
}

[[gnu::noinline]] int safe_bounds_load(const int* arr, int n, int idx) {
    if (idx >= 0 && idx < n && arr[idx] == 77) return 1;
    return 0;
}

[[gnu::noinline]] int safe_div_guard(int a, int d) {
    if (d != 0 && !(a == INT32_MIN && d == -1) && (a / d) > 3) return 1;
    return 0;
}

} // namespace

int main() {
    uint64_t h = 0xcbf29ce484222325ULL;

    // 1. Q12 predicate and multi-way chains
    const int modes[] = {0, 1, 2, 6, 7};
    const int dates[] = {8765, 8766, 8900, 9130, 9131};
    for (int m : modes)
        for (int s : dates)
            for (int c : dates)
                for (int r : dates)
                    h = mix64(h, uint64_t(q12_pred(m, s, c, r)));

    for (int a = -1; a <= 7; ++a)
        for (int b = -1; b <= 11; b += 3)
            for (int c = 0; c <= 6; ++c)
                for (int d = 6; d <= 10; ++d) {
                    h = mix64(h, uint64_t(chain4_and(a, b, c, d)));
                    h = mix64(h, uint64_t(chain4_or(a, b, c, d)));
                }

    for (int a : {0, 1, 5, 6})
        for (int b : {99, 100, 150, 200, 201})
            for (int c : {0, 1})
                h = mix64(h, uint64_t(chain_mixed(a, b, c)));

    for (int32_t x : {INT32_MIN, 8765, 8766, 9130, 9131, INT32_MAX})
        for (int32_t y : {INT32_MIN, -501, -500, 0, 500, 501, INT32_MAX})
            h = mix64(h, uint64_t(double_range(x, y)));

    // 2. Signed 32-bit boundary values
    const int32_t s32_vals[] = {
        INT32_MIN, INT32_MIN + 1, INT32_MIN + 2, INT32_MIN + 3,
        -101, -100, -99, -6, -5, -4, -1, 0, 1, 4, 5, 6, 9, 10, 11,
        41, 42, 43, 99, 100, 101, INT32_MAX - 1, INT32_MAX
    };
    for (int32_t x : s32_vals) {
        int r1 = s32_range_lo_min(x);
        int r2 = s32_range_hi_max(x);
        int r3 = s32_range_full(x);
        int r4 = s32_range_single(x);
        int r5 = s32_range_empty(x);
        int r6 = s32_range_or(x);
        int r7 = s32_range_or_min(x);
        if (r1 != (x <= 5) || r2 != (x >= -5) || r3 != 1 || r4 != (x == 42) || r5 != 0
            || r6 != (x < -100 || x > 100) || r7 != (x < INT32_MIN + 2 || x > 10)) {
            std::printf("S32 RANGE FAIL x=%d\n", x);
            return 1;
        }
        h = mix64(h, uint64_t((r1 << 6) | (r2 << 5) | (r3 << 4) | (r4 << 3) | (r5 << 2) | (r6 << 1) | r7));
    }

    // 3. Unsigned 32-bit boundary values
    const uint32_t u32_vals[] = {0U, 1U, 9U, 10U, 999U, 1000U, 1999U, 2000U, 0x7FFFFFFFU, 0x80000000U, 0xFFFFFFEFU, 0xFFFFFFF0U, 0xFFFFFFFFU};
    for (uint32_t x : u32_vals) {
        int r1 = u32_range_mid(x);
        int r2 = u32_range_top(x);
        int r3 = u32_range_or(x);
        if (r1 != (x >= 1000U && x < 2000U) || r2 != (x >= 0xFFFFFFF0U) || r3 != (x < 10U || x >= 0xFFFFFFF0U)) {
            std::printf("U32 RANGE FAIL x=%u\n", x);
            return 1;
        }
        h = mix64(h, uint64_t((r1 << 2) | (r2 << 1) | r3));
    }

    // 4. 64-bit boundary values
    const int64_t s64_vals[] = {
        INT64_MIN, INT64_MIN + 1, -1000000000001LL, -1000000000000LL, -101LL, -100LL, -1LL, 0LL, 1LL,
        100LL, 101LL, 1000000000000LL, 1000000000001LL, INT64_MAX - 1, INT64_MAX
    };
    for (int64_t x : s64_vals) {
        int r1 = s64_range_lo_min(x);
        int r2 = s64_range_hi_max(x);
        int r3 = s64_range_or(x);
        if (r1 != (x <= 100LL) || r2 != (x >= -100LL) || r3 != (x < -1000000000000LL || x > 1000000000000LL)) {
            std::printf("S64 RANGE FAIL x=%lld\n", static_cast<long long>(x));
            return 1;
        }
        h = mix64(h, uint64_t((r1 << 2) | (r2 << 1) | r3));
    }

    const uint64_t u64_vals[] = {0ULL, 1ULL, 0x8000000000000000ULL, 0xFFFFFFFFFFFFFEFFULL, 0xFFFFFFFFFFFFFF00ULL, 0xFFFFFFFFFFFFFFFFULL};
    for (uint64_t x : u64_vals) {
        int r1 = u64_range_top(x);
        if (r1 != (x >= 0xFFFFFFFFFFFFFF00ULL)) {
            std::printf("U64 RANGE FAIL\n");
            return 1;
        }
        h = mix64(h, uint64_t(r1));
    }

    // 5. Trap-safety checks (MUST NOT fault or divide by zero!)
    Node n{42, 99};
    if (safe_null_load(nullptr, 42) != 0 || safe_null_load(&n, 42) != 1 || safe_null_load(&n, 41) != 0) {
        std::printf("NULL GUARD FAIL\n");
        return 1;
    }
    int arr[4] = {10, 77, 20, 30};
    if (safe_bounds_load(arr, 4, -1) != 0 || safe_bounds_load(arr, 4, 4) != 0
        || safe_bounds_load(arr, 4, 1) != 1 || safe_bounds_load(arr, 4, 2) != 0) {
        std::printf("BOUNDS GUARD FAIL\n");
        return 1;
    }
    if (safe_div_guard(100, 0) != 0 || safe_div_guard(INT32_MIN, -1) != 0
        || safe_div_guard(20, 4) != 1 || safe_div_guard(10, 4) != 0) {
        std::printf("DIV GUARD FAIL\n");
        return 1;
    }
    h = mix64(h, 0x5afeULL);

    std::printf("A64_CCMP PASS hash=%016llx\n", static_cast<unsigned long long>(h));
    return 0;
}
