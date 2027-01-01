# warpcc

An open-source (MIT) C23/C++23 compiler fork of [rysana-os/ftlc](https://github.com/rysana-os/ftlc) (`0.6.1`) adding `libwarpcc` v0.3 zero-disk in-process W^X JIT compilation (`WJIT0002` + preloaded standby `--jit-server` + pure C23 mode), an optional separate CUDA PTX zygote (`warpcc-ptx` / `libwarpcc_cuda.so` targeting `sm_70` through `sm_121` on Linux x86-64 and ARM64), pure-PIC shared libraries (`-shared`), real `dlopen`/`dlsym`/`dladdr`, external `.dylib`/`.tbd`/`.so`/`-framework` linking, native OpenMP 4.5 (`-fopenmp`), 10 built-in compile-time plugins (`-DFTLC_PLUGINS`, including WarpDB's `[[warpdb::udf]]` / `[[warpdb::arena]]` capability gate with IR verification and `warpdb_schema`), and multi-slot large-allocation caching.

> **Trademark and License Notice:** `warpcc` is an independent, modified fork of FTLC (`MIT License`, Copyright (c) 2026 Rysana, Inc.). Per Rysana's trademark policy, this modified distribution uses the distinct name `warpcc`. All upstream MIT and third-party notices in [LICENSE](LICENSE) and [ts/NOTICE.md](ts/NOTICE.md) are preserved intact, and all new modular C++23 subsystems are released under the same MIT License (`Copyright (c) 2026 Charles Scott Bradley`).

---

## Upstream `0.6.1` Alignment

`warpcc v0.5.0` builds on the `rysana-os/ftlc 0.6.1` (`a7bc9d7`) base, incorporating upstream's zero-LLVM CUDA PTX backend (`src/cuda/`, `sm_70` through `sm_121`), built-in `<ftl/*>` libraries (`crypto`, `tls`, `web`, `compress`, `json`, `jit`), hardware SHA-256, faster shortest-double formatting, FTL TS `0.25.3`, and the `0.6.1` copy-constructor overload fix. CPU `warpcc` and `libwarpcc` remain built without `FTLC_CUDA=1`, while optional Linux CUDA PTX compilation ships as a separate `warpcc-ptx` binary and `libwarpcc_cuda.so` C ABI (`include/warpcc_cuda.h`) backed by `--ptx-server`.

---

## Added Subsystems

1. **Zero-Disk In-Process C23/C++23 JIT (`libwarpcc` v0.3, `WJIT0002`, `--emit-jit-blob`, `--jit-server`)**
   - **Binary Format ([src/os/jit_blob.h](src/os/jit_blob.h), [src/os/jit_blob.cpp](src/os/jit_blob.cpp)):** Emits compact position-independent `WJIT0002` blobs containing `code`, `rodata`, `data`, `bss` size, alignment metadata, `init_offset`, `fini_offset`, `mod_id_offset`, `tcb_offset`, origin-tagged imports, exports (functions and data globals), code relocations, 64-bit internal data relocations, and a NUL-terminated string table.
   - **Preloaded Standby Compiler Zygote ([src/os/jit_server.h](src/os/jit_server.h), [src/front/libimage.cpp](src/front/libimage.cpp)):** `warpcc --jit-server [--jit-lang=c|--jit-lang=c++]` preloads the `kind == 0` base runtime `libimage` snapshot and symbol table once before `fork()`, maintains a 1-deep standby pre-forked child parked on a command pipe (eliminating critical-path `fork()` latency), streams a completion trailer before child exit teardown, appends only requested `kind == 1` header segments on `#include` deltas, and emits WJIT runtime roots (`__ftl_wjit_tls_get`, `__ftl_wjit_init_env`, `__ftl_wjit_fini`, `rt_exit`) strictly on demand.
   - **Host W^X Loader and C ABI ([include/warpcc_jit.h](include/warpcc_jit.h), [src/jit/warpcc_jit.cpp](src/jit/warpcc_jit.cpp)):** Builds `build/libwarpcc.{dylib,so}` and `build/libwarpcc.a` with zero external link dependencies beyond libc, pthread, and dl. Supports both `WARPCC_LANG_CXX23` (default) and `WARPCC_LANG_C23` via `WarpccJitOpts.language`. Validates every header field, alignment, relocation kind, addend bound, and string table entry before mapping. Uses a process-wide multiplexed TLS registry (`WjitTlsRegistry`, one `pthread_key_t` across unlimited concurrent modules and threads), routes WJIT allocators and Linux WJIT threads through host libc/pthreads, enforces closed-world host symbol resolution (`allow_default_dlsym = 0` by default), and runs module static destructors and atexit hooks on `warpcc_jit_unload()`. Uses sanctioned `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` + adjacent RW slab on Apple Silicon macOS, and contiguous `mmap` (`PROT_READ|PROT_WRITE`) transitioning to `mprotect(PROT_READ|PROT_EXEC)` + `__builtin___clear_cache` on Linux. See [LIBWARPCC_VERDICT.md](LIBWARPCC_VERDICT.md) for baseline architecture details.

2. **Shared Libraries and Dynamic Loading (`-shared` / `-dynamiclib`, `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr`)**
   - **Apple Silicon macOS (`a64-macos`):** Emits ad-hoc-signed `MH_DYLIB` (`LC_ID_DYLIB`, `__DATA_CONST,__mod_init_func` for C++ global constructors and TLS init, `LC_DYLD_INFO_ONLY` rebase/bind/export trie, and external `nlist` symbols for exported functions and `extern "C"` data globals). Uses upstream `src/rt/runtime/dlopen.c` (`libSystem.B.dylib` `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` with `RTLD_*` flag translation and visitor-thread TLS cleanup) and upstream `__ftl_fnptr_raw_wide`.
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
   - Includes all 8 upstream FTLC `0.5.10` MIT plugins (`csv`, `json`, `layout`, `re` Thompson-DFA regex, `si`, `soa`, `sql`, `toml`) plus 2 WarpDB MIT plugins:
     - `plugins/warpdb/udf_guard.cpp` and `src/ir/udf_verify.h`: Compile-time `[[warpdb::udf]]` and `[[warpdb::arena]]` capability gate auditing both the AST call graph and lowered IR (`48/48` adversarial vectors blocked at compile time, including digraphs, inline assembly, raw pointer casts, pointer-to-member-function calls, volatile/atomic operations, external I/O, and unallowlisted callees).
     - `plugins/warpdb/warpdb_schema.cpp`: Overflow-safe schema provider and `wsql` typed SQL literal validator against `.warpdb` table metadata at compile time.

6. **Allocator Large-Buffer Cache Tuning (`src/rt/runtime/malloc.c`)**
   - Composes `warpcc`'s 4-slot best-fit per-thread `__ftl_big_cache[__FTL_BIG_LOCAL]` with upstream FTLC's 4-slot lock-free cross-thread `__ftl_big_shared[4]` slab cache (unified via `__FTL_BIG_LOCAL 4` across `malloc.c`, `linux.c`, and `dlopen.c`, and raising active-cycling `__ftl_purge_shift` ceiling from 2 to 4) to reduce mmap/munmap churn during multi-threaded analytical queries.

---

## Building and Testing (C++23)

```sh
make               # auto-bootstraps verified FTLC 0.6.1 if needed and builds native build/warpcc
make libjit        # builds build/libwarpcc.{dylib,so} and build/libwarpcc.a
make ptx libcuda   # Linux only: builds optional build/warpcc-ptx and build/libwarpcc_cuda.so
make all           # builds a64-macos, a64-linux, x64-linux, and libjit with 0 warnings
make ftl-ts        # optional: builds upstream FTL TS (ts/) into build/ftl-ts using build/warpcc
make sync-ftlc     # installs SHA-256-verified stock FTLC matching src/version.h into ~/.ftlc/bin/ftlc
make install-local # installs warpcc, libwarpcc, and warpcc_jit.h into ~/.ftlc
make install-cuda  # Linux only: installs warpcc-ptx, libwarpcc_cuda.so, and warpcc_cuda.h into ~/.ftlc
make test-libjit   # runs the 61-check C++ libwarpcc suite and Python ctypes C-ABI check
make test-libcuda  # Linux only: runs the C libwarpcc_cuda PTX zygote test suite
make test-macos    # compiles and runs the C++23 suite on Apple Silicon macOS
make test-linux    # compiles and runs the C++23 suite on ARM64/x64 Linux
```

## Verification Summary (`v0.5.0`: `FTLC 0.6.1` Base + `libwarpcc` v0.3 + `libwarpcc_cuda` v0.1)

- **3-Platform Native CI (`macos-arm64`, `linux-arm64`, `linux-x86_64`):** `0` warnings under `-std=c++23 -O3 -Wall -Wextra -Werror`, byte-identical `stage2 == stage3` self-host on all three targets, full compiler/runtime/plugin/OpenMP regression suites, `61/61` `libwarpcc` JIT + Python ctypes C-ABI checks, and Linux `warpcc-ptx` + `libwarpcc_cuda.so` PTX zygote tests across `sm_80`, `sm_90`, `sm_100`, and `sm_121` with zero hard CUDA link dependencies.
