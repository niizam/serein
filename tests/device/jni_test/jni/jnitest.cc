// Native half of the ARM64 NativeBridge test app (arm64-v8a only).
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <stdio.h>
#include <errno.h>
#include <jni.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/auxv.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <atomic>
#include <stdexcept>
#include <string>
#include <thread>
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
std::string CpuCount();
std::string StringFunctions();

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
  err += CpuCount();
  struct utsname u;
  if (uname(&u) != 0 || strcmp(u.machine, "aarch64") != 0) err += "uname;";
  const char* platform = reinterpret_cast<const char*>(getauxval(AT_PLATFORM));
  if (!platform || strcmp(platform, "aarch64") != 0) err += "at_platform;";
  // ART bind-mounts a file over /proc/cpuinfo in app processes; guests must
  // still read one arm64 block per CPU.
  int processors = 0;
  if (FILE* f = fopen("/proc/cpuinfo", "re")) {
    char line[256];
    while (fgets(line, sizeof(line), f)) {
      if (strncmp(line, "processor\t:", 11) == 0) processors++;
    }
    fclose(f);
  }
  if (processors != get_nprocs()) err += "cpuinfo(" + std::to_string(processors) + ");";
  // /proc/self/auxv must be the guest's vector, not the host's.
  unsigned long proc_hwcap = 0;
  if (FILE* f = fopen("/proc/self/auxv", "re")) {
    unsigned long kv[2];
    while (fread(kv, sizeof(kv), 1, f) == 1 && kv[0] != AT_NULL) {
      if (kv[0] == AT_HWCAP) proc_hwcap = kv[1];
    }
    fclose(f);
  }
  if (proc_hwcap != getauxval(AT_HWCAP)) err += "proc-auxv;";
  // A host function's jboolean result must fill all of x0, as an ARM64
  // callee's does (Rust tests all of w0): call ExceptionCheck through a
  // pointer typed to return 64 bits. x0 held the JNIEnv* on entry.
  auto exception_check64 =
      reinterpret_cast<unsigned long (*)(JNIEnv*)>(env->functions->ExceptionCheck);
  if (unsigned long x0 = exception_check64(env); x0 != 0) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%#lx", x0);
    err += std::string("narrow-return(") + buf + ");";
  }
  // Linker namespaces (targetSdk 30, so isolated): public libraries load,
  // other system libraries don't.
  err += StringFunctions();
  if (void* h = dlopen("libandroid.so", RTLD_NOW)) {
    dlclose(h);
  } else {
    err += "dlopen-public;";
  }
  if (void* h = dlopen("libutils.so", RTLD_NOW)) {
    dlclose(h);
    err += "dlopen-private;";
  }
  return env->NewStringUTF(err.c_str());
}

// bionic's memcpy/memmove/memset (SIMD-heavy guest code) for every size up
// to 512 at every alignment, with canaries around the destination.
std::string StringFunctions() {
  static unsigned char src[2048], dst[2048], ref[2048];
  for (int i = 0; i < 2048; i++) src[i] = static_cast<unsigned char>(i * 7 + 3);
  for (int op = 0; op < 3; op++) {
    for (int n = 0; n <= 512; n++) {
      for (int so = 0; so < 16; so++) {
        for (int doff = 0; doff < 16; doff++) {
          memset(dst, 0xAA, sizeof(dst));
          memset(ref, 0xAA, sizeof(ref));
          unsigned char* d = dst + 512 + doff;
          unsigned char* r = ref + 512 + doff;
          if (op == 0) {
            memcpy(d, src + so, n);
            for (int i = 0; i < n; i++) r[i] = src[so + i];
          } else if (op == 1) {
            memset(d, 0x5c, n);
            for (int i = 0; i < n; i++) r[i] = 0x5c;
          } else {
            memcpy(dst, src, sizeof(dst));
            memcpy(ref, src, sizeof(ref));
            memmove(d, dst + 512 + so, n);
            unsigned char tmp[600];
            for (int i = 0; i < n; i++) tmp[i] = ref[512 + so + i];
            for (int i = 0; i < n; i++) r[i] = tmp[i];
          }
          if (memcmp(dst, ref, sizeof(dst)) != 0) {
            int i = 0;
            while (dst[i] == ref[i]) i++;
            return "string(op=" + std::to_string(op) + " n=" + std::to_string(n) +
                   " so=" + std::to_string(so) + " do=" + std::to_string(doff) +
                   " at=" + std::to_string(i - 512 - doff) + ");";
          }
        }
      }
    }
  }
  return "";
}

// ELF machine of a file: "aarch64", "x86_64", or the number.
std::string ElfMachine(const char* path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return "open-errno-" + std::to_string(errno);
  Elf64_Ehdr ehdr{};
  ssize_t n = read(fd, &ehdr, sizeof(ehdr));
  close(fd);
  if (n != sizeof(ehdr)) return "short-read";
  if (ehdr.e_machine == EM_AARCH64) return "aarch64";
  if (ehdr.e_machine == EM_X86_64) return "x86_64";
  return std::to_string(ehdr.e_machine);
}

