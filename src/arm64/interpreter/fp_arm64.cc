// Arm floating-point pseudocode in software. See fp_arm64.h.
//
// The pseudocode computes with real numbers and rounds once (FPRound). Here
// a real is sign * mant * 2^exp with a 128-bit integer mant. Where an exact
// result needs more bits (sums of far-apart operands, quotients, square
// roots), the bits shifted out are ORed into bit 0 ("sticky"); every caller
// keeps at least two bits between the result's last place and bit 0, so the
// rounding decisions and the inexact/underflow flags stay exact.

#include "fp_arm64.h"

#include <cstdint>
#include <initializer_list>

namespace berberis::arm64::fp {

namespace {

using U128 = unsigned __int128;

struct Format {
  unsigned bits;  // N
  unsigned e;     // exponent bits
  unsigned f;     // fraction bits
  int min_exp;    // exponent of the smallest normal number
};

constexpr Format GetFormat(unsigned size) {
  switch (size) {
    case 1:
      return {16, 5, 10, -14};
    case 2:
      return {32, 8, 23, -126};
    default:
      return {64, 11, 52, -1022};
  }
}

uint64_t SignBit(unsigned size) {
  return uint64_t{1} << (GetFormat(size).bits - 1);
}

uint64_t ExpMask(const Format& f) {
  return ((uint64_t{1} << f.e) - 1) << f.f;
}

uint64_t FracMask(const Format& f) {
  return (uint64_t{1} << f.f) - 1;
}

uint64_t Zero(unsigned size, bool sign) {
  return sign ? SignBit(size) : 0;
}

uint64_t Infinity(unsigned size, bool sign) {
  return Zero(size, sign) | ExpMask(GetFormat(size));
}

uint64_t MaxNormal(unsigned size, bool sign) {
  Format f = GetFormat(size);
  return Zero(size, sign) | (ExpMask(f) - (uint64_t{1} << f.f)) | FracMask(f);
}

uint64_t DefaultNaN(unsigned size) {
  Format f = GetFormat(size);
  return ExpMask(f) | (uint64_t{1} << (f.f - 1));
}

uint64_t QuietBit(unsigned size) {
  return uint64_t{1} << (GetFormat(size).f - 1);
}

// FPTwo, FPOnePointFive (positive).
uint64_t Two(unsigned size) {
  Format f = GetFormat(size);
  return uint64_t{(1u << (f.e - 1))} << f.f;  // biased exponent = bias + 1
}

uint64_t OnePointFive(unsigned size) {
  Format f = GetFormat(size);
  return (uint64_t{(1u << (f.e - 1)) - 1} << f.f) | (uint64_t{1} << (f.f - 1));
}

int Msb64(uint64_t x) {
  return 63 - __builtin_clzll(x);
}

int Msb128(U128 x) {
  uint64_t hi = static_cast<uint64_t>(x >> 64);
  return hi ? 64 + Msb64(hi) : Msb64(static_cast<uint64_t>(x));
}

enum class Type : uint8_t { kZero, kNonzero, kInfinity, kQNaN, kSNaN };

// An unpacked operand. For kNonzero, value = mant * 2^exp with bit 62 of
// mant set (so products of two fit in 126 bits).
struct Value {
  Type type;
  bool sign;
  int exp;
  uint64_t mant;

