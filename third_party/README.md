# Vendored upstream sources

Unmodified snapshots (`git archive`) of Apache-2.0 AOSP projects. Local changes
are made as separate, clearly described commits on top, so `git log -- third_party/<name>`
shows exactly what we changed relative to upstream.

| Directory | Upstream | Commit | Date |
|---|---|---|---|
| `berberis/` | https://android.googlesource.com/platform/frameworks/libs/binary_translation | `a88c2a7a2d39b0c26caed425b8e9c1a100157881` | 2025-03-27 |
| `native_bridge_support/` | https://android.googlesource.com/platform/frameworks/libs/native_bridge_support | `b41bf84a958aad713dd7f1e3e0b9f39a03701b4d` | 2025-03-14 |
| `liblog/include/` | https://android.googlesource.com/platform/system/logging (`liblog/include`) | `bcac7c30d88a3773a7c0bc9f5617a23a886331fd` | 2025-03-25 |
| `libcutils/include/cutils/log.h` | https://android.googlesource.com/platform/system/core (`libcutils/include`) | `a3b721a32242006b59cb12bd62c9133632af3a2d` | 2025-03-26 |
| `libnativehelper/include_jni/` | https://android.googlesource.com/platform/libnativehelper | `aef2939781fc0b57b4477df7160935cdf5697919` | 2024-12-20 |
| `bionic/libc/{private,platform}/` | https://android.googlesource.com/platform/bionic (headers only) | `731631f300090436d7f5df80d50b6275c8c60a93` | 2025-03-26 |
| `libprocinfo/include/procinfo/process_map.h` | https://android.googlesource.com/platform/system/libprocinfo (header only) | `e8bf00215cb2175a87c38deb9ae3ff5a441ffd18` | 2025-01-14 |
| `libbase/` | https://android.googlesource.com/platform/system/libbase | `6d19b5c690fa4220c10e42c2326150bbd4d4b7bb` | 2025-03-26 |

## Omitted from the snapshots

- `native_bridge_support/android_api/*/proxy/api_*.json` (100 files, ~88 MB):
  inputs to the trampoline generators. The generated
  `trampolines_*-inl.h` files and stubs are kept. To regenerate, fetch them from
  the pinned commit:

  ```bash
  git clone https://android.googlesource.com/platform/frameworks/libs/native_bridge_support
  git -C native_bridge_support checkout b41bf84a958aad713dd7f1e3e0b9f39a03701b4d
  ```

## Updating

Re-snapshot with `git archive` at a new commit, re-apply our commits, update this table.
