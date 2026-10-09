#ifndef BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
#define BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

void InitInterpreter();

// How an instruction ended, for callers that keep interpreting.
enum class InsnResult {
  kNext,    // insn_addr advanced to the next instruction
  kBranch,  // insn_addr set to a branch target
  kStop,    // exception raised or syscall made: back to the dispatcher
};

// Executes the A64 instruction at state->cpu.insn_addr and advances
// insn_addr, or sets it to the branch target. Undefined instructions raise
// SIGILL (UndefinedInsn) and leave insn_addr unchanged.
InsnResult InterpretInsn(ThreadState* state);

// For the lite translator (docs/jit.md): runs the semantics of one already
// decoded, non-branching instruction at state->cpu.insn_addr without
// advancing insn_addr. Returns true if it raised an exception (the guest
// signal is then pending and insn_addr must stay on the instruction).
template <typename Args>
bool ExecuteDecoded(ThreadState* state, const Args& args);

extern template bool ExecuteDecoded(ThreadState*, const arm64::SimdArgs&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::SimdStructArgs&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::OrderedArgs&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::AtomicArgs&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::DataProc1Args&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::DataProc2Args&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::SystemRegisterArgs&);
extern template bool ExecuteDecoded(ThreadState*, const arm64::BarrierArgs&);

}  // namespace berberis

#endif  // BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
