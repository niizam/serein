#include "berberis/lite_translator/arm64/lite_translator.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#if defined(__BIONIC__)
#include <sys/system_properties.h>
#endif

#include "berberis/base/checks.h"
#include "berberis/code_gen_lib/code_gen_lib.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/guest_state/guest_state_opaque.h"  // kPendingSignalsPresent
#include "berberis/lite_translator/arm64/flags_liveness.h"
#include "berberis/interpreter/arm64/interpreter.h"  // InterpretInsn
#include "berberis/kernel_api/run_guest_syscall.h"
#include "berberis/runtime_primitives/arm64/hwcap.h"
#include "berberis/runtime_primitives/arm64/interpret_at_recovery.h"
#include "berberis/runtime_primitives/arm64/profile.h"
#include "berberis/runtime_primitives/platform.h"
#include "berberis/runtime_primitives/runtime_library.h"  // kEntryExitGeneratedCode

namespace berberis::arm64 {

namespace {

using Assembler = LiteTranslator::Assembler;
using Condition = LiteTranslator::Condition;
using Operand = LiteTranslator::Operand;

// Recovery path (EmitRecoveryCode): where to leave translated code after a
// fault at the instruction at pc. A #GP comes with a request to interpret
// the instruction (interpret_at_recovery.h), which raises the guest's fault;
// otherwise the guest signal is already pending and pc is where it's
// delivered.
GuestAddr LeaveAtRecovery(ThreadState* state, GuestAddr pc) {
  bool interpret = InterpretAtRecoveryRequested(state);
  state->cpu.insn_addr = pc;
  if (interpret) {
    InterpretInsn(state);
  }
  return state->cpu.insn_addr;
}

constexpr int32_t RegOffset(uint8_t reg) {
  return static_cast<int32_t>(offsetof(ThreadState, cpu.x) + reg * sizeof(uint64_t));
}
constexpr int32_t kSpOffset = offsetof(ThreadState, cpu.sp);
constexpr int32_t kFlagsOffset = offsetof(ThreadState, cpu.flags);
constexpr int32_t kTlsOffset = offsetof(ThreadState, tls);
constexpr int32_t VRegOffset(uint8_t reg) {
  return static_cast<int32_t>(offsetof(ThreadState, cpu.v) + reg * 16);
}

Operand State(int32_t offset) {
  return {.base = Assembler::rbp, .disp = offset};
}

Condition Invert(Condition cond) {
  return static_cast<Condition>(static_cast<int>(cond) ^ 1);
}

constexpr uint16_t FlagsFromNzcv(uint8_t nzcv) {
  return static_cast<uint16_t>(((nzcv & 8) ? CPUState::kFlagNegative : 0) |
                               ((nzcv & 4) ? CPUState::kFlagZero : 0) |
                               ((nzcv & 2) ? CPUState::kFlagCarry : 0) |
                               ((nzcv & 1) ? CPUState::kFlagOverflow : 0));
}

}  // namespace

const LiteOptions& GetLiteOptions() {
  static const LiteOptions options = [] {
    LiteOptions o;
    const char* value = getenv("BERBERIS_LITE_OPTS");
#if defined(__BIONIC__)
    static char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.berberis.lite_opts", prop) > 0) {
      value = prop;
    }
#endif
    // Comma-separated tokens.
    for (const char* p = value; p && *p;) {
      const char* end = strchr(p, ',');
      size_t len = end ? static_cast<size_t>(end - p) : strlen(p);
      auto is = [&](const char* token) { return len == strlen(token) && !strncmp(p, token, len); };
      if (is("nog")) o.gpr_cache = false;
      if (is("nov")) o.v_cache = false;
      if (is("nosb")) o.superblocks = false;
      if (is("nof")) o.host_flags = false;
      if (is("nofg")) o.region_fp_guards = false;
      if (is("noloop")) o.region_loops = false;
      if (is("nocb")) o.cb_superblocks = false;
      if (is("nolf")) o.lazy_flags = false;
      p = end ? end + 1 : nullptr;
    }
    return o;
  }();
  return options;
}

void LiteTranslator::BeginRegion(GuestAddr start, GuestAddr end, const LoopPlan* plan) {
  region_start_ = start;
  region_limit_ = end;
  plan_ = plan;
  SetTbiIndex();
  if (plan != nullptr) {
    EmitCacheReload(plan->head);
    cache_ = plan->head;
    loop_head_ = as_.MakeLabel();
    as_.Bind(loop_head_);
  }
}

namespace {

bool SameMapping(const LiteTranslator::RegCache& a, const LiteTranslator::RegCache& b) {
  for (int i = 0; i < LiteTranslator::RegCache::kSlots; i++) {
    if (a.guest[i] != b.guest[i]) {
      return false;
    }
  }
  for (int i = 0; i < LiteTranslator::RegCache::kVSlots; i++) {
    if (a.vguest[i] != b.vguest[i]) {
      return false;
    }
  }
  return true;
}

// Every slot dirty in `a` is dirty in `b`.
bool DirtySubset(const LiteTranslator::RegCache& a, const LiteTranslator::RegCache& b) {
  for (int i = 0; i < LiteTranslator::RegCache::kSlots; i++) {
    if (a.dirty[i] && !b.dirty[i]) {
      return false;
    }
  }
  for (int i = 0; i < LiteTranslator::RegCache::kVSlots; i++) {
    if (a.vdirty[i] && !b.vdirty[i]) {
      return false;
    }
  }
  return true;
}

}  // namespace

void LiteTranslator::StartInsn(GuestAddr pc) {
  pc_ = pc;
  insn_index_++;
  success_ = true;
  insn_start_ = as_.pc();
  flags_in_host_ = flags_set_here_ && GetLiteOptions().host_flags;
  host_carry_is_borrow_ = flags_in_host_ && borrow_set_here_;
  flags_set_here_ = false;
  borrow_set_here_ = false;
}

void LiteTranslator::Fail() {
  // Templates decide before emitting anything, so the region can end here.
  CHECK_EQ(as_.pc(), insn_start_);
  success_ = false;
}

template <typename Args>
void LiteTranslator::CallInterpreter(const Args& args) {
  // The arguments live as long as the translation (never freed: a few bytes
  // per instruction, see docs/jit.md).
  const Args* stored = new Args(args);
  FlushRegCache();  // the interpreter reads and writes ThreadState
  fp_checked_ = fpcr_checked_ = false;  // it may write FPCR/FPSR
  CountForProfile(ProfileKind::kCall);
  as_.Movq(as_.rdi, static_cast<int64_t>(pc_));
  as_.Movq(State(offsetof(ThreadState, cpu.insn_addr)), as_.rdi);
  as_.Movq(State(offsetof(ThreadState, residence)), kOutsideGeneratedCode);
  as_.Movq(as_.rdi, as_.rbp);
  as_.Movq(as_.rsi, reinterpret_cast<int64_t>(stored));
  bool (*helper)(ThreadState*, const Args&) = &ExecuteDecoded<Args>;
  as_.Call(reinterpret_cast<const void*>(helper));
  as_.Movq(State(offsetof(ThreadState, residence)), kInsideGeneratedCode);
  SetTbiIndex();
  as_.Testb(as_.rax, as_.rax);
  Assembler::Label* raised = as_.MakeLabel();
  as_.Jcc(Condition::kNotZero, *raised);
  raised_exits_.push_back(raised);
}

// For lite_translator_atomic.cc (exclusives and pairs).
template void LiteTranslator::CallInterpreter(const OrderedArgs&);

void LiteTranslator::CountForProfile(ProfileKind kind, GuestAddr pc) {
  if (!ProfileEnabled()) {
    return;
  }
  uint64_t* counter = NewProfileCounter(kind, pc ? pc : pc_);
  as_.Movq(as_.r11, reinterpret_cast<int64_t>(counter));
  as_.Addq({.base = as_.r11}, 1);  // racy, as profiles may be
}

void LiteTranslator::Simd(const SimdArgs& args) {
  if (!TrySimdTemplate(args)) {
    CallInterpreter(args);
  }
}

void LiteTranslator::SimdStruct(const SimdStructArgs& args) {
  if (!TrySimdStruct(args)) {
    CallInterpreter(args);
  }
}

void LiteTranslator::ExitRegion(GuestAddr pc) {
  ExitRegionTo(pc);
}

void LiteTranslator::ExitRegionTo(GuestAddr target) {
  EmitExitTo(target, cache_);
}

