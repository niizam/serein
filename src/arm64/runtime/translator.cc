// ARM64 guest translator front end (berberis/runtime/translator.h) and the
// runtime entry points that host entries (runtime/runtime_library_x86_64.cc)
// call into.
//
// Interpret-only for now: every guest address the dispatcher reaches gets the
// kEntryInterpret entry, which interprets a run of instructions (following
// branches to other interpreted code) and dispatches again. The lite translator (M6) plugs in at TranslateRegion.

#include "berberis/runtime/translator.h"

#include <cstdint>

#include "berberis/base/checks.h"
#include "berberis/base/logging.h"
#include "berberis/guest_os_primitives/guest_map_shadow.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/guest_state/guest_state_opaque.h"
#include "berberis/interpreter/arm64/interpreter.h"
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

void TranslateRegion(GuestAddr pc) {
  TranslationCache* cache = TranslationCache::GetInstance();

  GuestCodeEntry* entry = cache->AddAndLockForTranslation(pc, 0);
  if (!entry) {
    // Another thread is translating, or pc already has an entry.
    return;
  }

  if (!GuestMapShadow::GetInstance()->IsExecutable(pc, kInsnSize)) {
    cache->SetTranslatedAndUnlock(
        pc, entry, kInsnSize, GuestCodeEntry::Kind::kSpecialHandler, {kEntryNoExec, 0});
    return;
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
// come back here anyway: its translation cache entry is kEntryInterpret
// (checked after branches and when crossing into another page; an entry also
// means the page was executable, and mmap/mprotect invalidate entries), no
// signal is pending, and the run is short enough that the dispatcher still
// gets control regularly.
constexpr unsigned kMaxRunLength = 256;
constexpr GuestAddr kRunPageSize = 4096;

extern "C" __attribute__((used, __visibility__("hidden"))) void berberis_HandleInterpret(
    ThreadState* state) {
  TranslationCache* cache = TranslationCache::GetInstance();
  for (unsigned i = 0; i < kMaxRunLength; i++) {
    InsnResult result = InterpretInsn(state);
    if (result == InsnResult::kStop || ArePendingSignalsPresent(*state)) {
      return;
    }
    GuestAddr pc = state->cpu.insn_addr;
    if (result == InsnResult::kBranch || (pc & (kRunPageSize - 1)) == 0) {
      if (cache->GetHostCodePtr(pc)->load() != kEntryInterpret) {
        return;
      }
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
