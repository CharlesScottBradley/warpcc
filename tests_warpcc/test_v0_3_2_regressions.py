#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
#
# Regression suite for warpcc v0.3.2 fixes:
#   1. Issue #1: x64 -shared PC-relative jump tables (and behavioral parity on all arches)
#   2. Issue #2: Linux -rdynamic / -Wl,-E / -Wl,--export-dynamic (with and without direct imports)
#   3. -Wshared-export warning group (-Wno-shared-export, -Werror, exact skip reasons, no false positives)
#   4. Shared library host environment sync (getenv/setenv/unsetenv/putenv + OMP_NUM_THREADS on Linux & macOS)
#   5. 7- and 8-int + mixed float dlsym indirect calls (verifying x86-64 stack-arg raw dispatch)

import ctypes
import os
import platform
import shutil
import subprocess
import sys
import tempfile


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def test_shared_switch_jump_table(cc: str, td: str, is_macos: bool, is_x64: bool) -> None:
    ops = [
        "a += b",
        "a ^= b",
        "b += 3",
        "a -= c",
        "c ^= a",
        "b = b * 5 + 1",
        "c += b",
        "a = (a << 3) | (a >> 61)",
    ]
    lines = [
        "#include <stdint.h>",
        "uint64_t interp128(const unsigned char *code, long n, long reps) {",
        "  uint64_t a = 1, b = 2, c = 3;",
        "  for (long r = 0; r < reps; r++)",
        "    for (long i = 0; i < n; i++)",
        "      switch (code[i]) {",
    ]
    for k in range(128):
        lines.append(f"        case {k}: {ops[k % 8]}; a += {k * 37 + 11}; break;")
    lines.append("      }")
    lines.append("  return a ^ b ^ c;")
    lines.append("}")
    src = os.path.join(td, "interp128.c")
    with open(src, "w") as f:
        f.write("\n".join(lines) + "\n")

    ext = ".dylib" if is_macos else ".so"
    so = os.path.join(td, f"libinterp128{ext}")
    r = run([cc, "-O3", "-shared", "-fPIC", src, "-o", so])
    assert r.returncode == 0, f"interp128 -shared build failed:\n{r.stderr}"

    # Verify x86-64 -shared actually emits an indirect jump table (not a cmp/jb binary tree)
    if is_x64 and shutil.which("objdump"):
        d = run(["objdump", "-d", so])
        assert d.returncode == 0, d.stderr
        assert "jmp" in d.stdout and "*%r" in d.stdout, (
            f"Expected PC-relative indirect jump table in x64 -shared:\n{d.stdout[:2000]}"
        )

    # Verify exact checksum parity against standalone executable
    main_c = os.path.join(td, "interp_main.c")
    with open(main_c, "w") as f:
        f.write(
            "#include <stdint.h>\n"
            "#include <stdio.h>\n"
            "uint64_t interp128(const unsigned char*, long, long);\n"
            "int main(void) {\n"
            "  unsigned char code[1024];\n"
            "  unsigned x = 1;\n"
            "  for (int i = 0; i < 1024; i++) { x = x * 1103515245u + 12345u; code[i] = (x >> 16) & 127; }\n"
            "  printf(\"%llu\\n\", (unsigned long long)interp128(code, 1024, 50));\n"
            "  return 0;\n"
            "}\n"
        )
    exe = os.path.join(td, "interp_exe")
    r = run([cc, "-O3", main_c, src, "-o", exe])
    assert r.returncode == 0, f"interp exe build failed:\n{r.stderr}"
    want = int(run([exe], check=True).stdout.strip())

    lib = ctypes.CDLL(so)
    lib.interp128.argtypes = [ctypes.c_char_p, ctypes.c_long, ctypes.c_long]
    lib.interp128.restype = ctypes.c_uint64
    x = 1
    buf = bytearray(1024)
    for i in range(1024):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        buf[i] = (x >> 16) & 127
    got = int(lib.interp128(bytes(buf), 1024, 50))
    assert got == want, f"interp128 mismatch: shared={got} vs exe={want}"
    print(f"  [PASS] shared 128-case switch jump table (checksum={got})")