// How the dynamic linker looks to code that introspects it (inline-hook
// engines, anti-tamper SDKs; docs/apps.md): each path and its ELF machine.
jstring LinkerInfo(JNIEnv* env, jclass) {
  std::string info;
  dl_iterate_phdr(
      [](dl_phdr_info* i, size_t, void* data) {
        if (i->dlpi_name && strstr(i->dlpi_name, "linker")) {
          auto* out = static_cast<std::string*>(data);
          char base[32];
          snprintf(base, sizeof(base), "%#lx", static_cast<unsigned long>(i->dlpi_addr));
          *out += std::string("phdr ") + i->dlpi_name + " " + base + " " + ElfMachine(i->dlpi_name) +
                  "; ";
        }
        return 0;
      },
      &info);
  if (FILE* f = fopen("/proc/self/maps", "re")) {
    char line[512];
    std::string last;
    while (fgets(line, sizeof(line), f)) {
      const char* path = strchr(line, '/');
      if (!path || !strstr(path, "linker64")) continue;
      std::string p(path);
      while (!p.empty() && (p.back() == '\n' || p.back() == ' ')) p.pop_back();
      if (p == last) continue;
      last = p;
      info += "maps " + p + " " + ElfMachine(p.c_str()) + "; ";
    }
    fclose(f);
  }
  return env->NewStringUTF(info.c_str());
}

// The Boehm GC thread-stop protocol (pthread_stop_world.c, used by
// IL2CPP/Unity) against a thread blocked in FUTEX_WAIT. SIGPWR's handler
// keeps SIGXCPU blocked, acks, and waits for it in sigsuspend; both handlers
// have SA_RESTART, so the interrupted FUTEX_WAIT must restart: no EINTR.
int g_futex_word;
std::atomic<int> g_stop_count, g_eintr;
sem_t g_ack;

void GcRestartHandler(int) {}

void GcSuspendHandler(int) {
  int my = g_stop_count.load();
  sigset_t mask;
  sigfillset(&mask);
  sigdelset(&mask, SIGXCPU);
  sem_post(&g_ack);
  do {
    sigsuspend(&mask);
  } while (g_stop_count.load() == my);
  sem_post(&g_ack);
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
  sa.sa_handler = GcSuspendHandler;
  sigaction(SIGPWR, &sa, nullptr);
  sigemptyset(&sa.sa_mask);
  sa.sa_handler = GcRestartHandler;
  sigaction(SIGXCPU, &sa, nullptr);
  sem_init(&g_ack, 0, 0);
  pthread_t t;
  pthread_create(&t, nullptr, FutexWaiter, nullptr);
  usleep(50000);
  for (int i = 0; i < 500; i++) {
    g_stop_count++;
    pthread_kill(t, SIGPWR);
    while (sem_wait(&g_ack) != 0) {
    }
    g_stop_count++;
    pthread_kill(t, SIGXCPU);
    while (sem_wait(&g_ack) != 0) {
    }
  }
  __atomic_store_n(&g_futex_word, 1, __ATOMIC_SEQ_CST);
  syscall(__NR_futex, &g_futex_word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
  pthread_join(t, nullptr);
  if (g_eintr.load() != 0) return "gc-signals(eintr=" + std::to_string(g_eintr.load()) + ");";
  return "";
}

// Every way a program counts CPUs must agree and be >= 1 (Unity sizes its
// job system from these).
std::string CpuCount() {
  cpu_set_t set;
  CPU_ZERO(&set);
  sched_getaffinity(0, sizeof(set), &set);
  int dir_cpus = 0;
  if (DIR* d = opendir("/sys/devices/system/cpu")) {
    while (dirent* e = readdir(d)) {
      if (!strncmp(e->d_name, "cpu", 3) && e->d_name[3] >= '0' && e->d_name[3] <= '9') dir_cpus++;
    }
    closedir(d);
  }
  long counts[] = {sysconf(_SC_NPROCESSORS_CONF), sysconf(_SC_NPROCESSORS_ONLN), get_nprocs(),
                   get_nprocs_conf(), static_cast<long>(std::thread::hardware_concurrency()),
                   CPU_COUNT(&set), dir_cpus};
  std::string all;
  bool ok = true;
  for (long c : counts) {
    all += std::to_string(c) + ",";
    ok = ok && c >= 1 && c == counts[0];
  }
  return ok ? "" : "cpus(" + all + ");";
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
      {"linkerInfo", "()Ljava/lang/String;", reinterpret_cast<void*>(LinkerInfo)},
      {"threadSum", "(I)I", reinterpret_cast<void*>(ThreadSum)},
  };
  if (env->RegisterNatives(cls, kMethods, sizeof(kMethods) / sizeof(kMethods[0])) != 0) {
    return JNI_ERR;
  }
  return JNI_VERSION_1_6;
}
