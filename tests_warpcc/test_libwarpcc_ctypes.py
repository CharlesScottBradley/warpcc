#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
"""Python ctypes C-ABI verification suite for libwarpcc."""

import ctypes
import platform
import sys
import time


class WarpccHostSym(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("addr", ctypes.c_void_p)]


class WarpccJitOpts(ctypes.Structure):
    _fields_ = [
        ("warpcc_bin", ctypes.c_char_p),
        ("opt_level", ctypes.c_int),
        ("enable_plugins", ctypes.c_int),
        ("march_native", ctypes.c_int),
        ("host_syms", ctypes.POINTER(WarpccHostSym)),
        ("n_host_syms", ctypes.c_size_t),
        ("extra_flags", ctypes.POINTER(ctypes.c_char_p)),
        ("n_extra_flags", ctypes.c_size_t),
        ("allow_default_dlsym", ctypes.c_int),
        ("allow_host_includes", ctypes.c_int),
        ("compile_timeout_ms", ctypes.c_int),
        ("max_workers", ctypes.c_int),
        ("language", ctypes.c_int),
    ]


def main() -> int:
    lib_path = sys.argv[1] if len(sys.argv) > 1 else (
        "./build/libwarpcc.dylib" if platform.system() == "Darwin" else "./build/libwarpcc.so"
    )
    warpcc_bin = sys.argv[2].encode() if len(sys.argv) > 2 else b"./build/warpcc"

    lib = ctypes.CDLL(lib_path)
    lib.warpcc_jit_abi_version.argtypes = []
    lib.warpcc_jit_abi_version.restype = ctypes.c_uint32
    assert lib.warpcc_jit_abi_version() == 1, f"unexpected abi version: {lib.warpcc_jit_abi_version()}"
    lib.warpcc_jit_create.argtypes = [ctypes.POINTER(WarpccJitOpts), ctypes.POINTER(ctypes.c_char_p)]
    lib.warpcc_jit_create.restype = ctypes.c_void_p
    lib.warpcc_jit_destroy.argtypes = [ctypes.c_void_p]
    lib.warpcc_jit_compile_blob.argtypes = [
        ctypes.c_void_p,
        ctypes.c_char_p,
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_size_t),
        ctypes.POINTER(ctypes.c_char_p),
    ]
    lib.warpcc_jit_compile_blob.restype = ctypes.c_int
    lib.warpcc_jit_load_blob.argtypes = [
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.POINTER(WarpccHostSym),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_char_p),
    ]
    lib.warpcc_jit_load_blob.restype = ctypes.c_void_p
    lib.warpcc_jit_compile_and_load.argtypes = [
        ctypes.c_void_p,
        ctypes.c_char_p,
        ctypes.c_size_t,
        ctypes.POINTER(WarpccHostSym),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_char_p),
    ]
    lib.warpcc_jit_compile_and_load.restype = ctypes.c_void_p
    lib.warpcc_jit_sym.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    lib.warpcc_jit_sym.restype = ctypes.c_void_p
    lib.warpcc_jit_unload.argtypes = [ctypes.c_void_p]
    lib.warpcc_jit_free.argtypes = [ctypes.c_void_p]

    # Bind a live Python callback as a host C function pointer!
    CB_TYPE = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_int64, ctypes.c_int64)

    @CB_TYPE
    def py_host_combine(a: int, b: int) -> int:
        return a * 10 + b

    host_syms = (WarpccHostSym * 1)(
        WarpccHostSym(b"py_host_combine", ctypes.cast(py_host_combine, ctypes.c_void_p))
    )
    opts = WarpccJitOpts(
        warpcc_bin=warpcc_bin,
        opt_level=3,
        enable_plugins=1,
        march_native=1,
        host_syms=host_syms,
        n_host_syms=1,
        extra_flags=None,
        n_extra_flags=0,
    )

    err = ctypes.c_char_p()
    ctx = lib.warpcc_jit_create(ctypes.byref(opts), ctypes.byref(err))
    assert ctx, f"warpcc_jit_create failed: {err.value}"

    # 1. Compile to WJIT blob, then load & call (including Python callback)
    src = b"""
#include <cstdint>
extern "C" int64_t py_host_combine(int64_t a, int64_t b);
extern "C" int64_t jit_entry(int64_t n) {
    int64_t acc = 0;
    for (int64_t i = 0; i < n; ++i) acc += py_host_combine(i, 7);
    return acc;
}
"""
    blob_ptr = ctypes.c_void_p()
    blob_len = ctypes.c_size_t()
    diag = ctypes.c_char_p()
    t0 = time.perf_counter()
    rc = lib.warpcc_jit_compile_blob(ctx, src, len(src), ctypes.byref(blob_ptr), ctypes.byref(blob_len), ctypes.byref(diag))
    assert rc == 0 and blob_ptr.value and blob_len.value > 0, f"compile_blob failed: rc={rc} diag={diag.value}"

    mod = lib.warpcc_jit_load_blob(ctx, blob_ptr, blob_len, None, 0, ctypes.byref(err))
    assert mod, f"load_blob failed: {err.value}"
    fn_addr = lib.warpcc_jit_sym(mod, b"jit_entry")
    assert fn_addr, "missing jit_entry"
    fn = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_int64)(fn_addr)
    got = fn(10)
    t_ms = (time.perf_counter() - t0) * 1000.0
    expected = sum(i * 10 + 7 for i in range(10))
    assert got == expected, f"got {got} != expected {expected}"
    lib.warpcc_jit_unload(mod)
    lib.warpcc_jit_free(blob_ptr)

    # 2. Verify [[warpdb::udf]] plugin security gate via Python ctypes
    evil = b"""
#include <cstdlib>
[[warpdb::udf]] extern "C" int bad(int x) { return std::system("id") + x; }
"""
    diag2 = ctypes.c_char_p()
    mod2 = lib.warpcc_jit_compile_and_load(ctx, evil, len(evil), None, 0, ctypes.byref(diag2))
    assert not mod2 and diag2.value and b"forbidden" in diag2.value, f"expected UDF block, got mod={mod2} diag={diag2.value}"
    lib.warpcc_jit_free(ctypes.cast(diag2, ctypes.c_void_p))

    lib.warpcc_jit_destroy(ctx)
    print(f"[PASS] Python ctypes C ABI ({lib_path}): compile+load+py_callback={got} ({t_ms:.2f} ms, blob={blob_len.value} B), udf_guard=BLOCKED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
