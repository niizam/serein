// ARM64 → x86-64 lite translator (docs/jit.md): a decoder consumer, like
// arm64::Interpreter, that emits one x86-64 template per guest instruction.
// Guest state lives in ThreadState (rbp), except that within a region up to
// five guest X registers are cached in callee-saved host registers (the
// register cache below). Instructions without a template call the
// interpreter or end the region.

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

// Optimisations that can be turned off for debugging (docs/jit.md): the
// property debug.berberis.lite_opts (device) or BERBERIS_LITE_OPTS (host),
// comma-separated: nog (no GPR cache), nov (no V cache), nosb (regions end
// at conditional branches), nof (flags not reused from host EFLAGS), nofg
// (FP guards on every instruction), nolf (NZCV always stored, even when
// dead: no lazy flags).
struct LiteOptions {
  bool gpr_cache = true;
  bool v_cache = true;
  bool superblocks = true;
  bool host_flags = true;
  bool region_fp_guards = true;
  bool region_loops = true;      // noloop: branches to the region start exit
  bool cb_superblocks = true;    // nocb: CBZ/CBNZ/TBZ/TBNZ end the region
  bool lazy_flags = true;        // nolf: always store NZCV
};
const LiteOptions& GetLiteOptions();

class LiteTranslator {
 public:
  using Assembler = x86_64::Assembler;
  using Register = Assembler::Register;
  using Condition = Assembler::Condition;
  using Operand = Assembler::Operand;

  explicit LiteTranslator(MachineCode* machine_code) : as_(machine_code) {}

  // The register cache's state at a point of the generated code (see
  // "Register cache" below).
  struct RegCache {
    static constexpr int kSlots = 7;
    int8_t guest[kSlots] = {-1, -1, -1, -1, -1, -1, -1};  // cached guest register, or -1
    bool dirty[kSlots] = {};
    static constexpr int kVSlots = 7;
    int8_t vguest[kVSlots] = {-1, -1, -1, -1, -1, -1, -1};
    bool vdirty[kVSlots] = {};
  };

  // Loops within a region (docs/jit.md): the cache at the branches back to
  // the region start, recorded by a first translation; a second
  // translation starts with exactly that cache loaded, so those branches
  // can jump to the loop head keeping every register in place.
  struct LoopPlan {
    bool has_backedge = false;
    bool conflict = false;  // back-edges disagree on the mapping
    RegCache head;
  };

  // ---- Region driver interface ----

  // At most this many instructions per region.
  static constexpr int kMaxRegionInsns = 256;

  // Once, before the first instruction; instructions from end on aren't
  // translated in this region. With a plan, the region starts by loading
  // the plan's registers and branches back to the start keep them.
  void BeginRegion(GuestAddr start, GuestAddr end, const LoopPlan* plan);
  // What this translation saw at branches back to the region start.
  const LoopPlan& recorded_loop_plan() const { return recorded_plan_; }

  void StartInsn(GuestAddr pc);
  // False if the last instruction has no template; then no code was emitted
  // for it.
  bool success() const { return success_; }
  // True after an instruction that left the region (unconditional
  // branches; conditional ones exit out of line and the region continues).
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
  bool TrySimdFpConvert(const SimdArgs& args);
  bool TrySimdTable(const SimdArgs& args);
  // Branches to an out-of-line interpreter call unless FPCR has its
  // defaults; returns the label where the template's result is complete.
  Assembler::Label* EmitFpcrGuard(const SimdArgs& args, Assembler::Label** slow);
  // Returns a slow path label for this instruction (an out-of-line
  // interpreter call that resumes after the template; bind the returned
  // label with BindResume where the template's result is complete), and
  // checks once per region that the host can produce Arm's results: FPCR at
  // its defaults, FPSR.IXC already set, host MXCSR at its defaults. Those
  // only change through interpreter calls (after which the next FP
  // instruction checks again); if the check fails, this instruction runs in
  // the interpreter and execution leaves the region after it.
  Assembler::Label* EmitFpGuards(const SimdArgs& args, Assembler::Label** slow);
  // What a tiny or zero result lane (lowest binade or below) means for an
  // operation: whether the host's result and flags may differ from Arm's
  // (FPSR.UFC is set only for an inexact tiny result).
  enum class TinyResult {
    kExact,               // FADD/FSUB: tiny and zero sums are exact
    kExactIfOperandZero,  // FMUL: exact if an operand lane is zero
    kExactIfFirstZero,    // FDIV: exact if the dividend lane is zero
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
  // Direct use of cached registers (no copies): a host register holding
  // guest `reg` for reading (its cache slot, or `scratch` loaded with it;
  // don't modify it), and one to compute a new value of `reg` into (its
  // slot, or `scratch`), completed by FinishWrite. Read every source before
  // asking for the destination.
  Register GetRegForRead(uint8_t reg, Register scratch);
  Register GetRegForWrite(uint8_t reg, Register scratch);
  void FinishWrite(uint8_t reg, Register value, bool sf);

