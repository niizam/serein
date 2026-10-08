// Unit tests for the A64 decoder. Encodings were produced with GNU as
// (aarch64-linux-gnu-as) and are listed with their assembly; expected fields
// follow the Arm ARM encoding diagrams.

#include "berberis/decoder/arm64/decoder.h"

#include <cstdint>
#include <set>
#include <string>
#include <variant>

#include "gtest/gtest.h"

namespace berberis::arm64 {
namespace {

using AnyArgs = std::variant<std::monostate,
                             PcRelArgs,
                             AddSubImmArgs,
                             LogicalImmArgs,
                             MoveWideArgs,
                             BitfieldArgs,
                             ExtractArgs,
                             CondBranchArgs,
                             BranchImmArgs,
                             BranchRegArgs,
                             CompareBranchArgs,
                             TestBranchArgs,
                             ExceptionArgs,
                             BarrierArgs,
                             SystemRegisterArgs,
                             CacheOpArgs,
                             LoadLiteralArgs,
                             LoadStoreImmArgs,
                             LoadStoreRegArgs,
                             LoadStorePairArgs,
                             SimdStructArgs,
                             SimdArgs,
                             OrderedArgs,
                             AtomicArgs,
                             LogicalShiftedArgs,
                             AddSubShiftedArgs,
                             AddSubExtendedArgs,
                             AddSubCarryArgs,
                             CondCompareArgs,
                             CondSelectArgs,
                             DataProc3Args,
                             DataProc2Args,
                             DataProc1Args>;

// Records which consumer method was called and with what.
class Recorder {
 public:
  std::string name;
  AnyArgs args;
  int calls = 0;

  void Undefined() { Record("Undefined", std::monostate{}); }
  void Nop() { Record("Nop", std::monostate{}); }
  void PcRel(const PcRelArgs& a) { Record("PcRel", a); }
  void AddSubImm(const AddSubImmArgs& a) { Record("AddSubImm", a); }
  void LogicalImm(const LogicalImmArgs& a) { Record("LogicalImm", a); }
  void MoveWide(const MoveWideArgs& a) { Record("MoveWide", a); }
  void Bitfield(const BitfieldArgs& a) { Record("Bitfield", a); }
  void Extract(const ExtractArgs& a) { Record("Extract", a); }
  void CondBranch(const CondBranchArgs& a) { Record("CondBranch", a); }
  void BranchImm(const BranchImmArgs& a) { Record("BranchImm", a); }
  void BranchReg(const BranchRegArgs& a) { Record("BranchReg", a); }
  void CompareBranch(const CompareBranchArgs& a) { Record("CompareBranch", a); }
  void TestBranch(const TestBranchArgs& a) { Record("TestBranch", a); }
  void Svc(const ExceptionArgs& a) { Record("Svc", a); }
  void Brk(const ExceptionArgs& a) { Record("Brk", a); }
  void Barrier(const BarrierArgs& a) { Record("Barrier", a); }
  void SystemRegister(const SystemRegisterArgs& a) { Record("SystemRegister", a); }
  void CacheMaintenance(const CacheOpArgs& a) { Record("CacheMaintenance", a); }
  void LoadLiteral(const LoadLiteralArgs& a) { Record("LoadLiteral", a); }
  void LoadStoreImm(const LoadStoreImmArgs& a) { Record("LoadStoreImm", a); }
  void LoadStoreReg(const LoadStoreRegArgs& a) { Record("LoadStoreReg", a); }
  void LoadStorePair(const LoadStorePairArgs& a) { Record("LoadStorePair", a); }
  void Ordered(const OrderedArgs& a) { Record("Ordered", a); }
  void SimdStruct(const SimdStructArgs& a) { Record("SimdStruct", a); }
  void Simd(const SimdArgs& a) { Record("Simd", a); }
  void Atomic(const AtomicArgs& a) { Record("Atomic", a); }
  void LogicalShifted(const LogicalShiftedArgs& a) { Record("LogicalShifted", a); }
  void AddSubShifted(const AddSubShiftedArgs& a) { Record("AddSubShifted", a); }
  void AddSubExtended(const AddSubExtendedArgs& a) { Record("AddSubExtended", a); }
  void AddSubCarry(const AddSubCarryArgs& a) { Record("AddSubCarry", a); }
  void CondCompare(const CondCompareArgs& a) { Record("CondCompare", a); }
  void CondSelect(const CondSelectArgs& a) { Record("CondSelect", a); }
  void DataProc3(const DataProc3Args& a) { Record("DataProc3", a); }
  void DataProc2(const DataProc2Args& a) { Record("DataProc2", a); }
  void DataProc1(const DataProc1Args& a) { Record("DataProc1", a); }

