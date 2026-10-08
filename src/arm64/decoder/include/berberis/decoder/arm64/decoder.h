// A64 instruction decoder.
//
// Written from the Arm Architecture Reference Manual for A-profile (DDI 0487),
// section C4.1 "A64 instruction set encoding". Clean-room: see docs/clean-room.md.
//
// Decoder<Consumer> decodes one 32-bit instruction and calls exactly one
// Consumer method with a decoded-argument struct. The decoder resolves all
// encoding details (register 31 as SP or ZR, immediate scaling and sign
// extension, bitmask immediates), so consumers only implement semantics.
// Every encoding not decoded here, including all unallocated ones, calls
// Consumer::Undefined().
//
// Register operands: 0..30 = X/W registers, kRegZR (31) = zero register,
// kRegSP (32) = stack pointer.
//
// Coverage (M2): the integer subset of ARMv8.0-A plus FEAT_LSE atomics and
// FEAT_LRCPC LDAPR; SIMD&FP loads/stores; the SIMD&FP data-processing subset
// listed in decoder_simd.h. SVE/SME and system instructions other than those
// listed are Undefined().
// See docs/arm64-port.md.

#ifndef BERBERIS_DECODER_ARM64_DECODER_H_
#define BERBERIS_DECODER_ARM64_DECODER_H_

#include <cstdint>

#include "berberis/decoder/arm64/decoder_simd.h"

