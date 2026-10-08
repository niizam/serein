#ifndef BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
#define BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_

#include "berberis/guest_state/guest_state.h"

namespace berberis {

void InitInterpreter();

// Executes the A64 instruction at state->cpu.insn_addr and advances
// insn_addr, or sets it to the branch target. Undefined instructions raise
// SIGILL (UndefinedInsn) and leave insn_addr unchanged.
void InterpretInsn(ThreadState* state);

// Executes instructions from state->cpu.insn_addr like InterpretInsn, and
// keeps going with the next one until a branch, an exception, a syscall, a
// pending signal, the end of the page, or a bounded number of instructions.
// The dispatcher then continues from insn_addr.
void InterpretRun(ThreadState* state);

}  // namespace berberis

#endif  // BERBERIS_INTERPRETER_ARM64_INTERPRETER_H_
