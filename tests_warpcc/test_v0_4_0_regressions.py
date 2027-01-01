#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
"""
v0.4.0 regression suite (upstream FTLC 0.5.10 merge & coexistence):
  1. Verifies warpcc reports FTLC 0.5.10 base version.
  2. Verifies clean option rejection when combining -fdlopen with -shared or --emit-jit-blob.
  3. Verifies Linux coexistence: upstream -fdlopen AND warpcc dynamic dlopen (without -fdlopen)
     plus -shared and WJIT0002 all work cleanly on the same toolchain.
  4. Verifies 0.5.10 _Noreturn load-hoisting bugfix under -O3 and 16-byte NEON string routines
     (strlen/strchr/memchr/strcmp) across executable and WJIT0002 modes.
  5. Verifies ARM64 dynamic executables (elf_dyn.h) handle 0.5.10 PC-relative A64Adr21/A64Literal19
     relocations cleanly without linker errors.
"""

import ctypes
import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run(cmd, cwd=None, check=True):
    p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if check and p.returncode != 0:
        raise AssertionError(
            f"Command failed (rc={p.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{p.stdout}\nSTDERR:\n{p.stderr}"
        )
    return p


def main() -> int:
    warpcc = sys.argv[1] if len(sys.argv) > 1 else "./build/warpcc"
    is_linux = platform.system() == "Linux"
    is_macos = platform.system() == "Darwin"
    is_arm64 = platform.machine() in ("aarch64", "arm64")

    # 1. Version check (read expected base version dynamically from src/version.h)
    ver_h = (Path(__file__).resolve().parent.parent / "src" / "version.h").read_text(encoding="utf-8")
    m = re.search(r'ftlc_public_version\s*=\s*"([^"]+)"', ver_h)
    assert m, "Could not parse ftlc_public_version from src/version.h"
    expected_ver = m.group(1)
    ver = run([warpcc, "--version"]).stdout
    assert expected_ver in ver, f"Expected {expected_ver} in --version, got: {ver}"

    with tempfile.TemporaryDirectory(prefix="warpcc_v040_") as td:
        tmp = Path(td)

        # 2. Clean mutual-exclusion check for -fdlopen + -shared / --emit-jit-blob on Linux
        if is_linux:
            stub = tmp / "stub.c"
            stub.write_text("int f(void) { return 42; }\n")
            p1 = run([warpcc, "-fdlopen", "-shared", str(stub), "-o", str(tmp / "bad.so")], check=False)
            assert p1.returncode != 0 and "cannot be combined" in (p1.stdout + p1.stderr), (
                f"Expected clean -fdlopen -shared rejection, got rc={p1.returncode}: {p1.stderr}"
            )
            p2 = run([warpcc, "-fdlopen", "--emit-jit-blob", str(stub), "-o", str(tmp / "bad.wjit")], check=False)
            assert p2.returncode != 0 and "cannot be combined" in (p2.stdout + p2.stderr), (
                f"Expected clean -fdlopen --emit-jit-blob rejection, got rc={p2.returncode}: {p2.stderr}"
            )

        # 3. _Noreturn load-hoisting safety + NEON string ops + PC-relative global access
        src_nr = tmp / "noreturn_str.cpp"
        src_nr.write_text(r"""
#include <cstdio>
#include <cstring>
#include <cstdlib>

static int g_val = 77;
static const char* g_str = "0123456789abcdef_warpcc_0_4_0_neon_string_check";

[[noreturn]] __attribute__((noinline)) static void bail(int code) {
    std::printf("BAIL %d\n", code);
    std::exit(0);
}

__attribute__((noinline)) static int check_ptr(const int* p) {
    if (!p) bail(1);
    return *p + g_val;
}

int main() {
    int x = 23;
    if (check_ptr(&x) != 100) return 10;
    if (std::strlen(g_str) != 47) return 11;
    const char* p = std::strchr(g_str, 'w');
    if (!p || std::strncmp(p, "warpcc", 6) != 0) return 12;
    const void* m = std::memchr(g_str, 'n', 47);
    if (!m || std::strcmp(g_str, g_str) != 0) return 13;
    // Must not crash by hoisting *p above bail(1)
    check_ptr(nullptr);
    return 99;
}
""")
        bin_nr = tmp / "noreturn_str"
        run([warpcc, "-std=c++23", "-O3", str(src_nr), "-o", str(bin_nr)])
        r_nr = run([str(bin_nr)])
        assert r_nr.stdout.strip() == "BAIL 1", f"Unexpected noreturn output: {r_nr.stdout}"

        # 4. Linux coexistence: upstream -fdlopen AND warpcc dynamic dlopen (without -fdlopen)
        #    plus A64Adr21 / A64Literal19 inside elf_dyn.h dynamic executable!
        if is_linux:
            src_lib = tmp / "plug.c"
            src_lib.write_text("int add_mul(int a, int b) { return a * 10 + b; }\n")
            so_lib = tmp / "libplug.so"
            run([warpcc, "-std=c23", "-O3", "-shared", str(src_lib), "-o", str(so_lib)])

            src_dl = tmp / "test_dl_coexist.c"
            src_dl.write_text(r"""
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

static int g_factor = 3;
static const char* g_tag = "warpcc_dyn_adr_ok";

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    void* h = dlopen(argv[1], RTLD_NOW);
    if (!h) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 3; }
    int (*fn)(int, int) = (int (*)(int, int))dlsym(h, "add_mul");
    if (!fn) { fprintf(stderr, "dlsym failed: %s\n", dlerror()); return 4; }
    int r = fn(4, 2) * g_factor;
    dlclose(h);
    if (strlen(g_tag) != 17) return 5;
    printf("%d\n", r);
    return r == 126 ? 0 : 6;
}
""")
            # Mode A: warpcc default dynamic ELF (elf_dyn.h, no -fdlopen; exercises A64Adr21/A64Literal19!)
            bin_dyn = tmp / "dl_warpcc_dyn"
            run([warpcc, "-std=c23", "-O3", str(src_dl), "-o", str(bin_dyn)])
            r_dyn = run([str(bin_dyn), str(so_lib)])
            assert r_dyn.stdout.strip() == "126", f"warpcc dyn dlopen failed: {r_dyn.stdout}"

            # Mode B: upstream -fdlopen (glibc_bridge in elf.cpp)
            bin_bridge = tmp / "dl_glibc_bridge"
            run([warpcc, "-std=c23", "-O3", "-fdlopen", str(src_dl), "-o", str(bin_bridge)])
            r_br = run([str(bin_bridge), str(so_lib)])
            assert r_br.stdout.strip() == "126", f"upstream -fdlopen failed: {r_br.stdout}"

        # 5. WJIT0002 call-heavy + NEON string + 7-arg host function pointer callback test
        #    (validates bottom_up interprocedural regalloc on A64 Linux & __ftl_fnptr_raw_wide in WJIT)
        repo_root = Path(warpcc).resolve().parent.parent
        lib_name = "libwarpcc.dylib" if is_macos else "libwarpcc.so"
        lib_path = repo_root / "build" / lib_name
        if lib_path.exists():
            class WarpccJitOpts(ctypes.Structure):
                _fields_ = [
                    ("warpcc_bin", ctypes.c_char_p),
                    ("opt_level", ctypes.c_int),
                    ("enable_plugins", ctypes.c_int),
                    ("march_native", ctypes.c_int),
                    ("host_syms", ctypes.c_void_p),
                    ("n_host_syms", ctypes.c_size_t),
                    ("extra_flags", ctypes.c_void_p),
                    ("n_extra_flags", ctypes.c_size_t),
                    ("allow_default_dlsym", ctypes.c_int),
                    ("allow_host_includes", ctypes.c_int),
                    ("compile_timeout_ms", ctypes.c_int),
                    ("max_workers", ctypes.c_int),
                    ("language", ctypes.c_int),
                ]

            src_jit = r"""
#include <string.h>
typedef int (*host_sum7_fn)(int, int, int, int, int, int, int);
typedef struct HostCtx {
    host_sum7_fn cb;
} HostCtx;
__attribute__((noinline)) static int leaf_mix(int a, int b) {
    return (a * 3 + b) ^ (a >> 1);
}
int wjit_v040_entry(const char* s, int n, const HostCtx* ctx) {
    int acc = (int)strlen(s);
    for (int i = 0; i < n; i++) {
        acc += leaf_mix(i, acc & 7);
    }
    return acc + ctx->cb(1, 2, 3, 4, 5, 6, 7);
}
"""
            wjit_blob = tmp / "v040_test.wjit"
            wjit_c = tmp / "v040_test.c"
            wjit_c.write_text(src_jit)
            run([warpcc, "-std=c23", "-O3", "-shared", "--emit-jit-blob", str(wjit_c), "-o", str(wjit_blob)])
            assert wjit_blob.read_bytes()[:8] == b"WJIT0002", "Expected WJIT0002 magic"

            lib = ctypes.CDLL(str(lib_path))
            lib.warpcc_jit_create.argtypes = [ctypes.POINTER(WarpccJitOpts), ctypes.POINTER(ctypes.c_char_p)]
            lib.warpcc_jit_create.restype = ctypes.c_void_p
            lib.warpcc_jit_destroy.argtypes = [ctypes.c_void_p]
            lib.warpcc_jit_load_blob.argtypes = [
                ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                ctypes.POINTER(ctypes.c_char_p),
            ]
            lib.warpcc_jit_load_blob.restype = ctypes.c_void_p
            lib.warpcc_jit_sym.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            lib.warpcc_jit_sym.restype = ctypes.c_void_p
            lib.warpcc_jit_unload.argtypes = [ctypes.c_void_p]
            lib.warpcc_jit_free.argtypes = [ctypes.c_void_p]

            opts = WarpccJitOpts(
                warpcc_bin=str(Path(warpcc).resolve()).encode(),
                opt_level=3, enable_plugins=1, march_native=1,
                host_syms=None, n_host_syms=0, extra_flags=None, n_extra_flags=0,
                allow_default_dlsym=0, allow_host_includes=0, compile_timeout_ms=30000,
                max_workers=1, language=1,
            )
            err = ctypes.c_char_p()
            ctx = lib.warpcc_jit_create(ctypes.byref(opts), ctypes.byref(err))
            assert ctx, f"warpcc_jit_create failed: {err.value}"
            try:
                blob = wjit_blob.read_bytes()
                mod = lib.warpcc_jit_load_blob(ctx, blob, len(blob), None, 0, ctypes.byref(err))
                assert mod, f"warpcc_jit_load_blob failed: {err.value}"
                try:
                    fn_addr = lib.warpcc_jit_sym(mod, b"wjit_v040_entry")
                    assert fn_addr, "Missing wjit_v040_entry symbol"
                    CB7 = ctypes.CFUNCTYPE(
                        ctypes.c_int,
                        ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                        ctypes.c_int, ctypes.c_int, ctypes.c_int,
                    )
                    class HostCtx(ctypes.Structure):
                        _fields_ = [("cb", CB7)]
                    @CB7
                    def py_sum7(a, b, c, d, e, f, g):
                        return a * 1 + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7

                    hctx = HostCtx(cb=py_sum7)
                    fn = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(HostCtx))(fn_addr)
                    got = fn(b"hello_ftlc_0_5_10", 64, ctypes.byref(hctx))
                    acc = len("hello_ftlc_0_5_10")
                    for i in range(64):
                        acc += ((i * 3 + (acc & 7)) ^ (i >> 1))
                    acc += 140
                    assert got == acc, f"WJIT0002 result mismatch: got={got} expected={acc}"
                finally:
                    lib.warpcc_jit_unload(mod)
            finally:
                lib.warpcc_jit_destroy(ctx)

    print(
        f"PASS: test_v0_4_0_regressions (FTLC 0.5.10 merge, noreturn, NEON strings, "
        f"{'fdlopen+dyn-dlopen+adr21, ' if is_linux else ''}WJIT0002, arch={platform.machine()})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
