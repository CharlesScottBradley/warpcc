// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// OpenMP 4.5 <omp.h> C++23 helpers & lock-free hardware atomics for warpcc/FTLC.

//@section-cr omp.h
#ifdef __cplusplus
namespace __warp_omp {

template <class T> struct remove_ref { using type = T; };
template <class T> struct remove_ref<T&> { using type = T; };
template <class T> struct remove_ref<T&&> { using type = T; };
template <class T> struct remove_cv_ { using type = T; };
template <class T> struct remove_cv_<const T> { using type = T; };
template <class T> struct remove_cv_<volatile T> { using type = T; };
template <class T> struct remove_cv_<const volatile T> { using type = T; };
template <class T> using remove_cvref_t = typename remove_cv_<typename remove_ref<T>::type>::type;

template <class Fn>
inline void run_parallel(int req_threads, Fn&& fn) {
  struct Pack {
    Fn* fn;
    ::std::exception_ptr exc;
    int exc_lock;
  } pack{&fn, nullptr, 0};
  auto thunk = [](void* p, int tid, int nth) {
    Pack* pk = static_cast<Pack*>(p);
    try {
      (*pk->fn)(tid, nth);
    } catch (...) {
      ::__warp_omp_critical_lock_ptr(&pk->exc_lock);
      if (!pk->exc) pk->exc = ::std::current_exception();
      ::__warp_omp_critical_unlock_ptr(&pk->exc_lock);
    }
  };
  __warp_omp_parallel_c(req_threads, thunk, &pack);
  if (pack.exc) ::std::rethrow_exception(pack.exc);
}

struct critical_guard {
  int slot;
  explicit critical_guard(int s) : slot(s) { __warp_omp_critical_enter(slot); }
  ~critical_guard() { __warp_omp_critical_exit(slot); }
  critical_guard(const critical_guard&) = delete;
  critical_guard& operator=(const critical_guard&) = delete;
};

struct named_critical_guard {
  int* lock;
  explicit named_critical_guard(const char* name) : lock(__warp_omp_critical_get_named(name)) {
    __warp_omp_critical_lock_ptr(lock);
  }
  ~named_critical_guard() { __warp_omp_critical_unlock_ptr(lock); }
  named_critical_guard(const named_critical_guard&) = delete;
  named_critical_guard& operator=(const named_critical_guard&) = delete;
};

template <class Fn>
struct scope_exit {
  Fn fn;
  bool active;
  scope_exit(bool a, Fn f) : fn(static_cast<Fn&&>(f)), active(a) {}
  scope_exit(scope_exit&& o) noexcept : fn(static_cast<Fn&&>(o.fn)), active(o.active) { o.active = false; }
  ~scope_exit() { if (active) fn(); }
  scope_exit(const scope_exit&) = delete;
  scope_exit& operator=(const scope_exit&) = delete;
};

template <class Fn>
inline scope_exit<Fn> make_scope_exit(bool active, Fn fn) {
  return scope_exit<Fn>(active, static_cast<Fn&&>(fn));
}

template <class T> struct is_fp { static constexpr bool value = false; };
template <> struct is_fp<float> { static constexpr bool value = true; };
template <> struct is_fp<double> { static constexpr bool value = true; };
template <> struct is_fp<long double> { static constexpr bool value = true; };
template <class T> struct is_ptr { static constexpr bool value = false; };
template <class T> struct is_ptr<T*> { static constexpr bool value = true; };

template <class A, class B>
inline unsigned long loop_udiff(A hi, B lo) {
  using UA = remove_cvref_t<A>;
  using UB = remove_cvref_t<B>;
  if constexpr (is_ptr<UA>::value || is_ptr<UB>::value) {
    return static_cast<unsigned long>(hi - lo);
  } else if constexpr (::std::numeric_limits<UA>::is_integer && ::std::numeric_limits<UB>::is_integer) {
    if constexpr (!::std::numeric_limits<UA>::is_signed && sizeof(UA) >= 8) {
      return static_cast<unsigned long>(hi) - static_cast<unsigned long>(lo);
    } else if constexpr (!::std::numeric_limits<UB>::is_signed && sizeof(UB) >= 8) {
      return static_cast<unsigned long>(hi) - static_cast<unsigned long>(lo);
    } else {
      return static_cast<unsigned long>(static_cast<long long>(hi) - static_cast<long long>(lo));
    }
  } else {
    return static_cast<unsigned long>(hi - lo);
  }
}

template <int Cmp, class T, class H>
inline long loop_count(T lo, H hi, long step) {
  // Cmp: 0=<, 1=<=, 2=>, 3=>=, 4=!=
  if constexpr (Cmp == 0) {
    if (step <= 0 || !(lo < hi)) return 0;
    unsigned long diff = loop_udiff(hi, lo);
    return static_cast<long>((diff - 1UL) / static_cast<unsigned long>(step) + 1UL);
  } else if constexpr (Cmp == 1) {
    if (step <= 0 || !(lo <= hi)) return 0;
    unsigned long diff = loop_udiff(hi, lo);
    return static_cast<long>(diff / static_cast<unsigned long>(step) + 1UL);
  } else if constexpr (Cmp == 2) {
    if (step >= 0 || !(lo > hi)) return 0;
    unsigned long diff = loop_udiff(lo, hi);
    unsigned long astep = 0UL - static_cast<unsigned long>(step);
    return static_cast<long>((diff - 1UL) / astep + 1UL);
  } else if constexpr (Cmp == 3) {
    if (step >= 0 || !(lo >= hi)) return 0;
    unsigned long diff = loop_udiff(lo, hi);
    unsigned long astep = 0UL - static_cast<unsigned long>(step);
    return static_cast<long>(diff / astep + 1UL);
  } else {
    if (step > 0 && lo < hi) {
      unsigned long diff = loop_udiff(hi, lo);
      return static_cast<long>((diff - 1UL) / static_cast<unsigned long>(step) + 1UL);
    } else if (step < 0 && lo > hi) {
      unsigned long diff = loop_udiff(lo, hi);
      unsigned long astep = 0UL - static_cast<unsigned long>(step);
      return static_cast<long>((diff - 1UL) / astep + 1UL);
    }
    return 0;
  }
}

template <class T>
inline remove_cvref_t<T> loop_advance(T lo, long k, long step) {
  using U = remove_cvref_t<T>;
  if constexpr (is_ptr<U>::value) {
    return lo + (k * step);
  } else if constexpr (::std::numeric_limits<U>::is_integer) {
    return static_cast<U>(static_cast<long long>(lo) + static_cast<long long>(k) * static_cast<long long>(step));
  } else {
    return lo + (k * step);
  }
}

template <class T>
inline remove_cvref_t<T> red_init_max() {
  using U = remove_cvref_t<T>;
  if constexpr (::std::numeric_limits<U>::is_specialized) {
    return ::std::numeric_limits<U>::lowest();
  } else if constexpr (is_fp<U>::value) {
    if constexpr (sizeof(U) == 8) return static_cast<U>(-1.7976931348623157e+308);
    else return static_cast<U>(-3.4028234663852886e+38f);
  } else if constexpr (static_cast<U>(-1) < static_cast<U>(0)) {
    if constexpr (sizeof(U) == 8) return static_cast<U>(-9223372036854775807LL - 1LL);
    else if constexpr (sizeof(U) == 4) return static_cast<U>(-2147483647 - 1);
    else if constexpr (sizeof(U) == 2) return static_cast<U>(-32768);
    else return static_cast<U>(-128);
  } else {
    return static_cast<U>(0);
  }
}

template <class T>
inline remove_cvref_t<T> red_init_min() {
  using U = remove_cvref_t<T>;
  if constexpr (::std::numeric_limits<U>::is_specialized) {
    return ::std::numeric_limits<U>::max();
  } else if constexpr (is_fp<U>::value) {
    if constexpr (sizeof(U) == 8) return static_cast<U>(1.7976931348623157e+308);
    else return static_cast<U>(3.4028234663852886e+38f);
  } else if constexpr (static_cast<U>(-1) < static_cast<U>(0)) {
    if constexpr (sizeof(U) == 8) return static_cast<U>(9223372036854775807LL);
    else if constexpr (sizeof(U) == 4) return static_cast<U>(2147483647);
    else if constexpr (sizeof(U) == 2) return static_cast<U>(32767);
    else return static_cast<U>(127);
  } else {
    return static_cast<U>(~static_cast<unsigned long long>(0));
  }
}

template <class T>
inline remove_cvref_t<T> red_init_and() {
  using U = remove_cvref_t<T>;
  return static_cast<U>(~static_cast<unsigned long long>(0));
}

// Lock-free hardware atomics for #pragma omp atomic (ints, ptrs, float, double)
template <class T>
inline T atomic_read(const T& x, int ord = 0) {
  if constexpr (is_fp<T>::value && sizeof(T) == 8) {
    unsigned long long bits = __atomic_load_n(reinterpret_cast<const unsigned long long*>(&x), ord);
    T out{};
    __builtin_memcpy(&out, &bits, 8);
    return out;
  } else if constexpr (is_fp<T>::value && sizeof(T) == 4) {
    unsigned int bits = __atomic_load_n(reinterpret_cast<const unsigned int*>(&x), ord);
    T out{};
    __builtin_memcpy(&out, &bits, 4);
    return out;
  } else if constexpr (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8) {
    return __atomic_load_n(&x, ord);
  } else {
    critical_guard g(62);
    return x;
  }
}

template <class T, class V>
inline void atomic_write(T& x, V val, int ord = 0) {
  T v = static_cast<T>(val);
  if constexpr (is_fp<T>::value && sizeof(T) == 8) {
    unsigned long long bits = 0;
    __builtin_memcpy(&bits, &v, 8);
    __atomic_store_n(reinterpret_cast<unsigned long long*>(&x), bits, ord);
  } else if constexpr (is_fp<T>::value && sizeof(T) == 4) {
    unsigned int bits = 0;
    __builtin_memcpy(&bits, &v, 4);
    __atomic_store_n(reinterpret_cast<unsigned int*>(&x), bits, ord);
  } else if constexpr (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8) {
    __atomic_store_n(&x, v, ord);
  } else {
    critical_guard g(62);
    x = v;
  }
}

template <class T, class Fn>
inline T atomic_cas_op(T& x, Fn&& fn, bool return_new, int ord = 0) {
  if constexpr (sizeof(T) == 8) {
    unsigned long long old_bits = __atomic_load_n(reinterpret_cast<const unsigned long long*>(&x), 0);
    for (;;) {
      T old_v{};
      __builtin_memcpy(&old_v, &old_bits, 8);
      T new_v = static_cast<T>(fn(old_v));
      unsigned long long new_bits = 0;
      __builtin_memcpy(&new_bits, &new_v, 8);
      if (__atomic_compare_exchange_n(reinterpret_cast<unsigned long long*>(&x), &old_bits, new_bits, true, ord, 0))
        return return_new ? new_v : old_v;
    }
  } else if constexpr (sizeof(T) == 4) {
    unsigned int old_bits = __atomic_load_n(reinterpret_cast<const unsigned int*>(&x), 0);
    for (;;) {
      T old_v{};
      __builtin_memcpy(&old_v, &old_bits, 4);
      T new_v = static_cast<T>(fn(old_v));
      unsigned int new_bits = 0;
      __builtin_memcpy(&new_bits, &new_v, 4);
      if (__atomic_compare_exchange_n(reinterpret_cast<unsigned int*>(&x), &old_bits, new_bits, true, ord, 0))
        return return_new ? new_v : old_v;
    }
  } else if constexpr (sizeof(T) == 2) {
    unsigned short old_bits = __atomic_load_n(reinterpret_cast<const unsigned short*>(&x), 0);
    for (;;) {
      T old_v{};
      __builtin_memcpy(&old_v, &old_bits, 2);
      T new_v = static_cast<T>(fn(old_v));
      unsigned short new_bits = 0;
      __builtin_memcpy(&new_bits, &new_v, 2);
      if (__atomic_compare_exchange_n(reinterpret_cast<unsigned short*>(&x), &old_bits, new_bits, true, ord, 0))
        return return_new ? new_v : old_v;
    }
  } else if constexpr (sizeof(T) == 1) {
    unsigned char old_bits = __atomic_load_n(reinterpret_cast<const unsigned char*>(&x), 0);
    for (;;) {
      T old_v{};
      __builtin_memcpy(&old_v, &old_bits, 1);
      T new_v = static_cast<T>(fn(old_v));
      unsigned char new_bits = 0;
      __builtin_memcpy(&new_bits, &new_v, 1);
      if (__atomic_compare_exchange_n(reinterpret_cast<unsigned char*>(&x), &old_bits, new_bits, true, ord, 0))
        return return_new ? new_v : old_v;
    }
  } else {
    critical_guard g(62);
    T old_v = x;
    T new_v = static_cast<T>(fn(old_v));
    x = new_v;
    return return_new ? new_v : old_v;
  }
}

template <class T, class V>
inline T atomic_exchange(T& x, V val, int ord = 0) {
  T v = static_cast<T>(val);
  if constexpr (!is_fp<T>::value && (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8)) {
    return __atomic_exchange_n(&x, v, ord);
  } else {
    return atomic_cas_op(x, [&](T) { return v; }, false, ord);
  }
}

template <int Op, bool RetNew, class T, class V>
inline T atomic_rmw(T& x, V val, int ord = 0) {
  // Op: 0=+, 1=-, 2=*, 3=/, 4=&, 5=|, 6=^, 7=<<, 8=>>, 9=rsub(val-x), 10=rdiv(val/x)
  constexpr bool fast_int = !is_fp<T>::value && !is_ptr<T>::value
      && (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8);
  if constexpr (fast_int && Op == 0) {
    return RetNew ? __atomic_add_fetch(&x, static_cast<T>(val), ord)
                  : __atomic_fetch_add(&x, static_cast<T>(val), ord);
  } else if constexpr (fast_int && Op == 1) {
    return RetNew ? __atomic_sub_fetch(&x, static_cast<T>(val), ord)
                  : __atomic_fetch_sub(&x, static_cast<T>(val), ord);
  } else if constexpr (fast_int && Op == 4) {
    return RetNew ? __atomic_and_fetch(&x, static_cast<T>(val), ord)
                  : __atomic_fetch_and(&x, static_cast<T>(val), ord);
  } else if constexpr (fast_int && Op == 5) {
    return RetNew ? __atomic_or_fetch(&x, static_cast<T>(val), ord)
                  : __atomic_fetch_or(&x, static_cast<T>(val), ord);
  } else if constexpr (fast_int && Op == 6) {
    return RetNew ? __atomic_xor_fetch(&x, static_cast<T>(val), ord)
                  : __atomic_fetch_xor(&x, static_cast<T>(val), ord);
  } else {
    return atomic_cas_op(x, [&](T cur) -> T {
      if constexpr (Op == 0) return static_cast<T>(cur + val);
      else if constexpr (Op == 1) return static_cast<T>(cur - val);
      else if constexpr (Op == 2) return static_cast<T>(cur * val);
      else if constexpr (Op == 3) return static_cast<T>(cur / val);
      else if constexpr (Op == 4) return static_cast<T>(cur & val);
      else if constexpr (Op == 5) return static_cast<T>(cur | val);
      else if constexpr (Op == 6) return static_cast<T>(cur ^ val);
      else if constexpr (Op == 7) return static_cast<T>(cur << val);
      else if constexpr (Op == 8) return static_cast<T>(cur >> val);
      else if constexpr (Op == 9) return static_cast<T>(val - cur);
      else return static_cast<T>(val / cur);
    }, RetNew, ord);
  }
}

} // namespace __warp_omp
#endif
