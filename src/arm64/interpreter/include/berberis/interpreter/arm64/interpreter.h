#ifndef BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
#define BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_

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

}  // namespace berberis

#endif  // BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
