// Temporary ARM64 syscall layer for M2: just enough for freestanding test
// programs (tests/smoke). M3 replaces it with kernel_api/arm64, adapted from
// upstream kernel_api/riscv64 (ARM64 uses the same asm-generic syscall table).
//
// ABI (Linux arm64): number in X8, arguments in X0-X5, result (or -errno) in X0.
// Guest addresses are host addresses, so pointer arguments pass through.

#include "berberis/kernel_api/run_guest_syscall.h"

#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <cstdint>

#include "berberis/base/logging.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

namespace {

// asm-generic/unistd.h numbers (shared by arm64 and riscv64).
constexpr uint64_t kGuestNrRead = 63;
constexpr uint64_t kGuestNrWrite = 64;
constexpr uint64_t kGuestNrWritev = 66;
constexpr uint64_t kGuestNrExit = 93;
constexpr uint64_t kGuestNrExitGroup = 94;
constexpr uint64_t kGuestNrGetpid = 172;
constexpr uint64_t kGuestNrGettid = 178;

long HostResult(long result) {
  return result == -1 ? -errno : result;
}

}  // namespace

void RunGuestSyscall(ThreadState* state) {
  uint64_t* x = state->cpu.x;
  long result;
  switch (x[8]) {
    case kGuestNrRead:
      result = HostResult(syscall(SYS_read, x[0], x[1], x[2]));
      break;
    case kGuestNrWrite:
      result = HostResult(syscall(SYS_write, x[0], x[1], x[2]));
      break;
    case kGuestNrWritev:  // struct iovec has the same layout on both LP64 ABIs
      result = HostResult(syscall(SYS_writev, x[0], x[1], x[2]));
      break;
    case kGuestNrExit:
      syscall(SYS_exit, x[0]);
      __builtin_unreachable();
    case kGuestNrExitGroup:
      syscall(SYS_exit_group, x[0]);
      __builtin_unreachable();
    case kGuestNrGetpid:
      result = HostResult(syscall(SYS_getpid));
      break;
    case kGuestNrGettid:
      result = HostResult(syscall(SYS_gettid));
      break;
    default:
      ALOGE("Unsupported arm64 guest syscall %" PRIu64 " (M2 syscall shim)", x[8]);
      result = -ENOSYS;
      break;
  }
  x[0] = static_cast<uint64_t>(result);
}

}  // namespace berberis
