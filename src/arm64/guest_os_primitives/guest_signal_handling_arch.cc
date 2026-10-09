// ARM64 ProcessGuestSignal (berberis/guest_os_primitives/guest_signal.h):
// delivers one guest signal by running the guest handler as a nested guest
// call. Same structure as upstream's guest_signal_handling_arch.cc, plus what
// the kernel does on delivery and on rt_sigreturn that upstream leaves out:
//   - SA_RESETHAND: the guest action reverts to SIG_DFL (the kernel already
//     reset the host action; upstream keeps reporting the old handler);
//   - uc_sigmask: holds the mask from before delivery and is installed again
//     when the handler returns, so changes made through the ucontext stick.

#include <cstring>
#include <signal.h>

#include "berberis/runtime_primitives/arm64/debug_trace.h"
#include "berberis/base/bit_util.h"
#include "berberis/base/gettid.h"
#include "berberis/base/logging.h"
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
  if (arm64::DebugTraceEnabled()) {
    ALOGI("signal tid=%d sig=%d code=%d pc=0x%lx", GettidSyscall(), sig, info->si_code,
          static_cast<unsigned long>(thread->state()->cpu.insn_addr));
  }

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

  // The signal frame goes on the guest stack below SP (or on the alternate
  // stack), siginfo then ucontext, as the kernel's rt_sigframe does. Besides
  // matching the kernel, this matters for conservative garbage collectors
  // (Boehm's in IL2CPP and Mono): their suspend handler scans the thread's
  // stack, and the interrupted code's registers are only on it inside the
  // ucontext.
  constexpr size_t kSiginfoSize = sizeof(Guest_siginfo_t);
  GuestAddr frame = AlignDown(state->cpu.sp - GuestContext::kSize - kSiginfoSize, 16);
  GuestAddr guest_info = frame;
  GuestAddr guest_uc = frame + kSiginfoSize;
  memcpy(ToHostAddr<void>(guest_info), info, kSiginfoSize);
  memcpy(ToHostAddr<void>(guest_uc), ctx.ptr(), GuestContext::kSize);
  state->cpu.sp = frame;

  TRACE("delivering signal %d to %p", sig, ToHostAddr<void>(action.guest_sa_sigaction));
  // Called as void (*)(int, siginfo_t*, void*); a plain void (*)(int)
  // handler ignores the extra arguments.
  GuestCall guest_call;
  guest_call.AddArgInt32(sig);
  guest_call.AddArgGuestAddr(guest_info);
  guest_call.AddArgGuestAddr(guest_uc);
  guest_call.RunVoid(action.guest_sa_sigaction);
  TRACE("signal %d delivered", sig);

  // As rt_sigreturn: registers and mask from the (possibly modified) ucontext.
  memcpy(ctx.ptr(), ToHostAddr<const void>(guest_uc), GuestContext::kSize);
  ctx.Restore(&state->cpu);
  HostSigset restored_mask;
  ConvertToBigSigset(ctx.GetSigmask(), &restored_mask);
  RTSigprocmaskSyscallOrDie(SIG_SETMASK, &restored_mask, nullptr);
}

}  // namespace berberis
