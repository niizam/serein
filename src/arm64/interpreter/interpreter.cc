// A64 interpreter entry points. Semantics live in interpreter_impl.h
// (integer, system, memory) and interpreter_simd.cc (SIMD&FP).

#include "berberis/interpreter/arm64/interpreter.h"

#include <signal.h>

#include <cstdint>
#include <cstring>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/runtime_primitives/arm64/synchronous_signal.h"

#include "guest_memory.h"
#include "interpreter_impl.h"

namespace berberis {

void InitInterpreter() {
  arm64::InitGuestMemoryRecovery();
}

InsnResult InterpretInsn(ThreadState* state) {
  GuestAddr pc = state->cpu.insn_addr;
  if (pc & 3) {
    // PC alignment fault (e.g. after BR to a misaligned address).
    RaiseSynchronousGuestSignal(SIGBUS, BUS_ADRALN, pc);
    return InsnResult::kStop;
  }
  uint32_t insn;
  memcpy(&insn, ToHostAddr<const void>(pc), sizeof(insn));

  arm64::Interpreter interpreter(state);
  arm64::Decoder<arm64::Interpreter> decoder(&interpreter);
  decoder.Decode(insn);
  interpreter.FinalizeInsn();
  return interpreter.Result();
}

}  // namespace berberis
