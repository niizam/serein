// ARM64 implementation of berberis/runtime_primitives/interpret_helpers.h.

#include "berberis/runtime_primitives/interpret_helpers.h"

#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "berberis/base/logging.h"
#include "berberis/guest_state/guest_addr.h"

namespace berberis {

void UndefinedInsn(GuestAddr pc) {
  const auto* addr = ToHostAddr<const void>(pc);
  uint32_t code;
  memcpy(&code, addr, sizeof(code));  // pc may be misaligned
  ALOGE("Undefined arm64 instruction 0x%08" PRIx32 " at %p", code, addr);
  // Signal the current thread, not the process, as a hardware fault would.
  syscall(SYS_tgkill, getpid(), syscall(SYS_gettid), SIGILL);
}

}  // namespace berberis
