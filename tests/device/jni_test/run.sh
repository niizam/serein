#!/bin/sh
# Builds, installs and runs the ARM64 NativeBridge test app on the connected
# device; prints its JNITEST log lines and exits 0 iff all checks passed.
#   tests/device/jni_test/run.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
apk=$("$here/build.sh" | tail -n 1)
adb install -r -g "$apk" >/dev/null
adb logcat -c
adb shell am force-stop org.berberis.jnitest
adb shell am start -n org.berberis.jnitest/.MainActivity >/dev/null
for i in $(seq 1 60); do
  if adb logcat -d -s JNITEST | grep -q "DONE"; then
    break
  fi
  sleep 1
done
adb logcat -d -s JNITEST | grep -E "PASS|FAIL|DONE" | sed 's/.*JNITEST *: //'
adb logcat -d -s JNITEST | grep "DONE" | awk '{split($NF, a, "/"); exit !(a[1] == a[2])}'
