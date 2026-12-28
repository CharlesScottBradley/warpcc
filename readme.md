# warpcc

`warpcc` is an independent MIT-licensed fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.5.0`) that keeps FTLC's native C23/C++23 frontend, optimizer, and backends intact while adding four orthogonal subsystems:

- **`libwarpcc` (zero-disk C++23 JIT library):** Streams compact relocatable `WJIT0001` machine-code blobs over pipes from a pre-warmed `--jit-server` zygote directly into sanctioned W^X memory (`MAP_JIT` on Apple Silicon macOS, `mmap`/`mprotect` on Linux) behind a pure C ABI ([include/warpcc_jit.h](include/warpcc_jit.h)). On Apple Silicon M5 Max, cold C++23 compile, load, and call completes in `1.44 ms` median (`2.58 ms` for a 50k-row analytical aggregation kernel) with `10.6 us` cached blob reload and zero disk writes.
- **Pure-PIC shared libraries and dynamic linking:** `-shared` / `-dynamiclib` Mach-O `.dylib` and ELF `.so` emission, real `dlopen`/`dlsym`/`dladdr`, and direct `-lfoo` / `-framework` linking without an external linker.
- **Native OpenMP 4.5 (`-fopenmp`):** Token-stream C++23 rewriter with lock-free hardware `#pragma omp atomic` and an embedded futex/ulock thread pool.
- **10 built-in compile-time plugins (`-DFTLC_PLUGINS`):** All 8 upstream FTLC `0.5.0` MIT plugins (`csv`, `json`, `layout`, `re`, `si`, `soa`, `sql`, `toml`) plus WarpDB's `[[warpdb::udf]]` compile-time capability gate and `warpdb_schema` validator.

## Build and Test

```sh
make              # auto-bootstraps FTLC 0.5.0 if needed and builds build/warpcc
make libjit       # builds build/libwarpcc.{dylib,so} and build/libwarpcc.a
make all          # builds a64-macos, a64-linux, x64-linux, and libjit with 0 warnings
make test-libjit  # runs the 32-check C++ JIT suite and Python ctypes C-ABI check
make test-macos   # runs the 54-check macOS compiler and runtime suite
make test-linux   # runs the 50-check Linux compiler and runtime suite
```

## Documentation

- [WARPCC.md](WARPCC.md): Architecture of all `warpcc` subsystems and upstream `0.5.0` alignment.
- [LIBWARPCC_VERDICT.md](LIBWARPCC_VERDICT.md): `libwarpcc` v0.1 implementation report, kill-gate measurements, sanitizer sweeps, and limits across Apple Silicon macOS, ARM64 Linux, and x86-64 Linux.
- [docs/start-here.md](docs/start-here.md) and [docs/plugins.md](docs/plugins.md): Upstream FTLC language, compiler, and plugin documentation.

## License and Attribution

`warpcc` is an independent modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT, runtime exception, and Apache 2.0 with LLVM exceptions notices in [LICENSE](LICENSE) are preserved intact; new `warpcc` and `libwarpcc` subsystems are released under the MIT License (`Copyright (c) 2026 Charles Scott Bradley`).
