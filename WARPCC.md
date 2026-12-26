# warpcc

**An open-source (MIT) C++23 compiler fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.4.24`) adding pure-PIC shared libraries (`-shared`), real `dlopen`/`dlsym`/`dladdr`, external `.dylib`/`.tbd`/`.so`/`-framework` linking, native OpenMP 4.5 (`-fopenmp`), and ARM64 (`a64`) backend and runtime performance upgrades.**

> **Trademark & License Notice:** `warpcc` is an independent, modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT and third-party notices in [LICENSE](LICENSE) are preserved intact, and all new modular C++23 subsystems are released under the same MIT License (`Copyright (c) 2026 Charles Scott Bradley`) for clean upstream PRs and independent open-source use.

---

## Added Subsystems (Modular, Upstream-PR-Ready)

1. **Shared Libraries & Dynamic Loading (`pr/shared-dlopen`: `-shared` / `-dynamiclib`, `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr`)**
   - **Apple Silicon macOS (`a64-macos`):** Emits ad-hoc-signed `MH_DYLIB` (`LC_ID_DYLIB`, `__DATA_CONST,__mod_init_func` for C++ global constructors + TLS init, `LC_DYLD_INFO_ONLY` rebase/bind/export trie, and external `nlist` symbols for both functions and exported `extern "C"` `.data`/`.bss`/`.rodata` globals). Wires real `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` through `libSystem.B.dylib` with `RTLD_*` flag translation, and upgrades A64 `__ftl_fnptr_raw` to 7 integer args.
   - **Linux ELF (`a64-linux`, `x64-linux`):** Modular dynamic ELF64 emitter ([src/os/linux/elf_dyn.h](src/os/linux/elf_dyn.h)) emitting pure-PIC `ET_DYN` `.so` (`DT_SONAME`, `DT_INIT_ARRAY`, `DT_HASH`, `.dynsym` with exact `st_size` + `STT_FUNC`/`STT_OBJECT`, `.dynstr`, `.rodata`, `.data`, `.bss`, `.rela.dyn` with `R_*_RELATIVE`/`R_*_GLOB_DAT`, GOT stubs, and a hard compiler check rejecting any non-PIC text relocation).
   - **Glibc-safe Indirect Linux TLS (`__ftl_shared_tls_get`):** Preserves host `glibc` TCB (`tpidr_el0` / `%fs`) in both Linux `.so` libraries and dynamic executables (`-lz` / `dlopen`), enabling `thread_local`, `std::thread`, C++ exceptions, and `-fopenmp` inside `.so` loaded by `warpcc`, `g++`, or Python `ctypes`, and inside dynamic executables combining `-lz`, `dlopen`, and `-fopenmp`. Shared libraries linking the persistent OpenMP pool emit `DT_FLAGS_1 = DF_1_NODELETE` so `dlclose` does not unmap active worker code. Static executables remain 100% static zero-dependency ELF binaries.
   - **Upstream bugfix included:** Fixes IR instruction ordering in `host_wrapper` ([src/ir/host_names.cpp](src/ir/host_names.cpp)) where A64 `I32` `Trunc` instructions were previously emitted after `Op::Call`, causing uninitialized register reads upon inlining; protects non-const exported globals from `-O3` unwritten-global constant folding.

2. **External Shared-Library & Framework Linking (`pr/ext-dyn-linking`: `-lfoo`, `-Ldir`, `-Wl,-rpath`, `-framework`, `-F`, `-isysroot`, direct `.dylib`/`.so`)**
   - Pure C++23 zero-dependency symbol loader ([src/os/dyn_import.h](src/os/dyn_import.h)) parsing:
     - Thin and Universal/Fat 64-bit Mach-O `.dylib` (`LC_ID_DYLIB`, `LC_REEXPORT_DYLIB`, `LC_DYLD_INFO_ONLY`/`LC_DYLD_EXPORTS_TRIE`, `LC_SYMTAB`, arch-checked),
     - Apple `.tbd` v3/v4 SDK stubs with recursive `reexported-libraries:` resolution (enabling `-lz`, `-lsqlite3`, `-liconv` to `libcharset.1.tbd`, and `-framework CoreFoundation`),
     - 64-bit ELF `.so` (`DT_SONAME`, `SHT_DYNSYM`, `SHT_STRTAB`, arch-checked `e_machine`, versioned `lib<name>.so.*` fallback, and GNU ld `GROUP`/`INPUT`/`AS_NEEDED` scripts).
   - Emits `LC_LOAD_DYLIB` + `LC_RPATH` (macOS) and `PT_INTERP` + `DT_NEEDED` + `DT_RUNPATH` + GOT stubs (Linux) with no external linker invocation.

3. **Native OpenMP 4.5 (`pr/openmp`: `-fopenmp`, `#pragma omp ...`, `_Pragma("omp ...")`, `<omp.h>`)**
   - Post-preprocess token-stream C++23 rewriter ([src/front/omp_rewrite.h](src/front/omp_rewrite.h)) running after macro expansion and `#include`/`#ifdef _OPENMP` evaluation while preserving exact original `SrcLoc` line/column diagnostics and multi-TU `-c` compilation:
     - Directives: `parallel`, `for [simd]`, `parallel for [simd]`, `sections` / `parallel sections` / `section`, `single`, `master`/`masked`, `barrier`, `critical [(name)]`, `atomic [read|write|update|capture] [seq_cst|acq_rel|acquire|release|relaxed]`, `flush`, `simd`, `task`, `taskwait`.
     - Clauses: `schedule(static|dynamic|guided|auto|runtime[,chunk])`, `collapse(N)`, multi-variable `reduction(+|-|*|&|\||^|&&|\|\||min|max)`, `num_threads`, `if`, `private`, `firstprivate`, `lastprivate`, `shared`, `nowait`.
   - **True lock-free hardware `#pragma omp atomic`** ([src/rt/prelude/omp.hpp](src/rt/prelude/omp.hpp)): direct hardware `__atomic_fetch_*`/`__atomic_load_n`/`__atomic_store_n`/`__atomic_exchange_n` for integers and lock-free hardware CAS loops for `float`/`double`.
   - **Zero-dependency embedded futex/ulock persistent thread-pool runtime** ([src/rt/runtime/omp.c](src/rt/runtime/omp.c)): per-worker wake words (eliminating pool-growth and idle-worker ABA races), epoch-bounded 256-slot worksharing ring (race-free under >256 `nowait` wraparound), sense-reversing barriers, `OMP_NUM_THREADS`, `OMP_SCHEDULE`, `omp_lock_t`/`omp_nest_lock_t`, and full OpenMP 4.5 query/control APIs (`omp_get_level`, `omp_get_active_level`, `omp_get_team_size`, `omp_get_ancestor_thread_num`, `omp_get_thread_limit`, `omp_set_schedule`/`omp_get_schedule`, `omp_set_dynamic`/`omp_get_dynamic`, etc.).

