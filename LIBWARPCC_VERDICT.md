# libwarpcc v0.1 Verification and Kill-Gate Verdict

## Scope and Architectural Isolation

`libwarpcc` v0.1 adds a zero-disk, W^X in-process C++23 JIT library to `warpcc` (`FTLC 0.5.0` base) using three modular components:

1. **`WJIT0001` relocatable emitter** ([src/os/jit_blob.h](src/os/jit_blob.h), [src/os/jit_blob.cpp](src/os/jit_blob.cpp)): Emits architecture-tagged, position-independent machine-code blobs directly to an output file descriptor or path, supporting ARM64 (`a64-macos`, `a64-linux`) and x86-64 (`x64-linux`) relocations, static constructors (`init_offset`), TLS offsets, macOS `__ftl_tls_key` tracking, host symbol imports, and function/data exports.
2. **Pre-warmed compiler zygote** ([src/os/jit_server.h](src/os/jit_server.h)): `warpcc --jit-server` faults the embedded `libimage` pages once, then forks a copy-on-write child per compile request and streams C++23 source, `WJIT0001` output, and JSON diagnostics concurrently over kernel pipes with zero temporary files and full crash/exit isolation.
3. **Sanctioned host W^X loader and C ABI** ([include/warpcc_jit.h](include/warpcc_jit.h), [src/jit/warpcc_jit.cpp](src/jit/warpcc_jit.cpp)): Validates all header fields, section offsets, relocation targets, and NUL-terminated string tables prior to mapping. Uses `MAP_JIT` + `pthread_jit_write_protect_np` + `sys_icache_invalidate` + adjacent RW slab + `pthread_key_delete` on Apple Silicon macOS, and contiguous `mmap` (`PROT_READ|PROT_WRITE`) transitioning to `mprotect(PROT_READ|PROT_EXEC)` + `__builtin___clear_cache` on Linux. Resolves external symbols through explicit `WarpccHostSym` tables with `dlsym(RTLD_DEFAULT, ...)` fallback and 16-byte direct veneers.

### Upstream Coupling Audit

Verified directly via `git diff 90630d4 -- src/front src/ir src/arch src/support`:

- `src/front/`: `0` lines changed.
- `src/ir/`: `0` lines changed.
- `src/arch/`: `0` lines changed.
- `src/support/`: `0` lines changed.
- Minimal dispatch hooks: `src/backend/backend.h` (+3 lines), `src/os/macos/macho.cpp` (+1 line), `src/os/linux/elf.cpp` (+1 line), `src/unity.cpp` (+4 lines), `src/driver/main.cpp` (+29 lines).

---

## Cross-Platform Verification Matrix

| Target | Build (`-Wall -Wextra -Werror`) | `libwarpcc` C++ Suite | Python `ctypes` C ABI | Existing `warpcc` Suite | Sanitizer Sweep | Self-Host (`stage2 == stage3`) |
| --- | --- | --- | --- | --- | --- | --- |
| Apple Silicon macOS (`a64-macos`, 18 cores) | PASS (`0` warnings) | `32/32` PASS | PASS (`3.83 ms`, callback + UDF block) | `54/54` PASS | macOS UBSan: `32/32` PASS (`0` findings) | Bit-exact (`23,858,864` B) |
| ARM64 Linux (`a64-linux`, 20 cores) | PASS (`0` warnings) | `32/32` PASS | PASS (`2.89 ms`, callback + UDF block) | `50/50` PASS | Linux ASan + UBSan: `32/32` PASS (`0` findings) | Bit-exact (`22,917,728` B) |
| x86-64 Linux (`x64-linux`, `linux/amd64` QEMU container) | PASS (`0` warnings, cross-build + GCC `libwarpcc.so`) | `32/32` PASS | PASS (callback + UDF block) | Cross-build verified | Linux x86-64 UBSan: `32/32` PASS (`0` findings) | Cross-built (`0` warnings) |

---

## Kill-Gate Measurements