 private:
  void Record(const char* n, AnyArgs a) {
    name = n;
    args = a;
    ++calls;
  }
};

template <typename Args>
Args DecodeAs(uint32_t insn, const char* expected_name) {
  Recorder r;
  Decoder<Recorder> decoder(&r);
  decoder.Decode(insn);
  EXPECT_EQ(r.calls, 1);
  EXPECT_EQ(r.name, expected_name) << std::hex << "insn 0x" << insn;
  if (!std::holds_alternative<Args>(r.args)) {
    ADD_FAILURE() << std::hex << "insn 0x" << insn << " decoded as " << r.name;
    return Args{};
  }
  return std::get<Args>(r.args);
}

std::string DecodeName(uint32_t insn) {
  Recorder r;
  Decoder<Recorder> decoder(&r);
  decoder.Decode(insn);
  EXPECT_EQ(r.calls, 1);
  return r.name;
}

TEST(Arm64Decoder, PcRel) {
  auto a = DecodeAs<PcRelArgs>(0x100091a3, "PcRel");  // adr x3, .+0x1234
  EXPECT_EQ(a.rd, 3);
  EXPECT_FALSE(a.page);
  EXPECT_EQ(a.offset, 0x1234);
  a = DecodeAs<PcRelArgs>(0xf0ffffe0, "PcRel");  // adrp x0, page-1
  EXPECT_EQ(a.rd, 0);
  EXPECT_TRUE(a.page);
  EXPECT_EQ(a.offset, -0x1000);
}

TEST(Arm64Decoder, AddSubImm) {
  auto a = DecodeAs<AddSubImmArgs>(0x910043ff, "AddSubImm");  // add sp, sp, #0x10
  EXPECT_TRUE(a.sf);
  EXPECT_FALSE(a.sub);
  EXPECT_FALSE(a.set_flags);
  EXPECT_EQ(a.rd, kRegSP);
  EXPECT_EQ(a.rn, kRegSP);
  EXPECT_EQ(a.imm, 0x10u);
  a = DecodeAs<AddSubImmArgs>(0xb14007e1, "AddSubImm");  // adds x1, sp, #1, lsl #12
  EXPECT_TRUE(a.set_flags);
  EXPECT_EQ(a.rd, 1);
  EXPECT_EQ(a.rn, kRegSP);
  EXPECT_EQ(a.imm, 0x1000u);
  a = DecodeAs<AddSubImmArgs>(0x51001062, "AddSubImm");  // sub w2, w3, #4
  EXPECT_FALSE(a.sf);
  EXPECT_TRUE(a.sub);
  EXPECT_EQ(a.imm, 4u);
  a = DecodeAs<AddSubImmArgs>(0xf1001c9f, "AddSubImm");  // cmp x4, #7  (subs xzr, ...)
  EXPECT_TRUE(a.set_flags);
  EXPECT_EQ(a.rd, kRegZR);  // with S=1, Rd=31 is XZR
  EXPECT_EQ(a.rn, 4);
}

TEST(Arm64Decoder, LogicalImm) {
  auto a = DecodeAs<LogicalImmArgs>(0xb203e7e0, "LogicalImm");  // mov x0, #0x6666666666666666
  EXPECT_EQ(a.op, LogicalOp::kOrr);
  EXPECT_EQ(a.rd, 0);
  EXPECT_EQ(a.rn, kRegZR);
  EXPECT_EQ(a.imm, 0x6666666666666666u);
  a = DecodeAs<LogicalImmArgs>(0x12001c3f, "LogicalImm");  // and wsp, w1, #0xff
  EXPECT_FALSE(a.sf);
  EXPECT_EQ(a.op, LogicalOp::kAnd);
  EXPECT_EQ(a.rd, kRegSP);
  EXPECT_EQ(a.imm, 0xffu);
  a = DecodeAs<LogicalImmArgs>(0xf2089c62, "LogicalImm");  // ands x2, x3, #0xff00ff00ff00ff00
  EXPECT_EQ(a.op, LogicalOp::kAnds);
  EXPECT_EQ(a.rd, 2);
  EXPECT_EQ(a.imm, 0xff00ff00ff00ff00u);
  a = DecodeAs<LogicalImmArgs>(0x520104c5, "LogicalImm");  // eor w5, w6, #0x80000001
  EXPECT_EQ(a.op, LogicalOp::kEor);
  EXPECT_EQ(a.imm, 0x80000001u);
  // sf=0, N=1 is unallocated.
  EXPECT_EQ(DecodeName(0x12401c3f), "Undefined");
  // imms all ones within the element (would be an all-ones mask) is reserved.
  EXPECT_EQ(DecodeName(0x92407fe0 | (0x3f << 10)), "Undefined");
}

TEST(Arm64Decoder, MoveWide) {
  auto a = DecodeAs<MoveWideArgs>(0xd2800bc8, "MoveWide");  // movz x8, #0x5e
  EXPECT_EQ(a.op, MoveWideOp::kMovZ);
  EXPECT_EQ(a.rd, 8);
  EXPECT_EQ(a.imm16, 0x5e);
  EXPECT_EQ(a.shift, 0);
  a = DecodeAs<MoveWideArgs>(0x12800001, "MoveWide");  // movn w1, #0
  EXPECT_EQ(a.op, MoveWideOp::kMovN);
  EXPECT_FALSE(a.sf);
  a = DecodeAs<MoveWideArgs>(0xf2eccce0, "MoveWide");  // movk x0, #0x6667, lsl #48
  EXPECT_EQ(a.op, MoveWideOp::kMovK);
  EXPECT_EQ(a.imm16, 0x6667);
  EXPECT_EQ(a.shift, 48);
  EXPECT_EQ(DecodeName(0x12c00000), "Undefined");  // movn w, hw=2
  EXPECT_EQ(DecodeName(0x32800000), "Undefined");  // opc=01
}

TEST(Arm64Decoder, Bitfield) {
  auto a = DecodeAs<BitfieldArgs>(0x9342fc00, "Bitfield");  // asr x0, x0, #2 = sbfm x0, x0, #2, #63
  EXPECT_EQ(a.op, BitfieldOp::kSbfm);
  EXPECT_EQ(a.immr, 2);
  EXPECT_EQ(a.imms, 63);
  EXPECT_EQ(a.wmask, ~uint64_t{0});        // ROR(Ones(64), 2)
  EXPECT_EQ(a.tmask, 0x3fffffffffffffffu);  // Ones(62)
  a = DecodeAs<BitfieldArgs>(0x53031841, "Bitfield");  // ubfx w1, w2, #3, #4 = ubfm w1, w2, #3, #6
  EXPECT_EQ(a.op, BitfieldOp::kUbfm);
  EXPECT_FALSE(a.sf);
  EXPECT_EQ(a.immr, 3);
  EXPECT_EQ(a.imms, 6);
  EXPECT_EQ(a.tmask, 0xfu);
  a = DecodeAs<BitfieldArgs>(0xb3783c41, "Bitfield");  // bfi x1, x2, #8, #16
  EXPECT_EQ(a.op, BitfieldOp::kBfm);
  EXPECT_EQ(a.immr, 56);
  EXPECT_EQ(a.imms, 15);
  a = DecodeAs<BitfieldArgs>(0x93407c83, "Bitfield");  // sxtw x3, w4
  EXPECT_EQ(a.rd, 3);
  EXPECT_EQ(a.rn, 4);
  EXPECT_EQ(DecodeName(0x13400000), "Undefined");  // sf=0, N=1
}

TEST(Arm64Decoder, Extract) {
  auto a = DecodeAs<ExtractArgs>(0x93c34441, "Extract");  // extr x1, x2, x3, #17
  EXPECT_TRUE(a.sf);
  EXPECT_EQ(a.rd, 1);
  EXPECT_EQ(a.rn, 2);
  EXPECT_EQ(a.rm, 3);
  EXPECT_EQ(a.lsb, 17);
  a = DecodeAs<ExtractArgs>(0x13821441, "Extract");  // ror w1, w2, #5
  EXPECT_FALSE(a.sf);
  EXPECT_EQ(a.rn, a.rm);
  EXPECT_EQ(a.lsb, 5);
}

TEST(Arm64Decoder, Branches) {
  auto cb = DecodeAs<CondBranchArgs>(0x54ffffc1, "CondBranch");  // b.ne .-8
  EXPECT_EQ(cb.cond, Cond::kNE);
  EXPECT_EQ(cb.offset, -8);
  auto b = DecodeAs<BranchImmArgs>(0x14000100, "BranchImm");  // b .+0x400
  EXPECT_FALSE(b.link);
  EXPECT_EQ(b.offset, 0x400);
  b = DecodeAs<BranchImmArgs>(0x97ffff00, "BranchImm");  // bl .-0x400
  EXPECT_TRUE(b.link);
  EXPECT_EQ(b.offset, -0x400);
  auto cz = DecodeAs<CompareBranchArgs>(0x340000c0, "CompareBranch");  // cbz w0, .+0x18
  EXPECT_FALSE(cz.sf);
  EXPECT_FALSE(cz.nonzero);
  EXPECT_EQ(cz.offset, 0x18);
  cz = DecodeAs<CompareBranchArgs>(0xb5fffe01, "CompareBranch");  // cbnz x1, .-0x40
  EXPECT_TRUE(cz.sf);
  EXPECT_TRUE(cz.nonzero);
  EXPECT_EQ(cz.rt, 1);
  EXPECT_EQ(cz.offset, -0x40);
  auto tb = DecodeAs<TestBranchArgs>(0x36280043, "TestBranch");  // tbz w3, #5, .+8
  EXPECT_FALSE(tb.nonzero);
  EXPECT_EQ(tb.rt, 3);
  EXPECT_EQ(tb.bit, 5);
  EXPECT_EQ(tb.offset, 8);
  tb = DecodeAs<TestBranchArgs>(0xb7ffffe3, "TestBranch");  // tbnz x3, #63, .-4
  EXPECT_TRUE(tb.nonzero);
  EXPECT_EQ(tb.bit, 63);
  EXPECT_EQ(tb.offset, -4);
  auto br = DecodeAs<BranchRegArgs>(0xd61f0200, "BranchReg");  // br x16
  EXPECT_EQ(br.op, BranchRegOp::kBr);
  EXPECT_EQ(br.rn, 16);
  br = DecodeAs<BranchRegArgs>(0xd63f03c0, "BranchReg");  // blr x30
  EXPECT_EQ(br.op, BranchRegOp::kBlr);
  EXPECT_EQ(br.rn, 30);
  br = DecodeAs<BranchRegArgs>(0xd65f03c0, "BranchReg");  // ret
  EXPECT_EQ(br.op, BranchRegOp::kRet);
  EXPECT_EQ(br.rn, 30);
  EXPECT_EQ(DecodeName(0xd65f0bff), "Undefined");  // retaa (FEAT_PAuth)
  EXPECT_EQ(DecodeName(0x54000010), "Undefined");  // bc.eq (FEAT_HBC)
}

TEST(Arm64Decoder, ExceptionAndSystem) {
  EXPECT_EQ(DecodeAs<ExceptionArgs>(0xd4000001, "Svc").imm, 0);         // svc #0
  EXPECT_EQ(DecodeAs<ExceptionArgs>(0xd4207d00, "Brk").imm, 0x3e8);     // brk #0x3e8
  EXPECT_EQ(DecodeName(0xd4000002), "Undefined");                        // hvc #0
  EXPECT_EQ(DecodeName(0xd503201f), "Nop");                              // nop
  EXPECT_EQ(DecodeName(0xd503203f), "Nop");                              // yield
  EXPECT_EQ(DecodeName(0xd503233f), "Nop");                              // paciasp (hint #25)
  auto bar = DecodeAs<BarrierArgs>(0xd5033bbf, "Barrier");               // dmb ish
  EXPECT_EQ(bar.op, BarrierOp::kDmb);
  EXPECT_EQ(bar.crm, 0xb);
  EXPECT_EQ(DecodeAs<BarrierArgs>(0xd5033f9f, "Barrier").op, BarrierOp::kDsb);    // dsb sy
  EXPECT_EQ(DecodeAs<BarrierArgs>(0xd5033fdf, "Barrier").op, BarrierOp::kIsb);    // isb
  EXPECT_EQ(DecodeAs<BarrierArgs>(0xd5033f5f, "Barrier").op, BarrierOp::kClrex);  // clrex
  auto sr = DecodeAs<SystemRegisterArgs>(0xd53bd041, "SystemRegister");  // mrs x1, tpidr_el0
  EXPECT_TRUE(sr.read);
  EXPECT_EQ(sr.reg, SysReg::kTpidrEl0);
  EXPECT_EQ(sr.rt, 1);
  sr = DecodeAs<SystemRegisterArgs>(0xd51bd042, "SystemRegister");  // msr tpidr_el0, x2
  EXPECT_FALSE(sr.read);
  EXPECT_EQ(sr.reg, SysReg::kTpidrEl0);
  sr = DecodeAs<SystemRegisterArgs>(0xd53b4203, "SystemRegister");  // mrs x3, nzcv
  EXPECT_EQ(sr.reg, SysReg::kNzcv);
  sr = DecodeAs<SystemRegisterArgs>(0xd51b4204, "SystemRegister");  // msr nzcv, x4
  EXPECT_FALSE(sr.read);
  EXPECT_EQ(sr.rt, 4);
  struct {
    uint32_t insn;
    SysReg reg;
    bool read;
  } kRegs[] = {
      {0xd53b4400, SysReg::kFpcr, true},       // mrs x0, fpcr
      {0xd51b4401, SysReg::kFpcr, false},      // msr fpcr, x1
      {0xd53b4422, SysReg::kFpsr, true},       // mrs x2, fpsr
      {0xd51b4423, SysReg::kFpsr, false},      // msr fpsr, x3
      {0xd53b00e4, SysReg::kDczidEl0, true},   // mrs x4, dczid_el0
      {0xd53b0025, SysReg::kCtrEl0, true},     // mrs x5, ctr_el0
      {0xd5380006, SysReg::kMidrEl1, true},    // mrs x6, midr_el1
  };
  for (auto t : kRegs) {
    sr = DecodeAs<SystemRegisterArgs>(t.insn, "SystemRegister");
    EXPECT_EQ(sr.reg, t.reg) << std::hex << t.insn;
    EXPECT_EQ(sr.read, t.read) << std::hex << t.insn;
  }
  EXPECT_EQ(DecodeName(0xd51b0020), "Undefined");  // msr ctr_el0, x0 (read-only)
  EXPECT_EQ(DecodeName(0xd53bd060), "Undefined");  // mrs x0, tpidrro_el0 (not modelled)

  struct {
    uint32_t insn;
    CacheOp op;
    uint8_t rt;
  } kCacheOps[] = {
      {0xd50b7427, CacheOp::kDcZva, 7},               // dc zva, x7
      {0xd50b7b28, CacheOp::kDcClean, 8},             // dc cvau, x8
      {0xd50b7a29, CacheOp::kDcClean, 9},             // dc cvac, x9
      {0xd50b7e2a, CacheOp::kDcCleanInvalidate, 10},  // dc civac, x10
      {0xd50b7c2b, CacheOp::kDcClean, 11},            // dc cvap, x11
      {0xd50b752c, CacheOp::kIcInvalidate, 12},       // ic ivau, x12
  };
  for (auto t : kCacheOps) {
    auto c = DecodeAs<CacheOpArgs>(t.insn, "CacheMaintenance");
    EXPECT_EQ(c.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(c.rt, t.rt) << std::hex << t.insn;
  }
  EXPECT_EQ(DecodeName(0xd508751f), "Undefined");  // ic iallu (EL1)
  EXPECT_EQ(DecodeName(0xd5087621), "Undefined");  // dc ivac (EL1)
}

TEST(Arm64Decoder, LoadLiteral) {
  auto a = DecodeAs<LoadLiteralArgs>(0x18000801, "LoadLiteral");  // ldr w1, .+0x100
  EXPECT_EQ(a.op, MemOp::kLoad);
  EXPECT_EQ(a.size_log2, 2);
  EXPECT_EQ(a.offset, 0x100);
  a = DecodeAs<LoadLiteralArgs>(0x58fff802, "LoadLiteral");  // ldr x2, .-0x100
  EXPECT_EQ(a.size_log2, 3);
  EXPECT_EQ(a.offset, -0x100);
  a = DecodeAs<LoadLiteralArgs>(0x98000023, "LoadLiteral");  // ldrsw x3, .+4
  EXPECT_EQ(a.op, MemOp::kLoadSigned64);
  a = DecodeAs<LoadLiteralArgs>(0xd8000040, "LoadLiteral");  // prfm pldl1keep, .+8
  EXPECT_EQ(a.op, MemOp::kPrefetch);
}

TEST(Arm64Decoder, LoadStorePair) {
  auto a = DecodeAs<LoadStorePairArgs>(0xa9be7bfd, "LoadStorePair");  // stp x29, x30, [sp, #-32]!
  EXPECT_FALSE(a.load);
  EXPECT_EQ(a.size_log2, 3);
  EXPECT_EQ(a.rt, 29);
  EXPECT_EQ(a.rt2, 30);
  EXPECT_EQ(a.rn, kRegSP);
  EXPECT_EQ(a.mode, IndexMode::kPreIndex);
  EXPECT_EQ(a.offset, -32);
  a = DecodeAs<LoadStorePairArgs>(0xa8c27bfd, "LoadStorePair");  // ldp x29, x30, [sp], #32
  EXPECT_TRUE(a.load);
  EXPECT_EQ(a.mode, IndexMode::kPostIndex);
  EXPECT_EQ(a.offset, 32);
  a = DecodeAs<LoadStorePairArgs>(0x29410861, "LoadStorePair");  // ldp w1, w2, [x3, #8]
  EXPECT_EQ(a.size_log2, 2);
  EXPECT_EQ(a.mode, IndexMode::kOffset);
  EXPECT_EQ(a.offset, 8);
  a = DecodeAs<LoadStorePairArgs>(0x697f0861, "LoadStorePair");  // ldpsw x1, x2, [x3, #-8]
  EXPECT_TRUE(a.sign_extend);
  EXPECT_EQ(a.offset, -8);
  a = DecodeAs<LoadStorePairArgs>(0xa8010861, "LoadStorePair");  // stnp x1, x2, [x3, #16]
  EXPECT_FALSE(a.load);
  EXPECT_EQ(a.mode, IndexMode::kOffset);
  EXPECT_EQ(a.offset, 16);
  EXPECT_EQ(DecodeName(0xe9400000), "Undefined");  // opc=11
}

TEST(Arm64Decoder, LoadStoreSingle) {
  auto i = DecodeAs<LoadStoreImmArgs>(0x39400000, "LoadStoreImm");  // ldrb w0, [x0]
  EXPECT_EQ(i.op, MemOp::kLoad);
  EXPECT_EQ(i.size_log2, 0);
  EXPECT_EQ(i.mode, IndexMode::kOffset);
  EXPECT_EQ(i.offset, 0);
  i = DecodeAs<LoadStoreImmArgs>(0xb94ffc01, "LoadStoreImm");  // ldr w1, [x0, #4092]
  EXPECT_EQ(i.size_log2, 2);
  EXPECT_EQ(i.offset, 4092);
  i = DecodeAs<LoadStoreImmArgs>(0x390063e0, "LoadStoreImm");  // strb w0, [sp, #24]
  EXPECT_EQ(i.op, MemOp::kStore);
  EXPECT_EQ(i.rn, kRegSP);
  EXPECT_EQ(i.offset, 24);
  i = DecodeAs<LoadStoreImmArgs>(0x780193e0, "LoadStoreImm");  // sturh w0, [sp, #25]
  EXPECT_EQ(i.size_log2, 1);
  EXPECT_EQ(i.offset, 25);
  i = DecodeAs<LoadStoreImmArgs>(0xf8500041, "LoadStoreImm");  // ldur x1, [x2, #-256]
  EXPECT_EQ(i.offset, -256);
  i = DecodeAs<LoadStoreImmArgs>(0x38801c41, "LoadStoreImm");  // ldrsb x1, [x2, #1]!
  EXPECT_EQ(i.op, MemOp::kLoadSigned64);
  EXPECT_EQ(i.mode, IndexMode::kPreIndex);
  EXPECT_EQ(i.offset, 1);
  i = DecodeAs<LoadStoreImmArgs>(0x78dfe441, "LoadStoreImm");  // ldrsh w1, [x2], #-2
  EXPECT_EQ(i.op, MemOp::kLoadSigned32);
  EXPECT_EQ(i.mode, IndexMode::kPostIndex);
  EXPECT_EQ(i.offset, -2);
  i = DecodeAs<LoadStoreImmArgs>(0xf8408841, "LoadStoreImm");  // ldtr x1, [x2, #8]
  EXPECT_EQ(i.mode, IndexMode::kOffset);
  EXPECT_EQ(i.offset, 8);
  i = DecodeAs<LoadStoreImmArgs>(0xf9800420, "LoadStoreImm");  // prfm pldl1keep, [x1, #8]
  EXPECT_EQ(i.op, MemOp::kPrefetch);

  auto r = DecodeAs<LoadStoreRegArgs>(0x38626820, "LoadStoreReg");  // ldrb w0, [x1, x2]
  EXPECT_EQ(r.rn, 1);
  EXPECT_EQ(r.rm, 2);
  EXPECT_EQ(r.ext, Extend::kUXTX);
  EXPECT_EQ(r.shift, 0);
  r = DecodeAs<LoadStoreRegArgs>(0xf863d841, "LoadStoreReg");  // ldr x1, [x2, w3, sxtw #3]
  EXPECT_EQ(r.ext, Extend::kSXTW);
  EXPECT_EQ(r.shift, 3);
  r = DecodeAs<LoadStoreRegArgs>(0xb8237841, "LoadStoreReg");  // str w1, [x2, x3, lsl #2]
  EXPECT_EQ(r.op, MemOp::kStore);
  EXPECT_EQ(r.shift, 2);
  r = DecodeAs<LoadStoreRegArgs>(0xb8a34841, "LoadStoreReg");  // ldrsw x1, [x2, w3, uxtw]
  EXPECT_EQ(r.op, MemOp::kLoadSigned64);
  EXPECT_EQ(r.ext, Extend::kUXTW);

  EXPECT_EQ(DecodeName(0xb8c00441), "Undefined");  // size=10 opc=11 post-index
  EXPECT_EQ(DecodeName(0xf8800c41), "Undefined");  // prfm pre-index form
}

TEST(Arm64Decoder, Exclusives) {
  struct {
    uint32_t insn;
    OrderedOp op;
    uint8_t size_log2;
    bool pair, acquire, release;
  } kCases[] = {
      {0xc85f7c20, OrderedOp::kLoadExclusive, 3, false, false, false},   // ldxr x0, [x1]
      {0x085fffe2, OrderedOp::kLoadExclusive, 0, false, true, false},    // ldaxrb w2, [sp]
      {0xc8037ca4, OrderedOp::kStoreExclusive, 3, false, false, false},  // stxr w3, x4, [x5]
      {0x4803fca4, OrderedOp::kStoreExclusive, 1, false, false, true},   // stlxrh w3, w4, [x5]
      {0xc87f0440, OrderedOp::kLoadExclusive, 3, true, false, false},    // ldxp x0, x1, [x2]
      {0x887f8440, OrderedOp::kLoadExclusive, 2, true, true, false},     // ldaxp w0, w1, [x2]
      {0xc82314c4, OrderedOp::kStoreExclusive, 3, true, false, false},   // stxp w3, x4, x5, [x6]
      {0x882394c4, OrderedOp::kStoreExclusive, 2, true, false, true},    // stlxp w3, w4, w5, [x6]
      {0xc8dffc20, OrderedOp::kLoadAcquire, 3, false, true, false},      // ldar x0, [x1]
      {0x08dffc20, OrderedOp::kLoadAcquire, 0, false, true, false},      // ldarb w0, [x1]
      {0x889ffc20, OrderedOp::kStoreRelease, 2, false, false, true},     // stlr w0, [x1]
      {0x489fffe0, OrderedOp::kStoreRelease, 1, false, false, true},     // stlrh w0, [sp]
      {0xc8a07c41, OrderedOp::kCompareAndSwap, 3, false, false, false},  // cas x0, x1, [x2]
      {0x88e0fc41, OrderedOp::kCompareAndSwap, 2, false, true, true},    // casal w0, w1, [x2]
      {0x08e07c41, OrderedOp::kCompareAndSwap, 0, false, true, false},   // casab w0, w1, [x2]
      {0x48a0fc41, OrderedOp::kCompareAndSwap, 1, false, false, true},   // caslh w0, w1, [x2]
      {0x48207c82, OrderedOp::kCompareAndSwap, 3, true, false, false},   // casp x0, x1, x2, x3, [x4]
      {0x0864ffe6, OrderedOp::kCompareAndSwap, 2, true, true, true},     // caspal w4.., [sp]
      {0xf8bfc020, OrderedOp::kLoadAcquire, 3, false, true, false},      // ldapr x0, [x1]
      {0x38bfc020, OrderedOp::kLoadAcquire, 0, false, true, false},      // ldaprb w0, [x1]
  };
  for (auto t : kCases) {
    auto a = DecodeAs<OrderedArgs>(t.insn, "Ordered");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.size_log2, t.size_log2) << std::hex << t.insn;
    EXPECT_EQ(a.pair, t.pair) << std::hex << t.insn;
    EXPECT_EQ(a.acquire, t.acquire) << std::hex << t.insn;
    EXPECT_EQ(a.release, t.release) << std::hex << t.insn;
  }
  auto a = DecodeAs<OrderedArgs>(0xc82314c4, "Ordered");  // stxp w3, x4, x5, [x6]
  EXPECT_EQ(a.rs, 3);
  EXPECT_EQ(a.rt, 4);
  EXPECT_EQ(a.rt2, 5);
  EXPECT_EQ(a.rn, 6);
  a = DecodeAs<OrderedArgs>(0x0864ffe6, "Ordered");  // caspal w4, w5, w6, w7, [sp]
  EXPECT_EQ(a.rs, 4);
  EXPECT_EQ(a.rt, 6);
  EXPECT_EQ(a.rn, kRegSP);
  EXPECT_EQ(DecodeName(0x48217c82), "Undefined");  // casp with odd Rs
  EXPECT_EQ(DecodeName(0xc8df7c20), "Undefined");  // ldlar (FEAT_LOR)
}

TEST(Arm64Decoder, LseAtomics) {
  struct {
    uint32_t insn;
    AtomicOp op;
    uint8_t size_log2;
    bool acquire, release;
  } kCases[] = {
      {0xf8200041, AtomicOp::kAdd, 3, false, false},  // ldadd x0, x1, [x2]
      {0xb8e00041, AtomicOp::kAdd, 2, true, true},    // ldaddal w0, w1, [x2]
      {0x38201041, AtomicOp::kClr, 0, false, false},  // ldclrb w0, w1, [x2]
      {0x78602041, AtomicOp::kEor, 1, false, true},   // ldeorlh w0, w1, [x2]
      {0xf8a03041, AtomicOp::kSet, 3, true, false},   // ldseta x0, x1, [x2]
      {0xb8204041, AtomicOp::kSmax, 2, false, false}, // ldsmax w0, w1, [x2]
      {0xf8205041, AtomicOp::kSmin, 3, false, false}, // ldsmin x0, x1, [x2]
      {0xb8206041, AtomicOp::kUmax, 2, false, false}, // ldumax w0, w1, [x2]
      {0xf8e07041, AtomicOp::kUmin, 3, true, true},   // lduminal x0, x1, [x2]
      {0xf8208041, AtomicOp::kSwp, 3, false, false},  // swp x0, x1, [x2]
      {0x38e08041, AtomicOp::kSwp, 0, true, true},    // swpalb w0, w1, [x2]
  };
  for (auto t : kCases) {
    auto a = DecodeAs<AtomicArgs>(t.insn, "Atomic");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.size_log2, t.size_log2) << std::hex << t.insn;
    EXPECT_EQ(a.acquire, t.acquire) << std::hex << t.insn;
    EXPECT_EQ(a.release, t.release) << std::hex << t.insn;
  }
  auto a = DecodeAs<AtomicArgs>(0xb820005f, "Atomic");  // stadd w0, [x2]
  EXPECT_EQ(a.rs, 0);
  EXPECT_EQ(a.rt, kRegZR);
  EXPECT_EQ(a.rn, 2);
  EXPECT_EQ(DecodeName(0xf8209041), "Undefined");  // o3=1 opc=001 (unallocated)
}

TEST(Arm64Decoder, LogicalAndAddSubRegister) {
  auto l = DecodeAs<LogicalShiftedArgs>(0x0ae31c41, "LogicalShifted");  // bic w1, w2, w3, ror #7
  EXPECT_FALSE(l.sf);
  EXPECT_EQ(l.op, LogicalOp::kAnd);
  EXPECT_TRUE(l.invert);
  EXPECT_EQ(l.shift, Shift::kROR);
  EXPECT_EQ(l.amount, 7);
  l = DecodeAs<LogicalShiftedArgs>(0xaa0203e1, "LogicalShifted");  // mov x1, x2
  EXPECT_EQ(l.op, LogicalOp::kOrr);
  EXPECT_EQ(l.rn, kRegZR);
  l = DecodeAs<LogicalShiftedArgs>(0xea630441, "LogicalShifted");  // bics x1, x2, x3, lsr #1
  EXPECT_EQ(l.op, LogicalOp::kAnds);
  EXPECT_TRUE(l.invert);

  auto s = DecodeAs<AddSubShiftedArgs>(0xcb81fc00, "AddSubShifted");  // sub x0, x0, x1, asr #63
  EXPECT_TRUE(s.sub);
  EXPECT_EQ(s.shift, Shift::kASR);
  EXPECT_EQ(s.amount, 63);
  s = DecodeAs<AddSubShiftedArgs>(0x6b437c41, "AddSubShifted");  // subs w1, w2, w3, lsr #31
  EXPECT_TRUE(s.set_flags);
  EXPECT_FALSE(s.sf);
  EXPECT_EQ(DecodeName(0x0b000000 | (0x20 << 10)), "Undefined");  // 32-bit, shift >= 32
  EXPECT_EQ(DecodeName(0x8bc00000), "Undefined");                 // shift = ROR

  auto e = DecodeAs<AddSubExtendedArgs>(0x8b224be1, "AddSubExtended");  // add x1, sp, w2, uxtw #2
  EXPECT_EQ(e.rn, kRegSP);
  EXPECT_EQ(e.ext, Extend::kUXTW);
  EXPECT_EQ(e.shift, 2);
  e = DecodeAs<AddSubExtendedArgs>(0xcb2163ff, "AddSubExtended");  // sub sp, sp, x1
  EXPECT_EQ(e.rd, kRegSP);
  e = DecodeAs<AddSubExtendedArgs>(0x6b22003f, "AddSubExtended");  // cmp w1, w2, uxtb
  EXPECT_EQ(e.rd, kRegZR);
  EXPECT_EQ(e.ext, Extend::kUXTB);
  EXPECT_EQ(DecodeName(0x8b201400), "Undefined");  // imm3 = 5

  auto c = DecodeAs<AddSubCarryArgs>(0xda030041, "AddSubCarry");  // sbc x1, x2, x3
  EXPECT_TRUE(c.sub);
  EXPECT_FALSE(c.set_flags);
  c = DecodeAs<AddSubCarryArgs>(0x3a030041, "AddSubCarry");  // adcs w1, w2, w3
  EXPECT_FALSE(c.sub);
  EXPECT_TRUE(c.set_flags);
}

TEST(Arm64Decoder, Conditional) {
  auto c = DecodeAs<CondCompareArgs>(0xfa421024, "CondCompare");  // ccmp x1, x2, #4, ne
  EXPECT_TRUE(c.sub);
  EXPECT_FALSE(c.imm_form);
  EXPECT_EQ(c.rn, 1);
  EXPECT_EQ(c.rm_or_imm, 2);
  EXPECT_EQ(c.cond, Cond::kNE);
  EXPECT_EQ(c.nzcv, 4);
  c = DecodeAs<CondCompareArgs>(0x3a45a82f, "CondCompare");  // ccmn w1, #5, #0xf, ge
  EXPECT_FALSE(c.sub);
  EXPECT_TRUE(c.imm_form);
  EXPECT_EQ(c.rm_or_imm, 5);
  EXPECT_EQ(c.cond, Cond::kGE);
  EXPECT_EQ(c.nzcv, 0xf);

  EXPECT_EQ(DecodeAs<CondSelectArgs>(0x9a830041, "CondSelect").op, CondSelectOp::kCsel);
  EXPECT_EQ(DecodeAs<CondSelectArgs>(0x1a83b441, "CondSelect").op, CondSelectOp::kCsinc);
  EXPECT_EQ(DecodeAs<CondSelectArgs>(0xda838041, "CondSelect").op, CondSelectOp::kCsinv);
  auto s = DecodeAs<CondSelectArgs>(0x5a83e441, "CondSelect");  // csneg w1, w2, w3, al
  EXPECT_EQ(s.op, CondSelectOp::kCsneg);
  EXPECT_EQ(s.cond, Cond::kAL);
  s = DecodeAs<CondSelectArgs>(0x9a9f07e1, "CondSelect");  // cset x1, ne = csinc x1, xzr, xzr, eq
  EXPECT_EQ(s.op, CondSelectOp::kCsinc);
  EXPECT_EQ(s.rn, kRegZR);
  EXPECT_EQ(s.cond, Cond::kEQ);
}

TEST(Arm64Decoder, DataProcessing) {
  struct {
    uint32_t insn;
    DataProc3Op op;
    bool sf;
  } kDp3[] = {
      {0x9b031041, DataProc3Op::kMadd, true},     // madd x1, x2, x3, x4
      {0x1b039041, DataProc3Op::kMsub, false},    // msub w1, w2, w3, w4
      {0x9b231041, DataProc3Op::kSmaddl, true},   // smaddl x1, w2, w3, x4
      {0x9b239041, DataProc3Op::kSmsubl, true},   // smsubl x1, w2, w3, x4
      {0x9b407c20, DataProc3Op::kSmulh, true},    // smulh x0, x1, x0
      {0x9ba31041, DataProc3Op::kUmaddl, true},   // umaddl x1, w2, w3, x4
      {0x9ba39041, DataProc3Op::kUmsubl, true},   // umsubl x1, w2, w3, x4
      {0x9bc37c41, DataProc3Op::kUmulh, true},    // umulh x1, x2, x3
  };
  for (auto t : kDp3) {
    auto a = DecodeAs<DataProc3Args>(t.insn, "DataProc3");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.sf, t.sf) << std::hex << t.insn;
  }
  auto m = DecodeAs<DataProc3Args>(0x9b031041, "DataProc3");
  EXPECT_EQ(m.rd, 1);
  EXPECT_EQ(m.rn, 2);
  EXPECT_EQ(m.rm, 3);
  EXPECT_EQ(m.ra, 4);
  EXPECT_EQ(DecodeName(0x1b231041), "Undefined");  // smaddl with sf=0

