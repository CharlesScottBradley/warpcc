# warpcc

An open-source (MIT) C++23 compiler fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.5.0`) adding pure-PIC shared libraries (`-shared`), real `dlopen`/`dlsym`/`dladdr`, external `.dylib`/`.tbd`/`.so`/`-framework` linking, native OpenMP 4.5 (`-fopenmp`), 10 built-in compile-time plugins (`-DFTLC_PLUGINS`, including WarpDB's `[[warpdb::udf]]` capability gate and `warpdb_schema`), and multi-slot large-allocation caching.

> **Trademark and License Notice:** `warpcc` is an independent, modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT and third-party notices in [LICENSE](LICENSE) are preserved intact, and all new modular C++23 subsystems are released under the same MIT License (`Copyright (c) 2026 Charles Scott Bradley`).

---

## Upstream `0.5.0` Alignment

When rebasing onto upstream `rysana-os/ftlc 0.5.0`, earlier `warpcc` custom ARM64 backend patches (`pr/a64-perf`, `pr/a64-neon`, `pr/a64-regfreq-fma`) were dropped because upstream `0.5.0` now provides native ARM64 NEON auto-vectorization (`neon_form.h`, `vectorize_bytes.h`, `loopcarry.cpp`), integer and floating-point `ccmp`/`fccmp`, non-clobbering LSE atomics with memory ordering, scalar FMA, and profile-guided register allocation. This keeps `warpcc`'s diff against upstream `0.5.0` small, clean, and strictly orthogonal.

---

## Added Subsystems

1. **Shared Libraries and Dynamic Loading (`-shared` / `-dynamiclib`, `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr`)**
   - **Apple Silicon macOS (`a64-macos`):** Emits ad-hoc-signed `MH_DYLIB` (`LC_ID_DYLIB`, `__DATA_CONST,__mod_init_func` for C++ global constructors and TLS init, `LC_DYLD_INFO_ONLY` rebase/bind/export trie, and external `nlist` symbols for exported functions and `extern "C"` data globals). Wires real `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` through `libSystem.B.dylib` with `RTLD_*` flag translation, and supports 7 integer args in A64 `__ftl_fnptr_raw`.
   - **Linux ELF (`a64-linux`, `x64-linux`):** Modular dynamic ELF64 emitter ([src/os/linux/elf_dyn.h](src/os/linux/elf_dyn.h)) emitting pure-PIC `ET_DYN` `.so` (`DT_SONAME`, `DT_INIT_ARRAY`, `DT_HASH`, `.dynsym` with `st_size` + `STT_FUNC`/`STT_OBJECT`, `.dynstr`, `.rodata`, `.data`, `.bss`, `.rela.dyn` with `R_*_RELATIVE`/`R_*_GLOB_DAT`, GOT stubs, and hard rejection of non-PIC text relocations).
   - **Glibc-safe Indirect Linux TLS (`__ftl_shared_tls_get`):** Preserves host `glibc` TCB (`tpidr_el0` / `%fs`) in Linux `.so` libraries and dynamic executables (`-lz` / `dlopen`), enabling `thread_local`, `std::thread`, C++ exceptions, and `-fopenmp` inside shared libraries loaded by `warpcc`, `g++`, or Python `ctypes`. Static executables remain 100% static zero-dependency ELF binaries.
   - **Exported Global Safety:** Protects non-const exported shared-library globals (`host_data_exports`) from `-O3` unwritten-global constant folding ([src/ir/constants.cpp](src/ir/constants.cpp)).

2. **External Shared-Library and Framework Linking (`-lfoo`, `-Ldir`, `-Wl,-rpath`, `-framework`, `-F`, `-isysroot`, direct `.dylib`/`.so`)**
   - Zero-dependency C++23 symbol loader ([src/os/dyn_import.h](src/os/dyn_import.h)) parsing thin and universal Mach-O `.dylib`, Apple `.tbd` v3/v4 SDK stubs with recursive `reexported-libraries:` resolution, and 64-bit ELF `.so` (plus GNU ld `GROUP`/`INPUT`/`AS_NEEDED` scripts).
   - Emits `LC_LOAD_DYLIB` + `LC_RPATH` (macOS) and `PT_INTERP` + `DT_NEEDED` + `DT_RUNPATH` + GOT stubs (Linux) without invoking an external linker.

3. **Native OpenMP 4.5 (`-fopenmp`, `#pragma omp ...`, `_Pragma("omp ...")`, `<omp.h>`)**
   - Post-preprocess token-stream C++23 rewriter ([src/front/omp_rewrite.h](src/front/omp_rewrite.h)) supporting `parallel`, `for [simd]`, `parallel for [simd]`, `sections`, `single`, `master`/`masked`, `barrier`, `critical`, `atomic`, `flush`, `simd`, `task`, `taskwait`, schedules (`static`, `dynamic`, `guided`, `auto`, `runtime`), `collapse(N)`, and multi-variable reductions.
   - Lock-free hardware `#pragma omp atomic` ([src/rt/prelude/omp.hpp](src/rt/prelude/omp.hpp)) and zero-dependency embedded futex/ulock persistent thread-pool runtime with Dekker spin-aware wakeups ([src/rt/runtime/omp.c](src/rt/runtime/omp.c)).

