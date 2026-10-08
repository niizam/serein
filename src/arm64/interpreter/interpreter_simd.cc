// A64 interpreter: SIMD&FP semantics for what decoder_simd.h decodes, plus
// AdvSIMD structure loads/stores.
//
// Written from the Arm Architecture Reference Manual (DDI 0487), chapter C7
// "A64 Advanced SIMD and Floating-point Instruction Descriptions" and its
// shared pseudocode. Clean-room: see docs/clean-room.md.
//
// Registers are CPUState::v (__uint128_t, lane 0 in the low bits). Results of
// 64-bit vector forms and scalar forms clear the rest of the destination.

#include <cstdint>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"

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

int64_t Signed(uint64_t lane, unsigned size) {
  return static_cast<int64_t>(SignExtend(lane, EsizeBits(size)));
}

uint64_t Ones(bool condition) {
  return condition ? ~uint64_t{0} : 0;
}

// Logical shift right / left that yield 0 for amounts >= the lane width.
uint64_t Lsr(uint64_t x, unsigned amount) {
  return amount >= 64 ? 0 : x >> amount;
}
uint64_t Lsl(uint64_t x, unsigned amount) {
  return amount >= 64 ? 0 : x << amount;
}
int64_t Asr(int64_t x, unsigned amount) {
  return x >> (amount >= 64 ? 63 : amount);
}

// Rounding shift right of a lane value held exactly in 128 bits.
__int128 RoundingShiftRight(__int128 x, unsigned amount) {
  if (amount == 0) {
    return x;
  }
  return (x + (static_cast<__int128>(1) << (amount - 1))) >> amount;
}

uint64_t ReverseBits8(uint64_t byte) {
  return __builtin_bitreverse8(static_cast<uint8_t>(byte));
}

unsigned CountLeadingZeros(uint64_t x, unsigned bits) {
  return x == 0 ? bits : __builtin_clzll(x) - (64 - bits);
}

}  // namespace

void Interpreter::SetSimdResult(const SimdArgs& args, U128 value) {
  if (args.scalar) {
    value &= LaneMask(args.size);
  } else if (!args.q) {
    value = static_cast<uint64_t>(value);
  }
  cpu_.v[args.rd] = value;
}

void Interpreter::Simd(const SimdArgs& args) {
  switch (args.op) {
    case VecOp::kSaddlp:
    case VecOp::kUaddlp:
    case VecOp::kSadalp:
    case VecOp::kUadalp:
    case VecOp::kXtn:
    case VecOp::kShll:
    case VecOp::kShrn:
    case VecOp::kRshrn:
    case VecOp::kSshll:
    case VecOp::kUshll:
    case VecOp::kSaddl:
    case VecOp::kUaddl:
    case VecOp::kSaddw:
    case VecOp::kUaddw:
    case VecOp::kSsubl:
    case VecOp::kUsubl:
    case VecOp::kSsubw:
    case VecOp::kUsubw:
    case VecOp::kAddhn:
    case VecOp::kRaddhn:
    case VecOp::kSubhn:
    case VecOp::kRsubhn:
    case VecOp::kSabal:
    case VecOp::kUabal:
    case VecOp::kSabdl:
    case VecOp::kUabdl:
    case VecOp::kSmlal:
    case VecOp::kUmlal:
    case VecOp::kSmlsl:
    case VecOp::kUmlsl:
    case VecOp::kSmull:
    case VecOp::kUmull:
    case VecOp::kSaddlv:
    case VecOp::kUaddlv:
    case VecOp::kSmaxv:
    case VecOp::kUmaxv:
    case VecOp::kSminv:
    case VecOp::kUminv:
    case VecOp::kAddv:
      return SimdWidthChangingOp(args);
    case VecOp::kInsGeneral:
    case VecOp::kInsElement:
    case VecOp::kUmov:
    case VecOp::kSmov:
    case VecOp::kUzp1:
    case VecOp::kTrn1:
    case VecOp::kZip1:
    case VecOp::kUzp2:
    case VecOp::kTrn2:
    case VecOp::kZip2:
    case VecOp::kExt:
    case VecOp::kTbl:
    case VecOp::kTbx:
    case VecOp::kMovi:
    case VecOp::kOrrImm:
    case VecOp::kBicImm:
    case VecOp::kFmovToGeneral:
    case VecOp::kFmovFromGeneral:
    case VecOp::kFmovReg:
    case VecOp::kFabs:
    case VecOp::kFneg:
    case VecOp::kFmovImm:
    case VecOp::kFcsel:
      return SimdOtherOp(args);
    default:
      return SimdLaneOp(args);
  }
}

