// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Embedded zero-dependency OpenMP 4.5 runtime for warpcc/FTLC (futex persistent thread pool).

#define __WARP_OMP_MAX_THREADS 256
#define __WARP_OMP_CRIT_SLOTS 64
#define __WARP_OMP_WORK_RING 256

typedef void (*__warp_omp_fn)(void*, int, int);

typedef struct {
  int lock;
} omp_lock_t;

typedef struct {
  int lock;
  int count;
  long owner;
} omp_nest_lock_t;

typedef enum omp_sched_t {
  omp_sched_static = 1,
  omp_sched_dynamic = 2,
  omp_sched_guided = 3,
  omp_sched_auto = 4
} omp_sched_t;

static __thread int __warp_omp_tid = 0;
static __thread int __warp_omp_nth = 1;
static __thread int __warp_omp_in_par = 0;
static __thread int __warp_omp_level = 0;
static __thread int __warp_omp_active_level = 0;
static __thread int __warp_omp_parent_tid = 0;
static __thread int __warp_omp_parent_nth = 1;
static __thread int __warp_omp_bar_sense = 0;
static __thread long __warp_omp_single_epoch = 0;
static __thread long __warp_omp_work_epoch = 0;
static __thread long __warp_omp_serial_ctr = 0;

static int __warp_omp_init_lock_word = 0;
static int __warp_omp_inited = 0;
static int __warp_omp_max_threads = 0;
static int __warp_omp_dynamic = 0;
static int __warp_omp_max_active_levels = 1;
static int __warp_omp_rt_sched_kind = 1; // omp_sched_static
static int __warp_omp_rt_sched_chunk = 0;
static int __warp_omp_pool_size = 0; // number of background worker threads (nth - 1)
static int __warp_omp_crit_locks[__WARP_OMP_CRIT_SLOTS];

// Active parallel region state (serialized by team_lock; cache-line padded per-worker slots)
static int __warp_omp_team_lock = 0;
static volatile int __warp_omp_w_go[__WARP_OMP_MAX_THREADS * 16];
static volatile int __warp_omp_w_sleep[__WARP_OMP_MAX_THREADS * 16];
static volatile int __warp_omp_active_nth = 1;
static volatile int __warp_omp_done_count = 0;
static volatile int __warp_omp_master_sleep = 0;
static __warp_omp_fn __warp_omp_cur_fn = 0;
static void* __warp_omp_cur_ctx = 0;

// Team barrier state (sense-reversing)
static volatile int __warp_omp_bar_count = 0;
static volatile int __warp_omp_bar_gen = 0;
static volatile int __warp_omp_bar_base = 0;

// Per-team single & epoch-bounded lock-free worksharing ring state
static volatile long __warp_omp_single_seq = 0;
static volatile long __warp_omp_single_base = 0;
static volatile long __warp_omp_work_base = 1;
static volatile long __warp_omp_work_high = 1;
static volatile long __warp_omp_work_ctr[__WARP_OMP_WORK_RING];
static volatile long __warp_omp_work_tag[__WARP_OMP_WORK_RING];
static volatile long __warp_omp_thread_ep[__WARP_OMP_MAX_THREADS * 8];

static int __warp_omp_detect_procs(void) {
  long n = sysconf(84);
  if (n < 1) n = 1;
  if (n > __WARP_OMP_MAX_THREADS) n = __WARP_OMP_MAX_THREADS;
  return (int)n;
}

static void __warp_omp_parse_schedule_env(const char* s) {
  if (!s || !*s) return;
  while (*s == ' ' || *s == '\t') ++s;
  const char* col = s;
  while (*col && *col != ',' && *col != ':') ++col;
  if (*col == ':') {
    s = col + 1;
    while (*s == ' ' || *s == '\t') ++s;
  }
  int kind = omp_sched_static;
  if ((s[0] == 'd' || s[0] == 'D') && (s[1] == 'y' || s[1] == 'Y')) kind = omp_sched_dynamic;
  else if ((s[0] == 'g' || s[0] == 'G') && (s[1] == 'u' || s[1] == 'U')) kind = omp_sched_guided;
  else if ((s[0] == 'a' || s[0] == 'A') && (s[1] == 'u' || s[1] == 'U')) kind = omp_sched_auto;
  else if ((s[0] == 's' || s[0] == 'S') && (s[1] == 't' || s[1] == 'T')) kind = omp_sched_static;
  else return;
  int chunk = 0;
  const char* comma = s;
  while (*comma && *comma != ',') ++comma;
  if (*comma == ',') {
    ++comma;
    while (*comma == ' ' || *comma == '\t') ++comma;
    int v = atoi(comma);
    if (v > 0) chunk = v;
  }
  __warp_omp_rt_sched_kind = kind;
  __warp_omp_rt_sched_chunk = chunk;
}

