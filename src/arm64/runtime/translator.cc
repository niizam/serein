// ARM64 guest translator front end (berberis/runtime/translator.h) and the
// runtime entry points that host entries (runtime/runtime_library_x86_64.cc)
// call into.
//
// Interpret-only for now: every guest address the dispatcher reaches gets the
// kEntryInterpret entry, which interprets a run of instructions (following
// branches to other interpreted code) and dispatches again. The lite translator (M6) plugs in at TranslateRegion.

#include "berberis/runtime/translator.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <cstdio>
#include <unistd.h>

#if defined(__BIONIC__)
#include <sys/system_properties.h>
#endif

#include "berberis/assembler/machine_code.h"
#include "berberis/base/checks.h"
#include "berberis/base/config.h"
#include "berberis/base/logging.h"
#include "berberis/guest_os_primitives/guest_map_shadow.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/guest_state/guest_state_opaque.h"
#include "berberis/interpreter/arm64/interpreter.h"
#include "berberis/lite_translator/arm64/lite_translate_region.h"
#include "berberis/runtime_primitives/arm64/profile.h"
#include "berberis/runtime_primitives/code_pool.h"
#include "berberis/runtime_primitives/host_code.h"
#include "berberis/runtime_primitives/runtime_library.h"
#include "berberis/runtime_primitives/translation_cache.h"
#include "berberis/runtime_primitives/virtual_guest_call_frame.h"

namespace berberis {

namespace {

constexpr uint8_t kInsnSize = 4;

// Return address for host-to-guest calls (ScopedVirtualGuestCallFrame): when
// guest code returns here, the dispatcher stops. Static host data, so it never
// coincides with a guest address or a wrapped host function. The middle word is
// the address used; neighbours are there for unwinders that look around it.
alignas(4) const uint32_t g_native_bridge_call_guest[] = {
    0xd503201f,  // nop
    0xd503201f,  // nop  <-- stop address
    0xd503201f,  // nop
};

// BERBERIS_TRANSLATION_MODE / debug.berberis.translation_mode (docs/jit.md):
// "lite" (default: lite translator, interpreter fallback) or "interpret-only".
bool LiteTranslationEnabled() {
  static const bool enabled = [] {
    const char* mode = getenv("BERBERIS_TRANSLATION_MODE");
#if defined(__BIONIC__)
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.berberis.translation_mode", prop) > 0) {
      mode = prop;
      return strcmp(mode, "interpret-only") != 0;
    }
#endif
    return mode == nullptr || strcmp(mode, "interpret-only") != 0;
  }();
  return enabled;
}

// BERBERIS_PERF_MAP=<dir> (host, for `perf`; docs/jit.md "Profiling"):
// names each translated region in /tmp/perf-<pid>.map and writes its host
// code to <dir>/<guest pc>.bin for disassembly.
void RecordRegionForPerf(GuestAddr pc, HostCodeAddr code, size_t size) {
  static const char* dir = getenv("BERBERIS_PERF_MAP");
  if (!dir) {
    return;
  }
  char path[512];
  snprintf(path, sizeof(path), "/tmp/perf-%d.map", getpid());
  if (FILE* f = fopen(path, "ae")) {
    fprintf(f, "%lx %zx guest_%lx\n", static_cast<unsigned long>(code), size,
            static_cast<unsigned long>(pc));
    fclose(f);
  }
  snprintf(path, sizeof(path), "%s/%lx.bin", dir, static_cast<unsigned long>(pc));
  if (FILE* f = fopen(path, "we")) {
    fwrite(reinterpret_cast<const void*>(code), 1, size, f);
    fclose(f);
  }
}

void TranslateRegion(GuestAddr pc) {
  TranslationCache* cache = TranslationCache::GetInstance();

  GuestCodeEntry* entry = cache->AddAndLockForTranslation(pc, 0);
  if (!entry) {
    // Another thread is translating, or pc already has an entry.
    return;
  }

  GuestMapShadow* map_shadow = GuestMapShadow::GetInstance();
  if (!map_shadow->IsExecutable(pc, kInsnSize)) {
    cache->SetTranslatedAndUnlock(
        pc, entry, kInsnSize, GuestCodeEntry::Kind::kSpecialHandler, {kEntryNoExec, 0});
    return;
  }

  // A misaligned PC faults in the interpreter.
  if (LiteTranslationEnabled() && (pc & (kInsnSize - 1)) == 0) {
    auto [is_exec, exec_size] = map_shadow->GetExecutableRegionSize(pc, config::kGuestPageSize);
    CHECK(is_exec);
    MachineCode machine_code;
    arm64::LiteTranslator::LoopPlan plan;
    auto [success, stop_pc] =
        arm64::TryLiteTranslateRegion(pc, pc + exec_size, &machine_code, nullptr, &plan);
    // A region that branches back to its start: translate it again with the
    // loop plan, so that loop keeps its registers (docs/jit.md).
    std::unique_ptr<MachineCode> looped;
    if (success && plan.has_backedge && !plan.conflict) {
      looped = std::make_unique<MachineCode>();
      auto [success2, stop_pc2] =
          arm64::TryLiteTranslateRegion(pc, pc + exec_size, looped.get(), &plan, nullptr);
      if (!success2 || stop_pc2 != stop_pc) {
        looped.reset();
      }
    }
    MachineCode* code = looped ? looped.get() : &machine_code;
    if (success) {
      HostCodeAddr host_code = GetDefaultCodePoolInstance()->Add(code);
      RecordRegionForPerf(pc, host_code, code->install_size());
      cache->SetTranslatedAndUnlock(pc,
                                    entry,
                                    stop_pc - pc,
                                    GuestCodeEntry::Kind::kLiteTranslated,
                                    {host_code, code->install_size()});
      return;
    }
  }

  cache->SetTranslatedAndUnlock(
      pc, entry, kInsnSize, GuestCodeEntry::Kind::kInterpreted, {kEntryInterpret, 0});
}

}  // namespace

