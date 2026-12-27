#!/usr/bin/env python3
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
# Runs the 11-kernel ARM64 NEON + ccmp shootout across warpcc, stock ftlc, and system C++ compiler.

import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import time


def time_compile(cmd: list[str]) -> float:
    t0 = time.perf_counter()
    subprocess.check_call(cmd)
    return (time.perf_counter() - t0) * 1000.0


def run_bench(bin_path: str) -> dict[str, dict]:
    out = subprocess.check_output([bin_path], text=True)
    res = {}
    for line in out.splitlines():
        if not line.startswith("KERNEL\t"):
            continue
        _, name, elems, ms, chk = line.split("\t")
        res[name] = {
            "elements": int(elems),
            "median_ms": round(float(ms), 4),
            "checksum": chk,
        }
    return res


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: run_neon_shootout.py <warpcc_bin> <out_json>")
        return 2

    warpcc_bin = os.path.abspath(sys.argv[1])
    out_json = os.path.abspath(sys.argv[2])
    bench_src = os.path.abspath(os.path.join(os.path.dirname(__file__), "bench_a64_neon.cpp"))
    ftlc_bin = os.path.expanduser("~/.ftlc/bin/ftlc")
    is_macos = platform.system() == "Darwin"
    sys_cc = "clang++" if is_macos else "g++"

    compilers: list[tuple[str, list[str]]] = [
        ("warpcc", [warpcc_bin, "-std=c++23", "-O3"]),
    ]
    if not is_macos:
        compilers.append(("warpcc_native", [warpcc_bin, "-std=c++23", "-O3", "-march=native"]))
    else:
        compilers.append(("warpcc_v81", [warpcc_bin, "-std=c++23", "-O3", "-mno-dotprod"]))

    if os.path.exists(ftlc_bin):
        compilers.append(("ftlc_0_4_24", [ftlc_bin, "-std=c++23", "-O3"]))

    if shutil.which(sys_cc):
        if is_macos:
            compilers.append(("clang_O3", [sys_cc, "-std=c++23", "-O3"]))
        else:
            compilers.append(("gcc_O3", [sys_cc, "-std=c++23", "-O3"]))
            compilers.append(("gcc_O3_native", [sys_cc, "-std=c++23", "-O3", "-march=native"]))

    results: dict[str, dict] = {}
    compile_ms: dict[str, float] = {}
    with tempfile.TemporaryDirectory(prefix="warpcc_neon_bench_") as tmp:
        for label, base_cmd in compilers:
            out_bin = os.path.join(tmp, f"bench_{label}")
            # Warmup compile + timed compile (median of 3)
            c_times = []
            for _ in range(3):
                c_times.append(time_compile(base_cmd + [bench_src, "-o", out_bin]))
            c_times.sort()
            compile_ms[label] = round(c_times[1], 2)
            results[label] = run_bench(out_bin)

    # Verify checksum parity across all compilers (exact on integer/search/q12/fma; tolerate 0 ULP on exact dyadic FP)
    ref_label = "warpcc"
    kernels = list(results[ref_label].keys())
    parity_ok = True
    for k in kernels:
        ref_chk = results[ref_label][k]["checksum"]
        for label in results:
            got_chk = results[label][k]["checksum"]
            if got_chk != ref_chk:
                print(f"CHECKSUM MISMATCH kernel={k} {label}={got_chk} vs {ref_label}={ref_chk}")
                parity_ok = False
    if not parity_ok:
        return 1

    primary_w = "warpcc" if is_macos else "warpcc_native"
    ref_sys = "clang_O3" if is_macos else "gcc_O3_native"
    summary_rows = {}
    print(f"\n=== ARM64 NEON + ccmp Shootout ({platform.system()} {platform.machine()}) ===")
    print(f"Compile ms: " + ", ".join(f"{k}={v:.1f}ms" for k, v in compile_ms.items()))
    hdr = f"{'kernel':20s} " + " ".join(f"{k:>13s}" for k in results)
    print(hdr)
    for k in kernels:
        row_str = f"{k:20s} " + " ".join(f"{results[c][k]['median_ms']:11.3f}ms" for c in results)
        w_ms = results[primary_w][k]["median_ms"]
        f_ms = results["ftlc_0_4_24"][k]["median_ms"] if "ftlc_0_4_24" in results else None
        s_ms = results[ref_sys][k]["median_ms"] if ref_sys in results else None
        vs_ftlc = round(f_ms / w_ms, 2) if (f_ms and w_ms > 0) else None
        vs_sys = round(s_ms / w_ms, 2) if (s_ms and w_ms > 0) else None
        row_str += f"   vs_ftlc={vs_ftlc}x  vs_sys={vs_sys}x"
        print(row_str)
        summary_rows[k] = {
            "elements": results[ref_label][k]["elements"],
            "checksum": results[ref_label][k]["checksum"],
            "median_ms": {c: results[c][k]["median_ms"] for c in results},
            "speedup_vs_ftlc": vs_ftlc,
            "speedup_vs_sys": vs_sys,
        }

    payload = {
        "platform": "macos_arm64" if is_macos else "linux_arm64",
        "arch": platform.machine(),
        "cpu_count": os.cpu_count(),
        "primary_warpcc": primary_w,
        "reference_sys_cc": ref_sys,
        "checksum_parity": "100%_bit_exact",
        "compile_median_ms": compile_ms,
        "kernels": summary_rows,
    }
    os.makedirs(os.path.dirname(out_json), exist_ok=True)
    with open(out_json, "w") as f:
        json.dump(payload, f, indent=2)
    print(f"\nWrote locked NEON shootout JSON to {out_json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
