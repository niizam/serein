// x86-64 host implementation of guest_memory.h.
//
// Calling convention: SysV. Loads return {value, faulted} in rax:rdx, stores
// and probes return faulted in eax. Every function is one access followed by
// a "no fault" return; on a fault the host signal handler moves the host pc to
// the shared recovery label, which returns "faulted".

#include "guest_memory.h"

#include <cstdint>
#include <utility>

#include "berberis/base/logging.h"
#include "berberis/runtime_primitives/recovery_code.h"

extern "C" {
berberis::arm64::GuestLoadResult berberis_arm64_Load8(const void*);
berberis::arm64::GuestLoadResult berberis_arm64_Load16(const void*);
berberis::arm64::GuestLoadResult berberis_arm64_Load32(const void*);
berberis::arm64::GuestLoadResult berberis_arm64_Load64(const void*);
bool berberis_arm64_Store8(void*, uint64_t);
bool berberis_arm64_Store16(void*, uint64_t);
bool berberis_arm64_Store32(void*, uint64_t);
bool berberis_arm64_Store64(void*, uint64_t);
bool berberis_arm64_ProbeWrite(void*);
extern char berberis_arm64_load_recovery;
extern char berberis_arm64_store_recovery;
}

// The faulting instruction must be the first one of each function: that's
// the address registered below.
__asm__(R"(
  .text
  .balign 16
  .globl berberis_arm64_Load8
berberis_arm64_Load8:
  movzbl (%rdi), %eax
  xorl %edx, %edx
  ret
  .balign 16
  .globl berberis_arm64_Load16
berberis_arm64_Load16:
  movzwl (%rdi), %eax
  xorl %edx, %edx
  ret
  .balign 16
  .globl berberis_arm64_Load32
berberis_arm64_Load32:
  movl (%rdi), %eax
  xorl %edx, %edx
  ret
  .balign 16
  .globl berberis_arm64_Load64
berberis_arm64_Load64:
  movq (%rdi), %rax
  xorl %edx, %edx
  ret
  .balign 16
  .globl berberis_arm64_load_recovery
berberis_arm64_load_recovery:
  xorl %eax, %eax
  movl $1, %edx
  ret

  .balign 16
  .globl berberis_arm64_Store8
berberis_arm64_Store8:
  movb %sil, (%rdi)
  xorl %eax, %eax
  ret
  .balign 16
  .globl berberis_arm64_Store16
berberis_arm64_Store16:
  movw %si, (%rdi)
  xorl %eax, %eax
  ret
  .balign 16
  .globl berberis_arm64_Store32
berberis_arm64_Store32:
  movl %esi, (%rdi)
  xorl %eax, %eax
  ret
  .balign 16
  .globl berberis_arm64_Store64
berberis_arm64_Store64:
  movq %rsi, (%rdi)
  xorl %eax, %eax
  ret
  .balign 16
  .globl berberis_arm64_ProbeWrite
berberis_arm64_ProbeWrite:
  lock orb $0, (%rdi)
  xorl %eax, %eax
  ret
  .balign 16
  .globl berberis_arm64_store_recovery
berberis_arm64_store_recovery:
  movl $1, %eax
  ret
)");

namespace berberis::arm64 {

namespace {

template <typename Fn>
std::pair<uintptr_t, uintptr_t> Recovery(Fn fn, char* recovery) {
  return {reinterpret_cast<uintptr_t>(fn), reinterpret_cast<uintptr_t>(recovery)};
}

}  // namespace

GuestLoadResult GuestLoad(const void* addr, unsigned size) {
  switch (size) {
    case 1:
      return berberis_arm64_Load8(addr);
    case 2:
      return berberis_arm64_Load16(addr);
    case 4:
      return berberis_arm64_Load32(addr);
    case 8:
      return berberis_arm64_Load64(addr);
  }
  LOG_ALWAYS_FATAL("bad guest load size %u", size);
}

bool GuestStore(void* addr, unsigned size, uint64_t value) {
  switch (size) {
    case 1:
      return berberis_arm64_Store8(addr, value);
    case 2:
      return berberis_arm64_Store16(addr, value);
    case 4:
      return berberis_arm64_Store32(addr, value);
    case 8:
      return berberis_arm64_Store64(addr, value);
  }
  LOG_ALWAYS_FATAL("bad guest store size %u", size);
}

bool GuestProbeRead(const void* addr) {
  return berberis_arm64_Load8(addr).faulted != 0;
}

bool GuestProbeWrite(void* addr) {
  return berberis_arm64_ProbeWrite(addr);
}

void InitGuestMemoryRecovery() {
  InitExtraRecoveryCodeUnsafe({
      Recovery(&berberis_arm64_Load8, &berberis_arm64_load_recovery),
      Recovery(&berberis_arm64_Load16, &berberis_arm64_load_recovery),
      Recovery(&berberis_arm64_Load32, &berberis_arm64_load_recovery),
      Recovery(&berberis_arm64_Load64, &berberis_arm64_load_recovery),
      Recovery(&berberis_arm64_Store8, &berberis_arm64_store_recovery),
      Recovery(&berberis_arm64_Store16, &berberis_arm64_store_recovery),
      Recovery(&berberis_arm64_Store32, &berberis_arm64_store_recovery),
      Recovery(&berberis_arm64_Store64, &berberis_arm64_store_recovery),
      Recovery(&berberis_arm64_ProbeWrite, &berberis_arm64_store_recovery),
  });
}

}  // namespace berberis::arm64
