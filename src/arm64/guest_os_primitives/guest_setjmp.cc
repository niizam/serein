// guest_setjmp.h for the ARM64 guest: the libc proxy (native_bridge_support)
// implements guest setjmp/longjmp as host thunks, which save the guest's
// callee-saved state in the guest jmp_buf and restore it.
//
// The jmp_buf format is private to these two functions (bionic's own
// arch-arm64 setjmp.S is never used under translation); it only has to fit
// bionic's _JBLEN for arm64, 32 64-bit words. AAPCS64 callee-saved state:
// x19-x28, x29 (FP), x30 (LR), SP, and the low 64 bits of v8-v15.
//
// word  contents
// 0     cookie, signal-mask-saved flag in bit 0
// 1     signal mask
// 2-11  x19-x28
// 12    x29
// 13    x30
// 14    sp
// 15-22 d8-d15
// 23    checksum of words 0-22
// 31    host jmp_buf* (GetHostJmpBufPtr)

#include "berberis/guest_os_primitives/guest_setjmp.h"

#include <csetjmp>
#include <cstdint>
#include <cstring>

#include "berberis/base/checks.h"
#include "berberis/base/host_signal.h"
#include "berberis/base/logging.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

namespace {

constexpr int kCookieWord = 0;
constexpr int kSigMaskWord = 1;
constexpr int kX19Word = 2;
constexpr int kSpWord = 14;
constexpr int kD8Word = 15;
constexpr int kChecksumWord = 23;
constexpr int kHostBufWord = 31;

// Anything but 0, low bit clear (it holds the signal-mask flag).
constexpr uint64_t kCookie = 0xa64'5e7a'b000ULL;

uint64_t Checksum(const uint64_t* buf) {
  uint64_t sum = 0;
  for (int i = 0; i < kChecksumWord; i++) {
    sum ^= buf[i];
  }
  return sum;
}

}  // namespace

void SaveRegsToJumpBuf(const ThreadState* state, void* guest_jmp_buf, int save_sig_mask) {
  auto* buf = static_cast<uint64_t*>(guest_jmp_buf);
  const CPUState& cpu = state->cpu;
  memset(buf, 0, kChecksumWord * sizeof(uint64_t));

  buf[kCookieWord] = kCookie;
  if (save_sig_mask) {
    buf[kCookieWord] |= 1;
    RTSigprocmaskSyscallOrDie(SIG_SETMASK, nullptr, reinterpret_cast<HostSigset*>(buf + kSigMaskWord));
  }
  memcpy(buf + kX19Word, cpu.x + 19, 12 * sizeof(uint64_t));  // x19-x30
  buf[kSpWord] = cpu.sp;
  for (int i = 0; i < 8; i++) {
    buf[kD8Word + i] = static_cast<uint64_t>(cpu.v[8 + i]);
  }
  buf[kChecksumWord] = Checksum(buf);
}

void RestoreRegsFromJumpBuf(ThreadState* state, void* guest_jmp_buf, int retval) {
  const auto* buf = static_cast<const uint64_t*>(guest_jmp_buf);
  CPUState& cpu = state->cpu;
  if (buf[kChecksumWord] != Checksum(buf)) {
    LOG_ALWAYS_FATAL("longjmp: jmp_buf checksum mismatch");
  }
  if ((buf[kCookieWord] & ~uint64_t{1}) != kCookie) {
    LOG_ALWAYS_FATAL("longjmp: jmp_buf cookie mismatch");
  }
  if (buf[kCookieWord] & 1) {
    RTSigprocmaskSyscallOrDie(SIG_SETMASK, reinterpret_cast<const HostSigset*>(buf + kSigMaskWord),
                              nullptr);
  }
  memcpy(cpu.x + 19, buf + kX19Word, 12 * sizeof(uint64_t));
  cpu.sp = buf[kSpWord];
  for (int i = 0; i < 8; i++) {
    cpu.v[8 + i] = buf[kD8Word + i];  // a D register write clears the upper half
  }
  // Return from setjmp a second time: to its caller (LR), with retval in X0;
  // longjmp(buf, 0) makes setjmp return 1.
  cpu.insn_addr = cpu.x[30];
  cpu.x[0] = static_cast<uint32_t>(retval == 0 ? 1 : retval);
}

jmp_buf** GetHostJmpBufPtr(void* guest_jmp_buf) {
  return reinterpret_cast<jmp_buf**>(static_cast<uint64_t*>(guest_jmp_buf) + kHostBufWord);
}

}  // namespace berberis
