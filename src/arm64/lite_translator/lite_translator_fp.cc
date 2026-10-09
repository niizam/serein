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
      // (a > b ? a : b) equal Arm's except for (+0, -0); equal lanes take
      // a & b (max) or a | b (min), which gives +0 or -0 as Arm does. Quiet
      // NaNs (single precision) follow Arm's propagation: FMAX/FMIN return
      // the first NaN operand, FMAXNM/FMINNM the number (or the first NaN if
      // both are). Signalling NaNs (IOC) and double NaNs take the slow path.
      // No flags otherwise (FPCR default, so no flush to zero).
      if (!args.scalar && dbl && !args.q) {
        return false;
      }
      bool max = args.op == VecOp::kFmax || args.op == VecOp::kFmaxnm;
      bool nm = args.op == VecOp::kFmaxnm || args.op == VecOp::kFminnm;
      unsigned lanes = args.scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpcrGuard(args, &slow);
      XMMRegister a = as_.xmm0, b = as_.xmm1, r = as_.xmm2, eq = as_.xmm3, t = as_.xmm4,
                  un = as_.xmm5;
      LoadV(a, args.rn);
      LoadV(b, args.rm);
      as_.Movdqa(r, a);
      as_.Movdqa(eq, a);
      as_.Movdqa(t, a);
      as_.Movdqa(un, a);
      if (dbl) {
        max ? as_.Maxpd(r, b) : as_.Minpd(r, b);
        as_.Cmpeqpd(eq, b);
        as_.Cmpunordpd(un, b);
        as_.Movmskpd(as_.rax, un);
      } else {
        max ? as_.Maxps(r, b) : as_.Minps(r, b);
        as_.Cmpeqps(eq, b);
        as_.Cmpunordps(un, b);
        as_.Movmskps(as_.rax, un);
      }
      max ? as_.Pand(t, b) : as_.Por(t, b);
      as_.Pand(t, eq);
      as_.Pandn(eq, r);
      as_.Por(eq, t);  // eq: the result for ordered lanes
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      if (dbl) {
        as_.Jcc(Condition::kNotZero, *slow);
      } else {
        Assembler::Label* done = as_.MakeLabel();
        as_.Jcc(Condition::kZero, *done);
        // Signalling NaN in a or b: 0x7f800000 < |x| < 0x7fc00000.
        auto any_snan = [&](XMMRegister x) {
          as_.Movl(as_.rcx, 0x7fffffff);
          as_.Movd(t, as_.rcx);
          as_.Pshufd(t, t, int8_t{0});
          as_.Pand(t, x);
          as_.Movl(as_.rcx, 0x7f800000);
          as_.Movd(r, as_.rcx);
          as_.Pshufd(r, r, int8_t{0});
          as_.Pcmpgtd(t, r);  // NaN
          as_.Movl(as_.rcx, 0x7fc00000);
          as_.Movd(r, as_.rcx);
          as_.Pshufd(r, r, int8_t{0});
          as_.Movdqa(as_.xmm6, x);
          as_.Pand(as_.xmm6, r);
          as_.Pcmpeqd(as_.xmm6, r);  // quiet bit and exponent all set
          as_.Pandn(as_.xmm6, t);    // NaN and not quiet
          as_.Movmskps(as_.rcx, as_.xmm6);
          as_.Orl(as_.rdx, as_.rcx);
        };
        as_.Xorl(as_.rdx, as_.rdx);
        any_snan(a);
        any_snan(b);
        as_.Testl(as_.rdx, static_cast<int32_t>((1u << lanes) - 1));
        as_.Jcc(Condition::kNotZero, *slow);
        // NaN lanes: pick a or b by which is NaN (sel = lanes taking b).
        as_.Movdqa(t, a);
        as_.Cmpunordps(t, a);  // a is NaN
        if (nm) {
          as_.Movdqa(r, b);
          as_.Cmpordps(r, b);  // b is a number
          as_.Pand(t, r);      // take b if a is NaN and b is not
        } else {
          as_.Pcmpeqd(r, r);
          as_.Pxor(t, r);      // take b unless a is NaN
        }
        as_.Movdqa(r, b);
        as_.Pand(r, t);
        as_.Pandn(t, a);
        as_.Por(r, t);         // NaN-lane result
        as_.Pand(r, un);
        as_.Pandn(un, eq);
        as_.Por(un, r);
        as_.Movdqa(eq, un);
        as_.Bind(done);
      }
      StoreVResult(eq, args);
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
    case VecOp::kFrint:
    case VecOp::kFsqrt: {
      // FRINTN/P/M/Z (and FRINTI under FPCR's default rounding): ROUNDPS/
      // ROUNDSS with the precision exception suppressed, no flags. FRINTX
      // (inexact: IXC) and FRINTA (ties away) stay interpreter calls. FSQRT:
      // IEEE exact rounding; IXC is the only flag for non-negative inputs
      // (FpGuards: IXC already set). NaN and negative inputs take the slow
      // path (IOC, default NaN). FSQRT is scalar only.
      bool sqrt = args.op == VecOp::kFsqrt;
      if ((!args.scalar && dbl && !args.q) || (sqrt && !args.scalar)) {
        return false;
      }
      int8_t mode = 0;
      if (!sqrt) {
        if (args.imm2 != 0) {
          return false;
        }
        switch (args.imm) {
          case kFpRoundTieEven:
          case kFpRoundFpcr:
            mode = 8;
            break;
          case kFpRoundNegInf:
            mode = 9;
            break;
          case kFpRoundPosInf:
            mode = 10;
            break;
          case kFpRoundZero:
            mode = 11;
            break;
          default:
            return false;
        }
      }
      unsigned lanes = args.scalar ? 1 : dbl ? 2 : (args.q ? 4 : 2);
      Assembler::Label* slow;
      Assembler::Label* resume = sqrt ? EmitFpGuards(args, &slow) : EmitFpcrGuard(args, &slow);
      XMMRegister x = as_.xmm0, t = as_.xmm1;
      LoadV(x, args.rn);
      as_.Movdqa(t, x);
      if (sqrt) {
        as_.Xorps(as_.xmm2, as_.xmm2);
        dbl ? as_.Cmpnlepd(t, as_.xmm2) : as_.Cmpnleps(t, as_.xmm2);  // !(x <= 0): NaN or > 0
        as_.Movdqa(as_.xmm3, x);
        dbl ? as_.Cmpeqpd(as_.xmm3, as_.xmm2) : as_.Cmpeqps(as_.xmm3, as_.xmm2);
        as_.Por(t, as_.xmm3);  // x > 0, x == +-0 or NaN
        as_.Movdqa(as_.xmm3, x);
        dbl ? as_.Cmpordpd(as_.xmm3, x) : as_.Cmpordps(as_.xmm3, x);
        as_.Pand(t, as_.xmm3);  // ok: not NaN and x >= 0 (or -0)
        dbl ? as_.Movmskpd(as_.rax, t) : as_.Movmskps(as_.rax, t);
        as_.Notl(as_.rax);
      } else {
        dbl ? as_.Cmpunordpd(t, x) : as_.Cmpunordps(t, x);
        dbl ? as_.Movmskpd(as_.rax, t) : as_.Movmskps(as_.rax, t);
      }
      as_.Testl(as_.rax, static_cast<int32_t>((1u << lanes) - 1));
      as_.Jcc(Condition::kNotZero, *slow);
      if (sqrt) {
        dbl ? as_.Sqrtsd(x, x) : as_.Sqrtss(x, x);  // scalar only (no SQRTPS here)
      } else {
        dbl ? as_.Roundpd(x, x, mode) : as_.Roundps(x, x, mode);
      }
      StoreVResult(x, args);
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
      // SCVTF (no fixed point): vector on 32-bit lanes (CVTDQ2PS) or scalar
      // (CVTSI2SS/SD). Rounds to nearest even like FPCR's default;
      // inexactness needs IXC set.
      if ((args.imm2 & 1) || args.imm64 != 0 || (!args.scalar && dbl)) {
        return false;
      }
      Assembler::Label* slow;
      Assembler::Label* resume = EmitFpGuards(args, &slow);
      (void)slow;
      if (args.scalar) {
        if (dbl) {
          as_.Movq(as_.rcx, VMem(args.rn));
        } else {
          as_.Movsxlq(as_.rcx, VMem(args.rn));
        }
        as_.Xorps(as_.xmm0, as_.xmm0);
        dbl ? as_.Cvtsi2sdq(as_.xmm0, as_.rcx) : as_.Cvtsi2ssq(as_.xmm0, as_.rcx);
      } else {
        LoadV(as_.xmm0, args.rn);
        as_.Cvtdq2ps(as_.xmm0, as_.xmm0);
      }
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
