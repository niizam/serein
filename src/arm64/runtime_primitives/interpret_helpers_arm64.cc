// ARM64 implementation of berberis/runtime_primitives/interpret_helpers.h,
// and RaiseSynchronousGuestSignal.

#include "berberis/runtime_primitives/interpret_helpers.h"

#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "berberis/base/gettid.h"
#include "berberis/base/logging.h"
#include "berberis/guest_os_primitives/guest_thread_manager.h"
#include "berberis/guest_os_primitives/scoped_pending_signals.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/runtime_primitives/arm64/synchronous_signal.h"

namespace berberis {

void RaiseSynchronousGuestSignal(int sig, int code, GuestAddr fault_addr) {
  ScopedPendingSignalsDisabler scoped_pending_signals_disabler(GetCurrentGuestThread());
  siginfo_t info{};
  info.si_signo = sig;
  info.si_code = code;
  info.si_addr = ToHostAddr<void>(fault_addr);
  // A positive si_code is accepted because the target is our own process.
  syscall(SYS_rt_tgsigqueueinfo, GetpidSyscall(), GettidSyscall(), sig, &info);
}

void UndefinedInsn(GuestAddr pc) {
  const auto* addr = ToHostAddr<const void>(pc);
  uint32_t code;
  memcpy(&code, addr, sizeof(code));
  ALOGE("Undefined arm64 instruction 0x%08" PRIx32 " at %p", code, addr);
  // The kernel reports an undefined instruction as SIGILL/ILL_ILLOPC at its pc.
  RaiseSynchronousGuestSignal(SIGILL, ILL_ILLOPC, pc);
}

}  // namespace berberis
