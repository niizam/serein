#!/bin/sh
# Builds the ARM64 NativeBridge test APK without Gradle:
#   tests/device/jni_test/build.sh [out_dir]   (default ~/build/jni_test)
# Needs the SDK (platforms;android-30, build-tools;34.0.0), the NDK and a JDK.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$HOME/build/jni_test}
sdk=${ANDROID_HOME:-$HOME/Android/Sdk}
bt=$sdk/build-tools/34.0.0
jar=$sdk/platforms/android-30/android.jar
ndk=${ANDROID_NDK:-$(ls -d "$sdk"/ndk/* | sort -V | tail -n 1)}
cxx=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang++

rm -rf "$out" && mkdir -p "$out/classes" "$out/dex" "$out/apk/lib/arm64-v8a"
"$cxx" -O2 -shared -fPIC -static-libstdc++ -Wall -Werror \
  "$here/jni/jnitest.cc" -o "$out/apk/lib/arm64-v8a/libjnitest.so"
javac -source 8 -target 8 -Xlint:-options -bootclasspath "$jar" -d "$out/classes" \
  "$here"/src/org/berberis/jnitest/*.java
"$bt/d8" --min-api 30 --lib "$jar" --output "$out/dex" "$out"/classes/org/berberis/jnitest/*.class
"$bt/aapt2" link --manifest "$here/AndroidManifest.xml" -I "$jar" -o "$out/base.apk"
cp "$out/dex/classes.dex" "$out/apk/"
(cd "$out/apk" && zip -q -r ../base.apk classes.dex lib)
"$bt/zipalign" -f -p 4 "$out/base.apk" "$out/aligned.apk"
# The same key every build, so that reinstalls are updates.
keystore=${KEYSTORE:-$HOME/.android/berberis_test.keystore}
if [ ! -f "$keystore" ]; then
  mkdir -p "$(dirname "$keystore")"
  keytool -genkeypair -keystore "$keystore" -storepass android -keypass android \
    -alias test -keyalg RSA -keysize 2048 -validity 10000 -dname CN=berberis-test >/dev/null 2>&1
fi
"$bt/apksigner" sign --ks "$keystore" --ks-pass pass:android --key-pass pass:android \
  --out "$out/jnitest.apk" "$out/aligned.apk"
echo "$out/jnitest.apk"
