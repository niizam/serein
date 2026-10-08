// A64 decoder: Data Processing -- Scalar Floating-Point and Advanced SIMD
// (op0 = x111 in DDI 0487 section C4.1, "C4.1.95").
//
// Clean-room, from the Arm Architecture Reference Manual; see docs/clean-room.md.
//
// Every implemented instruction becomes one SimdArgs with a VecOp, validated
// against the encoding's size/Q constraints, so the consumer only implements
// lane semantics. Coverage (M2): integer Advanced SIMD, copies, permutes,
// modified immediates, FMOV and the bitwise scalar FP operations. FP
// arithmetic, conversions, saturating narrows, crypto and FP16 are
// Undefined() until M4.

#ifndef BERBERIS_DECODER_ARM64_DECODER_SIMD_H_
#define BERBERIS_DECODER_ARM64_DECODER_SIMD_H_

#include <cstdint>

namespace berberis::arm64 {

enum class VecOp : uint8_t {
  // Three same (vector; scalar where the encoding allows it).
  kAnd, kBic, kOrr, kOrn, kEor, kBsl, kBit, kBif,
  kAdd, kSub, kMul, kMla, kMls,
  kCmeq, kCmtst, kCmgt, kCmhi, kCmge, kCmhs,
  kSshl, kUshl,
  kSmax, kUmax, kSmin, kUmin,
  kSmaxp, kUmaxp, kSminp, kUminp, kAddp,
  kSabd, kUabd, kSaba, kUaba,
  kShadd, kUhadd, kSrhadd, kUrhadd, kShsub, kUhsub,
  kSqadd, kUqadd, kSqsub, kUqsub,
  // Two-register miscellaneous.
  kRev64, kRev32, kRev16, kSaddlp, kUaddlp, kSadalp, kUadalp,
  kCls, kClz, kCnt, kNot, kRbit,
  kCmgt0, kCmge0, kCmeq0, kCmle0, kCmlt0, kAbs, kNeg,
  kXtn, kShll,
  // Shift by immediate (imm = shift amount).
  kSshr, kUshr, kSsra, kUsra, kSrshr, kUrshr, kSrsra, kUrsra,
  kShl, kSli, kSri, kShrn, kRshrn, kSshll, kUshll,
  // Three different (size = narrow element size; q selects the "2" upper half).
  kSaddl, kUaddl, kSaddw, kUaddw, kSsubl, kUsubl, kSsubw, kUsubw,
  kAddhn, kRaddhn, kSubhn, kRsubhn, kSabal, kUabal, kSabdl, kUabdl,
  kSmlal, kUmlal, kSmlsl, kUmlsl, kSmull, kUmull,
  // Across lanes (result is a scalar in Vd).
  kSaddlv, kUaddlv, kSmaxv, kUmaxv, kSminv, kUminv, kAddv,
  // Copy (imm = index; imm2 = source index for INS element). rn is an X/W
  // register for kDupGeneral/kInsGeneral; rd is one for kUmov/kSmov.
  kDupElement, kDupGeneral, kInsGeneral, kInsElement, kUmov, kSmov,
  // Permute, extract, table lookup (imm = byte position / table register count).
  kUzp1, kTrn1, kZip1, kUzp2, kTrn2, kZip2, kExt, kTbl, kTbx,
  // Modified immediate (imm64 = expanded 64-bit pattern, repeated in both halves when q).
  kMovi, kOrrImm, kBicImm,
  // Scalar FP (size = 2 for S, 3 for D).
  kFmovToGeneral,    // rd = W/X register; imm = 1: from V.D[1]
  kFmovFromGeneral,  // rn = W/X register; imm = 1: to V.D[1] (keeps the low half)
  kFmovReg, kFabs, kFneg,
  kFmovImm,  // imm64 = bit pattern
  kFcsel,    // imm = condition
};

struct SimdArgs {
  VecOp op;
  bool q;          // 128-bit vector; false: 64-bit, the upper half of Vd is zeroed
  bool scalar;     // scalar form: a single element, the rest of Vd is zeroed
  uint8_t size;    // element size log2 (0 = B ... 3 = D); see VecOp for long/narrow ops
  uint8_t rd, rn, rm;
  uint8_t imm, imm2;
  uint64_t imm64;
};

template <typename Consumer>
class SimdDecoder {
 public:
  SimdDecoder(Consumer* consumer, uint32_t insn) : consumer_(consumer), insn_(insn) {}

