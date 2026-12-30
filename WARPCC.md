# warpcc

An open-source (MIT) C23/C++23 compiler fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.5.6`) adding `libwarpcc` v0.3 zero-disk in-process W^X JIT compilation (`WJIT0002` + preloaded standby `--jit-server` + pure C23 mode), pure-PIC shared libraries (`-shared`), real `dlopen`/`dlsym`/`dladdr`, external `.dylib`/`.tbd`/`.so`/`-framework` linking, native OpenMP 4.5 (`-fopenmp`), 10 built-in compile-time plugins (`-DFTLC_PLUGINS`, including WarpDB's `[[warpdb::udf]]` / `[[warpdb::arena]]` capability gate with IR verification and `warpdb_schema`), and multi-slot large-allocation caching.

> **Trademark and License Notice:** `warpcc` is an independent, modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT and third-party notices in [LICENSE](LICENSE) are preserved intact, and all new modular C++23 subsystems are released under the same MIT License (`Copyright (c) 2026 Charles Scott Bradley`).

---

## Upstream `0.5.6` Alignment

`warpcc v0.3.3` merges upstream `rysana-os/ftlc 0.5.6` (`8258589`), adopting overloaded `std::string` and `std::vector` member lookup with class iterators, `std::reverse_iterator` `rbegin()` across containers, stricter non-template `static_assert` checking, `mem2reg` `live_in` pruning, `eager_select` lowering, shorter x86-64 ModRM encodings, `[[clang::musttail]]` / `[[gnu::musttail]]` tail-call lowering, native ARM64 NEON auto-vectorization (`sema_neon.h`), and expanded Linux library coverage. Earlier custom ARM64 backend patches (`pr/a64-perf`, `pr/a64-neon`, `pr/a64-regfreq-fma`) remain dropped in favor of upstream codegen, keeping `warpcc` diffs small and cleanly isolated for future upstream merges.

---

## Added Subsystems

1. **Zero-Disk In-Process C23/C++23 JIT (`libwarpcc` v0.3, `WJIT0002`, `--emit-jit-blob`, `--jit-server`)**
   - **Binary Format ([src/os/jit_blob.h](src/os/jit_blob.h), [src/os/jit_blob.cpp](src/os/jit_blob.cpp)):** Emits compact position-independent `WJIT0002` blobs containing `code`, `rodata`, `data`, `bss` size, alignment metadata, `init_offset`, `fini_offset`, `mod_id_offset`, `tcb_offset`, origin-tagged imports, exports (functions and data globals), code relocations, 64-bit internal data relocations, and a NUL-terminated string table.
   - **Preloaded Standby Compiler Zygote ([src/os/jit_server.h](src/os/jit_server.h), [src/front/libimage.cpp](src/front/libimage.cpp)):** `warpcc --jit-server [--jit-lang=c|--jit-lang=c++]` preloads the `kind == 0` base runtime `libimage` snapshot and symbol table once before `fork()`, maintains a 1-deep standby pre-forked child parked on a command pipe (eliminating critical-path `fork()` latency), streams a completion trailer before child exit teardown, appends only requested `kind == 1` header segments on `#include` deltas, and emits WJIT runtime roots (`__ftl_wjit_tls_get`, `__ftl_wjit_init_env`, `__ftl_wjit_fini`, `rt_exit`) strictly on demand.
   - **Host W^X Loader and C ABI ([include/warpcc_jit.h](include/warpcc_jit.h), [src/jit/warpcc_jit.cpp](src/jit/warpcc_jit.cpp)):** Builds `build/libwarpcc.{dylib,so}` and `build/libwarpcc.a` with zero external link dependencies beyond libc, pthread, and dl. Supports both `WARPCC_LANG_CXX23` (default) and `WARPCC_LANG_C23` via `WarpccJitOpts.language`. Validates every header field, alignment, relocation kind, addend bound, and string table entry before mapping. Uses a process-wide multiplexed TLS registry (`WjitTlsRegistry`, one `pthread_key_t` across unlimited concurrent modules and threads), routes WJIT allocators and Linux WJIT threads through host libc/pthreads, enforces closed-world host symbol resolution (`allow_default_dlsym = 0` by default), and runs module static destructors and atexit hooks on `warpcc_jit_unload()`. Uses sanctioned `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` + adjacent RW slab on Apple Silicon macOS, and contiguous `mmap` (`PROT_READ|PROT_WRITE`) transitioning to `mprotect(PROT_READ|PROT_EXEC)` + `__builtin___clear_cache` on Linux. See [LIBWARPCC_VERDICT.md](LIBWARPCC_VERDICT.md) for baseline architecture details.

