# Changelog

All notable `warpcc` and `libwarpcc` changes beyond upstream `rysana-os/ftlc` are documented here.

## [0.3.1] - 2026-12-29

### Fixed
- `libwarpcc` x86_64 `WJIT_RELOC_X64_REL32` loader validation and patching (`src/jit/warpcc_jit.cpp`): allow negative trailing-immediate addends (`eff` in `[-8, lim]` with verified `r.at + 4 + (-eff) <= code_size`) when RIP-relative instructions with trailing immediates reference offset `0` of `.rodata`/`.data`, and compute the Phase 4 PC-relative displacement in `__int128` directly from the segment symbol address without unsigned wraparound.

### Added
- Additive C ABI version query `uint32_t warpcc_jit_abi_version(void)` (`WARPCC_JIT_ABI_VERSION = 1`) in `include/warpcc_jit.h` and `src/jit/warpcc_jit.cpp`, preserving binary layout compatibility with `WarpccJitOpts`.
- Unit and synthetic-blob regression tests for `warpcc_jit_abi_version()` and `WJIT_RELOC_X64_REL32` negative-tail relocations in `tests_warpcc/test_libwarpcc_jit.cpp` and `tests_warpcc/test_libwarpcc_ctypes.py`.

## [0.3.0] - 2026-12-29

### Added
- Merged upstream `rysana-os/ftlc 0.5.5` (`04df8fc`), bringing `[[clang::musttail]]` / `[[gnu::musttail]]` tail-call lowering with `-Wmusttail` diagnostics, tighter `mem2reg` narrowing, unaligned-safe SIMD intrinsics, and expanded Linux library coverage.
- Pre-fork `libimage` base snapshot (`preload_library_image_base` / `use_preloaded_library_image` in `src/front/libimage.{h,cpp}`) that loads the `kind == 0` runtime image and symbol table once before `fork()` in `--jit-server`, reusing it via zero-copy CoW for zero-header compiles and appending only requested `kind == 1` segments on `#include` deltas.
- 1-deep standby pre-forked child pool in `src/os/jit_server.h` with a completion exit-code trailer so `fork()` and child VM teardown stay off the compile critical path while preserving all security allowlists, timeouts, blob caps, and clean process reaping.
- Pure C23 WJIT mode (`WARPCC_LANG_C23 = 1` trailing field in `WarpccJitOpts`, `--jit-lang=c` zygote mode).
- Demand-driven WJIT runtime roots (`__ftl_wjit_tls_get`, `__ftl_wjit_init_env`, `__ftl_wjit_fini`, `rt_exit` omitted from leaf WJIT modules unless actually referenced), cutting minimal WJIT blob sizes from 2.4 KB to 766 B.
- 6 new `libwarpcc` tests covering `WARPCC_LANG_C23`, standby syntax-error recovery, zero-header GNU vector NEON/SSE lowering, preloaded C++23 header deltas, and 200k-deep `[[clang::musttail]]` tail recursion (`54/54` passing on macOS and ARM64 Linux).

### Performance
- Apple Silicon M5 Max: zero-header C23 `-O3` cold WJIT compile `1.16 ms` median (`0.96 ms` at `-O0`), C++23 `-O3` `1.31 ms` median, 100-cycle full compile/load/call `1.41 ms` median (`69.8x` faster than subprocess), cached reload `4.3 us`.
- ARM64 Linux (20 cores): zero-header C23 `-O3` cold WJIT compile `2.33 ms` median (`2.06 ms` at `-O0`), C++23 `-O3` `2.67 ms` median.

## [0.2.0] - 2026-12-28

### Added
- `WJIT0002` relocatable blob format, process-wide multiplexed TLS registry, host libc/pthread WJIT bridging, closed-world host symbol enforcement, `[[warpdb::arena]]` IR capability verifier, and Wave 4 dynamic linking, OpenMP, and `wsql` hardening on top of FTLC `0.5.0`.