  bool IsNaN() const { return type == Type::kQNaN || type == Type::kSNaN; }
  bool IsZero() const { return type == Type::kZero; }
  bool IsInf() const { return type == Type::kInfinity; }
};

constexpr int kMantMsb = 62;

Value MakeNonzero(bool sign, int exp, uint64_t mant) {
  int shift = kMantMsb - Msb64(mant);
  return {Type::kNonzero, sign, exp - shift, mant << shift};
}

// FPUnpack. Denormal inputs are flushed (FZ) only for single and double.
// AHP selects the alternative half-precision format (no infinities or NaNs).
Value Unpack(Env& env, unsigned size, uint64_t op) {
  Format f = GetFormat(size);
  bool sign = (op >> (f.bits - 1)) & 1;
  uint64_t exp_field = (op >> f.f) & ((uint64_t{1} << f.e) - 1);
  uint64_t frac = op & FracMask(f);
  if (exp_field == 0) {
    if (frac == 0) {
      return {Type::kZero, sign, 0, 0};
    }
    if (size != 1 && (env.fpcr & kFpcrFz)) {
      env.flags |= kFpsrIdc;
      return {Type::kZero, sign, 0, 0};
    }
    return MakeNonzero(sign, f.min_exp - static_cast<int>(f.f), frac);
  }
  if (exp_field == (uint64_t{1} << f.e) - 1 && !(size == 1 && (env.fpcr & kFpcrAhp))) {
    if (frac == 0) {
      return {Type::kInfinity, sign, 0, 0};
    }
    return {(frac & QuietBit(size)) ? Type::kQNaN : Type::kSNaN, sign, 0, 0};
  }
  int bias = (1 << (f.e - 1)) - 1;
  return MakeNonzero(
      sign, static_cast<int>(exp_field) - bias - static_cast<int>(f.f), (uint64_t{1} << f.f) | frac);
}

// Whether to increment a truncated magnitude. The pseudocode rounds the
// signed value (RoundDown + error); this is the same decision on |value|.
bool RoundUp(Rounding rounding, bool sign, bool odd, bool inexact, bool gt_half, bool eq_half) {
  switch (rounding) {
    case Rounding::kTieEven:
      return gt_half || (eq_half && odd);
    case Rounding::kPosInf:
      return inexact && !sign;
    case Rounding::kNegInf:
      return inexact && sign;
    case Rounding::kZero:
    case Rounding::kOdd:
      return false;
    case Rounding::kTieAway:
      return gt_half || eq_half;
  }
  return false;
}

// Splits mant * 2^-shift (shift > 0) into its integer part and the
// classification of the fraction.
struct Split {
  U128 integer;
  bool inexact, gt_half, eq_half;
};

Split SplitRight(U128 mant, int shift) {
  if (shift > 128) {
    return {0, mant != 0, false, false};
  }
  U128 integer = shift == 128 ? 0 : mant >> shift;
  U128 rem = shift == 128 ? mant : mant & ((U128{1} << shift) - 1);
  U128 half = U128{1} << (shift - 1);
  return {integer, rem != 0, rem > half, rem == half};
}

// FPRound / FPRoundBase: rounds sign * mant * 2^exp (mant != 0, bit 0 may be
// sticky) to the format of `size`.
uint64_t Round(Env& env, unsigned size, bool sign, int exp, U128 mant, Rounding rounding) {
  Format f = GetFormat(size);
  int exponent = Msb128(mant) + exp;  // floor(log2(|value|))
  if (size != 1 && (env.fpcr & kFpcrFz) && exponent < f.min_exp) {
    env.flags |= kFpsrUfc;  // flush to zero: underflow, not inexact
    return Zero(size, sign);
  }
  int biased_exp = exponent - f.min_exp + 1;
  if (biased_exp < 0) {
    biased_exp = 0;
  }
  // Exponent of the result's unit in the last place.
  int unit = (biased_exp > 0 ? exponent : f.min_exp) - static_cast<int>(f.f);
  int shift = unit - exp;
  Split s;
  if (shift <= 0) {
    s = {mant << -shift, false, false, false};  // exact; fits in f + 1 bits
  } else {
    s = SplitRight(mant, shift);
  }
  bool inexact = s.inexact;
  uint64_t int_mant = static_cast<uint64_t>(s.integer);

  // Underflow: tiny before rounding, and inexact.
  if (biased_exp == 0 && inexact) {
    env.flags |= kFpsrUfc;
  }
  bool overflow_to_inf;
  switch (rounding) {
    case Rounding::kPosInf:
      overflow_to_inf = !sign;
      break;
    case Rounding::kNegInf:
      overflow_to_inf = sign;
      break;
    case Rounding::kZero:
    case Rounding::kOdd:
      overflow_to_inf = false;
      break;
    default:
      overflow_to_inf = true;
      break;
  }
  if (RoundUp(rounding, sign, int_mant & 1, inexact, s.gt_half, s.eq_half)) {
    int_mant++;
    if (int_mant == uint64_t{1} << f.f) {  // denormal rounded up to normal
      biased_exp = 1;
    }
    if (int_mant == uint64_t{2} << f.f) {  // rounded up to the next exponent
      biased_exp++;
      int_mant >>= 1;
    }
  }
  if (inexact && rounding == Rounding::kOdd) {
    int_mant |= 1;
  }

  uint64_t result;
  if (size != 1 || !(env.fpcr & kFpcrAhp)) {
    if (biased_exp >= (1 << f.e) - 1) {
      result = overflow_to_inf ? Infinity(size, sign) : MaxNormal(size, sign);
      env.flags |= kFpsrOfc;
      inexact = true;
    } else {
      result = Zero(size, sign) | (uint64_t(biased_exp) << f.f) | (int_mant & FracMask(f));
    }
  } else {  // alternative half precision: no infinity, saturate and signal invalid
    if (biased_exp >= (1 << f.e)) {
      result = Zero(size, sign) | (SignBit(size) - 1);
      env.flags |= kFpsrIoc;
      inexact = false;
    } else {
      result = Zero(size, sign) | (uint64_t(biased_exp) << f.f) | (int_mant & FracMask(f));
    }
  }
  if (inexact) {
    env.flags |= kFpsrIxc;
  }
  return result;
}

// FPRound of an exact or sticky real, with the sign of an exact zero result
// determined by the rounding mode (as in FPAdd and FPMulAdd).
uint64_t RoundOrZero(Env& env, unsigned size, bool sign, int exp, U128 mant) {
  Rounding rounding = env.FpcrRounding();
  if (mant == 0) {
    return Zero(size, rounding == Rounding::kNegInf);
  }
  return Round(env, size, sign, exp, mant, rounding);
}

// FPProcessNaN.
uint64_t ProcessNaN(Env& env, unsigned size, Type type, uint64_t op) {
  uint64_t result = op;
  if (type == Type::kSNaN) {
    result |= QuietBit(size);
    env.flags |= kFpsrIoc;
  }
  if (env.fpcr & kFpcrDn) {
    result = DefaultNaN(size);
  }
  return result;
}

// FPProcessNaNs: SNaNs first, then QNaNs, each in operand order.
bool ProcessNaNs(Env& env,
                 unsigned size,
                 const Value& v1,
                 const Value& v2,
                 uint64_t op1,
                 uint64_t op2,
                 uint64_t* result) {
  if (v1.type == Type::kSNaN) {
    *result = ProcessNaN(env, size, v1.type, op1);
  } else if (v2.type == Type::kSNaN) {
    *result = ProcessNaN(env, size, v2.type, op2);
  } else if (v1.type == Type::kQNaN) {
    *result = ProcessNaN(env, size, v1.type, op1);
  } else if (v2.type == Type::kQNaN) {
    *result = ProcessNaN(env, size, v2.type, op2);
  } else {
    return false;
  }
  return true;
}

// FPProcessNaNs3.
bool ProcessNaNs3(Env& env,
                  unsigned size,
                  const Value* v[3],
                  const uint64_t op[3],
                  uint64_t* result) {
  for (Type type : {Type::kSNaN, Type::kQNaN}) {
    for (int i = 0; i < 3; i++) {
      if (v[i]->type == type) {
        *result = ProcessNaN(env, size, type, op[i]);
        return true;
      }
    }
  }
  return false;
}

uint64_t InvalidOp(Env& env, unsigned size) {
  env.flags |= kFpsrIoc;
  return DefaultNaN(size);
}

// A signed real with a 128-bit mantissa (see the comment at the top).
struct Real {
  bool sign;
  int exp;
  U128 mant;  // 0 for zero
};

Real Normalize125(Real r) {
  if (r.mant != 0) {
    int shift = 125 - Msb128(r.mant);
    if (shift >= 0) {
      r.mant <<= shift;
    } else {
      r.mant >>= -shift;  // never loses bits: callers' mants have MSB <= 125
    }
    r.exp -= shift;
  }
  return r;
}

U128 ShiftRightSticky(U128 x, int amount) {
  if (amount == 0) {
    return x;
  }
  if (amount >= 128) {
    return x != 0;
  }
  return (x >> amount) | ((x & ((U128{1} << amount) - 1)) != 0);
}

// Sum of two reals whose significant bits span at most 106 bits each. After
// normalizing both to bit 125, the larger operand has at least 20 trailing
// zero bits; the smaller one is shifted right with its lost bits jammed into
// bit 0. Because bit 0 of the larger operand is clear, the jammed sum or
// difference equals the exact result with its own lost bits jammed. Bits are
// only lost for an exponent difference above 20, and then the result's MSB
// is at least bit 124, far above the sticky bit.
Real AddReals(Real a, Real b) {
  if (a.mant == 0) {
    return b;
  }
  if (b.mant == 0) {
    return a;
  }
  a = Normalize125(a);
  b = Normalize125(b);
  if (a.exp < b.exp) {
    Real t = a;
    a = b;
    b = t;
  }
  b.mant = ShiftRightSticky(b.mant, a.exp - b.exp);
  if (a.sign == b.sign) {
    return {a.sign, a.exp, a.mant + b.mant};
  }
  if (a.mant >= b.mant) {
    return {a.sign, a.exp, a.mant - b.mant};
  }
  return {b.sign, a.exp, b.mant - a.mant};
}

Real ToReal(const Value& v) {
  return {v.sign, v.exp, v.IsZero() ? 0 : U128{v.mant}};
}

uint64_t AddImpl(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool negate2) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  uint64_t result;
  if (ProcessNaNs(env, size, v1, v2, op1, op2, &result)) {
    return result;
  }
  v2.sign ^= negate2;
  if (v1.IsInf() && v2.IsInf() && v1.sign != v2.sign) {
    return InvalidOp(env, size);
  }
  if ((v1.IsInf() && !v1.sign) || (v2.IsInf() && !v2.sign)) {
    return Infinity(size, false);
  }
  if ((v1.IsInf() && v1.sign) || (v2.IsInf() && v2.sign)) {
    return Infinity(size, true);
  }
  if (v1.IsZero() && v2.IsZero() && v1.sign == v2.sign) {
    return Zero(size, v1.sign);
  }
  Real sum = AddReals(ToReal(v1), ToReal(v2));
  return RoundOrZero(env, size, sum.sign, sum.exp, sum.mant);
}

uint64_t MulImpl(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool mulx) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  uint64_t result;
  if (ProcessNaNs(env, size, v1, v2, op1, op2, &result)) {
    return result;
  }
  bool sign = v1.sign != v2.sign;
  if ((v1.IsInf() && v2.IsZero()) || (v1.IsZero() && v2.IsInf())) {
    return mulx ? (Two(size) | Zero(size, sign)) : InvalidOp(env, size);
  }
  if (v1.IsInf() || v2.IsInf()) {
    return Infinity(size, sign);
  }
  if (v1.IsZero() || v2.IsZero()) {
    return Zero(size, sign);
  }
  return Round(env, size, sign, v1.exp + v2.exp, U128{v1.mant} * v2.mant, env.FpcrRounding());
}

