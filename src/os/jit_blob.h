// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Shared WJIT0002 relocatable JIT blob format and --jit-server wire protocol
// between warpcc's additive emitter and the libwarpcc host loader.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace warpcc_wjit {

static constexpr uint64_t kWjitMagic = 0x3230303054494A57ULL; // "WJIT0002" little-endian
static constexpr uint32_t kSrvReqMagic = 0x51524A57U;         // "WJRQ"
static constexpr uint32_t kSrvRespMagic = 0x53524A57U;        // "WJRS"
static constexpr uint32_t kNoOffset = 0xFFFFFFFFU;

enum WjitArch : uint16_t {
    WJIT_ARCH_A64 = 1,
    WJIT_ARCH_X64 = 2,
};

enum WjitOs : uint16_t {
    WJIT_OS_MACOS = 1,
    WJIT_OS_LINUX = 2,
};

enum WjitFlags : uint32_t {
    WJIT_FLAG_HAS_INIT = 1u << 0,
    WJIT_FLAG_HAS_FINI = 1u << 1,
    WJIT_FLAG_HAS_MOD_ID = 1u << 2,
    WJIT_FLAG_A64_LSE = 1u << 3,
};

enum WjitImportFlags : uint32_t {
    WJIT_IMP_RUNTIME_OS = 1u << 0,
    WJIT_IMP_USER_HOST = 1u << 1,
};

enum WjitSeg : uint8_t {
    WJIT_SEG_CODE = 0,
    WJIT_SEG_RODATA = 1,
    WJIT_SEG_RW = 2,
    WJIT_SEG_IMPORT = 3,
};

enum WjitRelocKind : uint8_t {
    WJIT_RELOC_A64_CALL26 = 1,
    WJIT_RELOC_A64_ADR_PAGE21 = 2,
    WJIT_RELOC_A64_LO12 = 3,
    WJIT_RELOC_X64_CALL_REL32 = 4,
    WJIT_RELOC_X64_REL32 = 5,
    WJIT_RELOC_X64_IMAGE_OFF32 = 6,
};

struct WjitHeader {
    uint64_t magic;
    uint16_t arch;
    uint16_t os;
    uint32_t flags;
    uint32_t code_size;
    uint32_t code_align;
    uint32_t rodata_size;
    uint32_t rodata_align;
    uint32_t data_size;
    uint32_t bss_size;
    uint32_t rw_align;
    uint32_t init_offset;
    uint32_t fini_offset;
    uint32_t mod_id_offset;
    uint32_t n_imports;
    uint32_t n_exports;
    uint32_t n_code_relocs;
    uint32_t n_data_relocs;
    uint32_t strtab_size;
    uint32_t reserved0;
};
static_assert(sizeof(WjitHeader) == 80, "WjitHeader must be 80 bytes with zero padding");

struct WjitImport {
    uint32_t name_off;
    uint32_t flags;
};
static_assert(sizeof(WjitImport) == 8, "WjitImport must be 8 bytes");

struct WjitExport {
    uint32_t name_off;
    uint32_t seg;
    uint32_t off;
    uint32_t is_data;
};
static_assert(sizeof(WjitExport) == 16, "WjitExport must be 16 bytes");

struct WjitCodeReloc {
    uint32_t at;
    uint32_t target_idx_or_off;
    int64_t addend;
    uint8_t kind;
    uint8_t target_seg;
    uint16_t pad0;
    uint32_t pad1;
};
static_assert(sizeof(WjitCodeReloc) == 24, "WjitCodeReloc must be 24 bytes with zero padding");

struct WjitDataReloc {
    uint32_t at_rw_off;
    uint32_t target_seg;
    uint64_t target_off;
};
static_assert(sizeof(WjitDataReloc) == 16, "WjitDataReloc must be 16 bytes");

struct WjitSrvReqHdr {
    uint32_t magic;
    uint32_t n_args;
    uint32_t args_bytes;
    uint32_t src_bytes;
};
static_assert(sizeof(WjitSrvReqHdr) == 16, "WjitSrvReqHdr must be 16 bytes");

struct WjitSrvRespHdr {
    uint32_t magic;
    int32_t exit_code;
    uint32_t blob_bytes;
    uint32_t diag_bytes;
};
static_assert(sizeof(WjitSrvRespHdr) == 16, "WjitSrvRespHdr must be 16 bytes");

inline bool is_safe_macro_ident(std::string_view s) {
    if (s.empty()) return false;
    auto ok0 = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    auto ok = [&](char c) { return ok0(c) || (c >= '0' && c <= '9'); };
    if (!ok0(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i)
        if (!ok(s[i])) return false;
    return true;
}

// Single shared compiler-flag allowlist used by both libwarpcc (client) and --jit-server (server)
// so callers cannot smuggle filesystem outputs (-MD/-MF/-o), host includes (-I/-include), or @files.
inline bool is_allowed_jit_flag(std::string_view a) {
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
        for (char c : rest)
            if (c == '\n' || c == '\r') return false;
        return true;
    }
    if (a.starts_with("-U") && a.size() > 2) return is_safe_macro_ident(a.substr(2));
    return false;
}

// Strict flag allowlist for warpcc-ptx --ptx-server (CUDA device-only PTX compilation).
inline bool is_allowed_ptx_flag(std::string_view a) {
    if (a.empty() || a[0] != '-') return false;
    if (a == "-O0" || a == "-O1" || a == "-O2" || a == "-O3"
        || a == "-use_fast_math" || a == "--use_fast_math"
        || a == "-ftz=true" || a == "-ftz=false"
        || a == "-prec-div=true" || a == "-prec-div=false"
        || a == "-prec-sqrt=true" || a == "-prec-sqrt=false"
        || a == "-fmad=true" || a == "-fmad=false"
        || a == "--no-host-includes"
        || a == "-w" || a == "-Wall" || a == "-Wextra" || a == "-Werror")
        return true;
    if (a.starts_with("-arch=sm_")) {
        std::string_view rest = a.substr(9);
        if (rest.size() < 2 || rest.size() > 4) return false;
        size_t n = rest.size();
        if (rest.back() == 'a' || rest.back() == 'f') --n;
        if (n < 2) return false;
        for (size_t i = 0; i < n; ++i)
            if (rest[i] < '0' || rest[i] > '9') return false;
        return true;
    }
    if (a.starts_with("-maxrregcount=")) {
        std::string_view rest = a.substr(14);
        if (rest.empty() || rest.size() > 3) return false;
        for (char c : rest)
            if (c < '0' || c > '9') return false;
        return true;
    }
    if (a.starts_with("-D") && a.size() > 2) {
        std::string_view rest = a.substr(2);
        size_t eq = rest.find('=');
        std::string_view name = eq == std::string_view::npos ? rest : rest.substr(0, eq);
        if (!is_safe_macro_ident(name)) return false;
        for (char c : rest)
            if (c == '\n' || c == '\r') return false;
        return true;
    }
    if (a.starts_with("-U") && a.size() > 2) return is_safe_macro_ident(a.substr(2));
    return false;
}

} // namespace warpcc_wjit
