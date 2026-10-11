# Device build and NativeBridge (M5)

How the ARM64 translator runs inside Android: as the system's NativeBridge,
the library ART uses to load `arm64-v8a` app libraries on an x86-64 device.

## Pieces

Host side (x86-64, built here with the NDK):

| File | What |
|---|---|
| `libberberis_arm64.so` | The NativeBridge: exports `NativeBridgeItf` (upstream `native_bridge/native_bridge.cc`, callbacks v8, accepts runtime versions 2-8; Android 11 uses v6). Contains our ARM64 interpreter and runtime, upstream's guest loader, JNI and NativeActivity trampolines, built for the ARM64 guest |
| `libberberis_exec_region.so` | Upstream's ELF-backed code region for host↔guest function wrappers (so unwinders see that code); loaded from `/system/lib64` by absolute path |
| `libberberis_proxy_<lib>.so` | Host halves of the proxied NDK libraries (libc, EGL, GLESv1/2/3, OpenSLES, OpenMAXAL, aaudio, amidi, android, binder_ndk, jnigraphics, mediandk, nativehelper, nativewindow, neuralnetworks, webviewchromium_plat_support). Sources: `native_bridge_support/android_api/<lib>/proxy`. libandroid_runtime too (its one frameworks/base declaration comes from a shim header; Unity needs it). Not yet: libvulkan (generated header from a Go tool), libcamera2ndk (struct-size checks follow API 30 headers) |

Guest side (arm64, `native_bridge_support` layout): `/system/bin/arm64/linker64`
(guest bionic linker), `/system/bin/arm64/app_process64`,
`/system/lib64/arm64/libnative_bridge_vdso.so`, the guest bionic `libc.so`,
original guest libraries (libm, libdl, liblog, libz, libc++, ...) and guest
stub libraries (libEGL, libGLESv2, ...), whose functions trampoline to the
host halves above by name through the vdso's `native_bridge_intercept_symbol`.

We don't build the guest side yet. The Android 11 emulator image
(`sdk_gphone_x86_64`) ships one built from `native_bridge_support` for its own
translator, and it speaks the same protocol; we use it for development.
Images without it need our own guest side, built from AOSP bionic and
`native_bridge_support` (later step).

## Build

```bash
NDK=~/Android/Sdk/ndk/29.0.14206865
cmake -S . -B ~/build/serein-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=30
ninja -C ~/build/serein-android bb_arm64_device
```

`cmake/android.cmake` is the device flavour: the device's liblog, the same
libbase subset, `cmake/generated/android_x86_64.cmake` (upstream's
guest-agnostic modules, generated with `bp2cmake.py --variant android`), and
`src/arm64` without host tests. Notes:

- `libdl_android` (namespace functions) is platform-only: we link against a
  stub (`src/arm64/device/libdl_android_stub.c`); the device provides it, and
  ART's linker namespace links `default` with `allow_all_shared_libs`.
- `libprocinfo/process_map.h` is vendored (header only).
- Proxies calling APIs newer than 30 compile with
  `__ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__`; platform-only exports the NDK
  stubs lack (`malloc_iterate`, GLES `KHR_debug`, `JNI_CreateJavaVM`) link
  with `-z undefs` and resolve against the device.
- The libc proxy includes bionic's private `pthread_internal.h` only for
  `pthread_attr_t`; a shim (`src/arm64/device/bionic_shims`) maps it to `<pthread.h>`.
- Guest `setjmp`/`longjmp` are host thunks in the libc proxy; their ARM64 half
  is `guest_os_primitives/guest_setjmp.cc` (callee-saved x19-x30, SP, d8-d15).

## Deployment on the Android 11 emulator (development)

