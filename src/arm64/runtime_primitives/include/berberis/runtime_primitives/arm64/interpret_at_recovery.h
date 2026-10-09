// SPDX-License-Identifier: GPL-3.0-or-later
// A host #GP (SIGSEGV with SI_KERNEL) in translated code carries no fault
// address: the host signal handler then sends the instruction's recovery code
// a request to interpret the instruction instead of raising the host signal,
// and the interpreter raises the fault Linux on Arm would (docs/jit.md "Top
// Byte Ignore").
//
// The request is a sentinel in cpu.insn_addr, which translated code doesn't
// keep current between exits (the recovery path passes the real PC) and no
// real guest PC can equal (it's misaligned). It survives the generated code's
// 8-byte stores to the 1-byte ThreadState::residence, which clobber the
// field after it, and needs no thread_local (not signal-safe in a dlopen()ed
// library).

#ifndef BERBERIS_RUNTIME_PRIMITIVES_ARM64_INTERPRET_AT_RECOVERY_H_
#define BERBERIS_RUNTIME_PRIMITIVES_ARM64_INTERPRET_AT_RECOVERY_H_

#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis::arm64 {

inline constexpr GuestAddr kInterpretAtRecovery = ~GuestAddr{0};

inline void RequestInterpretAtRecovery(ThreadState* state) {
  state->cpu.insn_addr = kInterpretAtRecovery;
}

// For the recovery path (lite_translator.cc LeaveAtRecovery).
inline bool InterpretAtRecoveryRequested(const ThreadState* state) {
  return state->cpu.insn_addr == kInterpretAtRecovery;
}

}  // namespace berberis::arm64

#endif  // BERBERIS_RUNTIME_PRIMITIVES_ARM64_INTERPRET_AT_RECOVERY_H_