  struct {
    uint32_t insn;
    DataProc2Op op;
    uint8_t crc_size_log2;
  } kDp2[] = {
      {0x1ac30841, DataProc2Op::kUdiv, 0},    // udiv w1, w2, w3
      {0x9ac30c41, DataProc2Op::kSdiv, 0},    // sdiv x1, x2, x3
      {0x9ac32041, DataProc2Op::kLslv, 0},    // lsl x1, x2, x3
      {0x1ac32441, DataProc2Op::kLsrv, 0},    // lsr w1, w2, w3
      {0x9ac32841, DataProc2Op::kAsrv, 0},    // asr x1, x2, x3
      {0x1ac32c41, DataProc2Op::kRorv, 0},    // ror w1, w2, w3
      {0x1ac34041, DataProc2Op::kCrc32, 0},   // crc32b w1, w2, w3
      {0x1ac34441, DataProc2Op::kCrc32, 1},   // crc32h w1, w2, w3
      {0x1ac34841, DataProc2Op::kCrc32, 2},   // crc32w w1, w2, w3
      {0x9ac34c41, DataProc2Op::kCrc32, 3},   // crc32x w1, w2, x3
      {0x1ac35041, DataProc2Op::kCrc32c, 0},  // crc32cb w1, w2, w3
      {0x9ac35c41, DataProc2Op::kCrc32c, 3},  // crc32cx w1, w2, x3
  };
  for (auto t : kDp2) {
    auto a = DecodeAs<DataProc2Args>(t.insn, "DataProc2");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.crc_size_log2, t.crc_size_log2) << std::hex << t.insn;
  }
  EXPECT_EQ(DecodeName(0x1ac34c41), "Undefined");  // crc32x with sf=0

  struct {
    uint32_t insn;
    DataProc1Op op;
  } kDp1[] = {
      {0xdac00041, DataProc1Op::kRbit},   // rbit x1, x2
      {0x5ac00441, DataProc1Op::kRev16},  // rev16 w1, w2
      {0xdac00841, DataProc1Op::kRev32},  // rev32 x1, x2
      {0xdac00c41, DataProc1Op::kRev},    // rev x1, x2
      {0x5ac00841, DataProc1Op::kRev},    // rev w1, w2
      {0xdac01041, DataProc1Op::kClz},    // clz x1, x2
      {0x5ac01441, DataProc1Op::kCls},    // cls w1, w2
  };
  for (auto t : kDp1) {
    EXPECT_EQ(DecodeAs<DataProc1Args>(t.insn, "DataProc1").op, t.op) << std::hex << t.insn;
  }
  EXPECT_EQ(DecodeName(0x5ac00c41), "Undefined");  // rev with opc=11, sf=0
}