  void Decode() {
    // Scalar floating-point (bit 28 = 1, bit 30 = 0).
    if ((insn_ & 0x5f20fc00) == 0x1e200000) {
      return DecodeFpIntConversion();
    }
    if ((insn_ & 0x5f207c00) == 0x1e204000) {
      return DecodeFpDataProc1();
    }
    if ((insn_ & 0x5f201c00) == 0x1e201000) {
      return DecodeFpImm();
    }
    if ((insn_ & 0x5f200c00) == 0x1e200c00) {
      return DecodeFpCondSelect();
    }
    // Advanced SIMD scalar (bits 31:30 = 01, bit 28 = 1).
    if ((insn_ & 0xffe0fc00) == 0x5e000400) {
      return DecodeScalarCopy();
    }
    if ((insn_ & 0xdf200400) == 0x5e200400) {
      return DecodeThreeSame(true);
    }
    if ((insn_ & 0xdf3e0c00) == 0x5e200800) {
      return DecodeTwoRegMisc(true);
    }
    if ((insn_ & 0xdf3e0c00) == 0x5e300800) {
      return DecodeScalarPairwise();
    }
    if ((insn_ & 0xdf800400) == 0x5f000400 && Bits(22, 19) != 0) {
      return DecodeShiftImm(true);
    }
    // Advanced SIMD vector (bit 31 = 0, bit 28 = 0).
    if ((insn_ & 0x9ff80400) == 0x0f000400) {
      return DecodeModifiedImm();
    }
    if ((insn_ & 0x9f800400) == 0x0f000400) {
      return DecodeShiftImm(false);
    }
    if ((insn_ & 0x9fe08400) == 0x0e000400) {
      return DecodeCopy();
    }
    if ((insn_ & 0xbfe08c00) == 0x0e000000) {
      return DecodeTable();
    }
    if ((insn_ & 0xbf208c00) == 0x0e000800) {
      return DecodePermute();
    }
    if ((insn_ & 0xbfe08400) == 0x2e000000) {
      return DecodeExtract();
    }
    if ((insn_ & 0x9f200400) == 0x0e200400) {
      return DecodeThreeSame(false);
    }
    if ((insn_ & 0x9f200c00) == 0x0e200000) {
      return DecodeThreeDifferent();
    }
    if ((insn_ & 0x9f3e0c00) == 0x0e200800) {
      return DecodeTwoRegMisc(false);
    }
    if ((insn_ & 0x9f3e0c00) == 0x0e300800) {
      return DecodeAcrossLanes();
    }
    // Crypto, FP arithmetic/conversions/compares, vector FP, FP16, dot product, ...
    return consumer_->Undefined();
  }

  // AdvSIMDExpandImm() from the Arm ARM. Returns false for reserved encodings.
  static bool AdvSimdExpandImm(bool op, uint32_t cmode, uint32_t imm8, uint64_t* result) {
    uint64_t i = imm8;
    uint64_t imm;
    switch (cmode >> 1) {
      case 0b000:
        imm = Replicate32(i);
        break;
      case 0b001:
        imm = Replicate32(i << 8);
        break;
      case 0b010:
        imm = Replicate32(i << 16);
        break;
      case 0b011:
        imm = Replicate32(i << 24);
        break;
      case 0b100:
        imm = Replicate16(i);
        break;
      case 0b101:
        imm = Replicate16(i << 8);
        break;
      case 0b110:
        imm = (cmode & 1) ? Replicate32((i << 16) | 0xffff) : Replicate32((i << 8) | 0xff);
        break;
      default:  // 0b111
        if (!(cmode & 1) && !op) {
          imm = i * 0x0101010101010101ULL;
        } else if (!(cmode & 1) && op) {
          imm = 0;
          for (int b = 0; b < 8; b++) {
            if ((imm8 >> b) & 1) {
              imm |= uint64_t{0xff} << (8 * b);
            }
          }
        } else if (!op) {  // FMOV (vector, single precision)
          imm = Replicate32(VfpExpandImm32(imm8));
        } else {  // FMOV (vector, double precision)
          imm = VfpExpandImm64(imm8);
        }
        break;
    }
    *result = imm;
    return true;
  }

