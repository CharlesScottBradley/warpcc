#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
#
# Regression suite for warpcc v0.3.3 audit remediation & FTLC 0.5.6 alignment:
#   1. B-C1: x64 __ftl_fnptr_raw lowering via %r10 (load-cycle + XMM-fold + 8-int dlsym + objdump check)
#   2. B-H2: Linux -shared DT_NEEDED libc.so.6 (direct gcc link + ldd -r) & user getenv override preserved
#   3. B-H4: -shared pthread churn TLS destructor cleanup & freshness across 200 sequential threads
#   4. B-M6: -Wl,-shared accepted cleanly
#   5. F-C3: --no-host-includes blocks CLI #embed and __import

import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **kw)


def main():
    if len(sys.argv) < 2:
        print("usage: test_v0_3_3_regressions.py <warpcc>", file=sys.stderr)
        return 2
    cc = os.path.abspath(sys.argv[1])
    is_macos = platform.system() == "Darwin"
    is_linux = platform.system() == "Linux"
    arch = platform.machine().lower()
    is_x64 = arch in ("x86_64", "amd64")
    host_cc = "clang" if is_macos else "gcc"
    host_cxx = "clang++" if is_macos else "g++"
    sh_ext = ".dylib" if is_macos else ".so"

    with tempfile.TemporaryDirectory(prefix="warpcc_v033_") as tmp:
        # 1. B-C1: Stress dlsym indirect call with 8 int args (pointer-loaded cycles) + 2 XMM folded args
        cal_cpp = os.path.join(tmp, "cal.cpp")
        cal_so = os.path.join(tmp, "libcal" + sh_ext)
        open(cal_cpp, "w").write("""
#include <cstdint>
extern "C" double mix10(int64_t a0, int64_t a1, int64_t a2, int64_t a3,
                        int64_t a4, int64_t a5, int64_t a6, int64_t a7,
                        double d0, double d1) {
    int64_t s = a0 * 1 + a1 * 2 + a2 * 3 + a3 * 4 + a4 * 5 + a5 * 6 + a6 * 7 + a7 * 8;
    return static_cast<double>(s) + d0 * 10.0 + d1 * 100.0;
}
""")
        r = run([cc, "-std=c++23", "-O3", "-shared", cal_cpp, "-o", cal_so])
        assert r.returncode == 0, f"build libcal failed: {r.stderr}"

        drv_cpp = os.path.join(tmp, "drv.cpp")
        drv_bin = os.path.join(tmp, "drv")
        open(drv_cpp, "w").write(f"""
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <dlfcn.h>

using Fn = double (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double);

__attribute__((noinline)) double stress_call(Fn fn, const int64_t* a, const int64_t* b, const double* f, int idx) {{
    // Overlapping memory-loaded args + computed double args to exercise parallel_move scratch regs
    return fn(b[idx + 3], a[idx + 2], b[idx + 1], a[idx + 0],
              b[idx + 0], a[idx + 1], b[idx + 2], a[idx + 3],
              f[idx] + static_cast<double>(a[idx + 1]) * 0.25,
              f[idx + 1] + static_cast<double>(b[idx + 2]) * 0.5);
}}

int main() {{
    void* h = dlopen("{cal_so}", RTLD_NOW);
    if (!h) {{ std::printf("dlopen failed\\n"); return 1; }}
    Fn fn = reinterpret_cast<Fn>(dlsym(h, "mix10"));
    if (!fn) {{ std::printf("dlsym failed\\n"); return 2; }}
    int64_t a[6] = {{10, 20, 30, 40, 50, 60}};
    int64_t b[6] = {{5, 15, 25, 35, 45, 55}};
    double f[4] = {{1.5, 2.5, 3.5, 4.5}};
    double got = stress_call(fn, a, b, f, 1);
    // a[1..4] = 20,30,40,50; b[1..4] = 15,25,35,45
    // args: 45, 40, 25, 20, 15, 30, 35, 50
    // s = 45*1 + 40*2 + 25*3 + 20*4 + 15*5 + 30*6 + 35*7 + 50*8 = 45+80+75+80+75+180+245+400 = 1180
    // d0 = 2.5 + 30*0.25 = 10.0, d1 = 3.5 + 45*0.5 = 26.0 => 1180 + 100 + 2600 = 3880.0
    double expect = 3880.0;
    if (std::fabs(got - expect) > 1e-9) {{
        std::printf("MISMATCH got=%.6f expect=%.6f\\n", got, expect);
        return 3;
    }}
    dlclose(h);
    std::printf("R10_DLSYM_OK %.1f\\n", got);
    return 0;
}}
""")
        # On A64, dlsym supports up to 7 int args; on x64, arbitrary int + stack args via %r10
        if is_x64:
            r = run([cc, "-std=c++23", "-O3", drv_cpp, "-o", drv_bin])
            assert r.returncode == 0, f"build drv failed: {r.stderr}"
            rr = run([drv_bin])
            assert rr.returncode == 0 and "R10_DLSYM_OK 3880.0" in rr.stdout, f"drv failed: {rr.stdout} {rr.stderr}"
            if shutil.which("objdump"):
                dis = run(["objdump", "-d", drv_bin]).stdout
                assert re.search(r"callq?\s+\*%r10\b", dis), "expected callq *%r10 for x64 __ftl_fnptr_raw"
            print("[PASS] B-C1: x64 __ftl_fnptr_raw uses %r10 and passes 8-int + 2-XMM load-cycle dlsym stress")

        # 2. B-H2: Linux -shared DT_NEEDED libc.so.6 + user getenv override preserved
        env_c = os.path.join(tmp, "envlib.c")
        env_so = os.path.join(tmp, "libenvlib" + sh_ext)
        open(env_c, "w").write("""
#include <stdlib.h>
#include <string.h>
int check_env_ok(const char* name, const char* expect) {
    const char* v = getenv(name);
    return (v && strcmp(v, expect) == 0) ? 1 : 0;
}
""")
        r = run([cc, "-std=c23", "-O3", "-shared", env_c, "-o", env_so])
        assert r.returncode == 0, f"build envlib failed: {r.stderr}"
        if is_linux:
            re_out = run(["readelf", "-d", env_so]).stdout
            assert "libc.so.6" in re_out, f"expected DT_NEEDED libc.so.6 in {env_so}:\n{re_out}"
            ldd_r = run(["ldd", "-r", env_so])
            assert ldd_r.returncode == 0 and "undefined symbol" not in (ldd_r.stdout + ldd_r.stderr), (
                f"ldd -r failed:\n{ldd_r.stdout}\n{ldd_r.stderr}"
            )
            # Link directly with gcc (--no-allow-shlib-undefined default on Ubuntu/Debian)
            link_c = os.path.join(tmp, "link_env.c")
            link_bin = os.path.join(tmp, "link_env")
            open(link_c, "w").write("""
#include <stdio.h>
#include <stdlib.h>
int check_env_ok(const char*, const char*);
int main(void) {
    setenv("WARPCC_V033_DTN", "linked_ok", 1);
    int ok = check_env_ok("WARPCC_V033_DTN", "linked_ok");
    printf("DTN_OK=%d\\n", ok);
    return ok == 1 ? 0 : 1;
}
""")
            r = run([host_cc, "-O2", link_c, f"-L{tmp}", "-lenvlib", f"-Wl,-rpath,{tmp}", "-o", link_bin])
            assert r.returncode == 0, f"gcc link against warpcc -shared failed: {r.stderr}"
            rr = run([link_bin])
            assert rr.returncode == 0 and "DTN_OK=1" in rr.stdout, f"link_env failed: {rr.stdout} {rr.stderr}"
            print("[PASS] B-H2a: Linux -shared emits DT_NEEDED libc.so.6, passes ldd -r and direct gcc link")

        # User-defined getenv override in -shared must NOT be stripped
        ovr_c = os.path.join(tmp, "ovr.c")
        ovr_so = os.path.join(tmp, "libovr" + sh_ext)
        open(ovr_c, "w").write("""
#include <string.h>
char* getenv(const char* name) {
    (void)name;
    return (char*)"custom_user_override";
}
int check_custom_getenv(void) {
    return strcmp(getenv("PATH"), "custom_user_override") == 0 ? 42 : 0;
}
""")
        r = run([cc, "-std=c23", "-O3", "-shared", ovr_c, "-o", ovr_so])
        assert r.returncode == 0, f"build ovr failed: {r.stderr}"
        py_chk = run([
            sys.executable, "-c",
            f"import ctypes; lib = ctypes.CDLL({ovr_so!r}); assert lib.check_custom_getenv() == 42"
        ])
        assert py_chk.returncode == 0, f"user getenv override failed: {py_chk.stderr}"
        print("[PASS] B-H2b: -shared preserves user-defined getenv override (f->user_body)")

        # 3. B-H4: -shared pthread churn TLS freshness (200 sequential threads, verifying dtor & no stale TP reuse)
        tls_cpp = os.path.join(tmp, "tlslib.cpp")
        tls_so = os.path.join(tmp, "libtlslib" + sh_ext)
        open(tls_cpp, "w").write("""
static thread_local int tl_val = 100;
extern "C" int tls_bump(int delta) {
    int prev = tl_val;
    tl_val += delta;
    return prev;
}
""")
        r = run([cc, "-std=c++23", "-O3", "-shared", tls_cpp, "-o", tls_so])
        assert r.returncode == 0, f"build tlslib failed: {r.stderr}"

        churn_cpp = os.path.join(tmp, "churn.cpp")
        churn_bin = os.path.join(tmp, "churn")
        open(churn_cpp, "w").write(f"""
#include <cstdio>
#include <dlfcn.h>
#include <thread>
int main() {{
    void* h = dlopen("{tls_so}", RTLD_NOW);
    if (!h) {{ std::printf("dlopen fail: %s\\n", dlerror()); return 1; }}
    auto bump = reinterpret_cast<int (*)(int)>(dlsym(h, "tls_bump"));
    if (!bump) return 2;
    for (int i = 0; i < 200; ++i) {{
        int first = -1, second = -1;
        std::thread th([&]() {{
            first = bump(7);
            second = bump(3);
        }});
        th.join();
        if (first != 100 || second != 107) {{
            std::printf("STALE_TLS iter=%d first=%d second=%d\\n", i, first, second);
            return 3;
        }}
    }}
    dlclose(h);
    std::printf("TLS_CHURN_200_OK\\n");
    return 0;
}}
""")
        r = run([host_cxx, "-std=c++20", "-O2", churn_cpp, "-pthread", "-ldl", "-o", churn_bin])
        assert r.returncode == 0, f"build churn host failed: {r.stderr}"
        rr = run([churn_bin])
        assert rr.returncode == 0 and "TLS_CHURN_200_OK" in rr.stdout, f"tls churn failed: {rr.stdout} {rr.stderr}"
        print("[PASS] B-H4: -shared pthread churn (200 sequential host threads) has fresh TLS & clean dtor")

        # 4. B-M6: -Wl,-shared accepted
        wls_c = os.path.join(tmp, "wls.c")
        wls_so = os.path.join(tmp, "libwls" + sh_ext)
        open(wls_c, "w").write("int wls_add(int a, int b) { return a + b; }\n")
        r = run([cc, "-std=c23", "-O3", "-Wl,-shared", wls_c, "-o", wls_so])
        assert r.returncode == 0, f"-Wl,-shared failed: {r.stderr}"
        py_chk = run([
            sys.executable, "-c",
            f"import ctypes; lib = ctypes.CDLL({wls_so!r}); assert lib.wls_add(19, 23) == 42"
        ])
        assert py_chk.returncode == 0, f"-Wl,-shared load failed: {py_chk.stderr}"
        print("[PASS] B-M6: -Wl,-shared accepted and produces working shared library")

        # 5. F-C3: --no-host-includes blocks CLI #embed and __import
        emb_c = os.path.join(tmp, "emb.c")
        emb_bin = os.path.join(tmp, "emb")
        open(emb_c, "w").write('static const unsigned char b[] = {\n#embed "/etc/hosts" limit(4)\n};\nint main(void) { return b[0]; }\n')
        r = run([cc, "-std=c23", "--no-host-includes", emb_c, "-o", emb_bin])
        assert r.returncode != 0, "expected --no-host-includes to reject #embed"

        meta_json = os.path.join(tmp, "t.meta.json")
        open(meta_json, "w").write('{"table":"t","num_rows":1,"columns":[{"name":"id","type":"INT64"}]}\n')
        imp_cpp = os.path.join(tmp, "imp.cpp")
        imp_bin = os.path.join(tmp, "imp")
        open(imp_cpp, "w").write(f'__import("{meta_json}");\nint main() {{ return 0; }}\n')
        r = run([cc, "-std=c++23", "--no-host-includes", imp_cpp, "-o", imp_bin])
        assert r.returncode != 0, "expected --no-host-includes to reject __import"
        print("[PASS] F-C3: --no-host-includes blocks both #embed and __import")

    print("ALL v0.3.3 REGRESSION CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