static void __warp_omp_ensure_init(void) {
  if (__FTL_LOAD4(&__warp_omp_inited)) return;
  __ftl_mutex_lock(&__warp_omp_init_lock_word);
  if (!__warp_omp_inited) {
    int n = __warp_omp_detect_procs();
    const char* env = getenv("OMP_NUM_THREADS");
    if (env && env[0] >= '1' && env[0] <= '9') {
      int v = atoi(env);
      if (v >= 1) n = v > __WARP_OMP_MAX_THREADS ? __WARP_OMP_MAX_THREADS : v;
    }
    if (__warp_omp_max_threads <= 0) __warp_omp_max_threads = n;
    __warp_omp_parse_schedule_env(getenv("OMP_SCHEDULE"));
    __FTL_XCHG4(&__warp_omp_inited, 1);
  }
  __ftl_mutex_unlock(&__warp_omp_init_lock_word);
}

static void __warp_omp_note_work_high(long ep) {
  for (;;) {
    long cur = __FTL_LOAD8((long*)&__warp_omp_work_high);
    if (ep <= cur) return;
    if (__FTL_CAS8((long*)&__warp_omp_work_high, cur, ep) == cur) return;
  }
}

static void* __warp_omp_worker(void* arg) {
  int tid = (int)(long)arg;
  int seen = 0;
  for (;;) {
    int go = __FTL_LOAD4((int*)&__warp_omp_w_go[tid * 16]);
    if (go == seen) {
      int spin = 0;
      for (; spin < 16000; ++spin) {
        go = __FTL_LOAD4((int*)&__warp_omp_w_go[tid * 16]);
        if (go != seen) break;
        __builtin_ftl_asm(5);
      }
      while ((go = __FTL_LOAD4((int*)&__warp_omp_w_go[tid * 16])) == seen) {
        __FTL_XCHG4((int*)&__warp_omp_w_sleep[tid * 16], 1);
        go = __FTL_LOAD4((int*)&__warp_omp_w_go[tid * 16]);
        if (go != seen) {
          __FTL_XCHG4((int*)&__warp_omp_w_sleep[tid * 16], 0);
          break;
        }
        __ftl_futex_wait((volatile void*)&__warp_omp_w_go[tid * 16], seen);
        __FTL_XCHG4((int*)&__warp_omp_w_sleep[tid * 16], 0);
      }
    }
    seen = go;
    int nth = __FTL_LOAD4((int*)&__warp_omp_active_nth);
    __warp_omp_tid = tid;
    __warp_omp_nth = nth;
    __warp_omp_in_par = 1;
    __warp_omp_level = 1;
    __warp_omp_active_level = 1;
    __warp_omp_parent_tid = 0;
    __warp_omp_parent_nth = 1;
    __warp_omp_bar_sense = __FTL_LOAD4((int*)&__warp_omp_bar_base);
    __warp_omp_single_epoch = __FTL_LOAD8((long*)&__warp_omp_single_base);
    __warp_omp_work_epoch = __FTL_LOAD8((long*)&__warp_omp_work_base);
    __warp_omp_fn fn = __warp_omp_cur_fn;
    void* ctx = __warp_omp_cur_ctx;
    if (fn) fn(ctx, tid, nth);
    __FTL_XCHG8((long*)&__warp_omp_thread_ep[tid * 8], 0x3fffffffffffffffL);
    __warp_omp_note_work_high(__warp_omp_work_epoch);
    __warp_omp_in_par = 0;
    __warp_omp_level = 0;
    __warp_omp_active_level = 0;
    __warp_omp_tid = 0;
    __warp_omp_nth = 1;
    if (__FTL_XADD4((int*)&__warp_omp_done_count, 1) + 1 == nth) {
      if (__FTL_LOAD4((int*)&__warp_omp_master_sleep)) {
        __ftl_futex_wake((volatile void*)&__warp_omp_done_count, 1);
      }
    }
  }
  return 0;
}

static void __warp_omp_grow_pool(int needed_workers) {
  if (needed_workers <= __warp_omp_pool_size) return;
  if (needed_workers >= __WARP_OMP_MAX_THREADS) needed_workers = __WARP_OMP_MAX_THREADS - 1;
  while (__warp_omp_pool_size < needed_workers) {
    int tid = __warp_omp_pool_size + 1;
    __FTL_XCHG4((int*)&__warp_omp_w_go[tid * 16], 0);
    __FTL_XCHG4((int*)&__warp_omp_w_sleep[tid * 16], 0);
    pthread_t th;
    if (pthread_create(&th, 0, __warp_omp_worker, (void*)(long)tid) != 0) break;
    pthread_detach(th);
    __warp_omp_pool_size = tid;
  }
}

