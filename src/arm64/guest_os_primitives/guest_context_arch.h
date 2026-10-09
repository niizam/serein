// The ucontext a guest signal handler receives as its third argument, in the
// Linux arm64 layout (arch/arm64/include/uapi/asm/{ucontext,sigcontext}.h).
//
// Upstream runs guest signal handlers as nested guest calls (ProcessGuestSignal
// in guest_signal_handling_arch.cc): the context is saved here, the handler is
// called through GuestCall, and on return the context, possibly modified by
// the handler, is loaded back. No sigreturn trampoline is involved, so
// sa_restorer is never used (see guest_signal.cc).
//
// What the kernel puts in uc_mcontext.__reserved and what we provide:
//   fpsimd_context  yes: FPSR, FPCR, V0-V31
//   esr_context     no (only for faults; ESR_EL1 contents are rarely used)
//   sve/za/...      no (not advertised)
// uc_sigmask holds the signal mask from before delivery; ProcessGuestSignal
// (guest_signal_handling_arch.cc) installs it again when the handler returns,
// as rt_sigreturn does, so a handler can change it.

#ifndef BERBERIS_GUEST_OS_PRIMITIVES_ARM64_GUEST_CONTEXT_ARCH_H_
#define BERBERIS_GUEST_OS_PRIMITIVES_ARM64_GUEST_CONTEXT_ARCH_H_

#include <signal.h>  // stack_t

#include <cstdint>
#include <cstring>

#include "berberis/base/struct_check.h"
#include "berberis/guest_os_primitives/guest_signal.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

class GuestContext {
 public:
  GuestContext() = default;
  GuestContext(const GuestContext&) = delete;
  GuestContext& operator=(const GuestContext&) = delete;

  void Save(const CPUState* cpu) {
    // Fields that have no place in the ucontext (exclusive monitor, ...) are
    // kept as they were.
    cpu_ = *cpu;

    memset(&ctx_, 0, sizeof(ctx_));
    Guest_sigcontext& mc = ctx_.uc_mcontext;
    static_assert(sizeof(mc.regs) == sizeof(cpu->x));
    memcpy(mc.regs, cpu->x, sizeof(mc.regs));
    mc.sp = cpu->sp;
    mc.pc = cpu->insn_addr;
    mc.pstate = uint64_t{GetNzcv(*cpu)} << 28;

    Guest_fpsimd_context& fp = Fpsimd();
    fp.head.magic = kFpsimdMagic;
    fp.head.size = sizeof(Guest_fpsimd_context);
    fp.fpsr = cpu->emulated_fpsr;
    fp.fpcr = cpu->cached_fpcr;
    static_assert(sizeof(fp.vregs) == sizeof(cpu->v));
    memcpy(fp.vregs, cpu->v, sizeof(fp.vregs));
    // The record after fpsimd_context is the zero terminator (memset above).
  }

  void Restore(CPUState* cpu) const {
    *cpu = cpu_;

    const Guest_sigcontext& mc = ctx_.uc_mcontext;
    memcpy(cpu->x, mc.regs, sizeof(mc.regs));
    cpu->sp = mc.sp;
    cpu->insn_addr = mc.pc;
    SetNzcv(cpu, static_cast<uint8_t>((mc.pstate >> 28) & 0xf));

    // The kernel rejects a sigreturn whose first record isn't fpsimd_context;
    // we keep the current FP state in that case instead.
    const Guest_fpsimd_context& fp = Fpsimd();
    if (fp.head.magic == kFpsimdMagic && fp.head.size == sizeof(Guest_fpsimd_context)) {
      cpu->emulated_fpsr = fp.fpsr & kFpsrMask;
      cpu->cached_fpcr = fp.fpcr & kFpcrMask;
      memcpy(cpu->v, fp.vregs, sizeof(fp.vregs));
    }
  }

  void SetSigmask(const Guest_sigset_t& mask) { ctx_.uc_sigmask = mask; }
  const Guest_sigset_t& GetSigmask() const { return ctx_.uc_sigmask; }

  void* ptr() { return &ctx_; }
  static constexpr size_t kSize = 4560;  // sizeof(Guest_ucontext)

 private:
  // Same masks as the interpreter's MSR FPCR/FPSR (interpreter_impl.h).
  static constexpr uint32_t kFpcrMask = 0x07c00000;
  static constexpr uint32_t kFpsrMask = 0x0800009f;
  static constexpr uint32_t kFpsimdMagic = 0x46508001;

