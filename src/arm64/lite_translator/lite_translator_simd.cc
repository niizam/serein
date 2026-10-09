// SIMD&FP templates of the ARM64 lite translator (docs/jit.md, step 3).
//
// Bit-exact operations (moves, logical, integer add/sub, lane copies, FABS/
// FNEG) are plain SSE on the V registers in ThreadState. FP arithmetic runs on
// the host's SSE/FMA3 only when that gives Arm's result bit for bit, as in
// the FP core's fast path (fp_arm64.cc): FPCR at its defaults (round to
// nearest, no FZ/DN/AHP), FPSR.IXC already set (sticky, so inexactness needn't
// be detected), host MXCSR at its defaults, and no lane of the result
// infinite, NaN, or in the lowest normal binade or below (where Arm's NaN,
// tininess and zero rules differ or flags beyond IXC arise). Otherwise the
// instruction goes to an out-of-line interpreter call that recomputes it from
// the unmodified registers. Anything without a template returns false and is
// handled by CallInterpreter.

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "berberis/base/checks.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/lite_translator/arm64/lite_translator.h"
#include "berberis/runtime_primitives/platform.h"

namespace berberis::arm64 {

namespace {

using Assembler = LiteTranslator::Assembler;
using Condition = LiteTranslator::Condition;
using Operand = LiteTranslator::Operand;
using XMMRegister = Assembler::XMMRegister;

constexpr uint32_t kFpsrIxc = 1u << 4;

Operand State(int32_t offset) {
  return {.base = Assembler::rbp, .disp = offset};
}


constexpr int32_t kFpcrOffset = offsetof(ThreadState, cpu.cached_fpcr);
constexpr int32_t kFpsrOffset = offsetof(ThreadState, cpu.emulated_fpsr);

bool IsFpArith(VecOp op) {
  switch (op) {
    case VecOp::kFadd:
    case VecOp::kFsub:
    case VecOp::kFmul:
    case VecOp::kFdiv:
    case VecOp::kFmla:
    case VecOp::kFmls:
    case VecOp::kFmadd:
    case VecOp::kFmsub:
    case VecOp::kFnmadd:
    case VecOp::kFnmsub:
    case VecOp::kFrecps:
      return true;
    default:
      return false;
  }
}

bool IsFused(VecOp op) {
  return op == VecOp::kFmla || op == VecOp::kFmls || op == VecOp::kFmadd ||
         op == VecOp::kFmsub || op == VecOp::kFnmadd || op == VecOp::kFnmsub ||
         op == VecOp::kFrecps;
}

}  // namespace

void LiteTranslator::StoreVResult(XMMRegister value, const SimdArgs& args) {
  if (args.scalar) {
    if (args.size == 2) {
      as_.Xorps(as_.xmm5, as_.xmm5);
      as_.Movss(as_.xmm5, value);  // register form: merges lane 0 only
      value = as_.xmm5;
    } else {
      as_.Movq(value, value);  // zeroes the upper 64 bits
    }
  } else if (!args.q) {
    as_.Movq(value, value);
  }
  StoreV(args.rd, value);
}

Assembler::Label* LiteTranslator::EmitFpGuards(const SimdArgs& args, Assembler::Label** slow) {
  *slow = as_.MakeLabel();
  Assembler::Label* resume = as_.MakeLabel();
  const SimdArgs* stored = new SimdArgs(args);
  simd_slow_paths_.push_back({*slow, resume, stored, pc_, cache_, {}});
  if (fp_checked_ && GetLiteOptions().region_fp_guards) {
    return resume;
  }
  Assembler::Label* fail = as_.MakeLabel();
  simd_slow_paths_.push_back({fail, nullptr, stored, pc_, cache_, {}, /*exit_after=*/true});
  as_.Cmpl(State(kFpcrOffset), 0);
  as_.Jcc(Condition::kNotEqual, *fail);
  as_.Testl(State(kFpsrOffset), static_cast<int32_t>(kFpsrIxc));
  as_.Jcc(Condition::kZero, *fail);
  // Host MXCSR: all exceptions masked, round to nearest, no FTZ/DAZ.
  as_.Subq(as_.rsp, 16);
  as_.Stmxcsr({.base = as_.rsp});
  as_.Movl(as_.rax, {.base = as_.rsp});
  as_.Addq(as_.rsp, 16);
  as_.Andl(as_.rax, ~0x3f);
  as_.Cmpl(as_.rax, 0x1f80);
  as_.Jcc(Condition::kNotEqual, *fail);
  fp_checked_ = fpcr_checked_ = true;
  return resume;
}

void LiteTranslator::EmitFpResultCheck(XMMRegister result,
                                       uint8_t size,
                                       unsigned lanes,
                                       TinyResult tiny,
                                       Assembler::Label* slow) {
  const int32_t lane_mask = static_cast<int32_t>((1u << lanes) - 1);
  // Exponent field of each lane (for doubles: the high dword of each lane,
  // gathered into dwords 0 and 1, so mask bits match movmskpd's).
  uint32_t exp_mask = size == 2 ? 0x7f800000 : 0x7ff00000;
  uint32_t tiny_limit = size == 2 ? 0x01000000 : 0x00200000;  // biased exponent <= 1
  if (size == 2) {
    as_.Movdqa(as_.xmm4, result);
  } else {
    as_.Pshufd(as_.xmm4, result, int8_t{static_cast<int8_t>(0xdd)});  // high dwords
  }
  as_.Movl(as_.rax, exp_mask);
  as_.Movd(as_.xmm3, as_.rax);
  as_.Pshufd(as_.xmm3, as_.xmm3, int8_t{0});
  as_.Pand(as_.xmm4, as_.xmm3);
  as_.Movdqa(as_.xmm2, as_.xmm4);
  as_.Pcmpeqd(as_.xmm2, as_.xmm3);  // infinite or NaN
  if (tiny == TinyResult::kExact) {
    as_.Movmskps(as_.rax, as_.xmm2);
    as_.Testl(as_.rax, lane_mask);
    as_.Jcc(Condition::kNotZero, *slow);
    return;
  }
  as_.Movl(as_.rax, tiny_limit);
  as_.Movd(as_.xmm3, as_.rax);
  as_.Pshufd(as_.xmm3, as_.xmm3, int8_t{0});
  as_.Pcmpgtd(as_.xmm3, as_.xmm4);  // tiny or zero
  if (tiny == TinyResult::kSlow) {
    as_.Por(as_.xmm2, as_.xmm3);
    as_.Movmskps(as_.rax, as_.xmm2);
    as_.Testl(as_.rax, lane_mask);
    as_.Jcc(Condition::kNotZero, *slow);
    return;
  }
  // kExactIfOperandZero: infinite/NaN lanes are slow; tiny/zero lanes are
  // slow unless an operand lane is zero (then the product is an exact zero).
  as_.Movmskps(as_.rax, as_.xmm2);
  as_.Testl(as_.rax, lane_mask);
  as_.Jcc(Condition::kNotZero, *slow);
  as_.Movmskps(as_.rax, as_.xmm3);
  as_.Testl(as_.rax, lane_mask);
  Assembler::Label* done = as_.MakeLabel();
  as_.Jcc(Condition::kZero, *done);
  as_.Pxor(as_.xmm4, as_.xmm4);
  as_.Movdqa(as_.xmm5, as_.xmm1);
  as_.Movdqa(as_.xmm7, as_.xmm6);
  if (size == 2) {
    as_.Cmpeqps(as_.xmm5, as_.xmm4);
    if (tiny == TinyResult::kExactIfOperandZero) {
      as_.Cmpeqps(as_.xmm7, as_.xmm4);
      as_.Por(as_.xmm5, as_.xmm7);
    }
    as_.Movmskps(as_.rcx, as_.xmm5);
  } else {
    as_.Cmpeqpd(as_.xmm5, as_.xmm4);
    if (tiny == TinyResult::kExactIfOperandZero) {
      as_.Cmpeqpd(as_.xmm7, as_.xmm4);
      as_.Por(as_.xmm5, as_.xmm7);
    }
    as_.Movmskpd(as_.rcx, as_.xmm5);
  }
  as_.Notl(as_.rcx);
  as_.Andl(as_.rax, as_.rcx);
  as_.Testl(as_.rax, lane_mask);
  as_.Jcc(Condition::kNotZero, *slow);
  as_.Bind(done);
}

bool LiteTranslator::TrySimdFpArith(const SimdArgs& args) {
  if (args.size != 2 && args.size != 3) {
    return false;
  }
  if (IsFused(args.op) && !host_platform::kHasFMA) {
    return false;
  }
  bool scalar_3src = args.op == VecOp::kFmadd || args.op == VecOp::kFmsub ||
                     args.op == VecOp::kFnmadd || args.op == VecOp::kFnmsub;
  bool scalar = args.scalar || scalar_3src;
  if (!scalar && args.size == 3 && !args.q) {
    return false;
  }
  if (args.indexed && args.op != VecOp::kFmul && args.op != VecOp::kFmla &&
      args.op != VecOp::kFmls) {
    return false;
  }
  bool dbl = args.size == 3;
  unsigned lanes = scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);

