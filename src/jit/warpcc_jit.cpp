// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// libwarpcc v0.2 host library: multi-worker pre-warmed warpcc --jit-server zygote pool,
// process-wide multiplexed TLS registry (1 pthread_key_t for unlimited modules & threads),
// closed-world host symbol policy, and hardened W^X WJIT0002 loader.

#include "warpcc_jit.h"
#include "os/jit_blob.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#endif

extern char** environ;

namespace {

using namespace warpcc_wjit;

constexpr size_t kMaxBlobWireBytes = 64u << 20;
constexpr size_t kMaxDiagWireBytes = 4u << 20;
constexpr int kDefaultTimeoutMs = 30000;
constexpr int kDefaultWorkers = 4;

char* dup_cstr(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

void set_out_str(char** out, const std::string& s) {
    if (out) *out = dup_cstr(s);
}

bool is_exec_file(const std::string& p) {
    if (p.empty()) return false;
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(p.c_str(), X_OK) == 0;
}

std::string find_warpcc_bin(const char* override_bin) {
    if (override_bin && *override_bin) {
        if (is_exec_file(override_bin)) return override_bin;
        return {};
    }
    for (const char* env : {"WARPCC_BIN", "WARPCC"}) {
        const char* v = std::getenv(env);
        if (v && *v && is_exec_file(v)) return v;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        std::string h(home);
        for (const char* rel : {"/.ftlc/bin/warpcc", "/.local/bin/warpcc", "/warpcc/build/warpcc"}) {
            std::string cand = h + rel;
            if (is_exec_file(cand)) return cand;
        }
    }
    if (const char* path = std::getenv("PATH")) {
        std::string ps(path);
        size_t pos = 0;
        while (pos <= ps.size()) {
            size_t colon = ps.find(':', pos);
            std::string dir = (colon == std::string::npos) ? ps.substr(pos) : ps.substr(pos, colon - pos);
            if (!dir.empty()) {
                std::string cand = dir + "/warpcc";
                if (is_exec_file(cand)) return cand;
            }
            if (colon == std::string::npos) break;
            pos = colon + 1;
        }
    }
    return {};
}

bool is_safe_macro_ident(std::string_view s) {
    if (s.empty()) return false;
    auto ok0 = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    auto ok = [&](char c) { return ok0(c) || (c >= '0' && c <= '9'); };
    if (!ok0(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) if (!ok(s[i])) return false;
    return true;
}

bool is_allowed_extra_flag(std::string_view a) {
    if (a.empty() || a[0] != '-') return false;
    if (a == "-O0" || a == "-O1" || a == "-O2" || a == "-O3" || a == "-Os"
        || a == "-fno-exceptions" || a == "-fexceptions"
        || a == "-ffast-math" || a == "-fno-fast-math"
        || a == "-fno-math-errno" || a == "-fmath-errno"
        || a == "-fwrapv" || a == "-fno-wrapv"
        || a == "-fno-strict-aliasing" || a == "-fstrict-aliasing"
        || a == "-fstack-protector" || a == "-fstack-protector-strong"
        || a == "-fstack-protector-all" || a == "-fno-stack-protector"
        || a == "-fhardened" || a == "-fopenmp"
        || a == "-fno-omit-frame-pointer" || a == "-fomit-frame-pointer"
        || a == "-fstrict-std" || a == "-fsigned-char" || a == "-funsigned-char"
        || a == "-w" || a == "-Wall" || a == "-Wextra" || a == "-Werror"
        || a == "--no-plugins" || a == "--no-host-includes")
        return true;
    if (a.starts_with("-std=") || a.starts_with("-march=") || a.starts_with("-mcpu=")
        || a.starts_with("-ffp-contract=") || a.starts_with("-mprefer-vector-width=")
        || a.starts_with("-W") || a.starts_with("-Wno-") || a.starts_with("-Werror=")) {
        for (char c : a) {
            if (c == '/' || c == '\\' || c == ' ' || c == '\t' || c == '\n' || c == '\r') return false;
        }
        return true;
    }
    if (a.starts_with("-D") && a.size() > 2) {
        std::string_view rest = a.substr(2);
        size_t eq = rest.find('=');
        std::string_view name = eq == std::string_view::npos ? rest : rest.substr(0, eq);
        if (!is_safe_macro_ident(name)) return false;
        for (char c : rest) if (c == '\n' || c == '\r') return false;
        return true;
    }
    if (a.starts_with("-U") && a.size() > 2) return is_safe_macro_ident(a.substr(2));
    return false;
}

bool wait_fd_ready(int fd, short events, int timeout_ms, std::chrono::steady_clock::time_point deadline) {
    for (;;) {
        int wait_ms = -1;
        if (timeout_ms >= 0) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            wait_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (wait_ms < 1) wait_ms = 1;
        }
        struct pollfd pfd{fd, events, 0};
        int r = ::poll(&pfd, 1, wait_ms);
        if (r > 0) return true;
        if (r == 0) return false;
        if (errno == EINTR) continue;
        return false;
    }
}

bool read_exact_timeout(int fd, void* dst, size_t n, int timeout_ms, std::chrono::steady_clock::time_point deadline) {
    auto* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < n) {
        if (timeout_ms >= 0 && !wait_fd_ready(fd, POLLIN, timeout_ms, deadline)) return false;
        ssize_t r = ::recv(fd, p + got, n - got, 0);
        if (r == 0) return false;
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        got += static_cast<size_t>(r);
    }
    return true;
}

bool write_exact_timeout(int fd, const void* src, size_t n, int timeout_ms, std::chrono::steady_clock::time_point deadline) {
    const auto* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
#if defined(MSG_NOSIGNAL)
    constexpr int kSendFlags = MSG_NOSIGNAL;
#else
    constexpr int kSendFlags = 0;
#endif
    while (sent < n) {
        if (timeout_ms >= 0 && !wait_fd_ready(fd, POLLOUT, timeout_ms, deadline)) return false;
        ssize_t w = ::send(fd, p + sent, n - sent, kSendFlags);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(w);
    }
    return true;
}

inline size_t align_up(size_t v, size_t a) {
    if (a <= 1) return v;
    return (v + a - 1) & ~(a - 1);
}

inline bool is_pow2(size_t v) { return v > 0 && (v & (v - 1)) == 0; }

#if defined(__aarch64__)
inline uint32_t a64_lo12_scale(uint32_t w) {
    return (w & 0x3B000000u) != 0x39000000u ? 0u : ((w & 0x04800000u) == 0x04800000u && !(w >> 30) ? 4u : (w >> 30));
}
#endif

#if defined(__APPLE__) && defined(__aarch64__)
struct MacJitWriteGuard {
    MacJitWriteGuard() { ::pthread_jit_write_protect_np(0); }
    ~MacJitWriteGuard() { ::pthread_jit_write_protect_np(1); }
    MacJitWriteGuard(const MacJitWriteGuard&) = delete;
    MacJitWriteGuard& operator=(const MacJitWriteGuard&) = delete;
};
#endif

// ---------------------------------------------------------------------------
// Process-wide multiplexed WJIT TLS registry:
// Uses ONE process-wide pthread_key_t with a real thread-exit destructor for
// unlimited concurrent JIT modules and unlimited host/worker threads.
// ---------------------------------------------------------------------------
struct WjitTlsBlock {
    void* raw = nullptr;
    size_t bytes = 0;
    void* tcb = nullptr;
};

struct WjitThreadTlsState {
    std::unordered_map<uint64_t, WjitTlsBlock> blocks;
};

class WjitTlsRegistry {
public:
    static WjitTlsRegistry& instance() {
        static WjitTlsRegistry* reg = new WjitTlsRegistry();
        return *reg;
    }

    uint64_t register_module() {
        ensure_key();
        uint64_t id = next_mod_id_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(mu_);
        live_mods_[id] = {};
        return id;
    }