void __warp_omp_parallel_c(int req_threads, __warp_omp_fn fn, void* ctx) {
  __warp_omp_ensure_init();
  int nth = req_threads > 0 ? req_threads : __warp_omp_max_threads;
  if (nth < 1) nth = 1;
  if (nth > __WARP_OMP_MAX_THREADS) nth = __WARP_OMP_MAX_THREADS;
  if (__warp_omp_in_par || nth == 1) {
    int prev_tid = __warp_omp_tid, prev_nth = __warp_omp_nth, prev_par = __warp_omp_in_par;
    int prev_lvl = __warp_omp_level, prev_alvl = __warp_omp_active_level;
    int prev_ptid = __warp_omp_parent_tid, prev_pnth = __warp_omp_parent_nth;
    __warp_omp_parent_tid = prev_tid;
    __warp_omp_parent_nth = prev_nth;
    __warp_omp_tid = 0;
    __warp_omp_nth = 1;
    __warp_omp_in_par = prev_par;
    __warp_omp_level = prev_lvl + 1;
    fn(ctx, 0, 1);
    __warp_omp_tid = prev_tid;
    __warp_omp_nth = prev_nth;
    __warp_omp_in_par = prev_par;
    __warp_omp_level = prev_lvl;
    __warp_omp_active_level = prev_alvl;
    __warp_omp_parent_tid = prev_ptid;
    __warp_omp_parent_nth = prev_pnth;
    return;
  }
  __ftl_mutex_lock(&__warp_omp_team_lock);
  __warp_omp_grow_pool(nth - 1);
  if (nth > __warp_omp_pool_size + 1) nth = __warp_omp_pool_size + 1;
  __warp_omp_cur_fn = fn;
  __warp_omp_cur_ctx = ctx;
  __FTL_XCHG4((int*)&__warp_omp_active_nth, nth);
  __FTL_XCHG4((int*)&__warp_omp_done_count, 0);
  __FTL_XCHG4((int*)&__warp_omp_bar_count, 0);
  int new_bar = __FTL_XADD4((int*)&__warp_omp_bar_gen, 1) + 1;
  __FTL_XCHG4((int*)&__warp_omp_bar_base, new_bar);
  long new_single = __FTL_XADD8((long*)&__warp_omp_single_seq, 1) + 1;
  __FTL_XCHG8((long*)&__warp_omp_single_base, new_single);
  long new_work = __FTL_LOAD8((long*)&__warp_omp_work_high) + 1;
  __FTL_XCHG8((long*)&__warp_omp_work_base, new_work);
  __FTL_XCHG8((long*)&__warp_omp_work_high, new_work);
  for (int t = 0; t < nth; ++t) {
    __FTL_XCHG8((long*)&__warp_omp_thread_ep[t * 8], new_work);
  }
  for (int t = 1; t < nth; ++t) {
    __FTL_XADD4((int*)&__warp_omp_w_go[t * 16], 1);
    if (__FTL_LOAD4((int*)&__warp_omp_w_sleep[t * 16])) {
      __ftl_futex_wake((volatile void*)&__warp_omp_w_go[t * 16], 1);
    }
  }

  __warp_omp_tid = 0;
  __warp_omp_nth = nth;
  __warp_omp_in_par = 1;
  __warp_omp_level = 1;
  __warp_omp_active_level = 1;
  __warp_omp_parent_tid = 0;
  __warp_omp_parent_nth = 1;
  __warp_omp_bar_sense = new_bar;
  __warp_omp_single_epoch = new_single;
  __warp_omp_work_epoch = new_work;
  fn(ctx, 0, nth);
  __FTL_XCHG8((long*)&__warp_omp_thread_ep[0], 0x3fffffffffffffffL);
  __warp_omp_note_work_high(__warp_omp_work_epoch);
  __warp_omp_in_par = 0;
  __warp_omp_level = 0;
  __warp_omp_active_level = 0;
  __warp_omp_tid = 0;
  __warp_omp_nth = 1;

  if (__FTL_XADD4((int*)&__warp_omp_done_count, 1) + 1 < nth) {
    int spin = 0;
    while (__FTL_LOAD4((int*)&__warp_omp_done_count) < nth) {
      if (++spin < 16000) {
        __builtin_ftl_asm(5);
      } else {
        __FTL_XCHG4((int*)&__warp_omp_master_sleep, 1);
        int cur = __FTL_LOAD4((int*)&__warp_omp_done_count);
        if (cur < nth) __ftl_futex_wait((volatile void*)&__warp_omp_done_count, cur);
        __FTL_XCHG4((int*)&__warp_omp_master_sleep, 0);
      }
    }
  }
  __ftl_mutex_unlock(&__warp_omp_team_lock);
}

