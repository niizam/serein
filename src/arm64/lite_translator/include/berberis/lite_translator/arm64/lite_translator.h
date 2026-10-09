// ARM64 → x86-64 lite translator (docs/jit.md): a decoder consumer, like
// arm64::Interpreter, that emits one x86-64 template per guest instruction.
// Guest state stays in ThreadState (rbp); instructions without a template
// make the region end before them (the interpreter runs them).

#ifndef BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATOR_H_
#define BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATOR_H_

#include <cstdint>
#include <vector>

#include "berberis/assembler/machine_code.h"
#include "berberis/assembler/x86_64.h"
#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/runtime_primitives/arm64/profile.h"

namespace berberis::arm64 {

class LiteTranslator {
 public:
  using Assembler = x86_64::Assembler;
  using Register = Assembler::Register;
  using Condition = Assembler::Condition;
  using Operand = Assembler::Operand;

  explicit LiteTranslator(MachineCode* machine_code) : as_(machine_code) {}

  // ---- Region driver interface ----

  void StartInsn(GuestAddr pc);
  // False if the last instruction has no template; then no code was emitted
  // for it.
  bool success() const { return success_; }
  // True after an instruction that left the region (branches).
  bool region_end() const { return region_end_; }
  // Falls through to the guest code at pc.
  void ExitRegion(GuestAddr pc);
  void Finalize() { as_.Finalize(); }

  // ---- Decoder consumer interface ----

  void Undefined() { Fail(); }
  void Nop() {}
  void PcRel(const PcRelArgs& args);
  void AddSubImm(const AddSubImmArgs& args);
  void LogicalImm(const LogicalImmArgs& args);
  void MoveWide(const MoveWideArgs& args);
  void Bitfield(const BitfieldArgs& args);
  void Extract(const ExtractArgs& args);
  void CondBranch(const CondBranchArgs& args);
  void BranchImm(const BranchImmArgs& args);
  void BranchReg(const BranchRegArgs& args);
  void CompareBranch(const CompareBranchArgs& args);
  void TestBranch(const TestBranchArgs& args);
  void Svc(const ExceptionArgs& args);
  void Brk(const ExceptionArgs&) { Fail(); }
  void Barrier(const BarrierArgs& args);
  void SystemRegister(const SystemRegisterArgs& args);
  void CacheMaintenance(const CacheOpArgs& args);
  void LoadLiteral(const LoadLiteralArgs& args);
  void LoadStoreImm(const LoadStoreImmArgs& args);
  void LoadStoreReg(const LoadStoreRegArgs& args);
  void LoadStorePair(const LoadStorePairArgs& args);
  void Ordered(const OrderedArgs& args);
  void Atomic(const AtomicArgs& args);
  void Simd(const SimdArgs& args);
  void SimdStruct(const SimdStructArgs& args);
  void LogicalShifted(const LogicalShiftedArgs& args);
  void AddSubShifted(const AddSubShiftedArgs& args);
  void AddSubExtended(const AddSubExtendedArgs& args);
  void AddSubCarry(const AddSubCarryArgs& args);
  void CondCompare(const CondCompareArgs& args);
  void CondSelect(const CondSelectArgs& args);
  void DataProc3(const DataProc3Args& args);
  void DataProc2(const DataProc2Args& args);
  void DataProc1(const DataProc1Args& args);

 private:
  void Fail();

  // SIMD&FP templates (lite_translator_simd.cc). Return false, without
  // emitting anything, for forms without one.
  bool TrySimdTemplate(const SimdArgs& args);
  bool TrySimdFpArith(const SimdArgs& args);
  bool TrySimdCopy(const SimdArgs& args);
  bool TrySimdStruct(const SimdStructArgs& args);
  // Integer SIMD (lite_translator_simd_int.cc).
  bool TrySimdPermute(const SimdArgs& args);
  bool TrySimdIntLane(const SimdArgs& args);
  bool TrySimdWiden(const SimdArgs& args);
  // FP min/max, compare, select, convert to integer (lite_translator_fp.cc).
  bool TrySimdFpMisc(const SimdArgs& args);
  // Branches to an out-of-line interpreter call unless FPCR has its
  // defaults; returns the label where the template's result is complete.
  Assembler::Label* EmitFpcrGuard(const SimdArgs& args, Assembler::Label** slow);
  // Branches to an out-of-line interpreter call for this instruction if the
  // host can't produce Arm's result (FPCR not default, FPSR.IXC not yet set,
  // host MXCSR not default). Returns the label to bind where the template's
  // result is complete (the slow path resumes there).
  Assembler::Label* EmitFpGuards(const SimdArgs& args, Assembler::Label** slow);
  // What a tiny or zero result lane (lowest binade or below) means for an
  // operation: whether the host's result and flags may differ from Arm's
  // (FPSR.UFC is set only for an inexact tiny result).
  enum class TinyResult {
    kExact,               // FADD/FSUB: tiny and zero sums are exact
    kExactIfOperandZero,  // FMUL: exact if an operand lane is zero
    kSlow,                // everything else: take the slow path
  };
  // Jumps to `slow` if any of the first `lanes` FP lanes of `result` (element
  // size log2 `size`) is infinite or NaN, or tiny or zero as `tiny` says.
  // For kExactIfOperandZero the operands are in xmm1 and xmm6.
  void EmitFpResultCheck(Assembler::XMMRegister result, uint8_t size, unsigned lanes,
                         TinyResult tiny, Assembler::Label* slow);
  // Zeroes what a write of this form leaves zero (scalar: all but lane 0;
  // 64-bit vector: the upper half), then stores to Vd.
  void StoreVResult(Assembler::XMMRegister value, const SimdArgs& args);

