// Tests for the software FP core (fp_arm64.h).
//
// Where Arm and IEEE 754 agree (FPCR.FZ = 0, FPCR.DN = 0, non-NaN results),
// the host SSE unit is the oracle: results must be bit-identical in all four
// rounding modes, and IOC/DZC/OFC/IXC must match. UFC is not compared: x86
// detects tininess after rounding, Arm before. NaN results, FZ, DN, AHP and
// the estimate instructions are checked against values worked out from the
// Arm ARM pseudocode.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>

#include "gtest/gtest.h"

#include "fp_arm64.h"

namespace berberis::arm64::fp {
namespace {

// ---- Host oracle ----

uint32_t GetMxcsr() {
  uint32_t mxcsr;
  asm volatile("stmxcsr %0" : "=m"(mxcsr));
  return mxcsr;
}

void SetMxcsr(uint32_t mxcsr) {
  asm volatile("ldmxcsr %0" : : "m"(mxcsr));
}

// Arm RMode (RN, RP, RM, RZ) to MXCSR.RC (RN, down, up, zero).
constexpr uint32_t kRc[4] = {0, 2, 1, 3};

class HostFp {
 public:
  explicit HostFp(unsigned rmode) : saved_(GetMxcsr()) {
    SetMxcsr((saved_ & ~0x603fu) | (kRc[rmode] << 13) | 0x1f80u);  // all masked, no FTZ/DAZ
  }
  ~HostFp() { SetMxcsr(saved_); }
  void ClearFlags() { SetMxcsr(GetMxcsr() & ~0x3fu); }
  // MXCSR flags as FPSR bits, without UFC and IDC.
  uint32_t Flags() const {
    uint32_t m = GetMxcsr();
    return ((m & 1) ? kFpsrIoc : 0) | ((m & 4) ? kFpsrDzc : 0) | ((m & 8) ? kFpsrOfc : 0) |
           ((m & 32) ? kFpsrIxc : 0);
  }

