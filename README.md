# serein

**Run Android apps that only contain ARM64 code on an x86-64 Android 11 emulator.**

Many Android apps and games ship only `arm64-v8a` native libraries, which
don't run on the Intel and AMD processors in most PCs and emulators. serein
closes that gap. It translates the ARM64 instructions of those libraries
into x86-64 while the app runs.

Android loads the native code of an app through a component called the
*native bridge*. serein is a native bridge: it sits inside the emulator's
Android, and when an app needs an ARM64 library, serein runs it, using an
interpreter and a just-in-time translator. serein's code is built on the
translator in Google's open-source Android project (AOSP), called
[Berberis](https://android.googlesource.com/platform/frameworks/libs/binary_translation).

serein is a research and development project, not a finished product. It's
meant for developers who want to test ARM64 apps on x86 emulators.

## Status

- **CPU:** the whole ARM64 instruction set that ARMv8.0 Android apps use,
  including floating-point, SIMD and cryptography. Linux system calls,
  threads and signals work too. Results are checked against
  [qemu](https://www.qemu.org/), a reference emulator, with tests and
  automatic comparisons on at least 100 million random instructions per
  instruction class.
- **Speed:** on a small CPU benchmark, translated code takes about 1.5 times
  as long as the same code compiled natively for the test machine. Real apps
  do different work (graphics, I/O, a lot of code), so their ratio hasn't
  been measured yet.
- **Android:** on an Android 11 emulator, a small test app with only
  `arm64-v8a` code passes its 8 checks. A large commercial Unity game gets
  through its start-up and plays a tutorial battle.
- **Not yet:**
  - apps that only ship 32-bit ARM code (`armeabi-v7a`); planned next
    ([roadmap](docs/roadmap.md));
  - Vulkan graphics;
  - Android 12 and newer;
  - SELinux in enforcing mode (the install script sets permissive);
  - serein's own copy of the ARM64 system libraries. For now it uses the
    ones that Google's emulator image ships.

## What you need

- A Linux PC, or Windows with WSL2 (Ubuntu recommended).
- An Android 11 (API 30) **Google APIs x86_64** emulator image, rooted
  (`adb root` must work). The image with Google Play is not rooted.
- The Android SDK and NDK r29, and the usual build tools (clang, CMake,
  Ninja, an aarch64 cross compiler, qemu-user).

Nothing is downloaded as a prebuilt binary. You build serein yourself; the
steps are in **[docs/getting-started.md](docs/getting-started.md)**, which
starts from a clean machine.

## Quick start

```bash
# 1. Build serein for the host and run its tests (expect 39 to pass)
cmake -S . -B ~/build/serein -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C ~/build/serein -j4
ctest --test-dir ~/build/serein -j4

# 2. Build the Android library and start the emulator
cmake -S . -B ~/build/serein-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_HOME/ndk/29.0.14206865/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=30
ninja -C ~/build/serein-android -j4 bb_arm64_device
emulator -avd android11 -gpu host -no-snapshot-save \
  -qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2 &

# 3. Install serein on the emulator (run again after each emulator start)
tools/device/avd_install.sh

# 4. Check it: the test app should print "DONE 8/8"
tests/device/jni_test/run.sh
```

`tools/device/avd_uninstall.sh` removes serein from the emulator again. The
install only changes the running emulator; restarting it removes serein
until the install is run again.

## How the code is organised

| Folder | What's in it |
|---|---|
| `src/arm64/` | serein's own code: the ARM64 decoder, interpreter, translator, runtime and Android glue |
| `third_party/` | Unmodified copies of AOSP code (Berberis, native_bridge_support, bionic and log headers) |
| `tests/` | Test programs compared against qemu, the benchmark, and the Android test app |
| `tools/` | Build-file generator, device install scripts, fuzzer and profiling tools |
| `cmake/` | CMake files; `cmake/generated/` is produced by `tools/build/regen_cmake.sh` |
| `docs/` | Design notes, status, and the step-by-step guides |

Start with [docs/README.md](docs/README.md), which indexes the documents.

## License

serein's own code is licensed under the GNU General Public License, version 3
or later (see [LICENSE](LICENSE)).

The code in `third_party/` is from AOSP and is licensed under the Apache
License 2.0. See [third_party/README.md](third_party/README.md).

serein is not affiliated with or endorsed by Google or the Android Open Source
Project. Use it only with apps you have the right to run.