void LiteTranslator::EmitExitTo(GuestAddr target, const RegCache& cache) {
  if (target == region_start_ && GetLiteOptions().region_loops && (target >> 48) == 0) {
    if (plan_ == nullptr) {
      // First translation: record the cache at this back-edge.
      if (!recorded_plan_.has_backedge) {
        recorded_plan_.has_backedge = true;
        recorded_plan_.head = cache;
      } else if (!SameMapping(recorded_plan_.head, cache)) {
        recorded_plan_.conflict = true;
      } else {
        for (int i = 0; i < RegCache::kSlots; i++) {
          recorded_plan_.head.dirty[i] |= cache.dirty[i];
        }
        for (int i = 0; i < RegCache::kVSlots; i++) {
          recorded_plan_.head.vdirty[i] |= cache.vdirty[i];
        }
      }
    } else if (loop_head_ && SameMapping(cache, plan_->head) && DirtySubset(cache, plan_->head)) {
      // Loop to the head with every register in place (the head's state
      // counts these slots as dirty already). Leave only for a pending
      // signal, after writing the cache back.
      as_.Cmpb({.base = as_.rbp, .disp = offsetof(ThreadState, pending_signals_status)},
               kPendingSignalsPresent);
      as_.Jcc(Condition::kNotEqual, *loop_head_);
      EmitCacheWriteback(cache);
      as_.Movq(as_.rax, static_cast<int64_t>(target));
      as_.Jmp32(kEntryExitGeneratedCode);
      return;
    }
  }
  EmitCacheWriteback(cache);
  if (target >> 48) {
    // Outside the translation cache's range: let the dispatcher deal with it.
    as_.Movq(as_.rax, static_cast<int64_t>(target));
    EmitExitGeneratedCode(&as_, as_.rax);
    return;
  }
  EmitDirectDispatch(&as_, target, /*check_pending_signals=*/true);
}

void LiteTranslator::BranchOut(Condition cond, GuestAddr target) {
  Assembler::Label* taken = as_.MakeLabel();
  as_.Jcc(cond, *taken);
  side_exits_.push_back({taken, target, cache_});
  if (!GetLiteOptions().superblocks) {
    region_end_ = true;
    ExitRegionTo(pc_ + 4);
  }
}

// ---- Registers ----

LiteTranslator::Register LiteTranslator::CacheReg(int slot) {
  static constexpr Register kRegs[RegCache::kSlots] = {Assembler::rbx, Assembler::r12,
                                                       Assembler::r13, Assembler::r14,
                                                       Assembler::r15, Assembler::rsi,
                                                       Assembler::rdi};
  return kRegs[slot];
}

int LiteTranslator::CacheSlot(uint8_t reg, bool load) {
  if (!GetLiteOptions().gpr_cache) {
    return -1;
  }
  int free_slot = -1;
  for (int slot = 0; slot < RegCache::kSlots; slot++) {
    if (cache_.guest[slot] == reg) {
      return slot;
    }
    if (cache_.guest[slot] < 0 && free_slot < 0) {
      free_slot = slot;
    }
  }
  if (free_slot >= 0) {
    cache_.guest[free_slot] = static_cast<int8_t>(reg);
    cache_.dirty[free_slot] = false;
    if (load) {
      as_.Movq(CacheReg(free_slot), State(reg == kRegSP ? kSpOffset : RegOffset(reg)));
    }
  }
  return free_slot;
}

void LiteTranslator::EmitCacheWriteback(const RegCache& cache) {
  for (int slot = 0; slot < RegCache::kSlots; slot++) {
    if (cache.guest[slot] >= 0 && cache.dirty[slot]) {
      auto reg = static_cast<uint8_t>(cache.guest[slot]);
      as_.Movq(State(reg == kRegSP ? kSpOffset : RegOffset(reg)), CacheReg(slot));
    }
  }
  for (int slot = 0; slot < RegCache::kVSlots; slot++) {
    if (cache.vguest[slot] >= 0 && cache.vdirty[slot]) {
      as_.Movdqu(State(VRegOffset(static_cast<uint8_t>(cache.vguest[slot]))), VCacheReg(slot));
    }
  }
}

void LiteTranslator::EmitCacheReload(const RegCache& cache) {
  for (int slot = 0; slot < RegCache::kSlots; slot++) {
    if (cache.guest[slot] >= 0) {
      auto reg = static_cast<uint8_t>(cache.guest[slot]);
      as_.Movq(CacheReg(slot), State(reg == kRegSP ? kSpOffset : RegOffset(reg)));
    }
  }
  for (int slot = 0; slot < RegCache::kVSlots; slot++) {
    if (cache.vguest[slot] >= 0) {
      as_.Movdqu(VCacheReg(slot), State(VRegOffset(static_cast<uint8_t>(cache.vguest[slot]))));
    }
  }
}

LiteTranslator::Assembler::XMMRegister LiteTranslator::VCacheReg(int slot) {
  static constexpr Assembler::XMMRegister kRegs[RegCache::kVSlots] = {
      Assembler::xmm9, Assembler::xmm10, Assembler::xmm11, Assembler::xmm12,
      Assembler::xmm13, Assembler::xmm14, Assembler::xmm15};
  return kRegs[slot];
}

int LiteTranslator::VCacheSlot(uint8_t reg, bool load) {
  if (!GetLiteOptions().v_cache) {
    return -1;
  }
  int free_slot = -1;
  for (int slot = 0; slot < RegCache::kVSlots; slot++) {
    if (cache_.vguest[slot] == reg) {
      return slot;
    }
    if (cache_.vguest[slot] < 0 && free_slot < 0) {
      free_slot = slot;
    }
  }
  if (free_slot >= 0) {
    cache_.vguest[free_slot] = static_cast<int8_t>(reg);
    cache_.vdirty[free_slot] = false;
    if (load) {
      as_.Movdqu(VCacheReg(free_slot), State(VRegOffset(reg)));
    }
  }
  return free_slot;
}

void LiteTranslator::LoadV(Assembler::XMMRegister dst, uint8_t reg) {
  if (int slot = VCacheSlot(reg, /*load=*/true); slot >= 0) {
    as_.Movdqa(dst, VCacheReg(slot));
    return;
  }
  as_.Movdqu(dst, State(VRegOffset(reg)));
}

void LiteTranslator::StoreV(uint8_t reg, Assembler::XMMRegister src) {
  if (int slot = VCacheSlot(reg, /*load=*/false); slot >= 0) {
    as_.Movdqa(VCacheReg(slot), src);
    cache_.vdirty[slot] = true;
    return;
  }
  as_.Movdqu(State(VRegOffset(reg)), src);
}

Operand LiteTranslator::VMem(uint8_t reg, int32_t byte_offset) {
  for (int slot = 0; slot < RegCache::kVSlots; slot++) {
    if (cache_.vguest[slot] == reg) {
      if (cache_.vdirty[slot]) {
        as_.Movdqu(State(VRegOffset(reg)), VCacheReg(slot));
      }
      cache_.vguest[slot] = -1;
      cache_.vdirty[slot] = false;
    }
  }
  return State(VRegOffset(reg) + byte_offset);
}

void LiteTranslator::FlushRegCache() {
  EmitCacheWriteback(cache_);
  cache_ = RegCache{};
}

void LiteTranslator::BindResume(Assembler::Label* resume) {
  as_.Bind(resume);
  for (SimdSlowPath& path : simd_slow_paths_) {
    if (path.resume == resume) {
      path.resume_cache = cache_;
    }
  }
}

LiteTranslator::Register LiteTranslator::GetRegForRead(uint8_t reg, Register scratch) {
  if (reg == kRegZR) {
    as_.Movl(scratch, 0);
    return scratch;
  }
  if (int slot = CacheSlot(reg, /*load=*/true); slot >= 0) {
    return CacheReg(slot);
  }
  as_.Movq(scratch, State(reg == kRegSP ? kSpOffset : RegOffset(reg)));
  return scratch;
}

LiteTranslator::Register LiteTranslator::GetRegForWrite(uint8_t reg, Register scratch) {
  if (reg != kRegZR) {
    if (int slot = CacheSlot(reg, /*load=*/false); slot >= 0) {
      return CacheReg(slot);
    }
  }
  return scratch;
}

void LiteTranslator::FinishWrite(uint8_t reg, Register value, bool sf) {
  if (reg == kRegZR) {
    return;
  }
  for (int slot = 0; slot < RegCache::kSlots; slot++) {
    if (cache_.guest[slot] == reg && CacheReg(slot) == value) {
      if (!sf) {
        as_.Movl(value, value);  // 32-bit writes zero the upper half
      }
      cache_.dirty[slot] = true;
      return;
    }
  }
  StoreReg(reg, value, sf);
}

void LiteTranslator::LoadReg(Register dst, uint8_t reg, bool sf) {
  if (reg == kRegZR) {
    as_.Movl(dst, 0);  // not XOR: keeps the host flags (flags_in_host_)
    return;
  }
  if (int slot = CacheSlot(reg, /*load=*/true); slot >= 0) {
    sf ? as_.Movq(dst, CacheReg(slot)) : as_.Movl(dst, CacheReg(slot));
    return;
  }
  int32_t offset = reg == kRegSP ? kSpOffset : RegOffset(reg);
  if (sf) {
    as_.Movq(dst, State(offset));
  } else {
    as_.Movl(dst, State(offset));
  }
}

