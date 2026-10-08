#ifndef BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
#define BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_

#include "berberis/guest_state/guest_state.h"

namespace berberis {

void InitInterpreter();

// Executes the A64 instruction at state->cpu.insn_addr and advances
// insn_addr, or sets it to the branch target. Undefined instructions raise
// SIGILL (UndefinedInsn) and leave insn_addr unchanged.
void InterpretInsn(ThreadState* state);

}  // namespace berberis

#endif  // BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