  Assembler::Label* slow;
  Assembler::Label* resume = EmitFpGuards(args, &slow);

  // xmm0: accumulator / first operand and result; xmm1: Vn; xmm6: Vm.
  if (args.op == VecOp::kFrecps) {
    // FRECPS: 2.0 - Vn * Vm, fused. Arm's 0 * inf = 2.0 case gives NaN here,
    // which the result check sends to the slow path.
    LoadV(as_.xmm1, args.rn);
    LoadV(as_.xmm6, args.rm);
    as_.Movq(as_.rax, static_cast<int64_t>(dbl ? 0x4000000000000000ULL : 0x4000000040000000ULL));
    as_.Movq(as_.xmm0, as_.rax);
    as_.Punpcklqdq(as_.xmm0, as_.xmm0);
  } else if (scalar_3src) {
    LoadV(as_.xmm0, args.imm);  // Ra
    LoadV(as_.xmm1, args.rn);
    LoadV(as_.xmm6, args.rm);
  } else if (IsFused(args.op)) {
    LoadV(as_.xmm0, args.rd);
    LoadV(as_.xmm1, args.rn);
    LoadV(as_.xmm6, args.rm);
  } else {
    LoadV(as_.xmm0, args.rn);
    LoadV(as_.xmm6, args.rm);
    as_.Movdqa(as_.xmm1, as_.xmm0);  // Vn, for the result check
  }
  if (args.indexed) {  // broadcast Vm's lane imm
    if (dbl) {
      args.imm ? as_.Punpckhqdq(as_.xmm6, as_.xmm6) : as_.Punpcklqdq(as_.xmm6, as_.xmm6);
    } else {
      as_.Pshufd(as_.xmm6, as_.xmm6, static_cast<int8_t>(args.imm * 0x55));
    }
  }