 private:
  uint32_t saved_;
};

template <typename T>
uint64_t Bits(T x) {
  if constexpr (sizeof(T) == 4) {
    uint32_t b;
    memcpy(&b, &x, 4);
    return b;
  } else {
    uint64_t b;
    memcpy(&b, &x, 8);
    return b;
  }
}

float F32(uint64_t b) {
  float x;
  uint32_t b32 = static_cast<uint32_t>(b);
  memcpy(&x, &b32, 4);
  return x;
}

double F64(uint64_t b) {
  double x;
  memcpy(&x, &b, 8);
  return x;
}

// Host ops through inline asm so they run under the current MXCSR.
#define HOST_BINOP(name, insn_s, insn_d)                  \
  uint64_t Host##name(unsigned size, uint64_t a, uint64_t b) { \
    if (size == 2) {                                      \
      float x = F32(a), y = F32(b);                       \
      asm volatile(insn_s " %1, %0" : "+x"(x) : "x"(y));  \
      return Bits(x);                                     \
    }                                                     \
    double x = F64(a), y = F64(b);                        \
    asm volatile(insn_d " %1, %0" : "+x"(x) : "x"(y));    \
    return Bits(x);                                       \
  }

HOST_BINOP(Add, "addss", "addsd")
HOST_BINOP(Sub, "subss", "subsd")
HOST_BINOP(Mul, "mulss", "mulsd")
HOST_BINOP(Div, "divss", "divsd")

uint64_t HostSqrt(unsigned size, uint64_t a) {
  if (size == 2) {
    float x = F32(a);
    asm volatile("sqrtss %0, %0" : "+x"(x));
    return Bits(x);
  }
  double x = F64(a);
  asm volatile("sqrtsd %0, %0" : "+x"(x));
  return Bits(x);
}

uint64_t HostFma(unsigned size, uint64_t addend, uint64_t a, uint64_t b) {
  volatile float fa = F32(a), fb = F32(b), fc = F32(addend);
  volatile double da = F64(a), db = F64(b), dc = F64(addend);
  return size == 2 ? Bits(std::fma(fa, fb, fc)) : Bits(std::fma(da, db, dc));
}

uint64_t HostConvert(unsigned to_size, uint64_t a) {
  if (to_size == 2) {
    double x = F64(a);
    float y;
    asm volatile("cvtsd2ss %1, %0" : "=x"(y) : "x"(x));
    return Bits(y);
  }
  float x = F32(a);
  double y;
  asm volatile("cvtss2sd %1, %0" : "=x"(y) : "x"(x));
  return Bits(y);
}

// roundss/roundsd with an explicit mode (imm bits 1:0: RN, down, up, zero),
// precision exception suppressed (bit 3) unless exact.
uint64_t HostRoundInt(unsigned size, uint64_t a, unsigned rc, bool exact) {
  if (size == 2) {
    float x = F32(a);
    if (exact) {
      asm volatile("roundss $4, %0, %0" : "+x"(x));  // MXCSR.RC, inexact signalled
    } else {
      switch (rc) {
        case 0: asm volatile("roundss $8, %0, %0" : "+x"(x)); break;
        case 1: asm volatile("roundss $9, %0, %0" : "+x"(x)); break;
        case 2: asm volatile("roundss $10, %0, %0" : "+x"(x)); break;
        default: asm volatile("roundss $11, %0, %0" : "+x"(x)); break;
      }
    }
    return Bits(x);
  }
  double x = F64(a);
  if (exact) {
    asm volatile("roundsd $4, %0, %0" : "+x"(x));
  } else {
    switch (rc) {
      case 0: asm volatile("roundsd $8, %0, %0" : "+x"(x)); break;
      case 1: asm volatile("roundsd $9, %0, %0" : "+x"(x)); break;
      case 2: asm volatile("roundsd $10, %0, %0" : "+x"(x)); break;
      default: asm volatile("roundsd $11, %0, %0" : "+x"(x)); break;
    }
  }
  return Bits(x);
}

// ---- Operand generator: random bits, specials, and near-boundary values ----

class Gen {
 public:
  explicit Gen(uint64_t seed) : rng_(seed) {}

  uint64_t Operand(unsigned size) {
    const unsigned bits = size == 2 ? 32 : 64;
    const unsigned f = size == 2 ? 23 : 52;
    const unsigned e = bits - 1 - f;
    const uint64_t max_exp = (uint64_t{1} << e) - 1;
    uint64_t sign = Next(2) << (bits - 1);
    uint64_t frac = Next64() & ((uint64_t{1} << f) - 1);
    switch (Next(12)) {
      case 0:
        return sign;  // zero
      case 1:
        return sign | (max_exp << f);  // infinity
      case 2:
        return sign | (max_exp << f) | (frac | 1);  // NaN (quiet or signalling)
      case 3:
        return sign | frac;  // denormal (or zero)
      case 4:
        return sign | (uint64_t{1 + Next(3)} << f) | frac;  // near the smallest normal
      case 5:
        return sign | ((max_exp - 1 - Next(3)) << f) | frac;  // near the largest normal
      case 6:  // few fraction bits: exact results and ties
        return sign | ((max_exp / 2 + Next(64) - 32) << f) | (frac & ~((uint64_t{1} << (f - 4)) - 1));
      case 7:  // integers and halves near 2^f
        return sign | ((max_exp / 2 + Next(f + 2)) << f) | frac;
      default:
        return sign | (Next(max_exp) << f) | frac;  // any finite
    }
  }

  // Second operand near the first one's exponent (cancellation, ties).
  uint64_t Near(unsigned size, uint64_t a) {
    const unsigned f = size == 2 ? 23 : 52;
    if (Next(2)) {
      return Operand(size);
    }
    uint64_t b = a + Next(64) - 32;
    if (Next(2)) {
      b ^= uint64_t{1} << (f + (size == 2 ? 8 : 11));  // flip the sign
    }
    return size == 2 ? static_cast<uint32_t>(b) : b;
  }