TEST(Arm64Decoder, UndefinedClasses) {
  EXPECT_EQ(DecodeName(0x00000000), "Undefined");  // udf #0
  EXPECT_EQ(DecodeName(0x1ee22820), "Undefined");  // fadd h0, h1, h2 (FEAT_FP16)
  EXPECT_EQ(DecodeName(0x04a03020), "Undefined");  // SVE
}

TEST(Arm64Decoder, FpSimdLoadStore) {
  auto i = DecodeAs<LoadStoreImmArgs>(0x3d400000, "LoadStoreImm");  // ldr b0, [x0]
  EXPECT_EQ(i.op, MemOp::kLoadFp);
  EXPECT_EQ(i.size_log2, 0);
  i = DecodeAs<LoadStoreImmArgs>(0x3dc00841, "LoadStoreImm");  // ldr q1, [x2, #32]
  EXPECT_EQ(i.op, MemOp::kLoadFp);
  EXPECT_EQ(i.size_log2, 4);
  EXPECT_EQ(i.offset, 32);
  i = DecodeAs<LoadStoreImmArgs>(0xfc1f8fe3, "LoadStoreImm");  // str d3, [sp, #-8]!
  EXPECT_EQ(i.op, MemOp::kStoreFp);
  EXPECT_EQ(i.size_log2, 3);
  EXPECT_EQ(i.mode, IndexMode::kPreIndex);
  EXPECT_EQ(i.offset, -8);
  auto p = DecodeAs<LoadStorePairArgs>(0xacc214c4, "LoadStorePair");  // ldp q4, q5, [x6], #64
  EXPECT_TRUE(p.fp);
  EXPECT_TRUE(p.load);
  EXPECT_EQ(p.size_log2, 4);
  EXPECT_EQ(p.offset, 64);
  p = DecodeAs<LoadStorePairArgs>(0x2d00a127, "LoadStorePair");  // stp s7, s8, [x9, #4]
  EXPECT_TRUE(p.fp);
  EXPECT_EQ(p.size_log2, 2);
  EXPECT_EQ(p.offset, 4);
  auto r = DecodeAs<LoadStoreRegArgs>(0x3cec796a, "LoadStoreReg");  // ldr q10, [x11, x12, lsl #4]
  EXPECT_EQ(r.op, MemOp::kLoadFp);
  EXPECT_EQ(r.size_log2, 4);
  EXPECT_EQ(r.shift, 4);
  auto l = DecodeAs<LoadLiteralArgs>(0x5c00008d, "LoadLiteral");  // ldr d13, .+16
  EXPECT_EQ(l.op, MemOp::kLoadFp);
  EXPECT_EQ(l.size_log2, 3);
  EXPECT_EQ(l.offset, 16);

  auto st = DecodeAs<SimdStructArgs>(0x4c407020, "SimdStruct");  // ld1 {v0.16b}, [x1]
  EXPECT_TRUE(st.load);
  EXPECT_FALSE(st.single);
  EXPECT_TRUE(st.q);
  EXPECT_EQ(st.selem, 1);
  EXPECT_EQ(st.rpt, 1);
  EXPECT_FALSE(st.post_index);
  st = DecodeAs<SimdStructArgs>(0x4cdfa820, "SimdStruct");  // ld1 {v0.4s, v1.4s}, [x1], #32
  EXPECT_EQ(st.rpt, 2);
  EXPECT_EQ(st.size_log2, 2);
  EXPECT_TRUE(st.post_index);
  EXPECT_EQ(st.rm, kRegZR);
  st = DecodeAs<SimdStructArgs>(0x4c830444, "SimdStruct");  // st4 {v4.8h-v7.8h}, [x2], x3
  EXPECT_FALSE(st.load);
  EXPECT_EQ(st.selem, 4);
  EXPECT_EQ(st.size_log2, 1);
  EXPECT_EQ(st.rt, 4);
  EXPECT_EQ(st.rm, 3);
  st = DecodeAs<SimdStructArgs>(0x4d409082, "SimdStruct");  // ld1 {v2.s}[3], [x4]
  EXPECT_TRUE(st.single);
  EXPECT_EQ(st.size_log2, 2);
  EXPECT_EQ(st.index, 3);
  st = DecodeAs<SimdStructArgs>(0x4d40eca1, "SimdStruct");  // ld3r {v1.2d-v3.2d}, [x5]
  EXPECT_TRUE(st.replicate);
  EXPECT_EQ(st.selem, 3);
  EXPECT_EQ(st.size_log2, 3);
}