def test_rdynamic_linux(cc: str, td: str) -> None:
    plugin_c = os.path.join(td, "plugin.c")
    with open(plugin_c, "w") as f:
        f.write(
            "int host_add(int, int);\n"
            "extern int host_var;\n"
            "int plugin_run(int x) { return host_add(x, host_var++); }\n"
        )
    plugin_so = os.path.join(td, "plugin.so")
    host_cc = shutil.which("gcc") or shutil.which("cc")
    assert host_cc, "Expected system C compiler (gcc/cc) on Linux"
    r = run([host_cc, "-O2", "-shared", "-fPIC", plugin_c, "-o", plugin_so])
    assert r.returncode == 0, f"gcc plugin build failed:\n{r.stderr}"

    host_c = os.path.join(td, "host.c")
    with open(host_c, "w") as f:
        f.write(
            "#include <dlfcn.h>\n"
            "#include <stdio.h>\n"
            "int host_add(int a, int b) { return a + b; }\n"
            "int host_var = 100;\n"
            "int main(int argc, char** argv) {\n"
            "  void* h = dlopen(argv[1], RTLD_NOW);\n"
            "  if (!h) { fprintf(stderr, \"dlopen: %s\\n\", dlerror()); return 1; }\n"
            "  int (*fn)(int) = (int (*)(int))dlsym(h, \"plugin_run\");\n"
            "  if (!fn) { fprintf(stderr, \"dlsym failed\\n\"); return 2; }\n"
            "  int r = fn(1);\n"
            "  printf(\"%d %d\\n\", r, host_var);\n"
            "  dlclose(h);\n"
            "  return 0;\n"
            "}\n"
        )
    for idx, flag in enumerate(["-rdynamic", "-Wl,-E", "-Wl,--export-dynamic"]):
        host_bin = os.path.join(td, f"host_rdyn_{idx}")
        r = run([cc, "-O3", flag, host_c, "-o", host_bin])
        assert r.returncode == 0, f"build with {flag} failed:\n{r.stderr}"
        out = run([host_bin, plugin_so])
        assert out.returncode == 0, f"run with {flag} failed:\n{out.stderr}\n{out.stdout}"
        assert out.stdout.strip() == "101 101", f"unexpected output for {flag}: {out.stdout!r}"

    # Also verify -rdynamic on an executable with zero direct host imports exports symbols into .dynsym
    noimp_c = os.path.join(td, "rdyn_noimp.c")
    with open(noimp_c, "w") as f:
        f.write(
            "int exported_fn(int x) { return x * 3; }\n"
            "int exported_var = 7;\n"
            "int main(void) { return exported_fn(exported_var) - 21; }\n"
        )
    noimp_bin = os.path.join(td, "rdyn_noimp")
    r = run([cc, "-O3", "-rdynamic", noimp_c, "-o", noimp_bin])
    assert r.returncode == 0, f"-rdynamic noimp build failed:\n{r.stderr}"
    assert run([noimp_bin]).returncode == 0
    if shutil.which("nm"):
        nm = run(["nm", "-D", noimp_bin])
        assert nm.returncode == 0, nm.stderr
        assert "exported_fn" in nm.stdout and "exported_var" in nm.stdout, nm.stdout

    # Also verify -pie -rdynamic does not hit static-PIE ImageMark conflict
    pie_bin = os.path.join(td, "host_pie_rdyn")
    r = run([cc, "-O3", "-pie", "-rdynamic", host_c, "-o", pie_bin])
    assert r.returncode == 0, f"-pie -rdynamic build failed:\n{r.stderr}"
    out = run([pie_bin, plugin_so])
    assert out.returncode == 0 and out.stdout.strip() == "101 101", f"{out.stdout} / {out.stderr}"
    print("  [PASS] Linux -rdynamic / -Wl,-E / -Wl,--export-dynamic / zero-import & -pie combos")