// Values of two non-NaN operands: -1, 0, 1.
int CompareValues(const Value& a, const Value& b) {
  if (a.IsZero() && b.IsZero()) {
    return 0;
  }
  int sa = a.IsZero() ? 0 : (a.sign ? -1 : 1);
  int sb = b.IsZero() ? 0 : (b.sign ? -1 : 1);
  if (sa != sb) {
    return sa < sb ? -1 : 1;
  }
  // Same nonzero sign: compare magnitudes.
  int mag;
  if (a.IsInf() || b.IsInf()) {
    mag = a.IsInf() == b.IsInf() ? 0 : (a.IsInf() ? 1 : -1);
  } else if (a.exp != b.exp) {
    mag = a.exp < b.exp ? -1 : 1;
  } else {
    mag = a.mant == b.mant ? 0 : (a.mant < b.mant ? -1 : 1);
  }
  return sa > 0 ? mag : -mag;
}

uint64_t MaxMinImpl(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool max) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  uint64_t result;
  if (ProcessNaNs(env, size, v1, v2, op1, op2, &result)) {
    return result;
  }
  int cmp = CompareValues(v1, v2);
  bool first = max ? cmp > 0 : cmp < 0;
  const Value& v = first ? v1 : v2;
  if (v.IsInf()) {
    return Infinity(size, v.sign);
  }
  if (v.IsZero()) {
    // Max prefers +0, min prefers -0.
    return Zero(size, max ? (v1.sign && v2.sign) : (v1.sign || v2.sign));
  }
  // FPRound of an operand's own value is exact (flushed operands are zero).
  return first ? op1 : op2;
}

uint64_t MaxMinNumImpl(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool max) {
  // A single quiet NaN loses against any number: replace it by -inf for max,
  // +inf for min. Only the type matters here; FPUnpack's side effects (IDC)
  // happen again in FPMax/FPMin.
  Env probe{env.fpcr};
  Value v1 = Unpack(probe, size, op1);
  Value v2 = Unpack(probe, size, op2);
  if (v1.type == Type::kQNaN && v2.type != Type::kQNaN) {
    op1 = Infinity(size, max);
  } else if (v1.type != Type::kQNaN && v2.type == Type::kQNaN) {
    op2 = Infinity(size, max);
  }
  return MaxMinImpl(env, size, op1, op2, max);
}