TEST(Arm64Decoder, Simd) {
  struct {
    uint32_t insn;
    VecOp op;
    bool q, scalar;
    uint8_t size, imm, imm2;
  } kCases[] = {
      {0x4ea28420, VecOp::kAdd, true, false, 2, 0, 0},           // add v0.4s, v1.4s, v2.4s
      {0x5ee28420, VecOp::kAdd, false, true, 3, 0, 0},           // add d0, d1, d2
      {0x6e228c20, VecOp::kCmeq, true, false, 0, 0, 0},          // cmeq v0.16b, v1.16b, v2.16b
      {0x6e623c20, VecOp::kCmhs, true, false, 1, 0, 0},          // cmhs v0.8h, ...
      {0x6e22a420, VecOp::kUmaxp, true, false, 0, 0, 0},         // umaxp v0.16b, ...
      {0x6ea21c20, VecOp::kBit, true, false, 0, 0, 0},           // bit v0.16b, ...
      {0x7e220c20, VecOp::kUqadd, false, true, 0, 0, 0},         // uqadd b0, b1, b2
      {0x4e209820, VecOp::kCmeq0, true, false, 0, 0, 0},         // cmeq v0.16b, v1.16b, #0
      {0x0e205820, VecOp::kCnt, false, false, 0, 0, 0},          // cnt v0.8b, v1.8b
      {0x4e212820, VecOp::kXtn, true, false, 0, 0, 0},           // xtn2 v0.16b, v1.8h
      {0x4ea00820, VecOp::kRev64, true, false, 2, 0, 0},         // rev64 v0.4s, v1.4s
      {0x4f435420, VecOp::kShl, true, false, 3, 3, 0},           // shl v0.2d, v1.2d, #3
      {0x7f400420, VecOp::kUshr, true, true, 3, 64, 0},          // ushr d0, d1, #64
      {0x0f0c8420, VecOp::kShrn, false, false, 0, 4, 0},         // shrn v0.8b, v1.8h, #4
      {0x4f10a420, VecOp::kSshll, true, false, 1, 0, 0},         // sxtl2 v0.4s, v1.8h
      {0x6ea21020, VecOp::kUaddw, true, false, 2, 0, 0},         // uaddw2 v0.2d, v1.2d, v2.4s
      {0x0e624020, VecOp::kAddhn, false, false, 1, 0, 0},        // addhn v0.4h, v1.4s, v2.4s
      {0x2ea2c020, VecOp::kUmull, false, false, 2, 0, 0},        // umull v0.2d, v1.2s, v2.2s
      {0x4e31b820, VecOp::kAddv, true, false, 0, 0, 0},          // addv b0, v1.16b
      {0x6eb1a820, VecOp::kUminv, true, false, 2, 0, 0},         // uminv s0, v1.4s
      {0x4e020c20, VecOp::kDupGeneral, true, false, 1, 0, 0},    // dup v0.8h, w1
      {0x4e1c0420, VecOp::kDupElement, true, false, 2, 3, 0},    // dup v0.4s, v1.s[3]
      {0x5e1f0420, VecOp::kDupElement, true, true, 0, 15, 0},    // mov b0, v1.b[15]
      {0x4e0c1c40, VecOp::kInsGeneral, true, false, 2, 1, 0},    // mov v0.s[1], w2
      {0x6e1e2420, VecOp::kInsElement, true, false, 1, 7, 2},    // mov v0.h[7], v1.h[2]
      {0x0e0e3c20, VecOp::kUmov, false, false, 1, 3, 0},         // umov w0, v1.h[3]
      {0x4e183c20, VecOp::kUmov, true, false, 3, 1, 0},          // mov x0, v1.d[1]
      {0x4e0c2c20, VecOp::kSmov, true, false, 2, 1, 0},          // smov x0, v1.s[1]
      {0x4e823820, VecOp::kZip1, true, false, 2, 0, 0},          // zip1 v0.4s, ...
      {0x0e025820, VecOp::kUzp2, false, false, 0, 0, 0},         // uzp2 v0.8b, ...
      {0x4ec22820, VecOp::kTrn1, true, false, 3, 0, 0},          // trn1 v0.2d, ...
      {0x6e023820, VecOp::kExt, true, false, 0, 7, 0},           // ext v0.16b, ..., #7
      {0x4e032020, VecOp::kTbl, true, false, 0, 2, 0},           // tbl v0.16b, {v1, v2}, v3
      {0x0e021020, VecOp::kTbx, false, false, 0, 1, 0},          // tbx v0.8b, {v1}, v2
      {0x5ef1b820, VecOp::kAddp, true, true, 3, 0, 0},           // addp d0, v1.2d
      {0x1e204020, VecOp::kFmovReg, false, true, 2, 0, 0},       // fmov s0, s1
      {0x9e660041, VecOp::kFmovToGeneral, false, true, 3, 0, 0}, // fmov x1, d2
      {0x9eaf0083, VecOp::kFmovFromGeneral, false, true, 3, 1, 0},  // fmov v3.d[1], x4
      {0x1e2600c5, VecOp::kFmovToGeneral, false, true, 2, 0, 0},    // fmov w5, s6
      {0x1e60c020, VecOp::kFabs, false, true, 3, 0, 0},             // fabs d0, d1
      {0x1e221c20, VecOp::kFcsel, false, true, 2, 1, 0},            // fcsel s0, s1, s2, ne
  };
  for (auto t : kCases) {
    auto a = DecodeAs<SimdArgs>(t.insn, "Simd");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.size, t.size) << std::hex << t.insn;
    EXPECT_EQ(a.imm, t.imm) << std::hex << t.insn;
    EXPECT_EQ(a.imm2, t.imm2) << std::hex << t.insn;
    EXPECT_EQ(a.scalar, t.scalar) << std::hex << t.insn;
    if (!t.scalar) {
      EXPECT_EQ(a.q, t.q) << std::hex << t.insn;
    }
  }

  struct {
    uint32_t insn;
    VecOp op;
    uint64_t imm64;
  } kImms[] = {
      {0x4f02e420, VecOp::kMovi, 0x4141414141414141},     // movi v0.16b, #0x41
      {0x6f05e541, VecOp::kMovi, 0xff00ff00ff00ff00},     // movi v1.2d, #0xff00ff00ff00ff00
      {0x6f002642, VecOp::kMovi, 0xffffedffffffedff},     // mvni v2.4s, #0x12, lsl #8
      {0x4f00b4e3, VecOp::kOrrImm, 0x0700070007000700},   // orr v3.8h, #0x7, lsl #8
      {0x2f0717e4, VecOp::kBicImm, 0x000000ff000000ff},   // bic v4.2s, #0xff
      {0x4f04f405, VecOp::kMovi, 0xc0000000c0000000},     // fmov v5.4s, #-2.0
      {0x1e6f1007, VecOp::kFmovImm, 0x3ff8000000000000},  // fmov d7, #1.5
  };
  for (auto t : kImms) {
    auto a = DecodeAs<SimdArgs>(t.insn, "Simd");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.imm64, t.imm64) << std::hex << t.insn;
  }

  EXPECT_EQ(DecodeName(0x0ee28420), "Undefined");  // add v0.1d (size 3 with Q=0)
  EXPECT_EQ(DecodeName(0x4ef1b820), "Undefined");  // addv with 64-bit lanes (reserved)
  EXPECT_EQ(DecodeAs<SimdArgs>(0x4ee0b820, "Simd").op, VecOp::kAbs);  // abs v0.2d, v1.2d

  // Outside the implemented profile.
  for (uint32_t insn : {
           0x4e421420u,  // fadd v0.8h (FEAT_FP16)
           0x4e829420u,  // sdot (FEAT_DotProd)
           0xce628020u,  // sha512h (FEAT_SHA512)
           0x1e7e0020u,  // fjcvtzs (FEAT_JSCVT)
           0x6e828420u,  // sqrdmlah (FEAT_RDM)
           0x6e82cc20u,  // fcmla (FEAT_FCMA)
           0x1e284020u,  // frint32z (FEAT_FRINTTS)
           0x0e22ec20u,  // fmlal (FEAT_FHM)
           0x0ea16820u,  // bfcvtn (FEAT_BF16)
       }) {
    EXPECT_EQ(DecodeName(insn), "Undefined") << std::hex << insn;
  }
}

