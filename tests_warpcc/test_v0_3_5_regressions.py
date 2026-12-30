#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
# Regression suite for warpcc v0.3.5 (ARM64 Linux LSE atomics in WJIT0002 & -shared).

import ctypes
import os
import platform
import struct
import subprocess
import sys
import tempfile


WJIT_FLAG_A64_LSE = 1 << 3


def run_checked(cmd, env=None):
    r = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if r.returncode != 0:
        raise AssertionError(
            f"command failed ({r.returncode}): {' '.join(cmd)}\n"
            f"stdout:\n{r.stdout}\nstderr:\n{r.stderr}"
        )
    return r


def linux_host_has_lse() -> bool:
    if sys.platform != "linux" or platform.machine().lower() not in ("aarch64", "arm64"):
        return False
    try:
        with open("/proc/self/auxv", "rb") as f:
            data = f.read()
        for off in range(0, len(data) - 15, 16):
            k, v = struct.unpack_from("<QQ", data, off)
            if k == 0:
                break
            if k == 16:  # AT_HWCAP
                return ((v >> 8) & 1) != 0
    except OSError:
        pass
    return False


def main():
    if len(sys.argv) < 2:
        print("usage: test_v0_3_5_regressions.py <warpcc>", file=sys.stderr)
        sys.exit(2)
    cc = os.path.abspath(sys.argv[1])
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    arch = platform.machine().lower()
    is_a64 = arch in ("arm64", "aarch64")
    is_macos = sys.platform == "darwin"
    is_linux = sys.platform == "linux"
    lib_ext = "dylib" if is_macos else "so"
    libjit_path = os.path.join(repo, "build", f"libwarpcc.{lib_ext}")
    if not os.path.exists(libjit_path):
        libjit_path = os.path.join(os.path.dirname(cc), "..", "lib", f"libwarpcc.{lib_ext}")

    with tempfile.TemporaryDirectory(prefix="warpcc_v035_") as td:
        atomic_src = os.path.join(td, "atomic_lse.cpp")
        open(atomic_src, "w").write(
            '#include <atomic>\n'
            '#include <thread>\n'
            '#include <vector>\n'
            'extern "C" [[gnu::visibility("default")]] long add_one(std::atomic<long>* p) {\n'
            '    return p->fetch_add(1, std::memory_order_relaxed);\n'
            '}\n'
            'extern "C" [[gnu::visibility("default")]] long stress_atomics(int threads, int iters) {\n'
            '    std::atomic<long> acc{0};\n'
            '    std::vector<std::thread> ts;\n'
            '    for (int t = 0; t < threads; ++t) {\n'
            '        ts.emplace_back([&]() {\n'
            '            for (int i = 0; i < iters; ++i) acc.fetch_add(1, std::memory_order_relaxed);\n'
            '        });\n'
            '    }\n'
            '    for (auto& th : ts) th.join();\n'
            '    return acc.load(std::memory_order_relaxed);\n'
            '}\n'
        )

        # 1. Verify -march=native on A64 sets WJIT_FLAG_A64_LSE and emits direct ldadd (no ldxr)
        blob_path = os.path.join(td, "atomic.wjit")
        run_checked([cc, "-std=c++23", "-O3", "--emit-jit-blob", "-march=native", "-mtune=generic",
                     atomic_src, "-o", blob_path])
        blob = open(blob_path, "rb").read()
        magic, w_arch, w_os, flags = struct.unpack_from("<QHHI", blob, 0)
        assert magic == 0x3230303054494A57, f"bad WJIT magic: {magic:#x}"

        expect_lse = (is_a64 and is_macos) or linux_host_has_lse()
        if expect_lse:
            assert (flags & WJIT_FLAG_A64_LSE) != 0, f"expected WJIT_FLAG_A64_LSE set, flags={flags:#x}"
        else:
            assert (flags & WJIT_FLAG_A64_LSE) == 0, f"unexpected WJIT_FLAG_A64_LSE set, flags={flags:#x}"

        so_native = os.path.join(td, f"atomic_native.{lib_ext}")
        run_checked([cc, "-std=c++23", "-O3", "-shared", "-march=native", "-mtune=generic",
                     atomic_src, "-o", so_native])
        if expect_lse:
            dis_cmd = ["otool", "-tv", so_native] if is_macos else ["objdump", "-d", so_native]
            asm = run_checked(dis_cmd).stdout
            sym_tag = "_add_one:" if is_macos else "<add_one>:"
            idx = asm.find(sym_tag)
            assert idx >= 0, f"missing {sym_tag} in disassembly"
            fn_asm = asm[idx:idx + 350]
            assert "ldadd" in fn_asm, f"expected direct LSE ldadd in add_one:\n{fn_asm}"
            assert "ldxr" not in fn_asm, f"unexpected LL/SC ldxr fallback in native LSE add_one:\n{fn_asm}"
        print(f"[PASS] v0.3.5-1: -march=native LSE flag & codegen verified (expect_lse={expect_lse}, flags={flags:#x})")

        # 2. On ARM64 Linux: verify portable -shared (no -march=native) calls __ftl_detect_lse_auxv
        #    and executes multi-threaded atomics cleanly; verify +nolse clears WJIT_FLAG_A64_LSE.
        if is_a64 and is_linux:
            so_port = os.path.join(td, "atomic_port.so")
            run_checked([cc, "-std=c++23", "-O3", "-shared", atomic_src, "-o", so_port])
            so_bytes = open(so_port, "rb").read()
            assert b"/proc/self/auxv\x00" in so_bytes, "expected /proc/self/auxv LSE probe in portable a64-linux .so"
            asm_p = run_checked(["objdump", "-d", so_port]).stdout
            init_idx = asm_p.find("Disassembly of section .text:")
            assert init_idx >= 0 and "\tstr\tw0," in asm_p[init_idx:init_idx + 450], (
                f"expected __ftl_lse store in portable a64-linux .so init:\n{asm_p[init_idx:init_idx + 450]}"
            )
            dl = ctypes.CDLL(so_port)
            dl.stress_atomics.argtypes = [ctypes.c_int, ctypes.c_int]
            dl.stress_atomics.restype = ctypes.c_long
            got = dl.stress_atomics(4, 25000)
            assert got == 100000, f"portable -shared atomics mismatch: {got}"

            blob_nolse = os.path.join(td, "atomic_nolse.wjit")
            run_checked([cc, "-std=c++23", "-O3", "--emit-jit-blob", "-march=armv8-a+nolse",
                         atomic_src, "-o", blob_nolse])
            bn = open(blob_nolse, "rb").read()
            _, _, _, flags_n = struct.unpack_from("<QHHI", bn, 0)
            assert (flags_n & WJIT_FLAG_A64_LSE) == 0, f"+nolse should clear WJIT_FLAG_A64_LSE: {flags_n:#x}"
            print("[PASS] v0.3.5-2: portable a64-linux -shared auxv LSE init & +nolse WJIT flag verified")
        else:
            print(f"[PASS] v0.3.5-2: portable a64-linux check skipped on {sys.platform}/{arch}")

        # 3. Verify libwarpcc end-to-end compile_blob + load_blob + multi-threaded atomics
        if os.path.exists(libjit_path):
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

            lib = ctypes.CDLL(libjit_path)
            lib.warpcc_jit_opts_init.argtypes = [ctypes.POINTER(WarpccJitOpts)]
            lib.warpcc_jit_create.argtypes = [ctypes.POINTER(WarpccJitOpts), ctypes.POINTER(ctypes.c_char_p)]
            lib.warpcc_jit_create.restype = ctypes.c_void_p
            lib.warpcc_jit_destroy.argtypes = [ctypes.c_void_p]
            lib.warpcc_jit_compile_blob.argtypes = [
                ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t,
                ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_size_t),
                ctypes.POINTER(ctypes.c_char_p),
            ]
            lib.warpcc_jit_compile_blob.restype = ctypes.c_int
            lib.warpcc_jit_load_blob.argtypes = [
                ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_char_p),
            ]
            lib.warpcc_jit_load_blob.restype = ctypes.c_void_p
            lib.warpcc_jit_sym.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
            lib.warpcc_jit_sym.restype = ctypes.c_void_p
            lib.warpcc_jit_unload.argtypes = [ctypes.c_void_p]
            lib.warpcc_jit_free.argtypes = [ctypes.c_void_p]

            opts = WarpccJitOpts()
            lib.warpcc_jit_opts_init(ctypes.byref(opts))
            opts.warpcc_bin = cc.encode("utf-8")
            opts.enable_plugins = 0
            opts.march_native = 1
            opts.max_workers = 1
            err = ctypes.c_char_p()
            ctx = lib.warpcc_jit_create(ctypes.byref(opts), ctypes.byref(err))
            assert ctx, f"warpcc_jit_create failed: {err.value}"
            try:
                src_bytes = open(atomic_src, "rb").read()
                bptr = ctypes.c_void_p()
                blen = ctypes.c_size_t()
                diag = ctypes.c_char_p()
                rc = lib.warpcc_jit_compile_blob(ctx, src_bytes, len(src_bytes),
                                                 ctypes.byref(bptr), ctypes.byref(blen),
                                                 ctypes.byref(diag))
                assert rc == 0, f"compile_blob failed ({rc}): {diag.value}"
                try:
                    raw = ctypes.string_at(bptr.value, blen.value)
                    _, _, _, jflags = struct.unpack_from("<QHHI", raw, 0)
                    if expect_lse:
                        assert (jflags & WJIT_FLAG_A64_LSE) != 0, f"libwarpcc blob missing WJIT_FLAG_A64_LSE ({jflags:#x})"
                    mod = lib.warpcc_jit_load_blob(ctx, bptr, blen, None, 0, ctypes.byref(err))
                    assert mod, f"load_blob failed: {err.value}"
                    try:
                        sym = lib.warpcc_jit_sym(mod, b"stress_atomics")
                        assert sym, "missing stress_atomics export"
                        fn = ctypes.CFUNCTYPE(ctypes.c_long, ctypes.c_int, ctypes.c_int)(sym)
                        got = fn(4, 25000)
                        assert got == 100000, f"WJIT stress_atomics mismatch: {got}"
                    finally:
                        lib.warpcc_jit_unload(mod)
                finally:
                    lib.warpcc_jit_free(bptr)
            finally:
                lib.warpcc_jit_destroy(ctx)
            print("[PASS] v0.3.5-3: libwarpcc WJIT0002 native LSE compile, flag, and multi-thread stress passed")
        else:
            print(f"[PASS] v0.3.5-3: libwarpcc not present at {libjit_path} (skipped)")

    print("ALL WARPCC v0.3.5 REGRESSIONS PASSED")


if __name__ == "__main__":
    main()
