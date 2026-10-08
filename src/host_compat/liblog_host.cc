// Minimal host implementation of the liblog C API used by Berberis and libbase.
// Messages go to stderr as "<prio> <tag>: <msg>". Fatal asserts abort().

#include <android/log.h>
#include <log/log.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

int g_min_priority = ANDROID_LOG_INFO;
const char* g_default_tag = "";
__android_logger_function g_logger = nullptr;
__android_aborter_function g_aborter = nullptr;

char PriorityChar(int prio) {
  static const char kChars[] = "??VDIWEFS";
  return (prio >= 0 && prio < static_cast<int>(sizeof(kChars) - 1)) ? kChars[prio] : '?';
}

int WriteStderr(int prio, const char* tag, const char* msg) {
  return fprintf(stderr, "%c %s: %s\n", PriorityChar(prio), tag ? tag : g_default_tag,
                 msg ? msg : "");
}

int WriteLine(int prio, const char* tag, const char* msg) {
  if (prio < g_min_priority) {
    return 0;
  }
  if (g_logger) {
    __android_log_message m = {sizeof(m), LOG_ID_MAIN, prio, tag, nullptr, 0, msg};
    g_logger(&m);
    return 1;
  }
  return WriteStderr(prio, tag, msg);
}

}  // namespace

extern "C" {

int __android_log_write(int prio, const char* tag, const char* text) {
  return WriteLine(prio, tag, text);
}

int __android_log_vprint(int prio, const char* tag, const char* fmt, va_list ap) {
  char buf[1024];
  vsnprintf(buf, sizeof(buf), fmt, ap);
  return WriteLine(prio, tag, buf);
}

int __android_log_print(int prio, const char* tag, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = __android_log_vprint(prio, tag, fmt, ap);
  va_end(ap);
  return r;
}

int __android_log_buf_write(int /*buf_id*/, int prio, const char* tag, const char* text) {
  return WriteLine(prio, tag, text);
}

int __android_log_buf_print(int /*buf_id*/, int prio, const char* tag, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = __android_log_vprint(prio, tag, fmt, ap);
  va_end(ap);
  return r;
}

void __android_log_assert(const char* cond, const char* tag, const char* fmt, ...) {
  char buf[1024];
  if (fmt) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
  } else {
    snprintf(buf, sizeof(buf), "Assertion failed: %s", cond ? cond : "");
  }
  WriteLine(ANDROID_LOG_FATAL, tag, buf);
  __android_log_call_aborter(buf);
  abort();
}

void __android_log_write_log_message(__android_log_message* m) {
  if (m->tag == nullptr) {
    m->tag = g_default_tag;
  }
  if (g_logger) {
    g_logger(m);
  } else {
    WriteStderr(m->priority, m->tag, m->message);
  }
}

void __android_log_set_logger(__android_logger_function logger) {
  g_logger = logger;
}

void __android_log_logd_logger(const __android_log_message* m) {
  WriteStderr(m->priority, m->tag, m->message);
}

void __android_log_stderr_logger(const __android_log_message* m) {
  WriteStderr(m->priority, m->tag, m->message);
}

void __android_log_set_aborter(__android_aborter_function aborter) {
  g_aborter = aborter;
}

void __android_log_call_aborter(const char* abort_message) {
  if (g_aborter) {
    g_aborter(abort_message);
  }
  abort();
}

void __android_log_default_aborter(const char* /*abort_message*/) {
  abort();
}

void __android_log_set_default_tag(const char* tag) {
  g_default_tag = tag ? tag : "";
}

int __android_log_is_loggable(int prio, const char* /*tag*/, int default_prio) {
  int min = default_prio == ANDROID_LOG_DEFAULT ? g_min_priority : default_prio;
  return prio >= min;
}

int __android_log_is_loggable_len(int prio, const char* tag, size_t /*len*/, int default_prio) {
  return __android_log_is_loggable(prio, tag, default_prio);
}

int32_t __android_log_set_minimum_priority(int32_t priority) {
  int32_t old = g_min_priority;
  g_min_priority = priority;
  return old;
}

int32_t __android_log_get_minimum_priority() {
  return g_min_priority;
}

}  // extern "C"
