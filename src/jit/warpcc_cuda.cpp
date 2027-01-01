// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// libwarpcc_cuda: Zero-disk CUDA C++ -> PTX JIT compiler library backed by
// pre-warmed warpcc-ptx --ptx-server CoW zygote workers (sm_70 through sm_121).

#include "warpcc_cuda.h"
#include "os/jit_blob.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

static char* dup_cstr(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

static void set_out_str(char** out, const std::string& s) {
    if (out) *out = dup_cstr(s);
}

static bool is_exec_file(const std::string& p) {
    if (p.empty()) return false;
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(p.c_str(), X_OK) == 0;
}

static void set_cloexec(int fd) {
    int fl = ::fcntl(fd, F_GETFD, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

static void set_nonblock(int fd) {
    int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static std::string dirname_of(const std::string& p) {
    size_t pos = p.find_last_of('/');
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return p.substr(0, pos);
}

static std::string discover_warpcc_ptx_bin(const char* explicit_bin) {
    if (explicit_bin && *explicit_bin) {
        return is_exec_file(explicit_bin) ? std::string(explicit_bin) : std::string();
    }
    if (const char* env = std::getenv("WARPCC_PTX_BIN"); env && *env) {
        if (is_exec_file(env)) return env;
    }
    // Check sibling paths relative to libwarpcc_cuda.so itself (dladdr).
    Dl_info info{};
    if (::dladdr(reinterpret_cast<const void*>(&warpcc_cuda_abi_version), &info) != 0 && info.dli_fname) {
        char rbuf[PATH_MAX];
        std::string self_path = (::realpath(info.dli_fname, rbuf) != nullptr) ? std::string(rbuf) : std::string(info.dli_fname);
        std::string lib_dir = dirname_of(self_path);
        std::string cand1 = lib_dir + "/warpcc-ptx";
        if (is_exec_file(cand1)) return cand1;
        std::string cand2 = dirname_of(lib_dir) + "/bin/warpcc-ptx";
        if (is_exec_file(cand2)) return cand2;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        std::string cand = std::string(home) + "/.ftlc/bin/warpcc-ptx";
        if (is_exec_file(cand)) return cand;
    }
    if (const char* path = std::getenv("PATH"); path && *path) {
        std::string ps(path);
        size_t pos = 0;
        while (pos <= ps.size()) {
            size_t colon = ps.find(':', pos);
            std::string dir = (colon == std::string::npos) ? ps.substr(pos) : ps.substr(pos, colon - pos);
            if (!dir.empty()) {
                std::string cand = dir + "/warpcc-ptx";
                if (is_exec_file(cand)) return cand;
            }
            if (colon == std::string::npos) break;
            pos = colon + 1;
        }
    }
    return {};
}

static bool write_all_timed(int fd, const void* buf, size_t n, int timeout_ms) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (sent < n) {
        ssize_t w = ::write(fd, p + sent, n - sent);
        if (w > 0) {
            sent += static_cast<size_t>(w);
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (rem < 1) rem = 1;
            struct pollfd pfd{fd, POLLOUT, 0};
            int pr = ::poll(&pfd, 1, rem);
            if (pr <= 0) {
                if (pr < 0 && errno == EINTR) continue;
                return false;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
            continue;
        }
        return false;
    }
    return true;
}

static bool read_all_timed(int fd, void* buf, size_t n, int timeout_ms) {
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (got < n) {
        ssize_t r = ::read(fd, p + got, n - got);
        if (r > 0) {
            got += static_cast<size_t>(r);
            continue;
        }
        if (r == 0) return false;
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (rem < 1) rem = 1;
            struct pollfd pfd{fd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, rem);
            if (pr <= 0) {
                if (pr < 0 && errno == EINTR) continue;
                return false;
            }
            if (pfd.revents & (POLLERR | POLLNVAL)) return false;
            continue;
        }
        return false;
    }
    return true;
}

struct PtxWorker {
    pid_t pid = -1;
    int req_w = -1;
    int resp_r = -1;
    bool busy = false;

    bool alive() const { return pid > 0 && req_w >= 0 && resp_r >= 0; }

    void shutdown(bool force_kill) {
        if (req_w >= 0) { ::close(req_w); req_w = -1; }
        if (resp_r >= 0) { ::close(resp_r); resp_r = -1; }
        if (pid > 0) {
            if (force_kill) {
                ::kill(-pid, SIGKILL);
                ::kill(pid, SIGKILL);
            }
            int st = 0;
            while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            pid = -1;
        }
    }

    ~PtxWorker() { shutdown(false); }
};

static bool spawn_worker(const std::string& bin, PtxWorker& w, std::string& err) {
    w.shutdown(false);
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    if (::pipe(in_p) != 0 || ::pipe(out_p) != 0) {
        err = "libwarpcc_cuda: pipe() failed: " + std::string(std::strerror(errno));
        for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1]}) if (fd >= 0) ::close(fd);
        return false;
    }
    for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1]}) set_cloexec(fd);

    pid_t pid = ::fork();
    if (pid < 0) {
        err = "libwarpcc_cuda: fork() failed: " + std::string(std::strerror(errno));
        for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1]}) ::close(fd);
        return false;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::dup2(in_p[0], 0);
        ::dup2(out_p[1], 1);
        int dn = ::open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            ::dup2(dn, 2);
            ::close(dn);
        }
        for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1]}) ::close(fd);
        char* argv[] = {
            const_cast<char*>(bin.c_str()),
            const_cast<char*>("--ptx-server"),
            nullptr
        };
        ::execv(bin.c_str(), argv);
        ::_exit(127);
    }

    ::setpgid(pid, pid);
    ::close(in_p[0]);
    ::close(out_p[1]);
    set_nonblock(in_p[1]);
    set_nonblock(out_p[0]);
    w.pid = pid;
    w.req_w = in_p[1];
    w.resp_r = out_p[0];
    return true;
}

