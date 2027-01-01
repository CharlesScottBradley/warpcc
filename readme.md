# warpcc

`warpcc` is an independent MIT-licensed fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.6.1`) that keeps FTLC's native C23/C++23 frontend, optimizer, and backends intact while adding five orthogonal subsystems:

- **`libwarpcc` v0.3 (zero-disk C23/C++23 JIT library):** Streams compact relocatable `WJIT0002` machine-code blobs over pipes from a multi-worker `--jit-server` zygote pool directly into sanctioned W^X memory (`MAP_JIT` on Apple Silicon macOS, `mmap`/`mprotect` on Linux) behind a pure C ABI ([include/warpcc_jit.h](include/warpcc_jit.h)). Preloads the `kind == 0` runtime `libimage` snapshot once before `fork()`, keeps a 1-deep standby pre-forked child parked for zero critical-path fork latency, supports pure C23 (`WARPCC_LANG_C23`) alongside C++23 (`WARPCC_LANG_CXX23`), and emits WJIT runtime roots (`__ftl_wjit_tls_get`, `__ftl_wjit_init_env`, `__ftl_wjit_fini`) strictly on demand. On Apple Silicon M5 Max, zero-header cold compile finishes in `1.16 ms` median for C23 `-O3` (`0.96 ms` at `-O0`), `1.31 ms` for C++23 `-O3`, `1.41 ms` across 100 full compile/load/call cycles (`69.8x` faster than subprocess compilation), and `4.3 us` on cached blob reload. On ARM64 Linux (20 cores), zero-header cold compile finishes in `2.33 ms` median for C23 `-O3` (`2.06 ms` at `-O0`) and `2.67 ms` for C++23 `-O3`.
- **`libwarpcc_cuda` v0.1 and `warpcc-ptx` (optional Linux zero-disk CUDA PTX zygote):** Separate Linux `a64-linux` and `x64-linux` build (`-DFTLC_CUDA=1`) that keeps CPU `warpcc` and `libwarpcc` untouched while compiling CUDA C++ device kernels in memory to PTX (`sm_70` through `sm_121`, including PTX 9.0 / CUDA 13.0) behind a pure C ABI ([include/warpcc_cuda.h](include/warpcc_cuda.h)) with zero hard CUDA link dependencies.
- **Pure-PIC shared libraries and dynamic linking:** `-shared` / `-dynamiclib` Mach-O `.dylib` (including `FAT_MAGIC_64` and `> 4 KiB` header tables) and ELF `.so` emission with PC-relative jump tables, host environment synchronization (`getenv`/`setenv`/`unsetenv`/`putenv`), `-Wshared-export` diagnostics, `-rdynamic` / `-Wl,--export-dynamic` executable exports, real `dlopen`/`dlsym`/`dladdr`, and direct `-lfoo` / `-framework` linking without an external linker.
- **Native OpenMP 4.5 (`-fopenmp`):** Token-stream C++23 rewriter with lock-free hardware `#pragma omp atomic`, strict canonical loop checks, exception-safe regions, and an embedded futex/ulock thread pool with clean `dlclose` teardown.
- **10 built-in compile-time plugins (`-DFTLC_PLUGINS`):** All 8 upstream FTLC `0.6.1` MIT plugins (`csv`, `json`, `layout`, `re`, `si`, `soa`, `sql`, `toml`) plus WarpDB's `[[warpdb::udf]]` / `[[warpdb::arena]]` compile-time capability gate (AST + IR verifier, `48/48` adversarial vectors blocked) and `warpdb_schema` validator.

## Build and Test

```sh
make              # auto-bootstraps verified FTLC 0.6.1 if needed and builds build/warpcc
make libjit       # builds build/libwarpcc.{dylib,so} and build/libwarpcc.a
make ptx libcuda  # Linux only: builds optional build/warpcc-ptx and build/libwarpcc_cuda.so
make all          # builds a64-macos, a64-linux, x64-linux, and libjit with 0 warnings
make ftl-ts       # optional: builds upstream FTL TS (ts/) into build/ftl-ts using build/warpcc
make sync-ftlc    # downloads and SHA-256-verifies stock FTLC matching src/version.h into ~/.ftlc/bin/ftlc
make install-local # installs warpcc, libwarpcc, and warpcc_jit.h into ~/.ftlc
make install-cuda # Linux only: installs warpcc-ptx, libwarpcc_cuda.so, and warpcc_cuda.h into ~/.ftlc
make test-libjit  # runs the 61-check C++ JIT suite and Python ctypes C-ABI check
make test-libcuda # Linux only: runs the C libwarpcc_cuda PTX zygote test suite
make test-macos   # runs the macOS compiler and runtime suite
make test-linux   # runs the Linux compiler and runtime suite
```

## Documentation

- [WARPCC.md](WARPCC.md): Architecture of all `warpcc` subsystems and upstream `0.6.1` alignment.
- [CHANGELOG.md](CHANGELOG.md): Version history across `v0.1.0` through `v0.5.0`.
- [LIBWARPCC_VERDICT.md](LIBWARPCC_VERDICT.md): `libwarpcc` baseline implementation report, kill-gate measurements, sanitizer sweeps, and limits across Apple Silicon macOS, ARM64 Linux, and x86-64 Linux.
- [docs/start-here.md](docs/start-here.md), [docs/plugins.md](docs/plugins.md), [docs/shared-libraries.md](docs/shared-libraries.md), and [ts/readme.md](ts/readme.md): Upstream FTLC language, compiler, plugin, shared-library, and FTL TS documentation.

## License and Attribution

`warpcc` is an independent modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT, runtime exception, and Apache 2.0 with LLVM exceptions notices in [LICENSE](LICENSE) are preserved intact; new `warpcc` and `libwarpcc` subsystems are released under the MIT License (`Copyright (c) 2026 Charles Scott Bradley`).

---

Built by **[Picasso Studio](https://picassostudio.cc)** ([@picassostudioai](https://x.com/picassostudioai)). Native C++23 and in-process JIT primitives from the Warp family power Picasso Studio — our local accelerator for Claude Code, Codex, Cursor, and OpenCode.
