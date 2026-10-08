// A64 decoder: Data Processing -- Scalar Floating-Point and Advanced SIMD
// (op0 = x111 in DDI 0487 section C4.1, "C4.1.95").
//
// Clean-room, from the Arm Architecture Reference Manual; see docs/clean-room.md.
//
// Every implemented instruction becomes one SimdArgs with a VecOp, validated
// against the encoding's size/Q constraints, so the consumer only implements
// lane semantics. Coverage is the target profile (docs/arm64-port.md):
// ARMv8.0 Advanced SIMD and scalar FP, plus AES, PMULL, SHA1 and SHA2.
// Outside it, and so Undefined(): FP16 arithmetic, RDM (SQRDMLAH), dot
// product, FCMA, JSCVT, BF16, FHM, FRINT32/64, SHA512/SHA3/SM3/SM4.

#ifndef BERBERIS_DECODER_ARM64_DECODER_SIMD_H_
#define BERBERIS_DECODER_ARM64_DECODER_SIMD_H_

#include <cstdint>

namespace berberis::arm64 {

enum class VecOp : uint8_t {
  // Three same (vector; scalar where the encoding allows it).
  kAnd, kBic, kOrr, kOrn, kEor, kBsl, kBit, kBif,
  kAdd, kSub, kMul, kMla, kMls, kPmul,
  kCmeq, kCmtst, kCmgt, kCmhi, kCmge, kCmhs,
  kSshl, kUshl, kSqshl, kUqshl, kSrshl, kUrshl, kSqrshl, kUqrshl,
  kSmax, kUmax, kSmin, kUmin,
  kSmaxp, kUmaxp, kSminp, kUminp, kAddp,
  kSabd, kUabd, kSaba, kUaba,
  kShadd, kUhadd, kSrhadd, kUrhadd, kShsub, kUhsub,
  kSqadd, kUqadd, kSqsub, kUqsub,
  kSqdmulh, kSqrdmulh,  // also by element
  // Two-register miscellaneous.
  kRev64, kRev32, kRev16, kSaddlp, kUaddlp, kSadalp, kUadalp,
  kCls, kClz, kCnt, kNot, kRbit,
  kCmgt0, kCmge0, kCmeq0, kCmle0, kCmlt0, kAbs, kNeg,
  kSuqadd, kUsqadd, kSqabs, kSqneg,
  // Narrowing (size = narrow element size; q selects the "2" upper half;
  // scalar forms write one narrow element).
  kXtn, kSqxtn, kUqxtn, kSqxtun,
  kShll,
  // Shift by immediate (imm = shift amount).
  kSshr, kUshr, kSsra, kUsra, kSrshr, kUrshr, kSrsra, kUrsra,
  kShl, kSli, kSri, kSqshlu, kSqshlImm, kUqshlImm,
  kShrn, kRshrn, kSqshrn, kUqshrn, kSqrshrn, kUqrshrn, kSqshrun, kSqrshrun,  // narrowing
  kSshll, kUshll,
  // Three different (size = narrow element size; q selects the "2" upper half).
  // The multiplying ones also come by element.
  kSaddl, kUaddl, kSaddw, kUaddw, kSsubl, kUsubl, kSsubw, kUsubw,
  kAddhn, kRaddhn, kSubhn, kRsubhn, kSabal, kUabal, kSabdl, kUabdl,
  kSmlal, kUmlal, kSmlsl, kUmlsl, kSmull, kUmull,
  kSqdmlal, kSqdmlsl, kSqdmull, kPmull,
  // Across lanes (result is a scalar in Vd).
  kSaddlv, kUaddlv, kSmaxv, kUmaxv, kSminv, kUminv, kAddv,
  // Copy (imm = index; imm2 = source index for INS element). rn is an X/W
  // register for kDupGeneral/kInsGeneral; rd is one for kUmov/kSmov.
  kDupElement, kDupGeneral, kInsGeneral, kInsElement, kUmov, kSmov,
  // Permute, extract, table lookup (imm = byte position / table register count).
  kUzp1, kTrn1, kZip1, kUzp2, kTrn2, kZip2, kExt, kTbl, kTbx,
  // Modified immediate (imm64 = expanded 64-bit pattern, repeated in both halves when q).
  kMovi, kOrrImm, kBicImm,

