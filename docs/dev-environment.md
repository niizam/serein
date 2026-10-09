# Development environment

Reference setup: **WSL2, Ubuntu 26.04, x86-64**, 16 cores, 15 GB RAM.

## 1. Packages

```bash
sudo apt-get install -y gdb strace qemu-user qemu-user-binfmt binutils-multiarch \
  gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
  gcc-arm-linux-gnueabihf g++-arm-linux-gnueabihf \
  clang lld cmake ninja-build python3-venv python3-pip unzip openjdk-21-jdk linux-perf
```

For the device build and tests: the Android SDK in `~/Android/Sdk` with
`platform-tools`, `emulator`, `cmdline-tools`, `platforms;android-30`,
`build-tools;34.0.0` and the **NDK r29** (`ndk;29.0.14206865`), all via
`sdkmanager`.

## 2. Upstream sources

`third_party/` vendors pinned upstream commits ([third_party/README.md](../third_party/README.md)).
To look at upstream history or newer versions:

```bash
mkdir -p ~/src && cd ~/src
git clone https://android.googlesource.com/platform/frameworks/libs/binary_translation berberis
git clone https://android.googlesource.com/platform/frameworks/libs/native_bridge_support
```

For speed, keep build trees on the Linux filesystem (`~/build/…`), not `/mnt/c`.
Keep build and test parallelism moderate (`ninja -j4`, `ctest -j4`) when the
emulator is running: both compete for memory and disk.

## 3. Test oracle: qemu on the host

`qemu-aarch64` runs static ARM64 programs directly on Linux x86-64:

```bash
aarch64-linux-gnu-gcc -static -O2 prog.c -o prog
qemu-aarch64 ./prog arg1 arg2
~/build/serein/src/arm64/berberis_program_runner_arm64 ./prog arg1 arg2
```

Use static guests on the host: dynamic ARM binaries need the guest linker
plus libraries, i.e. a sysroot.

## 4. Android 11 emulator (device tests)

- AVD `android11`: `sdk_gphone_x86_64`, Android 11 (API 30), userdebug, with
  the stock `native_bridge_support` ARM64 guest userland in
  `/system/lib64/arm64` and `/system/bin/arm64`.
- Start it with host GPU rendering. Under WSLg, Mesa picks llvmpipe
  (software) unless told otherwise; `GALLIUM_DRIVER=d3d12` selects its D3D12
  driver, i.e. the Windows GPU (check with `glxinfo -B`; the emulator logs
  "Graphics Adapter ... D3D12 (<GPU>)"). SwiftShader
  (`swiftshader_indirect`) misses some rendering features games use (black
  Unity cut-ins in [device.md](device.md)):

  ```bash
  GALLIUM_DRIVER=d3d12 emulator -avd android11 -gpu host -no-snapshot-save -qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2
  ```
- The default virtual CPU (`android64`) hides FMA, AVX2 and BMI, and
  without FMA the translator can't run Arm's fused multiply-adds (`FMLA`,
  `FMADD`) on the host (it calls the interpreter instead).
  `-qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2` adds them. Don't use
  `-cpu host`: the guest kernel panicked under it once (cgroup list
  corruption when a thread exited).
- Install serein with `tools/device/avd_install.sh` after every emulator
  start; undo with `tools/device/avd_uninstall.sh` ([device.md](device.md)).