void __warp_omp_barrier(void) {
  int nth = __warp_omp_nth;
  if (nth <= 1) return;
  int gen = __warp_omp_bar_sense;
  if (__FTL_XADD4((int*)&__warp_omp_bar_count, 1) + 1 == nth) {
    __FTL_XCHG4((int*)&__warp_omp_bar_count, 0);
    __FTL_XCHG4((int*)&__warp_omp_bar_gen, gen + 1);
    __ftl_futex_wake((volatile void*)&__warp_omp_bar_gen, 0x7fffffff);
  } else {
    int spin = 0;
    while (__FTL_LOAD4((int*)&__warp_omp_bar_gen) == gen) {
      if (++spin < 2000) __builtin_ftl_asm(5);
      else __ftl_futex_wait((volatile void*)&__warp_omp_bar_gen, gen);
    }
  }
  __warp_omp_bar_sense = gen + 1;
}

int __warp_omp_single(void) {
  if (__warp_omp_nth <= 1) return 1;
  long want = __warp_omp_single_epoch;
  __warp_omp_single_epoch = want + 1;
  return __FTL_CAS8((long*)&__warp_omp_single_seq, want, want + 1) == want;
}

long* __warp_omp_work_slot(void) {
  int nth = __warp_omp_nth;
  if (nth <= 1) {
    __warp_omp_serial_ctr = 0;
    return &__warp_omp_serial_ctr;
  }
  long ep = ++__warp_omp_work_epoch;
  __FTL_XCHG8((long*)&__warp_omp_thread_ep[__warp_omp_tid * 8], ep);
  unsigned slot = (unsigned)ep & (__WARP_OMP_WORK_RING - 1);
  long initing = ep << 1;
  long ready = initing | 1L;
  for (;;) {
    long cur = __FTL_LOAD8((long*)&__warp_omp_work_tag[slot]);
    if (cur == ready) return (long*)&__warp_omp_work_ctr[slot];
    if (cur < initing) {
      if (cur != 0) {
        long old_ep = cur >> 1;
        // Ensure every thread in the team has moved past old_ep before recycling this ring slot
        int busy = 0;
        for (int t = 0; t < nth; ++t) {
          if (__FTL_LOAD8((long*)&__warp_omp_thread_ep[t * 8]) <= old_ep) {
            busy = 1;
            break;
          }
        }
        if (busy) {
          __builtin_ftl_asm(5);
          continue;
        }
      }
      if (__FTL_CAS8((long*)&__warp_omp_work_tag[slot], cur, initing) == cur) {
        __FTL_XCHG8((long*)&__warp_omp_work_ctr[slot], 0);
        __FTL_XCHG8((long*)&__warp_omp_work_tag[slot], ready);
        return (long*)&__warp_omp_work_ctr[slot];
      }
    }
    __builtin_ftl_asm(5);
  }
}

void __warp_omp_sched_reset(long* counter) {
  *counter = 0;
}

long __warp_omp_sched_next(long* counter, long total, long chunk, int guided, int nth) {
  if (!guided) {
    if (chunk < 1) chunk = 1;
    return __FTL_XADD8(counter, chunk);
  }
  for (;;) {
    long cur = __FTL_LOAD8(counter);
    if (cur >= total) return total;
    long rem = total - cur;
    long take = rem / (2L * (nth > 0 ? nth : 1));
    if (take < chunk) take = chunk;
    if (take < 1) take = 1;
    if (take > rem) take = rem;
    if (__FTL_CAS8(counter, cur, cur + take) == cur) return cur;
  }
}

void __warp_omp_get_runtime_sched(int* kind, long* chunk) {
  __warp_omp_ensure_init();
  *kind = __warp_omp_rt_sched_kind;
  *chunk = (long)__warp_omp_rt_sched_chunk;
}

void __warp_omp_critical_enter(int slot) {
  __ftl_mutex_lock(&__warp_omp_crit_locks[(unsigned)slot % __WARP_OMP_CRIT_SLOTS]);
}

void __warp_omp_critical_exit(int slot) {
  __ftl_mutex_unlock(&__warp_omp_crit_locks[(unsigned)slot % __WARP_OMP_CRIT_SLOTS]);
}