  switch (args.op) {
    case VecOp::kFadd:
      scalar ? (dbl ? as_.Addsd(as_.xmm0, as_.xmm6) : as_.Addss(as_.xmm0, as_.xmm6))
             : (dbl ? as_.Addpd(as_.xmm0, as_.xmm6) : as_.Addps(as_.xmm0, as_.xmm6));
      break;
    case VecOp::kFsub:
      scalar ? (dbl ? as_.Subsd(as_.xmm0, as_.xmm6) : as_.Subss(as_.xmm0, as_.xmm6))
             : (dbl ? as_.Subpd(as_.xmm0, as_.xmm6) : as_.Subps(as_.xmm0, as_.xmm6));
      break;
    case VecOp::kFmul:
      scalar ? (dbl ? as_.Mulsd(as_.xmm0, as_.xmm6) : as_.Mulss(as_.xmm0, as_.xmm6))
             : (dbl ? as_.Mulpd(as_.xmm0, as_.xmm6) : as_.Mulps(as_.xmm0, as_.xmm6));
      break;
    case VecOp::kFdiv:
      scalar ? (dbl ? as_.Divsd(as_.xmm0, as_.xmm6) : as_.Divss(as_.xmm0, as_.xmm6))
             : (dbl ? as_.Divpd(as_.xmm0, as_.xmm6) : as_.Divps(as_.xmm0, as_.xmm6));
      break;
    case VecOp::kFmla:  // Vd + Vn * Vm
    case VecOp::kFmadd:  // Ra + Vn * Vm
      scalar ? (dbl ? as_.Vfmadd231sd(as_.xmm0, as_.xmm1, as_.xmm6)
                    : as_.Vfmadd231ss(as_.xmm0, as_.xmm1, as_.xmm6))
             : (dbl ? as_.Vfmadd231pd(as_.xmm0, as_.xmm1, as_.xmm6)
                    : as_.Vfmadd231ps(as_.xmm0, as_.xmm1, as_.xmm6));
      break;
    case VecOp::kFmls:    // Vd - Vn * Vm
    case VecOp::kFmsub:   // Ra - Vn * Vm
    case VecOp::kFrecps:  // 2.0 - Vn * Vm
      scalar ? (dbl ? as_.Vfnmadd231sd(as_.xmm0, as_.xmm1, as_.xmm6)
                    : as_.Vfnmadd231ss(as_.xmm0, as_.xmm1, as_.xmm6))
             : (dbl ? as_.Vfnmadd231pd(as_.xmm0, as_.xmm1, as_.xmm6)
                    : as_.Vfnmadd231ps(as_.xmm0, as_.xmm1, as_.xmm6));
      break;
    case VecOp::kFnmadd:  // -Ra - Vn * Vm
      dbl ? as_.Vfnmsub231sd(as_.xmm0, as_.xmm1, as_.xmm6)
          : as_.Vfnmsub231ss(as_.xmm0, as_.xmm1, as_.xmm6);
      break;
    case VecOp::kFnmsub:  // -Ra + Vn * Vm
      dbl ? as_.Vfmsub231sd(as_.xmm0, as_.xmm1, as_.xmm6)
          : as_.Vfmsub231ss(as_.xmm0, as_.xmm1, as_.xmm6);
      break;
    default:
      LOG_ALWAYS_FATAL("not an FP arithmetic op");
  }