    void unregister_module(uint64_t mod_id) {
        if (mod_id == 0) return;
        std::vector<WjitTlsBlock> to_free;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = live_mods_.find(mod_id);
            if (it != live_mods_.end()) {
                for (WjitThreadTlsState* ts : it->second) {
                    auto bit = ts->blocks.find(mod_id);
                    if (bit != ts->blocks.end()) {
                        to_free.push_back(bit->second);
                        ts->blocks.erase(bit);
                    }
                }
                live_mods_.erase(it);
            }
            thread_tramps_.erase(mod_id);
        }
        for (const auto& b : to_free) {
            if (b.raw && b.bytes) ::munmap(b.raw, b.bytes);
        }
    }

    void set_thread_tramp(uint64_t mod_id, void* tramp) {
        if (!mod_id || !tramp) return;
        std::lock_guard<std::mutex> lk(mu_);
        thread_tramps_[mod_id] = tramp;
    }

    void* get_thread_tramp(uint64_t mod_id) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = thread_tramps_.find(mod_id);
        return it == thread_tramps_.end() ? nullptr : it->second;
    }

    void* get_or_alloc(uint64_t mod_id, const int64_t* tls_info) {
        if (!tls_info) return nullptr;
#if defined(__linux__)
        // On Linux, FTLC's std::thread raw-clone workers already have a dedicated FTLC TCB
        // as their hardware TP with module-unique cookie (uintptr_t)tls_info at slot [6].
        uintptr_t tp = 0;
#if defined(__x86_64__)
        __asm__ volatile("mov %%fs:0, %0" : "=r"(tp));
#elif defined(__aarch64__)
        __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
#endif
        if (tp != 0) {
            const auto* w = reinterpret_cast<const uintptr_t*>(tp);
            if (w[0] == tp && w[6] == reinterpret_cast<uintptr_t>(tls_info)) {
                return reinterpret_cast<void*>(tp);
            }
        }
#endif
        ensure_key();
        auto* ts = static_cast<WjitThreadTlsState*>(::pthread_getspecific(key_));
        if (!ts) {
            ts = new WjitThreadTlsState();
            ::pthread_setspecific(key_, ts);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (auto it = ts->blocks.find(mod_id); it != ts->blocks.end()) {
                return it->second.tcb;
            }
        }

        const int64_t tls_size = tls_info[1];
        const int64_t tls_align = tls_info[3] > 64 ? tls_info[3] : 64;
        const int64_t tls_init = tls_info[4];
        const size_t page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
        const size_t raw_bytes = align_up(static_cast<size_t>(tls_size) + 64u + static_cast<size_t>(tls_align), page);
        void* raw = ::mmap(nullptr, raw_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (raw == MAP_FAILED) {
            return reinterpret_cast<void*>(static_cast<uintptr_t>(tls_info[2]));
        }
        uintptr_t base = reinterpret_cast<uintptr_t>(raw);
        uintptr_t tcb_u = (base + static_cast<size_t>(tls_size) + static_cast<size_t>(tls_align - 1))
                        & ~static_cast<uintptr_t>(tls_align - 1);
        auto* tcb = reinterpret_cast<uint8_t*>(tcb_u);
        uintptr_t self_ptr = tcb_u;
        std::memcpy(tcb, &self_ptr, sizeof(self_ptr));
        // Copy module SSP canary slot [5] if initialized on template TCB
        const auto* tmpl_tcb = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(tls_info[2]));
        if (tmpl_tcb) {
            reinterpret_cast<uint64_t*>(tcb)[5] = tmpl_tcb[5];
        }
        if (tls_init > 0) {
            const auto* src_img = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(tls_info[0]));
            std::memcpy(tcb - tls_init, src_img + (tls_size - tls_init), static_cast<size_t>(tls_init));
        }

        bool registered = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (auto it = live_mods_.find(mod_id); it != live_mods_.end()) {
                if (auto bit = ts->blocks.find(mod_id); bit != ts->blocks.end()) {
                    // Race safeguard (same thread won't race, defensive)
                    ::munmap(raw, raw_bytes);
                    return bit->second.tcb;
                }
                ts->blocks[mod_id] = WjitTlsBlock{raw, raw_bytes, tcb};
                it->second.push_back(ts);
                registered = true;
            }
        }
        if (!registered) {
            ::munmap(raw, raw_bytes);
            return reinterpret_cast<void*>(static_cast<uintptr_t>(tls_info[2]));
        }
        return tcb;
    }

private:
    WjitTlsRegistry() = default;

    static void thread_dtor(void* p) {
        auto* ts = static_cast<WjitThreadTlsState*>(p);
        if (!ts) return;
        auto& reg = instance();
        std::vector<WjitTlsBlock> to_free;
        {
            std::lock_guard<std::mutex> lk(reg.mu_);
            for (const auto& [mid, blk] : ts->blocks) {
                to_free.push_back(blk);
                if (auto it = reg.live_mods_.find(mid); it != reg.live_mods_.end()) {
                    auto& vec = it->second;
                    vec.erase(std::remove(vec.begin(), vec.end(), ts), vec.end());
                }
            }
            ts->blocks.clear();
        }
        for (const auto& b : to_free) {
            if (b.raw && b.bytes) ::munmap(b.raw, b.bytes);
        }
        delete ts;
    }

    void ensure_key() {
        std::call_once(key_once_, [&]() {
            if (::pthread_key_create(&key_, &WjitTlsRegistry::thread_dtor) != 0) {
                std::abort();
            }
        });
    }

    std::once_flag key_once_;
    pthread_key_t key_{};
    std::atomic<uint64_t> next_mod_id_{1};
    std::mutex mu_;
    std::unordered_map<uint64_t, std::vector<WjitThreadTlsState*>> live_mods_;
    std::unordered_map<uint64_t, void*> thread_tramps_;
};

extern "C" void* warpcc_host_rt_tls_get(uint64_t mod_id, const int64_t* tls_info) {
    return WjitTlsRegistry::instance().get_or_alloc(mod_id, tls_info);
}

extern "C" long warpcc_host_rt_thread_spawn(uint64_t mod_id, void* arg, long stack_bytes) {
    using TrampFn = void* (*)(void*);
    void* tr = WjitTlsRegistry::instance().get_thread_tramp(mod_id);
    if (!tr) return -ENOSYS;
    pthread_attr_t attr;
    if (::pthread_attr_init(&attr) != 0) return -ENOMEM;
    ::pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    size_t s = stack_bytes > 0 ? static_cast<size_t>(stack_bytes) : (2u << 20);
    if (s < (256u << 10)) s = 256u << 10;
    ::pthread_attr_setstacksize(&attr, s);
    pthread_t th{};
    int e = ::pthread_create(&th, &attr, reinterpret_cast<TrampFn>(tr), arg);
    ::pthread_attr_destroy(&attr);
    return e == 0 ? 1L : -static_cast<long>(e);
}

extern "C" void warpcc_host_rt_thread_exit() {
    ::pthread_exit(nullptr);
}

extern "C" char** warpcc_host_rt_environ() {
    return environ;
}

extern "C" void* warpcc_host_rt_aligned_alloc(size_t al, size_t n) {
    size_t a = sizeof(void*);
    while (a < al && a < (1ULL << 20)) a <<= 1;
    void* p = nullptr;
    if (::posix_memalign(&p, a, n ? n : 1) != 0) return nullptr;
    return p;
}

extern "C" void* warpcc_host_rt_malloc(size_t n) { return std::malloc(n ? n : 1); }
extern "C" void* warpcc_host_rt_realloc(void* p, size_t n) { return std::realloc(p, n); }
extern "C" void warpcc_host_rt_free(void* p) { std::free(p); }