  // ---- Register cache (docs/jit.md, "Register cache") ----
  // Host registers: rbp ThreadState; r10 = 56 for TBI (SetTbiIndex, never
  // scratch); rax, rcx, rdx, r8, r9, r11 and xmm0-xmm8 scratch.
  // Guest X registers and SP in host registers rbx, r12-r15 (callee-saved:
  // saved by berberis_RunGeneratedCode) and rsi, rdi (caller-saved: helper
  // calls write back first and reload or forget the cache after), first
  // come first served within a region. ThreadState is brought up to date
  // (dirty slots written back) wherever something else may read it: region
  // exits, helper calls, recovery and slow paths.
  // V registers likewise live in xmm9-xmm15 (caller-saved, so helper calls
  // flush them like the GPRs). Templates reach V registers' memory only
  // through VMem, which first evicts the register; LoadV/StoreV are the
  // cached whole-register accesses.
  static Assembler::XMMRegister VCacheReg(int slot);
  int VCacheSlot(uint8_t reg, bool load);
  // Vn's 128 bits into dst / from src, through the cache.
  void LoadV(Assembler::XMMRegister dst, uint8_t reg);
  void StoreV(uint8_t reg, Assembler::XMMRegister src);
  // Vn's memory in ThreadState, after writing back and forgetting any
  // cached copy (for partial or memory-operand accesses).
  Operand VMem(uint8_t reg, int32_t byte_offset = 0);
  static Register CacheReg(int slot);
  // The slot holding guest register `reg`, allocating a free one (loading
  // the register if `load`); -1 if there is none.
  int CacheSlot(uint8_t reg, bool load);
  // Stores the dirty slots of `cache` to ThreadState.
  void EmitCacheWriteback(const RegCache& cache);
  // Loads every slot of `cache` from ThreadState.
  void EmitCacheReload(const RegCache& cache);
  // Writes back and empties the cache (before calls that read or write
  // guest registers in ThreadState).
  void FlushRegCache();
  // Binds a slow path's resume label and records the cache there (the slow
  // path reloads it after the interpreter call).
  void BindResume(Assembler::Label* resume);
  void ShiftReg(Register reg, bool sf, Shift shift, uint8_t amount);
  void ExtendReg(Register reg, Extend ext, uint8_t shift);

  // NZCV from the host flags of the last x86 add/sub/logical op. inverted_carry:
  // x86 CF is a borrow (sub), the inverse of Arm's C. The host flags then hold
  // NZCV (SF, ZF, CF, OF) to the end of the instruction, and the next
  // instruction may use them instead of reloading (flags_in_host_). The
  // stored word keeps x86's AF/PF/bit-1 noise: readers test single bits.
  void StoreFlags(bool inverted_carry);
  // StoreFlags may skip the store: the next instruction reads the host flags
  // and NZCV is dead after it (flags_liveness.h).
  bool FlagsDeadAfterNextReader() const;
  void StoreNzcvConstant(uint8_t nzcv);
  // Loads the guest NZCV into the host flags (clobbers rax and r11) unless
  // they are there already, and returns the x86 condition equivalent to
  // cond. Use the result before anything else changes the host flags.
  Condition LoadFlagsForCond(Cond cond);
  // x86 add/sub of `src` into `dst`; set_flags stores NZCV.
  void EmitAddSub(bool sf, bool sub, bool set_flags, Register dst, Register src);