void InitTranslator() {
  InitVirtualGuestCallFrameReturnAddress(ToGuestAddr(g_native_bridge_call_guest + 1));
  InitInterpreter();
}

// The functions below are called directly from host entry code, without PLT.
// Keep them hidden so the symbols can't be preempted (as upstream).

extern "C" __attribute__((used, __visibility__("hidden"))) void berberis_HandleNotTranslated(
    ThreadState* state) {
  TranslateRegion(state->cpu.insn_addr);
}

// The interpret entry keeps interpreting while the next instruction would
// come back here anyway: its translation cache entry is kEntryInterpret (an
// entry also means the page was executable, and mmap/mprotect invalidate
// entries), no signal is pending, and the run is short enough that the
// dispatcher still gets control regularly. Any other entry, including "not
// translated yet", goes back to the dispatcher, so translatable code after an
// interpret-only instruction (e.g. a memset loop after DC ZVA) gets
// translated instead of interpreted.
constexpr unsigned kMaxRunLength = 256;

extern "C" __attribute__((used, __visibility__("hidden"))) void berberis_HandleInterpret(
    ThreadState* state) {
  TranslationCache* cache = TranslationCache::GetInstance();
  const bool profile = arm64::ProfileEnabled();
  for (unsigned i = 0; i < kMaxRunLength; i++) {
    if (profile) {
      arm64::CountInterpretedInsn(state->cpu.insn_addr);
    }
    InsnResult result = InterpretInsn(state);
    if (result == InsnResult::kStop || ArePendingSignalsPresent(*state)) {
      return;
    }
    if (cache->GetHostCodePtr(state->cpu.insn_addr)->load() != kEntryInterpret) {
      return;
    }
  }
}

extern "C" __attribute__((used, __visibility__("hidden"))) const void* berberis_GetDispatchAddress(
    ThreadState* state) {
  CHECK(state);
  if (ArePendingSignalsPresent(*state)) {
    return AsHostCode(kEntryExitGeneratedCode);
  }
  return AsHostCode(TranslationCache::GetInstance()->GetHostCodePtr(state->cpu.insn_addr)->load());
}

extern "C" __attribute__((used, __visibility__("hidden"))) void
berberis_HandleLiteCounterThresholdReached(ThreadState*) {
  // Only lite-translated code (M6) counts invocations.
  LOG_ALWAYS_FATAL("unexpected lite translator counter in interpret-only mode");
}

}  // namespace berberis
