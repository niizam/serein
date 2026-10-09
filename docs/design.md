# Design

serein is an open-source ARM→x86 native bridge for Android 11 x86_64,
meeting [requirements.md](requirements.md). It extends AOSP's Berberis binary
translator (Apache-2.0) with ARM guests; the semantics come from public
specifications (the Arm Architecture Reference Manual, Linux and AOSP
sources), and qemu-user serves as a black-box test oracle.

## 1. Key decision: build on Berberis, not from scratch

AOSP ships two Apache-2.0 projects that together are most of a native bridge:

| Repo | What it gives us |
|---|---|
| [`frameworks/libs/binary_translation`](https://android.googlesource.com/platform/frameworks/libs/binary_translation) ("Berberis", ~137k lines) | NativeBridge v2–v8 glue, guest loader driving a guest `linker64`, JNI trampolines, x86-64/x86-32 assembler and backend, interpreter and two-tier JIT framework (lite translator + heavy optimizer), translation cache, guest threads and signals, syscall translation framework, `program_runner` incl. a **binfmt_misc entry point**, host-side unit tests. Production-used for riscv64 guests. |
| [`frameworks/libs/native_bridge_support`](https://android.googlesource.com/platform/frameworks/libs/native_bridge_support) | ARM and ARM64 **guest-side proxy libraries** for 20 NDK libs, API JSON descriptions (~4.8k functions), generated arm/arm64→x86/x86_64 trampolines, the ARM64 `CPUState` layout, ARM/ARM64 vdso stubs. |

Berberis already contains **ARM guest scaffolding** that is not wired to any
decoder: `guest_state/arm{,64}`, `guest_abi/arm{,64}` (~3.3k lines of calling-convention
code), `code_gen_lib/arm64_to_x86_64`, `code_gen_lib/arm_to_x86_32`, and
`tests/ndk_program_tests/arm{,64}`. That makes an ARM front-end an
*extension* of a working system, not a new system.

Measured from the clone at upstream `a88c2a7a` (2025-03-27):

| Component | riscv64 (exists) | arm64 (written here) |
|---|---|---|
| decoder | 3.6k lines | **new** (A64 encoding space is larger) |
| interpreter semantics | 15.8k | **new** (NEON dominates) |
| intrinsics (FP/SIMD helpers) | 13.2k | own bit-exact FP core instead |
| lite translator (JIT tier 1) | 3.3k | **new** |
| heavy optimizer (JIT tier 2) | 3.4k | later / optional |
| kernel_api (syscalls) | 4.0k | **new**; arm64 ≈ generic syscall table, close to riscv64 |
| guest_os_primitives | 6.6k | small arch hooks (signal frames, TLS register) |
| guest_loader / native_bridge / runtime | 4.3k | small arch-specific parts |
| guest_state, guest_abi | — | **exists** |
| proxy libraries + trampolines | — | **exists** (native_bridge_support) |

Alternatives considered:

- *From scratch:* months spent re-creating the loader, JNI, trampolines, signals and the
  NativeBridge plumbing that Berberis already does correctly.
- *QEMU TCG as the engine:* user-mode only, no NativeBridge or JNI integration.
  Fine as a test oracle, wrong as a product base.

## 2. Architecture

```
            Android 11 runtime (x86_64, zygote64_32)
                   │ dlopen(ro.dalvik.vm.native.bridge)
                   ▼
  libberberis_arm64.so  ── NativeBridgeItf (v6..v8) ─────────────────────┐
     native_bridge/        initialize, loadLibraryExt, getTrampoline, ns… │
     guest_loader/  ──► loads /system/bin/arm64/linker64 (guest)          │
     runtime/             ├─ guest dlopen of app .so (ARM64)              │
       translation cache  ├─ guest system libs: system/lib64/arm64/*.so   │
       dispatcher         └─ proxy libs (ARM stubs) ──► trampolines ──► host x86_64 libs
     decoder/arm64   ──► interpreter/arm64   (tier 0, correctness reference)
                     └─► lite_translator/arm64 (tier 1 JIT, docs/jit.md)
     kernel_api/arm64     syscall ABI translation, guest /proc views
     guest_os_primitives  threads, guest signals, TLS
  binfmt interpreter: berberis_program_runner_binfmt_misc_arm64
```

The ARM32 build (`libberberis_arm.so`, x86 host) will mirror this with
`decoder/arm` (A32 + T32) and `*_to_x86_32` backends.

### 2.1 Decoder

- One decoder template parameterised on a *consumer*, following Berberis's
  riscv64 design. The interpreter and the lite translator consume the same
  decode, which keeps the tiers consistent by construction.
- Source of truth: the Arm Architecture Reference Manual.
- Scope: [requirements C1–C5](requirements.md#arm64-a64). Unknown encodings
  produce `Undefined()`, which becomes a guest `SIGILL`.

### 2.2 Execution tiers

1. **Interpreter**: simplest correct implementation, the reference for every
   later tier.
2. **Lite translator**: per-region JIT to x86-64 using Berberis's assembler and
   `code_gen_lib`; calls the interpreter's semantics for anything without a
   template ([jit.md](jit.md)).
3. **Heavy optimizer**: hot-region optimizing JIT, when profiling shows the
   need.

### 2.3 FP/SIMD semantics

The NEON and FP corner cases (NaN propagation, `FPCR.{FZ,DN,RMode}`, saturation
flags) are where translators usually go wrong. So:

- Each operation is implemented once with exact Arm semantics in a software
  FP core (`fp_arm64.cc`, from the Arm pseudocode); this is the reference.
- Host SSE/FMA fast paths run only where they are provably bit-identical
  (default FPCR, no special values), checked by differential tests.

### 2.4 Library strategy

- **Public NDK libraries:** the `native_bridge_support` proxies, as-is (L2).
- **Everything else:** the ARM guest builds in `system/lib64/arm64/` (L1, L4).
- **Guest linker and libc:** the AOSP ARM builds from `native_bridge_support`
  (`system/bin/arm64/linker64`, `system/lib64/arm64/libc.so`).

## 3. Build strategy

Berberis builds with Soong inside a full AOSP checkout. That checkout is ~400 GB
and wants ≥ 32 GB of RAM; AOSP `main` also targets newer Android than API 30.
So:

- **Standalone CMake build** of the Berberis subset we use, vendored under
  `third_party/berberis` (upstream commit pinned, unmodified; our changes live
  in `src/`). CMake is generated from `Android.bp` ([build.md](build.md)).
- Two build flavours:
  - **host** (Linux glibc, x86-64): decoder, interpreter, translator,
    kernel_api and `program_runner`. Runs static ARM binaries directly on
    WSL2. This is the main development loop.
  - **device** (Android NDK, `x86_64`, API 30): the NativeBridge library, the
    exec region and the host-side proxy libraries ([device.md](device.md)).

## 4. Testing strategy

1. **Instruction-level differential fuzzing** against `qemu-aarch64`: random
   instruction blocks plus edge-case operands from a known initial state,
   comparing final state, memory and signals. Where qemu deviates from Linux
   or the Arm ARM, the spec decides and the case is documented.
2. **Self-tests** with golden output from qemu (`insn_selftest`,
   `fp_selftest`), and **program tests** (`tests/m3/`: threads, signals,
   faults, mmap, futexes, file I/O, processes).
3. **Benchmarks:** `tests/bench/cpu_bench.c`.
4. **On-device tests:** a JNI test APK and real apps on the Android 11
   emulator via adb.

## 5. Decisions

| # | Question | Decision |
|---|---|---|
| D1 | ARM64 first or ARM32 first? | **ARM64 first**, and ARM64 speed before ARM32 ([roadmap.md](roadmap.md)). Modern apps ship arm64-v8a, and Berberis's design is 64-bit-first. |
| D2 | Vendor Berberis (fork) or keep patches upstreamable? | Vendor unmodified; our code and copies of changed upstream files live in `src/`. |
| D3 | Project name and license | **serein**, GPL-3.0-or-later for our code; vendored third-party code keeps its own licenses (Apache-2.0 for AOSP). |
| D4 | Proxy private platform libraries? | Not initially; data-driven later. |
| D5 | Generate the A64 decoder from Arm's XML, or hand-write it? | Hand-written from the Arm ARM, checked by unit tests, self-tests and fuzzing. |
