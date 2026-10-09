// Stand-in for frameworks/base's android_runtime/AndroidRuntime.h (not in the
// NDK), for the libandroid_runtime proxy
// (native_bridge_support/android_api/libandroid_runtime/proxy): it only calls
// the static AndroidRuntime::registerNativeMethods, which the device's
// libandroid_runtime.so exports as
// _ZN7android14AndroidRuntime21registerNativeMethodsEP7_JNIEnvPKcPK15JNINativeMethodi.
#pragma once

#include <jni.h>

namespace android {

class AndroidRuntime {
 public:
  static int registerNativeMethods(JNIEnv* env,
                                   const char* className,
                                   const JNINativeMethod* gMethods,
                                   int numMethods);
};

}  // namespace android
