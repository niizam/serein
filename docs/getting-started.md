# Getting started

From a clean machine to ARM64 apps running on the Android 11 emulator:
packages, host build and tests, the Android SDK, the device build, the
emulator, installing serein, checking it works.

Tested on Ubuntu 26.04 (x86-64) under WSL2 on Windows 11, and the
instructions apply to native Linux as well. Other distributions work if they
provide the same tools (clang ≥ 18 with libc++, CMake ≥ 3.25, Ninja, an
aarch64 cross GCC, qemu-user).

Commands assume the source tree in `~/serein` and build trees in `~/build`.
Keep both on the Linux filesystem: under WSL2, `/mnt/c` is many times slower.

## 1. Packages

```bash
sudo apt-get update
sudo apt-get install -y git clang lld cmake ninja-build python3 \
  libc++-dev libc++abi-dev libgtest-dev libgmock-dev zlib1g-dev \
  gcc-aarch64-linux-gnu g++-aarch64-linux-gnu gcc-riscv64-linux-gnu \
  qemu-user binutils-multiarch \
  openjdk-21-jdk unzip wget
```

- clang, lld and libc++ are required: the Berberis sources don't build with
  libstdc++ or link with GNU ld ([build.md](build.md#gotchas-found-so-far)).
- The aarch64 cross compiler builds the guest test programs. qemu-user is
  the reference the tests compare against; without it, the `*_qemu` tests
  aren't registered.
- The riscv64 compiler is only for upstream's riscv64 smoke test. Without
  it, that test isn't registered.
- The JDK, `unzip` and `wget` are for the Android SDK (section 4).

## 2. Source

```bash
git clone <serein repository URL> ~/serein
cd ~/serein
```

Upstream code is vendored in `third_party/` (pinned commits,
[third_party/README.md](../third_party/README.md)): no submodules and no other
downloads.

## 3. Host build and tests

```bash
cmake -S ~/serein -B ~/build/serein -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C ~/build/serein -j4
ctest --test-dir ~/build/serein -j4
```

- The default build type is `RelWithDebInfo`. Debug builds make the
  interpreter 5–10× slower and the differential tests very long.
- A full build takes about 15–20 minutes on 4 cores. Use `-j` according to
  your memory: 2 GB or more per job.
- All tests should pass (39 at the time of writing). The list is in
  [build.md](build.md#build-and-test).

The host build includes a runner for static ARM64 Linux programs, handy
for trying the translator without Android:

```bash
aarch64-linux-gnu-gcc -O2 -static hello.c -o hello
~/build/serein/src/arm64/berberis_program_runner_arm64 ./hello
qemu-aarch64 ./hello        # the same program under qemu, for comparison
```

## 4. Android SDK, NDK and system image

serein needs the Android SDK command-line tools, the NDK r29, the emulator
and the Android 11 (API 30) **Google APIs** x86_64 system image. Android
Studio isn't needed.

1. Download "Command line tools only" for Linux from
   <https://developer.android.com/studio#command-line-tools-only> and unpack
   it so that `sdkmanager` ends up in
   `~/Android/Sdk/cmdline-tools/latest/bin`:

   ```bash
   mkdir -p ~/Android/Sdk/cmdline-tools
   unzip ~/Downloads/commandlinetools-linux-*_latest.zip -d ~/Android/Sdk/cmdline-tools
   mv ~/Android/Sdk/cmdline-tools/cmdline-tools ~/Android/Sdk/cmdline-tools/latest
   ```

2. Add the tools to your `PATH` (and to `~/.bashrc`):

   ```bash
   export ANDROID_HOME=$HOME/Android/Sdk
   export PATH=$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$ANDROID_HOME/emulator:$PATH
   ```

3. Install the packages and accept the licences:

   ```bash
   yes | sdkmanager --licenses
   sdkmanager "platform-tools" "emulator" "platforms;android-30" \
     "build-tools;34.0.0" "ndk;29.0.14206865" \
     "system-images;android-30;google_apis;x86_64"
   ```

   Use the `google_apis` image, not `google_apis_playstore`. Its builds allow
   `adb root`, which the install script needs, and it ships Android's own
   ARM64 guest libraries (the `native_bridge_support` userland in
   `/system/lib64/arm64`), which serein uses
   ([device.md](device.md#pieces)).

## 5. Device build

```bash
cmake -S ~/serein -B ~/build/serein-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_HOME/ndk/29.0.14206865/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=30
ninja -C ~/build/serein-android -j4 bb_arm64_device
```

This produces `src/arm64/libberberis_arm64.so` (the NativeBridge),
`libberberis_exec_region.so` and the `src/arm64/libberberis_proxy_*.so`
libraries in the build tree.

## 6. The Android 11 emulator

### KVM

The emulator needs hardware acceleration (`/dev/kvm`):

```bash
sudo usermod -aG kvm $USER     # then log in again (WSL2: wsl --shutdown)
emulator -accel-check          # should report "KVM ... is installed and usable"
```

Under WSL2, `/dev/kvm` comes from nested virtualization, which Windows 11
enables for WSL by default. If it's missing, add `nestedVirtualization=true`
under `[wsl2]` in `%UserProfile%\.wslconfig` and restart WSL.

### Create the AVD

```bash
avdmanager create avd -n android11 -d pixel_5 \
  -k "system-images;android-30;google_apis;x86_64"
```

The default data partition (6 GB) is too small for big games: Fate/Grand
Order's data alone fills most of it. For games, raise it before the first
boot (afterwards it takes `emulator -wipe-data`). In
`~/.android/avd/android11.avd/config.ini`, set (16 GB data, 4 GB RAM):

```ini
disk.dataPartition.size = 17179869184
hw.ramSize = 4096M
```

### Start it

```bash
emulator -avd android11 -gpu host -no-snapshot-save \
  -qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2 &
adb wait-for-device
```

- `-qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2` exposes FMA, AVX2 and BMI
  to Android. The translator needs FMA for Arm's fused multiply-adds and
  BMI2 for its cheapest address handling. Without them it still works,
  just more slowly. Don't use `-cpu host`: the guest kernel has panicked
  under it.
- **WSL2 (WSLg):** Mesa renders on the CPU (llvmpipe) unless told to use the
  Windows GPU. Prefix the command with `GALLIUM_DRIVER=d3d12`:

  ```bash
  GALLIUM_DRIVER=d3d12 emulator -avd android11 -gpu host -no-snapshot-save \
    -qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2 &
  ```

  The emulator's renderer on this driver occasionally crashes (the whole
  emulator exits). `-gpu swiftshader_indirect` is a stable alternative.
  It renders in software and misses features some games use (Unity
  cut-ins render black).
- `-no-snapshot-save` doesn't save a snapshot on exit, so each start is a
  cold boot from the image. No install of serein lingers in a snapshot.

Wait until Android has booted:

```bash
until [ "$(adb shell getprop sys.boot_completed | tr -d '\r')" = 1 ]; do sleep 2; done
```

## 7. Install serein on the emulator

```bash
cd ~/serein
tools/device/avd_install.sh              # default build dir: ~/build/serein-android
```

The script:

1. switches adb to root and SELinux to permissive;
2. puts the libraries in a tmpfs overlaid on `/system/lib64`, where
   `libndk_translation.so` (the name Android 11 loads as its native bridge)
   points to `libberberis_arm64.so`;
3. restarts the Android framework.

Nothing in the system image changes, so:

- **Run it again after every emulator boot.** The overlay lives in memory.
- Run it again after rebuilding, to install the new libraries.
- `tools/device/avd_uninstall.sh` goes back to the image's own translator
  without a reboot.

Details: [device.md](device.md#deployment-on-the-android-11-emulator-development).

## 8. Check that it works

```bash
tests/device/jni_test/run.sh
```

This builds a small APK whose only native library is `arm64-v8a`, installs
it, runs it and prints its checks. It should end with `DONE 8/8`. `logcat`
shows serein starting when an app with ARM64 libraries launches:

```bash
adb logcat -s berberis:* NativeBridge:*
# I berberis: Initialized Berberis (aarch64)
```

## 9. Install and run an ARM64 app

Install APKs as usual. For split APKs (`.apkm`/`.xapk` bundles), install
the base APK together with the `arm64_v8a` split:

```bash
adb install app.apk
# or, for split bundles:
adb install-multiple -r -g base.apk split_config.arm64_v8a.apk split_config.xxhdpi.apk
```

When something goes wrong, look for these in `logcat`:

```bash
adb logcat | grep -E "Undefined arm64|Fatal signal|berberis"
```

[apps.md](apps.md) lists the apps tried so far and what to check. Runtime
switches (`debug.berberis.*` properties) for profiling and tracing are
described in [jit.md](jit.md#profiling) and [device.md](device.md).

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `adb root` fails: "adbd cannot run as root in production builds" | Play Store image: use the `google_apis` image (section 4) |
| The app still runs on the image's own translator (no `berberis` lines in logcat) | serein isn't installed in this boot: run `tools/device/avd_install.sh` again |
| `INSTALL_FAILED_INSUFFICIENT_STORAGE`, or the app's data download stops | Data partition full: enlarge it (section 6) or remove apps |
| The emulator window closes by itself under WSLg with `-gpu host` | The renderer crashed on the D3D12 driver: restart the emulator (and re-run the install script), or use `-gpu swiftshader_indirect` |
| `emulator: ERROR: x86_64 emulation currently requires hardware acceleration` | No usable `/dev/kvm`: see section 6, KVM |
| Fate/Grand Order: black screen after "begin download" | The game needs Google Play Services for its first-run download: use the `google_apis` image (section 4), which has them. See [apps.md](apps.md#real-app-pitfalls-to-check), pitfall 13 |
| The host build fails in `std::basic_string` or with duplicate symbols | Not using clang with libc++ and lld: pass the compilers as in section 3 and install `libc++-dev`, `libc++abi-dev`, `lld` |