  // Runs the interpreter's semantics for this decoded instruction from the
  // generated code (ExecuteDecoded); leaves the region if it raised an
  // exception. For instructions without a template that don't branch.
  template <typename Args>
  void CallInterpreter(const Args& args);
  // With the profile on (profile.h), counts executions of this point for
  // the instruction at pc (default: the current one). Clobbers r11.
  void CountForProfile(ProfileKind kind, GuestAddr pc = 0);

  // Guest registers (kRegZR reads as 0, writes are dropped; kRegSP is SP).
  void LoadReg(Register dst, uint8_t reg, bool sf);
  void StoreReg(uint8_t reg, Register src, bool sf);
  void ShiftReg(Register reg, bool sf, Shift shift, uint8_t amount);
  void ExtendReg(Register reg, Extend ext, uint8_t shift);

  // NZCV from the host flags of the last x86 add/sub/logical op. inverted_carry:
  // x86 CF is a borrow (sub), the inverse of Arm's C.
  void StoreFlags(bool inverted_carry);
  void StoreNzcvConstant(uint8_t nzcv);
  // Loads the guest NZCV into the host flags (clobbers rax and r11) and
  // returns the x86 condition equivalent to cond.
  Condition LoadFlagsForCond(Cond cond);
  // x86 add/sub of `src` into `dst`; set_flags stores NZCV.
  void EmitAddSub(bool sf, bool sub, bool set_flags, Register dst, Register src);

  // Memory: `addr` gets Top Byte Ignore applied; each access is a recovery point.
  void ApplyTbi(Register addr);
  // rdx = the address in Xn (TBI applied) of an atomic access of `size`
  // bytes; misaligned addresses run the instruction in the interpreter,
  // which raises SIGBUS (lite_translator_atomic.cc).
  void EmitAtomicAddress(uint8_t rn, unsigned size);
  // rax = rax zero-extended from 1 << size_log2 bytes.
  void ZeroExtendRax(uint8_t size_log2);
  bool EmitMemAccess(MemOp op, uint8_t size_log2, uint8_t rt, Register addr);
  void RecoveryPoint();

  void ExitRegionTo(GuestAddr target);

  Assembler as_;
  GuestAddr pc_ = 0;
  uint32_t insn_start_ = 0;
  bool success_ = true;
  bool region_end_ = false;
  // Exits bound at the end of the region (EmitRecoveryCode). On the heap:
  // translation may run on a 16 KiB host stack (GetStackSizeForTranslation;
  // a vfork child translates on its GuestThread's stack).
  struct Recovery {
    Assembler::Label* label;
    GuestAddr pc;
  };
  // Host faults at recovery points: leave with the instruction's PC.
  std::vector<Recovery> recoveries_;
  // Slow paths: the instruction runs in the interpreter instead (addresses
  // the host can't fault precisely).
  std::vector<Recovery> interpret_paths_;
  // Interpreter calls that raised an exception: the guest handler may
  // already have run and moved the PC, so leave with insn_addr as it is.
  std::vector<Assembler::Label*> raised_exits_;
  // Out-of-line interpreter calls for SIMD templates' slow paths.
  struct SimdSlowPath {
    Assembler::Label* label;
    Assembler::Label* resume;
    const SimdArgs* args;
    GuestAddr pc;
  };
  std::vector<SimdSlowPath> simd_slow_paths_;

 public:
  void EmitRecoveryCode();

};

}  // namespace berberis::arm64

#endif  // BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATOR_H_