2. **Shared Libraries and Dynamic Loading (`-shared` / `-dynamiclib`, `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr`)**
   - **Apple Silicon macOS (`a64-macos`):** Emits ad-hoc-signed `MH_DYLIB` (`LC_ID_DYLIB`, `__DATA_CONST,__mod_init_func` for C++ global constructors and TLS init, `LC_DYLD_INFO_ONLY` rebase/bind/export trie, and external `nlist` symbols for exported functions and `extern "C"` data globals). Wires real `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` through `libSystem.B.dylib` with `RTLD_*` flag translation, and supports 7 integer args in A64 `__ftl_fnptr_raw`.
   - **Linux ELF (`a64-linux`, `x64-linux`):** Modular dynamic ELF64 emitter ([src/os/linux/elf_dyn.h](src/os/linux/elf_dyn.h)) emitting pure-PIC `ET_DYN` `.so` (`DT_SONAME`, `DT_INIT_ARRAY`, `DT_HASH`, `.dynsym` with `st_size` + `STT_FUNC`/`STT_OBJECT`, `.dynstr`, `.rodata`, `.data`, `.bss`, `.rela.dyn` with `R_*_RELATIVE`/`R_*_GLOB_DAT`, GOT stubs, and hard rejection of non-PIC text relocations).
   - **Glibc-safe Indirect Linux TLS (`__ftl_shared_tls_get`):** Preserves host `glibc` TCB (`tpidr_el0` / `%fs`) in Linux `.so` libraries and dynamic executables (`-lz` / `dlopen`), enabling `thread_local`, `std::thread`, C++ exceptions, and `-fopenmp` inside shared libraries loaded by `warpcc`, `g++`, or Python `ctypes`. Static executables remain 100% static zero-dependency ELF binaries.
   - **Exported Global Safety:** Protects non-const exported shared-library globals (`host_data_exports`) from `-O3` unwritten-global constant folding ([src/ir/constants.cpp](src/ir/constants.cpp)).

3. **External Shared-Library and Framework Linking (`-lfoo`, `-Ldir`, `-Wl,-rpath`, `-framework`, `-F`, `-isysroot`, direct `.dylib`/`.so`)**
   - Zero-dependency C++23 symbol loader ([src/os/dyn_import.h](src/os/dyn_import.h)) parsing thin and universal Mach-O `.dylib`, Apple `.tbd` v3/v4 SDK stubs with recursive `reexported-libraries:` resolution, and 64-bit ELF `.so` (plus GNU ld `GROUP`/`INPUT`/`AS_NEEDED` scripts).
   - Emits `LC_LOAD_DYLIB` + `LC_RPATH` (macOS) and `PT_INTERP` + `DT_NEEDED` + `DT_RUNPATH` + GOT stubs (Linux) without invoking an external linker.

4. **Native OpenMP 4.5 (`-fopenmp`, `#pragma omp ...`, `_Pragma("omp ...")`, `<omp.h>`)**
   - Post-preprocess token-stream C++23 rewriter ([src/front/omp_rewrite.h](src/front/omp_rewrite.h)) supporting `parallel`, `for [simd]`, `parallel for [simd]`, `sections`, `single`, `master`/`masked`, `barrier`, `critical`, `atomic`, `flush`, `simd`, `task`, `taskwait`, schedules (`static`, `dynamic`, `guided`, `auto`, `runtime`), `collapse(N)`, and multi-variable reductions.
   - Lock-free hardware `#pragma omp atomic` ([src/rt/prelude/omp.hpp](src/rt/prelude/omp.hpp)) and zero-dependency embedded futex/ulock persistent thread-pool runtime with Dekker spin-aware wakeups ([src/rt/runtime/omp.c](src/rt/runtime/omp.c)).