namespace berberis::arm64 {

inline constexpr uint8_t kRegZR = 31;
inline constexpr uint8_t kRegSP = 32;

// Condition codes, in encoding order.
enum class Cond : uint8_t {
  kEQ, kNE, kCS, kCC, kMI, kPL, kVS, kVC, kHI, kLS, kGE, kLT, kGT, kLE, kAL, kNV
};

// Shift types, in encoding order (ROR only exists for logical instructions).
enum class Shift : uint8_t { kLSL, kLSR, kASR, kROR };

// Extend types, in encoding order (the 3-bit "option" field).
enum class Extend : uint8_t { kUXTB, kUXTH, kUXTW, kUXTX, kSXTB, kSXTH, kSXTW, kSXTX };

// ---- Data processing -- immediate ----

struct PcRelArgs {  // ADR, ADRP
  uint8_t rd;
  bool page;       // ADRP: result = (PC & ~0xfff) + offset
  int64_t offset;  // byte offset (ADRP: already shifted left by 12)
};

struct AddSubImmArgs {  // ADD, ADDS, SUB, SUBS (immediate)
  bool sf, sub, set_flags;
  uint8_t rd, rn;
  uint64_t imm;  // already shifted by the "sh" bit
};

enum class LogicalOp : uint8_t { kAnd, kOrr, kEor, kAnds };

struct LogicalImmArgs {  // AND, ORR, EOR, ANDS (immediate)
  bool sf;
  LogicalOp op;
  uint8_t rd, rn;
  uint64_t imm;  // decoded bitmask immediate (32-bit ops: upper half zero)
};

enum class MoveWideOp : uint8_t { kMovN, kMovZ, kMovK };

struct MoveWideArgs {  // MOVN, MOVZ, MOVK
  bool sf;
  MoveWideOp op;
  uint8_t rd;
  uint16_t imm16;
  uint8_t shift;  // 0, 16, 32 or 48
};

enum class BitfieldOp : uint8_t { kSbfm, kBfm, kUbfm };

struct BitfieldArgs {  // SBFM, BFM, UBFM (and aliases: ASR/LSL/LSR imm, SXT*, UXT*, *BFX, *BFIZ)
  bool sf;
  BitfieldOp op;
  uint8_t rd, rn;
  uint8_t immr, imms;
  uint64_t wmask, tmask;  // DecodeBitMasks(N, imms, immr, FALSE)
};

struct ExtractArgs {  // EXTR (and alias ROR imm)
  bool sf;
  uint8_t rd, rn, rm;
  uint8_t lsb;
};

// ---- Branches, exception generating and system instructions ----

struct CondBranchArgs {  // B.cond
  Cond cond;
  int64_t offset;
};

struct BranchImmArgs {  // B, BL
  bool link;
  int64_t offset;
};

enum class BranchRegOp : uint8_t { kBr, kBlr, kRet };

struct BranchRegArgs {  // BR, BLR, RET
  BranchRegOp op;
  uint8_t rn;
};

struct CompareBranchArgs {  // CBZ, CBNZ
  bool sf, nonzero;
  uint8_t rt;
  int64_t offset;
};

struct TestBranchArgs {  // TBZ, TBNZ
  bool nonzero;
  uint8_t rt;
  uint8_t bit;
  int64_t offset;
};

struct ExceptionArgs {  // SVC, BRK
  uint16_t imm;
};

enum class BarrierOp : uint8_t { kClrex, kDsb, kDmb, kIsb };

struct BarrierArgs {  // CLREX, DSB, DMB, ISB
  BarrierOp op;
  uint8_t crm;  // barrier option / CLREX immediate
};

enum class SysReg : uint8_t {
  kNzcv,
  kFpcr,
  kFpsr,
  kTpidrEl0,
  // Read-only (MSR is UNDEFINED):
  kDczidEl0,
  kCtrEl0,
  kMidrEl1,  // EL1 register; Linux emulates EL0 reads (HWCAP_CPUID)
};

struct SystemRegisterArgs {  // MRS, MSR (register)
  bool read;  // MRS
  SysReg reg;
  uint8_t rt;
};

enum class CacheOp : uint8_t {
  kDcZva,     // zero a DCZID_EL0-sized block
  kDcClean,   // DC CVAC, CVAU, CVAP, CVADP
  kDcCleanInvalidate,  // DC CIVAC
  kIcInvalidate,       // IC IVAU
};

struct CacheOpArgs {  // DC/IC operations permitted at EL0 (SYS aliases)
  CacheOp op;
  uint8_t rt;
};

// ---- Loads and stores ----

enum class MemOp : uint8_t {
  kStore,
  kLoad,          // zero-extending
  kLoadSigned32,  // sign-extend to 32 bits, zero the upper half
  kLoadSigned64,  // sign-extend to 64 bits
  kPrefetch,      // PRFM / PRFUM: no architectural effect
  kStoreFp,       // STR/STUR of a B/H/S/D/Q register (rt is a V register)
  kLoadFp,        // LDR/LDUR into a B/H/S/D/Q register; the rest of Vt is zeroed
};

enum class IndexMode : uint8_t { kOffset, kPreIndex, kPostIndex };

struct LoadLiteralArgs {  // LDR (literal), LDRSW (literal), PRFM (literal)
  MemOp op;
  uint8_t size_log2;
  uint8_t rt;
  int64_t offset;
};

struct LoadStoreImmArgs {  // LDR*/STR* (unsigned offset, pre/post-index), LDUR*/STUR*, LDTR*/STTR*
  MemOp op;
  uint8_t size_log2;
  uint8_t rt, rn;
  IndexMode mode;
  int64_t offset;  // already scaled
};

struct LoadStoreRegArgs {  // LDR*/STR*/PRFM (register offset)
  MemOp op;
  uint8_t size_log2;
  uint8_t rt, rn, rm;
  Extend ext;
  uint8_t shift;  // 0 or size_log2
};

struct LoadStorePairArgs {  // LDP, STP, LDPSW, LDNP, STNP
  bool load, sign_extend;  // sign_extend: LDPSW
  bool fp;                 // S/D/Q registers
  uint8_t size_log2;       // 2 or 3 (integer); 2, 3 or 4 (fp)
  uint8_t rt, rt2, rn;
  IndexMode mode;
  int64_t offset;  // already scaled
};

struct SimdStructArgs {  // LD1-LD4/ST1-ST4 (multiple, single lane), LD1R-LD4R
  bool load;
  bool single;     // one lane (index) instead of whole registers
  bool replicate;  // LDnR: load one element into all lanes
  bool q;          // 128-bit registers (multiple, replicate)
  uint8_t size_log2;  // element size
  uint8_t selem;      // structure elements (registers per structure), 1..4
  uint8_t rpt;        // multiple LD1/ST1 only: repeat count (registers), else 1
  uint8_t index;      // single: lane index
  uint8_t rt, rn;     // rt: first V register (wraps modulo 32)
  bool post_index;
  uint8_t rm;  // post-index register; kRegZR means "by the transfer size"
};

enum class OrderedOp : uint8_t {
  kLoadExclusive,   // LDXR*, LDAXR*, LDXP, LDAXP
  kStoreExclusive,  // STXR*, STLXR*, STXP, STLXP (status in rs)
  kLoadAcquire,     // LDAR*, LDAPR* (RCpc; we give it LDAR's stronger ordering)
  kStoreRelease,    // STLR*
  kCompareAndSwap,  // CAS*, CASP* (compare value in rs, result back to rs)
};

struct OrderedArgs {  // load/store exclusive, load-acquire/store-release, CAS (FEAT_LSE)
  OrderedOp op;
  uint8_t size_log2;  // access size, or element size for pairs
  bool pair;          // LDXP/STXP/CASP: two registers (rt, rt2) / (rs, rs+1, rt, rt+1)
  bool acquire, release;
  uint8_t rs, rt, rt2, rn;
};

enum class AtomicOp : uint8_t { kAdd, kClr, kEor, kSet, kSmax, kSmin, kUmax, kUmin, kSwp };

struct AtomicArgs {  // LD<op>, ST<op> (alias with rt = ZR), SWP (FEAT_LSE)
  AtomicOp op;
  uint8_t size_log2;
  bool acquire, release;
  uint8_t rs, rt, rn;
};

// ---- Data processing -- register ----

struct LogicalShiftedArgs {  // AND, BIC, ORR, ORN, EOR, EON, ANDS, BICS (shifted register)
  bool sf;
  LogicalOp op;
  bool invert;  // N bit: operand 2 is inverted (BIC, ORN, EON, BICS)
  uint8_t rd, rn, rm;
  Shift shift;
  uint8_t amount;
};

struct AddSubShiftedArgs {  // ADD, ADDS, SUB, SUBS (shifted register)
  bool sf, sub, set_flags;
  uint8_t rd, rn, rm;
  Shift shift;  // never kROR
  uint8_t amount;
};

struct AddSubExtendedArgs {  // ADD, ADDS, SUB, SUBS (extended register)
  bool sf, sub, set_flags;
  uint8_t rd, rn, rm;
  Extend ext;
  uint8_t shift;  // 0..4
};

struct AddSubCarryArgs {  // ADC, ADCS, SBC, SBCS
  bool sf, sub, set_flags;
  uint8_t rd, rn, rm;
};

struct CondCompareArgs {  // CCMN, CCMP (register and immediate)
  bool sf, sub;  // sub: CCMP
  bool imm_form;
  uint8_t rn;
  uint8_t rm_or_imm;  // register number or 5-bit unsigned immediate
  Cond cond;
  uint8_t nzcv;  // flags if the condition fails, bit 3 = N ... bit 0 = V
};

enum class CondSelectOp : uint8_t { kCsel, kCsinc, kCsinv, kCsneg };

struct CondSelectArgs {  // CSEL, CSINC, CSINV, CSNEG
  bool sf;
  CondSelectOp op;
  uint8_t rd, rn, rm;
  Cond cond;
};

enum class DataProc3Op : uint8_t {
  kMadd, kMsub, kSmaddl, kSmsubl, kSmulh, kUmaddl, kUmsubl, kUmulh
};

struct DataProc3Args {  // MADD, MSUB, SMADDL, SMSUBL, SMULH, UMADDL, UMSUBL, UMULH
  bool sf;
  DataProc3Op op;
  uint8_t rd, rn, rm, ra;
};

enum class DataProc2Op : uint8_t { kUdiv, kSdiv, kLslv, kLsrv, kAsrv, kRorv, kCrc32, kCrc32c };

struct DataProc2Args {  // UDIV, SDIV, LSLV, LSRV, ASRV, RORV, CRC32*, CRC32C*
  bool sf;
  DataProc2Op op;
  uint8_t rd, rn, rm;
  uint8_t crc_size_log2;  // CRC32*: 0 = B, 1 = H, 2 = W, 3 = X
};

enum class DataProc1Op : uint8_t { kRbit, kRev16, kRev32, kRev, kClz, kCls };

struct DataProc1Args {  // RBIT, REV16, REV32, REV, CLZ, CLS
  bool sf;
  DataProc1Op op;
  uint8_t rd, rn;
};

// ---- Decoder ----

template <typename Consumer>
class Decoder {
 public:
  explicit Decoder(Consumer* consumer) : consumer_(consumer) {}

