# Roadmap

Milestones in dependency order. Each one has a concrete exit criterion that can
be checked with the tools in [dev-environment.md](dev-environment.md). Sizes are
relative (S/M/L/XL), not calendar estimates.

| # | Milestone | Size | Exit criterion | Status |
|---|---|---|---|---|
| M0 | Research, dev environment, docs | M | This `docs/` set; qemu runs ARM probes on WSL2 | **done** |
| M1 | Standalone host build of Berberis core | L | `cmake` + `ninja` builds `base`, `assembler`, `guest_state/arm64`, `guest_abi/arm64` and their unit tests on Linux; upstream riscv64 `program_runner` runs its hello-world | **done**: 109 modules build via generated CMake; 1,050/1,063 upstream host tests pass; riscv64 runner runs the smoke program; ARM64 guest_state tests pass ([build.md](build.md)) |
| M2 | A64 decoder + interpreter, integer subset | L | Static aarch64 `hello` (glibc) prints and exits 42 under `berberis_program_runner_arm64` | **done**: integer ISA + LSE + SIMD&FP subset, syscall layer; `smoke_arm64_glibc_hello` and a 414-form differential self-test identical to qemu ([arm64-port.md](arm64-port.md)) |
| M3 | kernel_api/arm64 + threads + signals (host) | L | Static test suite (pthreads, signals, mmap, futex, file I/O) matches qemu | **done**: full runtime, threads, signals, faults; 7 test programs (`tests/m3/`) match qemu except where qemu deviates from the kernel (documented) |
| M4 | Full A64 target profile | XL | Differential fuzzer: no unexplained divergences vs qemu over 10⁸ instructions for every implemented class | **done**: the whole target profile ([requirements.md](requirements.md#arm64-a64)); ≥10⁸ fuzzed instructions per class (22 classes) with no unexplained divergence from qemu |
| M5 | Device build + NativeBridge on Android 11 x86_64 | L | NDK build of `libberberis_arm64.so` + proxies installed; JNI test APK (`arm64-v8a` only) launches and passes | **done** on the Android 11 emulator (JNI test APK, 7/7 when M5 closed, 8/8 now; a Unity 6 game runs) ([device.md](device.md)) |
| M6 | Lite translator (JIT tier 1) | XL | Same test suites pass with the JIT on; `tests/bench/cpu_bench.c` within 4× of native x86-64 | **done** (2026-10-09): on by default; all host tests, fuzzer and JNI APK pass with it; cpu_bench 0.138 s = 3.5× native (interpreter 4.6 s); FGO title screen in ~64 s ([jit.md](jit.md)) |
| M7 | Real-app compatibility pass | L | List of target apps/games runs; gaps triaged into issues | **in progress**: [apps.md](apps.md) (FGO, the target app, plays; Epic Seven reached its login screen and was then dropped) |
| M8 | ARM64 performance work (heavy optimizer, register caching, vdso, …) | XL | `cpu_bench` within 2× of native x86-64; game workloads profiled | **in progress**: `cpu_bench` ~1.5× native (criterion met), FGO profiled; polishing continues ([plan](#m8-plan-started-2026-10-09)) |
| M9 | ARM32 guest (A32/T32, VFP/NEON) | XL | M2–M5 equivalents for `armeabi-v7a` | todo |
| M10 | Android 12 (API 31/32) | M | JNI test APK and the M7 app list pass on an Android 12 x86_64 emulator image | maybe, after M9 |

Priorities (2026-10-10): ARM64 compatibility on Android 11 first, then ARM32,
then possibly Android 12. Open choice: keep polishing M8 (its plan still has
step 4, kernel time, and step 5, the optimizing tier, undecided) or move to
M9 (ARM32) now.

ARM64 speed comes before ARM32 (decided 2026-10-09): apps run correctly under
the interpreter but far too slowly to use (see the M5 summary), and the
translator and optimizer built for ARM64 are reused by the ARM32 guest.

## M2 summary (done 2026-10-08)

`src/arm64/`: decoder (integer, LSE, SIMD&FP subset), interpreter, runtime
primitives (UndefinedInsn, exclusive monitor), `kernel_api/arm64` (generated
syscall tables + upstream shared emulation), `berberis_program_runner_arm64`
(static executables). Tests: unit tests per module, `smoke_arm64_hello`,
`smoke_arm64_glibc_hello`, and `smoke_arm64_insn_selftest` (414 instruction
forms, ≈801k cases, identical to qemu-aarch64). Details: [arm64-port.md](arm64-port.md).

## M3 summary (done 2026-10-08)

- Full upstream runtime for the ARM64 guest: dispatcher, translation cache
  (interpret-only translator), host entries, guest threads, signal queue,
  `GuestCall`/`RunGuestCall`, function wrappers (`code_gen_lib`). Our pieces:
  translator front end, `RunGuestCall`, AAPCS64 virtual call frame, arm64
  signal frame and `sigaction`, `ProcessGuestSignal`, clone wrapper
  ([arm64-port.md §8](arm64-port.md#8-runtime-threads-and-signals)).
- Fixes over upstream behaviour: guest threads on host pthreads (shared host
  TLS deadlocks on a glibc host), vfork keeps LR, `SA_RESETHAND` and
  `uc_sigmask` as on the kernel.
- Faults: guest `SIGSEGV` from interpreter accesses (recovery code + probes for
  atomics), `SIGILL`/`SIGTRAP`/`SIGBUS` with kernel `si_code`s, alignment
  faults for exclusives/atomics and the PC.
- Tests: `tests/m3/` (`threads`, `signals`, `faults`, `mmap`, `futex`,
  `fileio`, `process`), each also checked under qemu, and upstream
  `guest_abi/arm64` unit tests (`arm64_guest_abi`). qemu's divergences from the kernel are
  listed in [arm64-port.md §6](arm64-port.md#6-testing).

Known limitations carried forward (arm64-port.md §8): fork while another
thread holds a runtime lock can deadlock the child; runtime allocations can
land in guest address-space holes; signal handlers that run during a syscall
see the `svc` PC; guest `SIGABRT` handlers are refused (upstream); no SP
alignment checking (qemu doesn't have it either).

## M4 summary (done 2026-10-09)

- Software FP core `fp_arm64.{h,cc}` from the Arm pseudocode: bit-exact
  results and FPSR flags for FPCR RMode/FZ/DN/AHP; unit-tested against the
  host FPU in all rounding modes.
- Decoder and interpreter for the rest of the target profile: scalar FP,
  Advanced SIMD FP and integer (saturating, rounding, doubling, by element,
  PMUL/PMULL), AES, SHA1, SHA2. Outside-profile encodings stay UNDEFINED.
- `AT_HWCAP` = the profile's set (`fp asimd aes pmull sha1 sha2 crc32 atomics`);
  upstream's two FSUB `guest_abi` tests enabled.
- Tests: `smoke_arm64_fp_selftest` (245 FP forms × 34² operands × 6 FPCR
  settings) and the extended `smoke_arm64_insn_selftest` (510 forms), both
  identical to qemu-aarch64.
- Differential fuzzer `tools/fuzz/` (22 classes; explained divergences in
  [arm64-port.md](arm64-port.md#differential-fuzzing-m4)). It found, and we
  fixed: a double signal for faulting pairs, missing TBI, `SI_KERNEL` for
  non-canonical addresses, partial writes of faulting multi-part stores.
- **Exit criterion met.** Campaign (`tools/fuzz/campaign.sh`, 815 shards of
  2×10⁶ iterations, ~7 h on 14 cores): every class executed ≥ 1.0×10⁸
  instructions (2.2×10⁹ in total) with no unexplained divergence from qemu.
  35 of ~163,000 chunks, all in load/store classes, varied between our own
  runs (a computed address inside the runtime's code pool: shared address
  space, see arm64-port.md).
- Speed: `RelWithDebInfo` by default (was `-O0`), and the interpret entry
  runs instructions (following branches) before re-dispatching.

Known limitations carried forward: guest and host share the address space
(the runtime's code pool and heap are reachable by wild guest pointers; a
reserved arena would fix it, M5/M7); a faulting load leaves its destination
registers and a faulting store its memory unchanged (Arm allows either);
should-be-one fields are executed as their canonical form, not UNDEFINED.

## M5 summary (2026-10-09)

- Device build with NDK r29 for x86_64 bionic, API 30 (`cmake/android.cmake`,
  [build.md](build.md)): `libberberis_arm64.so` (NativeBridge v6 interface),
  `libberberis_exec_region.so`, 18 proxy libraries; guest loader and JNI
  trampolines from upstream with arm64 parts in `src/arm64/`.
- Test device: the stock Android 11 emulator image (`sdk_gphone_x86_64`),
  whose `native_bridge_support` guest userland is protocol-compatible.
  `tools/device/avd_install.sh` overlays our library as
  `libndk_translation.so` without touching the image
  ([device.md](device.md)).
- **Exit criterion met on the AVD**: the `arm64-v8a`-only JNI test APK passes
  7/7 (JNI calls both ways, `RegisterNatives`, threads, signals, setjmp,
  C++ exceptions, the Boehm GC stop protocol, CPU count, `uname`,
  `/proc/cpuinfo`, `/proc/self/auxv`).
- Real app: Fate/Grand Order (Unity 6000.0, IL2CPP, arm64-only), which the
  image's own `libndk_translation` crashes with SIGILL, starts, downloads its
  data and reaches its title screen (~50 min on first run). Fixes it needed: guest `RegisterNatives`
  wrapping (pre-Android-14 ART), the signal frame on the guest stack, and the
  guest's own `/proc/cpuinfo`, `/proc/self/auxv`, `uname` machine and
  `AT_PLATFORM` (Unity counted 0 cores and its job system hung).
- Debugging aids: `debug.berberis.trace` (futex/signal tracing) and
  `debug.berberis.sample` (guest PC sampler).
- Pending: proxies for `libvulkan` and `libcamera2ndk`; images without the
  `native_bridge_support` guest userland need ours, built from its sources.

**Speed is now the blocker.** FGO needs ~16 min to reach its download screen
(about 3 min of that in a C# inflate loop), and online games risk server
timeouts. `tests/bench/cpu_bench.c` (CRC/LZ copy, integer sort, FP 4×4
matrix; identical checksums everywhere), 16-core WSL2 host:

| Runner | lz+crc | sort | fp | total | vs native |
|---|---|---|---|---|---|
| native x86-64 (`gcc -O2`) | 0.017 s | 0.008 s | 0.015 s | 0.040 s | 1× |
| qemu-aarch64 10.2 | 0.034 s | 0.051 s | 0.250 s | 0.33 s | 8× |
| ours (interpreter) | 0.83 s | 1.14 s | 2.66 s | 4.6 s | **~115×** |
| ours (lite translator, M6) | 0.028 s | 0.044 s | 0.065 s | 0.138 s | 3.5× |
| ours (lite translator, M8, 2026-10-10) | 0.021 s | 0.016 s | 0.022 s | 0.059 s | ~1.5× |

## M6 steps (done; design and log in [jit.md](jit.md))


1. Profile the interpreter on `cpu_bench` and the FGO samples (host `perf`):
   decode cost per instruction, dispatch, flag computation, the software FP
   core (more than half of `cpu_bench` time).
2. Lite translator, following upstream's riscv64 `lite_translator`: translate
   guest regions to x86-64 with the upstream assembler, falling back to the
   interpreter per instruction for anything not yet handled; integer ALU,
   branches, loads/stores and NZCV first (they dominate app code).
3. Host FP fast path: use SSE when FPCR has default settings (round to
   nearest, no FZ/DN/AHP traps), keeping `fp_arm64` for the rest; check with
   `smoke_arm64_fp_selftest` and the M4 fuzzer, which must stay identical to
   qemu with the translator on.
4. Self-modifying code and code invalidation (write-protect guest code pages,
   flush on `mprotect`/`munmap` and cache maintenance instructions).
5. Exit check: all host tests, smoke tests and the fuzzer pass with the
   translator on; `cpu_bench` within 4× of native; FGO start-up timed.

Carried over: the remaining proxies, our own guest userland for images
without `native_bridge_support`, locks around fork, a reserved arena for
runtime allocations.

## M8 plan (started 2026-10-09)

Exit criterion: `cpu_bench` within 2× of native x86-64 (3.5× at the start,
~1.5× on 2026-10-10), and FGO profiled again with the gains measured.

**Baseline profile.** `simpleperf record -p <pid>` on the AVD (real GPU),
40 s of FGO start-up, 148k samples:

| Where | Share | Notes |
|---|---|---|
| Translated code (anonymous JIT memory) | 66% | quality of the lite templates: guest registers in memory, NZCV materialised every time, short regions |
| serein runtime library | 17% | of which FP helpers ~22% (untemplated forms, slow-path guards), atomics/exclusives/acquire-release ~17% (all interpreter calls), the interpreter itself ~9% (regions beginning with an untranslatable instruction, e.g. after `DC ZVA` in memset), software AES ~1% |
| Kernel | 16% | spinlock contention and cross-CPU IPIs (to investigate: TLB shootdowns from mprotect/munmap, futex) |
| Host libraries | <1% | |

**Steps**, each measured with `cpu_bench` and an FGO profile:

1. Profiling aid: per-call-site counters for interpreter calls and
   interpreted instructions (`debug.berberis.profile`), dumped to the log,
   so fallbacks are ranked by what real apps execute.
2. Remove the measured interpreter use: `DC ZVA` inside regions; atomics,
   exclusives and acquire/release as host atomics (x86 is TSO: plain
   loads/stores for LDAR/STLR); the hot untemplated FP forms and a cheaper
   FP guard; AES/PMULL on AES-NI/PCLMUL; `SVC` inside regions.
3. Code quality in the lite translator: guest registers cached in host
   registers within a region (written back at exits, helper calls and
   recovery points); NZCV computed only when live; regions that continue
   past conditional branches (side exits).
4. Kernel time: find what causes the lock contention and IPIs.
5. Then decide on an optimizing tier (upstream's `heavy_optimizer` and
   `backend/x86_64` are guest-independent) from what is left.


**Progress (2026-10-09, steps 1–3 largely done; [jit.md](jit.md#m8-making-translated-code-faster)):**
`cpu_bench` 0.138 → 0.108 s (3.5× → 2.7× native). FGO start-up profile
(40 s, same window):

| | Baseline | Now |
|---|---|---|
| Translated code | 66% | 73% |
| serein runtime (interpreter, helpers) | 17% | 2.4% |
| Kernel | 16% | 23% (mostly `goldfish_pipe`: GPU traffic) |
| Cycles in the window | 216 G | 175 G |

Interpreter use fell from millions of calls/s to ~0.1 M/s.

**2026-10-10:** `cpu_bench` 0.074–0.079 s against native x86-64's 0.038 s
(~2.0×): V registers in XMM registers, templates on cached registers in place,
seven GPR slots, bitfield and V-move fast paths, loops that keep their
registers ([jit.md](jit.md)). FGO start-up: 167 G cycles in the 40 s window
(216 G at the baseline), 71% translated code, 2.6% runtime, 25% kernel
(mostly GPU traffic). The `cpu_bench` criterion is met.

**2026-10-10, later:** the remaining FGO fallbacks have templates (MRS,
FRECPE/FRECPS, FP compares, FADDP, FCVT, SCVTF, TBL/TBX, FRINT, FSQRT;
FMAX/FMIN handle signed zeros and quiet NaNs inline). FGO's interpreter calls
and slow paths dropped from ~0.4 M/s to ~17 k/s. TBI is one `BZHI` with no
range check (#GP faults are interpreted at the recovery point). Lazy flags
skip storing NZCV where it's dead. `cpu_bench` 0.058–0.059 s against native
0.038–0.040 s (~1.5x). FGO start-up: 188 G cycles in the 40 s window (67%
translated code, 2.4% runtime, 29% kernel). Not comparable with the 167 G
above: FGO now gets further in the same window.

**Status (2026-10-11).** M8 is open, not closed. Done: the `cpu_bench`
criterion (~1.5× native), the FGO fallback templates, the TBI and lazy-flag
work. Not done: step 4 (kernel time: the 2026-10-10 profile attributes most of it
to GPU traffic, and the lock-contention and IPI work hasn't started), step 5
(choosing an optimizing tier). FGO's
time-to-title on the AVD hasn't been re-measured since these changes; the
last measurement is ~64 s (2026-10-09). Known caveats, both with an option to
turn them off:
- A loop inside a translated region keeps running its translation if another
  thread rewrites that code (`debug.berberis.lite_opts=noloop`).
- Lazy flags leave NZCV stale in a signal context where the flags are dead;
  code that reads them there would see the stale value (`nolf`).

## Risks

| Risk | Impact | Mitigation |
|---|---|---|
| Standalone build of Berberis is harder than expected (Soong-isms, bionic-only APIs on host) | Blocks M1 | Fall back to a slim AOSP checkout (`repo init -g` minimal groups) on a larger machine, or stub missing APIs |
| Berberis `main` relies on post-API-30 bionic or NativeBridge behaviour | Breaks M5 | Build the device flavour with NDK `minSdkVersion 30`; patch the call sites |
| NEON/FP semantic bugs | Silent app corruption | Differential fuzzing against qemu (M4) before any JIT work, and again with the JIT on |
| Guest JIT / self-modifying code (Unity Mono, LuaJIT) | Crashes in popular games | Write-protect tracking and invalidation from M6 onward; dedicated tests |
| Shared guest/host address space: runtime allocations in guest holes, guest `MAP_FIXED` over them | Rare memory corruption | Reserved arena for runtime allocations (M5/M7); `mmap` test documents the case |
| Guest fork while another thread holds a runtime lock | Forked child hangs | Take runtime locks around fork as qemu does (M7) |
| Interpreter too slow for online games (server timeouts, ANRs) | Apps look broken although translation is correct | ARM64 JIT (M6) and optimizer (M8) before ARM32 (M9) |
