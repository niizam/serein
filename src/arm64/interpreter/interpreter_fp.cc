// A64 interpreter: scalar floating-point and Advanced SIMD floating-point
// instructions, on top of the software FP core (fp_arm64.h).
//
// Written from the Arm Architecture Reference Manual (DDI 0487), chapter C7
// and the shared pseudocode. Clean-room: see docs/clean-room.md.
//
// Every operation reads FPCR from cpu.cached_fpcr and ORs the exceptions it
// raises into cpu.emulated_fpsr. Results of scalar and 64-bit vector forms
// clear the rest of the destination register.

#include <cstdint>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_state.h"

#include "fp_arm64.h"
#include "interpreter_impl.h"

namespace berberis::arm64 {

namespace {

using U128 = __uint128_t;

unsigned EsizeBits(unsigned size) {
  return 8u << size;
}

uint64_t LaneMask(unsigned size) {
  return size >= 3 ? ~uint64_t{0} : (uint64_t{1} << EsizeBits(size)) - 1;
}

uint64_t GetLane(U128 v, unsigned size, unsigned index) {
  return static_cast<uint64_t>(v >> (index * EsizeBits(size))) & LaneMask(size);
}

U128 SetLane(U128 v, unsigned size, unsigned index, uint64_t value) {
  unsigned shift = index * EsizeBits(size);
  U128 mask = static_cast<U128>(LaneMask(size)) << shift;
  return (v & ~mask) | (static_cast<U128>(value & LaneMask(size)) << shift);
}

uint64_t Ones(bool condition) {
  return condition ? ~uint64_t{0} : 0;
}

fp::Rounding ToRounding(const fp::Env& env, uint8_t mode) {
  return mode == kFpRoundFpcr ? env.FpcrRounding() : static_cast<fp::Rounding>(mode);
}

// Element-wise operation (vector or scalar): a = Vn lane, b = Vm lane (or
// Vm's lane imm when indexed), c = Vd lane.
uint64_t FpLaneOp(fp::Env& env, const SimdArgs& args, uint64_t a, uint64_t b, uint64_t c) {
  const unsigned size = args.size;
  switch (args.op) {
    case VecOp::kFabs:
      return fp::Abs(size, a);
    case VecOp::kFneg:
      return fp::Neg(size, a);
    case VecOp::kFadd:
      return fp::Add(env, size, a, b);
    case VecOp::kFsub:
      return fp::Sub(env, size, a, b);
    case VecOp::kFmul:
      return fp::Mul(env, size, a, b);
    case VecOp::kFdiv:
      return fp::Div(env, size, a, b);
    case VecOp::kFmax:
      return fp::Max(env, size, a, b);
    case VecOp::kFmin:
      return fp::Min(env, size, a, b);
    case VecOp::kFmaxnm:
      return fp::MaxNum(env, size, a, b);
    case VecOp::kFminnm:
      return fp::MinNum(env, size, a, b);
    case VecOp::kFnmul:
      return fp::Neg(size, fp::Mul(env, size, a, b));
    case VecOp::kFmulx:
      return fp::MulX(env, size, a, b);
    case VecOp::kFabd:
      return fp::Abs(size, fp::Sub(env, size, a, b));
    case VecOp::kFmla:
      return fp::MulAdd(env, size, c, a, b);
    case VecOp::kFmls:
      return fp::MulAdd(env, size, c, fp::Neg(size, a), b);
    case VecOp::kFrecps:
      return fp::RecipStepFused(env, size, a, b);
    case VecOp::kFrsqrts:
      return fp::RSqrtStepFused(env, size, a, b);
    case VecOp::kFcmeq:
      return Ones(fp::CompareEq(env, size, a, b));
    case VecOp::kFcmge:
      return Ones(fp::CompareGe(env, size, a, b));
    case VecOp::kFcmgt:
      return Ones(fp::CompareGt(env, size, a, b));
    case VecOp::kFacge:
      return Ones(fp::CompareGe(env, size, fp::Abs(size, a), fp::Abs(size, b)));
    case VecOp::kFacgt:
      return Ones(fp::CompareGt(env, size, fp::Abs(size, a), fp::Abs(size, b)));
    case VecOp::kFcmeq0:
      return Ones(fp::CompareEq(env, size, a, 0));
    case VecOp::kFcmge0:
      return Ones(fp::CompareGe(env, size, a, 0));
    case VecOp::kFcmgt0:
      return Ones(fp::CompareGt(env, size, a, 0));
    case VecOp::kFcmle0:
      return Ones(fp::CompareGe(env, size, 0, a));
    case VecOp::kFcmlt0:
      return Ones(fp::CompareGt(env, size, 0, a));
    case VecOp::kFsqrt:
      return fp::Sqrt(env, size, a);
    case VecOp::kFrecpe:
      return fp::RecipEstimate(env, size, a);
    case VecOp::kFrsqrte:
      return fp::RSqrtEstimate(env, size, a);
    case VecOp::kFrecpx:
      return fp::Recpx(env, size, a);
    case VecOp::kUrecpe:
      return fp::UnsignedRecipEstimate(static_cast<uint32_t>(a));
    case VecOp::kUrsqrte:
      return fp::UnsignedRSqrtEstimate(static_cast<uint32_t>(a));
    case VecOp::kFrint:
      return fp::RoundInt(env, size, a, ToRounding(env, args.imm), args.imm2);
    case VecOp::kFcvtToInt:
      return fp::ToFixed(env, size, a, static_cast<unsigned>(args.imm64), args.imm2,
                         EsizeBits(size), ToRounding(env, args.imm));
    case VecOp::kIntToFp:
      return fp::FixedToFp(env, size, a, static_cast<unsigned>(args.imm64), args.imm2,
                           EsizeBits(size), env.FpcrRounding());
    default:
      __builtin_unreachable();
  }
}

// Pairwise and reduction operations.
uint64_t FpPairOp(fp::Env& env, VecOp op, unsigned size, uint64_t a, uint64_t b) {
  switch (op) {
    case VecOp::kFaddp:
      return fp::Add(env, size, a, b);
    case VecOp::kFmaxp:
    case VecOp::kFmaxv:
      return fp::Max(env, size, a, b);
    case VecOp::kFminp:
    case VecOp::kFminv:
      return fp::Min(env, size, a, b);
    case VecOp::kFmaxnmp:
    case VecOp::kFmaxnmv:
      return fp::MaxNum(env, size, a, b);
    default:  // kFminnmp, kFminnmv
      return fp::MinNum(env, size, a, b);
  }
}

}  // namespace

void Interpreter::SimdFp(const SimdArgs& args) {
  const unsigned size = args.size;
  const U128 n = cpu_.v[args.rn];
  const U128 m = cpu_.v[args.rm];
  const U128 d = cpu_.v[args.rd];
  fp::Env env{cpu_.cached_fpcr, 0, (cpu_.emulated_fpsr & fp::kFpsrIxc) != 0};
  U128 result = 0;

  switch (args.op) {
    // ---- Bit operations: no FPCR/FPSR interaction ----
    case VecOp::kFmovToGeneral:
      if (size == 2) {
        SetReg(false, args.rd, static_cast<uint32_t>(n));
      } else {
        SetReg(true, args.rd, static_cast<uint64_t>(args.imm ? n >> 64 : n));
      }
      return;
    case VecOp::kFmovFromGeneral:
      if (size == 2) {
        cpu_.v[args.rd] = static_cast<uint32_t>(GetReg(false, args.rn));
      } else if (args.imm) {
        cpu_.v[args.rd] = (static_cast<U128>(GetReg(true, args.rn)) << 64) | static_cast<uint64_t>(d);
      } else {
        cpu_.v[args.rd] = GetReg(true, args.rn);
      }
      return;
    case VecOp::kFmovReg:
      cpu_.v[args.rd] = n & LaneMask(size);
      return;
    case VecOp::kFmovImm:
      cpu_.v[args.rd] = args.imm64;
      return;
    case VecOp::kFcsel:
      cpu_.v[args.rd] = (ConditionHolds(static_cast<Cond>(args.imm)) ? n : m) & LaneMask(size);
      return;

    // ---- Scalar only ----
    case VecOp::kFcvt:
      result = fp::Convert(env, size, args.imm, GetLane(n, args.imm, 0), env.FpcrRounding());
      break;
    case VecOp::kFmadd:
    case VecOp::kFmsub:
    case VecOp::kFnmadd:
    case VecOp::kFnmsub: {
      uint64_t a = GetLane(cpu_.v[args.imm], size, 0);  // Ra
      uint64_t op1 = GetLane(n, size, 0);
      if (args.op == VecOp::kFnmadd || args.op == VecOp::kFnmsub) {
        a = fp::Neg(size, a);
      }
      if (args.op == VecOp::kFmsub || args.op == VecOp::kFnmadd) {
        op1 = fp::Neg(size, op1);
      }
      result = fp::MulAdd(env, size, a, op1, GetLane(m, size, 0));
      break;
    }
    case VecOp::kFcmp: {
      uint64_t b = (args.imm & 2) ? 0 : GetLane(m, size, 0);
      SetNzcv(fp::Compare(env, size, GetLane(n, size, 0), b, args.imm & 1));
      cpu_.emulated_fpsr |= env.flags;
      return;
    }
    case VecOp::kFccmp:
      if (ConditionHolds(static_cast<Cond>(args.imm))) {
        SetNzcv(fp::Compare(env, size, GetLane(n, size, 0), GetLane(m, size, 0), args.imm64));
        cpu_.emulated_fpsr |= env.flags;
      } else {
        SetNzcv(args.imm2);
      }
      return;
    case VecOp::kFcvtToGeneral: {
      bool sf = args.imm2 & kFpInt64;
      uint64_t value =
          fp::ToFixed(env, size, GetLane(n, size, 0), static_cast<unsigned>(args.imm64),
                      args.imm2 & kFpIntUnsigned, sf ? 64 : 32, ToRounding(env, args.imm));
      SetReg(sf, args.rd, value);
      cpu_.emulated_fpsr |= env.flags;
      return;
    }
    case VecOp::kGeneralToFp: {
      bool sf = args.imm2 & kFpInt64;
      result = fp::FixedToFp(env, size, GetReg(sf, args.rn), static_cast<unsigned>(args.imm64),
                             args.imm2 & kFpIntUnsigned, sf ? 64 : 32, env.FpcrRounding());
      break;
    }

    // ---- Precision-changing vector forms ----
    case VecOp::kFcvtn:
    case VecOp::kFcvtxn: {
      // size = destination size; sources are twice as wide. FCVTXN rounds to odd.
      const unsigned elements = args.scalar ? 1 : 64 / EsizeBits(size);
      fp::Rounding rounding = args.op == VecOp::kFcvtxn ? fp::Rounding::kOdd : env.FpcrRounding();
      uint64_t narrow = 0;
      for (unsigned i = 0; i < elements; i++) {
        uint64_t r = fp::Convert(env, size, size + 1, GetLane(n, size + 1, i), rounding);
        narrow |= r << (i * EsizeBits(size));
      }
      // FCVTN2/FCVTXN2 write the upper half and keep the lower one.
      cpu_.v[args.rd] = (args.q && !args.scalar)
                            ? (static_cast<U128>(narrow) << 64) | static_cast<uint64_t>(d)
                            : static_cast<U128>(narrow);
      cpu_.emulated_fpsr |= env.flags;
      return;
    }
    case VecOp::kFcvtl: {
      // size = source size; FCVTL2 reads the upper half.
      const unsigned elements = 64 / EsizeBits(size);
      const unsigned base = args.q ? elements : 0;
      for (unsigned i = 0; i < elements; i++) {
        uint64_t r = fp::Convert(env, size + 1, size, GetLane(n, size, base + i),
                                 env.FpcrRounding());
        result = SetLane(result, size + 1, i, r);
      }
      cpu_.v[args.rd] = result;
      cpu_.emulated_fpsr |= env.flags;
      return;
    }

    // ---- Pairwise and across lanes ----
    case VecOp::kFaddp:
    case VecOp::kFmaxp:
    case VecOp::kFminp:
    case VecOp::kFmaxnmp:
    case VecOp::kFminnmp: {
      if (args.scalar) {  // the two lanes of Vn
        result = FpPairOp(env, args.op, size, GetLane(n, size, 0), GetLane(n, size, 1));
        break;
      }
      // Lanes of the concatenation Vm:Vn, Vn first.
      const unsigned elements = (args.q ? 128 : 64) / EsizeBits(size);
      auto concat = [&](unsigned j) {
        return j < elements ? GetLane(n, size, j) : GetLane(m, size, j - elements);
      };
      for (unsigned i = 0; i < elements; i++) {
        result = SetLane(result, size, i, FpPairOp(env, args.op, size, concat(2 * i),
                                                   concat(2 * i + 1)));
      }
      break;
    }
    case VecOp::kFmaxv:
    case VecOp::kFminv:
    case VecOp::kFmaxnmv:
    case VecOp::kFminnmv: {
      // Reduce() halves recursively: op(op(e0, e1), op(e2, e3)).
      uint64_t lo = FpPairOp(env, args.op, size, GetLane(n, size, 0), GetLane(n, size, 1));
      uint64_t hi = FpPairOp(env, args.op, size, GetLane(n, size, 2), GetLane(n, size, 3));
      result = FpPairOp(env, args.op, size, lo, hi);
      break;
    }

    // ---- Element-wise ----
    default: {
      const unsigned elements = args.scalar ? 1 : (args.q ? 128 : 64) / EsizeBits(size);
      for (unsigned i = 0; i < elements; i++) {
        uint64_t b = GetLane(m, size, args.indexed ? args.imm : i);
        uint64_t r = FpLaneOp(env, args, GetLane(n, size, i), b, GetLane(d, size, i));
        result = SetLane(result, size, i, r);
      }
      break;
    }
  }
  cpu_.emulated_fpsr |= env.flags;
  SetSimdResult(args, result);
}

}  // namespace berberis::arm64
