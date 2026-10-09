# serein

An open-source ARM64 → x86-64 native bridge for Android 11, built on AOSP's
[Berberis](https://android.googlesource.com/platform/frameworks/libs/binary_translation)
binary translator and
[native_bridge_support](https://android.googlesource.com/platform/frameworks/libs/native_bridge_support).

It lets x86-64 Android (emulators, x86 devices) run apps that ship only
`arm64-v8a` native code: it plugs into Android's NativeBridge interface,
loads the ARM64 libraries with a guest linker, and runs them through an
interpreter and a JIT that translates ARM64 to x86-64.

## Status

- **ARM64 guest:** the whole target A64 profile (ARMv8.0 + AES/PMULL/SHA1/SHA2/
  CRC32 + LSE + LDAPR, with bit-exact FP and Advanced SIMD), Linux syscall
  translation, guest threads and signals.
- **Speed:** the lite translator (JIT tier 1) runs `tests/bench/cpu_bench.c`
  at ~1.5× the time of native x86-64, ~75× faster than the interpreter.
- **Android:** on the Android 11 emulator (`sdk_gphone_x86_64`), an
  `arm64-v8a`-only JNI test app passes, and Fate/Grand Order (Unity 6,
  IL2CPP) plays.
- **Not yet:** ARM32 guests, `libvulkan`/`libcamera2ndk` proxies, our own guest
  system libraries. See [docs/roadmap.md](docs/roadmap.md).

## Getting started

**[docs/getting-started.md](docs/getting-started.md)** goes from a clean
Ubuntu (native or WSL2) to ARM64 apps on the Android 11 emulator: packages,
the Android SDK/NDK and system image, both builds, creating and starting the
emulator, installing serein, checking it works. In short:

```bash
# Host build and tests (clang + libc++ + lld, CMake, Ninja, aarch64 GCC, qemu-user)
cmake -S . -B ~/build/serein -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
ninja -C ~/build/serein -j4
ctest --test-dir ~/build/serein -j4

# Device build (NDK r29), Android 11 google_apis x86_64 emulator, install
cmake -S . -B ~/build/serein-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$ANDROID_HOME/ndk/29.0.14206865/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=30
ninja -C ~/build/serein-android -j4 bb_arm64_device
emulator -avd android11 -gpu host -no-snapshot-save -qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2 &
tools/device/avd_install.sh       # after every emulator boot; avd_uninstall.sh undoes it
tests/device/jni_test/run.sh      # expect DONE 8/8
```

Documentation index: [docs/README.md](docs/README.md).

## License

serein's own code is licensed under the GNU General Public License v3.0 or
later ([LICENSE](LICENSE)). Vendored upstream code in `third_party/` keeps
its own licenses (Apache-2.0 for the AOSP projects; see
[third_party/README.md](third_party/README.md)).