void* lookup_builtin_rt_sym(std::string_view name) {
    if (name == "__warpcc_jit_tls_get") return reinterpret_cast<void*>(&warpcc_host_rt_tls_get);
    if (name == "__warpcc_jit_environ") return reinterpret_cast<void*>(&warpcc_host_rt_environ);
    if (name == "__warpcc_jit_aligned_alloc") return reinterpret_cast<void*>(&warpcc_host_rt_aligned_alloc);
    if (name == "__warpcc_jit_thread_spawn") return reinterpret_cast<void*>(&warpcc_host_rt_thread_spawn);
    if (name == "__warpcc_jit_thread_exit") return reinterpret_cast<void*>(&warpcc_host_rt_thread_exit);
    if (name == "malloc") return reinterpret_cast<void*>(&warpcc_host_rt_malloc);
    if (name == "realloc") return reinterpret_cast<void*>(&warpcc_host_rt_realloc);
    if (name == "free") return reinterpret_cast<void*>(&warpcc_host_rt_free);
    return nullptr;
}

void* lookup_os_libc_sym(const char* name) {
    static void* libc_handle = []() -> void* {
#if defined(__APPLE__)
        void* h = ::dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY | RTLD_NOLOAD);
        if (!h) h = ::dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY | RTLD_LOCAL);
        return h;
#else
        void* h = ::dlopen("libc.so.6", RTLD_LAZY | RTLD_NOLOAD);
        if (!h) h = ::dlopen("libc.so.6", RTLD_LAZY | RTLD_LOCAL);
        return h;
#endif
    }();
    if (!libc_handle) return ::dlsym(RTLD_DEFAULT, name);
    void* addr = ::dlsym(libc_handle, name);
    if (!addr && name[0] == '_' && name[1] != '\0') addr = ::dlsym(libc_handle, name + 1);
    return addr;
}

// Build minimal scrubbed envp for compiler zygote (avoids leaking host secrets/tokens)
std::vector<std::string> build_scrubbed_env() {
    std::vector<std::string> keep;
    for (const char* k : {"PATH", "HOME", "TMPDIR", "LANG", "LC_ALL", "TZ"}) {
        if (const char* v = std::getenv(k); v && *v) {
            keep.push_back(std::string(k) + "=" + v);
        }
    }
    return keep;
}

struct ZygoteWorker {
    std::mutex mu;
    int srv_fd = -1;
    pid_t srv_pid = -1;

    void stop_locked() {
        if (srv_fd >= 0) {
            ::close(srv_fd);
            srv_fd = -1;
        }
        if (srv_pid > 0) {
            int st = 0;
            // Give zygote a brief moment to exit cleanly on EOF, then force-kill if stuck
            for (int i = 0; i < 50; ++i) {
                pid_t w = ::waitpid(srv_pid, &st, WNOHANG);
                if (w == srv_pid || (w < 0 && errno != EINTR)) {
                    srv_pid = -1;
                    return;
                }
                ::usleep(1000);
            }
            ::kill(srv_pid, SIGKILL);
            while (::waitpid(srv_pid, &st, 0) < 0 && errno == EINTR) {}
            srv_pid = -1;
        }
    }

    bool ensure_started_locked(const std::string& warpcc_bin, int language, std::string& err) {
        if (srv_fd >= 0 && srv_pid > 0) return true;
        stop_locked();

        int sv[2] = {-1, -1};
#if defined(SOCK_CLOEXEC)
        int sock_rc = ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv);
#else
        int sock_rc = ::socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
#endif
        if (sock_rc != 0) {
            err = std::string("socketpair failed: ") + std::strerror(errno);
            return false;
        }
        for (int fd : {sv[0], sv[1]}) {
            int fl = ::fcntl(fd, F_GETFD, 0);
            if (fl >= 0) ::fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
        }
#if defined(SO_NOSIGPIPE)
        int one = 1;
        ::setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

        posix_spawn_file_actions_t fa;
        ::posix_spawn_file_actions_init(&fa);
        ::posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
        ::posix_spawn_file_actions_adddup2(&fa, sv[1], 1);
        ::posix_spawn_file_actions_addclose(&fa, sv[0]);
        ::posix_spawn_file_actions_addclose(&fa, sv[1]);

        posix_spawnattr_t attr;
        ::posix_spawnattr_init(&attr);
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
        short sflags = POSIX_SPAWN_CLOEXEC_DEFAULT;
        ::posix_spawnattr_setflags(&attr, sflags);
        ::posix_spawn_file_actions_addinherit_np(&fa, 2);
#endif

        std::string a0 = warpcc_bin;
        std::string a1 = "--jit-server";
        std::string a2 = (language == WARPCC_LANG_C23) ? "--jit-lang=c" : "--jit-lang=c++";
        char* argv[] = {a0.data(), a1.data(), a2.data(), nullptr};

        auto env_storage = build_scrubbed_env();
        std::vector<char*> envp;
        envp.reserve(env_storage.size() + 1);
        for (auto& s : env_storage) envp.push_back(s.data());
        envp.push_back(nullptr);

        pid_t pid = -1;
        int rc = ::posix_spawn(&pid, warpcc_bin.c_str(), &fa, &attr, argv, envp.data());
        ::posix_spawnattr_destroy(&attr);
        ::posix_spawn_file_actions_destroy(&fa);
        ::close(sv[1]);

        if (rc != 0) {
            ::close(sv[0]);
            err = std::string("posix_spawn('") + warpcc_bin + " --jit-server') failed: " + std::strerror(rc);
            return false;
        }
        srv_fd = sv[0];
        srv_pid = pid;
        return true;
    }

    ~ZygoteWorker() {
        std::lock_guard<std::mutex> lk(mu);
        stop_locked();
    }
};

// ---------------------------------------------------------------------------
// 5-phase hardened WJIT0002 loader helpers
// ---------------------------------------------------------------------------
struct ValidatedWjit {
    WjitHeader hdr{};
    uint64_t off_code = 0;
    uint64_t off_rodata = 0;
    uint64_t off_data = 0;
    uint64_t off_imports = 0;
    uint64_t off_exports = 0;
    uint64_t off_crelocs = 0;
    uint64_t off_drelocs = 0;
    uint64_t off_strtab = 0;
    const char* strtab = nullptr;
    size_t page = 4096;
    size_t ro_align = 16;
    size_t rw_align = 16;
    size_t rw_logical = 0;
};