// FPMulAdd(addend, op1, op2) and the fused steps, which are addend + op1 * op2
// with a constant addend and special cases for inf * 0.
uint64_t MulAddImpl(Env& env, unsigned size, uint64_t addend, uint64_t op1, uint64_t op2) {
  Value va = Unpack(env, size, addend);
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  const Value* values[3] = {&va, &v1, &v2};
  const uint64_t ops[3] = {addend, op1, op2};
  uint64_t result;
  bool done = ProcessNaNs3(env, size, values, ops, &result);
  bool inf_times_zero = (v1.IsInf() && v2.IsZero()) || (v1.IsZero() && v2.IsInf());
  if (va.type == Type::kQNaN && inf_times_zero) {
    return InvalidOp(env, size);
  }
  if (done) {
    return result;
  }
  bool sign_p = v1.sign != v2.sign;
  bool inf_p = v1.IsInf() || v2.IsInf();
  bool zero_p = v1.IsZero() || v2.IsZero();
  if (inf_times_zero || (va.IsInf() && inf_p && va.sign != sign_p)) {
    return InvalidOp(env, size);
  }
  if ((va.IsInf() && !va.sign) || (inf_p && !sign_p)) {
    return Infinity(size, false);
  }
  if ((va.IsInf() && va.sign) || (inf_p && sign_p)) {
    return Infinity(size, true);
  }
  if (va.IsZero() && zero_p && va.sign == sign_p) {
    return Zero(size, va.sign);
  }
  Real product{sign_p, v1.exp + v2.exp, zero_p ? 0 : U128{v1.mant} * v2.mant};
  Real sum = AddReals(ToReal(va), product);
  return RoundOrZero(env, size, sum.sign, sum.exp, sum.mant);
}

// FPRecipStepFused / FPRSqrtStepFused: constant + (-op1) * op2, then for
// RSqrt halved, rounded once.
uint64_t StepFusedImpl(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool rsqrt) {
  op1 = Neg(size, op1);
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  uint64_t result;
  if (ProcessNaNs(env, size, v1, v2, op1, op2, &result)) {
    return result;
  }
  if ((v1.IsInf() && v2.IsZero()) || (v1.IsZero() && v2.IsInf())) {
    return rsqrt ? OnePointFive(size) : Two(size);
  }
  if (v1.IsInf() || v2.IsInf()) {
    return Infinity(size, v1.sign != v2.sign);
  }
  bool zero_p = v1.IsZero() || v2.IsZero();
  Real product{v1.sign != v2.sign, v1.exp + v2.exp, zero_p ? 0 : U128{v1.mant} * v2.mant};
  Real constant = rsqrt ? Real{false, 0, 3} : Real{false, 1, 1};  // 3.0 or 2.0
  Real sum = AddReals(constant, product);
  return RoundOrZero(env, size, sum.sign, sum.exp - (rsqrt ? 1 : 0), sum.mant);
}

// Integer square root of n, and whether it is exact.
U128 ISqrt(U128 n, bool* exact) {
  U128 result = 0;
  U128 bit = U128{1} << 126;
  while (bit > n) {
    bit >>= 2;
  }
  while (bit != 0) {
    if (n >= result + bit) {
      n -= result + bit;
      result = (result >> 1) + bit;
    } else {
      result >>= 1;
    }
    bit >>= 2;
  }
  *exact = n == 0;
  return result;
}

// RecipEstimate / RecipSqrtEstimate on 9-bit fixed point (ARMv8.0 precision).
uint32_t RecipEstimate9(uint32_t a) {
  a = a * 2 + 1;
  uint32_t b = (1u << 19) / a;
  return (b + 1) / 2;
}

uint32_t RecipSqrtEstimate9(uint32_t a) {
  if (a < 256) {
    a = a * 2 + 1;
  } else {
    a = (a >> 1) << 1;
    a = (a + 1) * 2;
  }
  uint64_t b = 512;
  while (uint64_t{a} * (b + 1) * (b + 1) < (uint64_t{1} << 28)) {
    b++;
  }
  return static_cast<uint32_t>((b + 1) / 2);
}

// The raw fraction of op widened to 52 bits and its biased exponent field.
void RawFraction(unsigned size, uint64_t op, uint64_t* fraction, int* exp) {
  Format f = GetFormat(size);
  *fraction = (op & FracMask(f)) << (52 - f.f);
  *exp = static_cast<int>((op >> f.f) & ((uint64_t{1} << f.e) - 1));
}

constexpr uint64_t kFrac52Mask = (uint64_t{1} << 52) - 1;

// ---- Host-FP fast path (x86-64 SSE/FMA3) ----
//
// For binary32/binary64 with FPCR's defaults (round to nearest, FZ = 0) the
// host computes the same IEEE 754 result as FPRound, and its inexact flag is
// FPSR.IXC. Arm and x86 differ only where NaNs are produced (Arm's default NaN
// is positive), in tininess detection, and in how DN/FZ/AHP apply, so any
// NaN operand, any infinite or NaN result, and any result in the lowest
// normal binade or below (except an exact zero) take the software path. The
// host runs with a clean MXCSR (all exceptions masked, round to nearest, no
// FTZ/DAZ); we only go fast if the thread's MXCSR has those settings already.
#if defined(__x86_64__)

constexpr uint32_t kMxcsrDefault = 0x1f80;
constexpr uint32_t kMxcsrFlags = 0x3f;
constexpr uint32_t kMxcsrPe = 0x20;

