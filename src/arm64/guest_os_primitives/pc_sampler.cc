#include "berberis/guest_os_primitives/arm64/pc_sampler.h"

#include <pthread.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>

#if defined(__BIONIC__)
#include <sys/system_properties.h>
#endif

#include "berberis/base/logging.h"
#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_state/guest_state.h"
#include "guest_thread_map.h"

namespace berberis::arm64 {

namespace {

long SamplePeriodMs() {
  const char* value = getenv("BERBERIS_SAMPLE");
#if defined(__BIONIC__)
  char prop[PROP_VALUE_MAX] = {};
  if (__system_property_get("debug.berberis.sample", prop) > 0) {
    value = prop;
    return atol(value);
  }
#endif
  return value ? atol(value) : 0;
}

void* SamplerLoop(void* arg) {
  const long period_ms = reinterpret_cast<long>(arg);
  std::map<pid_t, uint64_t> last_pc;
  for (;;) {
    usleep(static_cast<useconds_t>(period_ms * 1000));
    // Racy reads of other threads' CPU state: fine for sampling. The map's
    // lock keeps each GuestThread alive while we read it.
    GuestThreadMap::GetInstance()->ForEachThread([&](pid_t tid, GuestThread* thread) {
      const CPUState& cpu = thread->state()->cpu;
      uint64_t pc = cpu.insn_addr;
      uint64_t& last = last_pc[tid];
      if (pc != last) {
        ALOGI("sample tid=%d pc=0x%lx lr=0x%lx", tid, static_cast<unsigned long>(pc),
              static_cast<unsigned long>(cpu.x[30]));
        last = pc;
      }
    });
  }
  return nullptr;
}

}  // namespace

void StartGuestPcSamplerIfEnabled() {
  static std::once_flag once;
  std::call_once(once, [] {
    long period_ms = SamplePeriodMs();
    if (period_ms <= 0) {
      return;
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, SamplerLoop, reinterpret_cast<void*>(period_ms)) == 0) {
      pthread_detach(thread);
      ALOGI("guest PC sampler: every %ld ms", period_ms);
    }
  });
}

}  // namespace berberis::arm64