  // VFPExpandImm() for single and double precision.
  static uint32_t VfpExpandImm32(uint32_t imm8) {
    uint32_t a = (imm8 >> 7) & 1, b = (imm8 >> 6) & 1;
    uint32_t exp = ((b ^ 1) << 7) | (b ? 0x7c : 0) | ((imm8 >> 4) & 3);
    return (a << 31) | (exp << 23) | ((imm8 & 0xf) << 19);
  }
  static uint64_t VfpExpandImm64(uint32_t imm8) {
    uint64_t a = (imm8 >> 7) & 1, b = (imm8 >> 6) & 1;
    uint64_t exp = ((b ^ 1) << 10) | (b ? 0x3fc : 0) | ((imm8 >> 4) & 3);
    return (a << 63) | (exp << 52) | (uint64_t{imm8 & 0xf} << 48);
  }

 private:
  uint32_t Bits(unsigned hi, unsigned lo) const {
    return (insn_ >> lo) & ((uint32_t{2} << (hi - lo)) - 1);
  }
  bool Bit(unsigned n) const { return (insn_ >> n) & 1; }
  uint8_t Reg(unsigned lo) const { return static_cast<uint8_t>(Bits(lo + 4, lo)); }

  static uint64_t Replicate32(uint64_t x) { return (x & 0xffffffff) * 0x0000000100000001ULL; }
  static uint64_t Replicate16(uint64_t x) { return (x & 0xffff) * 0x0001000100010001ULL; }

  void Emit(VecOp op, bool scalar, uint32_t size, uint8_t imm = 0, uint8_t imm2 = 0,
            uint64_t imm64 = 0) {
    consumer_->Simd(SimdArgs{
        .op = op,
        .q = Bit(30),
        .scalar = scalar,
        .size = static_cast<uint8_t>(size),
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .imm = imm,
        .imm2 = imm2,
        .imm64 = imm64,
    });
  }

  // ---- Advanced SIMD three same: Q [30], U [29], size [23:22], opcode [15:11] ----

  void DecodeThreeSame(bool scalar) {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(15, 11);
    bool q = Bit(30);
    if (opcode == 0b00011) {  // logical: size selects the operation; vector only
      if (scalar) {
        return consumer_->Undefined();
      }
      static constexpr VecOp kLogical[2][4] = {
          {VecOp::kAnd, VecOp::kBic, VecOp::kOrr, VecOp::kOrn},
          {VecOp::kEor, VecOp::kBsl, VecOp::kBit, VecOp::kBif}};
      return Emit(kLogical[u][size], false, 0);
    }
    VecOp op;
    // Restrictions: kAny = all sizes (D needs Q in vector form; scalar allowed);
    // kNoD = B/H/S only, no scalar form; kOnlyD = scalar only with D.
    enum { kAny, kNoD, kScalarD } rule;
    switch (opcode) {
      case 0b00000:
        op = u ? VecOp::kUhadd : VecOp::kShadd, rule = kNoD;
        break;
      case 0b00001:
        op = u ? VecOp::kUqadd : VecOp::kSqadd, rule = kAny;
        break;
      case 0b00010:
        op = u ? VecOp::kUrhadd : VecOp::kSrhadd, rule = kNoD;
        break;
      case 0b00100:
        op = u ? VecOp::kUhsub : VecOp::kShsub, rule = kNoD;
        break;
      case 0b00101:
        op = u ? VecOp::kUqsub : VecOp::kSqsub, rule = kAny;
        break;
      case 0b00110:
        op = u ? VecOp::kCmhi : VecOp::kCmgt, rule = kScalarD;
        break;
      case 0b00111:
        op = u ? VecOp::kCmhs : VecOp::kCmge, rule = kScalarD;
        break;
      case 0b01000:
        op = u ? VecOp::kUshl : VecOp::kSshl, rule = kScalarD;
        break;
      case 0b01100:
        op = u ? VecOp::kUmax : VecOp::kSmax, rule = kNoD;
        break;
      case 0b01101:
        op = u ? VecOp::kUmin : VecOp::kSmin, rule = kNoD;
        break;
      case 0b01110:
        op = u ? VecOp::kUabd : VecOp::kSabd, rule = kNoD;
        break;
      case 0b01111:
        op = u ? VecOp::kUaba : VecOp::kSaba, rule = kNoD;
        break;
      case 0b10000:
        op = u ? VecOp::kSub : VecOp::kAdd, rule = kScalarD;
        break;
      case 0b10001:
        op = u ? VecOp::kCmeq : VecOp::kCmtst, rule = kScalarD;
        break;
      case 0b10010:
        op = u ? VecOp::kMls : VecOp::kMla, rule = kNoD;
        break;
      case 0b10011:
        if (u) {  // PMUL (M4)
          return consumer_->Undefined();
        }
        op = VecOp::kMul, rule = kNoD;
        break;
      case 0b10100:
        op = u ? VecOp::kUmaxp : VecOp::kSmaxp, rule = kNoD;
        break;
      case 0b10101:
        op = u ? VecOp::kUminp : VecOp::kSminp, rule = kNoD;
        break;
      case 0b10111:
        if (u) {
          return consumer_->Undefined();
        }
        op = VecOp::kAddp, rule = kAny;
        if (scalar) {
          return consumer_->Undefined();  // scalar ADDP is the pairwise class
        }
        break;
      default:  // saturating/rounding shifts, SQDMULH, FP (size 1x with opcode 11xxx), ...
        return consumer_->Undefined();
    }
    if (rule == kNoD && (scalar || size == 3)) {
      return consumer_->Undefined();
    }
    if (scalar && rule == kScalarD && size != 3) {
      return consumer_->Undefined();
    }
    if (!scalar && size == 3 && !q) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, size);
  }

