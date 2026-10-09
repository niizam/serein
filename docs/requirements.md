# Requirements

What serein must do to run ARM apps on **Android 11 (API 30), x86_64**
through Android's NativeBridge mechanism. Requirements come from public
interfaces: AOSP, Linux and the Arm architecture.

Priority: **P0** = required to run any ARM app, **P1** = required for broad app
compatibility, **P2** = nice to have.

## 1. Android integration

| ID | Requirement | Pri |
|---|---|---|
| A1 | Ship `lib64/<name>.so` (ARM64 guest) and `lib/<name>.so` (ARM32 guest), each exporting `NativeBridgeItf`. | P0 |
| A2 | Implement NativeBridge callbacks **v6** semantics (`initialize` … `preZygoteFork`). Android 11's libnativebridge gates each feature with `isCompatibleWith(v)`, for v = 2 (signal) through 3 (namespaces), 4 (vendor ns), 5 (runtime ns) and 6 (pre-zygote-fork), so it must return true for 2–6. Extra v7/v8 slots are allowed but unused on API 30. | P0 |
| A3 | Implement namespace callbacks (`initAnonymousNamespace`, `createNamespace`, `linkNamespaces`, `loadLibraryExt`, `getVendorNamespace`, `getExportedNamespace`). Android 11 classloader namespaces depend on them. | P0 |
| A4 | `getTrampoline(handle, name, shorty, len)` returns host-callable trampolines for JNI functions (`JNI_OnLoad`, `Java_*`, `RegisterNatives` targets), converting the x86 JNI calling convention to the ARM AAPCS. | P0 |
| A5 | `getSignalHandler` / guest signal delivery: apps install ARM signal handlers (crash reporters, Unity, Mono). | P1 |
| A6 | Work with the standard build.prop keys (`ro.dalvik.vm.native.bridge`, `ro.dalvik.vm.isa.arm*`, `ro.enable.native.bridge.exec*`, ABI lists). | P0 |
| A7 | Standalone executables registered through binfmt_misc with the `P` flag. Invocation: `<interp> <guest-path> <argv0> [args...]`. Used by `ro.enable.native.bridge.exec`. | P1 |
| A8 | Must run on Android 11 bionic. Use only symbols present in API-30 `libc`/`libdl`/`libdl_android`. | P0 |

## 2. Guest CPU

### ARM64 (A64)

The target profile is ARMv8.0-A plus the extensions that Android ARM64 code
commonly relies on: AES, PMULL, SHA1, SHA2, CRC32, LSE atomics and LDAPR.

| ID | Requirement | Pri |
|---|---|---|
| C1 | ARMv8.0-A integer, branch, load/store (incl. exclusives and acquire/release), system hints. | P0 |
| C2 | FP and AdvSIMD (NEON), bit-exact with Arm semantics: rounding modes, NaN propagation, FPCR/FPSR flags, `FZ`, default-NaN. | P0 |
| C3 | AES, PMULL, SHA1, SHA2, CRC32: used by BoringSSL and zlib fast paths. | P1 |
| C4 | LSE atomics and LDAPR. | P1 |
| C5 | Unsupported encodings raise `SIGILL` at the right PC, never silently mis-execute. | P0 |
| C6 | Report a feature set consistent with what is implemented, via `AT_HWCAP` and an emulated `/proc/cpuinfo`: `fp asimd aes pmull sha1 sha2 crc32 atomics`. | P1 |
| C7 | Memory ordering: guest acquire/release and barriers must be correct on x86-TSO. Fairly cheap: TSO is stronger than Arm, except for store-load ordering. | P0 |
| C8 | Self-modifying and JIT-generated guest code (Mono, LuaJIT, V8-in-app) is detected and invalidated: `__clear_cache`, `mprotect`, write-protect tracking. | P1 |
| C9 | Optional extensions beyond the profile: RDM, dot product, FP16, JSCVT. | P2 |

### ARM32 (A32/T32)

| ID | Requirement | Pri |
|---|---|---|
| C10 | ARMv7-A ARM and Thumb-2, conditional execution, interworking. | P1 |
| C11 | VFPv3/VFPv4, NEON, IDIV; crypto and CRC. | P1 |
| C12 | `armeabi` (ARMv5TE) compatibility for very old apps. | P2 |

## 3. Guest OS environment

| ID | Requirement | Pri |
|---|---|---|
| K1 | Syscall translation from the arm64/arm syscall ABI to x86_64: numbers, struct layouts (`stat`, `epoll_event`, `sigaction`, `ucontext`), and `ioctl` pass-through for common devices. | P0 |
| K2 | Threads: `clone` creates a new guest thread with its own guest stack and TLS (`TPIDR_EL0` / `TPIDRURO`). | P0 |
| K3 | Signals: asynchronous delivery at safe points, synchronous faults mapped to the guest PC, guest `ucontext` with ARM register layout, `sigreturn`. | P1 |
| K4 | `/proc/self/maps`, `/proc/cpuinfo`, `/proc/self/exe`, `/proc/self/auxv` show guest-consistent views. Anti-cheat, crash reporters and engines (Unity counts cores from `/proc/cpuinfo`) read these. | P1 |
| K5 | `vdso`-style fast paths for `clock_gettime` and `gettimeofday` (games call them per frame). | P2 |

## 4. Libraries

| ID | Requirement | Pri |
|---|---|---|
| L1 | Load ARM guest libraries with a guest dynamic linker, using the ARM AOSP builds in `system/lib{,64}/arm{,64}/` and `system/bin/arm{,64}/linker{,64}` (from `native_bridge_support`). | P0 |
| L2 | Proxy the public NDK libraries to host x86 implementations: `libc` (parts), `libEGL`, `libGLESv1_CM/v2/v3`, `libvulkan`, `libandroid`, `libaaudio`, `libOpenSLES`, `libOpenMAXAL`, `libmediandk`, `libcamera2ndk`, `libnativewindow`, `libjnigraphics`, `libneuralnetworks`, `libbinder_ndk`, `libamidi`, `libnativehelper`, `libandroid_runtime`, `libwebviewchromium_plat_support`. | P0 |
| L3 | Callbacks from host to guest: function pointers passed to host APIs (GL debug callbacks, AAudio data callbacks, `pthread_create`, `qsort`, Vulkan allocators) need reverse trampolines. | P0 |
| L4 | Private platform libraries (`libcutils`, `libutils`, `libbinder`, `libhwui`, `libssl`, ICU, …): either proxy them or run the ARM AOSP builds as guest code. Apps targeting API ≥ 24 cannot link them anyway. | P2 |

## 5. Quality bars

| ID | Requirement |
|---|---|
| Q1 | Correctness is checked by differential testing against **qemu-user** (runs natively on x86-64 Linux); see [dev-environment.md](dev-environment.md). |
| Q2 | No crash on unknown input. An unimplemented feature becomes a guest-visible `SIGILL`/`ENOSYS` plus a log line. |
| Q3 | Performance: CPU-bound code within a small factor of native, which needs a JIT (an interpreter alone is ~20–100× slower than native); see [jit.md](jit.md). |
