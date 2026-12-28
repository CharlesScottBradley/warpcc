# warpcc

`warpcc` is an independent MIT-licensed fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.5.0`) that keeps FTLC's native C23/C++23 frontend, optimizer, and backends intact while adding four orthogonal subsystems:

- **`libwarpcc` v0.2 (zero-disk C++23 JIT library):** Streams compact relocatable `WJIT0002` machine-code blobs over pipes from a multi-worker pre-warmed `--jit-server` zygote pool directly into sanctioned W^X memory (`MAP_JIT` on Apple Silicon macOS, `mmap`/`mprotect` on Linux) behind a pure C ABI ([include/warpcc_jit.h](include/warpcc_jit.h)). Includes a process-wide multiplexed TLS registry (one `pthread_key_t` across unlimited modules and threads), host libc allocator and Linux host-pthread bridging, closed-world host symbol enforcement (`allow_default_dlsym = 0` by default), and module teardown destructors. On Apple Silicon M5 Max, cold compile, load, and call completes in `3.24 ms` median across 100 cycles (`4.27 ms` for a 50k-row aggregation kernel, `6.4 us` cached blob reload, `42.5x` faster than subprocess compilation).
- **Pure-PIC shared libraries and dynamic linking:** `-shared` / `-dynamiclib` Mach-O `.dylib` (including `FAT_MAGIC_64` and `> 4 KiB` header tables) and ELF `.so` emission, real `dlopen`/`dlsym`/`dladdr`, and direct `-lfoo` / `-framework` linking without an external linker.
- **Native OpenMP 4.5 (`-fopenmp`):** Token-stream C++23 rewriter with lock-free hardware `#pragma omp atomic`, strict canonical loop checks, exception-safe regions, and an embedded futex/ulock thread pool with clean `dlclose` teardown.
- **10 built-in compile-time plugins (`-DFTLC_PLUGINS`):** All 8 upstream FTLC `0.5.0` MIT plugins (`csv`, `json`, `layout`, `re`, `si`, `soa`, `sql`, `toml`) plus WarpDB's `[[warpdb::udf]]` / `[[warpdb::arena]]` compile-time capability gate (AST + IR verifier, `45/45` adversarial vectors blocked) and `warpdb_schema` validator.

## Build and Test

```sh
make              # auto-bootstraps FTLC 0.5.0 if needed and builds build/warpcc
make libjit       # builds build/libwarpcc.{dylib,so} and build/libwarpcc.a
make all          # builds a64-macos, a64-linux, x64-linux, and libjit with 0 warnings
make test-libjit  # runs the 48-check C++ JIT suite and Python ctypes C-ABI check
make test-macos   # runs the 56-check macOS compiler and runtime suite
make test-linux   # runs the 50-check Linux compiler and runtime suite
```

## Documentation

- [WARPCC.md](WARPCC.md): Architecture of all `warpcc` subsystems and upstream `0.5.0` alignment.
- [LIBWARPCC_VERDICT.md](LIBWARPCC_VERDICT.md): `libwarpcc` v0.1 implementation report, kill-gate measurements, sanitizer sweeps, and limits across Apple Silicon macOS, ARM64 Linux, and x86-64 Linux.
- [docs/start-here.md](docs/start-here.md) and [docs/plugins.md](docs/plugins.md): Upstream FTLC language, compiler, and plugin documentation.

## License and Attribution

`warpcc` is an independent modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT, runtime exception, and Apache 2.0 with LLVM exceptions notices in [LICENSE](LICENSE) are preserved intact; new `warpcc` and `libwarpcc` subsystems are released under the MIT License (`Copyright (c) 2026 Charles Scott Bradley`).