void LiteTranslator::StoreReg(uint8_t reg, Register src, bool sf) {
  if (reg == kRegZR) {
    return;
  }
  if (!sf) {
    as_.Movl(src, src);  // 32-bit writes zero the upper half
  }
  if (int slot = CacheSlot(reg, /*load=*/false); slot >= 0) {
    as_.Movq(CacheReg(slot), src);
    cache_.dirty[slot] = true;
    return;
  }
  as_.Movq(State(reg == kRegSP ? kSpOffset : RegOffset(reg)), src);
}

void LiteTranslator::ShiftReg(Register reg, bool sf, Shift shift, uint8_t amount) {
  if (amount == 0) {
    return;
  }
  auto imm = static_cast<int8_t>(amount);
  switch (shift) {
    case Shift::kLSL:
      sf ? as_.Shlq(reg, imm) : as_.Shll(reg, imm);
      break;
    case Shift::kLSR:
      sf ? as_.Shrq(reg, imm) : as_.Shrl(reg, imm);
      break;
    case Shift::kASR:
      sf ? as_.Sarq(reg, imm) : as_.Sarl(reg, imm);
      break;
    case Shift::kROR:
      sf ? as_.Rorq(reg, imm) : as_.Rorl(reg, imm);
      break;
  }
}

void LiteTranslator::ExtendReg(Register reg, Extend ext, uint8_t shift) {
  switch (ext) {
    case Extend::kUXTB:
      as_.Movzxbl(reg, reg);
      break;
    case Extend::kUXTH:
      as_.Movzxwl(reg, reg);
      break;
    case Extend::kUXTW:
      as_.Movl(reg, reg);
      break;
    case Extend::kSXTB:
      as_.Movsxbq(reg, reg);
      break;
    case Extend::kSXTH:
      as_.Movsxwq(reg, reg);
      break;
    case Extend::kSXTW:
      as_.Movsxlq(reg, reg);
      break;
    case Extend::kUXTX:
    case Extend::kSXTX:
      break;
  }
  if (shift) {
    as_.Shlq(reg, static_cast<int8_t>(shift));
  }
}

// ---- Flags ----

bool LiteTranslator::FlagsDeadAfterNextReader() const {
  // The next instruction must be translated in this region, right after this
  // one, and read the host flags (LoadFlagsForCond).
  GuestAddr next = pc_ + 4;
  if (next >= region_limit_ || insn_index_ + 1 >= kMaxRegionInsns) {
    return false;
  }
  uint32_t insn;
  memcpy(&insn, ToHostAddr<const void>(next), sizeof(insn));
  auto cond = static_cast<Cond>((insn >> 12) & 0xf);
  if ((insn & 0xff000010) == 0x54000000) {  // B.cond
    cond = static_cast<Cond>(insn & 0xf);
    if (cond == Cond::kAL || cond == Cond::kNV) {
      return false;
    }
    int64_t offset = static_cast<int64_t>(static_cast<int32_t>(insn << 8) >> 13) * 4;
    return FlagsDeadAt(next + 4) && FlagsDeadAt(next + offset);
  }
  if ((insn & 0x3fe00000) == 0x1a800000) {  // CSEL, CSINC, CSINV, CSNEG
    if (cond == Cond::kAL || cond == Cond::kNV || (insn & 0x20000800) != 0) {
      return false;  // AL/NV don't read; S = 1 or op2<1> = 1 is unallocated
    }
    return FlagsDeadAt(next + 4);
  }
  if ((insn & 0x3fe00410) == 0x3a400000) {  // CCMN, CCMP: write all of NZCV
    return true;
  }
  return false;
}

void LiteTranslator::StoreFlags(bool inverted_carry) {
  if (GetLiteOptions().host_flags && GetLiteOptions().lazy_flags && !keep_flags_stored_ &&
      FlagsDeadAfterNextReader()) {
    // Lazy flags (docs/jit.md): the next instruction reads NZCV from the host
    // flags and nothing reads them after it, so they needn't be stored; it
    // maps conditions for a borrow in CF instead of a CMC here.
    flags_set_here_ = true;
    borrow_set_here_ = inverted_carry;
    return;
  }
  if (inverted_carry) {
    as_.Cmc();
  }
  as_.Lahf();                               // AH = SF:ZF:x:AF:x:PF:x:CF
  as_.Setcc(Condition::kOverflow, as_.rax);  // AL = OF
  as_.Movw(State(kFlagsOffset), as_.rax);    // N, Z, C, V where readers look
  flags_set_here_ = true;
}

void LiteTranslator::StoreNzcvConstant(uint8_t nzcv) {
  as_.Movw(State(kFlagsOffset), static_cast<int16_t>(FlagsFromNzcv(nzcv)));
}

Condition LiteTranslator::LoadFlagsForCond(Cond cond) {
  if (!flags_in_host_) {
    as_.Movzxwl(as_.rax, State(kFlagsOffset));
    // OF = V: 0x7fffffff + 1 overflows, + 0 doesn't.
    as_.Movl(as_.r11, as_.rax);
    as_.Andl(as_.r11, 1);
    as_.Addl(as_.r11, 0x7fffffff);
    as_.Sahf();  // SF, ZF, CF = N, Z, C (from AH); OF untouched
  }
  bool borrow = flags_in_host_ && host_carry_is_borrow_;
  flags_in_host_ = false;  // CMC below; and the caller's code may change them
  if (borrow) {
    // CF = !C: x86's unsigned conditions after a subtraction are Arm's.
    switch (cond) {
      case Cond::kCS:
        return Condition::kNotCarry;
      case Cond::kCC:
        return Condition::kCarry;
      case Cond::kHI:
        return Condition::kAbove;
      case Cond::kLS:
        return Condition::kBelowEqual;
      default:
        break;
    }
  }
  switch (cond) {
    case Cond::kEQ:
      return Condition::kEqual;
    case Cond::kNE:
      return Condition::kNotEqual;
    case Cond::kCS:
      return Condition::kCarry;
    case Cond::kCC:
      return Condition::kNotCarry;
    case Cond::kMI:
      return Condition::kSign;
    case Cond::kPL:
      return Condition::kNotSign;
    case Cond::kVS:
      return Condition::kOverflow;
    case Cond::kVC:
      return Condition::kNoOverflow;
    case Cond::kHI:  // C && !Z: x86 "above" with CF inverted
      as_.Cmc();
      return Condition::kAbove;
    case Cond::kLS:
      as_.Cmc();
      return Condition::kBelowEqual;
    case Cond::kGE:
      return Condition::kGreaterEqual;
    case Cond::kLT:
      return Condition::kLess;
    case Cond::kGT:
      return Condition::kGreater;
    case Cond::kLE:
      return Condition::kLessEqual;
    case Cond::kAL:
    case Cond::kNV:
      break;
  }
  LOG_ALWAYS_FATAL("AL/NV have no flags test");
}

void LiteTranslator::EmitAddSub(bool sf, bool sub, bool set_flags, Register dst, Register src) {
  if (sub) {
    sf ? as_.Subq(dst, src) : as_.Subl(dst, src);
  } else {
    sf ? as_.Addq(dst, src) : as_.Addl(dst, src);
  }
  if (set_flags) {
    StoreFlags(/*inverted_carry=*/sub);
  }
}

// ---- Data processing ----

void LiteTranslator::PcRel(const PcRelArgs& args) {
  uint64_t base = args.page ? (pc_ & ~uint64_t{0xfff}) : pc_;
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  as_.Movq(dst, static_cast<int64_t>(base + args.offset));
  FinishWrite(args.rd, dst, true);
}