  // Fused ops: with a zero multiplicand the result is exactly the addend.
  TinyResult tiny = args.op == VecOp::kFadd || args.op == VecOp::kFsub ? TinyResult::kExact
                    : args.op == VecOp::kFmul || IsFused(args.op)
                        ? TinyResult::kExactIfOperandZero
                    : args.op == VecOp::kFdiv ? TinyResult::kExactIfFirstZero
                                              : TinyResult::kSlow;
  EmitFpResultCheck(as_.xmm0, args.size, lanes, tiny, slow);
  SimdArgs store_args = args;
  store_args.scalar = scalar;
  StoreVResult(as_.xmm0, store_args);
  BindResume(resume);
  return true;
}

bool LiteTranslator::TrySimdCopy(const SimdArgs& args) {
  const int32_t esize = 1 << args.size;
  switch (args.op) {
    case VecOp::kUmov: {  // rd: W (zero-extended) or X
      LoadV(as_.xmm0, args.rn);
      if (args.imm) {
        as_.Psrldq(as_.xmm0, static_cast<int8_t>(args.imm * esize));
      }
      as_.Movq(as_.rcx, as_.xmm0);
      switch (args.size) {
        case 0:
          as_.Movzxbl(as_.rcx, as_.rcx);
          break;
        case 1:
          as_.Movzxwl(as_.rcx, as_.rcx);
          break;
        case 2:
          as_.Movl(as_.rcx, as_.rcx);
          break;
        default:
          break;
      }
      StoreReg(args.rd, as_.rcx, true);
      return true;
    }
    case VecOp::kInsGeneral: {
      LoadReg(as_.rcx, args.rn, true);
      Operand lane = VMem(args.rd, args.imm * esize);
      switch (args.size) {
        case 0:
          as_.Movb(lane, as_.rcx);
          break;
        case 1:
          as_.Movw(lane, as_.rcx);
          break;
        case 2:
          as_.Movl(lane, as_.rcx);
          break;
        default:
          as_.Movq(lane, as_.rcx);
          break;
      }
      return true;
    }
    case VecOp::kInsElement: {
      Operand src = VMem(args.rn, args.imm2 * esize);
      Operand dst = VMem(args.rd, args.imm * esize);
      switch (args.size) {
        case 0:
          as_.Movzxbl(as_.rcx, src);
          as_.Movb(dst, as_.rcx);
          break;
        case 1:
          as_.Movzxwl(as_.rcx, src);
          as_.Movw(dst, as_.rcx);
          break;
        case 2:
          as_.Movl(as_.rcx, src);
          as_.Movl(dst, as_.rcx);
          break;
        default:
          as_.Movq(as_.rcx, src);
          as_.Movq(dst, as_.rcx);
          break;
      }
      return true;
    }
    case VecOp::kDupGeneral:
      if (args.size == 0 && !host_platform::kHasSSSE3) {
        return false;
      }
      LoadReg(as_.rcx, args.rn, true);
      if (args.size == 0) {
        as_.Movd(as_.xmm0, as_.rcx);
        as_.Pxor(as_.xmm1, as_.xmm1);
        as_.Pshufb(as_.xmm0, as_.xmm1);  // byte 0 everywhere
      } else if (args.size == 1) {
        as_.Movd(as_.xmm0, as_.rcx);
        as_.Pshuflw(as_.xmm0, as_.xmm0, int8_t{0});
        as_.Punpcklqdq(as_.xmm0, as_.xmm0);
      } else if (args.size == 2) {
        as_.Movd(as_.xmm0, as_.rcx);
        as_.Pshufd(as_.xmm0, as_.xmm0, int8_t{0});
      } else {
        as_.Movq(as_.xmm0, as_.rcx);
        as_.Punpcklqdq(as_.xmm0, as_.xmm0);
      }
      StoreVResult(as_.xmm0, args);
      return true;
    case VecOp::kDupElement:
      if (args.scalar) {  // MOV Vd<size>, Vn.T[index]: the rest of Vd is zeroed
        LoadV(as_.xmm0, args.rn);
        if (args.imm) {
          as_.Psrldq(as_.xmm0, static_cast<int8_t>(args.imm * esize));
        }
        if (args.size == 3) {
          as_.Movq(as_.xmm0, as_.xmm0);
        } else {
          as_.Movd(as_.rcx, as_.xmm0);
          if (args.size == 0) {
            as_.Movzxbl(as_.rcx, as_.rcx);
          } else if (args.size == 1) {
            as_.Movzxwl(as_.rcx, as_.rcx);
          }
          as_.Movd(as_.xmm0, as_.rcx);
        }
        StoreV(args.rd, as_.xmm0);
        return true;
      }
      if (args.size < 2) {
        return false;
      }
      LoadV(as_.xmm0, args.rn);
      if (args.size == 2) {
        as_.Pshufd(as_.xmm0, as_.xmm0, static_cast<int8_t>(args.imm * 0x55));
      } else {
        args.imm ? as_.Punpckhqdq(as_.xmm0, as_.xmm0) : as_.Punpcklqdq(as_.xmm0, as_.xmm0);
      }
      StoreVResult(as_.xmm0, args);
      return true;
    default:
      return false;
  }
}