static bool is_valid_sm_arch(uint32_t sm) {
    return sm >= 70u && sm <= 121u;
}

} // namespace

struct WarpccCudaCtx {
    std::string ptx_bin;
    int opt_level = 3;
    int timeout_ms = 30000;
    int max_workers = 2;
    bool allow_host_includes = false;

    std::mutex pool_mu;
    std::condition_variable pool_cv;
    std::vector<std::unique_ptr<PtxWorker>> workers;
    bool shutting_down = false;
};

extern "C" {

uint32_t warpcc_cuda_abi_version(void) {
    return WARPCC_CUDA_ABI_VERSION;
}

void warpcc_cuda_opts_init(WarpccCudaOpts* opts) {
    if (!opts) return;
    WarpccCudaOpts def = WARPCC_CUDA_OPTS_INIT;
    *opts = def;
}

WarpccCudaCtx* warpcc_cuda_create(const WarpccCudaOpts* opts_in, char** err_out) {
    if (err_out) *err_out = nullptr;
    std::signal(SIGPIPE, SIG_IGN);

    WarpccCudaOpts opts = WARPCC_CUDA_OPTS_INIT;
    if (opts_in) opts = *opts_in;

    std::string bin = discover_warpcc_ptx_bin(opts.warpcc_ptx_bin);
    if (bin.empty()) {
        set_out_str(err_out,
            opts.warpcc_ptx_bin && *opts.warpcc_ptx_bin
                ? std::string("libwarpcc_cuda: warpcc-ptx binary not executable: ") + opts.warpcc_ptx_bin
                : "libwarpcc_cuda: could not locate warpcc-ptx (checked $WARPCC_PTX_BIN, sibling bin/, ~/.ftlc/bin/, PATH)");
        return nullptr;
    }

    auto ctx = std::make_unique<WarpccCudaCtx>();
    ctx->ptx_bin = std::move(bin);
    ctx->opt_level = (opts.opt_level < 0) ? 3 : std::clamp(opts.opt_level, 0, 3);
    ctx->timeout_ms = (opts.compile_timeout_ms <= 0) ? 30000 : std::clamp(opts.compile_timeout_ms, 500, 120000);
    ctx->max_workers = (opts.max_workers <= 0) ? 2 : std::clamp(opts.max_workers, 1, 16);
    ctx->allow_host_includes = (opts.allow_host_includes != 0);

    // Pre-warm 1 worker immediately so the first compile hits the CoW standby child.
    auto w0 = std::make_unique<PtxWorker>();
    std::string serr;
    if (!spawn_worker(ctx->ptx_bin, *w0, serr)) {
        set_out_str(err_out, serr);
        return nullptr;
    }
    ctx->workers.push_back(std::move(w0));
    return ctx.release();
}

void warpcc_cuda_destroy(WarpccCudaCtx* ctx) {
    if (!ctx) return;
    {
        std::unique_lock<std::mutex> lk(ctx->pool_mu);
        ctx->shutting_down = true;
        ctx->pool_cv.wait(lk, [&]() {
            for (const auto& w : ctx->workers) if (w->busy) return false;
            return true;
        });
        for (auto& w : ctx->workers) w->shutdown(false);
        ctx->workers.clear();
    }
    delete ctx;
}

int warpcc_cuda_compile_ptx(
    WarpccCudaCtx* ctx,
    const char*    cu_src,
    size_t         cu_len,
    uint32_t       sm_arch,
    uint32_t       flags,
    char**         ptx_out,
    size_t*        ptx_len_out,
    char**         diag_out)
{
    if (ptx_out) *ptx_out = nullptr;
    if (ptx_len_out) *ptx_len_out = 0;
    if (diag_out) *diag_out = nullptr;

    if (!ctx || (!cu_src && cu_len > 0) || !ptx_out || !ptx_len_out) {
        set_out_str(diag_out, "libwarpcc_cuda: invalid null argument\n");
        return -1;
    }
    if (!is_valid_sm_arch(sm_arch)) {
        set_out_str(diag_out, "libwarpcc_cuda: unsupported sm_arch " + std::to_string(sm_arch) + " (expected 70..121)\n");
        return -2;
    }
    if (cu_len > (32u << 20)) {
        set_out_str(diag_out, "libwarpcc_cuda: CUDA source exceeds 32 MiB limit\n");
        return -3;
    }

    // Build allowlisted compiler flags for --ptx-server.
    std::vector<std::string> args;
    args.push_back("-O" + std::to_string(ctx->opt_level));
    args.push_back("-arch=sm_" + std::to_string(sm_arch));
    if (!ctx->allow_host_includes) args.push_back("--no-host-includes");
    if (flags & WARPCC_CUDA_FLAG_FAST_MATH) args.push_back("-use_fast_math");
    if (flags & WARPCC_CUDA_FLAG_FTZ) args.push_back("-ftz=true");

    std::string args_blob;
    for (const auto& a : args) {
        if (!warpcc_wjit::is_allowed_ptx_flag(a)) {
            set_out_str(diag_out, "libwarpcc_cuda: disallowed PTX flag: " + a + "\n");
            return -4;
        }
        args_blob.append(a);
        args_blob.push_back('\0');
    }

    // Acquire an idle worker from the pool (or grow up to max_workers).
    PtxWorker* w = nullptr;
    {
        std::unique_lock<std::mutex> lk(ctx->pool_mu);
        ctx->pool_cv.wait(lk, [&]() {
            if (ctx->shutting_down) return true;
            for (const auto& cand : ctx->workers) if (!cand->busy) return true;
            return static_cast<int>(ctx->workers.size()) < ctx->max_workers;
        });
        if (ctx->shutting_down) {
            set_out_str(diag_out, "libwarpcc_cuda: context is shutting down\n");
            return -5;
        }
        for (auto& cand : ctx->workers) {
            if (!cand->busy) {
                cand->busy = true;
                w = cand.get();
                break;
            }
        }
        if (!w) {
            auto nw = std::make_unique<PtxWorker>();
            nw->busy = true;
            w = nw.get();
            ctx->workers.push_back(std::move(nw));
        }
    }

    auto release_worker = [&]() {
        std::lock_guard<std::mutex> lk(ctx->pool_mu);
        w->busy = false;
        ctx->pool_cv.notify_one();
    };

    // Up to 2 attempts so a dead/crashed worker is transparently respawned once.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!w->alive()) {
            std::string serr;
            if (!spawn_worker(ctx->ptx_bin, *w, serr)) {
                release_worker();
                set_out_str(diag_out, serr + "\n");
                return -6;
            }
        }

        warpcc_wjit::WjitSrvReqHdr req{
            warpcc_wjit::kSrvReqMagic,
            static_cast<uint32_t>(args.size()),
            static_cast<uint32_t>(args_blob.size()),
            static_cast<uint32_t>(cu_len)
        };

        bool io_ok = write_all_timed(w->req_w, &req, sizeof(req), ctx->timeout_ms)
            && (args_blob.empty() || write_all_timed(w->req_w, args_blob.data(), args_blob.size(), ctx->timeout_ms))
            && (cu_len == 0 || write_all_timed(w->req_w, cu_src, cu_len, ctx->timeout_ms));

        warpcc_wjit::WjitSrvRespHdr resp{};
        if (io_ok) io_ok = read_all_timed(w->resp_r, &resp, sizeof(resp), ctx->timeout_ms);
        if (!io_ok || resp.magic != warpcc_wjit::kSrvRespMagic
            || resp.blob_bytes > (64u << 20) || resp.diag_bytes > (4u << 20)) {
            w->shutdown(true);
            if (attempt == 0) continue;
            release_worker();
            set_out_str(diag_out, "libwarpcc_cuda: PTX zygote worker timed out or crashed\n");
            return -7;
        }

        std::string ptx_buf(resp.blob_bytes, '\0');
        std::string diag_buf(resp.diag_bytes, '\0');
        if (resp.blob_bytes > 0 && !read_all_timed(w->resp_r, ptx_buf.data(), resp.blob_bytes, ctx->timeout_ms)) {
            w->shutdown(true);
            if (attempt == 0) continue;
            release_worker();
            set_out_str(diag_out, "libwarpcc_cuda: truncated PTX response from worker\n");
            return -8;
        }
        if (resp.diag_bytes > 0 && !read_all_timed(w->resp_r, diag_buf.data(), resp.diag_bytes, ctx->timeout_ms)) {
            w->shutdown(true);
            if (attempt == 0) continue;
            release_worker();
            set_out_str(diag_out, "libwarpcc_cuda: truncated diagnostic response from worker\n");
            return -8;
        }

        release_worker();
        if (resp.exit_code != 0) {
            set_out_str(diag_out, diag_buf.empty() ? "libwarpcc_cuda: PTX compilation failed\n" : diag_buf);
            return resp.exit_code;
        }
        if (ptx_buf.empty()) {
            set_out_str(diag_out, diag_buf.empty() ? "libwarpcc_cuda: compiler emitted empty PTX\n" : diag_buf);
            return -9;
        }

        char* out = static_cast<char*>(std::malloc(ptx_buf.size() + 1));
        if (!out) {
            set_out_str(diag_out, "libwarpcc_cuda: out of memory allocating PTX buffer\n");
            return -10;
        }
        std::memcpy(out, ptx_buf.data(), ptx_buf.size());
        out[ptx_buf.size()] = '\0';
        *ptx_out = out;
        *ptx_len_out = ptx_buf.size();
        if (!diag_buf.empty()) set_out_str(diag_out, diag_buf);
        return 0;
    }

    release_worker();
    set_out_str(diag_out, "libwarpcc_cuda: unexpected retry exhaustion\n");
    return -11;
}

void warpcc_cuda_free(void* p) {
    std::free(p);
}

} // extern "C"