  void Decode(uint32_t insn) {
    insn_ = insn;
    // C4.1, top-level encoding: op0 = bits [28:25].
    switch (Bits(28, 25)) {
      case 0b1000:
      case 0b1001:
        return DecodeDataProcessingImm();
      case 0b1010:
      case 0b1011:
        return DecodeBranchExceptionSystem();
      case 0b0100:
      case 0b0110:
      case 0b1100:
      case 0b1110:
        return DecodeLoadStore();
      case 0b0101:
      case 0b1101:
        return DecodeDataProcessingReg();
      case 0b0111:
      case 0b1111:
        return SimdDecoder<Consumer>(consumer_, insn_).Decode();
      default:  // reserved, SME, SVE
        return consumer_->Undefined();
    }
  }

  // DecodeBitMasks() from the Arm ARM pseudocode (shared/functions/bitmasks).
  // Returns false if the encoding is reserved.
  static bool DecodeBitMasks(bool n,
                             uint32_t imms,
                             uint32_t immr,
                             bool immediate,
                             unsigned datasize,
                             uint64_t* wmask,
                             uint64_t* tmask) {
    uint32_t combined = (uint32_t{n} << 6) | (~imms & 0x3f);
    if (combined == 0) {
      return false;
    }
    unsigned len = 31 - __builtin_clz(combined);  // HighestSetBit
    if (len < 1) {
      return false;
    }
    unsigned esize = 1u << len;
    if (esize > datasize) {
      return false;
    }
    uint32_t levels = esize - 1;
    if (immediate && (imms & levels) == levels) {
      return false;
    }
    uint32_t s = imms & levels;
    uint32_t r = immr & levels;
    uint32_t d = (s - r) & levels;  // diff<len-1:0>
    uint64_t welem = Ones(s + 1);
    uint64_t telem = Ones(d + 1);
    *wmask = Replicate(RotateRight(welem, r, esize), esize, datasize);
    *tmask = Replicate(telem, esize, datasize);
    return true;
  }

 private:
  uint32_t Bits(unsigned hi, unsigned lo) const {
    return (insn_ >> lo) & ((uint32_t{2} << (hi - lo)) - 1);
  }
  bool Bit(unsigned n) const { return (insn_ >> n) & 1; }

  // Sign-extended field [hi:lo].
  int64_t SBits(unsigned hi, unsigned lo) const {
    unsigned width = hi - lo + 1;
    return static_cast<int64_t>(uint64_t{Bits(hi, lo)} << (64 - width)) >> (64 - width);
  }

  uint8_t Reg(unsigned lo) const { return static_cast<uint8_t>(Bits(lo + 4, lo)); }
  // Register field where 31 means SP rather than ZR.
  uint8_t RegOrSP(unsigned lo) const {
    uint8_t r = Reg(lo);
    return r == 31 ? kRegSP : r;
  }

  static uint64_t Ones(unsigned n) { return n >= 64 ? ~uint64_t{0} : (uint64_t{1} << n) - 1; }
  static uint64_t RotateRight(uint64_t x, unsigned r, unsigned esize) {
    if (r == 0) {
      return x;
    }
    return ((x >> r) | (x << (esize - r))) & Ones(esize);
  }
  static uint64_t Replicate(uint64_t elem, unsigned esize, unsigned datasize) {
    uint64_t result = 0;
    for (unsigned i = 0; i < datasize; i += esize) {
      result |= elem << i;
    }
    return result;
  }

  // ---- C4.1.86 Data Processing -- Immediate ----

  void DecodeDataProcessingImm() {
    switch (Bits(25, 23)) {
      case 0b000:
      case 0b001:
        return DecodePcRel();
      case 0b010:
        return DecodeAddSubImm();
      case 0b100:
        return DecodeLogicalImm();
      case 0b101:
        return DecodeMoveWide();
      case 0b110:
        return DecodeBitfield();
      case 0b111:
        return DecodeExtract();
      default:  // 011: add/subtract with tags (MTE)
        return consumer_->Undefined();
    }
  }

  void DecodePcRel() {
    bool page = Bit(31);
    int64_t imm = static_cast<int64_t>((static_cast<uint64_t>(SBits(23, 5)) << 2) | Bits(30, 29));
    if (page) {
      imm = static_cast<int64_t>(static_cast<uint64_t>(imm) << 12);
    }
    consumer_->PcRel(PcRelArgs{.rd = Reg(0), .page = page, .offset = imm});
  }

  void DecodeAddSubImm() {
    bool set_flags = Bit(29);
    uint64_t imm = Bits(21, 10);
    if (Bit(22)) {
      imm <<= 12;
    }
    consumer_->AddSubImm(AddSubImmArgs{
        .sf = Bit(31),
        .sub = Bit(30),
        .set_flags = set_flags,
        .rd = set_flags ? Reg(0) : RegOrSP(0),
        .rn = RegOrSP(5),
        .imm = imm,
    });
  }

  void DecodeLogicalImm() {
    bool sf = Bit(31);
    bool n = Bit(22);
    if (!sf && n) {
      return consumer_->Undefined();
    }
    uint64_t wmask, tmask;
    if (!DecodeBitMasks(n, Bits(15, 10), Bits(21, 16), true, sf ? 64 : 32, &wmask, &tmask)) {
      return consumer_->Undefined();
    }
    auto op = static_cast<LogicalOp>(Bits(30, 29));
    consumer_->LogicalImm(LogicalImmArgs{
        .sf = sf,
        .op = op,
        .rd = op == LogicalOp::kAnds ? Reg(0) : RegOrSP(0),
        .rn = Reg(5),
        .imm = wmask,
    });
  }

  void DecodeMoveWide() {
    bool sf = Bit(31);
    uint32_t hw = Bits(22, 21);
    if (!sf && (hw & 2)) {
      return consumer_->Undefined();
    }
    MoveWideOp op;
    switch (Bits(30, 29)) {
      case 0b00:
        op = MoveWideOp::kMovN;
        break;
      case 0b10:
        op = MoveWideOp::kMovZ;
        break;
      case 0b11:
        op = MoveWideOp::kMovK;
        break;
      default:
        return consumer_->Undefined();
    }
    consumer_->MoveWide(MoveWideArgs{
        .sf = sf,
        .op = op,
        .rd = Reg(0),
        .imm16 = static_cast<uint16_t>(Bits(20, 5)),
        .shift = static_cast<uint8_t>(hw * 16),
    });
  }