enum class HostOp { kAdd, kSub, kMul, kDiv, kSqrt, kMulAdd };

bool HostFmaAvailable() {
  static const bool available = [] {
    __builtin_cpu_init();  // may not have run yet (static initialization order)
    return __builtin_cpu_supports("fma") != 0;
  }();
  return available;
}

// The operation alone, for when inexactness doesn't matter (Env::ixc_set).
template <typename T>
void HostComputeNoFlags(HostOp op, T* acc, T b, T c) {
  constexpr bool kDouble = sizeof(T) == 8;
  switch (op) {
    case HostOp::kAdd:
      if constexpr (kDouble) {
        asm("addsd %1, %0" : "+x"(*acc) : "x"(b));
      } else {
        asm("addss %1, %0" : "+x"(*acc) : "x"(b));
      }
      break;
    case HostOp::kSub:
      if constexpr (kDouble) {
        asm("subsd %1, %0" : "+x"(*acc) : "x"(b));
      } else {
        asm("subss %1, %0" : "+x"(*acc) : "x"(b));
      }
      break;
    case HostOp::kMul:
      if constexpr (kDouble) {
        asm("mulsd %1, %0" : "+x"(*acc) : "x"(b));
      } else {
        asm("mulss %1, %0" : "+x"(*acc) : "x"(b));
      }
      break;
    case HostOp::kDiv:
      if constexpr (kDouble) {
        asm("divsd %1, %0" : "+x"(*acc) : "x"(b));
      } else {
        asm("divss %1, %0" : "+x"(*acc) : "x"(b));
      }
      break;
    case HostOp::kSqrt:
      if constexpr (kDouble) {
        asm("sqrtsd %0, %0" : "+x"(*acc));
      } else {
        asm("sqrtss %0, %0" : "+x"(*acc));
      }
      break;
    case HostOp::kMulAdd:
      if constexpr (kDouble) {
        asm("vfmadd231sd %2, %1, %0" : "+x"(*acc) : "x"(b), "x"(c));
      } else {
        asm("vfmadd231ss %2, %1, %0" : "+x"(*acc) : "x"(b), "x"(c));
      }
      break;
  }
}

template <typename T>
uint32_t HostCompute(HostOp op, T* acc, T b, T c) {
  constexpr bool kDouble = sizeof(T) == 8;
  uint32_t clean = kMxcsrDefault;
  uint32_t after;
  // ldmxcsr/op/stmxcsr in one asm statement so nothing moves between them.
  switch (op) {
    case HostOp::kAdd:
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\taddsd %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      } else {
        asm volatile("ldmxcsr %2\n\taddss %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      }
      break;
    case HostOp::kSub:
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\tsubsd %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      } else {
        asm volatile("ldmxcsr %2\n\tsubss %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      }
      break;
    case HostOp::kMul:
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\tmulsd %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      } else {
        asm volatile("ldmxcsr %2\n\tmulss %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      }
      break;
    case HostOp::kDiv:
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\tdivsd %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      } else {
        asm volatile("ldmxcsr %2\n\tdivss %3, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b));
      }
      break;
    case HostOp::kSqrt:
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\tsqrtsd %0, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean));
      } else {
        asm volatile("ldmxcsr %2\n\tsqrtss %0, %0\n\tstmxcsr %1" : "+x"(*acc), "=m"(after) : "m"(clean));
      }
      break;
    case HostOp::kMulAdd:  // *acc = *acc + b * c, one rounding
      if constexpr (kDouble) {
        asm volatile("ldmxcsr %2\n\tvfmadd231sd %4, %3, %0\n\tstmxcsr %1"
                     : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b), "x"(c));
      } else {
        asm volatile("ldmxcsr %2\n\tvfmadd231ss %4, %3, %0\n\tstmxcsr %1"
                     : "+x"(*acc), "=m"(after) : "m"(clean), "x"(b), "x"(c));
      }
      break;
  }
  return after;
}

template <typename T, typename Bits>
bool HostFastPathTyped(Env& env, HostOp op, Bits a, Bits b, Bits c, uint64_t* result) {
  constexpr int kMantBits = sizeof(T) == 8 ? 52 : 23;
  constexpr Bits kExpMax = sizeof(T) == 8 ? 0x7ff : 0xff;
  constexpr Bits kSign = Bits{1} << (sizeof(T) * 8 - 1);
  auto is_nan = [](Bits x) {
    return ((x >> kMantBits) & kExpMax) == kExpMax && (x & ((Bits{1} << kMantBits) - 1)) != 0;
  };
  if (is_nan(a) || is_nan(b) || is_nan(c)) {
    return false;
  }
  if (env.host_mxcsr_default < 0) {
    uint32_t mxcsr;
    asm volatile("stmxcsr %0" : "=m"(mxcsr));
    env.host_mxcsr_default = (mxcsr & ~kMxcsrFlags) == kMxcsrDefault;
  }
  if (!env.host_mxcsr_default) {
    return false;
  }
  T acc, tb, tc;
  // For MulAdd: a = addend, b and c the factors.
  __builtin_memcpy(&acc, &a, sizeof(T));
  __builtin_memcpy(&tb, &b, sizeof(T));
  __builtin_memcpy(&tc, &c, sizeof(T));
  if (env.ixc_set) {
    HostComputeNoFlags(op, &acc, tb, tc);
    Bits r;
    __builtin_memcpy(&r, &acc, sizeof(T));
    Bits exp = (r >> kMantBits) & kExpMax;
    if (exp == kExpMax) {
      return false;  // overflow, infinities, invalid operations
    }
    // Without the inexact flag a zero is known exact only for add/sub (a
    // nonzero sum can't round to zero); other tiny results go slow.
    if (exp <= 1 &&
        ((r & ~kSign) != 0 || (op != HostOp::kAdd && op != HostOp::kSub))) {
      return false;
    }
    *result = r;
    return true;
  }
  uint32_t after = HostCompute(op, &acc, tb, tc);
  Bits r;
  __builtin_memcpy(&r, &acc, sizeof(T));
  Bits exp = (r >> kMantBits) & kExpMax;
  if (exp == kExpMax) {
    return false;  // overflow, infinities, invalid operations
  }
  if (exp <= 1 && ((r & ~kSign) != 0 || (after & kMxcsrPe))) {
    return false;  // tiny (or underflowed to zero): Arm's tininess rules
  }
  if (after & kMxcsrPe) {
    env.flags |= kFpsrIxc;
  }
  *result = r;
  return true;
}