  struct Guest_aarch64_ctx {
    uint32_t magic;
    uint32_t size;
  };

  struct Guest_fpsimd_context {
    Guest_aarch64_ctx head;
    uint32_t fpsr;
    uint32_t fpcr;
    __uint128_t vregs[32];
  };

  struct Guest_sigcontext {
    uint64_t fault_address;
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
    alignas(16) uint8_t reserved[4096];
  };

  struct Guest_ucontext {
    uint64_t uc_flags;
    GuestAddr uc_link;
    // Same layout on arm64 and x86-64 (void*, int, size_t).
    stack_t uc_stack;
    Guest_sigset_t uc_sigmask;
    // Room for a 1024-bit sigset, as in the kernel's struct.
    uint8_t unused[1024 / 8 - sizeof(Guest_sigset_t)];
    alignas(16) Guest_sigcontext uc_mcontext;
  };

  CHECK_STRUCT_LAYOUT(Guest_fpsimd_context, 528 * 8, 128);
  CHECK_FIELD_LAYOUT(Guest_fpsimd_context, fpsr, 64, 32);
  CHECK_FIELD_LAYOUT(Guest_fpsimd_context, fpcr, 96, 32);
  CHECK_FIELD_LAYOUT(Guest_fpsimd_context, vregs, 128, 4096);

  CHECK_STRUCT_LAYOUT(Guest_sigcontext, 4384 * 8, 128);
  CHECK_FIELD_LAYOUT(Guest_sigcontext, regs, 64, 1984);
  CHECK_FIELD_LAYOUT(Guest_sigcontext, sp, 2048, 64);
  CHECK_FIELD_LAYOUT(Guest_sigcontext, pc, 2112, 64);
  CHECK_FIELD_LAYOUT(Guest_sigcontext, pstate, 2176, 64);
  CHECK_FIELD_LAYOUT(Guest_sigcontext, reserved, 2304, 4096 * 8);

  // sizeof(ucontext_t) is 4560 with glibc and bionic on arm64.
  CHECK_STRUCT_LAYOUT(Guest_ucontext, 4560 * 8, 128);
  static_assert(sizeof(Guest_ucontext) == kSize);
  CHECK_FIELD_LAYOUT(Guest_ucontext, uc_flags, 0, 64);
  CHECK_FIELD_LAYOUT(Guest_ucontext, uc_link, 64, 64);
  CHECK_FIELD_LAYOUT(Guest_ucontext, uc_stack, 128, 192);
  CHECK_FIELD_LAYOUT(Guest_ucontext, uc_sigmask, 320, 64);
  CHECK_FIELD_LAYOUT(Guest_ucontext, uc_mcontext, 1408, 4384 * 8);

  Guest_fpsimd_context& Fpsimd() {
    return *reinterpret_cast<Guest_fpsimd_context*>(ctx_.uc_mcontext.reserved);
  }
  const Guest_fpsimd_context& Fpsimd() const {
    return *reinterpret_cast<const Guest_fpsimd_context*>(ctx_.uc_mcontext.reserved);
  }

  static uint8_t GetNzcv(const CPUState& cpu) {
    return static_cast<uint8_t>(((cpu.flags & CPUState::kFlagNegative) ? 8 : 0) |
                                ((cpu.flags & CPUState::kFlagZero) ? 4 : 0) |
                                ((cpu.flags & CPUState::kFlagCarry) ? 2 : 0) |
                                ((cpu.flags & CPUState::kFlagOverflow) ? 1 : 0));
  }

  static void SetNzcv(CPUState* cpu, uint8_t nzcv) {
    cpu->flags = static_cast<uint16_t>(((nzcv & 8) ? CPUState::kFlagNegative : 0) |
                                       ((nzcv & 4) ? CPUState::kFlagZero : 0) |
                                       ((nzcv & 2) ? CPUState::kFlagCarry : 0) |
                                       ((nzcv & 1) ? CPUState::kFlagOverflow : 0));
  }

  Guest_ucontext ctx_;
  CPUState cpu_;
};

}  // namespace berberis

#endif  // BERBERIS_GUEST_OS_PRIMITIVES_ARM64_GUEST_CONTEXT_ARCH_H_
