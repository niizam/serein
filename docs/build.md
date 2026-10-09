# Building

Standalone CMake build of the Berberis subset plus our ARM guest work
(rationale: [design.md §3](design.md#3-build-strategy)). This page covers
the host flavour and how the build works. The Android NDK device flavour is
in [device.md](device.md). For a step-by-step setup from a clean machine,
see [getting-started.md](getting-started.md).

## Prerequisites

The packages in [getting-started.md §1](getting-started.md#1-packages).

## Build and test

```bash
cmake -S . -B ~/build/serein -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C ~/build/serein
ctest --test-dir ~/build/serein -j4
```

Keep the build directory on the Linux filesystem; `/mnt/c` is very slow.
Without `-DCMAKE_BUILD_TYPE`, the build is `RelWithDebInfo` (`-O2 -g
-DNDEBUG`): at `-O0` the interpreter is 5-10× slower and the differential
tests take minutes. A full build takes about 17 minutes on 4 cores.

`ctest` runs:

| Test | What |
|---|---|
| `berberis_host_tests_known_good` | Upstream host suite minus the known failures below (list in `CMakeLists.txt`). The raw `berberis_host_tests` entry is registered but disabled because one known failure aborts the binary. |
| `smoke_riscv64_hello` | [`tests/smoke/hello_nolibc.c`](../tests/smoke/hello_nolibc.c) built for `rv64gc`, run by `bp_berberis_program_runner_riscv64`; expects the output line and exit status 42 |
| `smoke_arm64_hello` | The same program built for aarch64 (`guest/hello_nolibc_arm64`), run by our `berberis_program_runner_arm64` |
| `smoke_arm64_glibc_hello` | [`tests/smoke/hello_glibc.c`](../tests/smoke/hello_glibc.c), static glibc, under our ARM64 runner (M2 exit criterion) |
| `arm64_guest_state` | Upstream `guest_state/arm64` unit tests |
| `smoke_arm64_insn_selftest` (+ `_qemu`) | Differential test of 510 integer/atomic/SIMD/crypto instruction forms against a qemu-produced golden output ([arm64-port.md §6](arm64-port.md#6-testing)) |
| `smoke_arm64_fp_selftest` (+ `_qemu`) | Differential test of 245 FP instruction forms under six FPCR settings, hashing results, FPSR and NZCV, against a qemu-produced golden output |
| `arm64_m3_{threads,signals,faults,mmap,futex,fileio,process,atomics}` (+ `_qemu`) | M3 suite ([`tests/m3/`](../tests/m3/)): static glibc programs whose stdout + exit status must equal a qemu-produced golden file ([arm64-port.md §6](arm64-port.md#6-testing)) |
| `arm64_m3_{loops,flags,fp_minmax,fp_recip,fp_round}` (+ `_qemu`) | The same format for translator features: in-region loops, lazy flags, FP special values (min/max, every FRECPE estimate step, FRINT/FSQRT/SCVTF) ([jit.md](jit.md)) |
| `arm64_guest_abi` | Upstream `guest_abi/arm64` unit tests linked against our ARM64 runtime |
| `arm64_decoder`, `arm64_interpreter`, `arm64_kernel_api` | Unit tests of our ARM64 decoder, interpreter and syscall layer ([arm64-port.md §6](arm64-port.md#6-testing)) |

The smoke program is freestanding (raw syscalls, no libc). Ubuntu 26.04's
riscv64 glibc is built for RVA23 and contains Zcb compressed instructions, which
upstream Berberis does not implement (`Undefined riscv64 instruction 0x819c`).
The same program builds for aarch64 (`guest/hello_nolibc_arm64`); our ARM64
runner runs it.

Our ARM64 code lives in [`src/arm64/`](../src/arm64/) with its own hand-written
[`CMakeLists.txt`](../src/arm64/CMakeLists.txt) (targets `bb_*_arm64`), linked
against the generated upstream targets.

## Generated build files

Upstream modules are **not** hand-ported. [`tools/build/bp2cmake.py`](../tools/build/bp2cmake.py)
parses the vendored `Android.bp` files and resolves defaults and arch/target
variants for one build variant (`host`/`x86_64`). It takes the dependency
closure of the root modules and writes
[`cmake/generated/host_x86_64.cmake`](../cmake/generated/host_x86_64.cmake).
Regenerate after changing roots or updating `third_party/`:

```bash
tools/build/regen_cmake.sh
```

The generated file is committed so build changes are reviewable. Generated
targets are named `bp_<soong-module-name>`, e.g. `bp_berberis_program_runner_riscv64`.

Converter behaviour worth knowing:

- Defaults merge Soong-style: lists append (defaults first), maps merge, scalars override.
- Variant selection: `arch.x86_64`, `target.{host,linux,linux_glibc,...}`, `multilib.lib64`, the `static` variant of `cc_library`.
  A module is host-available if it is a `*_host` type or has `host_supported: true`.
- Link order follows Soong: `whole_static_libs` (as whole archives), then `static_libs`/`shared_libs`.
- `include_dirs` are AOSP-root-relative and must be mapped with `--aosp-map` (e.g. `bionic/libc=third_party/bionic/libc`).
- Genrules: `$(location tool)`, `$(out)`, `$(in)`, `$(genDir)`. Python tools run with a `PYTHONPATH` that covers transitive `libs`;
  `cc_binary_host` tools run via `$<TARGET_FILE>`. Each genrule writes to `<build>/gen/<module>/`.
- `data:` files are copied next to the test binary, keeping their relative path.
- `--exclude` drops modules that need unavailable tools (currently the Vulkan API checker, whose
  generator is a Go `blueprint_go_binary` that also needs Vulkan registry headers).

## How the Soong build is mapped

| Soong concept | CMake equivalent |
|---|---|
| `berberis_*_defaults` cflags | carried per module by the generated file |
| Toolchain: libc++, lld, `-DANDROID` | [`cmake/toolchain.cmake`](../cmake/toolchain.cmake) (all targets) |
| Berberis warning set, subset of Soong global flags, host shims | [`cmake/flags.cmake`](../cmake/flags.cmake) (applied after external deps) |
| `genrule` running a Python tool | `bb_genrule()` in [`cmake/helpers.cmake`](../cmake/helpers.cmake); outputs under `<build>/gen` |
| `cc_library_headers` | `INTERFACE` library |
| `cc_library_static`, `cc_test_library` | `STATIC` library (`INTERFACE` if no sources) |
| `whole_static_libs` | `$<LINK_LIBRARY:WHOLE_ARCHIVE,...>` |
| `cc_test`, `cc_binary(_host)` | executable (+ `add_test`) |
| `liblog`, `libcutils` | Real AOSP headers in `third_party/` + host shim [`src/host_compat/liblog_host.cc`](../src/host_compat/liblog_host.cc) (stderr) |
| `libbase` | Subset of `third_party/libbase` compiled as `bb_libbase` |
| `jni_headers` | `third_party/libnativehelper/include_jni` |
| bionic private headers (`private/CFIShadow.h`, `bionic_tls.h`, …) | `third_party/bionic/libc/{private,platform}` |
| gtest | Ubuntu's `/usr/src/googletest`, built with libc++ |

Upstream sources under `third_party/` stay unmodified.

## Gotchas found so far

- **libc++ is required.** With libstdc++, `ArenaAllocator` fails inside
  `std::basic_string`, and several files rely on libc++'s transitive includes.
  gtest is built from source so it uses libc++ too.
- **lld is required.** Berberis static libraries depend on each other
  circularly. lld resolves that; GNU ld would need `--start-group`.
- **Link order matters.** Some test libraries recompile sources that also live in
  another archive (`guest_state.cc`). Whole archives must come first, or lld
  extracts the duplicate member from the plain archive and fails with duplicate symbols.
- `-stdlib=libc++` is applied to C++ only; clang errors on `.S` files with
  `-Werror,-Wunused-command-line-argument`.
- Clang 21 diagnostics that AOSP's clang doesn't have: `-Wmissing-designated-field-initializers`,
  `-Wvla-cxx-extension`, `-Wdeprecated-anon-enum-enum-conversion`, `-Wcast-function-type-mismatch`
  are disabled; `-Wunused-variable` stays a warning but not an error.
- glibc ≥ 2.26 has no `struct ucontext`. `src/host_compat/include/host_compat_glibc.h`
  (force-included into Berberis C++ only) adds `using ucontext = ucontext_t;`.
  It must not apply to libbase: `posix_strerror_r.cpp` needs `_GNU_SOURCE`
  semantics untouched, which is why the toolchain flags and the Berberis flags are split.
- Generators that write the same shared header from two genrules each get their
  own `gen/<module>/` directory, as in Soong.
- `-D` cflags are exported to dependents as compile definitions, except
  `NATIVE_BRIDGE_GUEST_ARCH_<ARCH>`, which only modules named for that guest
  export. Otherwise guest-agnostic libraries (`libberberis_base`) leak the
  riscv64 define into ARM64 targets.

## Status (M1–M2 snapshot)

As recorded when the build was brought up; every test listed under
[Build and test](#build-and-test) passes today.

| Item | State |
|---|---|
| Modules in closure (`berberis_program_runner_riscv64`, `berberis_host_tests`, ARM64 guest_state/guest_abi + their tests) | 109, all build |
| riscv64 program runner end to end | runs `hello_nolibc` (output + exit 42 match qemu-riscv64) |
| ARM64 `guest_state` tests | 3/3 pass |
| ARM64 decoder / interpreter / kernel_api tests (ours) | 20/20, 24/24, 6/6 pass |
| ARM64 program runner end to end | runs `hello_nolibc_arm64` (output + exit 42 match qemu-aarch64); static glibc `printf` program runs; instruction self-test matches qemu on all 414 forms |
| ARM64 `guest_abi` tests | pass (`arm64_guest_abi`, linked against our ARM64 runtime) |
| `berberis_host_tests` | **1,050 / 1,063 pass**, 4 skipped upstream, 9 known failures below |

Known test failures (none in code we build on yet):

| Test | Cause (status) |
|---|---|
| 6 of 16 `MachineIRReadFlagsOptimizer.*` tests (`CheckSuccessorNode*`, `IsEligibleReadFlagChecksSucc*`); 5 abort on `CHECK_EQ(postloop_edge, nullptr)` in `read_flags_optimizer.cc:77`, which kills the whole binary, hence the filter above | Loop-tree membership differs from what the test expects. Heavy-optimizer (JIT tier 2) only. Suspected ordering dependence exposed by newer libc++/clang; **not investigated**. |
| `GuestThreadTest.PthreadExitRunsLocalDtors` | `thread_local` destructors on `pthread_exit` under host glibc vs bionic. Host-environment difference. |
| `Riscv64InterpreterTest.TestVslide1down`, `TestVfslide1down` | RISC-V vector semantics; suspected clang codegen difference. Irrelevant for ARM guests; **not investigated**. |