  // ---- Advanced SIMD two-register miscellaneous: U [29], size [23:22], opcode [16:12] ----

  void DecodeTwoRegMisc(bool scalar) {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(16, 12);
    bool q = Bit(30);
    VecOp op;
    bool scalar_ok = false;
    switch (opcode) {
      case 0b00000:
        op = u ? VecOp::kRev32 : VecOp::kRev64;
        if (size + (u ? 1u : 0u) >= 3) {
          return consumer_->Undefined();
        }
        break;
      case 0b00001:
        if (u || size != 0) {
          return consumer_->Undefined();
        }
        op = VecOp::kRev16;
        break;
      case 0b00010:
        op = u ? VecOp::kUaddlp : VecOp::kSaddlp;
        if (size == 3) {
          return consumer_->Undefined();
        }
        break;
      case 0b00100:
        op = u ? VecOp::kClz : VecOp::kCls;
        if (size == 3) {
          return consumer_->Undefined();
        }
        break;
      case 0b00101:
        if (!u && size == 0) {
          op = VecOp::kCnt;
        } else if (u && size == 0) {
          op = VecOp::kNot;
        } else if (u && size == 1) {
          op = VecOp::kRbit;
          size = 0;
        } else {
          return consumer_->Undefined();
        }
        break;
      case 0b00110:
        op = u ? VecOp::kUadalp : VecOp::kSadalp;
        if (size == 3) {
          return consumer_->Undefined();
        }
        break;
      case 0b01000:
        op = u ? VecOp::kCmge0 : VecOp::kCmgt0, scalar_ok = true;
        break;
      case 0b01001:
        op = u ? VecOp::kCmle0 : VecOp::kCmeq0, scalar_ok = true;
        break;
      case 0b01010:
        if (u) {
          return consumer_->Undefined();
        }
        op = VecOp::kCmlt0, scalar_ok = true;
        break;
      case 0b01011:
        op = u ? VecOp::kNeg : VecOp::kAbs, scalar_ok = true;
        break;
      case 0b10010:
        if (u) {  // SQXTUN (M4)
          return consumer_->Undefined();
        }
        op = VecOp::kXtn;
        if (size == 3) {
          return consumer_->Undefined();
        }
        break;
      case 0b10011:
        if (!u || size == 3) {
          return consumer_->Undefined();
        }
        op = VecOp::kShll;
        break;
      default:  // saturating ops, FP conversions and compares (M4)
        return consumer_->Undefined();
    }
    if (scalar) {
      if (!scalar_ok || size != 3) {
        return consumer_->Undefined();
      }
    } else if (scalar_ok && size == 3 && !q) {
      return consumer_->Undefined();
    }
    if (op == VecOp::kXtn || op == VecOp::kShll) {
      return Emit(op, false, size);  // q selects the upper half; any size but D
    }
    Emit(op, scalar, size);
  }

  // ---- Advanced SIMD scalar pairwise: ADDP Dd, Vn.2D ----

  void DecodeScalarPairwise() {
    if (Bit(29) || Bits(16, 12) != 0b11011 || Bits(23, 22) != 3) {
      return consumer_->Undefined();  // FP pairwise (M4)
    }
    consumer_->Simd(SimdArgs{.op = VecOp::kAddp,
                             .q = true,
                             .scalar = true,
                             .size = 3,
                             .rd = Reg(0),
                             .rn = Reg(5),
                             .rm = Reg(5),
                             .imm = 0,
                             .imm2 = 0,
                             .imm64 = 0});
  }

