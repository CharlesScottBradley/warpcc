# Changelog

All notable `warpcc` and `libwarpcc` changes beyond upstream `rysana-os/ftlc` are documented here.

## [0.3.2] - 2026-12-30

### Fixed
- **x86-64 `-shared` jump tables (`#1`):** Removed the stale `!mod_.shared` guards in `src/arch/x64/codegen.cpp` (`form_switches` and `find_jump_tables`) so x86-64 shared libraries and WJIT modules emit FTLC 0.5.5's zero-relocation PC-relative jump tables (`lea table(%rip)` + relative offset table + indirect `jmp`) instead of falling back to compare/branch trees.
- **Linux `-rdynamic` / `-Wl,-E` / `-Wl,--export-dynamic` (`#2`):** Stopped ignoring `-rdynamic`, added `-Wl,-E` / `-Wl,--export-dynamic` / `-Wl,-export-dynamic` parsing, enabled automatic function and C/C++ `extern "C"` global data export into `.dynsym` for dynamic executables (including executables with zero direct host imports), and guarded `co.pie` when emitting Linux dynamic executables so `-pie -rdynamic` never hits static-PIE relocation conflicts.
- **Shared library host environment synchronization (`#3`):** Forwarded `getenv`, `setenv`, `unsetenv`, and `putenv` in non-WJIT shared libraries (`-shared` / `-dynamiclib`) directly to the host process (`libc` on Linux without emitting an empty `DT_NEEDED`, and `libSystem.B.dylib` on macOS) so runtime host environment updates (including `OMP_NUM_THREADS`) and library environment mutations stay synchronized, while keeping closed-world `libwarpcc` WJIT blobs isolated.
- **x86-64 dynamic ELF `ImageMark::Base` relocation:** Implemented `ImageMark::Base` patching in `src/os/linux/elf_dyn.h`, fixing an internal compiler error on x86-64 `-shared` libraries using shared symbol bases.
- **x86-64 6+ integer-argument `dlsym` function-pointer calls:** Lowered `__ftl_fnptr_raw` calls on non-Windows x86-64 directly in `src/arch/x64/codegen.cpp` (`Op::Call`) using `%rax` plus full SysV register and stack argument lowering, fixing 7- and 8-argument `dlsym` calls (such as `test_hardened_dlopen`'s `sum7`) that previously returned `0` on x86-64 Linux.
- **x86-64 `[[warpdb::udf]]` runtime math FMA feature probe:** Allowlisted FTLC's internal runtime-only `__ftl_fma_check` (`cpuid`/`xgetbv`) probe in `src/ir/udf_verify.h` so sandboxed `[[warpdb::udf]]` functions calling `std::exp`/`std::log`/`std::pow`/`std::fma` compile cleanly on x86-64 without weakening user inline-asm checks.
- **Cross-arch `Makefile` and test suite portability:** Fixed `Makefile` `all` target on ARM64 Linux (`-fsigned-char` host builds) and gated ARM64-specific disassembly checks in `tests_warpcc/run_suite.cpp` to AArch64 hosts.

### Added
- **`-Wshared-export` warning group (`#3`):** Replaced the unsuppressible raw driver message with `Warn::SharedExport` (`-Wshared-export`, default on, suppressible with `-Wno-shared-export`, promoted by `-Werror`) reporting source location and the specific ABI reason each skipped `extern "C"` or C function was not exported from `-shared`.
- Cross-platform regression suite `tests_warpcc/test_v0_3_2_regressions.py` covering 128-case `-shared` jump tables, Linux `-rdynamic` / `-Wl,-E` / `-Wl,--export-dynamic`, `-Wshared-export` behavior, live host/shared-lib environment sync (including `OMP_NUM_THREADS`), and 8-int / mixed-float `dlsym` calls.
- Native 3-platform GitHub Actions CI (`.github/workflows/ci.yml`) and prebuilt release pipeline (`.github/workflows/release.yml`) across Apple Silicon macOS, ARM64 Linux, and x86-64 Linux.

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
