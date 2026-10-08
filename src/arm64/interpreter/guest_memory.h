// Guest memory accesses that survive faults, for the interpreter.
//
// Same technique as upstream's interpreter/faulty_memory_accesses_x86_64.cc:
// each access is a tiny assembly function whose faulting instruction has a
// registered recovery address (runtime_primitives/recovery_code.h). When a
// guest access faults, the host SIGSEGV handler (HandleHostSignal) queues the
// signal for the guest thread and resumes at the recovery code, which returns
// "faulted"; the interpreter then abandons the instruction and the guest
// signal is delivered at the next dispatch with insn_addr on the faulting
// instruction, as the kernel reports it.
//
// Ours rather than upstream's file because recovery code can be registered
// only once, and we also need write/read probes for accesses done with host
// atomics (LSE, exclusives, acquire/release) and DC ZVA.

#ifndef BERBERIS_SRC_ARM64_INTERPRETER_GUEST_MEMORY_H_
#define BERBERIS_SRC_ARM64_INTERPRETER_GUEST_MEMORY_H_

#include <cstdint>

namespace berberis::arm64 {

struct GuestLoadResult {
  uint64_t value;
  uint64_t faulted;
};

// size is 1, 2, 4 or 8. The value is zero-extended.
GuestLoadResult GuestLoad(const void* addr, unsigned size);
// Returns true if the access faulted (nothing was written).
bool GuestStore(void* addr, unsigned size, uint64_t value);
// Touch one byte: true if it can't be read / written. The write probe is a
// locked no-op RMW, so it needs write permission but changes nothing.
bool GuestProbeRead(const void* addr);
bool GuestProbeWrite(void* addr);

// Registers the recovery addresses. Called once, from InitInterpreter().
void InitGuestMemoryRecovery();

}  // namespace berberis::arm64

#endif  // BERBERIS_SRC_ARM64_INTERPRETER_GUEST_MEMORY_H_
