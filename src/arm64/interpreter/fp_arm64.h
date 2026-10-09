// Arm floating-point semantics in software: the shared pseudocode of the Arm
// Architecture Reference Manual (DDI 0487), chapter J1 "shared/functions/float"
// (FPUnpack, FPRound, FPProcessNaNs, FPAdd, FPMulAdd, FPToFixed, FPConvert,
// FPRecipEstimate, ...), for half, single and double precision.
//
// Clean-room: written from the Arm ARM only; see docs/clean-room.md.
//
// This is the interpreter's reference implementation: results and FPSR flags
// are bit-exact for every FPCR setting we implement (RMode, FZ, DN, AHP).
// Values are bit patterns in the low bits of a uint64_t; `size` is log2 of
// the byte size: 1 = half, 2 = single, 3 = double. Arithmetic on half
// precision (FEAT_FP16) is not in our ISA profile; half is used only by
// conversions, where FZ16 is ignored as the pseudocode's FPUnpackCV and
// FPRoundCV do.
//
// FP exceptions are never trapped (FPCR trap enables are RAZ/WI), so
// FPProcessException reduces to setting cumulative FPSR bits in Env::flags.

#ifndef BERBERIS_SRC_ARM64_INTERPRETER_FP_ARM64_H_
#define BERBERIS_SRC_ARM64_INTERPRETER_FP_ARM64_H_

#include <cstdint>

namespace berberis::arm64::fp {

// FPSR cumulative exception bits.
inline constexpr uint32_t kFpsrIoc = 1u << 0;  // invalid operation
inline constexpr uint32_t kFpsrDzc = 1u << 1;  // divide by zero
inline constexpr uint32_t kFpsrOfc = 1u << 2;  // overflow
inline constexpr uint32_t kFpsrUfc = 1u << 3;  // underflow
inline constexpr uint32_t kFpsrIxc = 1u << 4;  // inexact
inline constexpr uint32_t kFpsrIdc = 1u << 7;  // input denormal

// FPCR fields.
inline constexpr uint32_t kFpcrAhp = 1u << 26;
inline constexpr uint32_t kFpcrDn = 1u << 25;
inline constexpr uint32_t kFpcrFz = 1u << 24;
inline constexpr unsigned kFpcrRModeShift = 22;

// FPRounding. The first four match FPCR.RMode.
enum class Rounding : uint8_t { kTieEven, kPosInf, kNegInf, kZero, kTieAway, kOdd };

struct Env {
  uint32_t fpcr;
  uint32_t flags = 0;  // FPSR bits raised by the operations
  // FPSR.IXC is already set (it's sticky): inexact results needn't be
  // detected, which lets the host fast path skip its MXCSR round trip.
  bool ixc_set = false;
  // Host fast path: MXCSR state checked once per instruction (-1: not yet).
  int8_t host_mxcsr_default = -1;

  Rounding FpcrRounding() const { return static_cast<Rounding>((fpcr >> kFpcrRModeShift) & 3); }
};

// Bit-level helpers (no flags).
uint64_t Neg(unsigned size, uint64_t op);
uint64_t Abs(unsigned size, uint64_t op);
bool IsNaN(unsigned size, uint64_t op);

// Arithmetic (FPCR rounding mode).
uint64_t Add(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t Sub(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t Mul(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t MulX(Env& env, unsigned size, uint64_t op1, uint64_t op2);  // inf * 0 = +-2
uint64_t Div(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t Sqrt(Env& env, unsigned size, uint64_t op);
// addend + op1 * op2 with a single rounding.
uint64_t MulAdd(Env& env, unsigned size, uint64_t addend, uint64_t op1, uint64_t op2);
uint64_t Max(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t Min(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t MaxNum(Env& env, unsigned size, uint64_t op1, uint64_t op2);
uint64_t MinNum(Env& env, unsigned size, uint64_t op1, uint64_t op2);

// Comparisons. Compare returns NZCV (bit 3 = N ... bit 0 = V).
uint8_t Compare(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool signal_nans);
bool CompareEq(Env& env, unsigned size, uint64_t op1, uint64_t op2);
bool CompareGe(Env& env, unsigned size, uint64_t op1, uint64_t op2);
bool CompareGt(Env& env, unsigned size, uint64_t op1, uint64_t op2);

// Rounding to integral (FRINT*): exact = FRINTX (signals inexact).
uint64_t RoundInt(Env& env, unsigned size, uint64_t op, Rounding rounding, bool exact);
// Between precisions (FCVT, FCVTN, FCVTL, FCVTXN with Rounding::kOdd).
uint64_t Convert(Env& env, unsigned to_size, unsigned from_size, uint64_t op, Rounding rounding);
// FP to an int_bits-wide integer with fbits fraction bits, saturating.
uint64_t ToFixed(Env& env,
                 unsigned size,
                 uint64_t op,
                 unsigned fbits,
                 bool is_unsigned,
                 unsigned int_bits,
                 Rounding rounding);
// An int_bits-wide integer with fbits fraction bits to FP.
uint64_t FixedToFp(Env& env,
                   unsigned size,
                   uint64_t op,
                   unsigned fbits,
                   bool is_unsigned,
                   unsigned int_bits,
                   Rounding rounding);

// Estimates and Newton-Raphson steps (FRECPE, FRSQRTE, FRECPS, FRSQRTS, FRECPX).
uint64_t RecipEstimate(Env& env, unsigned size, uint64_t op);
uint64_t RSqrtEstimate(Env& env, unsigned size, uint64_t op);
uint64_t RecipStepFused(Env& env, unsigned size, uint64_t op1, uint64_t op2);  // 2 - op1 * op2
uint64_t RSqrtStepFused(Env& env, unsigned size, uint64_t op1, uint64_t op2);  // (3 - op1 * op2) / 2
uint64_t Recpx(Env& env, unsigned size, uint64_t op);
// URECPE / URSQRTE on 32-bit lanes.
uint32_t UnsignedRecipEstimate(uint32_t op);
uint32_t UnsignedRSqrtEstimate(uint32_t op);

}  // namespace berberis::arm64::fp

#endif  // BERBERIS_SRC_ARM64_INTERPRETER_FP_ARM64_H_
