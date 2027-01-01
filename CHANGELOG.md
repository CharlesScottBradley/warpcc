# Changelog

All notable `warpcc` and `libwarpcc` changes beyond upstream `rysana-os/ftlc` are documented here.

## [0.5.0] - 2027-01-01

### Upstream `FTLC 0.6.1` Alignment & Optional CUDA PTX Zygote (`warpcc-ptx` / `libwarpcc_cuda.so`)
- **Merged upstream `rysana-os/ftlc 0.6.1` (`a7bc9d7`, spanning `0.5.11`, `0.6.0`, and `0.6.1`):**
  - Adopts upstream's experimental zero-LLVM CUDA PTX optimizing backend (`src/cuda/`, targeting `sm_70` through `sm_121` including PTX 9.0 / CUDA 13.0), built-in `<ftl/*>` libraries (`crypto`, `tls`, `web`, `compress` gzip/zstd, `json`, `jit`), hardware SHA-256 instructions, faster shortest-double `std::to_chars`/`std::format`, FTL TS `0.25.3`, and the `0.6.1` copy-constructor overload resolution fix.
  - Preserves `warpcc`'s CPU compiler (`build/warpcc`) and `libwarpcc` (`WARPCC_JIT_ABI_VERSION == 1u`) completely separate from `FTLC_CUDA=1`, obeying upstream's guidance to keep CPU-only compilation unaffected by CUDA frontend divergence.
- **Separate Zero-Disk CUDA PTX Compiler & C ABI (`src/os/{jit_blob.h,jit_server.h}`, `src/cuda/driver/device_pass.cpp`, `src/front/include_expand.cpp`, `src/driver/main.cpp`, `include/warpcc_cuda.h`, `src/jit/warpcc_cuda.cpp`, `Makefile`):**
  - Added optional Linux targets `make ptx` (`build/warpcc-ptx`, built natively on both `a64-linux` and `x64-linux` with `-DFTLC_CUDA=1 -include src/cuda/core_includes.h`) and `make libcuda` (`build/libwarpcc_cuda.so` and `build/libwarpcc_cuda.a`, `WARPCC_CUDA_ABI_VERSION == 1u`, zero hard CUDA link dependencies).
  - Extended `Ftl::JitServer::serve_loop` with `ServerMode::PtxCuda` (`warpcc-ptx --ptx-server`), reusing the preloaded CoW standby forked zygote pool to stream CUDA C++ device source over pipes directly into PTX text (`write_ptx` -> `jit_blob_out_fd`, zero disk I/O) with a strict PTX compiler-flag allowlist (`is_allowed_ptx_flag`) and embedded-only CUDA header resolution under `--no-host-includes`.
  - Added `tests_warpcc/test_warpcc_cuda.c` (`make test-libcuda`) verifying multi-SM PTX emission (`sm_80`, `sm_90`, `sm_100`, `sm_121`), syntax error recovery, invalid SM rejection, and 4-thread concurrent compilation across Linux x86-64 and ARM64 CI without requiring a GPU runner.
  - Updated `.github/workflows/release.yml` to publish optional `warpcc-cuda-v0.5.0-linux-{aarch64,x86_64}.tar.gz` archives alongside unchanged CPU archives and `SHA256SUMS.txt`.

## [0.4.0] - 2026-12-31

### Upstream `FTLC 0.5.10` Alignment & `FTL TS` Support
- **Merged upstream `rysana-os/ftlc 0.5.10` (`7233e2ee`, spanning `0.5.8`, `0.5.9`, and `0.5.10`):**
  - Adopts upstream's ARM64 codegen improvements (interprocedural register preservation across calls via bottom-up `callees_first`, PC-relative `A64Adr21` and `A64Literal19` global/literal addressing for executables, 16-byte NEON `strlen`/`strchr`/`memchr`/`strcmp`/`find_any4`/`find_pair`, ARM64 loop-nest unrolling `target_unrolls_nests`, expanded loop and SLP auto-vectorization for floating-point/records/clamps/search loops, flag reuse, cross-iteration carry propagation, and small-local register promotion).
  - Adopts upstream's `_Noreturn` load-hoisting bugfix, AVX2 unsigned range ternary bugfix, improved compile-cache invalidation (`FTLC_CACHE_VERIFY=full`), experimental `-fdlopen` / `__builtin_ftl_callback`, and upstream `ts/` (`FTL TS` 0.25.2, preserving all MIT and Apache-2.0 notices verbatim).