  uint64_t Next(uint64_t n) { return std::uniform_int_distribution<uint64_t>(0, n - 1)(rng_); }
  uint64_t Next64() { return rng_(); }

 private:
  std::mt19937_64 rng_;
};

constexpr int kIterations = 200000;

bool IsInfTimesZero(unsigned size, uint64_t a, uint64_t b) {
  uint64_t inf = size == 2 ? 0x7f800000 : 0x7ff0000000000000;
  auto is_inf = [&](uint64_t x) { return Abs(size, x) == inf; };
  auto is_zero = [&](uint64_t x) { return Abs(size, x) == 0; };
  return (is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b));
}

// Compares an Arm op against the host in every rounding mode.
template <typename ArmOp, typename HostOp>
void CheckAgainstHost(const char* name, unsigned size, int arity, ArmOp arm, HostOp host) {
  Gen gen(size * 1000 + arity);
  for (unsigned rmode = 0; rmode < 4; rmode++) {
    HostFp host_fp(rmode);
    for (int i = 0; i < kIterations; i++) {
      uint64_t a = gen.Operand(size);
      uint64_t b = gen.Near(size, a);
      uint64_t c = arity == 3 ? gen.Near(size, a) : 0;
      Env env{rmode << kFpcrRModeShift};
      uint64_t ours = arm(env, size, a, b, c);
      host_fp.ClearFlags();
      uint64_t expected = host(size, a, b, c);
      uint32_t host_flags = host_fp.Flags();
      if (IsNaN(size, expected)) {
        ASSERT_TRUE(IsNaN(size, ours)) << name << std::hex << " a=" << a << " b=" << b << " c=" << c;
      } else {
        ASSERT_EQ(ours, expected) << name << " size=" << size << " rmode=" << rmode << std::hex
                                  << " a=" << a << " b=" << b << " c=" << c;
      }
      if (arity == 3 && IsNaN(size, c) && IsInfTimesZero(size, a, b)) {
        continue;  // Arm signals invalid here, IEEE 754 leaves it open (see NaNPropagation)
      }
      ASSERT_EQ(env.flags & ~(kFpsrUfc | kFpsrIdc), host_flags)
          << name << " size=" << size << " rmode=" << rmode << std::hex << " a=" << a
          << " b=" << b << " c=" << c << " result=" << ours;
    }
  }
}

TEST(FpArm64, ArithmeticMatchesHost) {
  for (unsigned size : {2u, 3u}) {
    CheckAgainstHost("add", size, 2,
                     [](Env& e, unsigned s, uint64_t a, uint64_t b, uint64_t) { return Add(e, s, a, b); },
                     [](unsigned s, uint64_t a, uint64_t b, uint64_t) { return HostAdd(s, a, b); });
    CheckAgainstHost("sub", size, 2,
                     [](Env& e, unsigned s, uint64_t a, uint64_t b, uint64_t) { return Sub(e, s, a, b); },
                     [](unsigned s, uint64_t a, uint64_t b, uint64_t) { return HostSub(s, a, b); });
    CheckAgainstHost("mul", size, 2,
                     [](Env& e, unsigned s, uint64_t a, uint64_t b, uint64_t) { return Mul(e, s, a, b); },
                     [](unsigned s, uint64_t a, uint64_t b, uint64_t) { return HostMul(s, a, b); });
    CheckAgainstHost("div", size, 2,
                     [](Env& e, unsigned s, uint64_t a, uint64_t b, uint64_t) { return Div(e, s, a, b); },
                     [](unsigned s, uint64_t a, uint64_t b, uint64_t) { return HostDiv(s, a, b); });
    CheckAgainstHost("sqrt", size, 1,
                     [](Env& e, unsigned s, uint64_t a, uint64_t, uint64_t) { return Sqrt(e, s, a); },
                     [](unsigned s, uint64_t a, uint64_t, uint64_t) { return HostSqrt(s, a); });
    CheckAgainstHost(
        "fma", size, 3,
        [](Env& e, unsigned s, uint64_t a, uint64_t b, uint64_t c) { return MulAdd(e, s, c, a, b); },
        [](unsigned s, uint64_t a, uint64_t b, uint64_t c) { return HostFma(s, c, a, b); });
  }
}