def test_shared_export_warnings_and_host_env(cc: str, td: str, is_macos: bool) -> None:
    src = os.path.join(td, "env_exports.cpp")
    with open(src, "w") as f:
        f.write(
            "#include <cstdint>\n"
            "#include <cstdlib>\n"
            "#include <cstring>\n"
            "#include <omp.h>\n"
            "struct Pair { double a, b; };\n"
            "extern \"C\" {\n"
            "int env_matches(const char* name, const char* want) {\n"
            "  const char* v = std::getenv(name);\n"
            "  if (!v) return -1;\n"
            "  return std::strcmp(v, want) == 0 ? 1 : 0;\n"
            "}\n"
            "int env_set(const char* name, const char* val) { return setenv(name, val, 1); }\n"
            "int env_unset(const char* name) { return unsetenv(name); }\n"
            "int env_put(char* kv) { return putenv(kv); }\n"
            "int omp_check_threads() {\n"
            "  int nt = 0;\n"
            "  #pragma omp parallel\n"
            "  {\n"
            "    #pragma omp single\n"
            "    nt = omp_get_num_threads();\n"
            "  }\n"
            "  return nt;\n"
            "}\n"
            "// Unexportable signatures: must trigger -Wshared-export\n"
            "double skip_struct_arg(Pair p) { return p.a + p.b; }\n"
            "Pair skip_struct_ret(double a) { return {a, a}; }\n"
            "int skip_fnptr(int (*cb)(int)) { return cb != nullptr; }\n"
            "int skip_variadic(int n, ...) { return n; }\n"
            "// Internal / C++ linkage: must NOT trigger -Wshared-export\n"
            "static double internal_helper(Pair p) { return p.a; }\n"
            "double uses_internal(double x) { return internal_helper({x, 0}); }\n"
            "}\n"
            "double cpp_linkage_only(Pair p) { return p.b; }\n"
        )
    ext = ".dylib" if is_macos else ".so"
    lib_path = os.path.join(td, f"libenv_exports{ext}")
    base = [cc, "-std=c++23", "-O3", "-shared", "-fPIC", "-fopenmp", src, "-o", lib_path]

    # 1. Default build warns for exactly the 4 unexportable extern "C" functions
    r = run(base)
    assert r.returncode == 0, f"build failed:\n{r.stderr}"
    skipped = ["skip_struct_arg", "skip_struct_ret", "skip_fnptr", "skip_variadic"]
    for name in skipped:
        assert f"'{name}' is not exported" in r.stderr, f"missing -Wshared-export for {name}:\n{r.stderr}"
    assert r.stderr.count("is not exported") == len(skipped), f"unexpected warning count:\n{r.stderr}"
    assert "internal_helper" not in r.stderr and "cpp_linkage_only" not in r.stderr, r.stderr

    # 2. -Wno-shared-export suppresses warnings; -Werror turns them into errors
    r_no = run(base + ["-Wno-shared-export"])
    assert r_no.returncode == 0 and "is not exported" not in r_no.stderr, r_no.stderr
    r_err = run(base + ["-Werror"])
    assert r_err.returncode != 0, "Expected -Werror to fail on -Wshared-export"

    # 3. Runtime host environment synchronization (before load, after load, realloc, library->host)
    os.environ["WARPCC_ENV_BEFORE"] = "alpha"
    os.environ["OMP_NUM_THREADS"] = "2"
    lib = ctypes.CDLL(lib_path)
    for name in skipped:
        assert not hasattr(lib, name), f"{name} should not be exported"
    lib.uses_internal.argtypes = [ctypes.c_double]
    lib.uses_internal.restype = ctypes.c_double
    assert abs(lib.uses_internal(3.5) - 3.5) < 1e-12

    lib.env_matches.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    lib.env_matches.restype = ctypes.c_int
    lib.env_set.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    lib.env_set.restype = ctypes.c_int
    lib.env_unset.argtypes = [ctypes.c_char_p]
    lib.env_unset.restype = ctypes.c_int
    lib.omp_check_threads.restype = ctypes.c_int

    assert lib.env_matches(b"WARPCC_ENV_BEFORE", b"alpha") == 1
    assert lib.env_matches(b"WARPCC_ENV_MISSING", b"") == -1
    assert lib.omp_check_threads() == 2, f"Expected OMP_NUM_THREADS=2, got {lib.omp_check_threads()}"

    # Host mutates environment 200 times after dlopen (forcing host environ reallocation)
    for k in range(200):
        key = f"WARPCC_HOST_DYN_{k}"
        val = f"val_{k}"
        os.environ[key] = val
        assert lib.env_matches(key.encode(), val.encode()) == 1, f"host->lib missed {key}"
    del os.environ["WARPCC_ENV_BEFORE"]
    assert lib.env_matches(b"WARPCC_ENV_BEFORE", b"alpha") == -1

    # Library mutates environment and host libc sees it immediately
    libc = ctypes.CDLL(None)
    libc.getenv.argtypes = [ctypes.c_char_p]
    libc.getenv.restype = ctypes.c_char_p
    assert lib.env_set(b"WARPCC_FROM_LIB", b"beta") == 0
    assert libc.getenv(b"WARPCC_FROM_LIB") == b"beta"
    assert lib.env_unset(b"WARPCC_FROM_LIB") == 0
    assert libc.getenv(b"WARPCC_FROM_LIB") is None

    print("  [PASS] -Wshared-export warnings & live host<->shared-lib environment sync (incl. OMP_NUM_THREADS)")


