// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Shared WJIT0002 relocatable JIT blob format and --jit-server wire protocol
// between warpcc's additive emitter and the libwarpcc host loader.

#pragma once

#include <cstddef>
#include <cstdint>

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

} // namespace warpcc_wjit
