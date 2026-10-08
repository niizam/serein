// ARM64 ProcessGuestSignal (berberis/guest_os_primitives/guest_signal.h):
// delivers one guest signal by running the guest handler as a nested guest
// call. Same structure as upstream's guest_signal_handling_arch.cc, plus what
// the kernel does on delivery and on rt_sigreturn that upstream leaves out:
//   - SA_RESETHAND: the guest action reverts to SIG_DFL (the kernel already
//     reset the host action; upstream keeps reporting the old handler);
//   - uc_sigmask: holds the mask from before delivery and is installed again
//     when the handler returns, so changes made through the ucontext stick.

#include <signal.h>

#include "berberis/base/checks.h"
#include "berberis/base/host_signal.h"
#include "berberis/base/tracing.h"
#include "berberis/guest_abi/guest_call.h"
#include "berberis/guest_os_primitives/guest_signal.h"
#include "berberis/guest_os_primitives/guest_signal_arch.h"
#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"

#include "guest_context_arch.h"

namespace berberis {

void ProcessGuestSignal(GuestThread* thread, const Guest_sigaction* sa, Guest_siginfo_t* info) {
  // sa points into the shared action table, which SA_RESETHAND changes below.
  const Guest_sigaction action = *sa;
  int sig = info->si_signo;

  // We get here only for guest handlers; default actions are left to the host.
  CHECK_NE(action.guest_sa_sigaction, Guest_SIG_DFL);
  CHECK_NE(action.guest_sa_sigaction, Guest_SIG_IGN);
  CHECK_NE(action.guest_sa_sigaction, Guest_SIG_ERR);

  if (action.sa_flags & SA_RESETHAND) {
    Guest_sigaction dfl{};
    dfl.guest_sa_sigaction = Guest_SIG_DFL;
    int error;
    SetGuestSignalHandler(sig, &dfl, nullptr, &error);
  }

  // The action mask is added to the blocked signals, plus the signal itself
  // unless SA_NODEFER.
  HostSigset block_mask;
  ConvertToBigSigset(action.sa_mask, &block_mask);
  if (!(action.sa_flags & SA_NODEFER)) {
    HostSigaddset(&block_mask, sig);
  }
  HostSigset old_mask;
  RTSigprocmaskSyscallOrDie(SIG_BLOCK, &block_mask, &old_mask);

  ThreadState* state = thread->state();
  GuestContext ctx;
  ctx.Save(&state->cpu);
  Guest_sigset_t guest_old_mask;
  ConvertToSmallSigset(old_mask, &guest_old_mask);
  ctx.SetSigmask(guest_old_mask);

  if (action.sa_flags & SA_ONSTACK) {
    thread->SwitchToSigAltStack();
  }

  TRACE("delivering signal %d to %p", sig, ToHostAddr<void>(action.guest_sa_sigaction));
  // Called as void (*)(int, siginfo_t*, void*); a plain void (*)(int)
  // handler ignores the extra arguments.
  GuestCall guest_call;
  guest_call.AddArgInt32(sig);
  guest_call.AddArgGuestAddr(ToGuestAddr(info));
  guest_call.AddArgGuestAddr(ToGuestAddr(ctx.ptr()));
  guest_call.RunVoid(action.guest_sa_sigaction);
  TRACE("signal %d delivered", sig);

  // As rt_sigreturn: registers and mask from the (possibly modified) ucontext.
  ctx.Restore(&state->cpu);
  HostSigset restored_mask;
  ConvertToBigSigset(ctx.GetSigmask(), &restored_mask);
  RTSigprocmaskSyscallOrDie(SIG_SETMASK, &restored_mask, nullptr);
}

}  // namespace berberis
