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

Operand VReg(uint8_t reg, int32_t byte_offset = 0) {
  return State(static_cast<int32_t>(offsetof(ThreadState, cpu.v) + reg * 16 + byte_offset));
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
      return true;
    default:
      return false;
  }
}

bool IsFused(VecOp op) {
  return op == VecOp::kFmla || op == VecOp::kFmls || op == VecOp::kFmadd ||
         op == VecOp::kFmsub || op == VecOp::kFnmadd || op == VecOp::kFnmsub;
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
  as_.Movdqu(VReg(args.rd), value);
}

Assembler::Label* LiteTranslator::EmitFpGuards(const SimdArgs& args, Assembler::Label** slow) {
  *slow = as_.MakeLabel();
  Assembler::Label* resume = as_.MakeLabel();
  simd_slow_paths_.push_back({*slow, resume, new SimdArgs(args), pc_});
  as_.Cmpl(State(kFpcrOffset), 0);
  as_.Jcc(Condition::kNotEqual, **slow);
  as_.Testl(State(kFpsrOffset), static_cast<int32_t>(kFpsrIxc));
  as_.Jcc(Condition::kZero, **slow);
  // Host MXCSR: all exceptions masked, round to nearest, no FTZ/DAZ.
  as_.Subq(as_.rsp, 16);
  as_.Stmxcsr({.base = as_.rsp});
  as_.Movl(as_.rax, {.base = as_.rsp});
  as_.Addq(as_.rsp, 16);
  as_.Andl(as_.rax, ~0x3f);
  as_.Cmpl(as_.rax, 0x1f80);
  as_.Jcc(Condition::kNotEqual, **slow);
  return resume;
}

