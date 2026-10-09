# App compatibility (M7)

Real apps tried on the Android 11 emulator (`sdk_gphone_x86_64`, started
with `-gpu host`; [dev-environment.md](dev-environment.md)), installed with
their `arm64-v8a` split only, lite translator on (default).

| App | Version | Engine / native code | Result | Notes |
|---|---|---|---|---|
| Fate/Grand Order (EN) | 2.93.0 | Unity 6000.0 (IL2CPP), CRIWARE, FMOD, Firebase | **Plays** (tutorial battle, Noble Phantasm) | Title screen ~64 s after launch (data already downloaded). Needed: guest `/proc/cpuinfo`, `/proc/self/auxv`, `uname` (Unity core count), signal frame on the guest stack. Under `-gpu swiftshader_indirect` NP cut-ins are black (renderer limitation). Slow mostly because of software GL ([device.md](device.md)). |
| Epic Seven | 1.0.999 | Cocos2d-x + LuaJIT 2.1 (`libur.so`), FMOD, TensorFlow Lite, Stove security (`librhcore.so`), Crashlytics | **Login screen** within 15 s of launch | No undefined instructions or faults; only server-side 404s from the Stove SDK config. Gameplay not yet tried (needs an account). LuaJIT's JIT exercises translation invalidation on `IC IVAU`. |

## How to test an app

```bash
unzip game.apkm base.apk split_config.arm64_v8a.apk split_config.xxhdpi.apk split_config.en.apk
adb install-multiple -r -g base.apk split_config.arm64_v8a.apk split_config.xxhdpi.apk split_config.en.apk
adb logcat -c; adb shell am start -n <package>/<activity>
adb logcat | grep -E "Undefined arm64|Fatal signal|berberis"
```

`adb shell setprop debug.berberis.sample 500` (before launch) logs where busy
threads spend their time; `debug.berberis.trace 1` traces futexes and signals
([device.md](device.md)).
