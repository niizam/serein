#include "berberis/lite_translator/arm64/flags_liveness.h"

#include <cstdint>
#include <cstring>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_os_primitives/guest_map_shadow.h"
#include "berberis/guest_state/guest_addr.h"

namespace berberis::arm64 {

namespace {

// What one instruction does with NZCV, for FlagsDeadAt.
class FlagsUse {
 public:
  enum class Kind {
    kNone,      // neither reads nor writes: go on
    kRead,      // may read (or is unknown): live
    kWrite,     // writes all four flags first: dead
    kEnd,       // call or return: dead
    kJump,      // B: continue at the target
    kCondJump,  // CBZ/CBNZ/TBZ/TBNZ: both the target and the next insn
  };
  Kind kind = Kind::kNone;
  int64_t offset = 0;

  void Undefined() { kind = Kind::kRead; }
  void Nop() {}
  void PcRel(const PcRelArgs&) {}
  void AddSubImm(const AddSubImmArgs& args) { SetIfFlags(args.set_flags); }
  void LogicalImm(const LogicalImmArgs& args) { SetIfFlags(args.op == LogicalOp::kAnds); }
  void MoveWide(const MoveWideArgs&) {}
  void Bitfield(const BitfieldArgs&) {}
  void Extract(const ExtractArgs&) {}
  void CondBranch(const CondBranchArgs&) { kind = Kind::kRead; }
  void BranchImm(const BranchImmArgs& args) {
    kind = args.link ? Kind::kEnd : Kind::kJump;
    offset = args.offset;
  }
  void BranchReg(const BranchRegArgs& args) {
    kind = args.op == BranchRegOp::kBr ? Kind::kRead : Kind::kEnd;
  }
  void CompareBranch(const CompareBranchArgs& args) {
    kind = Kind::kCondJump;
    offset = args.offset;
  }
  void TestBranch(const TestBranchArgs& args) {
    kind = Kind::kCondJump;
    offset = args.offset;
  }
  void Svc(const ExceptionArgs&) { kind = Kind::kRead; }  // signal handlers see NZCV
  void Brk(const ExceptionArgs&) { kind = Kind::kRead; }
  void Barrier(const BarrierArgs&) {}
  void SystemRegister(const SystemRegisterArgs& args) {
    if (args.reg == SysReg::kNzcv) {
      kind = args.read ? Kind::kRead : Kind::kWrite;
    }
  }
  void CacheMaintenance(const CacheOpArgs&) {}
  void LoadLiteral(const LoadLiteralArgs&) {}
  void LoadStoreImm(const LoadStoreImmArgs&) {}
  void LoadStoreReg(const LoadStoreRegArgs&) {}
  void LoadStorePair(const LoadStorePairArgs&) {}
  void Ordered(const OrderedArgs&) {}
  void Atomic(const AtomicArgs&) {}
  void Simd(const SimdArgs& args) {
    if (args.op == VecOp::kFcmp) {
      kind = Kind::kWrite;
    } else if (args.op == VecOp::kFccmp || args.op == VecOp::kFcsel) {
      kind = Kind::kRead;
    }
  }
  void SimdStruct(const SimdStructArgs&) {}
  void LogicalShifted(const LogicalShiftedArgs& args) { SetIfFlags(args.op == LogicalOp::kAnds); }
  void AddSubShifted(const AddSubShiftedArgs& args) { SetIfFlags(args.set_flags); }
  void AddSubExtended(const AddSubExtendedArgs& args) { SetIfFlags(args.set_flags); }
  void AddSubCarry(const AddSubCarryArgs&) { kind = Kind::kRead; }  // reads C
  void CondCompare(const CondCompareArgs&) { kind = Kind::kRead; }
  void CondSelect(const CondSelectArgs&) { kind = Kind::kRead; }
  void DataProc3(const DataProc3Args&) {}
  void DataProc2(const DataProc2Args&) {}
  void DataProc1(const DataProc1Args&) {}

 private:
  void SetIfFlags(bool sets) {
    if (sets) {
      kind = Kind::kWrite;
    }
  }
};

// Instructions examined over all paths of one query.
constexpr int kScanBudget = 32;

bool DeadAt(GuestAddr pc, int* budget) {
  GuestMapShadow* shadow = GuestMapShadow::GetInstance();
  while ((*budget)-- > 0) {
    if (!shadow->IsExecutable(pc, 4)) {
      return false;
    }
    uint32_t insn;
    memcpy(&insn, ToHostAddr<const void>(pc), sizeof(insn));
    FlagsUse use;
    Decoder<FlagsUse> decoder(&use);
    decoder.Decode(insn);
    switch (use.kind) {
      case FlagsUse::Kind::kNone:
        pc += 4;
        break;
      case FlagsUse::Kind::kRead:
        return false;
      case FlagsUse::Kind::kWrite:
      case FlagsUse::Kind::kEnd:
        return true;
      case FlagsUse::Kind::kJump:
        pc += use.offset;
        break;
      case FlagsUse::Kind::kCondJump:
        if (!DeadAt(pc + use.offset, budget)) {
          return false;
        }
        pc += 4;
        break;
    }
  }
  return false;
}

}  // namespace

bool FlagsDeadAt(GuestAddr pc) {
  int budget = kScanBudget;
  return DeadAt(pc, &budget);
}

}  // namespace berberis::arm64