4. **ARM64 Codegen & Runtime Performance (`pr/a64-perf`)**
   - **Non-clobbering native ARM64 atomics with real `memory_order`:** Encodes 2-bit memory ordering (`relaxed`, `acquire`, `release`, `acq_rel`/`seq_cst`) through `<atomic>` and `__atomic_*` into parameterized ARM64 LSE encodings (`ldr`/`ldar`, `str`/`stlr`, `ldadd*`/`swp*`/`cas*`/`ldclr*`/`ldset*`/`ldeor*`) and emits single-instruction atomics and barriers directly on allocated registers without flushing caller-saved registers.
   - **128-bit carry/borrow fusion and safe ARM64 IR passes:** Fuses multi-word addition/subtraction into `adds`/`adc`, `subs`/`sbc`, sign-bit shifted add/sub (`add/sub ..., asr #63`), and 64-bit conditional increments (`csinc`/`cinc`); enables target-independent `reassociate_loop_chains`, `canonicalize_constants`, `Facts::loops_seen`, late float `if_convert` (`fcsel`), and `prefetch_tree_descents`/`prefetch_search_probes` (`prfm`) on ARM64.
   - **Cold-call fast-path register residency and allocator cycling relief:** Peeks through split critical-edge forwarders in static call-arm weighting (`cfg.cpp`), lowers `compute_call_freq` cold floor (`0.0625f`), and raises caller-saved spill-save thresholds so hot loops with cold fallback calls keep live values in caller-saved registers instead of spilling on every hot iteration; expands `__ftl_big_cache` from 2 to 4 best-fit per-thread slots and active-cycling `__ftl_purge_shift` ceiling from 2 to 4 (2.01x faster 16-thread churn with 24.5% lower peak RSS).

---

## Building & Testing (C++23)

```sh
make all         # builds a64-macos, a64-linux, and x64-linux with 0 warnings
make test-macos  # compiles and runs the 37-step C++23 verification suite
```

## Verification Summary

- **Apple Silicon macOS (18 cores):** 37/37 C++23 tests passing (incl. `test_a64_perf` + `--diff-opt`, `libhardened.dylib` via `warpcc`/`clang++`/`python3 ctypes`, `-liconv` + `-framework CoreFoundation`, `-lz`, `-lsqlite3`, `DYN_OMP_COMBO`, `OMP_STRESS` at `-O0`/`-O3` + separate `-c`, 50/50 OpenMP stress hammer, `--diff-opt`, and bit-exact `stage2 == stage3` self-host reproducibility at 22,399,360 bytes).
- **ARM64 Linux (20 cores):** 33/33 C++23 tests passing (incl. `test_a64_perf` + `--diff-opt`, `libhardened.so` with `DF_1_NODELETE` via `warpcc`/`g++`/`python3 ctypes`, `g++` + `warpcc` multi-`.so` + `-lz` + `-Wl,-rpath,$ORIGIN`, 50/50 `DYN_OMP_COMBO`, `OMP_STRESS` at `-O0`/`-O3` + 50/50 `-O3` and 10/10 `-O0` stress hammer, `--diff-opt`, and bit-exact `stage2 == stage3` self-host reproducibility at 21,572,176 bytes).
- **x86-64 Linux (`x64-linux`):** Zero-warning `-Werror` cross-build preserving pure-PIC `ET_DYN` support.
- **Standalone PR branches:** `pr/shared-dlopen`, `pr/ext-dyn-linking`, `pr/openmp`, and `pr/a64-perf` each independently verified on `0.4.24` with 3-target `-Werror` builds and runtime checks.