  void DecodeBitfield() {
    bool sf = Bit(31);
    bool n = Bit(22);
    uint32_t opc = Bits(30, 29);
    uint32_t immr = Bits(21, 16);
    uint32_t imms = Bits(15, 10);
    if (opc == 0b11 || sf != n || (!sf && ((immr | imms) & 0x20))) {
      return consumer_->Undefined();
    }
    uint64_t wmask, tmask;
    if (!DecodeBitMasks(n, imms, immr, false, sf ? 64 : 32, &wmask, &tmask)) {
      return consumer_->Undefined();
    }
    consumer_->Bitfield(BitfieldArgs{
        .sf = sf,
        .op = static_cast<BitfieldOp>(opc),
        .rd = Reg(0),
        .rn = Reg(5),
        .immr = static_cast<uint8_t>(immr),
        .imms = static_cast<uint8_t>(imms),
        .wmask = wmask,
        .tmask = tmask,
    });
  }

  void DecodeExtract() {
    bool sf = Bit(31);
    uint32_t imms = Bits(15, 10);
    if (Bits(30, 29) != 0 || Bit(21) || sf != Bit(22) || (!sf && (imms & 0x20))) {
      return consumer_->Undefined();
    }
    consumer_->Extract(ExtractArgs{
        .sf = sf,
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .lsb = static_cast<uint8_t>(imms),
    });
  }

  // ---- C4.1.87 Branches, Exception Generating and System instructions ----

  void DecodeBranchExceptionSystem() {
    switch (Bits(31, 29)) {
      case 0b000:
      case 0b100:
        return consumer_->BranchImm(
            BranchImmArgs{.link = Bit(31), .offset = SBits(25, 0) * 4});
      case 0b001:
      case 0b101:
        return Bit(25) ? DecodeTestBranch() : DecodeCompareBranch();
      case 0b010:
        // Conditional branch (immediate). o1 (bit 24) = 1 is unallocated;
        // o0 (bit 4) = 1 is BC.cond (FEAT_HBC), not in our profile.
        if (Bits(25, 24) != 0 || Bit(4)) {
          return consumer_->Undefined();
        }
        return consumer_->CondBranch(
            CondBranchArgs{.cond = static_cast<Cond>(Bits(3, 0)), .offset = SBits(23, 5) * 4});
      case 0b110:
        if (Bits(25, 24) == 0b00) {
          return DecodeException();
        }
        if (Bits(25, 22) == 0b0100) {
          return DecodeSystem();
        }
        if (Bit(25)) {
          return DecodeBranchReg();
        }
        return consumer_->Undefined();
      default:
        return consumer_->Undefined();
    }
  }

  void DecodeCompareBranch() {
    consumer_->CompareBranch(CompareBranchArgs{
        .sf = Bit(31),
        .nonzero = Bit(24),
        .rt = Reg(0),
        .offset = SBits(23, 5) * 4,
    });
  }

  void DecodeTestBranch() {
    consumer_->TestBranch(TestBranchArgs{
        .nonzero = Bit(24),
        .rt = Reg(0),
        .bit = static_cast<uint8_t>((Bits(31, 31) << 5) | Bits(23, 19)),
        .offset = SBits(18, 5) * 4,
    });
  }

  void DecodeException() {
    // opc [23:21], op2 [4:2], LL [1:0].
    uint32_t opc = Bits(23, 21);
    uint32_t op2_ll = Bits(4, 0);
    auto args = ExceptionArgs{.imm = static_cast<uint16_t>(Bits(20, 5))};
    if (opc == 0b000 && op2_ll == 0b00001) {
      return consumer_->Svc(args);
    }
    if (opc == 0b001 && op2_ll == 0b00000) {
      return consumer_->Brk(args);
    }
    return consumer_->Undefined();  // HVC, SMC, HLT, DCPS*, TCANCEL, ...
  }

  void DecodeSystem() {
    // Hints (NOP, YIELD, WFE, ..., and the whole unallocated hint space):
    // "Unallocated encodings in the hint space execute as NOP" (C6.2, HINT).
    if ((insn_ & 0xfffff01f) == 0xd503201f) {
      return consumer_->Nop();
    }
    // Barriers: CRm [11:8], op2 [7:5].
    if ((insn_ & 0xfffff01f) == 0xd503301f) {
      BarrierOp op;
      switch (Bits(7, 5)) {
        case 0b010:
          op = BarrierOp::kClrex;
          break;
        case 0b100:  // includes SSBB (CRm=0000) and PSSBB (CRm=0100)
          op = BarrierOp::kDsb;
          break;
        case 0b101:
          op = BarrierOp::kDmb;
          break;
        case 0b110:
          op = BarrierOp::kIsb;
          break;
        default:  // SB, DSB nXS, TCOMMIT, ...
          return consumer_->Undefined();
      }
      return consumer_->Barrier(BarrierArgs{.op = op, .crm = static_cast<uint8_t>(Bits(11, 8))});
    }
    // MRS (L=1) and MSR (register) (L=0) with op0 = 1x.
    // Bits [20:5] are op0:op1:CRn:CRm:op2.
    if ((insn_ & 0xffd00000) == 0xd5100000) {
      SysReg reg;
      switch (Bits(20, 5)) {
        case 0xda10:  // op0=3 op1=3 CRn=4 CRm=2 op2=0
          reg = SysReg::kNzcv;
          break;
        case 0xda20:  // op0=3 op1=3 CRn=4 CRm=4 op2=0
          reg = SysReg::kFpcr;
          break;
        case 0xda21:  // op0=3 op1=3 CRn=4 CRm=4 op2=1
          reg = SysReg::kFpsr;
          break;
        case 0xde82:  // op0=3 op1=3 CRn=13 CRm=0 op2=2
          reg = SysReg::kTpidrEl0;
          break;
        case 0xd807:  // op0=3 op1=3 CRn=0 CRm=0 op2=7
          reg = SysReg::kDczidEl0;
          break;
        case 0xd801:  // op0=3 op1=3 CRn=0 CRm=0 op2=1
          reg = SysReg::kCtrEl0;
          break;
        case 0xc000:  // op0=3 op1=0 CRn=0 CRm=0 op2=0
          reg = SysReg::kMidrEl1;
          break;
        default:
          return consumer_->Undefined();
      }
      bool read = Bit(21);
      if (!read && reg >= SysReg::kDczidEl0) {
        return consumer_->Undefined();
      }
      return consumer_->SystemRegister(SystemRegisterArgs{.read = read, .reg = reg, .rt = Reg(0)});
    }
    // SYS with op0=01 (L=0): the DC/IC operations EL0 may use.
    // Bits [18:5] are op1:CRn:CRm:op2.
    if ((insn_ & 0xfff80000) == 0xd5080000) {
      CacheOp op;
      switch (Bits(18, 5)) {
        case 0x1ba1:  // DC ZVA: op1=3 CRn=7 CRm=4 op2=1
          op = CacheOp::kDcZva;
          break;
        case 0x1bd1:  // DC CVAC
        case 0x1bd9:  // DC CVAU
        case 0x1be1:  // DC CVAP
        case 0x1be9:  // DC CVADP
          op = CacheOp::kDcClean;
          break;
        case 0x1bf1:  // DC CIVAC
          op = CacheOp::kDcCleanInvalidate;
          break;
        case 0x1ba9:  // IC IVAU: op1=3 CRn=7 CRm=5 op2=1
          op = CacheOp::kIcInvalidate;
          break;
        default:  // EL1 operations (IC IALLU, DC IVAC, ...), TLBI, AT, ...
          return consumer_->Undefined();
      }
      return consumer_->CacheMaintenance(CacheOpArgs{.op = op, .rt = Reg(0)});
    }
    return consumer_->Undefined();
  }

