// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// libwarpcc host library: pre-warmed warpcc --jit-server zygote client and
// sanctioned W^X in-process WJIT0001 loader (MAP_JIT on Apple Silicon macOS, RW->RX on Linux).

#include "warpcc_jit.h"
#include "os/jit_blob.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <spawn.h>
#include <string>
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
    for (const char* env : {"WARPCC_BIN", "WARPDB_WARPCC_BIN", "WARPCC"}) {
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

bool read_exact(int fd, void* dst, size_t n) {
    auto* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::read(fd, p + got, n - got);
        if (r == 0) return false;
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        got += static_cast<size_t>(r);
    }
    return true;
}

bool write_exact(int fd, const void* src, size_t n) {
    const auto* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = ::write(fd, p + sent, n - sent);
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

inline uint32_t a64_lo12_scale(uint32_t w) {
    return (w & 0x3B000000u) != 0x39000000u ? 0u : ((w & 0x04800000u) == 0x04800000u && !(w >> 30) ? 4u : (w >> 30));
}

#if defined(__APPLE__) && defined(__aarch64__)
struct MacJitWriteGuard {
    MacJitWriteGuard() { ::pthread_jit_write_protect_np(0); }
    ~MacJitWriteGuard() { ::pthread_jit_write_protect_np(1); }
    MacJitWriteGuard(const MacJitWriteGuard&) = delete;
    MacJitWriteGuard& operator=(const MacJitWriteGuard&) = delete;
};
#endif

} // namespace

struct WarpccJitCtx {
    std::string warpcc_bin;
    int opt_level = 3;
    bool enable_plugins = true;
    bool march_native = true;
    std::unordered_map<std::string, void*> host_syms;
    std::vector<std::string> extra_flags;

    std::mutex srv_mu;
    int srv_fd = -1;
    pid_t srv_pid = -1;

    void stop_server_locked() {
        if (srv_fd >= 0) {
            ::close(srv_fd);
            srv_fd = -1;
        }
        if (srv_pid > 0) {
            int st = 0;
            while (::waitpid(srv_pid, &st, 0) < 0 && errno == EINTR) {}
            srv_pid = -1;
        }
    }