int omp_get_num_threads(void) { return __warp_omp_nth; }
int omp_get_thread_num(void) { return __warp_omp_tid; }
int omp_in_parallel(void) { return __warp_omp_in_par; }
int omp_get_num_procs(void) { return __warp_omp_detect_procs(); }
int omp_get_max_threads(void) {
  __warp_omp_ensure_init();
  return __warp_omp_max_threads;
}
void omp_set_num_threads(int n) {
  __warp_omp_ensure_init();
  if (n < 1) n = 1;
  if (n > __WARP_OMP_MAX_THREADS) n = __WARP_OMP_MAX_THREADS;
  __warp_omp_max_threads = n;
}
int omp_get_thread_limit(void) { return __WARP_OMP_MAX_THREADS; }
int omp_get_level(void) { return __warp_omp_level; }
int omp_get_active_level(void) { return __warp_omp_active_level; }
int omp_get_ancestor_thread_num(int level) {
  if (level < 0 || level > __warp_omp_level) return -1;
  if (level == 0) return 0;
  if (level == __warp_omp_level) return __warp_omp_tid;
  if (level == __warp_omp_level - 1) return __warp_omp_parent_tid;
  return 0;
}
int omp_get_team_size(int level) {
  if (level < 0 || level > __warp_omp_level) return -1;
  if (level == 0) return 1;
  if (level == __warp_omp_level) return __warp_omp_nth;
  if (level == __warp_omp_level - 1) return __warp_omp_parent_nth;
  return 1;
}
void omp_set_dynamic(int flag) { __warp_omp_dynamic = flag ? 1 : 0; }
int omp_get_dynamic(void) { return __warp_omp_dynamic; }
void omp_set_nested(int flag) { __warp_omp_max_active_levels = flag ? 1 : 1; }
int omp_get_nested(void) { return 0; }
void omp_set_max_active_levels(int max_levels) {
  if (max_levels < 0) return;
  __warp_omp_max_active_levels = max_levels > 1 ? 1 : max_levels;
}
int omp_get_max_active_levels(void) { return __warp_omp_max_active_levels; }
int omp_get_supported_active_levels(void) { return 1; }
void omp_set_schedule(omp_sched_t kind, int chunk_size) {
  __warp_omp_ensure_init();
  if (kind >= omp_sched_static && kind <= omp_sched_auto) __warp_omp_rt_sched_kind = (int)kind;
  __warp_omp_rt_sched_chunk = chunk_size > 0 ? chunk_size : 0;
}
void omp_get_schedule(omp_sched_t* kind, int* chunk_size) {
  __warp_omp_ensure_init();
  if (kind) *kind = (omp_sched_t)__warp_omp_rt_sched_kind;
  if (chunk_size) *chunk_size = __warp_omp_rt_sched_chunk;
}
double omp_get_wtime(void) { return (double)__ftl_now_ns() * 1e-9; }
double omp_get_wtick(void) { return 1e-9; }

void omp_init_lock(omp_lock_t* l) { l->lock = 0; }
void omp_destroy_lock(omp_lock_t* l) { l->lock = 0; }
void omp_set_lock(omp_lock_t* l) { __ftl_mutex_lock(&l->lock); }
void omp_unset_lock(omp_lock_t* l) { __ftl_mutex_unlock(&l->lock); }
int omp_test_lock(omp_lock_t* l) { return __ftl_mutex_trylock(&l->lock); }

void omp_init_nest_lock(omp_nest_lock_t* l) { l->lock = 0; l->count = 0; l->owner = 0; }
void omp_destroy_nest_lock(omp_nest_lock_t* l) { l->lock = 0; l->count = 0; l->owner = 0; }
void omp_set_nest_lock(omp_nest_lock_t* l) {
  long self = (long)__ftl_self_tp();
  if (__FTL_LOAD8(&l->owner) == self && l->count > 0) {
    l->count++;
    return;
  }
  __ftl_mutex_lock(&l->lock);
  l->owner = self;
  l->count = 1;
}
void omp_unset_nest_lock(omp_nest_lock_t* l) {
  if (--l->count == 0) {
    l->owner = 0;
    __ftl_mutex_unlock(&l->lock);
  }
}
int omp_test_nest_lock(omp_nest_lock_t* l) {
  long self = (long)__ftl_self_tp();
  if (__FTL_LOAD8(&l->owner) == self && l->count > 0) return ++l->count;
  if (__ftl_mutex_trylock(&l->lock)) {
    l->owner = self;
    l->count = 1;
    return 1;
  }
  return 0;
}