bool HostFastPath(Env& env, unsigned size, HostOp op, uint64_t a, uint64_t b, uint64_t c,
                  uint64_t* result) {
  if ((env.fpcr & (kFpcrFz | (3u << kFpcrRModeShift))) != 0) {
    return false;
  }
  if (op == HostOp::kMulAdd && !HostFmaAvailable()) {
    return false;
  }
  // size: log2 of the byte width (GetFormat).
  if (size == 3) {
    return HostFastPathTyped<double, uint64_t>(env, op, a, b, c, result);
  }
  if (size == 2) {
    return HostFastPathTyped<float, uint32_t>(env, op, static_cast<uint32_t>(a),
                                              static_cast<uint32_t>(b),
                                              static_cast<uint32_t>(c), result);
  }
  return false;
}

#else

enum class HostOp { kAdd, kSub, kMul, kDiv, kSqrt, kMulAdd };
bool HostFastPath(Env&, unsigned, HostOp, uint64_t, uint64_t, uint64_t, uint64_t*) {
  return false;
}

#endif

}  // namespace

uint64_t Neg(unsigned size, uint64_t op) {
  return op ^ SignBit(size);
}

uint64_t Abs(unsigned size, uint64_t op) {
  return op & ~SignBit(size);
}

bool IsNaN(unsigned size, uint64_t op) {
  Format f = GetFormat(size);
  return (op & ExpMask(f)) == ExpMask(f) && (op & FracMask(f)) != 0;
}

uint64_t Add(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kAdd, op1, op2, 0, &r)) {
    return r;
  }
  return AddImpl(env, size, op1, op2, false);
}

uint64_t Sub(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kSub, op1, op2, 0, &r)) {
    return r;
  }
  return AddImpl(env, size, op1, op2, true);
}

uint64_t Mul(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kMul, op1, op2, 0, &r)) {
    return r;
  }
  return MulImpl(env, size, op1, op2, false);
}

uint64_t MulX(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return MulImpl(env, size, op1, op2, true);
}

uint64_t Div(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kDiv, op1, op2, 0, &r)) {
    return r;
  }
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  uint64_t result;
  if (ProcessNaNs(env, size, v1, v2, op1, op2, &result)) {
    return result;
  }
  bool sign = v1.sign != v2.sign;
  if ((v1.IsInf() && v2.IsInf()) || (v1.IsZero() && v2.IsZero())) {
    return InvalidOp(env, size);
  }
  if (v1.IsInf() || v2.IsZero()) {
    if (!v1.IsInf()) {
      env.flags |= kFpsrDzc;
    }
    return Infinity(size, sign);
  }
  if (v1.IsZero() || v2.IsInf()) {
    return Zero(size, sign);
  }
  // Both mants have bit 62 set, so the quotient has 64 or 65 bits.
  U128 dividend = U128{v1.mant} << 64;
  U128 q = dividend / v2.mant;
  bool rem = dividend % v2.mant != 0;
  return Round(env, size, sign, v1.exp - v2.exp - 64 - 1, (q << 1) | rem, env.FpcrRounding());
}

uint64_t Sqrt(Env& env, unsigned size, uint64_t op) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kSqrt, op, 0, 0, &r)) {
    return r;
  }
  Value v = Unpack(env, size, op);
  if (v.IsNaN()) {
    return ProcessNaN(env, size, v.type, op);
  }
  if (v.IsZero()) {
    return Zero(size, v.sign);
  }
  if (v.IsInf() && !v.sign) {
    return Infinity(size, false);
  }
  if (v.sign) {
    return InvalidOp(env, size);
  }
  U128 m = v.mant;
  int exp = v.exp;
  if (exp & 1) {
    m <<= 1;
    exp -= 1;
  }
  bool exact;
  U128 root = ISqrt(m << 64, &exact);  // 63 or 64 bits
  return Round(env, size, false, (exp - 64) / 2 - 1, (root << 1) | !exact, env.FpcrRounding());
}

uint64_t MulAdd(Env& env, unsigned size, uint64_t addend, uint64_t op1, uint64_t op2) {
  if (uint64_t r; HostFastPath(env, size, HostOp::kMulAdd, addend, op1, op2, &r)) {
    return r;
  }
  return MulAddImpl(env, size, addend, op1, op2);
}

uint64_t Max(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return MaxMinImpl(env, size, op1, op2, true);
}

uint64_t Min(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return MaxMinImpl(env, size, op1, op2, false);
}

uint64_t MaxNum(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return MaxMinNumImpl(env, size, op1, op2, true);
}

uint64_t MinNum(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return MaxMinNumImpl(env, size, op1, op2, false);
}

uint8_t Compare(Env& env, unsigned size, uint64_t op1, uint64_t op2, bool signal_nans) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  if (v1.IsNaN() || v2.IsNaN()) {
    if (v1.type == Type::kSNaN || v2.type == Type::kSNaN || signal_nans) {
      env.flags |= kFpsrIoc;
    }
    return 0b0011;
  }
  int cmp = CompareValues(v1, v2);
  return cmp == 0 ? 0b0110 : (cmp < 0 ? 0b1000 : 0b0010);
}