TEST(Arm64Decoder, SimdFpAndCrypto) {
  struct {
    uint32_t insn;
    VecOp op;
    bool q, scalar;
    uint8_t size, imm, imm2;
    uint64_t imm64;
    bool indexed;
  } kCases[] = {
      {0x1e222820, VecOp::kFadd, false, true, 2, 0, 0, 0, false},       // fadd s0, s1, s2
      {0x1f420c20, VecOp::kFmadd, false, true, 3, 3, 0, 0, false},      // fmadd d0, d1, d2, d3
      {0x1f269ca4, VecOp::kFnmsub, false, true, 2, 7, 0, 0, false},     // fnmsub s4, s5, s6, s7
      {0x1e602038, VecOp::kFcmp, false, true, 3, 3, 0, 0, false},       // fcmpe d1, #0.0
      {0x1e222020, VecOp::kFcmp, false, true, 2, 0, 0, 0, false},       // fcmp s1, s2
      {0x1e221435, VecOp::kFccmp, false, true, 2, 1, 5, 1, false},      // fccmpe s1, s2, #5, ne
      {0x1e23c020, VecOp::kFcvt, false, true, 1, 2, 0, 0, false},       // fcvt h0, s1
      {0x1ee2c020, VecOp::kFcvt, false, true, 3, 1, 0, 0, false},       // fcvt d0, h1
      {0x1e780020, VecOp::kFcvtToGeneral, false, true, 3, kFpRoundZero, 0, 0, false},  // fcvtzs w0, d1
      {0x9e250062, VecOp::kFcvtToGeneral, false, true, 2, kFpRoundTieAway,
       kFpIntUnsigned | kFpInt64, 0, false},                                             // fcvtau x2, s3
      {0x9e620020, VecOp::kGeneralToFp, false, true, 3, 0, kFpInt64, 0, false},          // scvtf d0, x1
      {0x1e03c020, VecOp::kGeneralToFp, false, true, 2, 0, kFpIntUnsigned, 16, false},   // ucvtf s0, w1, #16
      {0x9e59f420, VecOp::kFcvtToGeneral, false, true, 3, kFpRoundZero,
       kFpIntUnsigned | kFpInt64, 3, false},                                             // fcvtzu x0, d1, #3
      {0x1e61c020, VecOp::kFsqrt, false, true, 3, 0, 0, 0, false},                       // fsqrt d0, d1
      {0x1e274020, VecOp::kFrint, false, true, 2, kFpRoundFpcr, 1, 0, false},            // frintx s0, s1
      {0x1e664020, VecOp::kFrint, false, true, 3, kFpRoundTieAway, 0, 0, false},         // frinta d0, d1
      {0x1e228820, VecOp::kFnmul, false, true, 2, 0, 0, 0, false},       // fnmul s0, s1, s2
      {0x1e626820, VecOp::kFmaxnm, false, true, 3, 0, 0, 0, false},      // fmaxnm d0, d1, d2
      {0x4e22d420, VecOp::kFadd, true, false, 2, 0, 0, 0, false},        // fadd v0.4s, ...
      {0x4e62cc20, VecOp::kFmla, true, false, 3, 0, 0, 0, false},        // fmla v0.2d, ...
      {0x4fa21820, VecOp::kFmla, true, false, 2, 3, 0, 0, true},         // fmla v0.4s, v1.4s, v2.s[3]
      {0x5fc29820, VecOp::kFmul, false, true, 3, 1, 0, 0, true},         // fmul d0, d1, v2.d[1]
      {0x0ea0c820, VecOp::kFcmgt0, false, false, 2, 0, 0, 0, false},     // fcmgt v0.2s, v1.2s, #0.0
      {0x4f3bfc20, VecOp::kFcvtToInt, true, false, 2, kFpRoundZero, 0, 5, false},  // fcvtzs v0.4s, v1.4s, #5
      {0x5e61d820, VecOp::kIntToFp, false, true, 3, 0, 0, 0, false},     // scvtf d0, d1
      {0x5ea1d820, VecOp::kFrecpe, false, true, 2, 0, 0, 0, false},      // frecpe s0, s1
      {0x5ee1f820, VecOp::kFrecpx, false, true, 3, 0, 0, 0, false},      // frecpx d0, d1
      {0x4ea2fc20, VecOp::kFrsqrts, true, false, 2, 0, 0, 0, false},     // frsqrts v0.4s, ...
      {0x7e30d820, VecOp::kFaddp, false, true, 2, 0, 0, 0, false},       // faddp s0, v1.2s
      {0x6e62c420, VecOp::kFmaxnmp, true, false, 3, 0, 0, 0, false},     // fmaxnmp v0.2d, ...
      {0x6e30f820, VecOp::kFmaxv, true, false, 2, 0, 0, 0, false},       // fmaxv s0, v1.4s
      {0x0e216820, VecOp::kFcvtn, false, false, 1, 0, 0, 0, false},      // fcvtn v0.4h, v1.4s
      {0x4e616820, VecOp::kFcvtn, true, false, 2, 0, 0, 0, false},       // fcvtn2 v0.4s, v1.2d
      {0x4e617820, VecOp::kFcvtl, true, false, 2, 0, 0, 0, false},       // fcvtl2 v0.2d, v1.4s
      {0x7e616820, VecOp::kFcvtxn, false, true, 2, 0, 0, 0, false},      // fcvtxn s0, d1
      {0x4e219820, VecOp::kFrint, true, false, 2, kFpRoundNegInf, 0, 0, false},  // frintm v0.4s, v1.4s
      {0x0ea1c820, VecOp::kUrecpe, false, false, 2, 0, 0, 0, false},     // urecpe v0.2s, v1.2s
      {0x4f72c820, VecOp::kSqdmulh, true, false, 1, 7, 0, 0, true},      // sqdmulh v0.8h, v1.8h, v2.h[7]
      {0x7ea2b420, VecOp::kSqrdmulh, false, true, 2, 0, 0, 0, false},    // sqrdmulh s0, s1, s2
      {0x4fa28020, VecOp::kMul, true, false, 2, 1, 0, 0, true},          // mul v0.4s, v1.4s, v2.s[1]
      {0x6f722020, VecOp::kUmlal, true, false, 1, 3, 0, 0, true},        // umlal2 v0.4s, v1.8h, v2.h[3]
      {0x5fa2b820, VecOp::kSqdmull, false, true, 2, 3, 0, 0, true},      // sqdmull d0, s1, v2.s[3]
      {0x0e629020, VecOp::kSqdmlal, false, false, 1, 0, 0, 0, false},    // sqdmlal v0.4s, v1.4h, v2.4h
      {0x0e22e020, VecOp::kPmull, false, false, 0, 0, 0, 0, false},      // pmull v0.8h, v1.8b, v2.8b
      {0x4ee2e020, VecOp::kPmull, true, false, 3, 0, 0, 0, false},       // pmull2 v0.1q, v1.2d, v2.2d
      {0x6e229c20, VecOp::kPmul, true, false, 0, 0, 0, 0, false},        // pmul v0.16b, ...
      {0x4ea24c20, VecOp::kSqshl, true, false, 2, 0, 0, 0, false},       // sqshl v0.4s, ...
      {0x7e225c20, VecOp::kUqrshl, false, true, 0, 0, 0, 0, false},      // uqrshl b0, b1, b2
      {0x5ee25420, VecOp::kSrshl, false, true, 3, 0, 0, 0, false},       // srshl d0, d1, d2
      {0x5e607820, VecOp::kSqabs, false, true, 1, 0, 0, 0, false},       // sqabs h0, h1
      {0x4ee03820, VecOp::kSuqadd, true, false, 3, 0, 0, 0, false},      // suqadd v0.2d, v1.2d
      {0x5ea14820, VecOp::kSqxtn, false, true, 2, 0, 0, 0, false},       // sqxtn s0, d1
      {0x6e212820, VecOp::kSqxtun, true, false, 0, 0, 0, 0, false},      // sqxtun2 v0.16b, v1.8h
      {0x5f1d9420, VecOp::kSqshrn, false, true, 1, 3, 0, 0, false},      // sqshrn h0, s1, #3
      {0x6f198c20, VecOp::kSqrshrun, true, false, 1, 7, 0, 0, false},    // sqrshrun2 v0.8h, v1.4s, #7
      {0x6f3f7420, VecOp::kUqshlImm, true, false, 2, 31, 0, 0, false},   // uqshl v0.4s, v1.4s, #31
      {0x7f0a6420, VecOp::kSqshlu, false, true, 0, 2, 0, 0, false},      // sqshlu b0, b1, #2
      {0x4e284820, VecOp::kAese, true, false, 0, 0, 0, 0, false},        // aese v0.16b, v1.16b
      {0x4e287862, VecOp::kAesimc, true, false, 0, 0, 0, 0, false},      // aesimc v2.16b, v3.16b
      {0x5e020020, VecOp::kSha1c, true, false, 0, 0, 0, 0, false},       // sha1c q0, s1, v2.4s
      {0x5e280820, VecOp::kSha1h, true, false, 0, 0, 0, 0, false},       // sha1h s0, s1
      {0x5e026020, VecOp::kSha256su1, true, false, 0, 0, 0, 0, false},   // sha256su1 v0.4s, ...
      {0x5e282820, VecOp::kSha256su0, true, false, 0, 0, 0, 0, false},   // sha256su0 v0.4s, v1.4s
  };
  for (auto t : kCases) {
    auto a = DecodeAs<SimdArgs>(t.insn, "Simd");
    EXPECT_EQ(a.op, t.op) << std::hex << t.insn;
    EXPECT_EQ(a.size, t.size) << std::hex << t.insn;
    EXPECT_EQ(a.imm, t.imm) << std::hex << t.insn;
    EXPECT_EQ(a.imm2, t.imm2) << std::hex << t.insn;
    EXPECT_EQ(a.imm64, t.imm64) << std::hex << t.insn;
    EXPECT_EQ(a.scalar, t.scalar) << std::hex << t.insn;
    EXPECT_EQ(a.indexed, t.indexed) << std::hex << t.insn;
    if (!t.scalar) {
      EXPECT_EQ(a.q, t.q) << std::hex << t.insn;
    }
  }
  // Register fields of the by-element forms.
  auto e = DecodeAs<SimdArgs>(0x4f72c820, "Simd");  // sqdmulh v0.8h, v1.8h, v2.h[7]: Rm is 4 bits
  EXPECT_EQ(e.rm, 2);
  e = DecodeAs<SimdArgs>(0x1f420c20, "Simd");  // fmadd d0, d1, d2, d3
  EXPECT_EQ(e.rn, 1);
  EXPECT_EQ(e.rm, 2);
}