  void DecodeBranchReg() {
    // opc [24:21], op2 [20:16] = 11111, op3 [15:10] = 0, op4 [4:0] = 0
    // (op3/op4 != 0 are the pointer-authentication forms).
    if (Bits(20, 16) != 0b11111 || Bits(15, 10) != 0 || Bits(4, 0) != 0) {
      return consumer_->Undefined();
    }
    BranchRegOp op;
    switch (Bits(24, 21)) {
      case 0b0000:
        op = BranchRegOp::kBr;
        break;
      case 0b0001:
        op = BranchRegOp::kBlr;
        break;
      case 0b0010:
        op = BranchRegOp::kRet;
        break;
      default:  // ERET, DRPS, ...
        return consumer_->Undefined();
    }
    consumer_->BranchReg(BranchRegArgs{.op = op, .rn = Reg(5)});
  }

  // ---- C4.1.88 Loads and Stores ----

  // size [31:30] + opc [23:22] of the single-register forms.
  static bool DecodeMemOp(uint32_t size, uint32_t opc, bool allow_prefetch, MemOp* op) {
    switch (opc) {
      case 0b00:
        *op = MemOp::kStore;
        return true;
      case 0b01:
        *op = MemOp::kLoad;
        return true;
      case 0b10:
        if (size == 0b11) {
          *op = MemOp::kPrefetch;
          return allow_prefetch;
        }
        *op = MemOp::kLoadSigned64;
        return true;
      default:
        *op = MemOp::kLoadSigned32;
        return size < 0b10;
    }
  }

  // size [31:30] + opc [23:22] of the single-register forms with V=1.
  static bool DecodeMemOpFp(uint32_t size, uint32_t opc, MemOp* op, uint8_t* size_log2) {
    *op = (opc & 1) ? MemOp::kLoadFp : MemOp::kStoreFp;
    if (opc & 2) {  // 128-bit Q register
      *size_log2 = 4;
      return size == 0;
    }
    *size_log2 = static_cast<uint8_t>(size);
    return true;
  }

  void DecodeLoadStore() {
    if ((insn_ & 0xbfbf0000) == 0x0c000000 || (insn_ & 0xbfa00000) == 0x0c800000) {
      return DecodeSimdMultipleStruct();
    }
    if ((insn_ & 0xbf9f0000) == 0x0d000000 || (insn_ & 0xbf800000) == 0x0d800000) {
      return DecodeSimdSingleStruct();
    }
    if (Bit(26) && ((insn_ & 0x3f000000) == 0x08000000 || (insn_ & 0x3b200c00) == 0x38200000)) {
      return consumer_->Undefined();  // no ordered/atomic forms with V=1
    }
    if ((insn_ & 0x3f000000) == 0x08000000) {
      return DecodeLoadStoreOrdered();
    }
    if ((insn_ & 0x3b000000) == 0x18000000) {
      return DecodeLoadLiteral();
    }
    if ((insn_ & 0x3a000000) == 0x28000000) {
      return DecodeLoadStorePair();
    }
    if ((insn_ & 0x3b200000) == 0x38000000) {
      return DecodeLoadStoreImm9();
    }
    if ((insn_ & 0x3b200c00) == 0x38200800) {
      return DecodeLoadStoreRegOffset();
    }
    if ((insn_ & 0x3b000000) == 0x39000000) {
      return DecodeLoadStoreUnsignedImm();
    }
    if ((insn_ & 0x3b200c00) == 0x38200000) {
      return DecodeAtomic();
    }
    // LDRA* (PAC), RCpc unscaled (LDAPUR/STLUR), MOPS, LOR, ...
    return consumer_->Undefined();
  }

  // Load/store exclusive, load-acquire/store-release, compare and swap:
  // size [31:30], o2 [23], L [22], o1 [21], Rs [20:16], o0 [15], Rt2 [14:10].
  void DecodeLoadStoreOrdered() {
    uint32_t size = Bits(31, 30);
    bool o2 = Bit(23), load = Bit(22), o1 = Bit(21), o0 = Bit(15);
    OrderedArgs args{
        .op = OrderedOp::kLoadExclusive,
        .size_log2 = static_cast<uint8_t>(size),
        .pair = false,
        .acquire = load && o0,
        .release = !load && o0,
        .rs = Reg(16),
        .rt = Reg(0),
        .rt2 = Reg(10),
        .rn = RegOrSP(5),
    };
    if (!o2 && !o1) {  // LDXR, LDAXR, STXR, STLXR
      args.op = load ? OrderedOp::kLoadExclusive : OrderedOp::kStoreExclusive;
    } else if (!o2 && o1 && size >= 2) {  // LDXP, LDAXP, STXP, STLXP
      args.op = load ? OrderedOp::kLoadExclusive : OrderedOp::kStoreExclusive;
      args.pair = true;
    } else if (!o2 && o1) {  // CASP, CASPA, CASPL, CASPAL: size 0 = W pairs, 1 = X pairs
      // Rs and Rt name even/odd register pairs; odd numbers are UNDEFINED.
      if ((args.rs & 1) || (args.rt & 1)) {
        return consumer_->Undefined();
      }
      args.op = OrderedOp::kCompareAndSwap;
      args.pair = true;
      args.size_log2 = static_cast<uint8_t>(size + 2);
      args.acquire = load;
      args.release = o0;
    } else if (o2 && !o1) {  // LDAR, STLR; o0 = 0 is LDLAR/STLLR (FEAT_LOR)
      if (!o0) {
        return consumer_->Undefined();
      }
      args.op = load ? OrderedOp::kLoadAcquire : OrderedOp::kStoreRelease;
    } else {  // CAS, CASA, CASL, CASAL (and B/H variants)
      args.op = OrderedOp::kCompareAndSwap;
      args.acquire = load;
      args.release = o0;
    }
    consumer_->Ordered(args);
  }