| Gate | Target | Apple Silicon macOS (`a64-macos`) | ARM64 Linux (`a64-linux`) | Verdict |
| --- | --- | --- | --- | --- |
| Cold compile + load + call (100-cycle single kernel) | `< 15 ms` | `1.44 ms` median (`1.77 ms` p95) vs `166.88 ms` subprocess + `amfid` (`115.7x` faster) | `2.20 ms` median (`3.62 ms` p95) vs `3.76 ms` subprocess (`1.7x` faster) | PASS |
| Cold realistic analytical kernel (50,000 rows, 4-group agg) | `< 15 ms` | `2.58 ms` median (`1,916 B` blob) | `3.00 ms` median (`3,508 B` blob) | PASS |
| Cached `WJIT0001` blob reload + call (100 cycles) | `< 0.15 ms` | `0.0106 ms` (`10.6 us`, `1,491 B` blob) | `0.0112 ms` (`11.2 us`, `3,087 B` blob) | PASS |
| Disk writes during compile/load | `0` | `0` (pipes only, no temp files) | `0` (pipes only, no temp files) | PASS |
| File descriptor stability (100 cycles) | `0` leaks | `6 -> 6` (`0` leaks) | `7 -> 7` (`0` leaks) | PASS |
| Concurrent multi-thread compile/load (4 threads x 5) | `20/20` | `20/20` PASS | `20/20` PASS | PASS |
| Multi-threaded `std::thread` inside JIT memory | Exact output | `4` threads in `MAP_JIT` PASS + TLS key cleanup | `4` threads in W^X `mmap` PASS | PASS |
| Compile-time plugins (`re` DFA + `[[warpdb::udf]]` block) | PASS + blocked | PASS + blocked | PASS + blocked | PASS |
| Adversarial `WJIT0001` fuzzing (5 malformed/unresolved cases) | `5/5` rejected | `5/5` rejected cleanly | `5/5` rejected cleanly | PASS |
| Library footprint (`libwarpcc` shared / static) | Minimal | `57 KB` `.dylib` / `44 KB` `.a` | `75 KB` `.so` / `74 KB` `.a` | PASS |

---

## Bugs Caught and Fixed During Verification

1. **Zygote `libimage` fast-path bypass (`src/os/jit_server.h`):** Calling `Ftl::init_keywords()` before `fork()` left a non-empty interner, which caused `load_library_image()` to fall back to re-lexing standard headers from source on every child compile (`7.25 ms` median) and broke the `[[warpdb::udf]]` plugin check path. Removing that pre-`fork()` call restored pre-interned `libimage` loading, enabled all plugin checks inside the zygote, and reduced Apple Silicon cold compile+load+call latency from `7.25 ms` to `1.44 ms`.
2. **x86-64 PIE `ImageMark::Base` anchor relocation (`src/os/jit_blob.cpp`):** Live `linux/amd64` container testing caught `RelocKind::ImageMark` emitted by `x64/codegen.cpp::load_base` in `std::thread` runtime code when anchoring `ImageOff32` accesses. Lowering `ImageMark::Base` to a `WJIT_RELOC_X64_REL32` targeting `WJIT_SEG_CODE` offset `0` resolved `std_thread_jit_compile` and brought live `x64-linux` tests to `32/32` PASS.

---

## Known Limits in v0.1

- **Native x86-64 timing:** `x64-linux` functional correctness, `ctypes`, and UBSan (`32/32` PASS, `8.6 us` cached reload) were executed live under a `linux/amd64` QEMU TCG container (`129.06 ms` cold under software emulation); native bare-metal x86-64 cold compile latency has not yet been timed on physical x86-64 hardware.
- **C++ exceptions inside JIT modules:** `libwarpcc` compiles kernels with `-fno-exceptions` by default in v0.1; unwinding across host/JIT boundaries requires `.eh_frame` registration (`__register_frame`) and is deferred until needed.
- **Artifact scope:** `libwarpcc` v0.1 covers `a64-macos`, `a64-linux`, and `x64-linux`. Windows and WebAssembly targets are unchanged.

## Verdict

**GO.** Every kill-gate on Apple Silicon macOS and ARM64 Linux beat its target by 5x to 14x, live `x64-linux` passed all 32 checks and UBSan with zero findings, upstream compiler core diffs remain strictly zero, and `libwarpcc` v0.1 is ready to serve as the shared execution substrate for WarpDB v2.0 and `pg_warp`.