  // ---- Advanced SIMD shift by immediate: immh [22:19], immb [18:16], opcode [15:11] ----

  void DecodeShiftImm(bool scalar) {
    bool u = Bit(29);
    bool q = Bit(30);
    uint32_t immh = Bits(22, 19);
    uint32_t immhb = Bits(22, 16);
    uint32_t opcode = Bits(15, 11);
    uint32_t size = 31 - __builtin_clz(immh);  // HighestSetBit(immh): 0 = B ... 3 = D
    uint32_t esize = 8u << size;
    auto right = static_cast<uint8_t>(2 * esize - immhb);
    auto left = static_cast<uint8_t>(immhb - esize);
    VecOp op;
    uint8_t amount = right;
    bool narrow_or_long = false;
    switch (opcode) {
      case 0b00000:
        op = u ? VecOp::kUshr : VecOp::kSshr;
        break;
      case 0b00010:
        op = u ? VecOp::kUsra : VecOp::kSsra;
        break;
      case 0b00100:
        op = u ? VecOp::kUrshr : VecOp::kSrshr;
        break;
      case 0b00110:
        op = u ? VecOp::kUrsra : VecOp::kSrsra;
        break;
      case 0b01000:
        if (!u) {
          return consumer_->Undefined();
        }
        op = VecOp::kSri;
        break;
      case 0b01010:
        op = u ? VecOp::kSli : VecOp::kShl;
        amount = left;
        break;
      case 0b10000:
      case 0b10001:
        if (u) {  // SQSHRUN, SQRSHRUN (M4)
          return consumer_->Undefined();
        }
        op = opcode == 0b10000 ? VecOp::kShrn : VecOp::kRshrn;
        narrow_or_long = true;
        break;
      case 0b10100:
        op = u ? VecOp::kUshll : VecOp::kSshll;
        amount = left;
        narrow_or_long = true;
        break;
      default:  // saturating shifts, fixed-point conversions (M4)
        return consumer_->Undefined();
    }
    if (narrow_or_long) {
      // Narrowing shifts take the *destination* element size from immh; long
      // shifts the source size. Both are B/H/S only and have no scalar form here.
      if (scalar || size == 3) {
        return consumer_->Undefined();
      }
      return Emit(op, false, size, amount);
    }
    if (scalar ? size != 3 : (size == 3 && !q)) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, size, amount);
  }

  // ---- Advanced SIMD three different: U [29], size [23:22], opcode [15:12] ----

  void DecodeThreeDifferent() {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    VecOp op;
    switch (Bits(15, 12)) {
      case 0b0000:
        op = u ? VecOp::kUaddl : VecOp::kSaddl;
        break;
      case 0b0001:
        op = u ? VecOp::kUaddw : VecOp::kSaddw;
        break;
      case 0b0010:
        op = u ? VecOp::kUsubl : VecOp::kSsubl;
        break;
      case 0b0011:
        op = u ? VecOp::kUsubw : VecOp::kSsubw;
        break;
      case 0b0100:
        op = u ? VecOp::kRaddhn : VecOp::kAddhn;
        break;
      case 0b0101:
        op = u ? VecOp::kUabal : VecOp::kSabal;
        break;
      case 0b0110:
        op = u ? VecOp::kRsubhn : VecOp::kSubhn;
        break;
      case 0b0111:
        op = u ? VecOp::kUabdl : VecOp::kSabdl;
        break;
      case 0b1000:
        op = u ? VecOp::kUmlal : VecOp::kSmlal;
        break;
      case 0b1010:
        op = u ? VecOp::kUmlsl : VecOp::kSmlsl;
        break;
      case 0b1100:
        op = u ? VecOp::kUmull : VecOp::kSmull;
        break;
      default:  // SQDML*, PMULL (M4)
        return consumer_->Undefined();
    }
    if (size == 3) {
      return consumer_->Undefined();
    }
    Emit(op, false, size);
  }

  // ---- Advanced SIMD across lanes: U [29], size [23:22], opcode [16:12] ----

  void DecodeAcrossLanes() {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    VecOp op;
    switch (Bits(16, 12)) {
      case 0b00011:
        op = u ? VecOp::kUaddlv : VecOp::kSaddlv;
        break;
      case 0b01010:
        op = u ? VecOp::kUmaxv : VecOp::kSmaxv;
        break;
      case 0b11010:
        op = u ? VecOp::kUminv : VecOp::kSminv;
        break;
      case 0b11011:
        if (u) {
          return consumer_->Undefined();
        }
        op = VecOp::kAddv;
        break;
      default:  // FP max/min (M4)
        return consumer_->Undefined();
    }
    if (size == 3 || (size == 2 && !Bit(30))) {
      return consumer_->Undefined();
    }
    Emit(op, false, size);
  }

  // ---- Advanced SIMD copy: op [29], imm5 [20:16], imm4 [14:11] ----

  // Element size and index from imm5; returns false if imm5<3:0> == 0.
  bool CopySizeIndex(uint32_t imm5, uint32_t* size, uint32_t* index) const {
    if ((imm5 & 0xf) == 0) {
      return false;
    }
    *size = __builtin_ctz(imm5);
    *index = imm5 >> (*size + 1);
    return true;
  }

  void DecodeCopy() {
    bool q = Bit(30);
    uint32_t imm5 = Bits(20, 16);
    uint32_t imm4 = Bits(14, 11);
    uint32_t size, index;
    if (!CopySizeIndex(imm5, &size, &index)) {
      return consumer_->Undefined();
    }
    auto idx = static_cast<uint8_t>(index);
    if (Bit(29)) {  // INS (element): Q must be 1
      if (!q) {
        return consumer_->Undefined();
      }
      return Emit(VecOp::kInsElement, false, size, idx, static_cast<uint8_t>(imm4 >> size));
    }
    switch (imm4) {
      case 0b0000:  // DUP (element)
        if (size == 3 && !q) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kDupElement, false, size, idx);
      case 0b0001:  // DUP (general)
        if (size == 3 && !q) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kDupGeneral, false, size);
      case 0b0011:  // INS (general)
        if (!q) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kInsGeneral, false, size, idx);
      case 0b0101:  // SMOV: Q=0 -> W (B, H); Q=1 -> X (B, H, S)
        if (size == 3 || (size == 2 && !q)) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kSmov, false, size, idx);
      case 0b0111:  // UMOV: Q=0 -> W (B, H, S); Q=1 -> X (D)
        if (q ? size != 3 : size == 3) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kUmov, false, size, idx);
      default:
        return consumer_->Undefined();
    }
  }

  // DUP (element), scalar form: MOV Vd<size>, Vn.T[index].
  void DecodeScalarCopy() {
    uint32_t size, index;
    if (!CopySizeIndex(Bits(20, 16), &size, &index)) {
      return consumer_->Undefined();
    }
    Emit(VecOp::kDupElement, true, size, static_cast<uint8_t>(index));
  }

  // ---- Permute, extract, table lookup ----

  void DecodePermute() {
    uint32_t size = Bits(23, 22);
    if (size == 3 && !Bit(30)) {
      return consumer_->Undefined();
    }
    static constexpr VecOp kOps[8] = {VecOp::kUzp1, VecOp::kUzp1, VecOp::kTrn1, VecOp::kZip1,
                                      VecOp::kUzp1, VecOp::kUzp2, VecOp::kTrn2, VecOp::kZip2};
    uint32_t opcode = Bits(14, 12);
    if (opcode == 0 || opcode == 4) {
      return consumer_->Undefined();
    }
    Emit(kOps[opcode], false, size);
  }

  void DecodeExtract() {
    uint32_t imm4 = Bits(14, 11);
    if (!Bit(30) && (imm4 & 8)) {
      return consumer_->Undefined();
    }
    Emit(VecOp::kExt, false, 0, static_cast<uint8_t>(imm4));
  }

  void DecodeTable() {
    Emit(Bit(12) ? VecOp::kTbx : VecOp::kTbl, false, 0, static_cast<uint8_t>(Bits(14, 13) + 1));
  }

  // ---- Advanced SIMD modified immediate: op [29], cmode [15:12], o2 [11] ----

  void DecodeModifiedImm() {
    bool op = Bit(29);
    bool q = Bit(30);
    uint32_t cmode = Bits(15, 12);
    uint32_t imm8 = (Bits(18, 16) << 5) | Bits(9, 5);
    if (Bit(11)) {  // o2: FMOV (vector, half precision) (FEAT_FP16)
      return consumer_->Undefined();
    }
    if (op && cmode == 0b1111 && !q) {
      return consumer_->Undefined();
    }
    uint64_t imm;
    AdvSimdExpandImm(op, cmode, imm8, &imm);
    VecOp vop;
    bool is_orr_bic = (cmode & 1) && (cmode < 0b1100);  // 0xx1 and 10x1
    if (is_orr_bic) {
      vop = op ? VecOp::kBicImm : VecOp::kOrrImm;
    } else {
      vop = VecOp::kMovi;
      // MVNI: op = 1 except the 64-bit MOVI (cmode 1110) and FMOV (1111) forms.
      if (op && cmode < 0b1110) {
        imm = ~imm;
      }
    }
    consumer_->Simd(SimdArgs{.op = vop,
                             .q = q,
                             .scalar = false,
                             .size = 3,
                             .rd = Reg(0),
                             .rn = 0,
                             .rm = 0,
                             .imm = 0,
                             .imm2 = 0,
                             .imm64 = imm});
  }

  // ---- Scalar floating-point: type [23:22] (00 = S, 01 = D, 11 = H) ----

  void EmitFp(VecOp op, uint32_t size, uint8_t imm = 0, uint64_t imm64 = 0) {
    consumer_->Simd(SimdArgs{.op = op,
                             .q = false,
                             .scalar = true,
                             .size = static_cast<uint8_t>(size),
                             .rd = Reg(0),
                             .rn = Reg(5),
                             .rm = Reg(16),
                             .imm = imm,
                             .imm2 = 0,
                             .imm64 = imm64});
  }

  // sf [31], S [29], type [23:22], rmode [20:19], opcode [18:16]. Only FMOV (general).
  void DecodeFpIntConversion() {
    bool sf = Bit(31);
    uint32_t type = Bits(23, 22);
    uint32_t rmode = Bits(20, 19);
    uint32_t opcode = Bits(18, 16);
    if (Bit(29) || (opcode != 0b110 && opcode != 0b111)) {
      return consumer_->Undefined();  // conversions (M4)
    }
    VecOp op = opcode == 0b111 ? VecOp::kFmovFromGeneral : VecOp::kFmovToGeneral;
    if (rmode == 0b00 && ((!sf && type == 0b00) || (sf && type == 0b01))) {
      return EmitFp(op, sf ? 3 : 2);
    }
    if (rmode == 0b01 && sf && type == 0b10) {  // FMOV Xd, Vn.D[1] / FMOV Vd.D[1], Xn
      return EmitFp(op, 3, 1);
    }
    return consumer_->Undefined();  // FP16 forms (M4)
  }

  // M [31], S [29], type [23:22], opcode [20:15].
  void DecodeFpDataProc1() {
    uint32_t type = Bits(23, 22);
    if (Bit(31) || Bit(29) || type > 1) {
      return consumer_->Undefined();
    }
    VecOp op;
    switch (Bits(20, 15)) {
      case 0b000000:
        op = VecOp::kFmovReg;
        break;
      case 0b000001:
        op = VecOp::kFabs;
        break;
      case 0b000010:
        op = VecOp::kFneg;
        break;
      default:  // FSQRT, FCVT, FRINT* (M4)
        return consumer_->Undefined();
    }
    EmitFp(op, type + 2);
  }

  // FMOV (scalar, immediate): type [23:22], imm8 [20:13], imm5 [9:5] = 0.
  void DecodeFpImm() {
    uint32_t type = Bits(23, 22);
    if (Bit(31) || Bit(29) || type > 1 || Bits(9, 5) != 0) {
      return consumer_->Undefined();
    }
    uint32_t imm8 = Bits(20, 13);
    uint64_t value = type ? VfpExpandImm64(imm8) : VfpExpandImm32(imm8);
    EmitFp(VecOp::kFmovImm, type + 2, 0, value);
  }

  // FCSEL: type [23:22], Rm [20:16], cond [15:12].
  void DecodeFpCondSelect() {
    uint32_t type = Bits(23, 22);
    if (Bit(31) || Bit(29) || type > 1) {
      return consumer_->Undefined();
    }
    EmitFp(VecOp::kFcsel, type + 2, static_cast<uint8_t>(Bits(15, 12)));
  }

  Consumer* consumer_;
  uint32_t insn_;
};

}  // namespace berberis::arm64

#endif  // BERBERIS_DECODER_ARM64_DECODER_SIMD_H_