  // Atomic memory operations: size [31:30], A [23], R [22], Rs [20:16], o3 [15], opc [14:12].
  void DecodeAtomic() {
    uint32_t size = Bits(31, 30);
    bool acquire = Bit(23), release = Bit(22);
    uint32_t o3_opc = Bits(15, 12);
    if (o3_opc == 0b1100 && acquire && !release) {  // LDAPR, LDAPRB, LDAPRH (FEAT_LRCPC)
      return consumer_->Ordered(OrderedArgs{
          .op = OrderedOp::kLoadAcquire,
          .size_log2 = static_cast<uint8_t>(size),
          .pair = false,
          .acquire = true,
          .release = false,
          .rs = Reg(16),
          .rt = Reg(0),
          .rt2 = kRegZR,
          .rn = RegOrSP(5),
      });
    }
    AtomicOp op;
    if (o3_opc < 0b1000) {
      op = static_cast<AtomicOp>(o3_opc);
    } else if (o3_opc == 0b1000) {
      op = AtomicOp::kSwp;
    } else {
      return consumer_->Undefined();
    }
    consumer_->Atomic(AtomicArgs{
        .op = op,
        .size_log2 = static_cast<uint8_t>(size),
        .acquire = acquire,
        .release = release,
        .rs = Reg(16),
        .rt = Reg(0),
        .rn = RegOrSP(5),
    });
  }

  // AdvSIMD load/store multiple structures: Q [30], L [22], Rm [20:16] (post-index),
  // opcode [15:12], size [11:10].
  void DecodeSimdMultipleStruct() {
    uint8_t selem, rpt;
    switch (Bits(15, 12)) {
      case 0b0000:  // LD4/ST4
        selem = 4, rpt = 1;
        break;
      case 0b0010:  // LD1/ST1, 4 registers
        selem = 1, rpt = 4;
        break;
      case 0b0100:  // LD3/ST3
        selem = 3, rpt = 1;
        break;
      case 0b0110:  // LD1/ST1, 3 registers
        selem = 1, rpt = 3;
        break;
      case 0b0111:  // LD1/ST1, 1 register
        selem = 1, rpt = 1;
        break;
      case 0b1000:  // LD2/ST2
        selem = 2, rpt = 1;
        break;
      case 0b1010:  // LD1/ST1, 2 registers
        selem = 1, rpt = 2;
        break;
      default:
        return consumer_->Undefined();
    }
    uint32_t size = Bits(11, 10);
    if (size == 3 && !Bit(30) && selem != 1) {
      return consumer_->Undefined();
    }
    consumer_->SimdStruct(SimdStructArgs{
        .load = Bit(22),
        .single = false,
        .replicate = false,
        .q = Bit(30),
        .size_log2 = static_cast<uint8_t>(size),
        .selem = selem,
        .rpt = rpt,
        .index = 0,
        .rt = Reg(0),
        .rn = RegOrSP(5),
        .post_index = Bit(23),
        .rm = Reg(16),
    });
  }

  // AdvSIMD load/store single structure: Q [30], L [22], R [21], Rm [20:16]
  // (post-index), opcode [15:13], S [12], size [11:10].
  void DecodeSimdSingleStruct() {
    bool load = Bit(22);
    uint32_t opcode = Bits(15, 13);
    uint32_t size = Bits(11, 10);
    uint32_t q = Bits(30, 30), s = Bits(12, 12);
    auto selem = static_cast<uint8_t>((((opcode & 1) << 1) | Bits(21, 21)) + 1);
    uint32_t index;
    uint32_t scale = opcode >> 1;
    bool replicate = false;
    switch (scale) {
      case 0:  // B
        index = (q << 3) | (s << 2) | size;
        break;
      case 1:  // H
        if (size & 1) {
          return consumer_->Undefined();
        }
        index = (q << 2) | (s << 1) | (size >> 1);
        break;
      case 2:  // S (size 00) or D (size 01, S 0)
        if (size & 2) {
          return consumer_->Undefined();
        }
        if (size & 1) {
          if (s) {
            return consumer_->Undefined();
          }
          scale = 3;
          index = q;
        } else {
          index = (q << 1) | s;
        }
        break;
      default:  // LDnR: replicate
        if (!load || s) {
          return consumer_->Undefined();
        }
        replicate = true;
        scale = size;
        index = 0;
        break;
    }
    consumer_->SimdStruct(SimdStructArgs{
        .load = load,
        .single = !replicate,
        .replicate = replicate,
        .q = q != 0,
        .size_log2 = static_cast<uint8_t>(scale),
        .selem = selem,
        .rpt = 1,
        .index = static_cast<uint8_t>(index),
        .rt = Reg(0),
        .rn = RegOrSP(5),
        .post_index = Bit(23),
        .rm = Reg(16),
    });
  }

  void DecodeLoadLiteral() {
    if (Bit(26)) {  // LDR (literal, SIMD&FP): opc 00 = S, 01 = D, 10 = Q
      uint32_t opc = Bits(31, 30);
      if (opc == 0b11) {
        return consumer_->Undefined();
      }
      return consumer_->LoadLiteral(LoadLiteralArgs{.op = MemOp::kLoadFp,
                                                    .size_log2 = static_cast<uint8_t>(opc + 2),
                                                    .rt = Reg(0),
                                                    .offset = SBits(23, 5) * 4});
    }
    MemOp op;
    uint8_t size_log2;
    switch (Bits(31, 30)) {
      case 0b00:
        op = MemOp::kLoad;
        size_log2 = 2;
        break;
      case 0b01:
        op = MemOp::kLoad;
        size_log2 = 3;
        break;
      case 0b10:
        op = MemOp::kLoadSigned64;
        size_log2 = 2;
        break;
      default:
        op = MemOp::kPrefetch;
        size_log2 = 3;
        break;
    }
    consumer_->LoadLiteral(LoadLiteralArgs{
        .op = op, .size_log2 = size_log2, .rt = Reg(0), .offset = SBits(23, 5) * 4});
  }

