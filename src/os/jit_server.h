// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Pre-warmed compiler zygote (--jit-server): loads libimage once, forks a CoW child per
// compile request, streams C++23 source and WJIT0001 blob strictly over kernel pipes (0 disk I/O).

#pragma once

#include "os/jit_blob.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Ftl::JitServer {

namespace detail {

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
        if (req.magic != kSrvReqMagic || req.n_args > 256 || req.args_bytes > (1u << 20) || req.src_bytes > (32u << 20)) {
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
        for (u32 k = 0; k < req.n_args && pos < args_buf.size(); ++k) {
            usize nul = args_buf.find('\0', pos);
            if (nul == String::npos) nul = args_buf.size();
            extra_args.push_back(args_buf.substr(pos, nul - pos));
            pos = nul + 1;
        }

        int src_p[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
        if (::pipe(src_p) != 0 || ::pipe(out_p) != 0 || ::pipe(err_p) != 0) {
            for (int f : {src_p[0], src_p[1], out_p[0], out_p[1], err_p[0], err_p[1]})
                if (f >= 0) ::close(f);
            WjitSrvRespHdr err{kSrvRespMagic, -3, 0, 0};
            detail::write_exact(resp_fd, &err, sizeof(err));
            continue;
        }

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
        Vec<u8> blob_out;
        String diag_out;
        u8 tmp[16384];

        while (src_open || out_open || err_open) {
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
            int pr = ::poll(pfds, nfds_t(nfds), -1);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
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
                    if (r > 0) blob_out.insert(blob_out.end(), tmp, tmp + r);
                    else if (r == 0) {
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
                    if (r > 0) diag_out.append(reinterpret_cast<const char*>(tmp), usize(r));
                    else if (r == 0) {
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
        }
        if (src_p[1] >= 0) ::close(src_p[1]);
        if (out_p[0] >= 0) ::close(out_p[0]);
        if (err_p[0] >= 0) ::close(err_p[0]);

        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        int exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : (WIFSIGNALED(st) ? (128 + WTERMSIG(st)) : -1);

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