  // ---- Floating point: size = 2 for S, 3 for D (vector and scalar) ----
  // Bit operations (no FPCR/FPSR interaction).
  kFmovToGeneral,    // rd = W/X register; imm = 1: from V.D[1]
  kFmovFromGeneral,  // rn = W/X register; imm = 1: to V.D[1] (keeps the low half)
  kFmovReg, kFabs, kFneg,
  kFmovImm,  // imm64 = bit pattern
  kFcsel,    // imm = condition
  // Arithmetic, vector or scalar; kFmla/kFmls/kFmul/kFmulx also by element.
  kFadd, kFsub, kFmul, kFdiv, kFmax, kFmin, kFmaxnm, kFminnm, kFnmul, kFmulx, kFabd,
  kFmla, kFmls,  // Vd += / -= Vn * Vm, fused
  kFrecps, kFrsqrts,
  kFcmeq, kFcmge, kFcmgt, kFacge, kFacgt,
  kFcmeq0, kFcmge0, kFcmgt0, kFcmle0, kFcmlt0,
  kFaddp, kFmaxp, kFminp, kFmaxnmp, kFminnmp,  // pairwise; scalar: the two lanes of Vn
  kFmaxv, kFminv, kFmaxnmv, kFminnmv,          // across lanes
  kFsqrt, kFrecpe, kFrsqrte, kFrecpx,
  kUrecpe, kUrsqrte,  // integer estimates on 32-bit lanes
  kFrint,       // imm = FpRounding, imm2 = 1: exact (FRINTX)
  kFcvtToInt,   // FCVT{N,P,M,Z,A}{S,U}: imm = FpRounding, imm2 = 1: unsigned, imm64 = fbits
  kIntToFp,     // SCVTF/UCVTF: imm2 = 1: unsigned, imm64 = fbits
  kFcvtn, kFcvtxn,  // size = narrow (destination) FP size: 1 = H, 2 = S
  kFcvtl,           // size = narrow (source) FP size
  // Scalar only.
  kFcvt,   // size = destination FP size (1 = H, 2 = S, 3 = D), imm = source FP size
  kFmadd, kFmsub, kFnmadd, kFnmsub,  // imm = Ra
  kFcmp,   // imm: bit 0 = signalling (FCMPE), bit 1 = compare with #0.0
  kFccmp,  // imm = condition, imm2 = nzcv, imm64 = 1: signalling (FCCMPE)
  kFcvtToGeneral,  // FCVT* to W/X (rd): imm = FpRounding, imm2 = kFpIntUnsigned | kFpInt64, imm64 = fbits
  kGeneralToFp,    // SCVTF/UCVTF from W/X (rn): imm2 = kFpIntUnsigned | kFpInt64, imm64 = fbits

  // ---- Cryptography (vector registers as 128-bit values) ----
  kAese, kAesd, kAesmc, kAesimc,
  kSha1c, kSha1p, kSha1m, kSha1su0, kSha256h, kSha256h2, kSha256su1,  // three registers
  kSha1h, kSha1su1, kSha256su0,                                       // two registers
};

// FPRounding values carried in SimdArgs::imm; kFpRoundFpcr means FPCR.RMode.
// The first five are numbered as in the interpreter's fp::Rounding.
enum FpRounding : uint8_t {
  kFpRoundTieEven = 0,
  kFpRoundPosInf = 1,
  kFpRoundNegInf = 2,
  kFpRoundZero = 3,
  kFpRoundTieAway = 4,
  kFpRoundFpcr = 7,
};

// SimdArgs::imm2 bits for kFcvtToGeneral / kGeneralToFp.
inline constexpr uint8_t kFpIntUnsigned = 1;
inline constexpr uint8_t kFpInt64 = 2;

struct SimdArgs {
  VecOp op;
  bool q;          // 128-bit vector; false: 64-bit, the upper half of Vd is zeroed
  bool scalar;     // scalar form: a single element, the rest of Vd is zeroed
  uint8_t size;    // element size log2 (0 = B ... 3 = D); see VecOp for long/narrow ops
  uint8_t rd, rn, rm;
  uint8_t imm, imm2;
  uint64_t imm64;
  bool indexed = false;  // by element: Vm's lane imm instead of lane i
};

template <typename Consumer>
class SimdDecoder {
 public:
  SimdDecoder(Consumer* consumer, uint32_t insn) : consumer_(consumer), insn_(insn) {}