void LiteTranslator::EmitFpResultCheck(XMMRegister result,
                                       uint8_t size,
                                       unsigned lanes,
                                       Assembler::Label* slow) {
  // Exponent field of each lane (for doubles: the high dword of each lane).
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
  as_.Movl(as_.rax, tiny_limit);
  as_.Movd(as_.xmm3, as_.rax);
  as_.Pshufd(as_.xmm3, as_.xmm3, int8_t{0});
  as_.Pcmpgtd(as_.xmm3, as_.xmm4);  // tiny or zero
  as_.Por(as_.xmm2, as_.xmm3);
  as_.Movmskps(as_.rax, as_.xmm2);
  as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
  as_.Jcc(Condition::kNotZero, *slow);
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
  if (scalar_3src) {
    as_.Movdqu(as_.xmm0, VReg(args.imm));  // Ra
    as_.Movdqu(as_.xmm1, VReg(args.rn));
    as_.Movdqu(as_.xmm6, VReg(args.rm));
  } else if (IsFused(args.op)) {
    as_.Movdqu(as_.xmm0, VReg(args.rd));
    as_.Movdqu(as_.xmm1, VReg(args.rn));
    as_.Movdqu(as_.xmm6, VReg(args.rm));
  } else {
    as_.Movdqu(as_.xmm0, VReg(args.rn));
    as_.Movdqu(as_.xmm6, VReg(args.rm));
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
    case VecOp::kFmls:   // Vd - Vn * Vm
    case VecOp::kFmsub:  // Ra - Vn * Vm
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

  EmitFpResultCheck(as_.xmm0, args.size, lanes, slow);
  SimdArgs store_args = args;
  store_args.scalar = scalar;
  StoreVResult(as_.xmm0, store_args);
  as_.Bind(resume);
  return true;
}

bool LiteTranslator::TrySimdCopy(const SimdArgs& args) {
  const int32_t esize = 1 << args.size;
  switch (args.op) {
    case VecOp::kUmov: {  // rd: W (zero-extended) or X
      Operand lane = VReg(args.rn, args.imm * esize);
      switch (args.size) {
        case 0:
          as_.Movzxbl(as_.rcx, lane);
          break;
        case 1:
          as_.Movzxwl(as_.rcx, lane);
          break;
        case 2:
          as_.Movl(as_.rcx, lane);
          break;
        default:
          as_.Movq(as_.rcx, lane);
          break;
      }
      StoreReg(args.rd, as_.rcx, true);
      return true;
    }
    case VecOp::kInsGeneral: {
      LoadReg(as_.rcx, args.rn, true);
      Operand lane = VReg(args.rd, args.imm * esize);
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
      Operand src = VReg(args.rn, args.imm2 * esize);
      Operand dst = VReg(args.rd, args.imm * esize);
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
      if (args.size < 2) {
        return false;
      }
      LoadReg(as_.rcx, args.rn, true);
      if (args.size == 2) {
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
        Operand lane = VReg(args.rn, args.imm * esize);
        switch (args.size) {
          case 0:
            as_.Movzxbl(as_.rcx, lane);
            break;
          case 1:
            as_.Movzxwl(as_.rcx, lane);
            break;
          case 2:
            as_.Movl(as_.rcx, lane);
            break;
          default:
            as_.Movq(as_.rcx, lane);
            break;
        }
        as_.Movq(VReg(args.rd), as_.rcx);
        as_.Movq(VReg(args.rd, 8), 0);
        return true;
      }
      if (args.size < 2) {
        return false;
      }
      as_.Movdqu(as_.xmm0, VReg(args.rn));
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
      as_.Movdqu(as_.xmm0, VReg(args.rn));
      as_.Movdqu(as_.xmm1, VReg(args.rm));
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
      as_.Movdqu(as_.xmm0, VReg(args.rn));
      as_.Movdqu(as_.xmm1, VReg(args.rm));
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
      if (args.size == 2) {
        as_.Movl(as_.rcx, VReg(args.rn));
      } else if (args.size == 3) {
        as_.Movq(as_.rcx, VReg(args.rn));
      } else {
        return false;
      }
      as_.Movq(VReg(args.rd), as_.rcx);
      as_.Movq(VReg(args.rd, 8), 0);
      return true;
    case VecOp::kFmovImm:
      as_.Movq(as_.rcx, static_cast<int64_t>(args.imm64));
      as_.Movq(VReg(args.rd), as_.rcx);
      as_.Movq(VReg(args.rd, 8), 0);
      return true;
    case VecOp::kFmovToGeneral:
      if (args.size == 2) {
        as_.Movl(as_.rcx, VReg(args.rn));
        StoreReg(args.rd, as_.rcx, false);
      } else if (args.size == 3) {
        as_.Movq(as_.rcx, VReg(args.rn, args.imm ? 8 : 0));
        StoreReg(args.rd, as_.rcx, true);
      } else {
        return false;
      }
      return true;
    case VecOp::kFmovFromGeneral:
      if (args.size == 2) {
        LoadReg(as_.rcx, args.rn, false);
        as_.Movq(VReg(args.rd), as_.rcx);
        as_.Movq(VReg(args.rd, 8), 0);
      } else if (args.size == 3) {
        LoadReg(as_.rcx, args.rn, true);
        if (args.imm) {  // to V.D[1], keeping the low half
          as_.Movq(VReg(args.rd, 8), as_.rcx);
        } else {
          as_.Movq(VReg(args.rd), as_.rcx);
          as_.Movq(VReg(args.rd, 8), 0);
        }
      } else {
        return false;
      }
      return true;
    case VecOp::kFabs:
    case VecOp::kFneg: {
      if (args.size != 2 && args.size != 3) {
        return false;
      }
      // Sign-bit masks: bit operations, no FPCR/FPSR interaction.
      as_.Movdqu(as_.xmm0, VReg(args.rn));
      uint64_t sign = args.size == 2 ? 0x8000000080000000ULL : 0x8000000000000000ULL;
      as_.Movq(as_.rax, static_cast<int64_t>(args.op == VecOp::kFabs ? ~sign : sign));
      as_.Movq(as_.xmm1, as_.rax);
      as_.Punpcklqdq(as_.xmm1, as_.xmm1);
      args.op == VecOp::kFabs ? as_.Pand(as_.xmm0, as_.xmm1) : as_.Pxor(as_.xmm0, as_.xmm1);
      StoreVResult(as_.xmm0, args);
      return true;
    }
    default:
      return TrySimdCopy(args);
  }
}

bool LiteTranslator::TrySimdStruct(const SimdStructArgs& args) {
  // LD1/ST1 (multiple structures, one register per structure element).
  if (args.single || args.replicate || args.selem != 1) {
    return false;
  }
  const int32_t reg_bytes = args.q ? 16 : 8;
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
  const XMMRegister regs[4] = {as_.xmm0, as_.xmm1, as_.xmm2, as_.xmm3};
  if (args.load) {
    // All loads before any register write: a fault leaves them unchanged.
    for (int i = 0; i < args.rpt; i++) {
      RecoveryPoint();
      Operand mem{.base = as_.rdx, .disp = i * reg_bytes};
      args.q ? as_.Movdqu(regs[i], mem) : as_.Movq(regs[i], mem);
    }
    for (int i = 0; i < args.rpt; i++) {
      as_.Movdqu(VReg(static_cast<uint8_t>((args.rt + i) % 32)), regs[i]);
    }
  } else {
    // One host store: all of it or nothing is written, and the fault
    // address is the first faulting byte, as for the interpreter.
    Operand mem{.base = as_.rdx};
    if (total == 8) {
      as_.Movq(as_.rax, VReg(args.rt));
      RecoveryPoint();
      as_.Movq(mem, as_.rax);
    } else if (total == 16) {
      if (args.q) {
        as_.Movdqu(as_.xmm0, VReg(args.rt));
      } else {
        as_.Movq(as_.xmm0, VReg(args.rt));
        as_.Movq(as_.xmm1, VReg(static_cast<uint8_t>((args.rt + 1) % 32)));
        as_.Punpcklqdq(as_.xmm0, as_.xmm1);
      }
      RecoveryPoint();
      as_.Movdqu(mem, as_.xmm0);
    } else {  // two Q registers, AVX
      as_.Vmovdqu(as_.xmm0, VReg(args.rt));
      as_.Vmovdqu(as_.xmm1, VReg(static_cast<uint8_t>((args.rt + 1) % 32)));
      as_.Vinsertf128(as_.ymm0, as_.ymm0, as_.xmm1, int8_t{1});
      RecoveryPoint();
      as_.Vmovdqu(mem, as_.ymm0);
      as_.Vzeroupper();
    }
  }
  if (args.post_index) {
    if (args.rm == kRegZR) {
      as_.Addq(as_.rcx, total);
    } else {
      LoadReg(as_.rax, args.rm, true);
      as_.Addq(as_.rcx, as_.rax);
    }
    StoreReg(args.rn, as_.rcx, true);
  }
  return true;
}

}  // namespace berberis::arm64
