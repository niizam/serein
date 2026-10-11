# App compatibility (M7)

Real apps tried on the Android 11 emulator (`sdk_gphone_x86_64`, started
with `-gpu host` on the real GPU; [dev-environment.md](dev-environment.md)), installed with
their `arm64-v8a` split only, lite translator on (default).

| App | Version | Engine / native code | Result | Notes |
|---|---|---|---|---|
| Fate/Grand Order (EN) | 2.93.0 | Unity 6000.0 (IL2CPP), CRIWARE, FMOD, Firebase | **Plays** (tutorial battle, Noble Phantasm; its first-run download needs Google Play Services, pitfall 13) | Title screen ~64 s after launch (data already downloaded). Needed: guest `/proc/cpuinfo`, `/proc/self/auxv`, `uname` (Unity core count), signal frame on the guest stack. Under `-gpu swiftshader_indirect` NP cut-ins are black (renderer limitation). Slow mostly because of software GL ([device.md](device.md)). |
| Epic Seven | 1.0.999 | Cocos2d-x + LuaJIT 2.1 (`libur.so`), FMOD, TensorFlow Lite, Stove security (`librhcore.so`), Crashlytics | **Login screen** within 15 s of launch | No undefined instructions or faults; only server-side 404s from the Stove SDK config. After login it downloaded its 3.4 GB of game data. During that session the image's `audioserver` (x86, not translated) aborted once on its own watchdog (`TimeCheck timeout for IAudioFlinger`), a sign of an overloaded host. LuaJIT's JIT exercises translation invalidation on `IC IVAU`. Not followed further (2026-10-09): FGO is the app we target for now. |

## Real-app pitfalls to check

Behaviours of real apps and of the platform that a translating native bridge
commonly trips over. Each one is a test idea, not a known serein bug, until
the status column says otherwise.

| # | Area | Pitfall | Status |
|---|---|---|---|
| 1 | linker / procfs | Inline-hook engines (ShadowHook, xDL) take the dynamic linker's path from `dl_iterate_phdr` and reopen it; device-ID and anti-tamper SDKs find the linker by its path in `/proc/self/maps`. Under translation both paths name the host x86-64 linker. | **fixed** 2026-10-09: guest opens of the host linker get the guest linker; the guest's `/proc/self/maps` shows the guest linker at the canonical path ([device.md](device.md#jni-test-app)) |
| 2 | proxies / ABI | A host function returning `bool`/`jboolean`/`jshort` sets only the low bits of `rax`; copied into `x0` as is, the upper bits are stale. C callers ignore them, Rust code compares the whole `w0`. | **fixed** 2026-10-09: results zero-extended into `x0` ([device.md](device.md#jni-test-app)) |
| 3 | linker namespaces | An app namespace that can see the system search path lets an app's global `operator new` (e.g. `libunity.so`) interpose over non-public system libraries. App namespaces must reach public libraries only through namespace links. | **OK**: our bridge passes ART's namespace parameters through unchanged; the JNI app checks that `libutils.so` doesn't load and `libandroid.so` does |
| 4 | EGL | `eglGetProcAddress` must not return NULL for a proc whose extension the driver advertises (Chromium calls such procs without checking). | to check |
| 5 | OpenSL ES / OpenMAX AL | Callback registrations (e.g. the Android buffer queue's) and interfaces obtained through `GetInterface` must be wrapped, not left as aborting stubs. | to check with audio apps |
| 6 | ANativeWindow | Locking a planar YUV window can report stride 0 from the host; CPU video renderers then write every row onto row 0 (green video). | to check with video apps |
| 7 | Vulkan | The proxy must keep `pNext` chains intact (e.g. AHardwareBuffer external memory). | no Vulkan proxy yet (M7) |
| 8 | processes | Helper processes started through `app_process` don't get the native bridge, so their ARM64 libraries fail to load. | platform limitation; note here when seen |
| 9 | signals | Anti-tamper code arms `SIGALRM` without a handler as a watchdog; a slow translated check is then killed. | to check if an app dies on `SIGALRM` |
| 10 | heap | A benign use-after-free in an app becomes fatal when the runtime's own allocations reuse the freed chunk. | see "reserved arena" (roadmap risks) |
| 11 | JIT robustness | Running out of memory for translated code must fall back to the interpreter, not abort. | to check in the lite translator |
| 12 | JIT correctness | Multi-instruction bug classes the single-instruction fuzzer can't see: a vector conversion done only on lane 0, in-place forms (`rd == rn`) clobbering a source, flags clobbered between compare and use, cached guest state read back at the wrong width. | Partly covered: the fuzzer runs blocks of up to 4 instructions (its `block=` output), and the M3 tests `loops` and `flags` check region effects. Longer regions aren't fuzzed yet. |
| 13 | Google services | A game that downloads its data on first run checks for Google Play Services. Without them, Fate/Grand Order's download dialog throws `ArgumentException: An item with the same key has already been added. Key: game.now_state` (in `AssetManager.DownloadAssetStorageAttributeWithCheckDialog`) and shows a black screen. Any translator gives the same result, so it's the app's own behaviour, not a translation fault. | Test on images with and without Play Services. The `google_apis` image has them: keep them enabled for this game. |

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