bool validate_wjit_blob(const uint8_t* blob, size_t blob_len, ValidatedWjit& v, std::string& err) {
    if (!blob || blob_len < sizeof(WjitHeader)) {
        err = "invalid WJIT blob: shorter than header";
        return false;
    }
    std::memcpy(&v.hdr, blob, sizeof(v.hdr));
    if (v.hdr.magic != kWjitMagic) {
        err = "invalid WJIT blob: bad magic (expected WJIT0002)";
        return false;
    }
#if defined(__aarch64__)
    constexpr uint16_t kHostArch = WJIT_ARCH_A64;
#elif defined(__x86_64__)
    constexpr uint16_t kHostArch = WJIT_ARCH_X64;
#else
#error "libwarpcc supports arm64 and x86_64 only"
#endif

#if defined(__APPLE__)
    constexpr uint16_t kHostOs = WJIT_OS_MACOS;
#elif defined(__linux__)
    constexpr uint16_t kHostOs = WJIT_OS_LINUX;
#else
#error "libwarpcc supports macOS and Linux only"
#endif

    if (v.hdr.arch != kHostArch || v.hdr.os != kHostOs) {
        err = "WJIT blob arch/os mismatch for current host";
        return false;
    }
    if (v.hdr.code_size == 0 || v.hdr.code_size > (64u << 20) || v.hdr.rodata_size > (64u << 20)
        || v.hdr.data_size > (64u << 20) || v.hdr.bss_size > (256u << 20) || v.hdr.strtab_size == 0
        || v.hdr.strtab_size > (16u << 20) || v.hdr.n_imports > 65536u || v.hdr.n_exports > 65536u
        || v.hdr.n_code_relocs > (4u << 20) || v.hdr.n_data_relocs > (4u << 20)) {
        err = "invalid WJIT blob: section size or table count out of bounds";
        return false;
    }
#if defined(__aarch64__)
    if ((v.hdr.code_size & 3u) != 0) {
        err = "invalid WJIT blob: ARM64 code_size must be 4-byte aligned";
        return false;
    }
#endif
    v.rw_logical = size_t(v.hdr.data_size) + size_t(v.hdr.bss_size);
    if ((v.hdr.flags & WJIT_FLAG_HAS_INIT)) {
        if (v.hdr.init_offset >= v.hdr.code_size) {
            err = "invalid WJIT blob: init_offset out of range";
            return false;
        }
#if defined(__aarch64__)
        if ((v.hdr.init_offset & 3u) != 0) {
            err = "invalid WJIT blob: unaligned ARM64 init_offset";
            return false;
        }
#endif
    }
    if ((v.hdr.flags & WJIT_FLAG_HAS_FINI)) {
        if (v.hdr.fini_offset >= v.hdr.code_size) {
            err = "invalid WJIT blob: fini_offset out of range";
            return false;
        }
#if defined(__aarch64__)
        if ((v.hdr.fini_offset & 3u) != 0) {
            err = "invalid WJIT blob: unaligned ARM64 fini_offset";
            return false;
        }
#endif
    }
    if ((v.hdr.flags & WJIT_FLAG_HAS_MOD_ID)) {
        if (v.hdr.mod_id_offset == kNoOffset || uint64_t(v.hdr.mod_id_offset) + 8 > v.rw_logical) {
            err = "invalid WJIT blob: mod_id_offset out of range";
            return false;
        }
    }

    v.off_code = sizeof(WjitHeader);
    v.off_rodata = v.off_code + v.hdr.code_size;
    v.off_data = v.off_rodata + v.hdr.rodata_size;
    v.off_imports = v.off_data + v.hdr.data_size;
    v.off_exports = v.off_imports + uint64_t(v.hdr.n_imports) * sizeof(WjitImport);
    v.off_crelocs = v.off_exports + uint64_t(v.hdr.n_exports) * sizeof(WjitExport);
    v.off_drelocs = v.off_crelocs + uint64_t(v.hdr.n_code_relocs) * sizeof(WjitCodeReloc);
    v.off_strtab = v.off_drelocs + uint64_t(v.hdr.n_data_relocs) * sizeof(WjitDataReloc);
    const uint64_t total_expected = v.off_strtab + v.hdr.strtab_size;
    if (total_expected != blob_len) {
        err = "invalid WJIT blob: truncated or trailing payload size mismatch";
        return false;
    }

    v.strtab = reinterpret_cast<const char*>(blob + v.off_strtab);
    if (v.strtab[v.hdr.strtab_size - 1] != '\0') {
        err = "invalid WJIT blob: strtab missing NUL terminator";
        return false;
    }

    v.page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    v.ro_align = v.hdr.rodata_align ? size_t(v.hdr.rodata_align) : 16u;
    v.rw_align = v.hdr.rw_align ? size_t(v.hdr.rw_align) : 16u;
    if (!is_pow2(v.ro_align) || v.ro_align > 65536u) {
        err = "invalid WJIT blob: invalid rodata_align";
        return false;
    }
    if (!is_pow2(v.rw_align) || v.rw_align > 65536u) {
        err = "invalid WJIT blob: invalid rw_align";
        return false;
    }

    auto seg_limit = [&](uint32_t seg, uint64_t& lim) -> bool {
        switch (seg) {
            case WJIT_SEG_CODE: lim = v.hdr.code_size; return true;
            case WJIT_SEG_RODATA: lim = v.hdr.rodata_size; return true;
            case WJIT_SEG_RW: lim = v.rw_logical; return true;
            default: return false;
        }
    };

    // Pre-validate ALL exports before mmap
    for (uint32_t i = 0; i < v.hdr.n_exports; ++i) {
        WjitExport ex{};
        std::memcpy(&ex, blob + v.off_exports + size_t(i) * sizeof(WjitExport), sizeof(ex));
        if (ex.name_off >= v.hdr.strtab_size) {
            err = "invalid WJIT blob: export name_off out of bounds";
            return false;
        }
        uint64_t lim = 0;
        if (!seg_limit(ex.seg, lim)) {
            err = "invalid WJIT blob: export segment invalid";
            return false;
        }
        if (ex.seg == WJIT_SEG_CODE) {
            if (ex.off >= lim) {
                err = "invalid WJIT blob: code export offset out of bounds";
                return false;
            }
#if defined(__aarch64__)
            if ((ex.off & 3u) != 0) {
                err = "invalid WJIT blob: unaligned ARM64 code export";
                return false;
            }
#endif
        } else if (ex.off > lim) {
            err = "invalid WJIT blob: data export offset out of bounds";
            return false;
        }
    }

    // Pre-validate ALL data relocs before mmap
    for (uint32_t i = 0; i < v.hdr.n_data_relocs; ++i) {
        WjitDataReloc dr{};
        std::memcpy(&dr, blob + v.off_drelocs + size_t(i) * sizeof(WjitDataReloc), sizeof(dr));
        if (uint64_t(dr.at_rw_off) + 8 > v.rw_logical) {
            err = "invalid WJIT blob: data reloc offset out of bounds";
            return false;
        }
        uint64_t lim = 0;
        if (!seg_limit(dr.target_seg, lim) || dr.target_off > lim) {
            err = "invalid WJIT blob: data reloc target out of bounds";
            return false;
        }
    }

    // Pre-validate ALL code relocs (kind, alignment, checked __int128 off+addend bounds) before mmap
    for (uint32_t i = 0; i < v.hdr.n_code_relocs; ++i) {
        WjitCodeReloc r{};
        std::memcpy(&r, blob + v.off_crelocs + size_t(i) * sizeof(WjitCodeReloc), sizeof(r));
        if (uint64_t(r.at) + 4 > v.hdr.code_size) {
            err = "invalid WJIT blob: code reloc offset out of bounds";
            return false;
        }
#if defined(__aarch64__)
        if (r.kind != WJIT_RELOC_A64_CALL26 && r.kind != WJIT_RELOC_A64_ADR_PAGE21 && r.kind != WJIT_RELOC_A64_LO12) {
            err = "invalid WJIT blob: non-ARM64 relocation kind on ARM64 host";
            return false;
        }
        if ((r.at & 3u) != 0) {
            err = "invalid WJIT blob: unaligned ARM64 code reloc";
            return false;
        }
#elif defined(__x86_64__)
        if (r.kind != WJIT_RELOC_X64_CALL_REL32 && r.kind != WJIT_RELOC_X64_REL32 && r.kind != WJIT_RELOC_X64_IMAGE_OFF32) {
            err = "invalid WJIT blob: non-x86_64 relocation kind on x86_64 host";
            return false;
        }
#endif
        if (r.target_seg == WJIT_SEG_IMPORT) {
            if (r.target_idx_or_off >= v.hdr.n_imports || r.addend != 0) {
                err = "invalid WJIT blob: import reloc out of bounds";
                return false;
            }
        } else {
            uint64_t lim = 0;
            if (!seg_limit(r.target_seg, lim)) {
                err = "invalid WJIT blob: code reloc target segment invalid";
                return false;
            }
            if (r.target_idx_or_off > lim) {
                err = "invalid WJIT blob: code reloc target offset out of segment bounds";
                return false;
            }
            __int128 eff = static_cast<__int128>(r.target_idx_or_off) + static_cast<__int128>(r.addend);
            if (r.kind == WJIT_RELOC_X64_REL32) {
                // x86_64 RIP-relative instructions with trailing immediates (1/2/4/8 bytes) fold -tail into
                // r.addend, so targeting offset 0 in .rodata/.data legitimately yields eff in [-8, lim].
                if (eff < -8 || eff > static_cast<__int128>(lim)) {
                    err = "invalid WJIT blob: code reloc target+addend out of segment bounds";
                    return false;
                }
                if (eff < 0 && uint64_t(r.at) + 4 + static_cast<uint64_t>(-eff) > v.hdr.code_size) {
                    err = "invalid WJIT blob: x64 rel32 trailing immediate out of code bounds";
                    return false;
                }
            } else if (eff < 0 || eff > static_cast<__int128>(lim)) {
                err = "invalid WJIT blob: code reloc target+addend out of segment bounds";
                return false;
            }
        }
    }
    return true;
}

} // namespace