  void DecodeLoadStorePair() {
    bool load = Bit(22);
    uint32_t index = Bits(24, 23);
    bool sign_extend = false;
    bool fp = Bit(26);
    uint8_t size_log2;
    switch (Bits(31, 30)) {
      case 0b00:
        size_log2 = 2;
        break;
      case 0b01:
        if (fp) {  // D registers
          size_log2 = 3;
          break;
        }
        // LDPSW; the store and no-allocate forms are STGP (MTE) / unallocated.
        if (!load || index == 0b00) {
          return consumer_->Undefined();
        }
        size_log2 = 2;
        sign_extend = true;
        break;
      case 0b10:
        size_log2 = fp ? 4 : 3;
        break;
      default:
        return consumer_->Undefined();
    }
    static constexpr IndexMode kModes[] = {
        IndexMode::kOffset, IndexMode::kPostIndex, IndexMode::kOffset, IndexMode::kPreIndex};
    consumer_->LoadStorePair(LoadStorePairArgs{
        .load = load,
        .sign_extend = sign_extend,
        .fp = fp,
        .size_log2 = size_log2,
        .rt = Reg(0),
        .rt2 = Reg(10),
        .rn = RegOrSP(5),
        .mode = kModes[index],
        .offset = SBits(21, 15) * (int64_t{1} << size_log2),
    });
  }

  // Unscaled immediate, immediate post-indexed, unprivileged, immediate pre-indexed.
  void DecodeLoadStoreImm9() {
    uint32_t size = Bits(31, 30);
    uint32_t form = Bits(11, 10);
    MemOp op;
    uint8_t size_log2 = static_cast<uint8_t>(size);
    if (Bit(26)) {
      // No unprivileged forms for SIMD&FP registers.
      if (form == 0b10 || !DecodeMemOpFp(size, Bits(23, 22), &op, &size_log2)) {
        return consumer_->Undefined();
      }
    } else if (!DecodeMemOp(size, Bits(23, 22), form == 0b00, &op)) {
      // Only the unscaled form (PRFUM) has a prefetch variant.
      return consumer_->Undefined();
    }
    static constexpr IndexMode kModes[] = {
        IndexMode::kOffset, IndexMode::kPostIndex, IndexMode::kOffset, IndexMode::kPreIndex};
    // Unprivileged (form 10) accesses behave like normal ones at EL0.
    consumer_->LoadStoreImm(LoadStoreImmArgs{
        .op = op,
        .size_log2 = size_log2,
        .rt = Reg(0),
        .rn = RegOrSP(5),
        .mode = kModes[form],
        .offset = SBits(20, 12),
    });
  }

  void DecodeLoadStoreRegOffset() {
    uint32_t size = Bits(31, 30);
    uint32_t option = Bits(15, 13);
    MemOp op;
    uint8_t size_log2 = static_cast<uint8_t>(size);
    bool ok = Bit(26) ? DecodeMemOpFp(size, Bits(23, 22), &op, &size_log2)
                      : DecodeMemOp(size, Bits(23, 22), true, &op);
    if (!(option & 0b010) || !ok) {
      return consumer_->Undefined();
    }
    consumer_->LoadStoreReg(LoadStoreRegArgs{
        .op = op,
        .size_log2 = size_log2,
        .rt = Reg(0),
        .rn = RegOrSP(5),
        .rm = Reg(16),
        .ext = static_cast<Extend>(option),
        .shift = static_cast<uint8_t>(Bit(12) ? size_log2 : 0),
    });
  }

  void DecodeLoadStoreUnsignedImm() {
    uint32_t size = Bits(31, 30);
    MemOp op;
    uint8_t size_log2 = static_cast<uint8_t>(size);
    bool ok = Bit(26) ? DecodeMemOpFp(size, Bits(23, 22), &op, &size_log2)
                      : DecodeMemOp(size, Bits(23, 22), true, &op);
    if (!ok) {
      return consumer_->Undefined();
    }
    consumer_->LoadStoreImm(LoadStoreImmArgs{
        .op = op,
        .size_log2 = size_log2,
        .rt = Reg(0),
        .rn = RegOrSP(5),
        .mode = IndexMode::kOffset,
        .offset = static_cast<int64_t>(uint64_t{Bits(21, 10)} << size_log2),
    });
  }

  // ---- C4.1.89 Data Processing -- Register ----

  void DecodeDataProcessingReg() {
    if (!Bit(28)) {
      if (!Bit(24)) {
        return DecodeLogicalShifted();
      }
      return Bit(21) ? DecodeAddSubExtended() : DecodeAddSubShifted();
    }
    switch (Bits(24, 21)) {
      case 0b0000:
        // op3 [15:10] = 0: add/subtract with carry. Others are FEAT_FlagM.
        if (Bits(15, 10) != 0) {
          return consumer_->Undefined();
        }
        return consumer_->AddSubCarry(AddSubCarryArgs{
            .sf = Bit(31),
            .sub = Bit(30),
            .set_flags = Bit(29),
            .rd = Reg(0),
            .rn = Reg(5),
            .rm = Reg(16),
        });
      case 0b0010:
        return DecodeCondCompare();
      case 0b0100:
        return DecodeCondSelect();
      case 0b0110:
        return Bit(30) ? DecodeDataProc1() : DecodeDataProc2();
      default:
        if (Bit(24)) {
          return DecodeDataProc3();
        }
        return consumer_->Undefined();
    }
  }

  void DecodeLogicalShifted() {
    bool sf = Bit(31);
    uint32_t amount = Bits(15, 10);
    if (!sf && (amount & 0x20)) {
      return consumer_->Undefined();
    }
    consumer_->LogicalShifted(LogicalShiftedArgs{
        .sf = sf,
        .op = static_cast<LogicalOp>(Bits(30, 29)),
        .invert = Bit(21),
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .shift = static_cast<Shift>(Bits(23, 22)),
        .amount = static_cast<uint8_t>(amount),
    });
  }

