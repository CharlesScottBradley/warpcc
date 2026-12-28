/* MIT License, see LICENSE
 * Copyright (c) 2026 Charles Scott Bradley
 *
 * libwarpcc: Zero-disk, W^X in-process C++23 JIT library backed by warpcc (FTLC 0.5.0 base).
 */

#ifndef WARPCC_JIT_H
#define WARPCC_JIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WarpccJitCtx WarpccJitCtx;
typedef struct WarpccJitMod WarpccJitMod;

typedef struct WarpccHostSym {
    const char* name;
    void*       addr;
} WarpccHostSym;

typedef struct WarpccJitOpts {
    const char*          warpcc_bin;     /* NULL = auto-discover $WARPCC_BIN, ~/.ftlc/bin/warpcc, PATH */
    int                  opt_level;      /* 0 or 3 (negative or default = 3) */
    int                  enable_plugins; /* non-zero = allow built-in compile-time plugins (default 1) */
    int                  march_native;   /* non-zero = pass -march=native on supported targets (default 1) */
    const WarpccHostSym* host_syms;      /* optional default host symbol bindings */
    size_t               n_host_syms;
    const char* const*   extra_flags;    /* optional extra compiler flags (e.g. "-ffp-contract=on") */
    size_t               n_extra_flags;
} WarpccJitOpts;

/* Initialize a JIT context and pre-warmed compiler zygote.
 * Returns NULL on error and allocates a human-readable string in *err_out (free with warpcc_jit_free). */
WarpccJitCtx* warpcc_jit_create(const WarpccJitOpts* opts, char** err_out);

/* Shut down the compiler zygote cleanly and release all context resources. */
void warpcc_jit_destroy(WarpccJitCtx* ctx);

/* Compile C++23 source in memory into a relocatable WJIT0001 binary blob (0 disk writes).
 * Returns 0 on success (caller frees *blob_out with warpcc_jit_free).
 * Returns non-zero on error and sets *diag_json_out to compiler JSON diagnostics (free with warpcc_jit_free). */
int warpcc_jit_compile_blob(
    WarpccJitCtx* ctx,
    const char*   cpp_src,
    size_t        cpp_len,
    uint8_t**     blob_out,
    size_t*       blob_len_out,
    char**        diag_json_out);

/* Validate and load a WJIT0001 blob directly into W^X executable memory (< 0.1 ms).
 * Extra host symbols override ctx->host_syms and dlsym(RTLD_DEFAULT, ...).
 * Returns NULL on error and populates *err_out (free with warpcc_jit_free). */
WarpccJitMod* warpcc_jit_load_blob(
    WarpccJitCtx*        ctx,
    const uint8_t*       blob,
    size_t               blob_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               err_out);

/* One-shot compile + load into executable memory.
 * Returns NULL on error and populates *diag_json_out (free with warpcc_jit_free). */
WarpccJitMod* warpcc_jit_compile_and_load(
    WarpccJitCtx*        ctx,
    const char*          cpp_src,
    size_t               cpp_len,
    const WarpccHostSym* extra_syms,
    size_t               n_extra_syms,
    char**               diag_json_out);

/* Look up an exported function or global data symbol in a loaded module. Returns NULL if not found. */
void* warpcc_jit_sym(const WarpccJitMod* mod, const char* name);

/* Unload a module, releasing any module TLS keys and unmapping W^X slabs. */
void warpcc_jit_unload(WarpccJitMod* mod);

/* Free memory returned by libwarpcc (*blob_out, *err_out, *diag_json_out). */
void warpcc_jit_free(void* p);

#ifdef __cplusplus
}
#endif

#endif /* WARPCC_JIT_H */