bool CompareEq(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  if (v1.IsNaN() || v2.IsNaN()) {
    if (v1.type == Type::kSNaN || v2.type == Type::kSNaN) {
      env.flags |= kFpsrIoc;
    }
    return false;
  }
  return CompareValues(v1, v2) == 0;
}

bool CompareGe(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  if (v1.IsNaN() || v2.IsNaN()) {
    env.flags |= kFpsrIoc;
    return false;
  }
  return CompareValues(v1, v2) >= 0;
}

bool CompareGt(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  Value v1 = Unpack(env, size, op1);
  Value v2 = Unpack(env, size, op2);
  if (v1.IsNaN() || v2.IsNaN()) {
    env.flags |= kFpsrIoc;
    return false;
  }
  return CompareValues(v1, v2) > 0;
}

uint64_t RoundInt(Env& env, unsigned size, uint64_t op, Rounding rounding, bool exact) {
  Value v = Unpack(env, size, op);
  if (v.IsNaN()) {
    return ProcessNaN(env, size, v.type, op);
  }
  if (v.IsInf()) {
    return Infinity(size, v.sign);
  }
  if (v.IsZero()) {
    return Zero(size, v.sign);
  }
  if (v.exp >= 0) {
    return op;  // already integral (and not a flushed denormal)
  }
  Split s = SplitRight(v.mant, -v.exp);
  U128 integer = s.integer;
  if (RoundUp(rounding, v.sign, integer & 1, s.inexact, s.gt_half, s.eq_half)) {
    integer++;
  }
  uint64_t result = integer == 0 ? Zero(size, v.sign)
                                 : Round(env, size, v.sign, 0, integer, Rounding::kZero);
  if (s.inexact && exact) {
    env.flags |= kFpsrIxc;
  }
  return result;
}

uint64_t Convert(Env& env, unsigned to_size, unsigned from_size, uint64_t op, Rounding rounding) {
  Value v = Unpack(env, from_size, op);
  bool alt_hp = to_size == 1 && (env.fpcr & kFpcrAhp);
  if (v.IsNaN()) {
    uint64_t result;
    if (alt_hp) {
      result = Zero(to_size, v.sign);
    } else if (env.fpcr & kFpcrDn) {
      result = DefaultNaN(to_size);
    } else {
      // FPConvertNaN: keep the sign and the payload's top bits, set quiet.
      Format from = GetFormat(from_size);
      Format to = GetFormat(to_size);
      uint64_t payload = op & (QuietBit(from_size) - 1);
      payload = to.f >= from.f ? payload << (to.f - from.f) : payload >> (from.f - to.f);
      result = Zero(to_size, v.sign) | DefaultNaN(to_size) | payload;
    }
    if (v.type == Type::kSNaN || alt_hp) {
      env.flags |= kFpsrIoc;
    }
    return result;
  }
  if (v.IsInf()) {
    if (alt_hp) {
      env.flags |= kFpsrIoc;
      return Zero(to_size, v.sign) | (SignBit(to_size) - 1);
    }
    return Infinity(to_size, v.sign);
  }
  if (v.IsZero()) {
    return Zero(to_size, v.sign);
  }
  return Round(env, to_size, v.sign, v.exp, v.mant, rounding);
}

uint64_t ToFixed(Env& env,
                 unsigned size,
                 uint64_t op,
                 unsigned fbits,
                 bool is_unsigned,
                 unsigned int_bits,
                 Rounding rounding) {
  Value v = Unpack(env, size, op);
  const uint64_t int_mask = int_bits == 64 ? ~uint64_t{0} : (uint64_t{1} << int_bits) - 1;
  const U128 signed_max = (U128{1} << (int_bits - 1)) - 1;
  const U128 unsigned_max = int_mask;
  if (v.IsNaN()) {
    env.flags |= kFpsrIoc;
    return 0;
  }
  if (v.IsZero()) {
    return 0;
  }
  bool overflow = false;
  bool inexact = false;
  U128 mag = 0;
  if (v.IsInf()) {
    overflow = true;
  } else {
    int e = v.exp + static_cast<int>(fbits);
    if (e >= 0) {
      if (e > 64) {
        overflow = true;  // |value| >= 2^126
      } else {
        mag = U128{v.mant} << e;
      }
    } else {
      Split s = SplitRight(v.mant, -e);
      mag = s.integer;
      inexact = s.inexact;
      if (RoundUp(rounding, v.sign, mag & 1, s.inexact, s.gt_half, s.eq_half)) {
        mag++;
      }
    }
  }
  uint64_t result;
  if (is_unsigned) {
    if (!overflow && v.sign && mag != 0) {
      overflow = true;
    }
    if (overflow) {
      result = v.sign ? 0 : int_mask;
    } else if (mag > unsigned_max) {
      overflow = true;
      result = int_mask;
    } else {
      result = static_cast<uint64_t>(mag);
    }
  } else {
    U128 limit = v.sign ? signed_max + 1 : signed_max;
    if (overflow || mag > limit) {
      overflow = true;
      mag = limit;
    }
    result = static_cast<uint64_t>(v.sign ? U128{0} - mag : mag) & int_mask;
  }
  if (overflow) {
    env.flags |= kFpsrIoc;
  } else if (inexact) {
    env.flags |= kFpsrIxc;
  }
  return result;
}

uint64_t FixedToFp(Env& env,
                   unsigned size,
                   uint64_t op,
                   unsigned fbits,
                   bool is_unsigned,
                   unsigned int_bits,
                   Rounding rounding) {
  if (int_bits < 64) {
    op &= (uint64_t{1} << int_bits) - 1;
  }
  bool sign = false;
  if (!is_unsigned && ((op >> (int_bits - 1)) & 1)) {
    sign = true;
    op = (0 - op) & (int_bits == 64 ? ~uint64_t{0} : (uint64_t{1} << int_bits) - 1);
  }
  if (op == 0) {
    return Zero(size, false);
  }
  return Round(env, size, sign, -static_cast<int>(fbits), op, rounding);
}

