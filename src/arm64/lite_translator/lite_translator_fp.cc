// FP compare, select, min/max and convert-to-integer templates of the ARM64
// lite translator (docs/jit.md, M8). As for the arithmetic templates
// (lite_translator_simd.cc), the host instruction is used only where it
// gives Arm's result and flags bit for bit; other cases go to an out-of-line
// interpreter call from the unmodified registers.

#include <cstddef>
#include <cstdint>

#include "berberis/guest_state/guest_state.h"
#include "berberis/lite_translator/arm64/lite_translator.h"
#include "berberis/runtime_primitives/platform.h"

namespace berberis::arm64 {

namespace {

using Assembler = LiteTranslator::Assembler;
using Condition = LiteTranslator::Condition;
using Operand = LiteTranslator::Operand;
using XMMRegister = Assembler::XMMRegister;

Operand State(int32_t offset) {
  return {.base = Assembler::rbp, .disp = offset};
}

Operand VReg(uint8_t reg, int32_t byte_offset = 0) {
  return State(static_cast<int32_t>(offsetof(ThreadState, cpu.v) + reg * 16 + byte_offset));
}

constexpr int32_t kFpcrOffset = offsetof(ThreadState, cpu.cached_fpcr);
constexpr int32_t kFlagsOffset = offsetof(ThreadState, cpu.flags);

}  // namespace

Assembler::Label* LiteTranslator::EmitFpcrGuard(const SimdArgs& args, Assembler::Label** slow) {
  *slow = as_.MakeLabel();
  Assembler::Label* resume = as_.MakeLabel();
  const SimdArgs* stored = new SimdArgs(args);
  simd_slow_paths_.push_back({*slow, resume, stored, pc_, cache_, {}});
  if (fpcr_checked_) {
    return resume;
  }
  Assembler::Label* fail = as_.MakeLabel();
  simd_slow_paths_.push_back({fail, nullptr, stored, pc_, cache_, {}, /*exit_after=*/true});
  as_.Cmpl(State(kFpcrOffset), 0);
  as_.Jcc(Condition::kNotEqual, *fail);
  fpcr_checked_ = true;
  return resume;
}

bool LiteTranslator::TrySimdFpMisc(const SimdArgs& args) {
  const uint8_t size = args.size;
  if (size != 2 && size != 3) {
    return false;  // half precision: interpreter
  }
  const bool dbl = size == 3;
  switch (args.op) {
    case VecOp::kFmax:
    case VecOp::kFmin:
    case VecOp::kFmaxnm:
    case VecOp::kFminnm: {
      // Without NaN operands FMAXNM/FMINNM equal FMAX/FMIN, and x86 MAX/MIN
      // equal Arm's except for (+0, -0), where x86 returns the second
      // operand: computing both operand orders and requiring the same bits
      // rules that out. No flags (FPCR default, so no flush to zero).
      if (!args.scalar && dbl && !args.q) {
        return false;
      }
      bool max = args.op == VecOp::kFmax || args.op == VecOp::kFmaxnm;
      unsigned lanes = args.scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpcrGuard(args, &slow);
      as_.Movdqu(as_.xmm0, VReg(args.rn));
      as_.Movdqu(as_.xmm1, VReg(args.rm));
      as_.Movdqa(as_.xmm2, as_.xmm0);
      as_.Movdqa(as_.xmm3, as_.xmm1);
      if (dbl) {
        max ? as_.Maxpd(as_.xmm2, as_.xmm1) : as_.Minpd(as_.xmm2, as_.xmm1);
        max ? as_.Maxpd(as_.xmm3, as_.xmm0) : as_.Minpd(as_.xmm3, as_.xmm0);
        as_.Cmpunordpd(as_.xmm0, as_.xmm1);
        as_.Movmskpd(as_.rax, as_.xmm0);
        as_.Pcmpeqq(as_.xmm3, as_.xmm2);
        as_.Movmskpd(as_.rcx, as_.xmm3);
      } else {
        max ? as_.Maxps(as_.xmm2, as_.xmm1) : as_.Minps(as_.xmm2, as_.xmm1);
        max ? as_.Maxps(as_.xmm3, as_.xmm0) : as_.Minps(as_.xmm3, as_.xmm0);
        as_.Cmpunordps(as_.xmm0, as_.xmm1);
        as_.Movmskps(as_.rax, as_.xmm0);
        as_.Pcmpeqd(as_.xmm3, as_.xmm2);
        as_.Movmskps(as_.rcx, as_.xmm3);
      }
      // Slow if any lane is unordered or the two orders differ.
      as_.Notl(as_.rcx);
      as_.Orl(as_.rax, as_.rcx);
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      as_.Jcc(Condition::kNotZero, *slow);
      StoreVResult(as_.xmm2, args);
      BindResume(resume);
      return true;
    }
    case VecOp::kFcmp: {
      // NZCV: equal 0110, less 1000, greater 0010; unordered (0011, and IOC
      // for signalling NaNs or FCMPE) takes the slow path.
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpcrGuard(args, &slow);
      dbl ? as_.Movsd(as_.xmm0, VReg(args.rn)) : as_.Movss(as_.xmm0, VReg(args.rn));
      if (args.imm & 2) {
        as_.Xorps(as_.xmm1, as_.xmm1);
      } else {
        dbl ? as_.Movsd(as_.xmm1, VReg(args.rm)) : as_.Movss(as_.xmm1, VReg(args.rm));
      }
      dbl ? as_.Ucomisd(as_.xmm0, as_.xmm1) : as_.Ucomiss(as_.xmm0, as_.xmm1);
      as_.Jcc(Condition::kParityEven, *slow);  // PF = 1: unordered
      as_.Setcc(Condition::kBelow, as_.rax);       // N
      as_.Setcc(Condition::kEqual, as_.rcx);       // Z
      as_.Setcc(Condition::kAboveEqual, as_.rdx);  // C
      as_.Movzxbl(as_.rax, as_.rax);
      as_.Movzxbl(as_.rcx, as_.rcx);
      as_.Movzxbl(as_.rdx, as_.rdx);
      as_.Shll(as_.rax, int8_t{15});
      as_.Shll(as_.rcx, int8_t{14});
      as_.Shll(as_.rdx, int8_t{8});
      as_.Orl(as_.rax, as_.rcx);
      as_.Orl(as_.rax, as_.rdx);
      as_.Movw(State(kFlagsOffset), as_.rax);
      BindResume(resume);
      return true;
    }
    case VecOp::kFcsel: {
      // A bit copy of Vn or Vm's lane 0; the rest of Vd is zeroed.
      auto cond = static_cast<Cond>(args.imm);
      if (cond == Cond::kAL || cond == Cond::kNV) {
        return false;
      }
      dbl ? as_.Movq(as_.rcx, VReg(args.rn)) : as_.Movl(as_.rcx, VReg(args.rn));
      dbl ? as_.Movq(as_.rdx, VReg(args.rm)) : as_.Movl(as_.rdx, VReg(args.rm));
      Condition holds = LoadFlagsForCond(cond);
      as_.Cmovq(static_cast<Condition>(static_cast<int>(holds) ^ 1), as_.rcx, as_.rdx);
      as_.Movq(VReg(args.rd), as_.rcx);
      as_.Movq(VReg(args.rd, 8), 0);
      return true;
    }
    case VecOp::kFcvtToGeneral: {
      // Signed, no fixed point, rounding toward zero, to nearest even (the
      // default MXCSR), down or up. x86's "integer indefinite" result (NaN,
      // out of range, or that exact value) takes the slow path; inexact
      // results need FPSR.IXC already set (EmitFpGuards).
      if ((args.imm2 & kFpIntUnsigned) || args.imm64 != 0) {
        return false;
      }
      int8_t round_mode;  // ROUNDSS immediate, or -1 for none
      switch (args.imm) {
        case kFpRoundZero:
        case kFpRoundTieEven:
          round_mode = -1;
          break;
        case kFpRoundNegInf:
          round_mode = 1;
          break;
        case kFpRoundPosInf:
          round_mode = 2;
          break;
        default:
          return false;
      }
      if (round_mode >= 0 && !host_platform::kHasSSE4_1) {
        return false;
      }
      const bool sf = args.imm2 & kFpInt64;
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      dbl ? as_.Movsd(as_.xmm0, VReg(args.rn)) : as_.Movss(as_.xmm0, VReg(args.rn));
      if (round_mode >= 0) {
        dbl ? as_.Roundsd(as_.xmm0, as_.xmm0, round_mode)
            : as_.Roundss(as_.xmm0, as_.xmm0, round_mode);
      }
      bool truncate = args.imm != kFpRoundTieEven;
      if (sf) {
        dbl ? (truncate ? as_.Cvttsd2siq(as_.rax, as_.xmm0) : as_.Cvtsd2siq(as_.rax, as_.xmm0))
            : (truncate ? as_.Cvttss2siq(as_.rax, as_.xmm0) : as_.Cvtss2siq(as_.rax, as_.xmm0));
        as_.Movq(as_.rcx, static_cast<int64_t>(0x8000000000000000ULL));
        as_.Cmpq(as_.rax, as_.rcx);
      } else {
        dbl ? (truncate ? as_.Cvttsd2sil(as_.rax, as_.xmm0) : as_.Cvtsd2sil(as_.rax, as_.xmm0))
            : (truncate ? as_.Cvttss2sil(as_.rax, as_.xmm0) : as_.Cvtss2sil(as_.rax, as_.xmm0));
        as_.Cmpl(as_.rax, static_cast<int32_t>(0x80000000));
      }
      as_.Jcc(Condition::kEqual, *slow);
      StoreReg(args.rd, as_.rax, sf);
      BindResume(resume);
      return true;
    }
    case VecOp::kFcvtToInt: {
      // Vector FCVTZS on singles; lanes equal to 0x80000000 (NaN, out of
      // range, or exactly INT32_MIN) take the slow path.
      if (dbl || args.scalar || args.imm != kFpRoundZero || (args.imm2 & 1) ||
          args.imm64 != 0) {
        return false;
      }
      unsigned lanes = args.q ? 4 : 2;
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      as_.Cvttps2dq(as_.xmm0, VReg(args.rn));
      as_.Movl(as_.rax, static_cast<int32_t>(0x80000000));
      as_.Movd(as_.xmm1, as_.rax);
      as_.Pshufd(as_.xmm1, as_.xmm1, int8_t{0});
      as_.Pcmpeqd(as_.xmm1, as_.xmm0);
      as_.Movmskps(as_.rax, as_.xmm1);
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      as_.Jcc(Condition::kNotZero, *slow);
      StoreVResult(as_.xmm0, args);
      BindResume(resume);
      return true;
    }
    default:
      return false;
  }
}

}  // namespace berberis::arm64