void LiteTranslator::AddSubImm(const AddSubImmArgs& args) {
  Register src = GetRegForRead(args.rn, as_.rcx);
  if (args.set_flags && args.sub && args.rd == kRegZR) {  // CMP: no result
    auto imm = static_cast<int32_t>(args.imm);
    args.sf ? as_.Cmpq(src, imm) : as_.Cmpl(src, imm);
    StoreFlags(/*inverted_carry=*/true);
    return;
  }
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  if (dst != src) {
    args.sf ? as_.Movq(dst, src) : as_.Movl(dst, src);
  }
  auto imm = static_cast<int32_t>(args.imm);  // at most 0xfff000
  if (args.sub) {
    args.sf ? as_.Subq(dst, imm) : as_.Subl(dst, imm);
  } else {
    args.sf ? as_.Addq(dst, imm) : as_.Addl(dst, imm);
  }
  if (args.set_flags) {
    StoreFlags(args.sub);
  }
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::LogicalImm(const LogicalImmArgs& args) {
  uint64_t imm = args.sf ? args.imm : static_cast<uint32_t>(args.imm);
  if (args.op == LogicalOp::kOrr && args.rn == kRegZR) {  // MOV (bitmask immediate)
    Register dst = GetRegForWrite(args.rd, as_.rcx);
    as_.Movq(dst, static_cast<int64_t>(imm));
    FinishWrite(args.rd, dst, args.sf);
    return;
  }
  Register src = GetRegForRead(args.rn, as_.rcx);
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  if (dst != src) {
    args.sf ? as_.Movq(dst, src) : as_.Movl(dst, src);
  }
  // 32-bit forms use 32-bit x86 ops (N from bit 31). Immediates that fit a
  // sign-extended imm32 are used directly.
  bool imm32 = !args.sf || static_cast<int64_t>(imm) == static_cast<int32_t>(imm);
  Register operand = as_.rdx;
  if (!imm32) {
    as_.Movq(as_.rdx, static_cast<int64_t>(imm));
  }
  auto i32 = static_cast<int32_t>(imm);
  switch (args.op) {
    case LogicalOp::kAnd:
    case LogicalOp::kAnds:
      imm32 ? (args.sf ? as_.Andq(dst, i32) : as_.Andl(dst, i32)) : as_.Andq(dst, operand);
      break;
    case LogicalOp::kOrr:
      imm32 ? (args.sf ? as_.Orq(dst, i32) : as_.Orl(dst, i32)) : as_.Orq(dst, operand);
      break;
    case LogicalOp::kEor:
      imm32 ? (args.sf ? as_.Xorq(dst, i32) : as_.Xorl(dst, i32)) : as_.Xorq(dst, operand);
      break;
  }
  if (args.op == LogicalOp::kAnds) {
    StoreFlags(false);  // AND clears CF and OF: C = V = 0
  }
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::LogicalShifted(const LogicalShiftedArgs& args) {
  bool plain = args.amount == 0 && !args.invert;
  if (plain && args.op == LogicalOp::kOrr && args.rn == kRegZR) {  // MOV (register)
    Register src = GetRegForRead(args.rm, as_.rcx);
    Register dst = GetRegForWrite(args.rd, as_.rcx);
    if (dst != src) {
      args.sf ? as_.Movq(dst, src) : as_.Movl(dst, src);
    }
    FinishWrite(args.rd, dst, args.sf);
    return;
  }
  Register src1 = GetRegForRead(args.rn, as_.rcx);
  Register src2 = GetRegForRead(args.rm, as_.rdx);
  if (!plain) {
    if (src2 != as_.rdx) {
      as_.Movq(as_.rdx, src2);
      src2 = as_.rdx;
    }
    ShiftReg(as_.rdx, args.sf, args.shift, args.amount);
    if (args.invert) {
      args.sf ? as_.Notq(as_.rdx) : as_.Notl(as_.rdx);
    }
  }
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  if (dst == src2 && dst != src1) {
    as_.Movq(as_.rdx, src2);
    src2 = as_.rdx;
  }
  if (dst != src1) {
    args.sf ? as_.Movq(dst, src1) : as_.Movl(dst, src1);
  }
  switch (args.op) {
    case LogicalOp::kAnd:
    case LogicalOp::kAnds:
      args.sf ? as_.Andq(dst, src2) : as_.Andl(dst, src2);
      break;
    case LogicalOp::kOrr:
      args.sf ? as_.Orq(dst, src2) : as_.Orl(dst, src2);
      break;
    case LogicalOp::kEor:
      args.sf ? as_.Xorq(dst, src2) : as_.Xorl(dst, src2);
      break;
  }
  if (args.op == LogicalOp::kAnds) {
    StoreFlags(false);
  }
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::MoveWide(const MoveWideArgs& args) {
  uint64_t imm = uint64_t{args.imm16} << args.shift;
  if (args.op == MoveWideOp::kMovK) {
    Register src = GetRegForRead(args.rd, as_.rcx);
    Register dst = GetRegForWrite(args.rd, as_.rcx);
    if (dst != src) {
      as_.Movq(dst, src);
    }
    as_.Movq(as_.rdx, static_cast<int64_t>(~(uint64_t{0xffff} << args.shift)));
    as_.Andq(dst, as_.rdx);
    if (imm) {
      as_.Movq(as_.rdx, static_cast<int64_t>(imm));
      as_.Orq(dst, as_.rdx);
    }
    FinishWrite(args.rd, dst, args.sf);
    return;
  }
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  as_.Movq(dst, static_cast<int64_t>(args.op == MoveWideOp::kMovN ? ~imm : imm));
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::Bitfield(const BitfieldArgs& args) {
  if (args.op != BitfieldOp::kBfm) {
    // UBFM/SBFM and their aliases (LSL, LSR, ASR, UBFX, SBFX, UBFIZ, SBFIZ,
    // UXT*, SXT*) as one left shift by a and one right shift by b (arithmetic
    // for SBFM) on the register width:
    //   imms >= immr (extract): a = ds - 1 - imms, b = a + immr
    //   imms <  immr (insert):  a = ds - 1 - imms, b = immr - 1 - imms
    const unsigned ds = args.sf ? 64 : 32;
    const unsigned a = ds - 1 - args.imms;
    const unsigned b = args.imms >= args.immr ? a + args.immr : args.immr - 1 - args.imms;
    Register src = GetRegForRead(args.rn, as_.rcx);
    Register dst = GetRegForWrite(args.rd, as_.rcx);
    if (dst != src) {
      args.sf ? as_.Movq(dst, src) : as_.Movl(dst, src);
    }
    if (a) {
      args.sf ? as_.Shlq(dst, static_cast<int8_t>(a)) : as_.Shll(dst, static_cast<int8_t>(a));
    }
    if (b) {
      auto bb = static_cast<int8_t>(b);
      if (args.op == BitfieldOp::kSbfm) {
        args.sf ? as_.Sarq(dst, bb) : as_.Sarl(dst, bb);
      } else {
        args.sf ? as_.Shrq(dst, bb) : as_.Shrl(dst, bb);
      }
    }
    FinishWrite(args.rd, dst, args.sf);
    return;
  }
  // bot = (dst & ~wmask) | (ROR(src, immr) & wmask)
  // result = (top & ~tmask) | (bot & tmask)
  LoadReg(as_.rcx, args.rn, args.sf);
  if (args.immr) {
    auto immr = static_cast<int8_t>(args.immr);
    args.sf ? as_.Rorq(as_.rcx, immr) : as_.Rorl(as_.rcx, immr);
  }
  as_.Movq(as_.r8, static_cast<int64_t>(args.wmask));
  as_.Andq(as_.rcx, as_.r8);
  bool has_top = true;
  switch (args.op) {
    case BitfieldOp::kBfm:
      LoadReg(as_.rdx, args.rd, args.sf);  // top = dst
      as_.Movq(as_.rax, as_.rdx);
      as_.Movq(as_.r8, static_cast<int64_t>(~args.wmask));
      as_.Andq(as_.rax, as_.r8);
      as_.Orq(as_.rcx, as_.rax);
      break;
    case BitfieldOp::kSbfm:
      LoadReg(as_.rdx, args.rn, args.sf);  // top = Replicate(src<imms>)
      as_.Shlq(as_.rdx, static_cast<int8_t>(63 - args.imms));
      as_.Sarq(as_.rdx, int8_t{63});
      break;
    case BitfieldOp::kUbfm:
      has_top = false;
      break;
  }
  as_.Movq(as_.r8, static_cast<int64_t>(args.tmask));
  as_.Andq(as_.rcx, as_.r8);
  if (has_top) {
    as_.Movq(as_.r8, static_cast<int64_t>(~args.tmask));
    as_.Andq(as_.rdx, as_.r8);
    as_.Orq(as_.rcx, as_.rdx);
  }
  StoreReg(args.rd, as_.rcx, args.sf);
}

void LiteTranslator::Extract(const ExtractArgs& args) {
  LoadReg(as_.rcx, args.rm, args.sf);  // low part
  if (args.lsb) {
    LoadReg(as_.rdx, args.rn, args.sf);  // high part
    auto lsb = static_cast<int8_t>(args.lsb);
    args.sf ? as_.Shrdq(as_.rcx, as_.rdx, lsb) : as_.Shrdl(as_.rcx, as_.rdx, lsb);
  }
  StoreReg(args.rd, as_.rcx, args.sf);
}

void LiteTranslator::AddSubShifted(const AddSubShiftedArgs& args) {
  Register src1 = GetRegForRead(args.rn, as_.rcx);
  Register src2 = GetRegForRead(args.rm, as_.rdx);
  if (args.amount) {
    if (src2 != as_.rdx) {
      as_.Movq(as_.rdx, src2);
      src2 = as_.rdx;
    }
    ShiftReg(as_.rdx, args.sf, args.shift, args.amount);
  }
  if (args.set_flags && args.sub && args.rd == kRegZR) {  // CMP: no result
    args.sf ? as_.Cmpq(src1, src2) : as_.Cmpl(src1, src2);
    StoreFlags(/*inverted_carry=*/true);
    return;
  }
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  if (dst == src2 && dst != src1) {
    as_.Movq(as_.rdx, src2);
    src2 = as_.rdx;
  }
  if (dst != src1) {
    args.sf ? as_.Movq(dst, src1) : as_.Movl(dst, src1);
  }
  EmitAddSub(args.sf, args.sub, args.set_flags, dst, src2);
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::AddSubExtended(const AddSubExtendedArgs& args) {
  Register src1 = GetRegForRead(args.rn, as_.rcx);
  Register src2 = GetRegForRead(args.rm, as_.rdx);
  if (src2 != as_.rdx) {
    as_.Movq(as_.rdx, src2);
  }
  ExtendReg(as_.rdx, args.ext, args.shift);
  if (args.set_flags && args.sub && args.rd == kRegZR) {  // CMP: no result
    args.sf ? as_.Cmpq(src1, as_.rdx) : as_.Cmpl(src1, as_.rdx);
    StoreFlags(/*inverted_carry=*/true);
    return;
  }
  Register dst = GetRegForWrite(args.rd, as_.rcx);
  if (dst != src1) {
    args.sf ? as_.Movq(dst, src1) : as_.Movl(dst, src1);
  }
  EmitAddSub(args.sf, args.sub, args.set_flags, dst, as_.rdx);
  FinishWrite(args.rd, dst, args.sf);
}

void LiteTranslator::AddSubCarry(const AddSubCarryArgs& args) {
  LoadReg(as_.rcx, args.rn, args.sf);
  LoadReg(as_.rdx, args.rm, args.sf);
  as_.Movzxwl(as_.rax, State(kFlagsOffset));
  as_.Btl(as_.rax, int8_t{8});  // CF = Arm C
  if (args.sub) {
    // SBC = x + NOT(y) + C = x - y - NOT(C): x86 SBB with CF = NOT(C).
    as_.Cmc();
    args.sf ? as_.Sbbq(as_.rcx, as_.rdx) : as_.Sbbl(as_.rcx, as_.rdx);
  } else {
    args.sf ? as_.Adcq(as_.rcx, as_.rdx) : as_.Adcl(as_.rcx, as_.rdx);
  }
  if (args.set_flags) {
    StoreFlags(args.sub);
  }
  StoreReg(args.rd, as_.rcx, args.sf);
}

void LiteTranslator::CondCompare(const CondCompareArgs& args) {
  // Operands first: register cache loads must happen on every path.
  LoadReg(as_.rcx, args.rn, args.sf);
  if (args.imm_form) {
    as_.Movl(as_.rdx, args.rm_or_imm);
  } else {
    LoadReg(as_.rdx, args.rm_or_imm, args.sf);
  }
  Assembler::Label* fail = nullptr;
  Assembler::Label* done = nullptr;
  if (args.cond != Cond::kAL && args.cond != Cond::kNV) {
    fail = as_.MakeLabel();
    done = as_.MakeLabel();
    Condition cond = LoadFlagsForCond(args.cond);
    as_.Jcc(Invert(cond), *fail);
  }
  // With two paths the next instruction reads NZCV from memory: store it.
  keep_flags_stored_ = fail != nullptr;
  EmitAddSub(args.sf, args.sub, /*set_flags=*/true, as_.rcx, as_.rdx);
  keep_flags_stored_ = false;
  if (fail) {
    as_.Jmp(*done);
    as_.Bind(fail);
    StoreNzcvConstant(args.nzcv);
    as_.Bind(done);
    flags_set_here_ = false;  // the host flags hold NZCV only on one path
  }
}

void LiteTranslator::CondSelect(const CondSelectArgs& args) {
  LoadReg(as_.rcx, args.rn, args.sf);
  if (args.cond == Cond::kAL || args.cond == Cond::kNV) {
    StoreReg(args.rd, as_.rcx, args.sf);
    return;
  }
  LoadReg(as_.rdx, args.rm, args.sf);
  Condition cond = LoadFlagsForCond(args.cond);
  // From here on only flag-preserving instructions until the CMOV.
  switch (args.op) {
    case CondSelectOp::kCsel:
      break;
    case CondSelectOp::kCsinc:
      as_.Leaq(as_.rdx, {.base = as_.rdx, .disp = 1});
      break;
    case CondSelectOp::kCsinv:
      as_.Notq(as_.rdx);
      break;
    case CondSelectOp::kCsneg:
      // NEG changes the flags: keep the condition in r11 first.
      as_.Setcc(cond, as_.r11);
      as_.Negq(as_.rdx);
      as_.Testb(as_.r11, as_.r11);
      cond = Condition::kNotZero;
      break;
  }
  as_.Cmovq(Invert(cond), as_.rcx, as_.rdx);
  StoreReg(args.rd, as_.rcx, args.sf);  // truncates for 32-bit
}

void LiteTranslator::DataProc3(const DataProc3Args& args) {
  switch (args.op) {
    case DataProc3Op::kMadd:
    case DataProc3Op::kMsub:
      LoadReg(as_.rcx, args.rn, true);
      LoadReg(as_.rdx, args.rm, true);
      as_.Imulq(as_.rcx, as_.rdx);
      LoadReg(as_.r8, args.ra, true);
      args.op == DataProc3Op::kMadd ? as_.Addq(as_.r8, as_.rcx) : as_.Subq(as_.r8, as_.rcx);
      StoreReg(args.rd, as_.r8, args.sf);
      return;
    case DataProc3Op::kSmaddl:
    case DataProc3Op::kSmsubl:
    case DataProc3Op::kUmaddl:
    case DataProc3Op::kUmsubl: {
      bool is_signed = args.op == DataProc3Op::kSmaddl || args.op == DataProc3Op::kSmsubl;
      LoadReg(as_.rcx, args.rn, false);
      LoadReg(as_.rdx, args.rm, false);
      if (is_signed) {
        as_.Movsxlq(as_.rcx, as_.rcx);
        as_.Movsxlq(as_.rdx, as_.rdx);
      }
      as_.Imulq(as_.rcx, as_.rdx);
      LoadReg(as_.r8, args.ra, true);
      bool add = args.op == DataProc3Op::kSmaddl || args.op == DataProc3Op::kUmaddl;
      add ? as_.Addq(as_.r8, as_.rcx) : as_.Subq(as_.r8, as_.rcx);
      StoreReg(args.rd, as_.r8, true);
      return;
    }
    case DataProc3Op::kSmulh:
    case DataProc3Op::kUmulh:
      LoadReg(as_.rax, args.rn, true);
      LoadReg(as_.rcx, args.rm, true);
      args.op == DataProc3Op::kSmulh ? as_.Imulq(as_.rcx) : as_.Mulq(as_.rcx);  // rdx:rax
      StoreReg(args.rd, as_.rdx, true);
      return;
  }
}

void LiteTranslator::DataProc2(const DataProc2Args& args) {
  switch (args.op) {
    case DataProc2Op::kCrc32:
    case DataProc2Op::kCrc32c:
      return CallInterpreter(args);
    case DataProc2Op::kLslv:
    case DataProc2Op::kLsrv:
    case DataProc2Op::kAsrv:
    case DataProc2Op::kRorv:
      // x86 masks the count to the operand size, as Arm does (amount MOD datasize).
      LoadReg(as_.rdx, args.rn, args.sf);
      LoadReg(as_.rcx, args.rm, true);
      if (args.sf) {
        args.op == DataProc2Op::kLslv   ? as_.ShlqByCl(as_.rdx)
        : args.op == DataProc2Op::kLsrv ? as_.ShrqByCl(as_.rdx)
        : args.op == DataProc2Op::kAsrv ? as_.SarqByCl(as_.rdx)
                                        : as_.RorqByCl(as_.rdx);
      } else {
        args.op == DataProc2Op::kLslv   ? as_.ShllByCl(as_.rdx)
        : args.op == DataProc2Op::kLsrv ? as_.ShrlByCl(as_.rdx)
        : args.op == DataProc2Op::kAsrv ? as_.SarlByCl(as_.rdx)
                                        : as_.RorlByCl(as_.rdx);
      }
      StoreReg(args.rd, as_.rdx, args.sf);
      return;
    case DataProc2Op::kUdiv:
    case DataProc2Op::kSdiv: {
      // Division by zero gives 0; SDIV INT_MIN / -1 wraps (x86 would trap on both).
      Assembler::Label* zero = as_.MakeLabel();
      Assembler::Label* done = as_.MakeLabel();
      LoadReg(as_.rax, args.rn, args.sf);
      LoadReg(as_.r8, args.rm, args.sf);
      args.sf ? as_.Testq(as_.r8, as_.r8) : as_.Testl(as_.r8, as_.r8);
      as_.Jcc(Condition::kZero, *zero);
      if (args.op == DataProc2Op::kSdiv) {
        Assembler::Label* divide = as_.MakeLabel();
        args.sf ? as_.Cmpq(as_.r8, -1) : as_.Cmpl(as_.r8, -1);
        as_.Jcc(Condition::kNotEqual, *divide);
        args.sf ? as_.Negq(as_.rax) : as_.Negl(as_.rax);
        as_.Jmp(*done);
        as_.Bind(divide);
        if (args.sf) {
          as_.Cqo();
          as_.Idivq(as_.r8);
        } else {
          as_.Cdq();
          as_.Idivl(as_.r8);
        }
      } else {
        as_.Xorl(as_.rdx, as_.rdx);
        args.sf ? as_.Divq(as_.r8) : as_.Divl(as_.r8);
      }
      as_.Jmp(*done);
      as_.Bind(zero);
      as_.Xorl(as_.rax, as_.rax);
      as_.Bind(done);
      StoreReg(args.rd, as_.rax, args.sf);
      return;
    }
  }
}

void LiteTranslator::DataProc1(const DataProc1Args& args) {
  switch (args.op) {
    case DataProc1Op::kRev:
      LoadReg(as_.rcx, args.rn, args.sf);
      args.sf ? as_.Bswapq(as_.rcx) : as_.Bswapl(as_.rcx);
      StoreReg(args.rd, as_.rcx, args.sf);
      return;
    case DataProc1Op::kClz: {
      // BSR: index of the highest set bit, ZF if the source is zero.
      LoadReg(as_.rcx, args.rn, args.sf);
      as_.Bsrq(as_.rdx, as_.rcx);
      as_.Movq(as_.rax, -1);
      as_.Cmovq(Condition::kZero, as_.rdx, as_.rax);
      as_.Movl(as_.rcx, args.sf ? 63 : 31);
      as_.Subq(as_.rcx, as_.rdx);
      StoreReg(args.rd, as_.rcx, args.sf);
      return;
    }
    case DataProc1Op::kRbit: {
      // Swap adjacent bits, bit pairs and nibbles, then reverse the bytes.
      LoadReg(as_.rcx, args.rn, args.sf);
      static constexpr struct {
        int8_t shift;
        uint64_t mask;
      } kSteps[] = {{1, 0x5555555555555555}, {2, 0x3333333333333333}, {4, 0x0f0f0f0f0f0f0f0f}};
      for (const auto& step : kSteps) {
        // rcx = ((rcx >> s) & m) | ((rcx & m) << s)
        as_.Movq(as_.r8, static_cast<int64_t>(step.mask));
        as_.Movq(as_.rax, as_.rcx);
        as_.Shrq(as_.rax, step.shift);
        as_.Andq(as_.rax, as_.r8);
        as_.Andq(as_.rcx, as_.r8);
        as_.Shlq(as_.rcx, step.shift);
        as_.Orq(as_.rcx, as_.rax);
      }
      args.sf ? as_.Bswapq(as_.rcx) : as_.Bswapl(as_.rcx);
      StoreReg(args.rd, as_.rcx, args.sf);
      return;
    }
    case DataProc1Op::kRev16:
      // Swap the bytes of each halfword.
      LoadReg(as_.rcx, args.rn, args.sf);
      as_.Movq(as_.r8, static_cast<int64_t>(0x00ff00ff00ff00ffULL));
      as_.Movq(as_.rax, as_.rcx);
      as_.Shrq(as_.rax, int8_t{8});
      as_.Andq(as_.rax, as_.r8);
      as_.Andq(as_.rcx, as_.r8);
      as_.Shlq(as_.rcx, int8_t{8});
      as_.Orq(as_.rcx, as_.rax);
      StoreReg(args.rd, as_.rcx, args.sf);
      return;
    case DataProc1Op::kRev32:  // 64-bit only: the bytes of each word
      LoadReg(as_.rcx, args.rn, true);
      as_.Bswapq(as_.rcx);
      as_.Rorq(as_.rcx, int8_t{32});
      StoreReg(args.rd, as_.rcx, true);
      return;
    case DataProc1Op::kCls: {
      // CLS(x) = CLZ((x EOR (x << 1)) OR 1) over the register width.
      LoadReg(as_.rcx, args.rn, args.sf);
      as_.Movq(as_.rax, as_.rcx);
      as_.Shlq(as_.rax, int8_t{1});
      as_.Xorq(as_.rcx, as_.rax);
      if (!args.sf) {
        as_.Movl(as_.rcx, as_.rcx);
      }
      as_.Orq(as_.rcx, 1);
      as_.Bsrq(as_.rdx, as_.rcx);
      as_.Movl(as_.rcx, args.sf ? 63 : 31);
      as_.Subq(as_.rcx, as_.rdx);
      StoreReg(args.rd, as_.rcx, args.sf);
      return;
    }
  }
}

// ---- Branches ----

void LiteTranslator::CondBranch(const CondBranchArgs& args) {
  if (args.cond == Cond::kAL || args.cond == Cond::kNV) {
    region_end_ = true;
    return ExitRegionTo(pc_ + args.offset);
  }
  BranchOut(LoadFlagsForCond(args.cond), pc_ + args.offset);
}

void LiteTranslator::BranchImm(const BranchImmArgs& args) {
  region_end_ = true;
  if (args.link) {
    as_.Movq(as_.rcx, static_cast<int64_t>(pc_ + 4));
    StoreReg(30, as_.rcx, true);
  }
  ExitRegionTo(pc_ + args.offset);
}

void LiteTranslator::BranchReg(const BranchRegArgs& args) {
  region_end_ = true;
  LoadReg(as_.rdx, args.rn, true);  // read before BLR writes X30
  if (args.op == BranchRegOp::kBlr) {
    as_.Movq(as_.rcx, static_cast<int64_t>(pc_ + 4));
    StoreReg(30, as_.rcx, true);
  }
  EmitCacheWriteback(cache_);
  // The translation cache covers 48-bit addresses; leave anything else to
  // the dispatcher (which faults it as the interpreter does).
  Assembler::Label* outside = as_.MakeLabel();
  as_.Movq(as_.r11, as_.rdx);
  as_.Shrq(as_.r11, int8_t{48});
  as_.Jcc(Condition::kNotZero, *outside);
  EmitIndirectDispatch(&as_, as_.rdx);
  as_.Bind(outside);
  EmitExitGeneratedCode(&as_, as_.rdx);
}

void LiteTranslator::CompareBranch(const CompareBranchArgs& args) {
  LoadReg(as_.rcx, args.rt, args.sf);
  as_.Testq(as_.rcx, as_.rcx);
  BranchOut(args.nonzero ? Condition::kNotZero : Condition::kZero, pc_ + args.offset);
  if (!GetLiteOptions().cb_superblocks && !region_end_) {
    region_end_ = true;
    ExitRegionTo(pc_ + 4);
  }
}

void LiteTranslator::TestBranch(const TestBranchArgs& args) {
  LoadReg(as_.rcx, args.rt, true);
  as_.Btq(as_.rcx, static_cast<int8_t>(args.bit));
  BranchOut(args.nonzero ? Condition::kCarry : Condition::kNotCarry, pc_ + args.offset);
  if (!GetLiteOptions().cb_superblocks && !region_end_) {
    region_end_ = true;
    ExitRegionTo(pc_ + 4);
  }
}

// ---- System ----

void LiteTranslator::Svc(const ExceptionArgs&) {
  // As the interpreter: insn_addr stays on the svc during the syscall (clone
  // emulation relies on it), then execution continues after it, unless the
  // syscall moved the PC (rt_sigreturn, a guest signal handler that changed
  // its ucontext).
  region_end_ = true;
  FlushRegCache();
  as_.Movq(as_.rdi, static_cast<int64_t>(pc_));
  as_.Movq(State(offsetof(ThreadState, cpu.insn_addr)), as_.rdi);
  as_.Movq(State(offsetof(ThreadState, residence)), kOutsideGeneratedCode);
  as_.Movq(as_.rdi, as_.rbp);
  as_.Call(reinterpret_cast<const void*>(&RunGuestSyscall));
  as_.Movq(State(offsetof(ThreadState, residence)), kInsideGeneratedCode);
  SetTbiIndex();
  as_.Movq(as_.rdx, State(offsetof(ThreadState, cpu.insn_addr)));
  as_.Movq(as_.rcx, static_cast<int64_t>(pc_));
  as_.Cmpq(as_.rdx, as_.rcx);
  Assembler::Label* moved = as_.MakeLabel();
  as_.Jcc(Condition::kNotEqual, *moved);
  ExitRegionTo(pc_ + 4);
  as_.Bind(moved);
  Assembler::Label* outside = as_.MakeLabel();
  as_.Movq(as_.r11, as_.rdx);
  as_.Shrq(as_.r11, int8_t{48});
  as_.Jcc(Condition::kNotZero, *outside);
  EmitIndirectDispatch(&as_, as_.rdx);
  as_.Bind(outside);
  EmitExitGeneratedCode(&as_, as_.rdx);
}

void LiteTranslator::Barrier(const BarrierArgs& args) {
  switch (args.op) {
    case BarrierOp::kDmb:
    case BarrierOp::kDsb:
      as_.Mfence();
      return;
    case BarrierOp::kIsb:
      return;
    case BarrierOp::kClrex:  // the exclusive monitor (lite_translator_atomic.cc)
      as_.Movq(State(offsetof(ThreadState, cpu.reservation_address)), 0);
      return;
  }
}

void LiteTranslator::SystemRegister(const SystemRegisterArgs& args) {
  if (args.read && args.reg != SysReg::kTpidrEl0 && args.reg != SysReg::kNzcv) {
    // Constants (memset reads DCZID_EL0 on every call) and FPCR/FPSR (as in
    // the interpreter). Writes and NZCV stay interpreter calls.
    Register dst = GetRegForWrite(args.rt, as_.rcx);
    switch (args.reg) {
      case SysReg::kDczidEl0:
        as_.Movq(dst, static_cast<int64_t>(kDczidEl0));
        break;
      case SysReg::kCtrEl0:
        as_.Movq(dst, static_cast<int64_t>(kCtrEl0));
        break;
      case SysReg::kMidrEl1:
        as_.Movq(dst, static_cast<int64_t>(kMidrEl1));
        break;
      case SysReg::kFpcr:
        as_.Movl(dst, State(offsetof(ThreadState, cpu.cached_fpcr)));
        break;
      case SysReg::kFpsr:
        as_.Movl(dst, State(offsetof(ThreadState, cpu.emulated_fpsr)));
        break;
      default:
        return CallInterpreter(args);
    }
    FinishWrite(args.rt, dst, true);
    return;
  }
  if (args.reg != SysReg::kTpidrEl0) {
    return CallInterpreter(args);
  }
  if (args.read) {
    as_.Movq(as_.rcx, State(kTlsOffset));
    StoreReg(args.rt, as_.rcx, true);
  } else {
    LoadReg(as_.rcx, args.rt, true);
    as_.Movq(State(kTlsOffset), as_.rcx);
  }
}

// ---- Memory ----

void LiteTranslator::ApplyTbi(Register addr) {
  LoadTbiAddress(addr, addr);
}

void LiteTranslator::LoadTbiAddress(Register dst, Register src) {
  // EL0 Top Byte Ignore: bits 63:56 don't take part in addressing.
  // Addresses at or above 2^47 are non-canonical on the host: the access
  // raises a #GP without an address, which the host signal handler turns
  // into a request to interpret the instruction at its recovery point
  // (LeaveAtRecovery), so the interpreter raises Linux's SEGV_MAPERR.
  if (host_platform::kHasBMI2) {
    as_.Bzhiq(dst, src, as_.r10);  // r10 = 56 (SetTbiIndex)
    return;
  }
  if (dst != src) {
    as_.Movq(dst, src);
  }
  as_.Shlq(dst, int8_t{8});
  as_.Shrq(dst, int8_t{8});
}

void LiteTranslator::SetTbiIndex() {
  if (host_platform::kHasBMI2) {
    as_.Movl(as_.r10, 56);
  }
}

void LiteTranslator::RecoveryPoint() {
  Assembler::Label* label = as_.MakeLabel();
  as_.SetRecoveryPoint(label);
  recoveries_.push_back({label, pc_, cache_});
}

void LiteTranslator::EmitRecoveryCode() {
  for (const SideExit& exit : side_exits_) {
    as_.Bind(exit.label);
    EmitExitTo(exit.target, exit.cache);
  }
  for (const SimdSlowPath& path : simd_slow_paths_) {
    as_.Bind(path.label);
    EmitCacheWriteback(path.guard_cache);
    CountForProfile(ProfileKind::kSlowPath, path.pc);
    as_.Movq(as_.rdi, static_cast<int64_t>(path.pc));
    as_.Movq(State(offsetof(ThreadState, cpu.insn_addr)), as_.rdi);
    as_.Movq(State(offsetof(ThreadState, residence)), kOutsideGeneratedCode);
    as_.Movq(as_.rdi, as_.rbp);
    as_.Movq(as_.rsi, reinterpret_cast<int64_t>(path.args));
    bool (*helper)(ThreadState*, const SimdArgs&) = &ExecuteDecoded<SimdArgs>;
    as_.Call(reinterpret_cast<const void*>(helper));
    as_.Movq(State(offsetof(ThreadState, residence)), kInsideGeneratedCode);
    SetTbiIndex();
    as_.Testb(as_.rax, as_.rax);
    Assembler::Label* raised = as_.MakeLabel();
    as_.Jcc(Condition::kNotZero, *raised);
    if (path.exit_after) {
      EmitExitTo(path.pc + 4, RegCache{});  // ThreadState is up to date
    } else {
      EmitCacheReload(path.resume_cache);
      as_.Jmp(*path.resume);
    }
    // As in CallInterpreter: leave with insn_addr as the handler left it.
    as_.Bind(raised);
    as_.Movq(as_.rax, State(offsetof(ThreadState, cpu.insn_addr)));
    EmitExitGeneratedCode(&as_, as_.rax);
  }
  // RaiseSynchronousGuestSignal runs the guest handler right away, which may
  // have redirected execution through its ucontext: keep that insn_addr.
  for (Assembler::Label* label : raised_exits_) {
    as_.Bind(label);
    as_.Movq(as_.rax, State(offsetof(ThreadState, cpu.insn_addr)));
    EmitExitGeneratedCode(&as_, as_.rax);
  }
  // Interpret one instruction, then continue wherever it left the PC (a
  // fault leaves it on the instruction with the guest signal pending).
  for (const Recovery& path : interpret_paths_) {
    as_.Bind(path.label);
    EmitCacheWriteback(path.cache);
    as_.Movq(as_.rdi, static_cast<int64_t>(path.pc));
    as_.Movq(State(offsetof(ThreadState, cpu.insn_addr)), as_.rdi);
    as_.Movq(State(offsetof(ThreadState, residence)), kOutsideGeneratedCode);
    as_.Movq(as_.rdi, as_.rbp);
    as_.Call(reinterpret_cast<const void*>(&InterpretInsn));
    as_.Movq(State(offsetof(ThreadState, residence)), kInsideGeneratedCode);
    as_.Movq(as_.rax, State(offsetof(ThreadState, cpu.insn_addr)));
    EmitIndirectDispatch(&as_, as_.rax);
  }

  // A fault at a recovery point lands here: the instruction's state is still
  // unmodified, so leave with its PC and let the guest signal be delivered
  // (or, for a #GP, interpret it first: LeaveAtRecovery).
  if (!recoveries_.empty()) {
    Assembler::Label* leave = as_.MakeLabel();
    for (const Recovery& recovery : recoveries_) {
      as_.Bind(recovery.label);
      EmitCacheWriteback(recovery.cache);
      as_.Movq(as_.rsi, static_cast<int64_t>(recovery.pc));
      as_.Jmp(*leave);
    }
    as_.Bind(leave);
    as_.Movq(as_.rdi, as_.rbp);
    as_.Movq(State(offsetof(ThreadState, residence)), kOutsideGeneratedCode);
    as_.Call(reinterpret_cast<const void*>(&LeaveAtRecovery));
    as_.Movq(State(offsetof(ThreadState, residence)), kInsideGeneratedCode);
    EmitExitGeneratedCode(&as_, as_.rax);
  }
}

// rdx holds the (TBI-cleared) address; uses rax and xmm0.
bool LiteTranslator::EmitMemAccess(MemOp op, uint8_t size_log2, uint8_t rt, Register addr) {
  Operand mem{.base = addr};
  unsigned size = 1u << size_log2;
  switch (op) {
    case MemOp::kPrefetch:
      return true;
    case MemOp::kStore: {
      Register value = GetRegForRead(rt, as_.rax);
      RecoveryPoint();
      switch (size) {
        case 1:
          as_.Movb(mem, value);
          break;
        case 2:
          as_.Movw(mem, value);
          break;
        case 4:
          as_.Movl(mem, value);
          break;
        default:
          as_.Movq(mem, value);
          break;
      }
      return true;
    }
    case MemOp::kLoad: {
      // Straight into the destination: a faulting load writes nothing.
      Register dst = GetRegForWrite(rt, as_.rax);
      RecoveryPoint();
      switch (size) {
        case 1:
          as_.Movzxbl(dst, mem);
          break;
        case 2:
          as_.Movzxwl(dst, mem);
          break;
        case 4:
          as_.Movl(dst, mem);
          break;
        default:
          as_.Movq(dst, mem);
          break;
      }
      FinishWrite(rt, dst, true);
      return true;
    }
    case MemOp::kLoadSigned32: {
      Register dst = GetRegForWrite(rt, as_.rax);
      RecoveryPoint();
      size == 1 ? as_.Movsxbl(dst, mem) : as_.Movsxwl(dst, mem);
      FinishWrite(rt, dst, false);
      return true;
    }
    case MemOp::kLoadSigned64: {
      Register dst = GetRegForWrite(rt, as_.rax);
      RecoveryPoint();
      size == 1   ? as_.Movsxbq(dst, mem)
      : size == 2 ? as_.Movsxwq(dst, mem)
                  : as_.Movsxlq(dst, mem);
      FinishWrite(rt, dst, true);
      return true;
    }
    case MemOp::kLoadFp:
      RecoveryPoint();
      if (size == 16) {
        as_.Movdqu(as_.xmm0, mem);
        StoreV(rt, as_.xmm0);
        return true;
      }
      switch (size) {
        case 1:
          as_.Movzxbl(as_.rax, mem);
          break;
        case 2:
          as_.Movzxwl(as_.rax, mem);
          break;
        case 4:
          as_.Movl(as_.rax, mem);
          break;
        default:
          as_.Movq(as_.rax, mem);
          break;
      }
      as_.Movq(as_.xmm0, as_.rax);  // zeroes the rest of the register
      StoreV(rt, as_.xmm0);
      return true;
    case MemOp::kStoreFp:
      if (size == 16) {
        LoadV(as_.xmm0, rt);
        RecoveryPoint();
        as_.Movdqu(mem, as_.xmm0);
        return true;
      }
      LoadV(as_.xmm0, rt);
      as_.Movq(as_.rax, as_.xmm0);
      RecoveryPoint();
      switch (size) {
        case 1:
          as_.Movb(mem, as_.rax);
          break;
        case 2:
          as_.Movw(mem, as_.rax);
          break;
        case 4:
          as_.Movl(mem, as_.rax);
          break;
        default:
          as_.Movq(mem, as_.rax);
          break;
      }
      return true;
  }
  return false;
}

void LiteTranslator::LoadLiteral(const LoadLiteralArgs& args) {
  if (args.op == MemOp::kPrefetch) {
    return;
  }
  as_.Movq(as_.rdx, static_cast<int64_t>(pc_ + args.offset));
  EmitMemAccess(args.op, args.size_log2, args.rt, as_.rdx);
}

void LiteTranslator::LoadStoreImm(const LoadStoreImmArgs& args) {
  if (args.op == MemOp::kPrefetch) {
    return;
  }
  Register base = GetRegForRead(args.rn, as_.rcx);
  auto offset = static_cast<int32_t>(args.offset);
  if (args.mode != IndexMode::kPostIndex && offset) {
    as_.Leaq(as_.rdx, {.base = base, .disp = offset});
    if (args.rn != kRegSP) {  // SP is never tagged (docs/jit.md)
      ApplyTbi(as_.rdx);
    }
  } else if (args.rn != kRegSP) {
    LoadTbiAddress(as_.rdx, base);
  } else {
    as_.Movq(as_.rdx, base);
  }
  if (args.mode != IndexMode::kOffset && args.rt == args.rn && base != as_.rcx) {
    // A load into the base register (CONSTRAINED UNPREDICTABLE): as the
    // interpreter and qemu, the writeback wins, from the old base.
    as_.Movq(as_.rcx, base);
    base = as_.rcx;
  }
  EmitMemAccess(args.op, args.size_log2, args.rt, as_.rdx);
  if (args.mode != IndexMode::kOffset) {
    Register wb = GetRegForWrite(args.rn, as_.rcx);
    as_.Leaq(wb, {.base = base, .disp = offset});
    FinishWrite(args.rn, wb, true);
  }
}

void LiteTranslator::LoadStoreReg(const LoadStoreRegArgs& args) {
  if (args.op == MemOp::kPrefetch) {
    return;
  }
  Register base = GetRegForRead(args.rn, as_.rcx);
  Register index = GetRegForRead(args.rm, as_.rdx);
  if ((args.ext == Extend::kUXTX || args.ext == Extend::kSXTX) && args.shift <= 3) {
    as_.Leaq(as_.rdx, {.base = base,
                       .index = index,
                       .scale = static_cast<Assembler::ScaleFactor>(args.shift)});
  } else {
    if (index != as_.rdx) {
      as_.Movq(as_.rdx, index);
    }
    ExtendReg(as_.rdx, args.ext, args.shift);
    as_.Addq(as_.rdx, base);
  }
  ApplyTbi(as_.rdx);
  EmitMemAccess(args.op, args.size_log2, args.rt, as_.rdx);
}

void LiteTranslator::LoadStorePair(const LoadStorePairArgs& args) {
  unsigned size = 1u << args.size_log2;
  LoadReg(as_.rcx, args.rn, true);
  as_.Movq(as_.rdx, as_.rcx);
  if (args.mode != IndexMode::kPostIndex && args.offset) {
    as_.Addq(as_.rdx, static_cast<int32_t>(args.offset));
  }
  if (args.rn != kRegSP) {  // SP is never tagged (docs/jit.md)
    ApplyTbi(as_.rdx);
  }
  Operand first{.base = as_.rdx};
  Operand second{.base = as_.rdx, .disp = static_cast<int32_t>(size)};

  if (args.load) {
    // Both loads before any register write: a fault leaves them unchanged.
    if (args.fp && size == 16) {
      RecoveryPoint();
      as_.Movdqu(as_.xmm0, first);
      RecoveryPoint();
      as_.Movdqu(as_.xmm1, second);
      StoreV(args.rt, as_.xmm0);
      StoreV(args.rt2, as_.xmm1);
    } else {
      RecoveryPoint();
      size == 8 ? as_.Movq(as_.rax, first) : as_.Movl(as_.rax, first);
      RecoveryPoint();
      size == 8 ? as_.Movq(as_.r8, second) : as_.Movl(as_.r8, second);
      if (args.fp) {
        as_.Movq(as_.xmm0, as_.rax);  // zeroes the rest of the register
        StoreV(args.rt, as_.xmm0);
        as_.Movq(as_.xmm0, as_.r8);
        StoreV(args.rt2, as_.xmm0);
      } else {
        if (args.sign_extend) {
          as_.Movsxlq(as_.rax, as_.rax);
          as_.Movsxlq(as_.r8, as_.r8);
        }
        StoreReg(args.rt, as_.rax, true);
        StoreReg(args.rt2, as_.r8, true);
      }
    }
  } else if (args.fp && size == 16) {
    if (host_platform::kHasAVX) {
      // One 32-byte store: all or nothing, and the fault address is the
      // first faulting byte, as for the interpreter.
      LoadV(as_.xmm0, args.rt);
      LoadV(as_.xmm1, args.rt2);
      as_.Vinsertf128(as_.ymm0, as_.ymm0, as_.xmm1, int8_t{1});
      RecoveryPoint();
      as_.Vmovdqu(first, as_.ymm0);
      as_.Vzeroupper();
    } else {
      // Lower half first (the right fault address unless only the upper
      // half faults, which then leaves the lower half written).
      LoadV(as_.xmm0, args.rt);
      LoadV(as_.xmm1, args.rt2);
      RecoveryPoint();
      as_.Movdqu(first, as_.xmm0);
      RecoveryPoint();
      as_.Movdqu(second, as_.xmm1);
    }
  } else {
    // One host store for the whole pair: all of it or nothing is written.
    if (args.fp) {
      LoadV(as_.xmm0, args.rt);
      as_.Movq(as_.rax, as_.xmm0);
      LoadV(as_.xmm0, args.rt2);
      as_.Movq(as_.r8, as_.xmm0);
    } else {
      LoadReg(as_.rax, args.rt, true);
      LoadReg(as_.r8, args.rt2, true);
    }
    if (size == 4) {
      as_.Movl(as_.rax, as_.rax);
      as_.Shlq(as_.r8, int8_t{32});
      as_.Orq(as_.rax, as_.r8);
      RecoveryPoint();
      as_.Movq(first, as_.rax);
    } else {
      as_.Movq(as_.xmm0, as_.rax);
      as_.Movq(as_.xmm1, as_.r8);
      as_.Punpcklqdq(as_.xmm0, as_.xmm1);
      RecoveryPoint();
      as_.Movdqu(first, as_.xmm0);
    }
  }
  if (args.mode != IndexMode::kOffset) {
    as_.Addq(as_.rcx, static_cast<int32_t>(args.offset));
    StoreReg(args.rn, as_.rcx, true);
  }
}

}  // namespace berberis::arm64