- **Clean Coexistence & Delta Shrinkage (`src/rt/runtime/{dlopen.c,posix_more.c,malloc.c}`, `src/rt/os/linux.c`, `src/arch/{a64,x64}/codegen.cpp`, `src/os/linux/{elf.cpp,elf_dyn.h}`, `src/os/{jit_blob.cpp,macos/macho.cpp}`, `src/driver/main.cpp`, `src/ir/pipeline.cpp`):**
  - Deleted `warpcc`'s duplicate `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` block in `posix_more.c` and composed Linux `dlopen` cleanly in upstream's `src/rt/runtime/dlopen.c` (`__builtin_ftl_glibc_bridge()` routes to upstream `-fdlopen`; default mode routes to `warpcc`'s dynamic ELF `elf_dyn.h`), rejecting incompatible `-fdlopen` + `-shared`/`--emit-jit-blob`/`.so` combinations cleanly in `src/driver/main.cpp`.
  - Unified `#define __FTL_BIG_LOCAL 4` across `malloc.c`, `linux.c`, and upstream's `dlopen.c` (`__ftl_visitor_gone()`) so visitor threads drain all 4 local large-allocation cache slots on exit.
  - Dropped `warpcc`'s superseded 7-arg `__ftl_fnptr_raw` patch in `src/arch/a64/codegen.cpp` now that upstream ships `__ftl_fnptr_raw_wide`, and enabled `target_loads_libraries` / `Parser::loads_libraries()` for Linux `dlopen`, `-shared`, and `--emit-jit-blob` so 6-to-15-int-arg foreign host callbacks route cleanly through `__ftl_fnptr_raw_wide`.
  - Preserved `warpcc v0.3.5`'s ARM64 LSE `-march=native` fix, `WJIT_FLAG_A64_LSE` validation, and `/proc/self/auxv` detector, and added `RelocKind::A64Adr21` and `RelocKind::A64Literal19` support in `src/os/linux/elf_dyn.h` and `src/os/macos/macho.cpp` (with explicit guards in `src/os/jit_blob.cpp` while `WJIT0002` and `-shared` stay safely on `pie_output = true`).
  - Excluded `m.shared`, `m.indirect_tls`, and `m.host_data_exports` from `IR::module_key()` executable cache reuse.
- **Tooling & Regression Suite (`scripts/sync_ftlc.sh`, `Makefile`, `tests_warpcc/test_v0_4_0_regressions.py`, `tests_warpcc/run_suite.cpp`):**
  - Added `--with-ts` SHA-256-verified `ftl-ts` install support to `scripts/sync_ftlc.sh` and an optional `make ftl-ts` build target in `Makefile`.
  - Added `tests_warpcc/test_v0_4_0_regressions.py` verifying `0.5.10` version reporting, `-fdlopen` + `-shared` mutual exclusion, Linux `-fdlopen` and `warpcc` dynamic `dlopen` coexistence (including `A64Adr21`/`A64Literal19` in `elf_dyn.h`), `_Noreturn` load-hoisting safety, NEON string routines, and `WJIT0002` call-heavy execution.

## [0.3.5] - 2026-12-30

### Native ARM64 Linux LSE Atomics in `WJIT0002` and `-shared`
- **Root-Cause `-march=native` Fix on ARM64 (`src/driver/main.cpp`):** Gated the x86-64 `IsaState::apply()` flag parser behind `Ftl::target_is_x64` and handled `-mtune=` on ARM64 without resetting `Ftl::a64_lse`. Previously, `isa.apply("-march=native")` consumed `-march=native` before the ARM64 handler ran, leaving `Ftl::a64_lse == false` on ARM64 Linux even when `libwarpcc` passed `-march=native`.
- **SIGILL-Safe `WJIT_FLAG_A64_LSE` Validation (`src/os/jit_blob.{h,cpp}`, `src/jit/warpcc_jit.cpp`):** Added backward-compatible `WJIT_FLAG_A64_LSE` (`1u << 3`) to `WjitHeader::flags` (unchanged 80-byte header and C ABI v1) and validated `getauxval(AT_HWCAP) & HWCAP_ATOMICS` inside `validate_wjit_blob()` on ARM64 Linux so cached LSE blobs fail closed on non-LSE ARMv8.0 CPUs.
- **Portable ARM64 Linux `-shared` and `+nolse` Runtime LSE Detection (`src/rt/os/linux.c`, `src/front/parser.cpp`, `src/ir/inline.cpp`, `src/arch/a64/codegen.cpp`):** Added zero-libc `__ftl_detect_lse_auxv()` reading `/proc/self/auxv` via raw `openat`/`read`/`close` syscalls and wired it into `opts_.shared && !a64_lse` initialization so portable `.so` libraries and explicit `+nolse` `WJIT0002` blobs initialize `__ftl_lse` accurately on ARM64 Linux instead of staying stuck on LL/SC `ldxr`/`stxr`.
- **Regression Suite (`tests_warpcc/test_v0_3_5_regressions.py`, `tests_warpcc/run_suite.cpp`):** Verified direct LSE `ldadd` emission (zero `ldxr`), `WJIT_FLAG_A64_LSE` stamping, `+nolse` override, portable `-shared` auxv init, and multi-threaded `libwarpcc` atomic stress across macOS ARM64, ARM64 Linux, and x86_64 Linux.

## [0.3.4] - 2026-12-30

### Upstream Alignment
- Merged upstream `rysana-os/ftlc 0.5.7` (`b4d0130`), adopting multi-TU isolation across multi-file compilations (40+ fixed issues), expanded loop and SLP auto-vectorization (byte loops, reductions, `!=` loop exits, `std::clamp`, `memmove`, `strcspn`, `ranges::copy`), ARM64 fetch-group loop-split alignment (`split_loops`), cross-thread large-allocation caching (`__ftl_big_shared`), faster `remainder`/`remquo`/`ilogb`/`logb`/`ldexp`/`fmod`, stricter standard C++ checking, plugin `plugin`/`userdata` fields, and `rt_sigprocmask` thread-creation race fixes.
- Dropped `warpcc`'s fork delta in `src/ir/host_names.cpp` completely after upstream `0.5.7` adopted contiguous leading-`Op::Arg` emission alongside wasm32 `narrow_pointer`.

### Added & Improved
- **Truthful A64 `text_start(const LinkImage&)` across all output modes (`src/os/macos/macho.cpp`, `src/os/linux/elf.cpp`, `src/os/linux/elf_dyn.h`):** Returned `0` for page-aligned `WJIT` blobs (`emit_jit_blob`) and the exact 5-program-header `.so` `.text` offset for Linux `-shared` libraries (shared with `elf_dyn.h`) so FTLC `0.5.7`'s ARM64 `split_loops` pass aligns hot loops against true runtime cache-line boundaries in every output mode.
- **Composed 4+4 large-allocation cache (`src/rt/runtime/malloc.c`):** Combined `warpcc`'s 4-slot best-fit per-thread `__ftl_big_cache[4]` with upstream `0.5.7`'s 4-slot lock-free cross-thread `__ftl_big_shared[4]` cache (scanning all 4 per-thread and 4 shared slots in `__ftl_free_dead`) while preserving `WJIT` host-allocator routing.
- **Single-source-of-truth local sync and install (`scripts/sync_ftlc.sh`, `Makefile`, `.github/workflows/release.yml`):** Added SHA-256-verifying `scripts/sync_ftlc.sh` reading `src/version.h`, wired `make sync-ftlc`, `make install-local`, and `make clean` (with `make bootstrap` reusing `scripts/sync_ftlc.sh` directly), and removed the stale hardcoded version fallback from `release.yml`.
- **Regression coverage (`tests_warpcc/test_v0_3_4_regressions.py`):** Added automated checks for WJIT hot-loop emission, 4+4 multi-threaded large-allocation stress, Linux `-shared` `.dynsym` hygiene (confirming `__libc_single_threaded` is never exported), multi-TU isolation, and `scripts/sync_ftlc.sh --print-version`.

## [0.3.3] - 2026-12-30

### Upstream Alignment
- Merged upstream `rysana-os/ftlc 0.5.6` (`8258589`), adopting overloaded `std::string` and `std::vector` member lookup with class iterators, `std::reverse_iterator` `rbegin()` across containers, stricter non-template `static_assert` checking, `mem2reg` `live_in` pruning, `eager_select` lowering, shorter x86-64 ModRM encodings, and glibc 2.39 UTF-8 `wcwidth`/`wcswidth`.

### Fixed
- **Preloaded CoW `libimage` segment ordering (`src/front/libimage.{h,cpp}`):** Stored canonical directory index `dir_idx` on `LibraryLoad::Seg` and sorted `load.segs` after appending `#include` delta segments, restoring strict `order.txt` declaration order across preloaded `//@section *` wildcards and delta headers (`<ranges>`, `<vector>` `rbegin()`/`operator<=>`). Also propagated `trusted` validation and string-vector reservation into `preload_library_image_base()`, and failed cleanly if a preloaded interner cannot load.
- **WJIT static destructor rooting (`src/front/parser.cpp`):** Moved WJIT demand-root selection (`__ftl_wjit_tls_get`, `__ftl_wjit_init_env`, `__ftl_wjit_fini`, `__ftl_wjit_thread_tramp`) after `finish_exceptions()`, `wrap_main_for_statics()`, `init_fns_`, and `prog_.global_init` finalization so static C++ destructors and `[[gnu::destructor]]` hooks always execute on `warpcc_jit_unload()`.
- **`--no-host-includes` enforcement (`src/front/{lexer.h,include_expand.cpp,preprocess.cpp}`, `src/driver/main.cpp`):** Propagated `LexOptions::allow_host_includes` to reject `#embed`, return `0` for `__has_embed`, and block `__import` file probes when `--no-host-includes` is active.
- **x86-64 `__ftl_fnptr_raw` indirect calls (`src/arch/x64/codegen.cpp`):** Lowered `is_raw_ind_call` through `%r10` instead of `%rax` (eliminating `parallel_move` `scratch2()` target clobbers and regalloc hint conflicts, setting `%al` cleanly for SysV variadics, and removing the dead non-Windows x64 thunk).
- **Shared-library host environment forwarding and dynamic `environ` (`src/driver/main.cpp`, `src/rt/runtime/{threads.c,posix.c}`):** Preserved user-defined `getenv`/`setenv`/`unsetenv`/`putenv` overrides (`f->user_body`), emitted `DT_NEEDED: libc.so.6` on Linux `-shared` libraries (passing `ldd -r` and direct `gcc` linking), switched WJIT and macOS runtime `getenv`/`execv` to query live host `environ` dynamically without dangling after host `setenv` reallocation, and removed dead `__ftl_linux_load_environ()`.
- **`-shared` TLS thread-exit cleanup (`src/rt/os/{linux.c,macos.c}`, `src/arch/{a64,x64}/codegen.cpp`, `src/ir/{inline,pipeline}.cpp`):** Replaced Linux `-shared`'s open-addressed thread-pointer table with host `pthread_key_create` and a pure-PIC native destructor (`__ftl_shared_tls_dtor_addr` / `__ftl_shared_tls_dtor`) on both Linux and macOS `-shared` libraries, eliminating slab leaks and stale `thread_local` reuse across pthread churn while preserving the fast `tp` path for FTLC `clone()` threads.
- **AArch64 `host_wrapper()` IR contiguity (`src/ir/host_names.cpp`):** Emitted all `Op::Arg` instructions contiguously before any AArch64 `Op::Trunc` instructions.
- **`[[warpdb::udf]]` `0.5.6` compatibility and AST hardening (`src/front/type_display.cpp`, `src/front/sema_classes.cpp`, `src/plugin/{plugin.h,view.cpp}`, `src/front/{parse_exprs,parse_stmts,sema_arith_ext,parse_decls}.cpp`, `plugins/warpdb/udf_guard.cpp`, `src/ir/udf_verify.h`):** Mapped `__ftl_owning_ops<T, Self>` to `Self` in `type_display.cpp`; replaced sentinel `"__warpcc_*"` `CallSite` strings, raw source-line `"constructor)"` scraping, and `fld.init.find('(')` checks with typed `Plugin::SafetyEvent`, `Decl::is_init_attr`, and token-based `Field::init_may_call`; instrumented pointer-to-member-function calls at the AST layer; removed allocating `std::string::substr` from the read-only allowlist while allowing `rbegin`/`rend`; scoped external operators using argument types; and allowlisted runtime-only `__ftl_fma_check` in global-initializer IR walks.
- **Build, driver, and loader hygiene (`Makefile`, `.github/workflows/release.yml`, `src/backend/backend.h`, `src/os/{jit_blob.h,jit_server.h,linux/elf.cpp,macos/macho.cpp}`, `src/jit/warpcc_jit.cpp`, `src/driver/main.cpp`, `src/front/omp_rewrite.h`, `plugins/warpdb/warpdb_schema.cpp`):** Derived `FTLC_BASE_TAG` dynamically from `src/version.h`, verified downloaded `ftlc-bootstrap` SHA-256 against `checksums.txt`, mapped `-Wl,-shared` to `-shared`, moved `emit_jit_blob` onto `CodegenOptions`/`LinkImage`, unified `is_allowed_jit_flag` in `jit_blob.h`, added RAII rollback around `init_fn()` in `warpcc_jit_load_blob`, moved `#include "ir/udf_verify.h"` outside POSIX guards, added Linux `readelf` symbol-version reporting in `release.yml`, and removed dead driver/IR fields and flags.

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