    bool ensure_server_locked(std::string& err) {
        if (srv_fd >= 0 && srv_pid > 0) return true;
        stop_server_locked();

        int sv[2] = {-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
            err = std::string("socketpair failed: ") + std::strerror(errno);
            return false;
        }
        int fl = ::fcntl(sv[0], F_GETFD, 0);
        if (fl >= 0) ::fcntl(sv[0], F_SETFD, fl | FD_CLOEXEC);

        posix_spawn_file_actions_t fa;
        ::posix_spawn_file_actions_init(&fa);
        ::posix_spawn_file_actions_addclose(&fa, sv[0]);
        ::posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
        ::posix_spawn_file_actions_adddup2(&fa, sv[1], 1);
        ::posix_spawn_file_actions_addclose(&fa, sv[1]);

        std::string a0 = warpcc_bin;
        std::string a1 = "--jit-server";
        char* argv[] = {a0.data(), a1.data(), nullptr};

        pid_t pid = -1;
        int rc = ::posix_spawn(&pid, warpcc_bin.c_str(), &fa, nullptr, argv, environ);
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

    ~WarpccJitCtx() {
        std::lock_guard<std::mutex> lk(srv_mu);
        stop_server_locked();
    }
};

struct WarpccJitMod {
    uint8_t* rx = nullptr;
    size_t rx_size = 0;
    uint8_t* rw = nullptr;
    size_t rw_size = 0;
    bool single_mapping = false;
    uint32_t flags = 0;
    uint32_t tls_key_offset = kNoOffset;
    std::unordered_map<std::string, void*> exports;
};

extern "C" {

WarpccJitCtx* warpcc_jit_create(const WarpccJitOpts* opts, char** err_out) {
    if (err_out) *err_out = nullptr;
    std::signal(SIGPIPE, SIG_IGN);

    std::string bin = find_warpcc_bin(opts ? opts->warpcc_bin : nullptr);
    if (bin.empty()) {
        set_out_str(err_out, "warpcc binary not found (set opts->warpcc_bin, $WARPCC_BIN, or install ~/.ftlc/bin/warpcc)");
        return nullptr;
    }

    auto* ctx = new WarpccJitCtx();
    ctx->warpcc_bin = std::move(bin);
    if (opts) {
        ctx->opt_level = (opts->opt_level == 0) ? 0 : 3;
        ctx->enable_plugins = (opts->enable_plugins != 0);
        ctx->march_native = (opts->march_native != 0);
        if (opts->host_syms) {
            for (size_t i = 0; i < opts->n_host_syms; ++i) {
                if (opts->host_syms[i].name && opts->host_syms[i].addr) {
                    ctx->host_syms[opts->host_syms[i].name] = opts->host_syms[i].addr;
                }
            }
        }
        if (opts->extra_flags) {
            for (size_t i = 0; i < opts->n_extra_flags; ++i) {
                if (opts->extra_flags[i] && *opts->extra_flags[i]) {
                    ctx->extra_flags.emplace_back(opts->extra_flags[i]);
                }
            }
        }
    }

    std::string err;
    {
        std::lock_guard<std::mutex> lk(ctx->srv_mu);
        if (!ctx->ensure_server_locked(err)) {
            delete ctx;
            set_out_str(err_out, err);
            return nullptr;
        }
    }
    return ctx;
}

void warpcc_jit_destroy(WarpccJitCtx* ctx) {
    delete ctx;
}

int warpcc_jit_compile_blob(
    WarpccJitCtx* ctx,
    const char*   cpp_src,
    size_t        cpp_len,
    uint8_t**     blob_out,
    size_t*       blob_len_out,
    char**        diag_json_out) {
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
    flags.push_back("-std=c++23");
    flags.push_back(ctx->opt_level == 0 ? "-O0" : "-O3");
    flags.push_back("-fno-exceptions");
#if defined(__linux__)
    if (ctx->march_native) flags.push_back("-march=native");
#endif
    for (const auto& f : ctx->extra_flags) flags.push_back(f);

    std::string args_blob;
    for (const auto& f : flags) {
        args_blob.append(f);
        args_blob.push_back('\0');
    }

    WjitSrvReqHdr req{
        kSrvReqMagic,
        static_cast<uint32_t>(flags.size()),
        static_cast<uint32_t>(args_blob.size()),
        static_cast<uint32_t>(cpp_len),
    };

    std::lock_guard<std::mutex> lk(ctx->srv_mu);
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::string err;
        if (!ctx->ensure_server_locked(err)) {
            set_out_str(diag_json_out, err);
            return -1;
        }
        bool ok = write_exact(ctx->srv_fd, &req, sizeof(req))
            && (args_blob.empty() || write_exact(ctx->srv_fd, args_blob.data(), args_blob.size()))
            && (cpp_len == 0 || write_exact(ctx->srv_fd, cpp_src, cpp_len));
        WjitSrvRespHdr resp{};
        if (ok) ok = read_exact(ctx->srv_fd, &resp, sizeof(resp)) && resp.magic == kSrvRespMagic;
        if (!ok) {
            ctx->stop_server_locked();
            if (attempt == 0) continue;
            set_out_str(diag_json_out, "warpcc --jit-server connection broken after respawn");
            return -2;
        }

        std::vector<uint8_t> blob(resp.blob_bytes);
        if (resp.blob_bytes > 0 && !read_exact(ctx->srv_fd, blob.data(), resp.blob_bytes)) {
            ctx->stop_server_locked();
            set_out_str(diag_json_out, "warpcc --jit-server truncated blob payload");
            return -2;
        }
        std::string diag(resp.diag_bytes, '\0');
        if (resp.diag_bytes > 0 && !read_exact(ctx->srv_fd, diag.data(), resp.diag_bytes)) {
            ctx->stop_server_locked();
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
}

WarpccJitMod* warpcc_jit_load_blob(
    WarpccJitCtx*        ctx,
    const uint8_t*       blob,
    size_t               blob_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               err_out) {
    if (err_out) *err_out = nullptr;
    if (!blob || blob_len < sizeof(WjitHeader)) {
        set_out_str(err_out, "invalid WJIT blob: shorter than header");
        return nullptr;
    }

    WjitHeader hdr{};
    std::memcpy(&hdr, blob, sizeof(hdr));
    if (hdr.magic != kWjitMagic) {
        set_out_str(err_out, "invalid WJIT blob: bad magic");
        return nullptr;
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

    if (hdr.arch != kHostArch || hdr.os != kHostOs) {
        set_out_str(err_out, "WJIT blob arch/os mismatch for current host");
        return nullptr;
    }
    if (hdr.code_size == 0 || hdr.code_size > (64u << 20) || hdr.rodata_size > (64u << 20)
        || hdr.data_size > (64u << 20) || hdr.bss_size > (256u << 20) || hdr.strtab_size == 0
        || hdr.strtab_size > (16u << 20) || hdr.n_imports > 65536u || hdr.n_exports > 65536u
        || hdr.n_code_relocs > (4u << 20) || hdr.n_data_relocs > (4u << 20)) {
        set_out_str(err_out, "invalid WJIT blob: section size or table count out of bounds");
        return nullptr;
    }
    if ((hdr.flags & WJIT_FLAG_HAS_INIT) && hdr.init_offset >= hdr.code_size) {
        set_out_str(err_out, "invalid WJIT blob: init_offset out of range");
        return nullptr;
    }

    const uint64_t off_code = sizeof(WjitHeader);
    const uint64_t off_rodata = off_code + hdr.code_size;
    const uint64_t off_data = off_rodata + hdr.rodata_size;
    const uint64_t off_imports = off_data + hdr.data_size;
    const uint64_t off_exports = off_imports + uint64_t(hdr.n_imports) * sizeof(WjitImport);
    const uint64_t off_crelocs = off_exports + uint64_t(hdr.n_exports) * sizeof(WjitExport);
    const uint64_t off_drelocs = off_crelocs + uint64_t(hdr.n_code_relocs) * sizeof(WjitCodeReloc);
    const uint64_t off_strtab = off_drelocs + uint64_t(hdr.n_data_relocs) * sizeof(WjitDataReloc);
    const uint64_t total_expected = off_strtab + hdr.strtab_size;
    if (total_expected != blob_len) {
        set_out_str(err_out, "invalid WJIT blob: truncated or trailing payload size mismatch");
        return nullptr;
    }

    const char* strtab = reinterpret_cast<const char*>(blob + off_strtab);
    if (strtab[hdr.strtab_size - 1] != '\0') {
        set_out_str(err_out, "invalid WJIT blob: strtab missing NUL terminator");
        return nullptr;
    }

    const size_t page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    size_t ro_align = hdr.rodata_align ? size_t(hdr.rodata_align) : 16u;
    if (!is_pow2(ro_align) || ro_align > page) {
        set_out_str(err_out, "invalid WJIT blob: invalid rodata_align");
        return nullptr;
    }

    // Resolve all external imports before mapping memory so unresolved symbols fail cleanly
    std::unordered_map<std::string, void*> sym_override;
    if (extra_syms) {
        for (size_t i = 0; i < n_extra_syms; ++i) {
            if (extra_syms[i].name && extra_syms[i].addr) sym_override[extra_syms[i].name] = extra_syms[i].addr;
        }
    }

    std::vector<void*> import_addrs(hdr.n_imports, nullptr);
    for (uint32_t i = 0; i < hdr.n_imports; ++i) {
        WjitImport imp{};
        std::memcpy(&imp, blob + off_imports + size_t(i) * sizeof(WjitImport), sizeof(imp));
        if (imp.name_off >= hdr.strtab_size) {
            set_out_str(err_out, "invalid WJIT blob: import name_off out of bounds");
            return nullptr;
        }
        const char* name = strtab + imp.name_off;
        void* addr = nullptr;
        if (auto it = sym_override.find(name); it != sym_override.end()) addr = it->second;
        else if (ctx) {
            if (auto it2 = ctx->host_syms.find(name); it2 != ctx->host_syms.end()) addr = it2->second;
        }
        if (!addr) addr = ::dlsym(RTLD_DEFAULT, name);
        if (!addr && name[0] == '_' && name[1] != '\0') addr = ::dlsym(RTLD_DEFAULT, name + 1);
        if (!addr) {
            set_out_str(err_out, std::string("unresolved WJIT host symbol '") + name + "'");
            return nullptr;
        }
        import_addrs[i] = addr;
    }

    // Compute exact RX and RW slab geometry
    constexpr size_t kVeneerBytes = 16;
    const size_t veneers_off = align_up(hdr.code_size, 16);
    const size_t rodata_off = align_up(veneers_off + size_t(hdr.n_imports) * kVeneerBytes, ro_align);
    const size_t rx_size = align_up(std::max<size_t>(rodata_off + hdr.rodata_size, 16), page);
    const size_t rw_logical = size_t(hdr.data_size) + size_t(hdr.bss_size);
    const size_t rw_size = align_up(std::max<size_t>(rw_logical, 16), page);

    uint8_t* rx = nullptr;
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

    // Place RW adjacent to RX so ARM64 ADRP (+/- 4 GiB) always reaches RW directly
    void* rw_map = ::mmap(rx + rx_size, rw_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (rw_map == MAP_FAILED) {
        ::munmap(rx, rx_size);
        set_out_str(err_out, std::string("mmap(RW) failed: ") + std::strerror(errno));
        return nullptr;
    }
    rw = static_cast<uint8_t*>(rw_map);
    int64_t seg_delta = static_cast<intptr_t>(rw - rx);
    if (seg_delta <= -(1LL << 31) || seg_delta >= (1LL << 31)) {
        ::munmap(rw, rw_size);
        ::munmap(rx, rx_size);
        set_out_str(err_out, "RW slab mapped outside +/- 2 GiB reach of MAP_JIT RX slab");
        return nullptr;
    }
#else
    void* slab = ::mmap(nullptr, rx_size + rw_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (slab == MAP_FAILED) {
        set_out_str(err_out, std::string("mmap(WJIT slab) failed: ") + std::strerror(errno));
        return nullptr;
    }
    rx = static_cast<uint8_t*>(slab);
    rw = rx + rx_size;
    single_mapping = true;
#endif

    auto cleanup_slabs = [&]() {
        if (single_mapping) {
            if (rx) ::munmap(rx, rx_size + rw_size);
        } else {
            if (rw) ::munmap(rw, rw_size);
            if (rx) ::munmap(rx, rx_size);
        }
    };

    auto seg_addr = [&](uint32_t seg, uint64_t off, uint64_t& out_addr) -> bool {
        switch (seg) {
            case WJIT_SEG_CODE:
                if (off > hdr.code_size) return false;
                out_addr = reinterpret_cast<uintptr_t>(rx) + off;
                return true;
            case WJIT_SEG_RODATA:
                if (off > hdr.rodata_size) return false;
                out_addr = reinterpret_cast<uintptr_t>(rx) + rodata_off + off;
                return true;
            case WJIT_SEG_RW:
                if (off > rw_logical) return false;
                out_addr = reinterpret_cast<uintptr_t>(rw) + off;
                return true;
            default:
                return false;
        }
    };

    // Copy RW initialized data and apply 64-bit internal pointer fixups
    if (hdr.data_size > 0) std::memcpy(rw, blob + off_data, hdr.data_size);
    for (uint32_t i = 0; i < hdr.n_data_relocs; ++i) {
        WjitDataReloc dr{};
        std::memcpy(&dr, blob + off_drelocs + size_t(i) * sizeof(WjitDataReloc), sizeof(dr));
        if (uint64_t(dr.at_rw_off) + 8 > rw_logical) {
            cleanup_slabs();
            set_out_str(err_out, "invalid WJIT blob: data reloc offset out of bounds");
            return nullptr;
        }
        uint64_t target = 0;
        if (!seg_addr(dr.target_seg, dr.target_off, target)) {
            cleanup_slabs();
            set_out_str(err_out, "invalid WJIT blob: data reloc target out of bounds");
            return nullptr;
        }
        std::memcpy(rw + dr.at_rw_off, &target, 8);
    }

    // Populate RX slab (code + import veneers + rodata) and apply code relocations under W^X guard
    {
#if defined(__APPLE__) && defined(__aarch64__)
        MacJitWriteGuard jit_write_guard;
#endif
        std::memcpy(rx, blob + off_code, hdr.code_size);
        if (hdr.rodata_size > 0) std::memcpy(rx + rodata_off, blob + off_rodata, hdr.rodata_size);

        // Emit 16-byte direct veneers for all external host imports
        for (uint32_t i = 0; i < hdr.n_imports; ++i) {
            uint8_t* v = rx + veneers_off + size_t(i) * kVeneerBytes;
            uint64_t target = reinterpret_cast<uintptr_t>(import_addrs[i]);
#if defined(__aarch64__)
            uint32_t ldr_x16 = 0x58000050u; // LDR X16, [PC, #8]
            uint32_t br_x16 = 0xD61F0200u;  // BR X16
            std::memcpy(v + 0, &ldr_x16, 4);
            std::memcpy(v + 4, &br_x16, 4);
            std::memcpy(v + 8, &target, 8);
#else
            static constexpr uint8_t jmp_rip0[6] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
            std::memcpy(v + 0, jmp_rip0, 6);
            std::memcpy(v + 6, &target, 8);
            v[14] = 0x90;
            v[15] = 0x90;
#endif
        }

        // Apply code relocations
        for (uint32_t i = 0; i < hdr.n_code_relocs; ++i) {
            WjitCodeReloc r{};
            std::memcpy(&r, blob + off_crelocs + size_t(i) * sizeof(WjitCodeReloc), sizeof(r));
            if (uint64_t(r.at) + 4 > hdr.code_size) {
                cleanup_slabs();
                set_out_str(err_out, "invalid WJIT blob: code reloc offset out of bounds");
                return nullptr;
            }
            uint64_t pc = reinterpret_cast<uintptr_t>(rx) + r.at;
            uint64_t target = 0;
            if (r.target_seg == WJIT_SEG_IMPORT) {
                if (r.target_idx_or_off >= hdr.n_imports) {
                    cleanup_slabs();
                    set_out_str(err_out, "invalid WJIT blob: import index out of bounds");
                    return nullptr;
                }
                target = reinterpret_cast<uintptr_t>(rx) + veneers_off + uint64_t(r.target_idx_or_off) * kVeneerBytes;
            } else {
                uint64_t base_t = 0;
                if (!seg_addr(r.target_seg, r.target_idx_or_off, base_t)) {
                    cleanup_slabs();
                    set_out_str(err_out, "invalid WJIT blob: code reloc target out of bounds");
                    return nullptr;
                }
                target = static_cast<uint64_t>(static_cast<int64_t>(base_t) + r.addend);
            }

            switch (r.kind) {
                case WJIT_RELOC_A64_CALL26: {
                    if ((r.at & 3u) != 0) {
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: unaligned A64Call26");
                        return nullptr;
                    }
                    int64_t off = static_cast<int64_t>(target) - static_cast<int64_t>(pc);
                    if (off >= (1LL << 27) || off < -(1LL << 27) || (off & 3) != 0) {
                        cleanup_slabs();
                        set_out_str(err_out, "WJIT A64Call26 target out of +/- 128 MiB range");
                        return nullptr;
                    }
                    uint32_t w = 0;
                    std::memcpy(&w, rx + r.at, 4);
                    w |= static_cast<uint32_t>(off >> 2) & 0x03FFFFFFu;
                    std::memcpy(rx + r.at, &w, 4);
                    break;
                }
                case WJIT_RELOC_A64_ADR_PAGE21: {
                    if ((r.at & 3u) != 0) {
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: unaligned A64AdrPage21");
                        return nullptr;
                    }
                    int64_t pages = static_cast<int64_t>(target >> 12) - static_cast<int64_t>(pc >> 12);
                    if (pages >= (1LL << 20) || pages < -(1LL << 20)) {
                        cleanup_slabs();
                        set_out_str(err_out, "WJIT A64AdrPage21 target out of +/- 4 GiB range");
                        return nullptr;
                    }
                    uint32_t w = 0;
                    std::memcpy(&w, rx + r.at, 4);
                    w |= (static_cast<uint32_t>(pages & 3) << 29)
                        | ((static_cast<uint32_t>(pages >> 2) & 0x7FFFFu) << 5);
                    std::memcpy(rx + r.at, &w, 4);
                    break;
                }
                case WJIT_RELOC_A64_LO12: {
                    if ((r.at & 3u) != 0) {
                        cleanup_slabs();
                        set_out_str(err_out, "invalid WJIT blob: unaligned A64Lo12");
                        return nullptr;
                    }
                    uint32_t w = 0;
                    std::memcpy(&w, rx + r.at, 4);
                    uint32_t scale = a64_lo12_scale(w);
                    if (target & ((1ULL << scale) - 1ULL)) {
                        cleanup_slabs();
                        set_out_str(err_out, "WJIT A64Lo12 misaligned target address");
                        return nullptr;
                    }
                    w |= static_cast<uint32_t>((target & 0xFFFull) >> scale) << 10;
                    std::memcpy(rx + r.at, &w, 4);
                    break;
                }
                case WJIT_RELOC_X64_CALL_REL32:
                case WJIT_RELOC_X64_REL32: {
                    int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(pc + 4);
                    if (rel != static_cast<int32_t>(rel)) {
                        cleanup_slabs();
                        set_out_str(err_out, "WJIT x64 Rel32 target out of 32-bit signed range");
                        return nullptr;
                    }
                    uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(rel));
                    std::memcpy(rx + r.at, &u, 4);
                    break;
                }
                case WJIT_RELOC_X64_IMAGE_OFF32: {
                    int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(reinterpret_cast<uintptr_t>(rx));
                    if (rel != static_cast<int32_t>(rel)) {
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
                    set_out_str(err_out, "invalid WJIT blob: unknown code relocation kind");
                    return nullptr;
            }
        }
    }

    // Finalize strict W^X execute permission and invalidate instruction cache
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

    // Build export symbol table
    auto* mod = new WarpccJitMod();
    mod->rx = rx;
    mod->rx_size = rx_size;
    mod->rw = rw;
    mod->rw_size = rw_size;
    mod->single_mapping = single_mapping;
    mod->flags = hdr.flags;
    mod->tls_key_offset = hdr.tls_key_offset;

    for (uint32_t i = 0; i < hdr.n_exports; ++i) {
        WjitExport ex{};
        std::memcpy(&ex, blob + off_exports + size_t(i) * sizeof(WjitExport), sizeof(ex));
        if (ex.name_off >= hdr.strtab_size) {
            warpcc_jit_unload(mod);
            set_out_str(err_out, "invalid WJIT blob: export name_off out of bounds");
            return nullptr;
        }
        uint64_t addr = 0;
        if (!seg_addr(ex.seg, ex.off, addr)) {
            warpcc_jit_unload(mod);
            set_out_str(err_out, "invalid WJIT blob: export offset out of bounds");
            return nullptr;
        }
        mod->exports[strtab + ex.name_off] = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
    }

    // Invoke module static initializer (FTLC runtime TLS init + C++ global constructors) once
    if (hdr.flags & WJIT_FLAG_HAS_INIT) {
        using InitFn = void (*)();
        auto init_fn = reinterpret_cast<InitFn>(rx + hdr.init_offset);
        init_fn();
    }

    return mod;
}

WarpccJitMod* warpcc_jit_compile_and_load(
    WarpccJitCtx*        ctx,
    const char*          cpp_src,
    size_t               cpp_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               diag_json_out) {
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
}

void* warpcc_jit_sym(const WarpccJitMod* mod, const char* name) {
    if (!mod || !name) return nullptr;
    auto it = mod->exports.find(name);
    return it == mod->exports.end() ? nullptr : it->second;
}

void warpcc_jit_unload(WarpccJitMod* mod) {
    if (!mod) return;
#if defined(__APPLE__) && defined(__aarch64__)
    if ((mod->flags & WJIT_FLAG_HAS_TLS_KEY) && mod->rw
        && mod->tls_key_offset != kNoOffset
        && size_t(mod->tls_key_offset) + sizeof(pthread_key_t) <= mod->rw_size) {
        pthread_key_t k = 0;
        std::memcpy(&k, mod->rw + mod->tls_key_offset, sizeof(k));
        if (k != 0) ::pthread_key_delete(k);
    }
#endif
    if (mod->single_mapping) {
        if (mod->rx) ::munmap(mod->rx, mod->rx_size + mod->rw_size);
    } else {
        if (mod->rw) ::munmap(mod->rw, mod->rw_size);
        if (mod->rx) ::munmap(mod->rx, mod->rx_size);
    }
    delete mod;
}

void warpcc_jit_free(void* p) {
    std::free(p);
}

} // extern "C"
