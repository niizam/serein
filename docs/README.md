# Documentation

serein is an open-source ARM→x86 native bridge for Android 11 x86_64, built on
AOSP's Berberis translator and native_bridge_support.

| Document | Contents |
|---|---|
| [getting-started.md](getting-started.md) | **Start here:** from a clean machine to apps on the Android 11 emulator (packages, SDK/NDK, builds, AVD, install, checks, troubleshooting) |
| [requirements.md](requirements.md) | What an ARM NativeBridge on Android 11 x86_64 must do (Android integration, CPU, OS, libraries, quality) |
| [design.md](design.md) | Architecture: Berberis + native_bridge_support, decoder and execution tiers, build and test strategy, decisions |
| [roadmap.md](roadmap.md) | Milestones M0–M10 (ARM64 speed before ARM32) with exit criteria, status, risks, speed baseline |
| [build.md](build.md) | Standalone CMake build: how to build/test, Soong→CMake mapping, gotchas, module status |
| [arm64-port.md](arm64-port.md) | ARM64 guest: Berberis per-guest interface, conventions, decoder/interpreter/runner, runtime, tests and fuzzing |
| [jit.md](jit.md) | ARM64 lite translator (M6, extended in M8): conventions, NZCV, memory, regions, SIMD&FP templates, performance work and results |
| [apps.md](apps.md) | Real apps tried (M7): results and notes, real-app pitfalls to check, how to test an app |
| [device.md](device.md) | Device build (NDK), NativeBridge pieces, deployment on the Android 11 emulator, app notes |
| [dev-environment.md](dev-environment.md) | WSL2 setup, toolchains, qemu as test oracle, the emulator |

## Status

- **M0–M1:** design and environment; the upstream Berberis pipeline (109 modules) builds with CMake generated from `Android.bp` by `tools/build/bp2cmake.py` ([build.md](build.md)).
- **M2–M4:** ARM64 decoder + interpreter for the whole target profile (integer, LSE, FP through a bit-exact software FP core, Advanced SIMD, AES/SHA/PMULL/CRC32), syscall layer, full runtime with guest threads and signals. Instruction and FP self-tests match qemu-aarch64; a differential fuzzer ran ≥10⁸ instructions per class with no unexplained divergence ([arm64-port.md](arm64-port.md)).
- **M5:** the NativeBridge library and proxies build with the NDK; an `arm64-v8a`-only JNI test app passes on the Android 11 emulator, and a Unity 6 game runs ([device.md](device.md)).
- **M6:** the lite translator (on by default) runs `tests/bench/cpu_bench.c` ~33× faster than the interpreter ([jit.md](jit.md)).
- **M7 (in progress):** real apps: Fate/Grand Order, the target app, plays ([apps.md](apps.md)).
- **M8 (in progress; `cpu_bench` criterion met):** translated code at ~1.5× native on `cpu_bench` (register caching, loops, superblocks, lazy flags, templates for all hot SIMD&FP forms); FGO's interpreter fallbacks are down to ~17 k/s ([jit.md](jit.md), [roadmap.md](roadmap.md)).
- **Next:** M9, ARM32 guests.