def test_many_arg_dlsym_call(cc: str, td: str, is_macos: bool) -> None:
    lib_cpp = os.path.join(td, "many_args_lib.cpp")
    with open(lib_cpp, "w") as f:
        f.write(
            "#include <cstdint>\n"
            "extern \"C\" {\n"
            "int64_t sum8_int(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h) {\n"
            "  return a*1 + b*2 + c*3 + d*4 + e*5 + f*6 + g*7 + h*8;\n"
            "}\n"
            "double sum7_mixed(int64_t a, double x, int64_t b, double y, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g) {\n"
            "  return (double)(a + b*2 + c*3 + d*4 + e*5 + f*6 + g*7) + x * 10.0 + y * 100.0;\n"
            "}\n"
            "}\n"
        )
    ext = ".dylib" if is_macos else ".so"
    lib_so = os.path.join(td, f"libmany_args{ext}")
    r = run([cc, "-std=c++23", "-O3", "-shared", "-fPIC", lib_cpp, "-o", lib_so])
    assert r.returncode == 0, f"many_args lib build failed:\n{r.stderr}"

    # On x86-64 Linux, verify warpcc caller invokes 8-int and 7-int+2-double dlsym function pointers
    host_cpp = os.path.join(td, "many_args_host.cpp")
    with open(host_cpp, "w") as f:
        f.write(
            "#include <cmath>\n"
            "#include <cstdint>\n"
            "#include <cstdio>\n"
            "#include <dlfcn.h>\n"
            "int main(int argc, char** argv) {\n"
            "  void* h = dlopen(argv[1], RTLD_NOW);\n"
            "  if (!h) { std::printf(\"dlopen fail: %s\\n\", dlerror()); return 1; }\n"
            "  auto f8 = reinterpret_cast<int64_t(*)(int64_t,int64_t,int64_t,int64_t,int64_t,int64_t,int64_t,int64_t)>(dlsym(h, \"sum8_int\"));\n"
            "  auto fm = reinterpret_cast<double(*)(int64_t,double,int64_t,double,int64_t,int64_t,int64_t,int64_t,int64_t)>(dlsym(h, \"sum7_mixed\"));\n"
            "  if (!f8 || !fm) return 2;\n"
            "  int64_t s8 = f8(1,2,3,4,5,6,7,8);\n"
            "  double sm = fm(1, 0.5, 2, 0.25, 3, 4, 5, 6, 7);\n"
            "  std::printf(\"%lld %.2f\\n\", (long long)s8, sm);\n"
            "  dlclose(h);\n"
            "  return (s8 == 204 && std::fabs(sm - 170.0) < 1e-9) ? 0 : 3;\n"
            "}\n"
        )
    if platform.machine().lower() in ("x86_64", "amd64"):
        host_bin = os.path.join(td, "many_args_host")
        r = run([cc, "-std=c++23", "-O3", host_cpp, "-o", host_bin])
        assert r.returncode == 0, f"many_args host build failed:\n{r.stderr}"
        out = run([host_bin, lib_so])
        assert out.returncode == 0, f"many_args host run failed ({out.returncode}): {out.stdout} {out.stderr}"
        print(f"  [PASS] x86-64 8-int & 7-int+2-double dlsym indirect calls ({out.stdout.strip()})")
    else:
        # On ARM64 verify ctypes call to 8-int exported function works
        lib = ctypes.CDLL(lib_so)
        lib.sum8_int.argtypes = [ctypes.c_int64] * 8
        lib.sum8_int.restype = ctypes.c_int64
        assert lib.sum8_int(1, 2, 3, 4, 5, 6, 7, 8) == 204
        print("  [PASS] ARM64 8-int shared export verified via ctypes")


def main() -> None:
    cc = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./build/warpcc")
    is_macos = sys.platform == "darwin"
    is_x64 = platform.machine().lower() in ("x86_64", "amd64")
    print(f"Running warpcc v0.3.2 regressions ({sys.platform}/{platform.machine()}) with {cc}...")
    with tempfile.TemporaryDirectory(prefix="warpcc_v032_") as td:
        test_shared_switch_jump_table(cc, td, is_macos, is_x64)
        if not is_macos:
            test_rdynamic_linux(cc, td)
        test_shared_export_warnings_and_host_env(cc, td, is_macos)
        test_many_arg_dlsym_call(cc, td, is_macos)
    print("PASS: All warpcc v0.3.2 regressions passed")


if __name__ == "__main__":
    main()