TEST(FpArm64, ConvertMatchesHost) {
  CheckAgainstHost(
      "fcvt s<-d", 3, 1,
      [](Env& e, unsigned, uint64_t a, uint64_t, uint64_t) {
        return Convert(e, 2, 3, a, e.FpcrRounding());
      },
      [](unsigned, uint64_t a, uint64_t, uint64_t) { return HostConvert(2, a); });
  CheckAgainstHost(
      "fcvt d<-s", 2, 1,
      [](Env& e, unsigned, uint64_t a, uint64_t, uint64_t) {
        return Convert(e, 3, 2, a, e.FpcrRounding());
      },
      [](unsigned, uint64_t a, uint64_t, uint64_t) { return HostConvert(3, a); });
}

TEST(FpArm64, RoundIntMatchesHost) {
  for (unsigned size : {2u, 3u}) {
    for (bool exact : {false, true}) {
      CheckAgainstHost(
          exact ? "frintx" : "frint", size, 1,
          [exact](Env& e, unsigned s, uint64_t a, uint64_t, uint64_t) {
            return RoundInt(e, s, a, e.FpcrRounding(), exact);
          },
          [exact](unsigned s, uint64_t a, uint64_t, uint64_t) {
            return HostRoundInt(s, a, (GetMxcsr() >> 13) & 3, exact);
          });
    }
  }
}

// ---- Arm-specific behaviour ----

constexpr uint64_t kOneS = 0x3f800000, kTwoS = 0x40000000, kInfS = 0x7f800000;
constexpr uint64_t kQNaNS = 0x7fc00001, kSNaNS = 0x7f800001, kDefaultNaNS = 0x7fc00000;
constexpr uint64_t kMinNormalS = 0x00800000, kDenormS = 0x00000001;

TEST(FpArm64, NaNPropagation) {
  Env env{0};
  // SNaN wins over QNaN regardless of order and is quietened.
  EXPECT_EQ(Add(env, 2, kQNaNS, kSNaNS | 0x80000000), 0xffc00001u);
  EXPECT_EQ(env.flags, kFpsrIoc);
  env.flags = 0;
  // First QNaN wins; no flags.
  EXPECT_EQ(Mul(env, 2, kOneS, 0xffc00002), 0xffc00002u);
  EXPECT_EQ(Mul(env, 2, 0x7fc00003, 0xffc00002), 0x7fc00003u);
  EXPECT_EQ(env.flags, 0u);
  // FSUB doesn't negate a NaN second operand.
  EXPECT_EQ(Sub(env, 2, kOneS, kQNaNS), kQNaNS);
  // Default NaN for invalid operations; DN replaces propagated NaNs.
  EXPECT_EQ(Sub(env, 2, kInfS, kInfS), kDefaultNaNS);
  EXPECT_EQ(env.flags, kFpsrIoc);
  Env dn{kFpcrDn};
  EXPECT_EQ(Add(dn, 2, kOneS, 0xffc12345), kDefaultNaNS);
  // FMA: addend NaNs are first; QNaN addend with inf * 0 is invalid.
  env.flags = 0;
  EXPECT_EQ(MulAdd(env, 2, 0x7fc00007, kQNaNS, kOneS), 0x7fc00007u);
  EXPECT_EQ(MulAdd(env, 2, kQNaNS, kSNaNS, kOneS), 0x7fc00001u);
  EXPECT_EQ(env.flags, kFpsrIoc);
  env.flags = 0;
  EXPECT_EQ(MulAdd(env, 2, 0x7fc00007, kInfS, 0), kDefaultNaNS);
  EXPECT_EQ(env.flags, kFpsrIoc);
}