// The decoded bitmask immediate must match the definition for every valid
// logical-immediate encoding: an element of esize bits holding (S+1) ones
// rotated right by R, replicated.
TEST(Arm64Decoder, BitMasksExhaustive) {
  std::set<uint64_t> distinct;
  for (uint32_t n = 0; n < 2; n++) {
    for (uint32_t imms = 0; imms < 64; imms++) {
      for (uint32_t immr = 0; immr < 64; immr++) {
        uint64_t wmask, tmask;
        bool ok = Decoder<Recorder>::DecodeBitMasks(n, imms, immr, true, 64, &wmask, &tmask);
        unsigned esize = n ? 64 : 0;
        if (!n) {
          for (unsigned e = 32; e >= 2; e /= 2) {
            if ((imms & e) == 0) {
              esize = e;
              break;
            }
          }
        }
        bool expect_ok = esize != 0 && (imms & (esize - 1)) != esize - 1;
        ASSERT_EQ(ok, expect_ok) << n << " " << imms << " " << immr;
        if (!ok) {
          continue;
        }
        distinct.insert(wmask);
        unsigned s = imms & (esize - 1), r = immr & (esize - 1);
        uint64_t expected = 0;
        for (unsigned bit = 0; bit < 64; bit++) {
          unsigned pos = bit % esize;  // position within element after rotation
          unsigned src = (pos + r) % esize;
          if (src <= s) {
            expected |= uint64_t{1} << bit;
          }
        }
        ASSERT_EQ(wmask, expected) << n << " " << imms << " " << immr;
      }
    }
  }
  EXPECT_EQ(distinct.size(), 5334u);  // the well-known count of distinct 64-bit logical immediates
}

}  // namespace
}  // namespace berberis::arm64