uint64_t RecipEstimate(Env& env, unsigned size, uint64_t op) {
  Value v = Unpack(env, size, op);
  if (v.IsNaN()) {
    return ProcessNaN(env, size, v.type, op);
  }
  if (v.IsInf()) {
    return Zero(size, v.sign);
  }
  if (v.IsZero()) {
    env.flags |= kFpsrDzc;
    return Infinity(size, v.sign);
  }
  Format f = GetFormat(size);
  int log2 = kMantMsb + v.exp;  // floor(log2(|value|))
  if (log2 < f.min_exp - 2) {   // |value| < 2^(min_exp - 2): 2^-16, 2^-128, 2^-1024
    bool overflow_to_inf;
    switch (env.FpcrRounding()) {
      case Rounding::kPosInf:
        overflow_to_inf = !v.sign;
        break;
      case Rounding::kNegInf:
        overflow_to_inf = v.sign;
        break;
      case Rounding::kZero:
        overflow_to_inf = false;
        break;
      default:
        overflow_to_inf = true;
        break;
    }
    env.flags |= kFpsrOfc | kFpsrIxc;
    return overflow_to_inf ? Infinity(size, v.sign) : MaxNormal(size, v.sign);
  }
  if (size != 1 && (env.fpcr & kFpcrFz) && log2 >= -f.min_exp) {  // 2^126, 2^1022
    env.flags |= kFpsrUfc;
    return Zero(size, v.sign);
  }
  uint64_t fraction;
  int exp;
  RawFraction(size, op, &fraction, &exp);
  if (exp == 0) {
    if (!((fraction >> 51) & 1)) {
      exp = -1;
      fraction = (fraction << 2) & kFrac52Mask;
    } else {
      fraction = (fraction << 1) & kFrac52Mask;
    }
  }
  uint32_t scaled = 0x100 | static_cast<uint32_t>(fraction >> 44);
  int bias_x2 = 2 * ((1 << (f.e - 1)) - 1);  // 29, 253, 2045 = 2 * bias - 1
  int result_exp = bias_x2 - 1 - exp;
  uint32_t estimate = RecipEstimate9(scaled);
  fraction = uint64_t{estimate & 0xff} << 44;
  if (result_exp == 0) {
    fraction = (uint64_t{1} << 51) | (fraction >> 1);
  } else if (result_exp == -1) {
    fraction = (uint64_t{1} << 50) | (fraction >> 2);
    result_exp = 0;
  }
  return Zero(size, v.sign) | (uint64_t(result_exp) << f.f) | (fraction >> (52 - f.f));
}

uint64_t RSqrtEstimate(Env& env, unsigned size, uint64_t op) {
  Value v = Unpack(env, size, op);
  if (v.IsNaN()) {
    return ProcessNaN(env, size, v.type, op);
  }
  if (v.IsZero()) {
    env.flags |= kFpsrDzc;
    return Infinity(size, v.sign);
  }
  if (v.sign) {
    return InvalidOp(env, size);
  }
  if (v.IsInf()) {
    return Zero(size, false);
  }
  Format f = GetFormat(size);
  uint64_t fraction;
  int exp;
  RawFraction(size, op, &fraction, &exp);
  if (exp == 0) {
    while (!((fraction >> 51) & 1)) {
      fraction = (fraction << 1) & kFrac52Mask;
      exp--;
    }
    fraction = (fraction << 1) & kFrac52Mask;
  }
  // Scale to [0.25, 1) keeping the exponent's parity: an even biased
  // exponent is an odd unbiased one ([0.5, 1)), and vice versa ([0.25, 0.5)).
  uint32_t scaled = (exp & 1) == 0 ? 0x100 | static_cast<uint32_t>(fraction >> 44)
                                   : 0x80 | static_cast<uint32_t>(fraction >> 45);
  int bias = (1 << (f.e - 1)) - 1;
  int result_exp = (3 * bias - 1 - exp) / 2;  // (44 - exp) / 2, (380 - exp) / 2, (3068 - exp) / 2
  uint32_t estimate = RecipSqrtEstimate9(scaled);
  return (uint64_t(result_exp) << f.f) | (uint64_t{estimate & 0xff} << (f.f - 8));
}

uint64_t RecipStepFused(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return StepFusedImpl(env, size, op1, op2, false);
}

uint64_t RSqrtStepFused(Env& env, unsigned size, uint64_t op1, uint64_t op2) {
  return StepFusedImpl(env, size, op1, op2, true);
}

uint64_t Recpx(Env& env, unsigned size, uint64_t op) {
  Value v = Unpack(env, size, op);
  if (v.IsNaN()) {
    return ProcessNaN(env, size, v.type, op);
  }
  Format f = GetFormat(size);
  uint64_t exp_field = (op & ExpMask(f)) >> f.f;
  uint64_t max_exp = (uint64_t{1} << f.e) - 2;
  uint64_t exp = exp_field == 0 ? max_exp : (~exp_field & ((uint64_t{1} << f.e) - 1));
  return Zero(size, v.sign) | (exp << f.f);
}

uint32_t UnsignedRecipEstimate(uint32_t op) {
  if (!(op >> 31)) {
    return 0xffffffff;
  }
  return (RecipEstimate9(op >> 23) & 0x1ff) << 23;
}

uint32_t UnsignedRSqrtEstimate(uint32_t op) {
  if ((op >> 30) == 0) {
    return 0xffffffff;
  }
  return (RecipSqrtEstimate9(op >> 23) & 0x1ff) << 23;
}

}  // namespace berberis::arm64::fp