struct WarpccJitCtx {
    std::string warpcc_bin;
    int opt_level = 3;
    bool enable_plugins = true;
    bool march_native = true;
    bool allow_default_dlsym = false;
    bool allow_host_includes = false;
    int compile_timeout_ms = kDefaultTimeoutMs;
    int language = WARPCC_LANG_CXX23;
    std::unordered_map<std::string, void*> host_syms;
    std::vector<std::string> extra_flags;

    std::mutex pool_mu;
    std::condition_variable pool_cv;
    std::vector<std::unique_ptr<ZygoteWorker>> workers;
    std::vector<size_t> idle_workers;

    size_t acquire_worker() {
        std::unique_lock<std::mutex> lk(pool_mu);
        pool_cv.wait(lk, [&]() { return !idle_workers.empty(); });
        size_t idx = idle_workers.back();
        idle_workers.pop_back();
        return idx;
    }

    void release_worker(size_t idx) {
        {
            std::lock_guard<std::mutex> lk(pool_mu);
            idle_workers.push_back(idx);
        }
        pool_cv.notify_one();
    }

    ~WarpccJitCtx() {
        workers.clear();
    }
};

struct WarpccJitMod {
    uint8_t* rx = nullptr;
    size_t rx_size = 0;
    uint8_t* rw_map_base = nullptr;
    size_t rw_map_size = 0;
    uint8_t* rw = nullptr;
    size_t rw_size = 0;
    bool single_mapping = false;
    bool init_ran = false;
    uint32_t flags = 0;
    uint32_t fini_offset = kNoOffset;
    uint64_t mod_id = 0;
    std::unordered_map<std::string, void*> exports;
};