bool LiteTranslator::TrySimdTemplate(const SimdArgs& args) {
  if (IsFpArith(args.op)) {
    return TrySimdFpArith(args);
  }
  switch (args.op) {
    case VecOp::kAnd:
    case VecOp::kOrr:
    case VecOp::kEor:
    case VecOp::kBic:
      if (args.scalar) {
        return false;
      }
      LoadV(as_.xmm0, args.rn);
      LoadV(as_.xmm1, args.rm);
      switch (args.op) {
        case VecOp::kAnd:
          as_.Pand(as_.xmm0, as_.xmm1);
          break;
        case VecOp::kOrr:
          as_.Por(as_.xmm0, as_.xmm1);
          break;
        case VecOp::kEor:
          as_.Pxor(as_.xmm0, as_.xmm1);
          break;
        default:  // BIC: Vn AND NOT Vm
          as_.Pandn(as_.xmm1, as_.xmm0);
          as_.Movdqa(as_.xmm0, as_.xmm1);
          break;
      }
      StoreVResult(as_.xmm0, args);
      return true;
    case VecOp::kAdd:
    case VecOp::kSub:
      if (args.scalar && args.size != 3) {
        return false;
      }
      LoadV(as_.xmm0, args.rn);
      LoadV(as_.xmm1, args.rm);
      if (args.op == VecOp::kAdd) {
        args.size == 0   ? as_.Paddb(as_.xmm0, as_.xmm1)
        : args.size == 1 ? as_.Paddw(as_.xmm0, as_.xmm1)
        : args.size == 2 ? as_.Paddd(as_.xmm0, as_.xmm1)
                         : as_.Paddq(as_.xmm0, as_.xmm1);
      } else {
        args.size == 0   ? as_.Psubb(as_.xmm0, as_.xmm1)
        : args.size == 1 ? as_.Psubw(as_.xmm0, as_.xmm1)
        : args.size == 2 ? as_.Psubd(as_.xmm0, as_.xmm1)
                         : as_.Psubq(as_.xmm0, as_.xmm1);
      }
      StoreVResult(as_.xmm0, args);
      return true;
    case VecOp::kMovi:
      if (args.scalar) {
        return false;
      }
      as_.Movq(as_.rax, static_cast<int64_t>(args.imm64));
      as_.Movq(as_.xmm0, as_.rax);
      as_.Punpcklqdq(as_.xmm0, as_.xmm0);
      StoreVResult(as_.xmm0, args);
      return true;
    case VecOp::kFmovReg:  // the rest of Vd is zeroed
      if (args.size != 2 && args.size != 3) {
        return false;
      }
      LoadV(as_.xmm0, args.rn);
      if (args.size == 2) {
        as_.Movd(as_.rcx, as_.xmm0);
        as_.Movd(as_.xmm0, as_.rcx);  // zeroes the rest
      } else {
        as_.Movq(as_.xmm0, as_.xmm0);
      }
      StoreV(args.rd, as_.xmm0);
      return true;
    case VecOp::kFmovImm:
      as_.Movq(as_.rcx, static_cast<int64_t>(args.imm64));
      as_.Movq(as_.xmm0, as_.rcx);
      StoreV(args.rd, as_.xmm0);
      return true;
    case VecOp::kFmovToGeneral:
      if (args.size != 2 && args.size != 3) {
        return false;
      }
      LoadV(as_.xmm0, args.rn);
      if (args.size == 2) {
        as_.Movd(as_.rcx, as_.xmm0);
        StoreReg(args.rd, as_.rcx, false);
      } else {
        if (args.imm) {
          as_.Psrldq(as_.xmm0, int8_t{8});
        }
        as_.Movq(as_.rcx, as_.xmm0);
        StoreReg(args.rd, as_.rcx, true);
      }
      return true;
    case VecOp::kFmovFromGeneral:
      if (args.size == 2) {
        LoadReg(as_.rcx, args.rn, false);
        as_.Movd(as_.xmm0, as_.rcx);  // zeroes the rest
      } else if (args.size == 3) {
        LoadReg(as_.rcx, args.rn, true);
        if (args.imm) {  // to V.D[1], keeping the low half
          LoadV(as_.xmm0, args.rd);
          as_.Movq(as_.xmm1, as_.rcx);
          as_.Punpcklqdq(as_.xmm0, as_.xmm1);
        } else {
          as_.Movq(as_.xmm0, as_.rcx);
        }
      } else {
        return false;
      }
      StoreV(args.rd, as_.xmm0);
      return true;
    case VecOp::kFabs:
    case VecOp::kFneg: {
      if (args.size != 2 && args.size != 3) {
        return false;
      }
      // Sign-bit masks: bit operations, no FPCR/FPSR interaction.
      LoadV(as_.xmm0, args.rn);
      uint64_t sign = args.size == 2 ? 0x8000000080000000ULL : 0x8000000000000000ULL;
      as_.Movq(as_.rax, static_cast<int64_t>(args.op == VecOp::kFabs ? ~sign : sign));
      as_.Movq(as_.xmm1, as_.rax);
      as_.Punpcklqdq(as_.xmm1, as_.xmm1);
      args.op == VecOp::kFabs ? as_.Pand(as_.xmm0, as_.xmm1) : as_.Pxor(as_.xmm0, as_.xmm1);
      StoreVResult(as_.xmm0, args);
      return true;
    }
    default:
      return TrySimdCopy(args) || TrySimdPermute(args) || TrySimdIntLane(args) ||
             TrySimdWiden(args) || TrySimdFpMisc(args) || TrySimdFpConvert(args) ||
             TrySimdTable(args);
  }
}

