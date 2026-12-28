// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Pre-warmed compiler zygote (--jit-server): loads libimage once, forks a CoW child per
// compile request, streams C++23 source and WJIT0002 blob strictly over kernel pipes (0 disk I/O).

#pragma once

#include "os/jit_blob.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Ftl::JitServer {

namespace detail {

constexpr usize kMaxBlobBytes = 64u << 20;
constexpr usize kMaxDiagBytes = 4u << 20;
constexpr int kDefaultCompileTimeoutMs = 60000;

inline bool read_exact(int fd, void* dst, usize n) {
    u8* p = static_cast<u8*>(dst);
    usize got = 0;
    while (got < n) {
        ssize_t r = ::read(fd, p + got, n - got);
        if (r == 0) return false;
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        got += usize(r);
    }
    return true;
}

inline bool write_exact(int fd, const void* src, usize n) {
    const u8* p = static_cast<const u8*>(src);
    usize sent = 0;
    while (sent < n) {
        ssize_t w = ::write(fd, p + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += usize(w);
    }
    return true;
}

inline void set_nonblock(int fd) {
    int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

inline void set_cloexec(int fd) {
    int fl = ::fcntl(fd, F_GETFD, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

inline bool is_safe_macro_ident(StringView s) {
    if (s.empty()) return false;
    auto ok0 = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    auto ok = [&](char c) { return ok0(c) || (c >= '0' && c <= '9'); };
    if (!ok0(s[0])) return false;
    for (usize i = 1; i < s.size(); ++i) if (!ok(s[i])) return false;
    return true;
}

// Strictly allowlist flags accepted by --jit-server so callers cannot smuggle
// filesystem outputs (-MD/-MF/-o), host includes (-I/-include), or response files (@file).
inline bool is_allowed_jit_flag(StringView a) {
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
        StringView rest = a.substr(2);
        usize eq = rest.find('=');
        StringView name = eq == StringView::npos ? rest : rest.substr(0, eq);
        if (!is_safe_macro_ident(name)) return false;
        for (char c : rest) if (c == '\n' || c == '\r') return false;
        return true;
    }
    if (a.starts_with("-U") && a.size() > 2) {
        return is_safe_macro_ident(a.substr(2));
    }
    return false;
}

} // namespace detail

template <typename CompileFn>
inline int serve_loop(const void* img_ptr, usize img_size, CompileFn&& run_child_compile) {
    using namespace warpcc_wjit;
    std::signal(SIGPIPE, SIG_IGN);

    // One-time pre-warm: fault embedded libimage pages prior to fork().
    // Note: do NOT call init_keywords() here; load_library_image() requires
    // interner().size() == 0 so each forked child loads the pre-interned stdlib image directly.
    const u8* img = static_cast<const u8*>(img_ptr);
    if (img && img_size > 0) {
        volatile u8 sink = 0;
        for (usize off = 0; off < img_size; off += 4096) sink ^= img[off];
        (void)sink;
    }

    // Duplicate control socket fds away from 0/1/2 so forked children can safely dup2(0/1/2)
    int req_fd = ::dup(0);
    int resp_fd = ::dup(1);
    if (req_fd < 0 || resp_fd < 0) return 1;
    detail::set_cloexec(req_fd);
    detail::set_cloexec(resp_fd);

    for (;;) {
        WjitSrvReqHdr req{};
        if (!detail::read_exact(req_fd, &req, sizeof(req))) break;
        if (req.magic != kSrvReqMagic || req.n_args > 128 || req.args_bytes > (256u << 10) || req.src_bytes > (32u << 20)) {
            WjitSrvRespHdr err{kSrvRespMagic, -2, 0, 0};
            detail::write_exact(resp_fd, &err, sizeof(err));
            break;
        }

        String args_buf(req.args_bytes, '\0');
        if (req.args_bytes > 0 && !detail::read_exact(req_fd, args_buf.data(), req.args_bytes)) break;
        String src_buf(req.src_bytes, '\0');
        if (req.src_bytes > 0 && !detail::read_exact(req_fd, src_buf.data(), req.src_bytes)) break;

        Vec<String> extra_args;
        extra_args.reserve(req.n_args);
        usize pos = 0;
        String bad_flag;
        for (u32 k = 0; k < req.n_args && pos < args_buf.size(); ++k) {
            usize nul = args_buf.find('\0', pos);
            if (nul == String::npos) nul = args_buf.size();
            String flag = args_buf.substr(pos, nul - pos);
            if (!detail::is_allowed_jit_flag(flag)) {
                bad_flag = flag;
                break;
            }
            extra_args.push_back(std::move(flag));
            pos = nul + 1;
        }
        if (!bad_flag.empty()) {
            String msg = "jit-server: disallowed compiler flag '" + bad_flag + "'\n";
            WjitSrvRespHdr err{kSrvRespMagic, -5, 0, u32(msg.size())};
            if (!detail::write_exact(resp_fd, &err, sizeof(err))) break;
            if (!detail::write_exact(resp_fd, msg.data(), msg.size())) break;
            continue;
        }

        int src_p[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
        if (::pipe(src_p) != 0 || ::pipe(out_p) != 0 || ::pipe(err_p) != 0) {
            for (int f : {src_p[0], src_p[1], out_p[0], out_p[1], err_p[0], err_p[1]})
                if (f >= 0) ::close(f);
            WjitSrvRespHdr err{kSrvRespMagic, -3, 0, 0};
            detail::write_exact(resp_fd, &err, sizeof(err));
            continue;
        }
        for (int f : {src_p[0], src_p[1], out_p[0], out_p[1], err_p[0], err_p[1]})
            detail::set_cloexec(f);

        std::fflush(stdout);
        std::fflush(stderr);
        pid_t pid = ::fork();
        if (pid < 0) {
            for (int f : {src_p[0], src_p[1], out_p[0], out_p[1], err_p[0], err_p[1]}) ::close(f);
            WjitSrvRespHdr err{kSrvRespMagic, -4, 0, 0};
            detail::write_exact(resp_fd, &err, sizeof(err));
            continue;
        }
        if (pid == 0) {
            ::setpgid(0, 0);
            ::close(req_fd);
            ::close(resp_fd);
            ::close(src_p[1]);
            ::close(out_p[0]);
            ::close(err_p[0]);

            ::dup2(src_p[0], 0);
            ::close(src_p[0]);
            ::dup2(err_p[1], 2);
            ::close(err_p[1]);
            int dn = ::open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                ::dup2(dn, 1);
                ::close(dn);
            }

            Ftl::Backend::jit_blob_out_fd = out_p[1];
            Vec<String> argv_store;
            argv_store.push_back("warpcc");
            argv_store.push_back("--emit-jit-blob");
            argv_store.push_back("--cache=off");
            argv_store.push_back("--diagnostics-format=json");
            for (const String& a : extra_args) argv_store.push_back(a);
            argv_store.push_back("-x");
            argv_store.push_back("c++");
            argv_store.push_back("-");
            argv_store.push_back("-o");
            argv_store.push_back("/dev/null");

            Vec<char*> argv_ptrs;
            argv_ptrs.reserve(argv_store.size() + 1);
            for (String& s : argv_store) argv_ptrs.push_back(s.data());
            argv_ptrs.push_back(nullptr);

            int rc = run_child_compile(int(argv_store.size()), argv_ptrs.data());
            std::fflush(stderr);
            ::close(out_p[1]);
            ::_exit(rc);
        }

        // Parent: pump stdin + drain stdout (blob) & stderr (diagnostics) concurrently via poll()
        ::setpgid(pid, pid);
        ::close(src_p[0]);
        ::close(out_p[1]);
        ::close(err_p[1]);
        detail::set_nonblock(src_p[1]);
        detail::set_nonblock(out_p[0]);
        detail::set_nonblock(err_p[0]);

        usize src_off = 0;
        bool src_open = !src_buf.empty();
        if (!src_open) {
            ::close(src_p[1]);
            src_p[1] = -1;
        }
        bool out_open = true, err_open = true;
        bool timed_out = false;
        bool overflowed = false;
        Vec<u8> blob_out;
        String diag_out;
        u8 tmp[16384];
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(detail::kDefaultCompileTimeoutMs);

        while (src_open || out_open || err_open) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                timed_out = true;
                ::kill(-pid, SIGKILL);
                ::kill(pid, SIGKILL);
                break;
            }
            int wait_ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (wait_ms < 1) wait_ms = 1;

            struct pollfd pfds[3];
            int nfds = 0;
            int idx_src = -1, idx_out = -1, idx_err = -1;
            if (src_open) {
                idx_src = nfds;
                pfds[nfds++] = {src_p[1], POLLOUT, 0};
            }
            if (out_open) {
                idx_out = nfds;
                pfds[nfds++] = {out_p[0], POLLIN, 0};
            }
            if (err_open) {
                idx_err = nfds;
                pfds[nfds++] = {err_p[0], POLLIN, 0};
            }
            int pr = ::poll(pfds, nfds_t(nfds), wait_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;

            if (idx_src >= 0 && (pfds[idx_src].revents & (POLLOUT | POLLERR | POLLHUP))) {
                ssize_t w = ::write(src_p[1], src_buf.data() + src_off, src_buf.size() - src_off);
                if (w > 0) {
                    src_off += usize(w);
                    if (src_off >= src_buf.size()) {
                        ::close(src_p[1]);
                        src_p[1] = -1;
                        src_open = false;
                    }
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    ::close(src_p[1]);
                    src_p[1] = -1;
                    src_open = false;
                }
            }
            if (idx_out >= 0 && (pfds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
                for (;;) {
                    ssize_t r = ::read(out_p[0], tmp, sizeof(tmp));
                    if (r > 0) {
                        if (blob_out.size() + usize(r) > detail::kMaxBlobBytes) {
                            overflowed = true;
                            ::kill(-pid, SIGKILL);
                            ::kill(pid, SIGKILL);
                            ::close(out_p[0]);
                            out_p[0] = -1;
                            out_open = false;
                            break;
                        }
                        blob_out.insert(blob_out.end(), tmp, tmp + r);
                    } else if (r == 0) {
                        ::close(out_p[0]);
                        out_p[0] = -1;
                        out_open = false;
                        break;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else if (errno != EINTR) {
                        ::close(out_p[0]);
                        out_p[0] = -1;
                        out_open = false;
                        break;
                    }
                }
            }
            if (idx_err >= 0 && (pfds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
                for (;;) {
                    ssize_t r = ::read(err_p[0], tmp, sizeof(tmp));
                    if (r > 0) {
                        if (diag_out.size() < detail::kMaxDiagBytes) {
                            usize take = min(usize(r), detail::kMaxDiagBytes - diag_out.size());
                            diag_out.append(reinterpret_cast<const char*>(tmp), take);
                        }
                    } else if (r == 0) {
                        ::close(err_p[0]);
                        err_p[0] = -1;
                        err_open = false;
                        break;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else if (errno != EINTR) {
                        ::close(err_p[0]);
                        err_p[0] = -1;
                        err_open = false;
                        break;
                    }
                }
            }
            if (overflowed) break;
        }
        if (src_p[1] >= 0) ::close(src_p[1]);
        if (out_p[0] >= 0) ::close(out_p[0]);
        if (err_p[0] >= 0) ::close(err_p[0]);

        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        int exit_code = timed_out  ? -6
                      : overflowed ? -7
                      : WIFEXITED(st)   ? WEXITSTATUS(st)
                      : WIFSIGNALED(st) ? (128 + WTERMSIG(st))
                                        : -1;
        if (timed_out) {
            blob_out.clear();
            diag_out = "jit-server: compilation timed out\n";
        } else if (overflowed) {
            blob_out.clear();
            diag_out = "jit-server: compiled WJIT blob exceeded 64 MiB limit\n";
        }

        WjitSrvRespHdr resp{kSrvRespMagic, exit_code, u32(blob_out.size()), u32(diag_out.size())};
        if (!detail::write_exact(resp_fd, &resp, sizeof(resp))) break;
        if (!blob_out.empty() && !detail::write_exact(resp_fd, blob_out.data(), blob_out.size())) break;
        if (!diag_out.empty() && !detail::write_exact(resp_fd, diag_out.data(), diag_out.size())) break;
    }

    ::close(req_fd);
    ::close(resp_fd);
    return 0;
}

} // namespace Ftl::JitServer