extern "C" {

uint32_t warpcc_jit_abi_version(void) {
    return WARPCC_JIT_ABI_VERSION;
}

void warpcc_jit_opts_init(WarpccJitOpts* opts) {
    if (!opts) return;
    std::memset(opts, 0, sizeof(*opts));
    opts->opt_level = 3;
    opts->enable_plugins = 1;
    opts->march_native = 1;
    opts->allow_default_dlsym = 0;
    opts->allow_host_includes = 0;
    opts->compile_timeout_ms = kDefaultTimeoutMs;
    opts->max_workers = kDefaultWorkers;
    opts->language = WARPCC_LANG_CXX23;
}

WarpccJitCtx* warpcc_jit_create(const WarpccJitOpts* opts, char** err_out) {
    try {
        if (err_out) *err_out = nullptr;

        std::string bin = find_warpcc_bin(opts ? opts->warpcc_bin : nullptr);
        if (bin.empty()) {
            set_out_str(err_out, "warpcc binary not found (set opts->warpcc_bin, $WARPCC_BIN, or install ~/.ftlc/bin/warpcc)");
            return nullptr;
        }

        auto ctx = std::make_unique<WarpccJitCtx>();
        ctx->warpcc_bin = std::move(bin);
        int n_workers = kDefaultWorkers;
        if (opts) {
            ctx->opt_level = (opts->opt_level == 0) ? 0 : 3;
            ctx->enable_plugins = (opts->enable_plugins != 0);
            ctx->march_native = (opts->march_native != 0);
            ctx->allow_default_dlsym = (opts->allow_default_dlsym != 0);
            ctx->allow_host_includes = (opts->allow_host_includes != 0);
            ctx->compile_timeout_ms = (opts->compile_timeout_ms == 0) ? kDefaultTimeoutMs : opts->compile_timeout_ms;
            ctx->language = (opts->language == WARPCC_LANG_C23) ? WARPCC_LANG_C23 : WARPCC_LANG_CXX23;
            if (opts->max_workers > 0) n_workers = std::min(opts->max_workers, 32);
            if (opts->host_syms) {
                for (size_t i = 0; i < opts->n_host_syms; ++i) {
                    if (opts->host_syms[i].name && opts->host_syms[i].addr) {
                        ctx->host_syms[opts->host_syms[i].name] = opts->host_syms[i].addr;
                    }
                }
            }
            if (opts->extra_flags) {
                if (opts->n_extra_flags > 64) {
                    set_out_str(err_out, "warpcc_jit_create: extra_flags exceeds 64-flag limit");
                    return nullptr;
                }
                for (size_t i = 0; i < opts->n_extra_flags; ++i) {
                    if (opts->extra_flags[i] && *opts->extra_flags[i]) {
                        if (!is_allowed_extra_flag(opts->extra_flags[i])) {
                            set_out_str(err_out, std::string("warpcc_jit_create: disallowed extra_flag '")
                                                     + opts->extra_flags[i] + "'");
                            return nullptr;
                        }
                        ctx->extra_flags.emplace_back(opts->extra_flags[i]);
                    }
                }
            }
        }

        // Create worker pool and pre-warm worker 0 immediately (additional workers lazy-spawn on concurrency)
        ctx->workers.reserve(static_cast<size_t>(n_workers));
        ctx->idle_workers.reserve(static_cast<size_t>(n_workers));
        for (int i = 0; i < n_workers; ++i) {
            ctx->workers.push_back(std::make_unique<ZygoteWorker>());
            ctx->idle_workers.push_back(static_cast<size_t>(i));
        }

        std::string err;
        {
            std::lock_guard<std::mutex> lk(ctx->workers[0]->mu);
            if (!ctx->workers[0]->ensure_started_locked(ctx->warpcc_bin, ctx->language, err)) {
                set_out_str(err_out, err);
                return nullptr;
            }
        }
        return ctx.release();
    } catch (const std::exception& e) {
        set_out_str(err_out, std::string("warpcc_jit_create exception: ") + e.what());
        return nullptr;
    } catch (...) {
        set_out_str(err_out, "warpcc_jit_create unknown exception");
        return nullptr;
    }
}

void warpcc_jit_destroy(WarpccJitCtx* ctx) {
    try {
        delete ctx;
    } catch (...) {
    }
}

int warpcc_jit_compile_blob(
    WarpccJitCtx* ctx,
    const char*   cpp_src,
    size_t        cpp_len,
    uint8_t**     blob_out,
    size_t*       blob_len_out,
    char**        diag_json_out) {
    try {
        if (blob_out) *blob_out = nullptr;
        if (blob_len_out) *blob_len_out = 0;
        if (diag_json_out) *diag_json_out = nullptr;

        if (!ctx) {
            set_out_str(diag_json_out, "warpcc_jit_compile_blob: NULL context");
            return -1;
        }
        if (!cpp_src && cpp_len > 0) {
            set_out_str(diag_json_out, "warpcc_jit_compile_blob: NULL source buffer");
            return -1;
        }
        if (cpp_len > (32u << 20)) {
            set_out_str(diag_json_out, "warpcc_jit_compile_blob: source exceeds 32 MiB limit");
            return -1;
        }

        std::vector<std::string> flags;
        if (ctx->language == WARPCC_LANG_C23) {
            flags.push_back("-std=c23");
            flags.push_back(ctx->opt_level == 0 ? "-O0" : "-O3");
        } else {
            flags.push_back("-std=c++23");
            flags.push_back(ctx->opt_level == 0 ? "-O0" : "-O3");
            flags.push_back("-fno-exceptions");
        }
        if (!ctx->enable_plugins) flags.push_back("--no-plugins");
        if (!ctx->allow_host_includes) flags.push_back("--no-host-includes");
#if defined(__linux__)
        if (ctx->march_native) flags.push_back("-march=native");
#endif
        for (const auto& f : ctx->extra_flags) flags.push_back(f);
        if (flags.size() > 128) {
            set_out_str(diag_json_out, "warpcc_jit_compile_blob: too many compiler flags");
            return -1;
        }

        std::string args_blob;
        for (const auto& f : flags) {
            args_blob.append(f);
            args_blob.push_back('\0');
        }
        if (args_blob.size() > (256u << 10)) {
            set_out_str(diag_json_out, "warpcc_jit_compile_blob: compiler flags payload too large");
            return -1;
        }

        WjitSrvReqHdr req{
            kSrvReqMagic,
            static_cast<uint32_t>(flags.size()),
            static_cast<uint32_t>(args_blob.size()),
            static_cast<uint32_t>(cpp_len),
        };

        size_t widx = ctx->acquire_worker();
        struct WorkerRelease {
            WarpccJitCtx* c;
            size_t i;
            ~WorkerRelease() { c->release_worker(i); }
        } release_guard{ctx, widx};

        ZygoteWorker& w = *ctx->workers[widx];
        std::lock_guard<std::mutex> lk(w.mu);

        for (int attempt = 0; attempt < 2; ++attempt) {
            std::string err;
            if (!w.ensure_started_locked(ctx->warpcc_bin, ctx->language, err)) {
                set_out_str(diag_json_out, err);
                return -1;
            }
            const int tmo = ctx->compile_timeout_ms;
            const auto deadline = tmo >= 0
                ? (std::chrono::steady_clock::now() + std::chrono::milliseconds(tmo))
                : std::chrono::steady_clock::time_point::max();

            bool ok = write_exact_timeout(w.srv_fd, &req, sizeof(req), tmo, deadline)
                && (args_blob.empty() || write_exact_timeout(w.srv_fd, args_blob.data(), args_blob.size(), tmo, deadline))
                && (cpp_len == 0 || write_exact_timeout(w.srv_fd, cpp_src, cpp_len, tmo, deadline));
            WjitSrvRespHdr resp{};
            if (ok) ok = read_exact_timeout(w.srv_fd, &resp, sizeof(resp), tmo, deadline) && resp.magic == kSrvRespMagic;
            if (!ok) {
                w.stop_locked();
                if (tmo >= 0 && std::chrono::steady_clock::now() >= deadline) {
                    set_out_str(diag_json_out, "warpcc --jit-server compile timed out");
                    return -6;
                }
                if (attempt == 0) continue;
                set_out_str(diag_json_out, "warpcc --jit-server connection broken after respawn");
                return -2;
            }
            if (resp.blob_bytes > kMaxBlobWireBytes || resp.diag_bytes > kMaxDiagWireBytes) {
                w.stop_locked();
                set_out_str(diag_json_out, "warpcc --jit-server response size exceeds safety cap");
                return -2;
            }

            std::vector<uint8_t> blob(resp.blob_bytes);
            if (resp.blob_bytes > 0 && !read_exact_timeout(w.srv_fd, blob.data(), resp.blob_bytes, tmo, deadline)) {
                w.stop_locked();
                set_out_str(diag_json_out, "warpcc --jit-server truncated blob payload");
                return -2;
            }
            std::string diag(resp.diag_bytes, '\0');
            if (resp.diag_bytes > 0 && !read_exact_timeout(w.srv_fd, diag.data(), resp.diag_bytes, tmo, deadline)) {
                w.stop_locked();
                set_out_str(diag_json_out, "warpcc --jit-server truncated diagnostic payload");
                return -2;
            }

            if (!diag.empty() && diag_json_out) *diag_json_out = dup_cstr(diag);
            if (resp.exit_code != 0) {
                if (diag_json_out && !*diag_json_out) {
                    set_out_str(diag_json_out, "warpcc compilation failed with exit code " + std::to_string(resp.exit_code));
                }
                return resp.exit_code;
            }
            if (blob.empty()) {
                set_out_str(diag_json_out, "warpcc produced empty WJIT blob");
                return -3;
            }

            if (blob_out) {
                auto* buf = static_cast<uint8_t*>(std::malloc(blob.size()));
                if (!buf) {
                    set_out_str(diag_json_out, "out of memory allocating WJIT blob");
                    return -4;
                }
                std::memcpy(buf, blob.data(), blob.size());
                *blob_out = buf;
            }
            if (blob_len_out) *blob_len_out = blob.size();
            return 0;
        }
        return -2;
    } catch (const std::exception& e) {
        set_out_str(diag_json_out, std::string("warpcc_jit_compile_blob exception: ") + e.what());
        return -1;
    } catch (...) {
        set_out_str(diag_json_out, "warpcc_jit_compile_blob unknown exception");
        return -1;
    }
}

WarpccJitMod* warpcc_jit_load_blob(
    WarpccJitCtx*        ctx,
    const uint8_t*       blob,
    size_t               blob_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               err_out) {
    try {
        if (err_out) *err_out = nullptr;

        // Phase 1: Full validation of header, alignments, exports, data relocs, and code relocs BEFORE mmap
        ValidatedWjit v{};
        std::string verr;
        if (!validate_wjit_blob(blob, blob_len, v, verr)) {
            set_out_str(err_out, verr);
            return nullptr;
        }

        // Phase 2: Resolve all external imports under explicit closed-world / runtime-OS policy
        std::unordered_map<std::string, void*> sym_override;
        if (extra_syms) {
            for (size_t i = 0; i < n_extra_syms; ++i) {
                if (extra_syms[i].name && extra_syms[i].addr) sym_override[extra_syms[i].name] = extra_syms[i].addr;
            }
        }
        const bool allow_dlsym = ctx && ctx->allow_default_dlsym;

        std::vector<void*> import_addrs(v.hdr.n_imports, nullptr);
        for (uint32_t i = 0; i < v.hdr.n_imports; ++i) {
            WjitImport imp{};
            std::memcpy(&imp, blob + v.off_imports + size_t(i) * sizeof(WjitImport), sizeof(imp));
            if (imp.name_off >= v.hdr.strtab_size) {
                set_out_str(err_out, "invalid WJIT blob: import name_off out of bounds");
                return nullptr;
            }
            const char* name = v.strtab + imp.name_off;
            void* addr = nullptr;
            if (auto it = sym_override.find(name); it != sym_override.end()) addr = it->second;
            else if (ctx) {
                if (auto it2 = ctx->host_syms.find(name); it2 != ctx->host_syms.end()) addr = it2->second;
            }
            if (!addr) addr = lookup_builtin_rt_sym(name);
            if (!addr && (imp.flags & WJIT_IMP_RUNTIME_OS)) {
                addr = lookup_os_libc_sym(name);
            }
            if (!addr && allow_dlsym) {
                addr = ::dlsym(RTLD_DEFAULT, name);
                if (!addr && name[0] == '_' && name[1] != '\0') addr = ::dlsym(RTLD_DEFAULT, name + 1);
            }
            if (!addr) {
                set_out_str(err_out, std::string("unresolved WJIT host symbol '") + name
                                         + (allow_dlsym ? "'" : "' (not in host_syms; allow_default_dlsym=0)"));
                return nullptr;
            }
            import_addrs[i] = addr;
        }

        // Phase 3: Map RX and RW slabs with full over-page alignment support (up to 64 KiB)
        constexpr size_t kVeneerBytes = 16;
        const size_t veneers_off = align_up(v.hdr.code_size, 16);
        const size_t rodata_off = align_up(veneers_off + size_t(v.hdr.n_imports) * kVeneerBytes, v.ro_align);
        const size_t rx_extra = v.ro_align > v.page ? v.ro_align : 0u;
        const size_t rx_size = align_up(std::max<size_t>(rodata_off + v.hdr.rodata_size + rx_extra, 16), v.page);
        const size_t rw_extra = v.rw_align > v.page ? v.rw_align : 0u;
        const size_t rw_map_size = align_up(std::max<size_t>(v.rw_logical + rw_extra, 16), v.page);

        uint8_t* rx = nullptr;
        uint8_t* rw_map_base = nullptr;
        uint8_t* rw = nullptr;
        bool single_mapping = false;

#if defined(__APPLE__) && defined(__aarch64__)
        void* rx_map = ::mmap(nullptr, rx_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                              MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
        if (rx_map == MAP_FAILED) {
            set_out_str(err_out, std::string("mmap(MAP_JIT) failed: ") + std::strerror(errno));
            return nullptr;
        }
        rx = static_cast<uint8_t*>(rx_map);

        // Try multiple nearby hints within +/- 1 GiB so ARM64 ADRP (+/- 4 GiB) always reaches RW
        auto in_reach = [&](uintptr_t a, uintptr_t b) -> bool {
            int64_t d = (b >= a) ? static_cast<int64_t>(b - a) : -static_cast<int64_t>(a - b);
            return d > -(1LL << 31) && d < (1LL << 31);
        };
        const uintptr_t rx_u = reinterpret_cast<uintptr_t>(rx);
        const int64_t step = 64LL << 20;
        const int64_t hint_offs[] = {
            static_cast<int64_t>(rx_size),
            -static_cast<int64_t>(rw_map_size),
            step, -step, 2 * step, -2 * step, 4 * step, -4 * step, 8 * step, -8 * step
        };
        for (int64_t ho : hint_offs) {
            uintptr_t cand_hint = static_cast<uintptr_t>(static_cast<int64_t>(rx_u) + ho);
            void* m = ::mmap(reinterpret_cast<void*>(cand_hint), rw_map_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANON, -1, 0);
            if (m == MAP_FAILED) continue;
            uintptr_t mu = reinterpret_cast<uintptr_t>(m);
            if (in_reach(rx_u, mu) && in_reach(rx_u + rx_size, mu + rw_map_size)) {
                rw_map_base = static_cast<uint8_t*>(m);
                break;
            }
            ::munmap(m, rw_map_size);
        }
        if (!rw_map_base) {
            ::munmap(rx, rx_size);
            set_out_str(err_out, "RW slab mapped outside +/- 2 GiB reach of MAP_JIT RX slab");
            return nullptr;
        }
#else
        void* slab = ::mmap(nullptr, rx_size + rw_map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (slab == MAP_FAILED) {
            set_out_str(err_out, std::string("mmap(WJIT slab) failed: ") + std::strerror(errno));
            return nullptr;
        }
        rx = static_cast<uint8_t*>(slab);
        rw_map_base = rx + rx_size;
        single_mapping = true;
#endif
        const uintptr_t rw_aligned = align_up(reinterpret_cast<uintptr_t>(rw_map_base), v.rw_align);
        rw = reinterpret_cast<uint8_t*>(rw_aligned);
        const uintptr_t ro_base_u = align_up(reinterpret_cast<uintptr_t>(rx) + rodata_off, v.ro_align);
        const size_t ro_actual_off = static_cast<size_t>(ro_base_u - reinterpret_cast<uintptr_t>(rx));

        auto cleanup_slabs = [&]() {
            if (single_mapping) {
                if (rx) ::munmap(rx, rx_size + rw_map_size);
            } else {
                if (rw_map_base) ::munmap(rw_map_base, rw_map_size);
                if (rx) ::munmap(rx, rx_size);
            }
        };

        auto seg_addr = [&](uint32_t seg, uint64_t off, uint64_t& out_addr) -> bool {
            switch (seg) {
                case WJIT_SEG_CODE:
                    if (off > v.hdr.code_size) return false;
                    out_addr = reinterpret_cast<uintptr_t>(rx) + off;
                    return true;
                case WJIT_SEG_RODATA:
                    if (off > v.hdr.rodata_size) return false;
                    out_addr = reinterpret_cast<uintptr_t>(rx) + ro_actual_off + off;
                    return true;
                case WJIT_SEG_RW:
                    if (off > v.rw_logical) return false;
                    out_addr = reinterpret_cast<uintptr_t>(rw) + off;
                    return true;
                default:
                    return false;
            }
        };

        // Phase 4: Populate RW & RX slabs and apply relocations safely
        if (v.hdr.data_size > 0) std::memcpy(rw, blob + v.off_data, v.hdr.data_size);
        for (uint32_t i = 0; i < v.hdr.n_data_relocs; ++i) {
            WjitDataReloc dr{};
            std::memcpy(&dr, blob + v.off_drelocs + size_t(i) * sizeof(WjitDataReloc), sizeof(dr));
            uint64_t target = 0;
            if (!seg_addr(dr.target_seg, dr.target_off, target)) {
                cleanup_slabs();
                set_out_str(err_out, "invalid WJIT blob: data reloc target out of bounds");
                return nullptr;
            }
            std::memcpy(rw + dr.at_rw_off, &target, 8);
        }

        {
#if defined(__APPLE__) && defined(__aarch64__)
            MacJitWriteGuard jit_write_guard;
#endif
            std::memcpy(rx, blob + v.off_code, v.hdr.code_size);
            if (v.hdr.rodata_size > 0) std::memcpy(rx + ro_actual_off, blob + v.off_rodata, v.hdr.rodata_size);

            for (uint32_t i = 0; i < v.hdr.n_imports; ++i) {
                uint8_t* ven = rx + veneers_off + size_t(i) * kVeneerBytes;
                uint64_t target = reinterpret_cast<uintptr_t>(import_addrs[i]);
#if defined(__aarch64__)
                uint32_t ldr_x16 = 0x58000050u; // LDR X16, [PC, #8]
                uint32_t br_x16 = 0xD61F0200u;  // BR X16
                std::memcpy(ven + 0, &ldr_x16, 4);
                std::memcpy(ven + 4, &br_x16, 4);
                std::memcpy(ven + 8, &target, 8);
#else
                static constexpr uint8_t jmp_rip0[6] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
                std::memcpy(ven + 0, jmp_rip0, 6);
                std::memcpy(ven + 6, &target, 8);
                ven[14] = 0x90;
                ven[15] = 0x90;
#endif
            }

            for (uint32_t i = 0; i < v.hdr.n_code_relocs; ++i) {
                WjitCodeReloc r{};
                std::memcpy(&r, blob + v.off_crelocs + size_t(i) * sizeof(WjitCodeReloc), sizeof(r));
                uint64_t pc = reinterpret_cast<uintptr_t>(rx) + r.at;
                __int128 target_addr = 0;
                if (r.target_seg == WJIT_SEG_IMPORT) {
                    target_addr = static_cast<__int128>(reinterpret_cast<uintptr_t>(rx) + veneers_off
                                                        + uint64_t(r.target_idx_or_off) * kVeneerBytes);
                } else if (r.kind == WJIT_RELOC_X64_REL32) {
                    uint64_t sym_addr = 0;
                    if (!seg_addr(r.target_seg, r.target_idx_or_off, sym_addr)) {
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: code reloc target out of bounds");
                        return nullptr;
                    }
                    target_addr = static_cast<__int128>(sym_addr) + static_cast<__int128>(r.addend);
                } else {
                    __int128 eff = static_cast<__int128>(r.target_idx_or_off) + static_cast<__int128>(r.addend);
                    uint64_t target_u64 = 0;
                    if (eff < 0 || !seg_addr(r.target_seg, static_cast<uint64_t>(eff), target_u64)) {
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: code reloc target out of bounds");
                        return nullptr;
                    }
                    target_addr = static_cast<__int128>(target_u64);
                }

#if defined(__aarch64__)
                uint64_t target = static_cast<uint64_t>(target_addr);
                switch (r.kind) {
                    case WJIT_RELOC_A64_CALL26: {
                        __int128 diff = static_cast<__int128>(target) - static_cast<__int128>(pc);
                        if (diff >= (static_cast<__int128>(1) << 27) || diff < -(static_cast<__int128>(1) << 27)
                            || (static_cast<int64_t>(diff) & 3) != 0) {
                            cleanup_slabs();
                            set_out_str(err_out, "WJIT A64Call26 target out of +/- 128 MiB range");
                            return nullptr;
                        }
                        uint32_t w = 0;
                        std::memcpy(&w, rx + r.at, 4);
                        w = (w & ~0x03FFFFFFu) | (static_cast<uint32_t>(static_cast<int64_t>(diff) >> 2) & 0x03FFFFFFu);
                        std::memcpy(rx + r.at, &w, 4);
                        break;
                    }
                    case WJIT_RELOC_A64_ADR_PAGE21: {
                        __int128 pages = static_cast<__int128>(target >> 12) - static_cast<__int128>(pc >> 12);
                        if (pages >= (static_cast<__int128>(1) << 20) || pages < -(static_cast<__int128>(1) << 20)) {
                            cleanup_slabs();
                            set_out_str(err_out, "WJIT A64AdrPage21 target out of +/- 4 GiB range");
                            return nullptr;
                        }
                        int64_t p64 = static_cast<int64_t>(pages);
                        uint32_t w = 0;
                        std::memcpy(&w, rx + r.at, 4);
                        w &= ~((3u << 29) | (0x7FFFFu << 5));
                        w |= (static_cast<uint32_t>(p64 & 3) << 29)
                            | ((static_cast<uint32_t>(p64 >> 2) & 0x7FFFFu) << 5);
                        std::memcpy(rx + r.at, &w, 4);
                        break;
                    }
                    case WJIT_RELOC_A64_LO12: {
                        uint32_t w = 0;
                        std::memcpy(&w, rx + r.at, 4);
                        uint32_t scale = a64_lo12_scale(w);
                        if (target & ((1ULL << scale) - 1ULL)) {
                            cleanup_slabs();
                            set_out_str(err_out, "WJIT A64Lo12 misaligned target address");
                            return nullptr;
                        }
                        w &= ~(0xFFFu << 10);
                        w |= static_cast<uint32_t>((target & 0xFFFull) >> scale) << 10;
                        std::memcpy(rx + r.at, &w, 4);
                        break;
                    }
                    default:
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: unsupported ARM64 reloc kind");
                        return nullptr;
                }
#elif defined(__x86_64__)
                switch (r.kind) {
                    case WJIT_RELOC_X64_CALL_REL32:
                    case WJIT_RELOC_X64_REL32: {
                        __int128 rel = target_addr - static_cast<__int128>(pc + 4);
                        if (rel < INT32_MIN || rel > INT32_MAX) {
                            cleanup_slabs();
                            set_out_str(err_out, "WJIT x64 Rel32 target out of 32-bit signed range");
                            return nullptr;
                        }
                        uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(rel));
                        std::memcpy(rx + r.at, &u, 4);
                        break;
                    }
                    case WJIT_RELOC_X64_IMAGE_OFF32: {
                        __int128 rel = target_addr - static_cast<__int128>(reinterpret_cast<uintptr_t>(rx));
                        if (rel < INT32_MIN || rel > INT32_MAX) {
                            cleanup_slabs();
                            set_out_str(err_out, "WJIT x64 ImageOff32 target out of 32-bit range");
                            return nullptr;
                        }
                        uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(rel));
                        std::memcpy(rx + r.at, &u, 4);
                        break;
                    }
                    default:
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: unsupported x64 reloc kind");
                        return nullptr;
                }
#endif
            }
        }

        // Phase 5: Enforce W^X execute protection, register TLS mod_id, populate exports, run init_fn
#if defined(__APPLE__) && defined(__aarch64__)
        ::sys_icache_invalidate(rx, rx_size);
#else
        if (::mprotect(rx, rx_size, PROT_READ | PROT_EXEC) != 0) {
            cleanup_slabs();
            set_out_str(err_out, std::string("mprotect(PROT_READ|PROT_EXEC) failed: ") + std::strerror(errno));
            return nullptr;
        }
        __builtin___clear_cache(reinterpret_cast<char*>(rx), reinterpret_cast<char*>(rx + rx_size));
#endif

        auto mod = std::make_unique<WarpccJitMod>();
        mod->rx = rx;
        mod->rx_size = rx_size;
        mod->rw_map_base = rw_map_base;
        mod->rw_map_size = rw_map_size;
        mod->rw = rw;
        mod->rw_size = v.rw_logical;
        mod->single_mapping = single_mapping;
        mod->flags = v.hdr.flags;
        mod->fini_offset = v.hdr.fini_offset;

        for (uint32_t i = 0; i < v.hdr.n_exports; ++i) {
            WjitExport ex{};
            std::memcpy(&ex, blob + v.off_exports + size_t(i) * sizeof(WjitExport), sizeof(ex));
            uint64_t addr = 0;
            if (!seg_addr(ex.seg, ex.off, addr)) {
                cleanup_slabs();
                set_out_str(err_out, "invalid WJIT blob: export offset out of bounds");
                return nullptr;
            }
            mod->exports[v.strtab + ex.name_off] = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
        }

        // Register module in process-wide TLS registry and stamp monotonic mod_id before init
        mod->mod_id = WjitTlsRegistry::instance().register_module();
        if (auto tit = mod->exports.find("__ftl_wjit_thread_tramp"); tit != mod->exports.end()) {
            WjitTlsRegistry::instance().set_thread_tramp(mod->mod_id, tit->second);
        }
        if (v.hdr.flags & WJIT_FLAG_HAS_MOD_ID) {
            uint64_t mid = mod->mod_id;
            std::memcpy(mod->rw + v.hdr.mod_id_offset, &mid, sizeof(mid));
        }

        if (v.hdr.flags & WJIT_FLAG_HAS_INIT) {
            using InitFn = void (*)();
            auto init_fn = reinterpret_cast<InitFn>(mod->rx + v.hdr.init_offset);
            init_fn();
            mod->init_ran = true;
        }

        return mod.release();
    } catch (const std::exception& e) {
        set_out_str(err_out, std::string("warpcc_jit_load_blob exception: ") + e.what());
        return nullptr;
    } catch (...) {
        set_out_str(err_out, "warpcc_jit_load_blob unknown exception");
        return nullptr;
    }
}

WarpccJitMod* warpcc_jit_compile_and_load(
    WarpccJitCtx*        ctx,
    const char*          cpp_src,
    size_t               cpp_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               diag_json_out) {
    try {
        uint8_t* blob = nullptr;
        size_t blob_len = 0;
        int rc = warpcc_jit_compile_blob(ctx, cpp_src, cpp_len, &blob, &blob_len, diag_json_out);
        if (rc != 0 || !blob) return nullptr;

        char* load_err = nullptr;
        WarpccJitMod* mod = warpcc_jit_load_blob(ctx, blob, blob_len, extra_syms, n_extra_syms, &load_err);
        warpcc_jit_free(blob);
        if (!mod) {
            if (diag_json_out) {
                if (*diag_json_out) warpcc_jit_free(*diag_json_out);
                *diag_json_out = load_err;
            } else if (load_err) {
                warpcc_jit_free(load_err);
            }
            return nullptr;
        }
        return mod;
    } catch (const std::exception& e) {
        set_out_str(diag_json_out, std::string("warpcc_jit_compile_and_load exception: ") + e.what());
        return nullptr;
    } catch (...) {
        set_out_str(diag_json_out, "warpcc_jit_compile_and_load unknown exception");
        return nullptr;
    }
}

void* warpcc_jit_sym(const WarpccJitMod* mod, const char* name) {
    try {
        if (!mod || !name) return nullptr;
        auto it = mod->exports.find(name);
        return it == mod->exports.end() ? nullptr : it->second;
    } catch (...) {
        return nullptr;
    }
}

void warpcc_jit_unload(WarpccJitMod* mod) {
    try {
        if (!mod) return;
        if (mod->init_ran && (mod->flags & WJIT_FLAG_HAS_FINI) && mod->rx && mod->fini_offset != kNoOffset) {
            using FiniFn = void (*)();
            auto fini_fn = reinterpret_cast<FiniFn>(mod->rx + mod->fini_offset);
            fini_fn();
        }
        if (mod->mod_id != 0) {
            WjitTlsRegistry::instance().unregister_module(mod->mod_id);
        }
        if (mod->single_mapping) {
            if (mod->rx) ::munmap(mod->rx, mod->rx_size + mod->rw_map_size);
        } else {
            if (mod->rw_map_base) ::munmap(mod->rw_map_base, mod->rw_map_size);
            if (mod->rx) ::munmap(mod->rx, mod->rx_size);
        }
        delete mod;
    } catch (...) {
    }
}

void warpcc_jit_free(void* p) {
    std::free(p);
}

} // extern "C"