Setting up the emulator itself (SDK, system image, AVD, start options):
[getting-started.md](getting-started.md#6-the-android-11-emulator).

`tools/device/avd_install.sh [build_dir]` installs onto a rooted (userdebug)
`sdk_gphone_x86_64` Android 11 image whose `ro.dalvik.vm.native.bridge` is
`libndk_translation.so`, without changing the system image (a reboot restores
it):

1. `setenforce 0` (our files carry `/data`/`tmpfs` labels);
2. our libraries go to a tmpfs (`/mnt/berberis`), with
   `libndk_translation.so -> libberberis_arm64.so`; overlayfs doesn't accept
   `/data` as a layer;
3. the tmpfs is overlaid on `/system/lib64` in **init's** mount namespace
   (adb's): zygote unshares a copy of it each time it starts, and ART's
   linker namespace only permits `/system/lib64`. Re-installing lazily
   unmounts the previous layers;
4. `stop && start` restarts the framework.

**SELinux must stay permissive.** The install script sets it, and serein has
only been run that way. The logs contain `avc: denied { open }` for a memfd
named `cpuinfo` from an `untrusted_app` process (the denial is only logged
because the device is permissive; the memfd's creator wasn't traced). Under
enforcing SELinux that open would fail. Enforcing mode isn't supported yet.

`tools/device/avd_uninstall.sh` removes the overlay and restarts the
framework, which brings back the image's own translator (useful as a
reference).

`logcat` then shows `I berberis: Initialized Berberis (aarch64)` when an app
with ARM64 libraries starts.

## JNI test app

[`tests/device/jni_test`](../tests/device/jni_test): an APK whose only
native library is `arm64-v8a` (built without Gradle by `build.sh`: NDK,
`javac`, `d8`, `aapt2`, `apksigner`); `run.sh` installs and runs it and
prints the checks. Status (2026-10-09, Android 11 emulator): **8/8 pass**:
`RegisterNatives` from `JNI_OnLoad`, a `Java_`-named method found through the
bridge, strings and arrays, FP math, calls back into Java, 8 native threads
attaching to the VM, and native-only checks (malloc, C++ containers and
exceptions, `setjmp`/`longjmp`, a guest signal handler, syscalls, and a
host function's narrow result filling `x0`, linker namespaces (a public
library loads, a private one doesn't), and the linker as introspecting code
sees it).

Found on the way: ART before Android 14 registers `RegisterNatives` function
pointers as they are (newer ART asks the bridge, callback v8), so our copy of
upstream's `jni/jni_trampolines.cc` (`src/arm64/jni/`) wraps guest pointers
itself.

**Narrow results of host functions** (2026-10-09). A host function returning
`bool`, `jboolean`, `char`, `short` or `int` sets only the low bits of `rax`.
Upstream's trampolines stored just those bytes into `x0`, so the rest of `x0`
kept the first argument, e.g. `ExceptionCheck` returned `0x7df96c921700` for
`false` (the `JNIEnv*` with its low byte cleared). AAPCS64 leaves those bits
unspecified, but compilers always write the whole of `w0`, and some code
relies on that: Rust compares all of `w0` for a `bool`. Our copy of
`guest_abi/arm64/.../guest_params_arch.h` (`src/arm64/guest_abi/include`,
ahead of upstream's on the include path) zero-extends narrow integer results
into the whole register, for the libc/EGL/... proxies and JNI alike. Tests:
`NarrowResult.*` in `arm64_guest_abi`, and `narrow-return` in the JNI app.
The image's own bridge fails that check.

**Per-thread JNIEnv tables survive thread exit** (2026-10-09). FGO began
crashing on most launches in `ToGuestJNIEnv`, called from the
`AttachCurrentThread` trampoline, with garbage (ARM64 instruction bytes) in
a node of the per-thread JNIEnv map. Upstream keeps those tables in C++
`thread_local` objects. bionic's `pthread_exit` runs C++ `thread_local`
destructors before pthread key destructors, and a guest key destructor
(an engine's per-thread cleanup) then called `AttachCurrentThread`: the
lookup walked a destroyed map whose nodes had been freed and reused. Found by
recording each thread's own insertions: the crashing thread's map held an
entry its (already destroyed) record list didn't. How often the freed
memory was reused in time depended on heap layout, so translator changes
that only altered allocation sizes (`8f03aba`) made it frequent, and
bisecting by feature was misleading. Our copy of `jni_trampolines.cc` keeps
the tables in a heap object behind a trivially destructible `thread_local`
pointer, never destroyed (a few hundred bytes per thread). FGO: 0 crashes in
4 launches, from ~70%.

**The dynamic linker as guest code sees it** (2026-10-09). Inline-hook
engines (xDL, ShadowHook) take the linker's path from `dl_iterate_phdr` and
reopen the file to read its symbols; anti-tamper and device-ID SDKs find the
linker's base by its canonical path in `/proc/self/maps`. Before the fix, on
the AVD:

```
phdr /system/bin/linker64 x86_64            (a symlink to the host linker)
maps /system/bin/arm64/linker64 aarch64     (the guest linker)
maps /apex/com.android.runtime/bin/linker64 x86_64
```

Now (`proc_emulation_arm64.cc`, enabled by the guest loader's
`SetGuestLinkerPath`): a read-only guest open of the host linker (any path
naming that file) opens the guest linker, and the guest's `/proc/self/maps`
(also `/proc/<pid>/maps`) is a snapshot in which the host linker's lines are
left out and the guest linker's carry the canonical path. Every path then
leads to the AArch64 linker. The JNI app's `linker` check covers it; tests
`GuestMaps.*` in `arm64_kernel_api`.

## Real app: Fate/Grand Order (Unity 6, IL2CPP, arm64-only)

Status (2026-10-09): with the lite translator (default; [jit.md](jit.md))
the title screen comes up **~64 s** after launch (83 s before the SIMD&FP templates). Under the interpreter alone
it **reaches the title screen** ("Touch Screen", Ver.
2.93.0), rendered correctly, about 50 min after launch on the AVD including
the first-run data download (download screen after ~16 min). The long
"frozen" phases are real work, made slow by the interpreter: e.g. ~3 min in
a DEFLATE decompressor written in C# (IL2CPP code in libil2cpp) right after
`DataServerFolderName`, with no syscalls and the render thread idle. The image's own `libndk_translation` crashes the
same APK early (SIGILL in libunity).

The earlier black screen was the guest's view of the CPU, not threading:

- Guest `open("/proc/cpuinfo")` failed. Upstream's
  `TryTranslateProcCpuinfoPath` redirects it to `/system/etc/cpuinfo.arm64.txt`,
  which stock images lack. Unity counts `processor` lines, got `Cores = 0`,
  and its job system then waited forever on a job fence (UnityMain in
  FUTEX_WAIT after ~85 s of CPU). `proc_emulation_arm64.cc` now serves a
  generated arm64 cpuinfo (format of Linux `arch/arm64/kernel/cpuinfo.c`: one
  block per online CPU, our HWCAPs and MIDR) and the guest's own auxv for
  `/proc/self/auxv`.
- `uname` reports `aarch64` (was the host's `x86_64`); the guest auxv has
  `AT_PLATFORM` "aarch64". qemu agrees on both.
- Unity still logs `CPU = x86-64 SSE3 ...`; that string doesn't come from
  any of the above (open question, apparently cosmetic).

Debugging aids: `adb shell setprop debug.berberis.trace 1` (or
`BERBERIS_TRACE=1`) logs every guest futex (pc, lr, sp, args, timeout, and
the frame-pointer chain of waiters), rt_sigaction (with the host's resulting
action) and guest signal delivery
(`src/arm64/runtime_primitives/include/berberis/runtime_primitives/arm64/debug_trace.h`).
For busy (not blocked) threads, `adb shell setprop debug.berberis.sample <ms>`
(or `BERBERIS_SAMPLE=<ms>`) logs every <ms> the guest PC and LR of each
thread whose PC moved (`pc_sampler.h`); map PCs to libraries with the
process's /proc/<pid>/maps. Unity is built without frame pointers; scan the stuck thread's stack via
`/proc/<pid>/mem` from the logged sp instead. Note that Linux returns EINTR
for a FUTEX_WAIT with a timeout interrupted by any handler, SA_RESTART or not
(IL2CPP's Boehm GC signals cause many of these; they are expected).

### FGO in play (2026-10-09)

- **First-run download needs Google Play Services** (2026-10-10): on an image
  without them, the download dialog shows a black screen and the log shows
  `ArgumentException ... Key: game.now_state`; see
  [apps.md](apps.md#real-app-pitfalls-to-check), pitfall 13.

- The first tutorial plays through normally with the lite translator.
- **Noble Phantasm cut-ins were black under `-gpu swiftshader_indirect`** and
  render correctly under `-gpu host`, which in WSLg means Mesa llvmpipe
  (guest GLES 3.1). The game logic and audio ran in both cases, so it's an
  emulator renderer limitation, not translation. Start the AVD with
  `-gpu host` for games.
- Where the time goes during battle (llvmpipe, KVM, 4 vCPUs): the emulator
  process uses ~7 host cores, mostly software GL rendering. The game's
  guest threads use ~1.9 cores (UnityMain 77%, Gfx worker 51%, job workers
  59%). Sampler: of ~4300 samples, ~1600 are in game code (libunity,
  libil2cpp, CRI), the rest in syscalls (futex), GC suspension and GL calls
  (host renderer). Hot game code is integer code (templated), partly
  Unity's debug logging (`__cxa_demangle` for stack traces). On a host with
  a real GPU (e.g. the emulator running on Windows) graphics cost should
  mostly disappear.
- **Real GPU under WSLg (2026-10-09).** Mesa in WSLg defaulted to llvmpipe
  although its D3D12 driver works (RTX 3080 Ti here): with
  `GALLIUM_DRIVER=d3d12` the emulator renders on the GPU and its process
  uses ~1.1–4.4 host cores instead of ~7, leaving the CPU to the game's
  translated threads. FGO resumed its tutorial battle ~86 s after launch,
  rendering correctly. Translation speed is now what limits the game (M8).