TEST(FpArm64, MaxMin) {
  Env env{0};
  EXPECT_EQ(Max(env, 2, 0x80000000, 0), 0u);
  EXPECT_EQ(Min(env, 2, 0, 0x80000000), 0x80000000u);
  EXPECT_EQ(Max(env, 2, kQNaNS, kOneS), kQNaNS);
  EXPECT_EQ(MaxNum(env, 2, kQNaNS, kOneS), kOneS);
  EXPECT_EQ(MinNum(env, 2, kOneS, kQNaNS), kOneS);
  EXPECT_EQ(MaxNum(env, 2, kQNaNS, 0xff800000), 0xff800000u);
  EXPECT_EQ(env.flags, 0u);
  // An SNaN still wins (quietened) in the NM forms.
  EXPECT_EQ(MaxNum(env, 2, kOneS, kSNaNS), 0x7fc00001u);
  EXPECT_EQ(env.flags, kFpsrIoc);
}

TEST(FpArm64, FlushToZero) {
  Env env{kFpcrFz};
  // Input denormals become zero and set IDC.
  EXPECT_EQ(Add(env, 2, kDenormS, kDenormS), 0u);
  EXPECT_EQ(env.flags, kFpsrIdc);
  // Tiny results flush to zero with UFC only.
  env.flags = 0;
  EXPECT_EQ(Mul(env, 2, kMinNormalS, 0x3f000000), 0u);  // min normal * 0.5
  EXPECT_EQ(env.flags, kFpsrUfc);
  // Flushing happens before rounding: a result that would round up to the
  // smallest normal is still flushed.
  env.flags = 0;
  EXPECT_EQ(Mul(env, 2, kMinNormalS, 0x3f7fffff), 0u);
  EXPECT_EQ(env.flags, kFpsrUfc);
  // Without FZ, underflow is detected before rounding, too.
  Env no_fz{0};
  EXPECT_EQ(Mul(no_fz, 2, kMinNormalS, 0x3f7fffff), kMinNormalS);
  EXPECT_EQ(no_fz.flags, kFpsrUfc | kFpsrIxc);
  // Half precision ignores FZ (conversions).
  env.flags = 0;
  EXPECT_EQ(Convert(env, 2, 1, 0x0001, Rounding::kTieEven), 0x33800000u);  // 2^-24
  EXPECT_EQ(env.flags, 0u);
}

TEST(FpArm64, Compare) {
  Env env{0};
  EXPECT_EQ(Compare(env, 2, kOneS, kTwoS, false), 0b1000);
  EXPECT_EQ(Compare(env, 2, kTwoS, kOneS, false), 0b0010);
  EXPECT_EQ(Compare(env, 2, 0x80000000, 0, false), 0b0110);
  EXPECT_EQ(Compare(env, 2, kQNaNS, kOneS, false), 0b0011);
  EXPECT_EQ(env.flags, 0u);
  EXPECT_EQ(Compare(env, 2, kQNaNS, kOneS, true), 0b0011);
  EXPECT_EQ(env.flags, kFpsrIoc);
  env.flags = 0;
  EXPECT_FALSE(CompareEq(env, 2, kQNaNS, kQNaNS));
  EXPECT_EQ(env.flags, 0u);
  EXPECT_FALSE(CompareGe(env, 2, kQNaNS, kOneS));
  EXPECT_EQ(env.flags, kFpsrIoc);
}

