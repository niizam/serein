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


constexpr int32_t kFpcrOffset = offsetof(ThreadState, cpu.cached_fpcr);
constexpr int32_t kFlagsOffset = offsetof(ThreadState, cpu.flags);

}  // namespace

Assembler::Label* LiteTranslator::EmitFpcrGuard(const SimdArgs& args, Assembler::Label** slow) {
  *slow = as_.MakeLabel();
  Assembler::Label* resume = as_.MakeLabel();
  const SimdArgs* stored = new SimdArgs(args);
  simd_slow_paths_.push_back({*slow, resume, stored, pc_, cache_, {}});
  if (fpcr_checked_ && GetLiteOptions().region_fp_guards) {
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
      LoadV(as_.xmm0, args.rn);
      LoadV(as_.xmm1, args.rm);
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
      LoadV(as_.xmm0, args.rn);  // only lane 0 is compared
      if (args.imm & 2) {
        as_.Xorps(as_.xmm1, as_.xmm1);
      } else {
        LoadV(as_.xmm1, args.rm);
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
      dbl ? as_.Movq(as_.rcx, VMem(args.rn)) : as_.Movl(as_.rcx, VMem(args.rn));
      dbl ? as_.Movq(as_.rdx, VMem(args.rm)) : as_.Movl(as_.rdx, VMem(args.rm));
      Condition holds = LoadFlagsForCond(cond);
      as_.Cmovq(static_cast<Condition>(static_cast<int>(holds) ^ 1), as_.rcx, as_.rdx);
      as_.Movq(VMem(args.rd), as_.rcx);
      as_.Movq(VMem(args.rd, 8), 0);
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
      LoadV(as_.xmm0, args.rn);  // lane 0 is converted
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
      LoadV(as_.xmm0, args.rn);
      as_.Cvttps2dq(as_.xmm0, as_.xmm0);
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
    case VecOp::kFcmeq:
    case VecOp::kFcmge:
    case VecOp::kFcmgt:
    case VecOp::kFacge:
    case VecOp::kFacgt:
    case VecOp::kFcmeq0:
    case VecOp::kFcmge0:
    case VecOp::kFcmgt0:
    case VecOp::kFcmle0:
    case VecOp::kFcmlt0: {
      // All-ones or zero per lane. With no NaN operand x86's ordered
      // compares give Arm's result and no flag can arise (FPCR default, so no
      // flush to zero); NaN operands take the slow path (IOC rules differ).
      if (!args.scalar && dbl && !args.q) {
        return false;
      }
      bool zero_form = args.op == VecOp::kFcmeq0 || args.op == VecOp::kFcmge0 ||
                       args.op == VecOp::kFcmgt0 || args.op == VecOp::kFcmle0 ||
                       args.op == VecOp::kFcmlt0;
      unsigned lanes = args.scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpcrGuard(args, &slow);
      XMMRegister n = as_.xmm0, m = as_.xmm1, t = as_.xmm2;
      LoadV(n, args.rn);
      if (zero_form) {
        as_.Xorps(m, m);
      } else {
        LoadV(m, args.rm);
      }
      // NaN check.
      as_.Movdqa(t, n);
      dbl ? as_.Cmpunordpd(t, m) : as_.Cmpunordps(t, m);
      dbl ? as_.Movmskpd(as_.rax, t) : as_.Movmskps(as_.rax, t);
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      as_.Jcc(Condition::kNotZero, *slow);
      if (args.op == VecOp::kFacge || args.op == VecOp::kFacgt) {
        as_.Movq(as_.rax, static_cast<int64_t>(dbl ? 0x7fffffffffffffffULL : 0x7fffffff7fffffffULL));
        as_.Movq(t, as_.rax);
        as_.Punpcklqdq(t, t);
        as_.Pand(n, t);
        as_.Pand(m, t);
      }
      // Result in n: eq: n == m; ge: m <= n; gt: m < n; le0: n <= 0; lt0: n < 0.
      switch (args.op) {
        case VecOp::kFcmeq:
        case VecOp::kFcmeq0:
          dbl ? as_.Cmpeqpd(n, m) : as_.Cmpeqps(n, m);
          break;
        case VecOp::kFcmge:
        case VecOp::kFcmge0:
        case VecOp::kFacge:
          dbl ? as_.Cmplepd(m, n) : as_.Cmpleps(m, n);
          as_.Movdqa(n, m);
          break;
        case VecOp::kFcmgt:
        case VecOp::kFcmgt0:
        case VecOp::kFacgt:
          dbl ? as_.Cmpltpd(m, n) : as_.Cmpltps(m, n);
          as_.Movdqa(n, m);
          break;
        case VecOp::kFcmle0:
          dbl ? as_.Cmplepd(n, m) : as_.Cmpleps(n, m);
          break;
        default:  // kFcmlt0
          dbl ? as_.Cmpltpd(n, m) : as_.Cmpltps(n, m);
          break;
      }
      StoreVResult(n, args);
      BindResume(resume);
      return true;
    }
    case VecOp::kFrecpe: {
      // Single precision. For a normal input with biased exponent e in
      // [1, 252] (result normal), Arm's estimate is: a = 0x100 | frac<22:15>,
      // r = (floor(2^19 / (2a + 1)) + 1) / 2, result = sign | (253 - e) << 23 |
      // r<7:0> << 15 (fp_arm64.cc RecipEstimate). The quotient is never within
      // one float ulp of an integer, so DIVPS + truncation gives the exact
      // floor in any rounding mode. Other inputs (zero, denormal, inf, NaN,
      // tiny results) and FZ take the slow path; no flags for the fast ones.
      if (dbl) {
        return false;
      }
      unsigned lanes = args.scalar ? 1 : (args.q ? 4 : 2);
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpcrGuard(args, &slow);
      auto broadcast = [&](XMMRegister r, uint32_t value) {
        as_.Movl(as_.rax, static_cast<int32_t>(value));
        as_.Movd(r, as_.rax);
        as_.Pshufd(r, r, int8_t{0});
      };
      XMMRegister x = as_.xmm0, e = as_.xmm1, a = as_.xmm2, q = as_.xmm3, t = as_.xmm4,
                  u = as_.xmm5;
      LoadV(x, args.rn);
      broadcast(u, 0xff);
      as_.Movdqa(e, x);
      as_.Psrld(e, int8_t{23});
      as_.Pand(e, u);                    // e = biased exponent
      as_.Pxor(t, t);
      as_.Movdqa(q, e);
      as_.Pcmpgtd(q, t);                 // e > 0
      broadcast(t, 253);
      as_.Pcmpgtd(t, e);                 // 253 > e
      as_.Pand(q, t);
      as_.Movmskps(as_.rax, q);
      as_.Notl(as_.rax);
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      as_.Jcc(Condition::kNotZero, *slow);
      as_.Movdqa(a, x);
      as_.Psrld(a, int8_t{15});
      as_.Pand(a, u);
      broadcast(t, 0x100);
      as_.Por(a, t);                     // a = 0x100 | frac<22:15>
      as_.Pslld(a, int8_t{1});
      broadcast(t, 1);
      as_.Por(a, t);                     // 2a + 1
      as_.Cvtdq2ps(a, a);
      broadcast(q, 0x49000000);          // 2^19
      as_.Divps(q, a);
      as_.Cvttps2dq(q, q);               // b = floor(2^19 / (2a + 1))
      as_.Paddd(q, t);
      as_.Psrld(q, int8_t{1});           // r = (b + 1) / 2
      as_.Pand(q, u);
      as_.Pslld(q, int8_t{15});          // fraction
      broadcast(t, 253);
      as_.Psubd(t, e);
      as_.Pslld(t, int8_t{23});          // exponent
      as_.Por(q, t);
      broadcast(t, 0x80000000);
      as_.Pand(x, t);                    // sign
      as_.Por(q, x);
      StoreVResult(q, args);
      BindResume(resume);
      return true;
    }
    case VecOp::kFaddp: {
      // Pairwise add: HADDPS/HADDPD add each pair with one rounding, as Arm.
      if (!args.scalar && dbl && !args.q) {
        return false;
      }
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      LoadV(as_.xmm0, args.rn);
      if (args.scalar) {
        dbl ? as_.Haddpd(as_.xmm0, as_.xmm0) : as_.Haddps(as_.xmm0, as_.xmm0);
      } else {
        LoadV(as_.xmm1, args.rm);
        if (!dbl && !args.q) {
          as_.Movlhps(as_.xmm0, as_.xmm1);  // [n0, n1, m0, m1]
          as_.Haddps(as_.xmm0, as_.xmm0);
        } else {
          dbl ? as_.Haddpd(as_.xmm0, as_.xmm1) : as_.Haddps(as_.xmm0, as_.xmm1);
        }
      }
      unsigned lanes = args.scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);
      EmitFpResultCheck(as_.xmm0, size, lanes, TinyResult::kExact, slow);
      StoreVResult(as_.xmm0, args);
      BindResume(resume);
      return true;
    }
    case VecOp::kIntToFp: {
      // Vector SCVTF on 32-bit lanes (no fixed point): CVTDQ2PS rounds to
      // nearest even like FPCR's default; inexactness needs IXC set.
      if (dbl || args.scalar || (args.imm2 & 1) || args.imm64 != 0) {
        return false;
      }
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      (void)slow;
      LoadV(as_.xmm0, args.rn);
      as_.Cvtdq2ps(as_.xmm0, as_.xmm0);
      StoreVResult(as_.xmm0, args);
      BindResume(resume);
      return true;
    }
    default:
      return false;
  }
}