5. **10 Built-In Compile-Time Plugins (`-DFTLC_PLUGINS`)**
   - Includes all 8 upstream FTLC `0.5.0` MIT plugins (`csv`, `json`, `layout`, `re` Thompson-DFA regex, `si`, `soa`, `sql`, `toml`) plus 2 WarpDB MIT plugins:
     - `plugins/warpdb/udf_guard.cpp` and `src/ir/udf_verify.h`: Compile-time `[[warpdb::udf]]` and `[[warpdb::arena]]` capability gate auditing both the AST call graph and lowered IR (`48/48` adversarial vectors blocked at compile time, including digraphs, inline assembly, raw pointer casts, pointer-to-member-function calls, volatile/atomic operations, external I/O, and unallowlisted callees).
     - `plugins/warpdb/warpdb_schema.cpp`: Overflow-safe schema provider and `wsql` typed SQL literal validator against `.warpdb` table metadata at compile time.

6. **Allocator Large-Buffer Cache Tuning (`src/rt/runtime/malloc.c`)**
   - Expands `__ftl_big_cache` from 2 to 4 best-fit per-thread slots and raises active-cycling `__ftl_purge_shift` ceiling from 2 to 4 to reduce mmap/munmap churn during multi-threaded analytical queries.

---

## Building and Testing (C++23)

```sh
make              # auto-bootstraps FTLC 0.5.0 if needed and builds native build/warpcc
make libjit       # builds build/libwarpcc.{dylib,so} and build/libwarpcc.a
make all          # builds a64-macos, a64-linux, x64-linux, and libjit with 0 warnings
make test-libjit  # runs the 48-check C++ libwarpcc suite and Python ctypes C-ABI check
make test-macos   # compiles and runs the 56-check C++23 suite on Apple Silicon macOS
make test-linux   # compiles and runs the 50-check C++23 suite on ARM64/x64 Linux
```

## Verification Summary (`v0.3.1`: `FTLC 0.5.5` Base + `libwarpcc` v0.3.1)

- **x86_64 `WJIT_RELOC_X64_REL32` Fix (`v0.3.1`):** Phase 1 validation and Phase 4 relocation patching in `src/jit/warpcc_jit.cpp` accept negative trailing-immediate RIP-relative addends targeting `.rodata+0` / `.data+0` with full bounds checking and `__int128` displacement arithmetic, plus additive `warpcc_jit_abi_version()` (`1`).

- **Apple Silicon macOS (18 cores):** `stage2 == stage3` byte-for-byte self-host verified, `56/56` compiler/runtime tests (including `45/45` UDF attack rejections and `32/32` Wave 4B dynlink/OpenMP/`wsql` regressions), `54/54` `libwarpcc` JIT tests (zero-header C23 `-O3` `1.16 ms` median / `-O0` `0.96 ms`, C++23 `-O3` `1.31 ms`, 100-cycle full compile/load/call `1.41 ms` median, `4.3 us` cached reload, 200k `[[clang::musttail]]` tail recursion, portable GNU vector NEON, standby recovery), and Python `ctypes` C-ABI check.
- **ARM64 Linux (20 cores):** `stage2 == stage3` byte-for-byte self-host verified, `50/50` compiler/runtime tests, `54/54` `libwarpcc` JIT tests (zero-header C23 `-O3` `2.33 ms` median / `-O0` `2.06 ms`, C++23 `-O3` `2.67 ms`), and Python `ctypes` C-ABI check.
- **x86-64 Linux (`x64-linux`):** Zero-warning `-Werror` cross-build verified alongside `a64-macos` and `a64-linux`.
