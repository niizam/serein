// Raising the signals the kernel sends for synchronous exceptions taken by
// guest code (undefined instruction, BRK, alignment faults).

#ifndef BERBERIS_RUNTIME_PRIMITIVES_ARM64_SYNCHRONOUS_SIGNAL_H_
#define BERBERIS_RUNTIME_PRIMITIVES_ARM64_SYNCHRONOUS_SIGNAL_H_

#include "berberis/guest_state/guest_addr.h"

namespace berberis {

// Sends sig with si_code = code and si_addr = fault_addr to the current
// thread, as the kernel does (arm64_force_sig_fault). The guest state must be
// in sync, with insn_addr on the faulting instruction: like upstream's
// HandleNoExec, pending signals are disabled around the send, so a guest
// handler runs before this returns (and may change the guest state). Without
// a guest handler the host default action applies, usually ending the process.
void RaiseSynchronousGuestSignal(int sig, int code, GuestAddr fault_addr);

}  // namespace berberis

#endif  // BERBERIS_RUNTIME_PRIMITIVES_ARM64_SYNCHRONOUS_SIGNAL_H_
