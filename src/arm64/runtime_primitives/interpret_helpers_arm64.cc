// ARM64 implementation of berberis/runtime_primitives/interpret_helpers.h,
// and RaiseSynchronousGuestSignal.

#include "berberis/runtime_primitives/interpret_helpers.h"

#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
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
  // The first few are worth a log line (an app that dies of SIGILL); after
  // that, programs that probe or fuzz instructions would flood the log.
  static std::atomic<unsigned> logged{0};
  constexpr unsigned kMaxLogged = 16;
  unsigned count = logged.fetch_add(1, std::memory_order_relaxed);
  if (count < kMaxLogged) {
    ALOGE("Undefined arm64 instruction 0x%08" PRIx32 " at %p%s", code, addr,
          count + 1 == kMaxLogged ? " (not logging further ones)" : "");
  }
  // The kernel reports an undefined instruction as SIGILL/ILL_ILLOPC at its pc.
  RaiseSynchronousGuestSignal(SIGILL, ILL_ILLOPC, pc);
}

}  // namespace berberis