// Ops whose result lanes have the same size as their source lanes.
void Interpreter::SimdLaneOp(const SimdArgs& args) {
  const unsigned size = args.size;
  const unsigned esize = EsizeBits(size);
  const uint64_t mask = LaneMask(size);
  const unsigned elements = args.scalar ? 1 : (args.q ? 128 : 64) / esize;
  const U128 n = cpu_.v[args.rn];
  const U128 m = cpu_.v[args.rm];
  const U128 d = cpu_.v[args.rd];
  const unsigned sh = args.imm;
  // Pairwise ops read lanes of the concatenation m:n (n first). Scalar ADDP
  // reads the two lanes of n.
  const unsigned pair_elements = args.scalar ? 2 : elements;
  auto concat = [&](unsigned j) {
    return j < pair_elements ? GetLane(n, size, j) : GetLane(m, size, j - pair_elements);
  };
  bool saturated = false;
  auto saturate_signed = [&](__int128 x) -> uint64_t {
    __int128 max = (static_cast<__int128>(1) << (esize - 1)) - 1;
    __int128 min = -max - 1;
    if (x > max || x < min) {
      saturated = true;
      x = x > max ? max : min;
    }
    return static_cast<uint64_t>(x);
  };
  auto saturate_unsigned = [&](__int128 x) -> uint64_t {
    __int128 max = static_cast<__int128>(mask);
    if (x > max || x < 0) {
      saturated = true;
      x = x > max ? max : 0;
    }
    return static_cast<uint64_t>(x);
  };

  U128 result = 0;
  for (unsigned i = 0; i < elements; i++) {
    const uint64_t a = GetLane(n, size, i);
    const uint64_t b = GetLane(m, size, i);
    const uint64_t c = GetLane(d, size, i);
    const int64_t sa = Signed(a, size);
    const int64_t sb = Signed(b, size);
    uint64_t pa = concat(2 * i), pb = concat(2 * i + 1);
    uint64_t r;
    switch (args.op) {
      case VecOp::kAnd:
        r = a & b;
        break;
      case VecOp::kBic:
        r = a & ~b;
        break;
      case VecOp::kOrr:
        r = a | b;
        break;
      case VecOp::kOrn:
        r = a | ~b;
        break;
      case VecOp::kEor:
        r = a ^ b;
        break;
      case VecOp::kBsl:  // Vd selects: 1 -> Vn, 0 -> Vm
        r = (c & a) | (~c & b);
        break;
      case VecOp::kBit:  // insert Vn bits where Vm is 1
        r = c ^ ((c ^ a) & b);
        break;
      case VecOp::kBif:  // insert Vn bits where Vm is 0
        r = c ^ ((c ^ a) & ~b);
        break;
      case VecOp::kAdd:
        r = a + b;
        break;
      case VecOp::kSub:
        r = a - b;
        break;
      case VecOp::kMul:
        r = a * b;
        break;
      case VecOp::kMla:
        r = c + a * b;
        break;
      case VecOp::kMls:
        r = c - a * b;
        break;
      case VecOp::kCmeq:
        r = Ones(a == b);
        break;
      case VecOp::kCmtst:
        r = Ones((a & b) != 0);
        break;
      case VecOp::kCmgt:
        r = Ones(sa > sb);
        break;
      case VecOp::kCmhi:
        r = Ones(a > b);
        break;
      case VecOp::kCmge:
        r = Ones(sa >= sb);
        break;
      case VecOp::kCmhs:
        r = Ones(a >= b);
        break;
      case VecOp::kSshl:
      case VecOp::kUshl: {
        // Shift by the signed low byte of the Vm lane; negative shifts right.
        int shift = static_cast<int8_t>(b & 0xff);
        if (shift >= 0) {
          r = shift >= static_cast<int>(esize) ? 0 : Lsl(a, shift);
        } else if (args.op == VecOp::kSshl) {
          r = static_cast<uint64_t>(Asr(sa, -shift));
        } else {
          r = -shift >= static_cast<int>(esize) ? 0 : Lsr(a, -shift);
        }
        break;
      }
      case VecOp::kSmax:
        r = sa > sb ? a : b;
        break;
      case VecOp::kUmax:
        r = a > b ? a : b;
        break;
      case VecOp::kSmin:
        r = sa < sb ? a : b;
        break;
      case VecOp::kUmin:
        r = a < b ? a : b;
        break;
      case VecOp::kSmaxp:
        r = Signed(pa, size) > Signed(pb, size) ? pa : pb;
        break;
      case VecOp::kUmaxp:
        r = pa > pb ? pa : pb;
        break;
      case VecOp::kSminp:
        r = Signed(pa, size) < Signed(pb, size) ? pa : pb;
        break;
      case VecOp::kUminp:
        r = pa < pb ? pa : pb;
        break;
      case VecOp::kAddp:
        r = pa + pb;
        break;
      case VecOp::kSabd:
        r = static_cast<uint64_t>(sa > sb ? sa - sb : sb - sa);
        break;
      case VecOp::kUabd:
        r = a > b ? a - b : b - a;
        break;
      case VecOp::kSaba:
        r = c + static_cast<uint64_t>(sa > sb ? sa - sb : sb - sa);
        break;
      case VecOp::kUaba:
        r = c + (a > b ? a - b : b - a);
        break;
      // Halving ops: lanes are at most 32 bits, so 64-bit arithmetic is exact.
      case VecOp::kShadd:
        r = static_cast<uint64_t>((sa + sb) >> 1);
        break;
      case VecOp::kUhadd:
        r = (a + b) >> 1;
        break;
      case VecOp::kSrhadd:
        r = static_cast<uint64_t>((sa + sb + 1) >> 1);
        break;
      case VecOp::kUrhadd:
        r = (a + b + 1) >> 1;
        break;
      case VecOp::kShsub:
        r = static_cast<uint64_t>((sa - sb) >> 1);
        break;
      case VecOp::kUhsub:
        r = static_cast<uint64_t>((static_cast<int64_t>(a) - static_cast<int64_t>(b)) >> 1);
        break;
      case VecOp::kSqadd:
        r = saturate_signed(static_cast<__int128>(sa) + sb);
        break;
      case VecOp::kUqadd:
        r = saturate_unsigned(static_cast<__int128>(a) + b);
        break;
      case VecOp::kSqsub:
        r = saturate_signed(static_cast<__int128>(sa) - sb);
        break;
      case VecOp::kUqsub:
        r = saturate_unsigned(static_cast<__int128>(a) - b);
        break;
      // Two-register miscellaneous.
      case VecOp::kRev64:
      case VecOp::kRev32:
      case VecOp::kRev16: {
        unsigned container = args.op == VecOp::kRev64 ? 64 : args.op == VecOp::kRev32 ? 32 : 16;
        r = GetLane(n, size, i ^ (container / esize - 1));
        break;
      }
      case VecOp::kCls:
        r = CountLeadingZeros(((a >> 1) ^ a) & (mask >> 1), esize - 1);
        break;
      case VecOp::kClz:
        r = CountLeadingZeros(a, esize);
        break;
      case VecOp::kCnt:
        r = __builtin_popcountll(a);
        break;
      case VecOp::kNot:
        r = ~a;
        break;
      case VecOp::kRbit:
        r = ReverseBits8(a);
        break;
      case VecOp::kCmgt0:
        r = Ones(sa > 0);
        break;
      case VecOp::kCmge0:
        r = Ones(sa >= 0);
        break;
      case VecOp::kCmeq0:
        r = Ones(a == 0);
        break;
      case VecOp::kCmle0:
        r = Ones(sa <= 0);
        break;
      case VecOp::kCmlt0:
        r = Ones(sa < 0);
        break;
      case VecOp::kAbs:
        r = sa < 0 ? 0 - a : a;
        break;
      case VecOp::kNeg:
        r = 0 - a;
        break;
      // Shift by immediate (sh in [1, esize] for right shifts, [0, esize) for left).
      case VecOp::kSshr:
        r = static_cast<uint64_t>(Asr(sa, sh));
        break;
      case VecOp::kUshr:
        r = sh >= esize ? 0 : a >> sh;
        break;
      case VecOp::kSsra:
        r = c + static_cast<uint64_t>(Asr(sa, sh));
        break;
      case VecOp::kUsra:
        r = c + (sh >= esize ? 0 : a >> sh);
        break;
      case VecOp::kSrshr:
        r = static_cast<uint64_t>(RoundingShiftRight(sa, sh));
        break;
      case VecOp::kUrshr:
        r = static_cast<uint64_t>(RoundingShiftRight(static_cast<__int128>(a), sh));
        break;
      case VecOp::kSrsra:
        r = c + static_cast<uint64_t>(RoundingShiftRight(sa, sh));
        break;
      case VecOp::kUrsra:
        r = c + static_cast<uint64_t>(RoundingShiftRight(static_cast<__int128>(a), sh));
        break;
      case VecOp::kShl:
        r = a << sh;
        break;
      case VecOp::kSli:
        r = (a << sh) | (c & ((uint64_t{1} << sh) - 1));
        break;
      case VecOp::kSri:
        r = sh >= esize ? c : (a >> sh) | (c & ~(mask >> sh));
        break;
      case VecOp::kDupElement:
        r = GetLane(n, size, args.imm);
        break;
      case VecOp::kDupGeneral:
        r = GetReg(true, args.rn);
        break;
      default:
        return Undefined();
    }
    result = SetLane(result, size, i, r);
  }
  if (saturated) {
    cpu_.emulated_fpsr |= CPUState::kFpsrQcBit;
  }
  SetSimdResult(args, result);
}

