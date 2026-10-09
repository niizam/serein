// A64 interpreter entry points. Semantics live in interpreter_impl.h
// (integer, system, memory) and interpreter_simd.cc (SIMD&FP).

#include "berberis/interpreter/arm64/interpreter.h"

#include <signal.h>

#include <cstdint>
#include <cstring>
#include <type_traits>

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

namespace {

template <typename Args>
void Dispatch(arm64::Interpreter& interpreter, const Args& args) {
  if constexpr (std::is_same_v<Args, arm64::SimdArgs>) {
    interpreter.Simd(args);
  } else if constexpr (std::is_same_v<Args, arm64::SimdStructArgs>) {
    interpreter.SimdStruct(args);
  } else if constexpr (std::is_same_v<Args, arm64::OrderedArgs>) {
    interpreter.Ordered(args);
  } else if constexpr (std::is_same_v<Args, arm64::AtomicArgs>) {
    interpreter.Atomic(args);
  } else if constexpr (std::is_same_v<Args, arm64::DataProc1Args>) {
    interpreter.DataProc1(args);
  } else if constexpr (std::is_same_v<Args, arm64::DataProc2Args>) {
    interpreter.DataProc2(args);
  } else if constexpr (std::is_same_v<Args, arm64::SystemRegisterArgs>) {
    interpreter.SystemRegister(args);
  } else {
    static_assert(std::is_same_v<Args, arm64::BarrierArgs>);
    interpreter.Barrier(args);
  }
}

}  // namespace

template <typename Args>
bool ExecuteDecoded(ThreadState* state, const Args& args) {
  arm64::Interpreter interpreter(state);
  Dispatch(interpreter, args);
  return interpreter.Result() == InsnResult::kStop;
}

template bool ExecuteDecoded(ThreadState*, const arm64::SimdArgs&);
template bool ExecuteDecoded(ThreadState*, const arm64::SimdStructArgs&);
template bool ExecuteDecoded(ThreadState*, const arm64::OrderedArgs&);
template bool ExecuteDecoded(ThreadState*, const arm64::AtomicArgs&);
template bool ExecuteDecoded(ThreadState*, const arm64::DataProc1Args&);
template bool ExecuteDecoded(ThreadState*, const arm64::DataProc2Args&);
template bool ExecuteDecoded(ThreadState*, const arm64::SystemRegisterArgs&);
template bool ExecuteDecoded(ThreadState*, const arm64::BarrierArgs&);

}  // namespace berberis