bool LiteTranslator::TrySimdFpConvert(const SimdArgs& args) {
  switch (args.op) {
    case VecOp::kFcvt: {
      // Scalar FCVT between S and D (size: destination, imm: source).
      bool widen = args.size == 3 && args.imm == 2;
      bool narrow = args.size == 2 && args.imm == 3;
      if (!widen && !narrow) {
        return false;
      }
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      LoadV(as_.xmm1, args.rn);
      // NaN inputs: slow path (quieting and IOC rules).
      as_.Movdqa(as_.xmm2, as_.xmm1);
      widen ? as_.Cmpunordps(as_.xmm2, as_.xmm2) : as_.Cmpunordpd(as_.xmm2, as_.xmm2);
      as_.Movd(as_.rax, as_.xmm2);
      as_.Testl(as_.rax, 1);
      as_.Jcc(Condition::kNotZero, *slow);
      as_.Xorps(as_.xmm0, as_.xmm0);
      if (widen) {
        as_.Cvtss2sd(as_.xmm0, as_.xmm1);  // exact
      } else {
        as_.Cvtsd2ss(as_.xmm0, as_.xmm1);
        // Overflow and underflow (inf, tiny): slow path.
        EmitFpResultCheck(as_.xmm0, 2, 1, TinyResult::kSlow, slow);
      }
      SimdArgs store = args;
      store.scalar = true;
      StoreVResult(as_.xmm0, store);
      BindResume(resume);
      return true;
    }
    case VecOp::kGeneralToFp: {
      // Scalar SCVTF/UCVTF from W/X (no fixed point): signed, or unsigned
      // 32-bit (zero-extended, then a signed 64-bit conversion).
      bool is_unsigned = args.imm2 & kFpIntUnsigned;
      bool sf = args.imm2 & kFpInt64;
      if ((is_unsigned && sf) || args.imm64 != 0 || (args.size != 2 && args.size != 3)) {
        return false;
      }
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      (void)slow;
      LoadReg(as_.rcx, args.rn, sf);
      if (!sf && !is_unsigned) {
        as_.Movsxlq(as_.rcx, as_.rcx);
      }
      as_.Xorps(as_.xmm0, as_.xmm0);
      args.size == 3 ? as_.Cvtsi2sdq(as_.xmm0, as_.rcx) : as_.Cvtsi2ssq(as_.xmm0, as_.rcx);
      StoreV(args.rd, as_.xmm0);
      BindResume(resume);
      return true;
    }
    default:
      return false;
  }
}

}  // namespace berberis::arm64