TEST(FpArm64, HalfPrecision) {
  Env env{0};
  EXPECT_EQ(Convert(env, 1, 2, kOneS, Rounding::kTieEven), 0x3c00u);
  EXPECT_EQ(Convert(env, 1, 2, 0x47800000, Rounding::kTieEven), 0x7c00u);  // 65536 -> inf
  EXPECT_EQ(env.flags, kFpsrOfc | kFpsrIxc);
  EXPECT_EQ(Convert(env, 2, 1, 0x7e01, Rounding::kTieEven), 0x7fc02000u);  // NaN payload
  EXPECT_EQ(Convert(env, 1, 3, 0x7ff8000000000001, Rounding::kTieEven), 0x7e00u);
  EXPECT_EQ(Convert(env, 1, 2, 0xffa00000, Rounding::kTieEven), 0xff00u);  // SNaN quietened
  // Alternative half precision: exponent 31 is a normal number; overflow and
  // NaN/inf inputs are invalid.
  Env ahp{kFpcrAhp};
  EXPECT_EQ(Convert(ahp, 2, 1, 0x7c00, Rounding::kTieEven), 0x47800000u);  // 65536
  EXPECT_EQ(Convert(ahp, 1, 2, 0x47800000, Rounding::kTieEven), 0x7c00u);
  EXPECT_EQ(ahp.flags, 0u);
  EXPECT_EQ(Convert(ahp, 1, 2, 0x48000000, Rounding::kTieEven), 0x7fffu);  // 131072
  EXPECT_EQ(Convert(ahp, 1, 2, kInfS | 0x80000000, Rounding::kTieEven), 0xffffu);
  EXPECT_EQ(Convert(ahp, 1, 2, kQNaNS, Rounding::kTieEven), 0u);
  EXPECT_EQ(ahp.flags, kFpsrIoc);
}

TEST(FpArm64, RoundToOdd) {
  Env env{0};
  // 1 + 2^-30 is not a float: round to odd gives 1 + 2^-23.
  EXPECT_EQ(Convert(env, 2, 3, 0x3ff0000004000000, Rounding::kOdd), 0x3f800001u);
  EXPECT_EQ(Convert(env, 2, 3, 0x3ff0000000000000, Rounding::kOdd), kOneS);
  // Overflow saturates to the largest normal.
  EXPECT_EQ(Convert(env, 2, 3, 0x7fefffffffffffff, Rounding::kOdd), 0x7f7fffffu);
}

TEST(FpArm64, ToFixed) {
  Env env{0};
  EXPECT_EQ(ToFixed(env, 2, 0x3fc00000, 0, false, 32, Rounding::kTieEven), 2u);  // 1.5
  EXPECT_EQ(ToFixed(env, 2, 0x40200000, 0, false, 32, Rounding::kTieEven), 2u);  // 2.5
  EXPECT_EQ(ToFixed(env, 2, 0x40200000, 0, false, 32, Rounding::kTieAway), 3u);
  EXPECT_EQ(ToFixed(env, 2, 0xc0200000, 0, false, 32, Rounding::kTieAway), 0xfffffffdu);
  EXPECT_EQ(ToFixed(env, 2, 0xc0200000, 0, false, 32, Rounding::kNegInf), 0xfffffffdu);
  EXPECT_EQ(ToFixed(env, 2, 0xc0200000, 0, false, 32, Rounding::kZero), 0xfffffffeu);
  EXPECT_EQ(env.flags, kFpsrIxc);
  env.flags = 0;
  EXPECT_EQ(ToFixed(env, 2, 0x4f000000, 0, false, 32, Rounding::kZero), 0x7fffffffu);  // 2^31
  EXPECT_EQ(env.flags, kFpsrIoc);
  EXPECT_EQ(ToFixed(env, 2, 0xcf000000, 0, false, 32, Rounding::kZero), 0x80000000u);  // -2^31
  EXPECT_EQ(ToFixed(env, 2, 0xbf000000, 0, true, 32, Rounding::kZero), 0u);  // -0.5
  EXPECT_EQ(ToFixed(env, 3, 0x7ff8000000000000, 0, false, 64, Rounding::kZero), 0u);
  EXPECT_EQ(ToFixed(env, 3, 0xfff0000000000000, 0, false, 64, Rounding::kZero),
            0x8000000000000000u);
  EXPECT_EQ(ToFixed(env, 3, 0x7ff0000000000000, 0, true, 64, Rounding::kZero), ~uint64_t{0});
  // Fixed point: 1.25 with 8 fraction bits.
  EXPECT_EQ(ToFixed(env, 2, 0x3fa00000, 8, false, 32, Rounding::kZero), 0x140u);
  env.flags = 0;
  EXPECT_EQ(ToFixed(env, 2, 0xbf000000, 0, true, 32, Rounding::kTieEven), 0u);  // -0.5 -> -0
  EXPECT_EQ(env.flags, kFpsrIxc);
}