  void Decode() {
    // Scalar floating-point (bit 28 = 1, bit 30 = 0).
    if ((insn_ & 0x5f000000) == 0x1f000000) {
      return DecodeFpDataProc3();
    }
    if ((insn_ & 0x5f200000) == 0x1e000000) {
      return DecodeFpFixedConversion();
    }
    if ((insn_ & 0x5f20fc00) == 0x1e200000) {
      return DecodeFpIntConversion();
    }
    if ((insn_ & 0x5f207c00) == 0x1e204000) {
      return DecodeFpDataProc1();
    }
    if ((insn_ & 0x5f203c00) == 0x1e202000) {
      return DecodeFpCompare();
    }
    if ((insn_ & 0x5f201c00) == 0x1e201000) {
      return DecodeFpImm();
    }
    if ((insn_ & 0x5f200c00) == 0x1e200400) {
      return DecodeFpCondCompare();
    }
    if ((insn_ & 0x5f200c00) == 0x1e200800) {
      return DecodeFpDataProc2();
    }
    if ((insn_ & 0x5f200c00) == 0x1e200c00) {
      return DecodeFpCondSelect();
    }
    // Cryptographic.
    if ((insn_ & 0xff3e0c00) == 0x4e280800) {
      return DecodeAes();
    }
    if ((insn_ & 0xffe08c00) == 0x5e000000) {
      return DecodeSha3Reg();
    }
    if ((insn_ & 0xff3e0c00) == 0x5e280800) {
      return DecodeSha2Reg();
    }
    // Advanced SIMD scalar (bits 31:30 = 01, bit 28 = 1).
    if ((insn_ & 0xffe0fc00) == 0x5e000400) {
      return DecodeScalarCopy();
    }
    if ((insn_ & 0xdf200400) == 0x5e200400) {
      return DecodeThreeSame(true);
    }
    if ((insn_ & 0xdf200c00) == 0x5e200000) {
      return DecodeThreeDifferent(true);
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
    if ((insn_ & 0xdf000400) == 0x5f000000) {
      return DecodeIndexed(true);
    }
    // Advanced SIMD vector (bit 31 = 0, bit 28 = 0).
    if ((insn_ & 0x9ff80400) == 0x0f000400) {
      return DecodeModifiedImm();
    }
    if ((insn_ & 0x9f800400) == 0x0f000400) {
      return DecodeShiftImm(false);
    }
    if ((insn_ & 0x9f000400) == 0x0f000000) {
      return DecodeIndexed(false);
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
      return DecodeThreeDifferent(false);
    }
    if ((insn_ & 0x9f3e0c00) == 0x0e200800) {
      return DecodeTwoRegMisc(false);
    }
    if ((insn_ & 0x9f3e0c00) == 0x0e300800) {
      return DecodeAcrossLanes();
    }
    // FP16, three same extra (RDM, dot product, FCMA), SHA512/SHA3/SM, ...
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
    if (opcode >= 0b11000) {
      return DecodeThreeSameFp(scalar, u, size, opcode);
    }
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
    // kNoD = B/H/S only, no scalar form; kScalarD = scalar only with D;
    // kHS = H/S only, scalar allowed.
    enum { kAny, kNoD, kScalarD, kHS } rule;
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
      case 0b01001:
        op = u ? VecOp::kUqshl : VecOp::kSqshl, rule = kAny;
        break;
      case 0b01010:
        op = u ? VecOp::kUrshl : VecOp::kSrshl, rule = kScalarD;
        break;
      case 0b01011:
        op = u ? VecOp::kUqrshl : VecOp::kSqrshl, rule = kAny;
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
        if (u && size != 0) {  // PMUL is bytes only
          return consumer_->Undefined();
        }
        op = u ? VecOp::kPmul : VecOp::kMul, rule = kNoD;
        break;
      case 0b10100:
        op = u ? VecOp::kUmaxp : VecOp::kSmaxp, rule = kNoD;
        break;
      case 0b10101:
        op = u ? VecOp::kUminp : VecOp::kSminp, rule = kNoD;
        break;
      case 0b10110:
        op = u ? VecOp::kSqrdmulh : VecOp::kSqdmulh, rule = kHS;
        break;
      default:  // 0b10111
        if (u || scalar) {  // scalar ADDP is the pairwise class
          return consumer_->Undefined();
        }
        op = VecOp::kAddp, rule = kAny;
        break;
    }
    if (rule == kNoD && (scalar || size == 3)) {
      return consumer_->Undefined();
    }
    if (rule == kHS && (size == 0 || size == 3)) {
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

  // FP three same: opcode 11xxx, size<1> ("a") is part of the opcode, size<0> = sz.
  void DecodeThreeSameFp(bool scalar, bool u, uint32_t size, uint32_t opcode) {
    bool a = size >> 1;
    uint32_t sz = size & 1;
    VecOp op;
    bool scalar_ok = false;
    switch ((uint32_t{u} << 4) | (uint32_t{a} << 3) | (opcode & 7)) {
      case 0b00000:
        op = VecOp::kFmaxnm;
        break;
      case 0b00001:
        op = VecOp::kFmla;
        break;
      case 0b00010:
        op = VecOp::kFadd;
        break;
      case 0b00011:
        op = VecOp::kFmulx, scalar_ok = true;
        break;
      case 0b00100:
        op = VecOp::kFcmeq, scalar_ok = true;
        break;
      case 0b00110:
        op = VecOp::kFmax;
        break;
      case 0b00111:
        op = VecOp::kFrecps, scalar_ok = true;
        break;
      case 0b01000:
        op = VecOp::kFminnm;
        break;
      case 0b01001:
        op = VecOp::kFmls;
        break;
      case 0b01010:
        op = VecOp::kFsub;
        break;
      case 0b01110:
        op = VecOp::kFmin;
        break;
      case 0b01111:
        op = VecOp::kFrsqrts, scalar_ok = true;
        break;
      case 0b10000:
        op = VecOp::kFmaxnmp;
        break;
      case 0b10010:
        op = VecOp::kFaddp;
        break;
      case 0b10011:
        op = VecOp::kFmul;
        break;
      case 0b10100:
        op = VecOp::kFcmge, scalar_ok = true;
        break;
      case 0b10101:
        op = VecOp::kFacge, scalar_ok = true;
        break;
      case 0b10110:
        op = VecOp::kFmaxp;
        break;
      case 0b10111:
        op = VecOp::kFdiv;
        break;
      case 0b11000:
        op = VecOp::kFminnmp;
        break;
      case 0b11010:
        op = VecOp::kFabd, scalar_ok = true;
        break;
      case 0b11100:
        op = VecOp::kFcmgt, scalar_ok = true;
        break;
      case 0b11101:
        op = VecOp::kFacgt, scalar_ok = true;
        break;
      case 0b11110:
        op = VecOp::kFminp;
        break;
      default:  // FMLAL/FMLSL (FEAT_FHM) and unallocated
        return consumer_->Undefined();
    }
    if (scalar ? !scalar_ok : (sz && !Bit(30))) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, 2 + sz);
  }

  // ---- Advanced SIMD two-register miscellaneous: U [29], size [23:22], opcode [16:12] ----

  void DecodeTwoRegMisc(bool scalar) {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(16, 12);
    bool q = Bit(30);
    if ((opcode >= 0b01100 && opcode <= 0b01111) || opcode >= 0b10110) {
      return DecodeTwoRegMiscFp(scalar, u, size, opcode);
    }
    VecOp op;
    // kVector: vector only; kScalarD: scalar with D only; kScalarAny: scalar, any size.
    enum { kVector, kScalarD, kScalarAny } rule = kVector;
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
      case 0b00011:
        op = u ? VecOp::kUsqadd : VecOp::kSuqadd, rule = kScalarAny;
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
      case 0b00111:
        op = u ? VecOp::kSqneg : VecOp::kSqabs, rule = kScalarAny;
        break;
      case 0b01000:
        op = u ? VecOp::kCmge0 : VecOp::kCmgt0, rule = kScalarD;
        break;
      case 0b01001:
        op = u ? VecOp::kCmle0 : VecOp::kCmeq0, rule = kScalarD;
        break;
      case 0b01010:
        if (u) {
          return consumer_->Undefined();
        }
        op = VecOp::kCmlt0, rule = kScalarD;
        break;
      case 0b01011:
        op = u ? VecOp::kNeg : VecOp::kAbs, rule = kScalarD;
        break;
      case 0b10010:
      case 0b10100:
        // XTN, SQXTUN (U = 1, opcode 10010); SQXTN, UQXTN (10100). Scalar: not XTN.
        if (opcode == 0b10010) {
          op = u ? VecOp::kSqxtun : VecOp::kXtn;
        } else {
          op = u ? VecOp::kUqxtn : VecOp::kSqxtn;
        }
        if (size == 3 || (scalar && op == VecOp::kXtn)) {
          return consumer_->Undefined();
        }
        return Emit(op, scalar, size);  // q selects the upper half
      case 0b10011:
        if (!u || size == 3 || scalar) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kShll, false, size);
      default:
        return consumer_->Undefined();
    }
    if (scalar) {
      if (rule == kVector || (rule == kScalarD && size != 3)) {
        return consumer_->Undefined();
      }
    } else if (rule != kVector && size == 3 && !q) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, size);
  }

  // FP two-register miscellaneous: size<1> ("a") is part of the opcode.
  void DecodeTwoRegMiscFp(bool scalar, bool u, uint32_t size, uint32_t opcode) {
    bool a = size >> 1;
    uint32_t sz = size & 1;
    bool q = Bit(30);
    VecOp op;
    uint8_t imm = 0, imm2 = 0;
    // kVector: vector only; kScalar: scalar only; kBoth.
    enum { kVector, kScalar, kBoth } rule = kBoth;
    switch (opcode) {
      case 0b10110:  // FCVTN (vector), FCVTXN; size = destination size
        if (a) {
          return consumer_->Undefined();  // BFCVTN (FEAT_BF16)
        }
        if (u) {
          if (!sz) {
            return consumer_->Undefined();
          }
          return Emit(VecOp::kFcvtxn, scalar, 2);
        }
        if (scalar) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kFcvtn, false, 1 + sz);
      case 0b10111:  // FCVTL; size = source size
        if (a || u || scalar) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kFcvtl, false, 1 + sz);
      case 0b11000:
      case 0b11001: {  // FRINT{N,A,P,-}, FRINT{M,X,Z,I}
        static constexpr uint8_t kModes[2][2][2] = {
            // [opcode<0>][a][u]
            {{kFpRoundTieEven, kFpRoundTieAway}, {kFpRoundPosInf, 0xff}},
            {{kFpRoundNegInf, kFpRoundFpcr}, {kFpRoundZero, kFpRoundFpcr}}};
        imm = kModes[opcode & 1][a][u];
        if (imm == 0xff) {
          return consumer_->Undefined();
        }
        imm2 = (opcode & 1) && !a && u;  // FRINTX
        op = VecOp::kFrint, rule = kVector;
        break;
      }
      case 0b11010:  // FCVTN[SU] (a = 0), FCVTP[SU] (a = 1)
        op = VecOp::kFcvtToInt, imm = a ? kFpRoundPosInf : kFpRoundTieEven, imm2 = u;
        break;
      case 0b11011:  // FCVTM[SU], FCVTZ[SU]
        op = VecOp::kFcvtToInt, imm = a ? kFpRoundZero : kFpRoundNegInf, imm2 = u;
        break;
      case 0b11100:
        if (!a) {  // FCVTA[SU]
          op = VecOp::kFcvtToInt, imm = kFpRoundTieAway, imm2 = u;
        } else {  // URECPE, URSQRTE: 32-bit lanes
          if (sz) {
            return consumer_->Undefined();
          }
          op = u ? VecOp::kUrsqrte : VecOp::kUrecpe, rule = kVector;
        }
        break;
      case 0b11101:
        if (!a) {
          op = VecOp::kIntToFp, imm2 = u;
        } else {
          op = u ? VecOp::kFrsqrte : VecOp::kFrecpe;
        }
        break;
      case 0b11111:
        if (!a) {
          return consumer_->Undefined();
        }
        if (u) {
          op = VecOp::kFsqrt, rule = kVector;
        } else {
          op = VecOp::kFrecpx, rule = kScalar;
        }
        break;
      case 0b01100:
      case 0b01101:
      case 0b01110:
      case 0b01111: {
        if (!a) {
          return consumer_->Undefined();
        }
        static constexpr VecOp kOps[4][2] = {{VecOp::kFcmgt0, VecOp::kFcmge0},
                                             {VecOp::kFcmeq0, VecOp::kFcmle0},
                                             {VecOp::kFcmlt0, VecOp::kFcmlt0},
                                             {VecOp::kFabs, VecOp::kFneg}};
        if (opcode == 0b01110 && u) {
          return consumer_->Undefined();
        }
        op = kOps[opcode - 0b01100][u];
        if (opcode == 0b01111) {
          rule = kVector;  // scalar FABS/FNEG are FP data-processing (1 source)
        }
        break;
      }
      default:  // FRINT32/64 (FEAT_FRINTTS), unallocated
        return consumer_->Undefined();
    }
    if (scalar ? rule == kVector : (rule == kScalar || (sz && !q))) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, 2 + sz, imm, imm2);
  }

  // ---- Advanced SIMD scalar pairwise: ADDP Dd, Vn.2D and the FP pairs ----

  void DecodeScalarPairwise() {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(16, 12);
    VecOp op;
    if (!u) {
      if (opcode != 0b11011 || size != 3) {
        return consumer_->Undefined();  // FP16 pairs (FEAT_FP16)
      }
      op = VecOp::kAddp;
    } else {
      bool a = size >> 1;
      switch (opcode) {
        case 0b01100:
          op = a ? VecOp::kFminnmp : VecOp::kFmaxnmp;
          break;
        case 0b01101:
          if (a) {
            return consumer_->Undefined();
          }
          op = VecOp::kFaddp;
          break;
        case 0b01111:
          op = a ? VecOp::kFminp : VecOp::kFmaxp;
          break;
        default:
          return consumer_->Undefined();
      }
      size = 2 + (size & 1);
    }
    consumer_->Simd(SimdArgs{.op = op,
                             .q = size == 3,
                             .scalar = true,
                             .size = static_cast<uint8_t>(size),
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
    // kScalarD: scalar only for D; kScalarAny: scalar any size; kNarrow:
    // narrowing (size = destination size); kLong: vector only (size = source).
    enum { kScalarD, kScalarAny, kNarrow, kLong } rule = kScalarD;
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
      case 0b01100:
        if (!u) {
          return consumer_->Undefined();
        }
        op = VecOp::kSqshlu, amount = left, rule = kScalarAny;
        break;
      case 0b01110:
        op = u ? VecOp::kUqshlImm : VecOp::kSqshlImm, amount = left, rule = kScalarAny;
        break;
      case 0b10000:
        op = u ? VecOp::kSqshrun : VecOp::kShrn, rule = kNarrow;
        break;
      case 0b10001:
        op = u ? VecOp::kSqrshrun : VecOp::kRshrn, rule = kNarrow;
        break;
      case 0b10010:
        op = u ? VecOp::kUqshrn : VecOp::kSqshrn, rule = kNarrow;
        break;
      case 0b10011:
        op = u ? VecOp::kUqrshrn : VecOp::kSqrshrn, rule = kNarrow;
        break;
      case 0b10100:
        op = u ? VecOp::kUshll : VecOp::kSshll, amount = left, rule = kLong;
        break;
      case 0b11100:  // SCVTF/UCVTF (fixed point): S or D lanes, fbits = right shift
      case 0b11111:  // FCVTZS/FCVTZU (fixed point)
        if (size < 2) {
          return consumer_->Undefined();  // H lanes: FEAT_FP16
        }
        if (!scalar && size == 3 && !q) {
          return consumer_->Undefined();
        }
        return opcode == 0b11100
                   ? Emit(VecOp::kIntToFp, scalar, size, 0, u, right)
                   : Emit(VecOp::kFcvtToInt, scalar, size, kFpRoundZero, u, right);
      default:
        return consumer_->Undefined();
    }
    switch (rule) {
      case kNarrow:
        // size from immh is the destination size; the scalar forms are only
        // the saturating ones.
        if (size == 3 || (scalar && (op == VecOp::kShrn || op == VecOp::kRshrn))) {
          return consumer_->Undefined();
        }
        return Emit(op, scalar, size, amount);
      case kLong:
        if (scalar || size == 3) {
          return consumer_->Undefined();
        }
        return Emit(op, false, size, amount);
      case kScalarD:
        if (scalar && size != 3) {
          return consumer_->Undefined();
        }
        break;
      case kScalarAny:
        break;
    }
    if (!scalar && size == 3 && !q) {
      return consumer_->Undefined();
    }
    Emit(op, scalar, size, amount);
  }

  // ---- Advanced SIMD three different: U [29], size [23:22], opcode [15:12] ----

  void DecodeThreeDifferent(bool scalar) {
    bool u = Bit(29);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(15, 12);
    VecOp op;
    switch (opcode) {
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
      case 0b1001:
      case 0b1011:
      case 0b1101:  // SQDMLAL, SQDMLSL, SQDMULL: H and S sources
        if (u || size == 0 || size == 3) {
          return consumer_->Undefined();
        }
        op = opcode == 0b1001 ? VecOp::kSqdmlal
                              : (opcode == 0b1011 ? VecOp::kSqdmlsl : VecOp::kSqdmull);
        return Emit(op, scalar, size);
      case 0b1110:  // PMULL: 8B -> 8H, or 1D -> 1Q (FEAT_PMULL)
        if (u || scalar || size == 1 || size == 2) {
          return consumer_->Undefined();
        }
        return Emit(VecOp::kPmull, false, size);
      default:
        return consumer_->Undefined();
    }
    if (scalar || size == 3) {
      return consumer_->Undefined();
    }
    Emit(op, false, size);
  }

  // ---- Advanced SIMD (scalar) x indexed element: size [23:22], L [21], M [20],
  //      Rm [19:16], opcode [15:12], H [11] ----

  void DecodeIndexed(bool scalar) {
    bool u = Bit(29);
    bool q = Bit(30);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(15, 12);
    uint32_t l = Bit(21), m = Bit(20), h = Bit(11);
    VecOp op;
    // kFp: FP lanes; kSame: integer, same-size lanes, vector only; kLong:
    // integer long (size = source size), vector only; kSatLong/kSatSame:
    // saturating doubling ops, scalar allowed.
    enum { kFp, kSame, kLong, kSatLong, kSatSame } kind;
    switch ((uint32_t{u} << 4) | opcode) {
      case 0b00001:
        op = VecOp::kFmla, kind = kFp;
        break;
      case 0b00101:
        op = VecOp::kFmls, kind = kFp;
        break;
      case 0b01001:
        op = VecOp::kFmul, kind = kFp;
        break;
      case 0b11001:
        op = VecOp::kFmulx, kind = kFp;
        break;
      case 0b00010:
        op = VecOp::kSmlal, kind = kLong;
        break;
      case 0b00011:
        op = VecOp::kSqdmlal, kind = kSatLong;
        break;
      case 0b00110:
        op = VecOp::kSmlsl, kind = kLong;
        break;
      case 0b00111:
        op = VecOp::kSqdmlsl, kind = kSatLong;
        break;
      case 0b01000:
        op = VecOp::kMul, kind = kSame;
        break;
      case 0b01010:
        op = VecOp::kSmull, kind = kLong;
        break;
      case 0b01011:
        op = VecOp::kSqdmull, kind = kSatLong;
        break;
      case 0b01100:
        op = VecOp::kSqdmulh, kind = kSatSame;
        break;
      case 0b01101:
        op = VecOp::kSqrdmulh, kind = kSatSame;
        break;
      case 0b10000:
        op = VecOp::kMla, kind = kSame;
        break;
      case 0b10010:
        op = VecOp::kUmlal, kind = kLong;
        break;
      case 0b10100:
        op = VecOp::kMls, kind = kSame;
        break;
      case 0b10110:
        op = VecOp::kUmlsl, kind = kLong;
        break;
      case 0b11010:
        op = VecOp::kUmull, kind = kLong;
        break;
      default:  // dot product, RDM, FCMLA, FMLAL, ...
        return consumer_->Undefined();
    }
    uint32_t index, reg;
    if (kind == kFp) {
      if (size < 2) {
        return consumer_->Undefined();  // FP16 (FEAT_FP16)
      }
      uint32_t sz = size & 1;
      if (sz && (l || (!scalar && !q))) {
        return consumer_->Undefined();
      }
      index = sz ? h : (h << 1) | l;
      reg = (m << 4) | Bits(19, 16);
      size = 2 + sz;
    } else {
      if (size == 1) {
        index = (h << 2) | (l << 1) | m;
        reg = Bits(19, 16);
      } else if (size == 2) {
        index = (h << 1) | l;
        reg = (m << 4) | Bits(19, 16);
      } else {
        return consumer_->Undefined();
      }
      if (scalar && (kind == kSame || kind == kLong)) {
        return consumer_->Undefined();
      }
    }
    consumer_->Simd(SimdArgs{.op = op,
                             .q = q,
                             .scalar = scalar,
                             .size = static_cast<uint8_t>(size),
                             .rd = Reg(0),
                             .rn = Reg(5),
                             .rm = static_cast<uint8_t>(reg),
                             .imm = static_cast<uint8_t>(index),
                             .imm2 = 0,
                             .imm64 = 0,
                             .indexed = true});
  }

  // ---- Advanced SIMD across lanes: U [29], size [23:22], opcode [16:12] ----

  void DecodeAcrossLanes() {
    bool u = Bit(29);
    bool q = Bit(30);
    uint32_t size = Bits(23, 22);
    uint32_t opcode = Bits(16, 12);
    VecOp op;
    if (opcode == 0b01100 || opcode == 0b01111) {
      // FMAXNMV/FMINNMV, FMAXV/FMINV: 4S only (U = 0 is FP16).
      if (!u || (size & 1) || !q) {
        return consumer_->Undefined();
      }
      bool a = size >> 1;
      op = opcode == 0b01100 ? (a ? VecOp::kFminnmv : VecOp::kFmaxnmv)
                             : (a ? VecOp::kFminv : VecOp::kFmaxv);
      return Emit(op, false, 2);
    }
    switch (opcode) {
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
      default:
        return consumer_->Undefined();
    }
    if (size == 3 || (size == 2 && !q)) {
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

  // ---- Cryptographic ----

  // AES: size [23:22] = 00, opcode [16:12].
  void DecodeAes() {
    static constexpr VecOp kOps[4] = {VecOp::kAese, VecOp::kAesd, VecOp::kAesmc, VecOp::kAesimc};
    uint32_t opcode = Bits(16, 12);
    if (Bits(23, 22) != 0 || opcode < 0b00100 || opcode > 0b00111) {
      return consumer_->Undefined();
    }
    Emit(kOps[opcode - 0b00100], false, 0);
  }

  // SHA three-register: opcode [14:12].
  void DecodeSha3Reg() {
    static constexpr VecOp kOps[7] = {VecOp::kSha1c,   VecOp::kSha1p,    VecOp::kSha1m,
                                      VecOp::kSha1su0, VecOp::kSha256h,  VecOp::kSha256h2,
                                      VecOp::kSha256su1};
    uint32_t opcode = Bits(14, 12);
    if (Bits(23, 22) != 0 || opcode == 0b111) {
      return consumer_->Undefined();
    }
    Emit(kOps[opcode], false, 0);
  }

  // SHA two-register: opcode [16:12].
  void DecodeSha2Reg() {
    static constexpr VecOp kOps[3] = {VecOp::kSha1h, VecOp::kSha1su1, VecOp::kSha256su0};
    uint32_t opcode = Bits(16, 12);
    if (Bits(23, 22) != 0 || opcode > 0b00010) {
      return consumer_->Undefined();
    }
    Emit(kOps[opcode], false, 0);
  }

  // ---- Scalar floating-point: type [23:22] (00 = S, 01 = D, 11 = H) ----

  void EmitFp(VecOp op,
              uint32_t size,
              uint8_t imm = 0,
              uint64_t imm64 = 0,
              uint8_t imm2 = 0) {
    consumer_->Simd(SimdArgs{.op = op,
                             .q = false,
                             .scalar = true,
                             .size = static_cast<uint8_t>(size),
                             .rd = Reg(0),
                             .rn = Reg(5),
                             .rm = Reg(16),
                             .imm = imm,
                             .imm2 = imm2,
                             .imm64 = imm64});
  }

  // Scalar FP size for an arithmetic `type`; false for H (FEAT_FP16) and 10.
  bool FpType(uint32_t* size) const {
    uint32_t type = Bits(23, 22);
    if (type > 1) {
      return false;
    }
    *size = 2 + type;
    return true;
  }

  // sf [31], S [29], type [23:22], rmode [20:19], opcode [18:16].
  void DecodeFpIntConversion() {
    bool sf = Bit(31);
    uint32_t type = Bits(23, 22);
    uint32_t rmode = Bits(20, 19);
    uint32_t opcode = Bits(18, 16);
    if (Bit(29)) {
      return consumer_->Undefined();
    }
    if (opcode == 0b110 || opcode == 0b111) {
      VecOp op = opcode == 0b111 ? VecOp::kFmovFromGeneral : VecOp::kFmovToGeneral;
      if (rmode == 0b00 && ((!sf && type == 0b00) || (sf && type == 0b01))) {
        return EmitFp(op, sf ? 3 : 2);
      }
      if (rmode == 0b01 && sf && type == 0b10) {  // FMOV Xd, Vn.D[1] / FMOV Vd.D[1], Xn
        return EmitFp(op, 3, 1);
      }
      return consumer_->Undefined();  // FP16 forms, FJCVTZS
    }
    uint32_t size;
    if (!FpType(&size)) {
      return consumer_->Undefined();
    }
    uint8_t flags = static_cast<uint8_t>((sf ? kFpInt64 : 0) | (opcode & 1 ? kFpIntUnsigned : 0));
    if (opcode <= 0b001) {  // FCVT{N,P,M,Z}{S,U}: rmode selects the rounding
      static constexpr uint8_t kModes[4] = {kFpRoundTieEven, kFpRoundPosInf, kFpRoundNegInf,
                                            kFpRoundZero};
      return EmitFp(VecOp::kFcvtToGeneral, size, kModes[rmode], 0, flags);
    }
    if (rmode != 0) {
      return consumer_->Undefined();
    }
    if (opcode <= 0b011) {  // SCVTF, UCVTF
      return EmitFp(VecOp::kGeneralToFp, size, 0, 0, flags);
    }
    return EmitFp(VecOp::kFcvtToGeneral, size, kFpRoundTieAway, 0, flags);  // FCVTA{S,U}
  }

  // sf [31], S [29], type [23:22], rmode [20:19], opcode [18:16], scale [15:10].
  void DecodeFpFixedConversion() {
    bool sf = Bit(31);
    uint32_t rmode = Bits(20, 19);
    uint32_t opcode = Bits(18, 16);
    uint32_t scale = Bits(15, 10);
    uint32_t size;
    if (Bit(29) || !FpType(&size) || (!sf && scale < 32)) {
      return consumer_->Undefined();
    }
    uint64_t fbits = 64 - scale;
    uint8_t flags = static_cast<uint8_t>((sf ? kFpInt64 : 0) | (opcode & 1 ? kFpIntUnsigned : 0));
    if (rmode == 0b11 && opcode <= 0b001) {  // FCVTZS, FCVTZU
      return EmitFp(VecOp::kFcvtToGeneral, size, kFpRoundZero, fbits, flags);
    }
    if (rmode == 0b00 && (opcode == 0b010 || opcode == 0b011)) {  // SCVTF, UCVTF
      return EmitFp(VecOp::kGeneralToFp, size, 0, fbits, flags);
    }
    return consumer_->Undefined();
  }

  // M [31], S [29], type [23:22], opcode [20:15].
  void DecodeFpDataProc1() {
    uint32_t type = Bits(23, 22);
    uint32_t opcode = Bits(20, 15);
    if (Bit(31) || Bit(29) || type == 0b10) {
      return consumer_->Undefined();
    }
    if ((opcode & 0b111100) == 0b000100) {  // FCVT: opcode<1:0> = destination type
      uint32_t to = opcode & 3;
      if (to == 0b10 || to == type) {
        return consumer_->Undefined();
      }
      auto fp_size = [](uint32_t t) { return t == 0b11 ? 1u : 2u + t; };
      return EmitFp(VecOp::kFcvt, fp_size(to), static_cast<uint8_t>(fp_size(type)));
    }
    if (type == 0b11) {
      return consumer_->Undefined();  // FP16 arithmetic
    }
    uint32_t size = 2 + type;
    switch (opcode) {
      case 0b000000:
        return EmitFp(VecOp::kFmovReg, size);
      case 0b000001:
        return EmitFp(VecOp::kFabs, size);
      case 0b000010:
        return EmitFp(VecOp::kFneg, size);
      case 0b000011:
        return EmitFp(VecOp::kFsqrt, size);
      case 0b001000:
        return EmitFp(VecOp::kFrint, size, kFpRoundTieEven);
      case 0b001001:
        return EmitFp(VecOp::kFrint, size, kFpRoundPosInf);
      case 0b001010:
        return EmitFp(VecOp::kFrint, size, kFpRoundNegInf);
      case 0b001011:
        return EmitFp(VecOp::kFrint, size, kFpRoundZero);
      case 0b001100:
        return EmitFp(VecOp::kFrint, size, kFpRoundTieAway);
      case 0b001110:
        return EmitFp(VecOp::kFrint, size, kFpRoundFpcr, 0, 1);  // FRINTX
      case 0b001111:
        return EmitFp(VecOp::kFrint, size, kFpRoundFpcr);  // FRINTI
      default:  // FRINT32/64 (FEAT_FRINTTS), BFCVT, unallocated
        return consumer_->Undefined();
    }
  }

  // M [31], S [29], type [23:22], Rm [20:16], opcode [15:12].
  void DecodeFpDataProc2() {
    static constexpr VecOp kOps[9] = {VecOp::kFmul,   VecOp::kFdiv,   VecOp::kFadd,
                                      VecOp::kFsub,   VecOp::kFmax,   VecOp::kFmin,
                                      VecOp::kFmaxnm, VecOp::kFminnm, VecOp::kFnmul};
    uint32_t opcode = Bits(15, 12);
    uint32_t size;
    if (Bit(31) || Bit(29) || !FpType(&size) || opcode > 0b1000) {
      return consumer_->Undefined();
    }
    EmitFp(kOps[opcode], size);
  }

  // M [31], S [29], type [23:22], o1 [21], Rm [20:16], o0 [15], Ra [14:10].
  void DecodeFpDataProc3() {
    static constexpr VecOp kOps[4] = {VecOp::kFmadd, VecOp::kFmsub, VecOp::kFnmadd,
                                      VecOp::kFnmsub};
    uint32_t size;
    if (Bit(31) || Bit(29) || !FpType(&size)) {
      return consumer_->Undefined();
    }
    EmitFp(kOps[(Bit(21) << 1) | Bit(15)], size, static_cast<uint8_t>(Bits(14, 10)));
  }

  // FCMP/FCMPE: type [23:22], Rm [20:16], op [15:14], opcode2 [4:0].
  void DecodeFpCompare() {
    uint32_t size;
    uint32_t opcode2 = Bits(4, 0);
    if (Bit(31) || Bit(29) || !FpType(&size) || Bits(15, 14) != 0 || (opcode2 & 0b00111) != 0) {
      return consumer_->Undefined();
    }
    // opcode2<4> = E (signalling), opcode2<3> = compare with zero (Rm ignored).
    EmitFp(VecOp::kFcmp, size, static_cast<uint8_t>(((opcode2 >> 4) & 1) | ((opcode2 >> 2) & 2)));
  }

  // FCCMP/FCCMPE: type [23:22], Rm [20:16], cond [15:12], op [4], nzcv [3:0].
  void DecodeFpCondCompare() {
    uint32_t size;
    if (Bit(31) || Bit(29) || !FpType(&size)) {
      return consumer_->Undefined();
    }
    EmitFp(VecOp::kFccmp, size, static_cast<uint8_t>(Bits(15, 12)), Bit(4),
           static_cast<uint8_t>(Bits(3, 0)));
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