// Long, wide, narrow, pairwise-long and across-lanes ops.
void Interpreter::SimdWidthChangingOp(const SimdArgs& args) {
  const unsigned size = args.size;  // see VecOp for which side this describes
  const unsigned esize = EsizeBits(size);
  const U128 n = cpu_.v[args.rn];
  const U128 m = cpu_.v[args.rm];
  const U128 d = cpu_.v[args.rd];
  const unsigned part = args.q ? 1 : 0;  // "2" variants use the upper half
  U128 result = 0;

  switch (args.op) {
    case VecOp::kSaddl:
    case VecOp::kUaddl:
    case VecOp::kSaddw:
    case VecOp::kUaddw:
    case VecOp::kSsubl:
    case VecOp::kUsubl:
    case VecOp::kSsubw:
    case VecOp::kUsubw:
    case VecOp::kSabal:
    case VecOp::kUabal:
    case VecOp::kSabdl:
    case VecOp::kUabdl:
    case VecOp::kSmlal:
    case VecOp::kUmlal:
    case VecOp::kSmlsl:
    case VecOp::kUmlsl:
    case VecOp::kSmull:
    case VecOp::kUmull:
    case VecOp::kSshll:
    case VecOp::kUshll:
    case VecOp::kShll: {
      // Destination lanes are 2 * esize wide; narrow sources come from `part`.
      const unsigned elements = 64 / esize;
      const bool is_signed =
          args.op == VecOp::kSaddl || args.op == VecOp::kSaddw || args.op == VecOp::kSsubl ||
          args.op == VecOp::kSsubw || args.op == VecOp::kSabal || args.op == VecOp::kSabdl ||
          args.op == VecOp::kSmlal || args.op == VecOp::kSmlsl || args.op == VecOp::kSmull ||
          args.op == VecOp::kSshll;
      auto narrow = [&](U128 v, unsigned i) -> int64_t {
        uint64_t lane = GetLane(v, size, i + part * elements);
        return is_signed ? Signed(lane, size) : static_cast<int64_t>(lane);
      };
      auto wide = [&](U128 v, unsigned i) -> int64_t {
        uint64_t lane = GetLane(v, size + 1, i);
        return is_signed ? Signed(lane, size + 1) : static_cast<int64_t>(lane);
      };
      for (unsigned i = 0; i < elements; i++) {
        int64_t r;
        switch (args.op) {
          case VecOp::kSaddl:
          case VecOp::kUaddl:
            r = narrow(n, i) + narrow(m, i);
            break;
          case VecOp::kSaddw:
          case VecOp::kUaddw:
            r = wide(n, i) + narrow(m, i);
            break;
          case VecOp::kSsubl:
          case VecOp::kUsubl:
            r = narrow(n, i) - narrow(m, i);
            break;
          case VecOp::kSsubw:
          case VecOp::kUsubw:
            r = wide(n, i) - narrow(m, i);
            break;
          case VecOp::kSabdl:
          case VecOp::kUabdl: {
            int64_t diff = narrow(n, i) - narrow(m, i);
            r = diff < 0 ? -diff : diff;
            break;
          }
          case VecOp::kSabal:
          case VecOp::kUabal: {
            int64_t diff = narrow(n, i) - narrow(m, i);
            r = static_cast<int64_t>(GetLane(d, size + 1, i)) + (diff < 0 ? -diff : diff);
            break;
          }
          case VecOp::kSmull:
          case VecOp::kUmull:
            r = static_cast<int64_t>(static_cast<uint64_t>(narrow(n, i)) *
                                     static_cast<uint64_t>(narrow(m, i)));
            break;
          case VecOp::kSmlal:
          case VecOp::kUmlal:
            r = static_cast<int64_t>(GetLane(d, size + 1, i) +
                                     static_cast<uint64_t>(narrow(n, i)) *
                                         static_cast<uint64_t>(narrow(m, i)));
            break;
          case VecOp::kSmlsl:
          case VecOp::kUmlsl:
            r = static_cast<int64_t>(GetLane(d, size + 1, i) -
                                     static_cast<uint64_t>(narrow(n, i)) *
                                         static_cast<uint64_t>(narrow(m, i)));
            break;
          case VecOp::kShll:  // shift left by the element size
            r = static_cast<int64_t>(static_cast<uint64_t>(narrow(n, i)) << esize);
            break;
          default:  // kSshll, kUshll
            r = static_cast<int64_t>(static_cast<uint64_t>(narrow(n, i)) << args.imm);
            break;
        }
        result = SetLane(result, size + 1, i, static_cast<uint64_t>(r));
      }
      cpu_.v[args.rd] = result;
      return;
    }

    case VecOp::kXtn:
    case VecOp::kShrn:
    case VecOp::kRshrn:
    case VecOp::kAddhn:
    case VecOp::kRaddhn:
    case VecOp::kSubhn:
    case VecOp::kRsubhn: {
      // size is the narrow (destination) lane size; sources are 2 * esize.
      const unsigned elements = 64 / esize;
      uint64_t narrow_result = 0;
      for (unsigned i = 0; i < elements; i++) {
        unsigned __int128 a = GetLane(n, size + 1, i);
        unsigned __int128 b = GetLane(m, size + 1, i);
        unsigned __int128 wide_mask = LaneMask(size + 1);
        unsigned __int128 r;
        switch (args.op) {
          case VecOp::kXtn:
            r = a;
            break;
          case VecOp::kShrn:
            r = a >> args.imm;
            break;
          case VecOp::kRshrn:
            r = (a + (static_cast<unsigned __int128>(1) << (args.imm - 1))) >> args.imm;
            break;
          case VecOp::kAddhn:
            r = ((a + b) & wide_mask) >> esize;
            break;
          case VecOp::kRaddhn:
            r = ((a + b + (static_cast<unsigned __int128>(1) << (esize - 1))) & wide_mask) >> esize;
            break;
          case VecOp::kSubhn:
            r = ((a - b) & wide_mask) >> esize;
            break;
          default:  // kRsubhn
            r = ((a - b + (static_cast<unsigned __int128>(1) << (esize - 1))) & wide_mask) >> esize;
            break;
        }
        narrow_result |= (static_cast<uint64_t>(r) & LaneMask(size)) << (i * esize);
      }
      // The "2" forms write the upper half and keep the lower one.
      cpu_.v[args.rd] = part ? (static_cast<U128>(narrow_result) << 64) | static_cast<uint64_t>(d)
                             : static_cast<U128>(narrow_result);
      return;
    }

    case VecOp::kSaddlp:
    case VecOp::kUaddlp:
    case VecOp::kSadalp:
    case VecOp::kUadalp: {
      const bool is_signed = args.op == VecOp::kSaddlp || args.op == VecOp::kSadalp;
      const bool accumulate = args.op == VecOp::kSadalp || args.op == VecOp::kUadalp;
      const unsigned elements = (args.q ? 128 : 64) / (2 * esize);
      for (unsigned i = 0; i < elements; i++) {
        uint64_t a = GetLane(n, size, 2 * i), b = GetLane(n, size, 2 * i + 1);
        int64_t sum = is_signed ? Signed(a, size) + Signed(b, size)
                                : static_cast<int64_t>(a) + static_cast<int64_t>(b);
        uint64_t r = static_cast<uint64_t>(sum) + (accumulate ? GetLane(d, size + 1, i) : 0);
        result = SetLane(result, size + 1, i, r);
      }
      cpu_.v[args.rd] = args.q ? result : static_cast<uint64_t>(result);
      return;
    }

    default: {  // across lanes
      const unsigned elements = (args.q ? 128 : 64) / esize;
      const bool is_signed = args.op == VecOp::kSaddlv || args.op == VecOp::kSmaxv ||
                             args.op == VecOp::kSminv;
      auto lane = [&](unsigned i) -> int64_t {
        uint64_t x = GetLane(n, size, i);
        return is_signed ? Signed(x, size) : static_cast<int64_t>(x);
      };
      int64_t acc = lane(0);
      for (unsigned i = 1; i < elements; i++) {
        int64_t x = lane(i);
        switch (args.op) {
          case VecOp::kSmaxv:
          case VecOp::kUmaxv:
            acc = x > acc ? x : acc;
            break;
          case VecOp::kSminv:
          case VecOp::kUminv:
            acc = x < acc ? x : acc;
            break;
          default:  // kAddv, kSaddlv, kUaddlv (exact in 64 bits)
            acc += x;
            break;
        }
      }
      bool is_long = args.op == VecOp::kSaddlv || args.op == VecOp::kUaddlv;
      cpu_.v[args.rd] = static_cast<uint64_t>(acc) & LaneMask(is_long ? size + 1 : size);
      return;
    }
  }
}

