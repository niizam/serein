// Native half of the ARM64 NativeBridge test app (arm64-v8a only).
#include <errno.h>
#include <jni.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

jint Add(JNIEnv*, jclass, jint a, jint b) { return a + b; }

jstring Greet(JNIEnv* env, jclass, jstring name) {
  const char* chars = env->GetStringUTFChars(name, nullptr);
  std::string s = std::string("hello, ") + chars + " from " +
#if defined(__aarch64__)
                  "arm64";
#else
                  "not arm64";
#endif
  env->ReleaseStringUTFChars(name, chars);
  return env->NewStringUTF(s.c_str());
}

jdouble FpMath(JNIEnv*, jclass, jdouble x) { return sqrt(x) * sin(x) + exp(0.5); }

jlong SumArray(JNIEnv* env, jclass, jintArray values) {
  jint n = env->GetArrayLength(values);
  jint* p = env->GetIntArrayElements(values, nullptr);
  jlong sum = 0;
  for (jint i = 0; i < n; i++) sum += p[i];
  env->ReleaseIntArrayElements(values, p, JNI_ABORT);
  return sum;
}

jint CallBack(JNIEnv* env, jclass, jobject activity) {
  jclass cls = env->GetObjectClass(activity);
  jmethodID m = env->GetMethodID(cls, "javaCallback", "(I)I");
  return env->CallIntMethod(activity, m, 7);
}

JavaVM* g_vm;
std::atomic<int> g_counter;

void* ThreadBody(void*) {
  JNIEnv* env;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  for (int i = 0; i < 1000; i++) g_counter.fetch_add(1);
  g_vm->DetachCurrentThread();
  return nullptr;
}

jint ThreadSum(JNIEnv*, jclass, jint threads) {
  g_counter = 0;
  std::vector<pthread_t> ids(threads);
  for (auto& t : ids) pthread_create(&t, nullptr, ThreadBody, nullptr);
  for (auto& t : ids) pthread_join(t, nullptr);
  return g_counter.load();
}

jmp_buf g_jmp;
volatile sig_atomic_t g_signal;

void Handler(int sig) { g_signal = sig; }

std::string GcSignalProtocol();

// Pure-native checks; returns "" or a description of the first failure.
jstring RunNativeChecks(JNIEnv* env, jclass) {
  std::string err;
  // malloc / C++ containers.
  std::vector<std::string> v;
  for (int i = 0; i < 1000; i++) v.push_back(std::to_string(i));
  if (v[999] != "999") err += "vector;";
  void* big = malloc(64 << 20);
  if (!big) err += "malloc;";
  memset(big, 1, 64 << 20);
  free(big);
  // C++ exceptions through the guest's unwinder.
  try {
    throw std::runtime_error("boom");
  } catch (const std::exception& e) {
    if (strcmp(e.what(), "boom") != 0) err += "exception-what;";
  }
  // setjmp/longjmp (host thunks in the libc proxy).
  volatile int jumps = 0;
  if (setjmp(g_jmp) == 0) {
    jumps++;
    longjmp(g_jmp, 5);
  } else {
    jumps += 10;
  }
  if (jumps != 11) err += "setjmp;";
  // A guest signal handler. (Not SIGUSR1: ART's signal catcher blocks it in
  // app threads and handles it itself.)
  signal(SIGUSR2, Handler);
  raise(SIGUSR2);
  if (g_signal != SIGUSR2) err += "signal;";
  // getpid through the syscall layer.
  if (getpid() <= 0) err += "getpid;";
  err += GcSignalProtocol();
  return env->NewStringUTF(err.c_str());
}

// The Boehm GC thread-stop protocol (used by IL2CPP/Unity) around a futex
// wait: SIGPWR's handler waits in sigsuspend for SIGXCPU; both handlers have
// SA_RESTART, so the interrupted FUTEX_WAIT must restart: no EINTR.
int g_futex_word;
std::atomic<int> g_suspended, g_resumed, g_eintr;

void GcRestartHandler(int) { g_resumed++; }

void GcSuspendHandler(int) {
  sigset_t mask;
  sigfillset(&mask);
  sigdelset(&mask, SIGXCPU);
  g_suspended++;
  sigsuspend(&mask);
}

void* FutexWaiter(void*) {
  for (;;) {
    long r = syscall(__NR_futex, &g_futex_word, FUTEX_WAIT_PRIVATE, 0, nullptr, nullptr, 0);
    if (r == -1 && errno == EINTR) g_eintr++;
    if (__atomic_load_n(&g_futex_word, __ATOMIC_SEQ_CST)) return nullptr;
  }
}

std::string GcSignalProtocol() {
  struct sigaction sa = {};
  sa.sa_flags = SA_RESTART;
  sigfillset(&sa.sa_mask);
  sigdelset(&sa.sa_mask, SIGXCPU);
  sa.sa_handler = GcSuspendHandler;
  sigaction(SIGPWR, &sa, nullptr);
  sigemptyset(&sa.sa_mask);
  sa.sa_handler = GcRestartHandler;
  sigaction(SIGXCPU, &sa, nullptr);
  pthread_t t;
  pthread_create(&t, nullptr, FutexWaiter, nullptr);
  usleep(50000);
  for (int i = 0; i < 20; i++) {
    int before = g_suspended.load();
    pthread_kill(t, SIGPWR);
    while (g_suspended.load() == before) usleep(100);
    usleep(1000);
    pthread_kill(t, SIGXCPU);
    usleep(2000);
  }
  __atomic_store_n(&g_futex_word, 1, __ATOMIC_SEQ_CST);
  syscall(__NR_futex, &g_futex_word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
  pthread_join(t, nullptr);
  if (g_eintr.load() != 0 || g_resumed.load() != 20) {
    return "gc-signals(eintr=" + std::to_string(g_eintr.load()) +
           ",resumed=" + std::to_string(g_resumed.load()) + ");";
  }
  return "";
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL Java_org_berberis_jnitest_MainActivity_callBack(JNIEnv* env,
                                                                                 jclass c,
                                                                                 jobject a) {
  return CallBack(env, c, a);
}

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
  g_vm = vm;
  JNIEnv* env;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
  jclass cls = env->FindClass("org/berberis/jnitest/MainActivity");
  static const JNINativeMethod kMethods[] = {
      {"add", "(II)I", reinterpret_cast<void*>(Add)},
      {"greet", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(Greet)},
      {"fpMath", "(D)D", reinterpret_cast<void*>(FpMath)},
      {"sumArray", "([I)J", reinterpret_cast<void*>(SumArray)},
      {"runNativeChecks", "()Ljava/lang/String;", reinterpret_cast<void*>(RunNativeChecks)},
      {"threadSum", "(I)I", reinterpret_cast<void*>(ThreadSum)},
  };
  if (env->RegisterNatives(cls, kMethods, sizeof(kMethods) / sizeof(kMethods[0])) != 0) {
    return JNI_ERR;
  }
  return JNI_VERSION_1_6;
}