  void DecodeAddSubShifted() {
    bool sf = Bit(31);
    uint32_t shift = Bits(23, 22);
    uint32_t amount = Bits(15, 10);
    if (shift == 0b11 || (!sf && (amount & 0x20))) {
      return consumer_->Undefined();
    }
    consumer_->AddSubShifted(AddSubShiftedArgs{
        .sf = sf,
        .sub = Bit(30),
        .set_flags = Bit(29),
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .shift = static_cast<Shift>(shift),
        .amount = static_cast<uint8_t>(amount),
    });
  }

  void DecodeAddSubExtended() {
    uint32_t shift = Bits(12, 10);
    if (Bits(23, 22) != 0 || shift > 4) {
      return consumer_->Undefined();
    }
    bool set_flags = Bit(29);
    consumer_->AddSubExtended(AddSubExtendedArgs{
        .sf = Bit(31),
        .sub = Bit(30),
        .set_flags = set_flags,
        .rd = set_flags ? Reg(0) : RegOrSP(0),
        .rn = RegOrSP(5),
        .rm = Reg(16),
        .ext = static_cast<Extend>(Bits(15, 13)),
        .shift = static_cast<uint8_t>(shift),
    });
  }

  void DecodeCondCompare() {
    // S [29] = 1, o2 [10] = 0, o3 [4] = 0.
    if (!Bit(29) || Bit(10) || Bit(4)) {
      return consumer_->Undefined();
    }
    consumer_->CondCompare(CondCompareArgs{
        .sf = Bit(31),
        .sub = Bit(30),
        .imm_form = Bit(11),
        .rn = Reg(5),
        .rm_or_imm = static_cast<uint8_t>(Bits(20, 16)),
        .cond = static_cast<Cond>(Bits(15, 12)),
        .nzcv = static_cast<uint8_t>(Bits(3, 0)),
    });
  }

  void DecodeCondSelect() {
    // S [29] = 0, op2 [11:10] = 0x.
    if (Bit(29) || Bit(11)) {
      return consumer_->Undefined();
    }
    consumer_->CondSelect(CondSelectArgs{
        .sf = Bit(31),
        .op = static_cast<CondSelectOp>((Bits(30, 30) << 1) | Bits(10, 10)),
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .cond = static_cast<Cond>(Bits(15, 12)),
    });
  }

  void DecodeDataProc3() {
    bool sf = Bit(31);
    if (Bits(30, 29) != 0) {
      return consumer_->Undefined();
    }
    DataProc3Op op;
    switch ((Bits(23, 21) << 1) | Bits(15, 15)) {
      case 0b0000:
        op = DataProc3Op::kMadd;
        break;
      case 0b0001:
        op = DataProc3Op::kMsub;
        break;
      case 0b0010:
        op = DataProc3Op::kSmaddl;
        break;
      case 0b0011:
        op = DataProc3Op::kSmsubl;
        break;
      case 0b0100:
        op = DataProc3Op::kSmulh;
        break;
      case 0b1010:
        op = DataProc3Op::kUmaddl;
        break;
      case 0b1011:
        op = DataProc3Op::kUmsubl;
        break;
      case 0b1100:
        op = DataProc3Op::kUmulh;
        break;
      default:
        return consumer_->Undefined();
    }
    if (!sf && op != DataProc3Op::kMadd && op != DataProc3Op::kMsub) {
      return consumer_->Undefined();
    }
    consumer_->DataProc3(DataProc3Args{
        .sf = sf, .op = op, .rd = Reg(0), .rn = Reg(5), .rm = Reg(16), .ra = Reg(10)});
  }

  void DecodeDataProc2() {
    bool sf = Bit(31);
    if (Bit(29)) {  // S: SUBPS (MTE)
      return consumer_->Undefined();
    }
    uint32_t opcode = Bits(15, 10);
    DataProc2Op op;
    uint8_t crc_size_log2 = 0;
    switch (opcode) {
      case 0b000010:
        op = DataProc2Op::kUdiv;
        break;
      case 0b000011:
        op = DataProc2Op::kSdiv;
        break;
      case 0b001000:
        op = DataProc2Op::kLslv;
        break;
      case 0b001001:
        op = DataProc2Op::kLsrv;
        break;
      case 0b001010:
        op = DataProc2Op::kAsrv;
        break;
      case 0b001011:
        op = DataProc2Op::kRorv;
        break;
      default:
        if ((opcode & 0b111000) != 0b010000) {
          return consumer_->Undefined();
        }
        // CRC32{B,H,W,X}, CRC32C{B,H,W,X}: sz [11:10], C [12]. sf must be 1 iff sz = 11.
        crc_size_log2 = static_cast<uint8_t>(opcode & 0b11);
        if (sf != (crc_size_log2 == 3)) {
          return consumer_->Undefined();
        }
        op = (opcode & 0b100) ? DataProc2Op::kCrc32c : DataProc2Op::kCrc32;
        break;
    }
    consumer_->DataProc2(DataProc2Args{
        .sf = sf,
        .op = op,
        .rd = Reg(0),
        .rn = Reg(5),
        .rm = Reg(16),
        .crc_size_log2 = crc_size_log2,
    });
  }

  void DecodeDataProc1() {
    bool sf = Bit(31);
    // S [29] = 0, opcode2 [20:16] = 0 (others are PAC / FEAT_CSSC).
    if (Bit(29) || Bits(20, 16) != 0) {
      return consumer_->Undefined();
    }
    DataProc1Op op;
    switch (Bits(15, 10)) {
      case 0b000000:
        op = DataProc1Op::kRbit;
        break;
      case 0b000001:
        op = DataProc1Op::kRev16;
        break;
      case 0b000010:
        op = sf ? DataProc1Op::kRev32 : DataProc1Op::kRev;
        break;
      case 0b000011:
        if (!sf) {
          return consumer_->Undefined();
        }
        op = DataProc1Op::kRev;
        break;
      case 0b000100:
        op = DataProc1Op::kClz;
        break;
      case 0b000101:
        op = DataProc1Op::kCls;
        break;
      default:
        return consumer_->Undefined();
    }
    consumer_->DataProc1(DataProc1Args{.sf = sf, .op = op, .rd = Reg(0), .rn = Reg(5)});
  }

  Consumer* consumer_;
  uint32_t insn_ = 0;
};

}  // namespace berberis::arm64

#endif  // BERBERIS_DECODER_ARM64_DECODER_H_