namespace {

// pshufb masks for LDn/STn (n = selem 2..4), built at translation time and
// kept for the life of the translation (16-byte aligned for SSE operands).
uint8_t* NewMasks(size_t count) {
  void* p = aligned_alloc(16, count * 16);
  CHECK(p);
  return static_cast<uint8_t*>(p);
}

}  // namespace

bool LiteTranslator::TrySimdStruct(const SimdStructArgs& args) {
  const int32_t ebytes = 1 << args.size_log2;
  const int32_t reg_bytes = args.q ? 16 : 8;
  const XMMRegister in[4] = {as_.xmm0, as_.xmm1, as_.xmm2, as_.xmm3};
  const XMMRegister out[4] = {as_.xmm4, as_.xmm5, as_.xmm6, as_.xmm7};

  if (args.single) {
    // One lane per register: loads go through GPRs, committed after all of
    // them; stores only for one element (a single host store).
    if (!args.load && args.selem != 1) {
      return false;
    }
    LoadReg(as_.rcx, args.rn, true);
    as_.Movq(as_.rdx, as_.rcx);
    ApplyTbi(as_.rdx);
    const LiteTranslator::Register gpr[4] = {as_.rax, as_.r8, as_.r9, as_.r10};
    for (int s = 0; s < args.selem; s++) {
      Operand mem{.base = as_.rdx, .disp = s * ebytes};
      uint8_t vt = static_cast<uint8_t>((args.rt + s) % 32);
      Operand lane = VMem(vt, args.index * ebytes);
      if (args.load) {
        RecoveryPoint();
        switch (ebytes) {
          case 1:
            as_.Movzxbl(gpr[s], mem);
            break;
          case 2:
            as_.Movzxwl(gpr[s], mem);
            break;
          case 4:
            as_.Movl(gpr[s], mem);
            break;
          default:
            as_.Movq(gpr[s], mem);
            break;
        }
      } else {
        switch (ebytes) {
          case 1:
            as_.Movzxbl(as_.rax, lane);
            RecoveryPoint();
            as_.Movb(mem, as_.rax);
            break;
          case 2:
            as_.Movzxwl(as_.rax, lane);
            RecoveryPoint();
            as_.Movw(mem, as_.rax);
            break;
          case 4:
            as_.Movl(as_.rax, lane);
            RecoveryPoint();
            as_.Movl(mem, as_.rax);
            break;
          default:
            as_.Movq(as_.rax, lane);
            RecoveryPoint();
            as_.Movq(mem, as_.rax);
            break;
        }
      }
    }
    if (args.load) {
      for (int s = 0; s < args.selem; s++) {
        Operand lane = VMem(static_cast<uint8_t>((args.rt + s) % 32), args.index * ebytes);
        switch (ebytes) {
          case 1:
            as_.Movb(lane, gpr[s]);
            break;
          case 2:
            as_.Movw(lane, gpr[s]);
            break;
          case 4:
            as_.Movl(lane, gpr[s]);
            break;
          default:
            as_.Movq(lane, gpr[s]);
            break;
        }
      }
    }
  } else if (args.replicate) {
    // LD1R: one element into every lane.
    if (args.selem != 1) {
      return false;
    }
    LoadReg(as_.rcx, args.rn, true);
    as_.Movq(as_.rdx, as_.rcx);
    ApplyTbi(as_.rdx);
    Operand mem{.base = as_.rdx};
    RecoveryPoint();
    switch (ebytes) {
      case 1:
        as_.Movzxbl(as_.rax, mem);
        as_.Movq(as_.r8, int64_t{0x0101010101010101});
        as_.Imulq(as_.rax, as_.r8);
        break;
      case 2:
        as_.Movzxwl(as_.rax, mem);
        as_.Movq(as_.r8, int64_t{0x0001000100010001});
        as_.Imulq(as_.rax, as_.r8);
        break;
      case 4:
        as_.Movl(as_.rax, mem);
        as_.Movq(as_.r8, as_.rax);
        as_.Shlq(as_.r8, int8_t{32});
        as_.Orq(as_.rax, as_.r8);
        break;
      default:
        as_.Movq(as_.rax, mem);
        break;
    }
    as_.Movq(as_.xmm0, as_.rax);
    if (args.q) {
      as_.Punpcklqdq(as_.xmm0, as_.xmm0);
    }
    StoreV(args.rt, as_.xmm0);
  } else if (args.selem == 1) {
    // LD1/ST1 (multiple registers, no interleaving).
    const int32_t total = args.rpt * reg_bytes;
    // Stores: one host store must cover the whole range (8 or 16 bytes, or
    // two Q registers with AVX); otherwise keep the interpreter's probing.
    bool avx_pair = args.q && args.rpt == 2 && host_platform::kHasAVX;
    if (!args.load && !(total <= 16 || avx_pair)) {
      return false;
    }
    LoadReg(as_.rcx, args.rn, true);
    as_.Movq(as_.rdx, as_.rcx);
    ApplyTbi(as_.rdx);
    if (args.load) {
      // All loads before any register write: a fault leaves them unchanged.
      for (int i = 0; i < args.rpt; i++) {
        RecoveryPoint();
        Operand mem{.base = as_.rdx, .disp = i * reg_bytes};
        args.q ? as_.Movdqu(in[i], mem) : as_.Movq(in[i], mem);
      }
      for (int i = 0; i < args.rpt; i++) {
        StoreV(static_cast<uint8_t>((args.rt + i) % 32), in[i]);
      }
    } else {
      // One host store: all of it or nothing is written, and the fault
      // address is the first faulting byte, as for the interpreter.
      Operand mem{.base = as_.rdx};
      if (total == 8) {
        as_.Movq(as_.rax, VMem(args.rt));
        RecoveryPoint();
        as_.Movq(mem, as_.rax);
      } else if (total == 16) {
        if (args.q) {
          LoadV(as_.xmm0, args.rt);
        } else {
          LoadV(as_.xmm0, args.rt);
          LoadV(as_.xmm1, static_cast<uint8_t>((args.rt + 1) % 32));
          as_.Punpcklqdq(as_.xmm0, as_.xmm1);
        }
        RecoveryPoint();
        as_.Movdqu(mem, as_.xmm0);
      } else {  // two Q registers, AVX
        LoadV(as_.xmm0, args.rt);
        LoadV(as_.xmm1, static_cast<uint8_t>((args.rt + 1) % 32));
        as_.Vinsertf128(as_.ymm0, as_.ymm0, as_.xmm1, int8_t{1});
        RecoveryPoint();
        as_.Vmovdqu(mem, as_.ymm0);
        as_.Vzeroupper();
      }
    }
  } else {
    // LDn/STn, n = selem (2..4), one register group: element e of member s
    // is at byte (e * n + s) * ebytes. pshufb moves bytes between the
    // memory chunks (16 bytes each) and the registers.
    if (args.rpt != 1) {
      return false;
    }
    const int k = args.selem;
    const int32_t total = k * reg_bytes;
    const int chunks = (total + 15) / 16;
    const int lanes = reg_bytes / ebytes;
    if (!args.load && !(total <= 16 || (total == 32 && host_platform::kHasAVX))) {
      return false;
    }
    // masks[(s * chunks + j) * 16 + b]: for loads, output register s byte b
    // from chunk j; for stores, chunk j byte b from register s.
    uint8_t* masks = NewMasks(k * chunks);
    for (int s = 0; s < k; s++) {
      for (int j = 0; j < chunks; j++) {
        for (int b = 0; b < 16; b++) {
          uint8_t m = 0x80;  // zero
          if (args.load) {
            int e = b / ebytes;
            if (e < lanes) {
              int src = (e * k + s) * ebytes + b % ebytes;
              if (src / 16 == j) {
                m = static_cast<uint8_t>(src % 16);
              }
            }
          } else {
            int p = 16 * j + b;
            if (p < total) {
              int idx = p / ebytes;
              if (idx % k == s) {
                m = static_cast<uint8_t>((idx / k) * ebytes + p % ebytes);
              }
            }
          }
          masks[(s * chunks + j) * 16 + b] = m;
        }
      }
    }
    LoadReg(as_.rcx, args.rn, true);
    as_.Movq(as_.rdx, as_.rcx);
    ApplyTbi(as_.rdx);
    as_.Movq(as_.r11, reinterpret_cast<int64_t>(masks));
    auto mask = [&](int s, int j) {
      return Operand{.base = as_.r11, .disp = (s * chunks + j) * 16};
    };
    if (args.load) {
      for (int j = 0; j < chunks; j++) {
        RecoveryPoint();
        Operand mem{.base = as_.rdx, .disp = j * 16};
        16 * (j + 1) <= total ? as_.Movdqu(in[j], mem) : as_.Movq(in[j], mem);
      }
      for (int s = 0; s < k; s++) {
        as_.Pxor(out[s], out[s]);
        for (int j = 0; j < chunks; j++) {
          as_.Movdqa(as_.xmm8, in[j]);
          as_.Pshufb(as_.xmm8, mask(s, j));
          as_.Por(out[s], as_.xmm8);
        }
      }
      for (int s = 0; s < k; s++) {
        StoreV(static_cast<uint8_t>((args.rt + s) % 32), out[s]);
      }
    } else {
      for (int s = 0; s < k; s++) {
        LoadV(in[s], static_cast<uint8_t>((args.rt + s) % 32));
      }
      for (int j = 0; j < chunks; j++) {
        as_.Pxor(out[j], out[j]);
        for (int s = 0; s < k; s++) {
          as_.Movdqa(as_.xmm8, in[s]);
          as_.Pshufb(as_.xmm8, mask(s, j));
          as_.Por(out[j], as_.xmm8);
        }
      }
      Operand mem{.base = as_.rdx};
      if (total == 16) {
        RecoveryPoint();
        as_.Movdqu(mem, out[0]);
      } else if (total < 16) {
        as_.Movq(as_.rax, out[0]);
        RecoveryPoint();
        total == 8 ? as_.Movq(mem, as_.rax) : as_.Movl(mem, as_.rax);
      } else {  // 32 bytes, AVX
        as_.Vinsertf128(as_.ymm4, as_.ymm4, out[1], int8_t{1});
        RecoveryPoint();
        as_.Vmovdqu(mem, as_.ymm4);
        as_.Vzeroupper();
      }
    }
  }
  if (args.post_index) {
    int32_t bytes = args.single || args.replicate ? args.selem * ebytes
                                                  : args.rpt * args.selem * reg_bytes;
    if (args.rm == kRegZR) {
      as_.Addq(as_.rcx, bytes);
    } else {
      LoadReg(as_.rax, args.rm, true);
      as_.Addq(as_.rcx, as_.rax);
    }
    StoreReg(args.rn, as_.rcx, true);
  }
  return true;
}

}  // namespace berberis::arm64
