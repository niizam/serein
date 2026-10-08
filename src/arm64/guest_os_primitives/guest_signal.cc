// ARM64 parts of berberis/guest_os_primitives/guest_signal.h.

#include "berberis/guest_os_primitives/guest_signal.h"

#include "berberis/base/tracing.h"
#include "berberis/guest_os_primitives/guest_signal_arch.h"

namespace berberis {

size_t GetGuest_MINSIGSTKSZ() {
  // arch/arm64/include/uapi/asm/signal.h. Larger than the generic 2048: the
  // arm64 signal frame (ucontext with __reserved[4096]) alone is 4.5 KiB.
  return 5120;
}

void CheckSigactionRestorer(const Guest_sigaction* guest_sa) {
  // bionic sets SA_RESTORER with its __rt_sigreturn stub; glibc uses the vDSO
  // and sets none. Guest handlers run as nested guest calls and return to the
  // runtime (guest_context_arch.h), so the restorer is never called.
  TRACE("Ignoring arm64 sa_restorer 0x%zx in guest sigaction", guest_sa->sa_restorer);
}

void ResetSigactionRestorer(Guest_sigaction* guest_sa) {
  guest_sa->sa_restorer = 0;
}

}  // namespace berberis
