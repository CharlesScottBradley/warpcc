#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
#
# Regression suite for warpcc v0.3.4 (FTLC 0.5.7 alignment & architecture checks):
#   1. A64 WJIT text_start=0 loop-split alignment + WJIT0002 emission
#   2. Composed 4-slot per-thread + 4-slot cross-thread large-alloc cache stress (malloc.c)
#   3. Linux -shared dynamic symbol hygiene (no exported __libc_single_threaded collision)
#   4. Multi-TU isolation across two .cpp files in one warpcc command (FTLC 0.5.7)
#   5. scripts/sync_ftlc.sh parses src/version.h cleanly

import os
import platform
import struct
import subprocess
import sys
import tempfile


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **kw)


def main():
    if len(sys.argv) < 2:
        print("usage: test_v0_3_4_regressions.py <warpcc>", file=sys.stderr)
        return 2
    cc = os.path.abspath(sys.argv[1])
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    is_macos = platform.system() == "Darwin"
    is_linux = platform.system() == "Linux"
    sh_ext = ".dylib" if is_macos else ".so"

    with tempfile.TemporaryDirectory(prefix="warpcc_v034_") as tmp:
        # 1. WJIT0002 emission for a tight hot loop (exercises text_start(LinkImage) with emit_jit_blob=true)
        loop_c = os.path.join(tmp, "hot_loop.c")
        loop_blob = os.path.join(tmp, "hot_loop.wjit")
        open(loop_c, "w").write("""
#include <stdint.h>
int64_t sum_stride(const int64_t* a, int64_t n) {
    int64_t s = 0;
    for (int64_t i = 0; i < n; ++i) {
        int64_t v = a[i];
        s += (v > 0) ? (v * 3 + 1) : (v - 2);
    }
    return s;
}
""")
        r = run([cc, "-std=c23", "-O3", "--emit-jit-blob", loop_c, "-o", loop_blob])
        assert r.returncode == 0, f"WJIT hot_loop emit failed: {r.stderr}"
        blob = open(loop_blob, "rb").read()
        assert blob[:8] == b"WJIT0002", f"unexpected WJIT magic: {blob[:8]!r}"
        # Verify code_size > 0 and 16-byte/4-byte aligned
        code_size = struct.unpack_from("<I", blob, 16)[0]
        assert code_size > 0 and (code_size % 4 == 0 or platform.machine().lower() in ("x86_64", "amd64")), (
            f"unexpected WJIT code_size: {code_size}"
        )
        print(f"[PASS] v0.3.4-1: WJIT0002 hot loop emitted cleanly (code_size={code_size})")

        # 2. Composed 4-slot per-thread + 4-slot cross-thread large-alloc cache stress (>1 MiB blocks)
        alloc_cpp = os.path.join(tmp, "big_alloc_stress.cpp")
        alloc_bin = os.path.join(tmp, "big_alloc_stress")
        open(alloc_cpp, "w").write("""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

int main() {
    constexpr int kThreads = 6;
    constexpr int kIters = 12;
    const size_t sizes[5] = {
        2 * 1024 * 1024 + 64,
        3 * 1024 * 1024 + 128,
        5 * 1024 * 1024 + 256,
        9 * 1024 * 1024 + 512,
        11 * 1024 * 1024 + 1024,
    };
    std::atomic<int> failures{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t) {
        ts.emplace_back([&, t]() {
            for (int it = 0; it < kIters; ++it) {
                uint8_t* ptrs[5];
                for (int j = 0; j < 5; ++j) {
                    size_t sz = sizes[(j + t + it) % 5];
                    auto* p = static_cast<uint8_t*>(std::malloc(sz));
                    if (!p) { failures.fetch_add(1); return; }
                    uint8_t pat = static_cast<uint8_t>((t * 31 + it * 7 + j * 13 + 1) & 0xFF);
                    p[0] = pat;
                    p[sz / 2] = static_cast<uint8_t>(pat ^ 0x5A);
                    p[sz - 1] = static_cast<uint8_t>(pat ^ 0xA5);
                    ptrs[j] = p;
                }
                for (int j = 0; j < 5; ++j) {
                    size_t sz = sizes[(j + t + it) % 5];
                    uint8_t pat = static_cast<uint8_t>((t * 31 + it * 7 + j * 13 + 1) & 0xFF);
                    uint8_t* p = ptrs[j];
                    if (p[0] != pat || p[sz / 2] != static_cast<uint8_t>(pat ^ 0x5A) ||
                        p[sz - 1] != static_cast<uint8_t>(pat ^ 0xA5)) {
                        failures.fetch_add(1);
                    }
                    std::free(p);
                }
            }
        });
    }
    for (auto& th : ts) th.join();
    if (failures.load() != 0) {
        std::printf("ALLOC_FAIL %d\\n", failures.load());
        return 1;
    }
    std::printf("BIG_ALLOC_4X4_OK\\n");
    return 0;
}
""")
        r = run([cc, "-std=c++23", "-O3", alloc_cpp, "-o", alloc_bin, "-pthread"])
        assert r.returncode == 0, f"build big_alloc_stress failed: {r.stderr}"
        rr = run([alloc_bin])
        assert rr.returncode == 0 and "BIG_ALLOC_4X4_OK" in rr.stdout, f"big_alloc_stress failed: {rr.stdout} {rr.stderr}"
        print("[PASS] v0.3.4-2: 4-slot per-thread + 4-slot shared large-alloc cache stress passed")

        # 3. Linux -shared dynamic symbol hygiene (no leaked __libc_single_threaded)
        if is_linux:
            sh_cpp = os.path.join(tmp, "mt_shared.cpp")
            sh_so = os.path.join(tmp, "libmt_shared" + sh_ext)
            open(sh_cpp, "w").write("""
#include <cstdlib>
#include <thread>
extern "C" int spawn_sum(int x) {
    int out = 0;
    std::thread th([&]() { out = x + (std::getenv("PATH") ? 1 : 0); });
    th.join();
    return out;
}
""")
            r = run([cc, "-std=c++23", "-O3", "-shared", sh_cpp, "-o", sh_so])
            assert r.returncode == 0, f"build libmt_shared failed: {r.stderr}"
            dynsyms = run(["readelf", "-W", "--dyn-syms", sh_so]).stdout
            for line in dynsyms.splitlines():
                if "__libc_single_threaded" in line and "UND" not in line:
                    raise AssertionError(f"leaked __libc_single_threaded into .dynsym: {line}")
            dyn = run(["readelf", "-d", sh_so]).stdout
            assert "libc.so.6" in dyn, f"missing DT_NEEDED libc.so.6: {dyn}"
            print("[PASS] v0.3.4-3: Linux -shared .dynsym does not export __libc_single_threaded")

        # 4. Multi-TU isolation across two .cpp files in one warpcc invocation
        tu1 = os.path.join(tmp, "tu1.cpp")
        tu2 = os.path.join(tmp, "tu2.cpp")
        mt_bin = os.path.join(tmp, "multi_tu")
        open(tu1, "w").write("""
#define LOCAL_VAL 100
namespace { int helper() { return LOCAL_VAL + 7; } }
static int file_state = 10;
int from_tu1() { return helper() + file_state; }
""")
        open(tu2, "w").write("""
#include <cstdio>
#ifdef LOCAL_VAL
#error "macro leaked across translation units"
#endif
namespace { int helper() { return 200 + 5; } }
static int file_state = 20;
int from_tu1();
int main() {
    int a = from_tu1();
    int b = helper() + file_state;
    if (a != 117 || b != 225) {
        std::printf("MISMATCH %d %d\\n", a, b);
        return 1;
    }
    std::printf("MULTI_TU_OK %d %d\\n", a, b);
    return 0;
}
""")
        r = run([cc, "-std=c++23", "-O3", tu1, tu2, "-o", mt_bin])
        assert r.returncode == 0, f"multi-TU build failed: {r.stderr}"
        rr = run([mt_bin])
        assert rr.returncode == 0 and "MULTI_TU_OK 117 225" in rr.stdout, f"multi-TU run failed: {rr.stdout} {rr.stderr}"
        print("[PASS] v0.3.4-4: Multi-TU macro/anon-ns/static isolation passed")

        # 5. scripts/sync_ftlc.sh version derivation check (must match src/version.h)
        import re
        vh = open(os.path.join(repo_root, "src", "version.h")).read()
        m = re.search(r'ftlc_public_version\s*=\s*"([^"]+)"', vh)
        assert m, f"Could not parse ftlc_public_version from src/version.h"
        expected_ver = m.group(1)
        sync_sh = os.path.join(repo_root, "scripts", "sync_ftlc.sh")
        r = run(["bash", sync_sh, "--print-version"])
        assert r.returncode == 0 and r.stdout.strip() == expected_ver, f"sync_ftlc.sh --print-version failed: got {r.stdout.strip()!r}, expected {expected_ver!r} ({r.stderr})"
        print(f"[PASS] v0.3.4-5: scripts/sync_ftlc.sh parses src/version.h ({expected_ver})")

    print("ALL WARPCC v0.3.4 REGRESSIONS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