4. **10 Built-In Compile-Time Plugins (`-DFTLC_PLUGINS`)**
   - Includes all 8 upstream FTLC `0.5.0` MIT plugins (`csv`, `json`, `layout`, `re` Thompson-DFA regex, `si`, `soa`, `sql`, `toml`) plus 2 WarpDB MIT plugins:
     - `plugins/warpdb/udf_guard.cpp`: Compile-time `[[warpdb::udf]]` capability gate auditing the transitive call graph, global/static constructors, UDAF State constructors/destructors/member initializers, and rejecting forbidden syscalls, inline assembly, raw pointer casts, volatile/atomic operations, external I/O, and unallowlisted callees before code generation (31/31 adversarial vectors blocked at compile time).
     - `plugins/warpdb/warpdb_schema.cpp`: Schema provider and `wsql` typed SQL literal validator against `.warpdb` table metadata at compile time.

5. **Allocator Large-Buffer Cache Tuning (`src/rt/runtime/malloc.c`)**
   - Expands `__ftl_big_cache` from 2 to 4 best-fit per-thread slots and raises active-cycling `__ftl_purge_shift` ceiling from 2 to 4 to reduce mmap/munmap churn during multi-threaded analytical queries.

---

## Building and Testing (C++23)

```sh
make             # auto-bootstraps FTLC 0.5.0 if needed and builds native build/warpcc for the current host
make all         # builds a64-macos, a64-linux, and x64-linux with 0 warnings
make test-macos  # compiles and runs the C++23 verification suite on Apple Silicon macOS
make test-linux  # compiles and runs the C++23 verification suite on ARM64/x64 Linux
```

## Verification Summary (`FTLC 0.5.0` Base)

- **Apple Silicon macOS (18 cores):** Full C++23 verification suite passing (shared libraries via `warpcc`/`clang++`/`python3 ctypes`, `-liconv` + `-framework CoreFoundation`, `-lz`, `-lsqlite3`, `DYN_OMP_COMBO`, `OMP_STRESS` at `-O0`/`-O3` + separate `-c`, upstream `0.5.0` ARM64 NEON + `ccmp` + `--diff-opt` regression checks, all 10 built-in plugins + 31/31 compile-time UDF capability rejections, and bit-exact `stage2 == stage3` self-host reproducibility).
- **ARM64 Linux (20 cores):** Full C++23 verification suite passing (shared `.so` with `DF_1_NODELETE` via `warpcc`/`g++`/`python3 ctypes`, multi-`.so` + `-lz` + `-Wl,-rpath,$ORIGIN`, `DYN_OMP_COMBO`, `OMP_STRESS` at `-O0`/`-O3`, upstream `0.5.0` ARM64 NEON + `ccmp` + `--diff-opt` checks, all 10 plugins + 31/31 UDF rejections, and bit-exact `stage2 == stage3` self-host reproducibility).
- **x86-64 Linux (`x64-linux`):** Zero-warning `-Werror` cross-build verified alongside `a64-macos` and `a64-linux`.