TEST(FpArm64, FixedToFp) {
  Env env{0};
  EXPECT_EQ(FixedToFp(env, 2, 0xffffffff, 0, false, 32, Rounding::kTieEven), 0xbf800000u);
  EXPECT_EQ(FixedToFp(env, 2, 0xffffffff, 0, true, 32, Rounding::kTieEven), 0x4f800000u);
  EXPECT_EQ(FixedToFp(env, 2, 0x80000000, 0, false, 32, Rounding::kTieEven), 0xcf000000u);
  EXPECT_EQ(FixedToFp(env, 3, 0x8000000000000000, 0, false, 64, Rounding::kTieEven),
            0xc3e0000000000000u);
  EXPECT_EQ(FixedToFp(env, 2, 0x140, 8, false, 32, Rounding::kTieEven), 0x3fa00000u);
  EXPECT_EQ(env.flags, kFpsrIxc);  // 0xffffffff as unsigned is inexact in single
  EXPECT_EQ(FixedToFp(env, 2, 0, 3, false, 32, Rounding::kNegInf), 0u);
}

TEST(FpArm64, Estimates) {
  Env env{0};
  // FRECPE(1.0) = 0.998046875 (0x3f7f8000); FRECPE(2.0) = 0x3eff8000.
  EXPECT_EQ(RecipEstimate(env, 2, kOneS), 0x3f7f8000u);
  EXPECT_EQ(RecipEstimate(env, 2, kTwoS), 0x3eff8000u);
  EXPECT_EQ(RecipEstimate(env, 3, 0x3ff0000000000000), 0x3feff00000000000u);
  // FRSQRTE(1.0) = 0x3f7f8000, FRSQRTE(4.0) = 0x3eff8000.
  EXPECT_EQ(RSqrtEstimate(env, 2, kOneS), 0x3f7f8000u);
  EXPECT_EQ(RSqrtEstimate(env, 2, 0x40800000), 0x3eff8000u);
  EXPECT_EQ(env.flags, 0u);
  // Specials.
  EXPECT_EQ(RecipEstimate(env, 2, 0x80000000), 0xff800000u);
  EXPECT_EQ(env.flags, kFpsrDzc);
  env.flags = 0;
  EXPECT_EQ(RecipEstimate(env, 2, kDenormS), kInfS);  // |x| < 2^-128
  EXPECT_EQ(env.flags, kFpsrOfc | kFpsrIxc);
  env.flags = 0;
  EXPECT_EQ(RSqrtEstimate(env, 2, 0xbf800000), kDefaultNaNS);
  EXPECT_EQ(env.flags, kFpsrIoc);
  // Steps: FRECPS(a, b) = 2 - a * b; FRSQRTS = (3 - a * b) / 2; inf * 0 cases.
  env.flags = 0;
  EXPECT_EQ(RecipStepFused(env, 2, kOneS, kOneS), kOneS);
  EXPECT_EQ(RSqrtStepFused(env, 2, kOneS, kOneS), kOneS);
  EXPECT_EQ(RecipStepFused(env, 2, kInfS, 0x80000000), kTwoS);
  EXPECT_EQ(RSqrtStepFused(env, 2, kInfS, 0), 0x3fc00000u);
  EXPECT_EQ(env.flags, 0u);
  // FRECPX.
  EXPECT_EQ(Recpx(env, 2, kOneS), 0x40000000u);
  EXPECT_EQ(Recpx(env, 2, kDenormS | 0x80000000), 0xff000000u);
  // Integer estimates.
  EXPECT_EQ(UnsignedRecipEstimate(0x7fffffff), 0xffffffffu);
  EXPECT_EQ(UnsignedRecipEstimate(0x80000000), 0xff800000u);
  EXPECT_EQ(UnsignedRSqrtEstimate(0x3fffffff), 0xffffffffu);
  EXPECT_EQ(UnsignedRSqrtEstimate(0x40000000), 0xff800000u);
}

}  // namespace
}  // namespace berberis::arm64::fp
