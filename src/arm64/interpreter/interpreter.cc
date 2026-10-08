// A64 interpreter entry points. Semantics live in interpreter_impl.h
// (integer, system, memory) and interpreter_simd.cc (SIMD&FP).

#include "berberis/interpreter/arm64/interpreter.h"

#include <signal.h>

#include <cstdint>
#include <cstring>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/guest_state/guest_state_opaque.h"
#include "berberis/runtime_primitives/arm64/synchronous_signal.h"

#include "guest_memory.h"
#include "interpreter_impl.h"

namespace berberis {

void InitInterpreter() {
  arm64::InitGuestMemoryRecovery();
}

namespace {

// Runs one instruction; returns whether the next one may follow without
// going through the dispatcher.
bool InterpretOne(ThreadState* state) {
  GuestAddr pc = state->cpu.insn_addr;
  if (pc & 3) {
    // PC alignment fault (e.g. after BR to a misaligned address).
    RaiseSynchronousGuestSignal(SIGBUS, BUS_ADRALN, pc);
    return false;
  }
  uint32_t insn;
  memcpy(&insn, ToHostAddr<const void>(pc), sizeof(insn));

  arm64::Interpreter interpreter(state);
  arm64::Decoder<arm64::Interpreter> decoder(&interpreter);
  decoder.Decode(insn);
  interpreter.FinalizeInsn();
  return !interpreter.EndsRun();
}

// Instructions on one page share the dispatcher's executable check; the
// guest map is tracked with (at least) this granularity.
constexpr GuestAddr kRunPageSize = 4096;
// Bounds the work between dispatcher visits (and so between checks for
// pending signals made outside the run, e.g. by a JIT'ed region).
constexpr unsigned kMaxRunLength = 64;

}  // namespace

void InterpretInsn(ThreadState* state) {
  InterpretOne(state);
}

void InterpretRun(ThreadState* state) {
  for (unsigned i = 0; i < kMaxRunLength; i++) {
    if (!InterpretOne(state)) {
      return;
    }
    if ((state->cpu.insn_addr & (kRunPageSize - 1)) == 0 || ArePendingSignalsPresent(*state)) {
      return;
    }
  }
}

}  // namespace berberis