  // Memory: `addr` gets Top Byte Ignore applied; each access is a recovery point.
  // Top Byte Ignore: clears bits 63:56 of addr, or of src into dst. With
  // BMI2 a single BZHI against r10, which holds 56 throughout region code
  // (SetTbiIndex: at region entry and after each call that returns).
  void ApplyTbi(Register addr);
  void LoadTbiAddress(Register dst, Register src);
  void SetTbiIndex();
  // rdx = the address in Xn (TBI applied) of an atomic access of `size`
  // bytes; misaligned addresses run the instruction in the interpreter,
  // which raises SIGBUS (lite_translator_atomic.cc).
  void EmitAtomicAddress(uint8_t rn, unsigned size);
  // rax = rax zero-extended from 1 << size_log2 bytes.
  void ZeroExtendRax(uint8_t size_log2);
  bool EmitMemAccess(MemOp op, uint8_t size_log2, uint8_t rt, Register addr);
  void RecoveryPoint();

  void ExitRegionTo(GuestAddr target);
  // A conditional branch: jumps to `target` (out of line) if `cond` holds,
  // and the region continues at the next instruction.
  void BranchOut(Condition cond, GuestAddr target);
  // Leaves for `target` with `cache` written back. Always through the
  // translation cache, even for a branch back to the region start: a loop
  // kept inside the region would go on running its code after the start's
  // translation was replaced (docs/jit.md).
  void EmitExitTo(GuestAddr target, const RegCache& cache);

  Assembler as_;
  GuestAddr region_start_ = 0;
  GuestAddr region_limit_ = 0;  // first address not translated here
  int insn_index_ = -1;  // of the current instruction in the region
  const LoopPlan* plan_ = nullptr;
  Assembler::Label* loop_head_ = nullptr;
  LoopPlan recorded_plan_;
  bool flags_in_host_ = false;   // host flags hold NZCV at this point
  // Checked at run time since the region start or the last interpreter call
  // (EmitFpGuards, EmitFpcrGuard).
  bool fp_checked_ = false;    // FPCR, FPSR.IXC and MXCSR
  bool fpcr_checked_ = false;  // FPCR
  bool flags_set_here_ = false;  // this instruction left NZCV in the host flags
  bool keep_flags_stored_ = false;  // StoreFlags must store (no lazy flags)
  // The host flags hold NZCV with CF = !C (a subtraction's borrow), not
  // flipped since they weren't stored: for this and the next instruction.
  bool borrow_set_here_ = false;
  bool host_carry_is_borrow_ = false;
  GuestAddr pc_ = 0;
  uint32_t insn_start_ = 0;
  bool success_ = true;
  bool region_end_ = false;
  // Exits bound at the end of the region (EmitRecoveryCode). On the heap:
  // translation may run on a 16 KiB host stack (GetStackSizeForTranslation;
  // a vfork child translates on its GuestThread's stack).
  RegCache cache_;
  struct Recovery {
    Assembler::Label* label;
    GuestAddr pc;
    RegCache cache;  // to write back before leaving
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
    RegCache guard_cache;   // written back before the call
    RegCache resume_cache;  // reloaded after it
    bool exit_after = false;  // leave the region at pc + 4 instead of resuming
  };
  std::vector<SimdSlowPath> simd_slow_paths_;
  // Taken conditional branches.
  struct SideExit {
    Assembler::Label* label;
    GuestAddr target;
    RegCache cache;
  };
  std::vector<SideExit> side_exits_;

 public:
  void EmitRecoveryCode();

};

}  // namespace berberis::arm64

#endif  // BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATOR_H_
