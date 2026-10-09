#include "berberis/runtime_primitives/arm64/profile.h"

#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#if defined(__BIONIC__)
#include <sys/system_properties.h>
#endif

#include "berberis/base/logging.h"

namespace berberis::arm64 {

namespace {

struct Site {
  ProfileKind kind;
  GuestAddr pc;
  uint64_t count;
  uint64_t reported;
};

constexpr const char* kKindNames[] = {"call", "slow", "interp"};
constexpr int kTopSites = 25;

long ReportPeriodSeconds() {
  const char* value = getenv("BERBERIS_PROFILE");
#if defined(__BIONIC__)
  char prop[PROP_VALUE_MAX] = {};
  if (__system_property_get("debug.berberis.profile", prop) > 0) {
    value = prop;
  }
#endif
  return value ? atol(value) : 0;
}

std::mutex g_mutex;
// Stable addresses: generated code holds pointers to the counts.
std::deque<Site> g_sites;
std::unordered_map<GuestAddr, Site*> g_interpreted;

uint32_t ReadInsn(GuestAddr pc) {
  uint32_t insn;
  memcpy(&insn, ToHostAddr<const void>(pc), sizeof(insn));
  return insn;
}

void Report() {
  // Per (kind, pc): an instruction can be in more than one region.
  std::map<std::pair<ProfileKind, GuestAddr>, uint64_t> deltas;
  uint64_t totals[3] = {};
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (Site& site : g_sites) {
      // Racy read of a counter generated code increments: fine for a profile.
      uint64_t count = __atomic_load_n(&site.count, __ATOMIC_RELAXED);
      uint64_t delta = count - site.reported;
      site.reported = count;
      if (delta) {
        totals[static_cast<int>(site.kind)] += delta;
        deltas[{site.kind, site.pc}] += delta;
      }
    }
  }
  std::vector<std::pair<uint64_t, std::pair<ProfileKind, GuestAddr>>> busiest;
  for (const auto& [key, delta] : deltas) {
    busiest.emplace_back(delta, key);
  }
  size_t top = std::min<size_t>(busiest.size(), kTopSites);
  std::partial_sort(busiest.begin(), busiest.begin() + top, busiest.end(),
                    [](const auto& a, const auto& b) { return a.first > b.first; });
  ALOGI("profile: call=%lu slow=%lu interp=%lu", static_cast<unsigned long>(totals[0]),
        static_cast<unsigned long>(totals[1]), static_cast<unsigned long>(totals[2]));
  for (size_t i = 0; i < top; i++) {
    auto [kind, pc] = busiest[i].second;
    // The code may have been unmapped since; read it only while it's still
    // mapped (msync fails with ENOMEM if not).
    GuestAddr page = pc & ~GuestAddr{4095};
    uint32_t insn = msync(ToHostAddr<void>(page), 4096, MS_ASYNC) == 0 ? ReadInsn(pc) : 0;
    ALOGI("profile: %-6s %10lu pc=0x%lx insn=%08x", kKindNames[static_cast<int>(kind)],
          static_cast<unsigned long>(busiest[i].first), static_cast<unsigned long>(pc), insn);
  }
}

void* ReportLoop(void* arg) {
  const long period = reinterpret_cast<long>(arg);
  for (;;) {
    sleep(static_cast<unsigned>(period));
    Report();
  }
  return nullptr;
}

long StartOnce() {
  static const long period = [] {
    long seconds = ReportPeriodSeconds();
    if (seconds > 0) {
      pthread_t thread;
      if (pthread_create(&thread, nullptr, ReportLoop, reinterpret_cast<void*>(seconds)) == 0) {
        pthread_detach(thread);
        ALOGI("profile: interpreter use every %ld s", seconds);
      }
    }
    return seconds;
  }();
  return period;
}

}  // namespace

void ReportProfile() {
  if (ProfileEnabled()) {
    Report();
  }
}

bool ProfileEnabled() {
  return StartOnce() > 0;
}

uint64_t* NewProfileCounter(ProfileKind kind, GuestAddr pc) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_sites.push_back({kind, pc, 0, 0});
  return &g_sites.back().count;
}

void CountInterpretedInsn(GuestAddr pc) {
  std::lock_guard<std::mutex> lock(g_mutex);
  Site*& site = g_interpreted[pc];
  if (!site) {
    g_sites.push_back({ProfileKind::kInterpreted, pc, 0, 0});
    site = &g_sites.back();
  }
  site->count++;
}

}  // namespace berberis::arm64