void Interpreter::SimdOtherOp(const SimdArgs& args) {
  const unsigned size = args.size;
  const U128 n = cpu_.v[args.rn];
  const U128 m = cpu_.v[args.rm];
  const U128 d = cpu_.v[args.rd];
  const unsigned elements = (args.q ? 128 : 64) / EsizeBits(size);
  U128 result = 0;
  switch (args.op) {
    case VecOp::kInsGeneral:
      cpu_.v[args.rd] = SetLane(d, size, args.imm, GetReg(true, args.rn));
      return;
    case VecOp::kInsElement:
      cpu_.v[args.rd] = SetLane(d, size, args.imm, GetLane(n, size, args.imm2));
      return;
    case VecOp::kUmov:
      SetReg(args.q, args.rd, GetLane(n, size, args.imm));
      return;
    case VecOp::kSmov:
      SetReg(args.q, args.rd, SignExtend(GetLane(n, size, args.imm), EsizeBits(size)));
      return;
    case VecOp::kZip1:
    case VecOp::kZip2: {
      unsigned base = args.op == VecOp::kZip2 ? elements / 2 : 0;
      for (unsigned i = 0; i < elements / 2; i++) {
        result = SetLane(result, size, 2 * i, GetLane(n, size, base + i));
        result = SetLane(result, size, 2 * i + 1, GetLane(m, size, base + i));
      }
      break;
    }
    case VecOp::kUzp1:
    case VecOp::kUzp2: {
      unsigned odd = args.op == VecOp::kUzp2 ? 1 : 0;
      for (unsigned i = 0; i < elements; i++) {
        unsigned j = 2 * i + odd;  // index into m:n
        uint64_t x = j < elements ? GetLane(n, size, j) : GetLane(m, size, j - elements);
        result = SetLane(result, size, i, x);
      }
      break;
    }
    case VecOp::kTrn1:
    case VecOp::kTrn2: {
      unsigned odd = args.op == VecOp::kTrn2 ? 1 : 0;
      for (unsigned i = 0; i < elements / 2; i++) {
        result = SetLane(result, size, 2 * i, GetLane(n, size, 2 * i + odd));
        result = SetLane(result, size, 2 * i + 1, GetLane(m, size, 2 * i + odd));
      }
      break;
    }
    case VecOp::kExt: {
      unsigned bytes = args.q ? 16 : 8;
      for (unsigned i = 0; i < bytes; i++) {
        unsigned j = i + args.imm;  // byte index into m:n
        uint64_t x = j < bytes ? GetLane(n, 0, j) : GetLane(m, 0, j - bytes);
        result = SetLane(result, 0, i, x);
      }
      break;
    }
    case VecOp::kTbl:
    case VecOp::kTbx: {
      unsigned table_bytes = 16u * args.imm;
      for (unsigned i = 0; i < (args.q ? 16u : 8u); i++) {
        uint64_t index = GetLane(m, 0, i);
        uint64_t x;
        if (index < table_bytes) {
          x = GetLane(cpu_.v[(args.rn + index / 16) % 32], 0, index % 16);
        } else {
          x = args.op == VecOp::kTbx ? GetLane(d, 0, i) : 0;
        }
        result = SetLane(result, 0, i, x);
      }
      break;
    }
    case VecOp::kMovi:
      result = (static_cast<U128>(args.imm64) << 64) | args.imm64;
      break;
    case VecOp::kOrrImm:
      result = d | ((static_cast<U128>(args.imm64) << 64) | args.imm64);
      break;
    case VecOp::kBicImm:
      result = d & ~((static_cast<U128>(args.imm64) << 64) | args.imm64);
      break;
    // Scalar FP: bit operations only, no FPCR/FPSR interaction.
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
    case VecOp::kFabs:
      cpu_.v[args.rd] = n & (LaneMask(size) >> 1);
      return;
    case VecOp::kFneg:
      cpu_.v[args.rd] = (n ^ (uint64_t{1} << (EsizeBits(size) - 1))) & LaneMask(size);
      return;
    case VecOp::kFmovImm:
      cpu_.v[args.rd] = args.imm64;
      return;
    case VecOp::kFcsel:
      cpu_.v[args.rd] = (ConditionHolds(static_cast<Cond>(args.imm)) ? n : m) & LaneMask(size);
      return;
    default:
      return Undefined();
  }
  SetSimdResult(args, result);
}

void Interpreter::SimdStruct(const SimdStructArgs& args) {
  const uint64_t base = GetReg(true, args.rn);
  const unsigned ebytes = 1u << args.size_log2;
  // Loaded registers are committed only if no access faulted.
  U128 values[4] = {};
  unsigned nregs = 0;
  uint64_t offset = 0;
  if (args.single || args.replicate) {
    nregs = args.selem;
    for (unsigned s = 0; s < args.selem && !exception_raised_; s++, offset += ebytes) {
      unsigned t = (args.rt + s) % 32;
      if (!args.load) {
        StoreValue(base + offset, GetLane(cpu_.v[t], args.size_log2, args.index), ebytes);
      } else if (args.single) {
        values[s] = SetLane(cpu_.v[t], args.size_log2, args.index, LoadValue(base + offset, ebytes));
      } else {
        uint64_t x = LoadValue(base + offset, ebytes);
        unsigned elements = (args.q ? 16 : 8) / ebytes;
        for (unsigned e = 0; e < elements; e++) {
          values[s] = SetLane(values[s], args.size_log2, e, x);
        }
      }
    }
  } else {
    // ARM pseudocode order: for each register group r, each element e, each
    // structure member s. Loads replace the whole register (upper half zeroed for Q=0).
    nregs = unsigned{args.rpt} * args.selem;
    const unsigned elements = (args.q ? 16 : 8) / ebytes;
    for (unsigned r = 0; r < args.rpt; r++) {
      for (unsigned i = 0; i < args.selem; i++) {
        values[r + i] = args.load ? 0 : cpu_.v[(args.rt + r + i) % 32];
      }
      for (unsigned e = 0; e < elements && !exception_raised_; e++) {
        for (unsigned s = 0; s < args.selem && !exception_raised_; s++, offset += ebytes) {
          U128& v = values[r + s];
          if (args.load) {
            v = SetLane(v, args.size_log2, e, LoadValue(base + offset, ebytes));
          } else {
            StoreValue(base + offset, GetLane(v, args.size_log2, e), ebytes);
          }
        }
      }
    }
  }
  if (exception_raised_) {
    return;
  }
  if (args.load) {
    for (unsigned i = 0; i < nregs; i++) {
      cpu_.v[(args.rt + i) % 32] = values[i];
    }
  }
  if (args.post_index) {
    uint64_t increment = args.rm == kRegZR ? offset : GetReg(true, args.rm);
    SetReg(true, args.rn, base + increment);
  }
}

}  // namespace berberis::arm64
