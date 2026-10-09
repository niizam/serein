// A64 interpreter (tier 0): semantics for everything decoded by
// berberis/decoder/arm64/decoder.h.
//
// Written from the Arm Architecture Reference Manual (DDI 0487), chapter C6
// "A64 Base Instruction Descriptions" and the shared pseudocode
// (AddWithCarry, ConditionHolds, ShiftReg, ExtendReg). Clean-room: see
// docs/clean-room.md. Conventions (register numbering, flag layout) are in
// docs/arm64-port.md.

//
// Private header: the Interpreter class is shared by interpreter.cc (integer,
// system, memory) and interpreter_simd.cc (SIMD&FP).

#ifndef BERBERIS_SRC_ARM64_INTERPRETER_INTERPRETER_IMPL_H_
#define BERBERIS_SRC_ARM64_INTERPRETER_INTERPRETER_IMPL_H_

#include <signal.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "berberis/runtime_primitives/runtime_library.h"  // InvalidateGuestRange
#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/interpreter/arm64/interpreter.h"
#include "berberis/kernel_api/run_guest_syscall.h"
#include "berberis/runtime_primitives/arm64/synchronous_signal.h"
#include "berberis/runtime_primitives/interpret_helpers.h"
#include "berberis/runtime_primitives/memory_region_reservation.h"

#include "guest_memory.h"

namespace berberis {

namespace arm64 {

inline uint64_t Truncate(bool sf, uint64_t value) {
  return sf ? value : static_cast<uint32_t>(value);
}

inline bool Msb(bool sf, uint64_t value) {
  return (value >> (sf ? 63 : 31)) & 1;
}

inline uint64_t SignExtend(uint64_t value, unsigned bits) {
  return static_cast<uint64_t>(static_cast<int64_t>(value << (64 - bits)) >> (64 - bits));
}

inline uint64_t RotateRight(uint64_t value, unsigned amount, unsigned datasize) {
  if (amount == 0) {
    return value;
  }
  uint64_t result = (value >> amount) | (value << (datasize - amount));
  return datasize == 64 ? result : static_cast<uint32_t>(result);
}

// ShiftReg() for a value already truncated to the operation size; amount < datasize.
inline uint64_t ShiftValue(bool sf, uint64_t value, Shift shift, unsigned amount) {
  switch (shift) {
    case Shift::kLSL:
      return Truncate(sf, value << amount);
    case Shift::kLSR:
      return value >> amount;
    case Shift::kASR:
      return Truncate(sf, static_cast<uint64_t>(
                              static_cast<int64_t>(SignExtend(value, sf ? 64 : 32)) >> amount));
    case Shift::kROR:
      return RotateRight(value, amount, sf ? 64 : 32);
  }
  __builtin_unreachable();
}

// ExtendReg(): extend the low bits selected by ext, then shift left.
inline uint64_t ExtendValue(uint64_t value, Extend ext, unsigned shift) {
  switch (ext) {
    case Extend::kUXTB:
      value = static_cast<uint8_t>(value);
      break;
    case Extend::kUXTH:
      value = static_cast<uint16_t>(value);
      break;
    case Extend::kUXTW:
      value = static_cast<uint32_t>(value);
      break;
    case Extend::kSXTB:
      value = SignExtend(value, 8);
      break;
    case Extend::kSXTH:
      value = SignExtend(value, 16);
      break;
    case Extend::kSXTW:
      value = SignExtend(value, 32);
      break;
    case Extend::kUXTX:
    case Extend::kSXTX:
      break;
  }
  return value << shift;
}

// CRC32/CRC32C as defined by the Arm ARM: bit-reflected, no pre/post inversion.
inline uint32_t Crc32Update(uint32_t acc,
                            uint64_t value,
                            unsigned bytes,
                            uint32_t reflected_poly) {
  for (unsigned i = 0; i < bytes; i++) {
    acc ^= (value >> (8 * i)) & 0xff;
    for (int bit = 0; bit < 8; bit++) {
      acc = (acc >> 1) ^ (reflected_poly & (0u - (acc & 1)));
    }
  }
  return acc;
}

inline constexpr uint32_t kCrc32Poly = 0xedb88320;   // 0x04C11DB7 reflected
inline constexpr uint32_t kCrc32cPoly = 0x82f63b78;  // 0x1EDC6F41 reflected

// System register values reported to the guest. See docs/arm64-port.md.
// FPCR: AHP, DN, FZ, RMode are implemented; trap enables are RAZ/WI as on
// most Arm cores; FZ16 and other later bits are RES0 in our profile.
inline constexpr uint32_t kFpcrMask = 0x07c00000;
// FPSR: cumulative flags IOC, DZC, OFC, UFC, IXC, IDC and QC.
inline constexpr uint32_t kFpsrMask = 0x0800009f;
// DC ZVA zeroes 64 bytes: DCZID_EL0.BS = log2(64 / 4) = 4, DZP = 0.
inline constexpr uint64_t kDcZvaBlockSize = 64;
inline constexpr uint64_t kDczidEl0 = 4;
// CTR_EL0: RES1 bit 31, CWG = ERG = DminLine = IminLine = 4 (64 bytes),
// L1Ip = PIPT, IDC = DIC = 0 (guests must clean/invalidate explicitly).
inline constexpr uint64_t kCtrEl0 = 0x8444c004;
// MIDR_EL1: implementer 0x00 ("reserved for software use"), architecture
// 0xf (features in ID registers), part 0, revision 0. Claims no real CPU, so
// guest libraries pick their generic code paths.
inline constexpr uint64_t kMidrEl1 = 0x000f0000;

// Atomic helpers on guest memory. All use sequentially consistent ordering:
// x86 locked instructions are full barriers anyway, and it covers every
// acquire/release variant. Callers check alignment and probe the address
// first (Interpreter::CheckAtomicAccess).

template <typename T>
T CompareAndSwapValue(uint64_t addr, T expected, T desired) {
  __atomic_compare_exchange_n(
      ToHostAddr<T>(addr), &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return expected;  // the old memory value, whether or not the exchange happened
}

template <typename T>
T AtomicRmwValue(AtomicOp op, uint64_t addr, T operand) {
  T* ptr = ToHostAddr<T>(addr);
  switch (op) {
    case AtomicOp::kAdd:
      return __atomic_fetch_add(ptr, operand, __ATOMIC_SEQ_CST);
    case AtomicOp::kClr:
      return __atomic_fetch_and(ptr, static_cast<T>(~operand), __ATOMIC_SEQ_CST);
    case AtomicOp::kEor:
      return __atomic_fetch_xor(ptr, operand, __ATOMIC_SEQ_CST);
    case AtomicOp::kSet:
      return __atomic_fetch_or(ptr, operand, __ATOMIC_SEQ_CST);
    case AtomicOp::kSwp:
      return __atomic_exchange_n(ptr, operand, __ATOMIC_SEQ_CST);
    default:
      break;
  }
  using S = std::make_signed_t<T>;
  T old = __atomic_load_n(ptr, __ATOMIC_RELAXED);
  T desired;
  do {
    switch (op) {
      case AtomicOp::kSmax:
        desired = static_cast<S>(old) > static_cast<S>(operand) ? old : operand;
        break;
      case AtomicOp::kSmin:
        desired = static_cast<S>(old) < static_cast<S>(operand) ? old : operand;
        break;
      case AtomicOp::kUmax:
        desired = old > operand ? old : operand;
        break;
      default:  // kUmin
        desired = old < operand ? old : operand;
        break;
    }
  } while (!__atomic_compare_exchange_n(
      ptr, &old, desired, true, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
  return old;
}

// Dispatches a size_log2 (0..3) to the unsigned type of that size.
template <typename Fn>
inline uint64_t WithSize(uint8_t size_log2, Fn fn) {
  switch (size_log2) {
    case 0:
      return fn(uint8_t{});
    case 1:
      return fn(uint16_t{});
    case 2:
      return fn(uint32_t{});
    default:
      return fn(uint64_t{});
  }
}

class Interpreter {
 public:
  explicit Interpreter(ThreadState* state)
      : state_(state), cpu_(state->cpu), pc_(state->cpu.insn_addr) {}

  void FinalizeInsn() {
    if (!branch_taken_ && !exception_raised_) {
      cpu_.insn_addr = pc_ + 4;
    }
  }

  // A syscall may have changed the memory map or queued signals, so it ends
  // a run of interpreted instructions like an exception does.
  InsnResult Result() const {
    if (exception_raised_ || ends_run_) {
      return InsnResult::kStop;
    }
    return branch_taken_ ? InsnResult::kBranch : InsnResult::kNext;
  }

  // ---- Decoder consumer interface ----

  void Undefined() {
    UndefinedInsn(pc_);
    // A guest SIGILL handler runs at the next sync point; insn_addr must keep
    // pointing at the faulting instruction.
    exception_raised_ = true;
  }

  void Nop() {}

  void PcRel(const PcRelArgs& args) {
    uint64_t base = args.page ? (pc_ & ~uint64_t{0xfff}) : pc_;
    SetReg(true, args.rd, base + args.offset);
  }

  void AddSubImm(const AddSubImmArgs& args) {
    SetReg(args.sf,
           args.rd,
           AddSub(args.sf, args.sub, args.set_flags, GetReg(args.sf, args.rn), args.imm));
  }

  void LogicalImm(const LogicalImmArgs& args) {
    SetReg(args.sf, args.rd, Logical(args.sf, args.op, GetReg(args.sf, args.rn), args.imm));
  }

  void MoveWide(const MoveWideArgs& args) {
    uint64_t imm = uint64_t{args.imm16} << args.shift;
    uint64_t result;
    switch (args.op) {
      case MoveWideOp::kMovN:
        result = ~imm;
        break;
      case MoveWideOp::kMovZ:
        result = imm;
        break;
      case MoveWideOp::kMovK:
        result = (GetReg(true, args.rd) & ~(uint64_t{0xffff} << args.shift)) | imm;
        break;
    }
    SetReg(args.sf, args.rd, result);
  }

  void Bitfield(const BitfieldArgs& args) {
    uint64_t src = GetReg(args.sf, args.rn);
    uint64_t dst = args.op == BitfieldOp::kBfm ? GetReg(args.sf, args.rd) : 0;
    uint64_t bot =
        (dst & ~args.wmask) | (RotateRight(src, args.immr, args.sf ? 64 : 32) & args.wmask);
    uint64_t top;
    switch (args.op) {
      case BitfieldOp::kSbfm:
        top = ((src >> args.imms) & 1) ? ~uint64_t{0} : 0;  // Replicate(src<S>)
        break;
      case BitfieldOp::kBfm:
        top = dst;
        break;
      case BitfieldOp::kUbfm:
        top = 0;
        break;
    }
    SetReg(args.sf, args.rd, (top & ~args.tmask) | (bot & args.tmask));
  }

  void Extract(const ExtractArgs& args) {
    uint64_t hi = GetReg(args.sf, args.rn);
    uint64_t lo = GetReg(args.sf, args.rm);
    uint64_t result;
    if (args.sf) {
      result = args.lsb == 0 ? lo : (lo >> args.lsb) | (hi << (64 - args.lsb));
    } else {
      result = ((hi << 32) | lo) >> args.lsb;
    }
    SetReg(args.sf, args.rd, result);
  }

  void CondBranch(const CondBranchArgs& args) {
    if (ConditionHolds(args.cond)) {
      Branch(pc_ + args.offset);
    }
  }

  void BranchImm(const BranchImmArgs& args) {
    if (args.link) {
      SetReg(true, 30, pc_ + 4);
    }
    Branch(pc_ + args.offset);
  }

  void BranchReg(const BranchRegArgs& args) {
    uint64_t target = GetReg(true, args.rn);  // read before BLR writes X30
    if (args.op == BranchRegOp::kBlr) {
      SetReg(true, 30, pc_ + 4);
    }
    Branch(target);
  }

  void CompareBranch(const CompareBranchArgs& args) {
    if ((GetReg(args.sf, args.rt) != 0) == args.nonzero) {
      Branch(pc_ + args.offset);
    }
  }

  void TestBranch(const TestBranchArgs& args) {
    if (((GetReg(true, args.rt) >> args.bit) & 1) == args.nonzero) {
      Branch(pc_ + args.offset);
    }
  }

  void Svc(const ExceptionArgs&) {
    // The syscall number is in X8, arguments in X0-X5, the result goes to X0.
    // insn_addr stays on the svc meanwhile, as upstream's clone emulation
    // expects (AdvanceInsnAddrBeyondSyscall for the child).
    RunGuestSyscall(state_);
    ends_run_ = true;
    // A guest signal handler that ran during the syscall may have redirected
    // execution through its ucontext; keep that pc.
    if (cpu_.insn_addr != pc_) {
      branch_taken_ = true;
    }
  }

  void Brk(const ExceptionArgs&) {
    // As the kernel reports a BRK it doesn't use itself.
    RaiseSynchronousGuestSignal(SIGTRAP, TRAP_BRKPT, pc_);
    exception_raised_ = true;
  }

  void Barrier(const BarrierArgs& args) {
    switch (args.op) {
      case BarrierOp::kClrex:
        cpu_.reservation_address = kNullGuestAddr;
        break;
      case BarrierOp::kDsb:
      case BarrierOp::kDmb:
        std::atomic_thread_fence(std::memory_order_seq_cst);
        break;
      case BarrierOp::kIsb:
        // Nothing to synchronize in the interpreter. The JIT (M6) must treat
        // this as a point after which modified code is re-read.
        break;
    }
  }

  void SystemRegister(const SystemRegisterArgs& args) {
    switch (args.reg) {
      case SysReg::kFpcr:
        if (args.read) {
          SetReg(true, args.rt, cpu_.cached_fpcr);
        } else {
          cpu_.cached_fpcr = static_cast<uint32_t>(GetReg(true, args.rt)) & kFpcrMask;
        }
        break;
      case SysReg::kFpsr:
        if (args.read) {
          SetReg(true, args.rt, cpu_.emulated_fpsr);
        } else {
          cpu_.emulated_fpsr = static_cast<uint32_t>(GetReg(true, args.rt)) & kFpsrMask;
        }
        break;
      case SysReg::kDczidEl0:
        SetReg(true, args.rt, kDczidEl0);
        break;
      case SysReg::kCtrEl0:
        SetReg(true, args.rt, kCtrEl0);
        break;
      case SysReg::kMidrEl1:
        SetReg(true, args.rt, kMidrEl1);
        break;
      case SysReg::kNzcv:
        if (args.read) {
          SetReg(true, args.rt, uint64_t{GetNzcv()} << 28);
        } else {
          SetNzcv(static_cast<uint8_t>((GetReg(true, args.rt) >> 28) & 0xf));
        }
        break;
      case SysReg::kTpidrEl0:
        if (args.read) {
          SetReg(true, args.rt, GetTlsAddr(*state_));
        } else {
          SetTlsAddr(*state_, GetReg(true, args.rt));
        }
        break;
    }
  }

  void CacheMaintenance(const CacheOpArgs& args) {
    switch (args.op) {
      case CacheOp::kDcZva: {
        // The aligned block lies within one page, so one probe covers it.
        uint64_t addr = GetReg(true, args.rt) & ~uint64_t{kDcZvaBlockSize - 1};
        if (!PrepareDataAccess(addr, kDcZvaBlockSize)) {
          break;
        }
        if (GuestProbeWrite(ToHostAddr<void>(addr))) {
          exception_raised_ = true;
          break;
        }
        memset(ToHostAddr<void>(addr), 0, kDcZvaBlockSize);
        break;
      }
      case CacheOp::kDcClean:
      case CacheOp::kDcCleanInvalidate:
        // Coherent host memory: nothing to do.
        break;
      case CacheOp::kIcInvalidate: {
        // Code was written (JITs, self-modifying code): drop translations of
        // the instruction cache line (CTR_EL0.IminLine). The lite translator
        // leaves IC IVAU to the interpreter so this always runs.
        constexpr uint64_t kIcacheLineSize = 4u << (kCtrEl0 & 0xf);
        uint64_t line = (GetReg(true, args.rt) << 8 >> 8) & ~(kIcacheLineSize - 1);
        InvalidateGuestRange(line, line + kIcacheLineSize);
        break;
      }
    }
  }

  void LoadLiteral(const LoadLiteralArgs& args) {
    MemAccess(args.op, args.size_log2, args.rt, pc_ + args.offset);
  }

  void LoadStoreImm(const LoadStoreImmArgs& args) {
    uint64_t base = GetReg(true, args.rn);
    uint64_t addr = args.mode == IndexMode::kPostIndex ? base : base + args.offset;
    MemAccess(args.op, args.size_log2, args.rt, addr);
    if (args.mode != IndexMode::kOffset && !exception_raised_) {
      SetReg(true, args.rn, base + args.offset);
    }
  }

  void LoadStoreReg(const LoadStoreRegArgs& args) {
    uint64_t offset = ExtendValue(GetReg(true, args.rm), args.ext, args.shift);
    MemAccess(args.op, args.size_log2, args.rt, GetReg(true, args.rn) + offset);
  }

  void LoadStorePair(const LoadStorePairArgs& args) {
    uint64_t base = GetReg(true, args.rn);
    uint64_t addr = args.mode == IndexMode::kPostIndex ? base : base + args.offset;
    unsigned size = 1u << args.size_log2;
    if (args.fp) {
      if (args.load) {
        __uint128_t first = LoadVector(addr, size);
        __uint128_t second = LoadVector(addr + size, size);
        if (exception_raised_) {
          return;
        }
        cpu_.v[args.rt] = first;
        cpu_.v[args.rt2] = second;
      } else {
        if (!ProbeStoreRange(addr, 2 * size)) {
          return;
        }
        StoreVector(addr, cpu_.v[args.rt], size);
        if (!exception_raised_) {
          StoreVector(addr + size, cpu_.v[args.rt2], size);
        }
      }
    } else if (args.load) {
      uint64_t first = LoadValue(addr, size);
      uint64_t second = LoadValue(addr + size, size);
      if (exception_raised_) {
        return;
      }
      if (args.sign_extend) {
        first = SignExtend(first, 32);
        second = SignExtend(second, 32);
      }
      SetReg(true, args.rt, first);
      SetReg(true, args.rt2, second);
    } else {
      uint64_t first = GetReg(true, args.rt);
      uint64_t second = GetReg(true, args.rt2);
      if (!ProbeStoreRange(addr, 2 * size)) {
        return;
      }
      StoreValue(addr, first, size);
      if (!exception_raised_) {
        StoreValue(addr + size, second, size);
      }
    }
    if (exception_raised_) {
      return;
    }
    if (args.mode != IndexMode::kOffset) {
      SetReg(true, args.rn, base + args.offset);
    }
  }

  void Ordered(const OrderedArgs& args) {
    uint64_t addr = GetReg(true, args.rn);
    switch (args.op) {
      case OrderedOp::kLoadExclusive:
        return LoadExclusive(args, addr);
      case OrderedOp::kStoreExclusive:
        return StoreExclusive(args, addr);
      case OrderedOp::kLoadAcquire: {
        // Covers LDAR (RCsc) and LDAPR (RCpc); on x86 this is a plain load.
        if (!CheckAtomicAccess(addr, 1u << args.size_log2, false)) {
          return;
        }
        uint64_t value = WithSize(args.size_log2, [&](auto t) -> uint64_t {
          return __atomic_load_n(ToHostAddr<decltype(t)>(addr), __ATOMIC_SEQ_CST);
        });
        return SetReg(true, args.rt, value);
      }
      case OrderedOp::kStoreRelease: {
        // A sequentially consistent store keeps STLR ordered before a later
        // LDAR, which x86's plain stores would not (store-load reordering).
        if (!CheckAtomicAccess(addr, 1u << args.size_log2, true)) {
          return;
        }
        uint64_t value = GetReg(true, args.rt);
        WithSize(args.size_log2, [&](auto t) -> uint64_t {
          using T = decltype(t);
          __atomic_store_n(ToHostAddr<T>(addr), static_cast<T>(value), __ATOMIC_SEQ_CST);
          return 0;
        });
        return;
      }
      case OrderedOp::kCompareAndSwap:
        // CAS faults even when the comparison fails (it's a write access).
        if (!CheckAtomicAccess(addr, (1u << args.size_log2) * (args.pair ? 2 : 1), true)) {
          return;
        }
        return args.pair ? CompareAndSwapPair(args, addr) : CompareAndSwap(args, addr);
    }
  }

  void Atomic(const AtomicArgs& args) {
    uint64_t addr = GetReg(true, args.rn);
    if (!CheckAtomicAccess(addr, 1u << args.size_log2, true)) {
      return;
    }
    uint64_t operand = GetReg(true, args.rs);
    uint64_t old = WithSize(args.size_log2, [&](auto t) -> uint64_t {
      using T = decltype(t);
      return AtomicRmwValue<T>(args.op, addr, static_cast<T>(operand));
    });
    SetReg(true, args.rt, old);  // already zero-extended from the access size
  }

  // SIMD&FP data processing and structure loads/stores (interpreter_simd.cc).
  void Simd(const SimdArgs& args);
  void SimdStruct(const SimdStructArgs& args);

  void LogicalShifted(const LogicalShiftedArgs& args) {
    uint64_t operand2 = ShiftValue(args.sf, GetReg(args.sf, args.rm), args.shift, args.amount);
    if (args.invert) {
      operand2 = ~operand2;
    }
    SetReg(args.sf, args.rd, Logical(args.sf, args.op, GetReg(args.sf, args.rn), operand2));
  }

  void AddSubShifted(const AddSubShiftedArgs& args) {
    uint64_t operand2 = ShiftValue(args.sf, GetReg(args.sf, args.rm), args.shift, args.amount);
    SetReg(args.sf,
           args.rd,
           AddSub(args.sf, args.sub, args.set_flags, GetReg(args.sf, args.rn), operand2));
  }

  void AddSubExtended(const AddSubExtendedArgs& args) {
    uint64_t operand2 = Truncate(args.sf, ExtendValue(GetReg(true, args.rm), args.ext, args.shift));
    SetReg(args.sf,
           args.rd,
           AddSub(args.sf, args.sub, args.set_flags, GetReg(args.sf, args.rn), operand2));
  }

  void AddSubCarry(const AddSubCarryArgs& args) {
    uint64_t operand2 = GetReg(args.sf, args.rm);
    if (args.sub) {
      operand2 = ~operand2;
    }
    SetReg(args.sf,
           args.rd,
           AddWithCarry(args.sf, GetReg(args.sf, args.rn), operand2, FlagC(), args.set_flags));
  }

  void CondCompare(const CondCompareArgs& args) {
    if (!ConditionHolds(args.cond)) {
      SetNzcv(args.nzcv);
      return;
    }
    uint64_t operand2 = args.imm_form ? args.rm_or_imm : GetReg(args.sf, args.rm_or_imm);
    AddSub(args.sf, args.sub, true, GetReg(args.sf, args.rn), operand2);
  }

  void CondSelect(const CondSelectArgs& args) {
    uint64_t result;
    if (ConditionHolds(args.cond)) {
      result = GetReg(args.sf, args.rn);
    } else {
      uint64_t m = GetReg(args.sf, args.rm);
      switch (args.op) {
        case CondSelectOp::kCsel:
          result = m;
          break;
        case CondSelectOp::kCsinc:
          result = m + 1;
          break;
        case CondSelectOp::kCsinv:
          result = ~m;
          break;
        case CondSelectOp::kCsneg:
          result = 0 - m;
          break;
      }
    }
    SetReg(args.sf, args.rd, result);
  }

  void DataProc3(const DataProc3Args& args) {
    uint64_t n = GetReg(true, args.rn);
    uint64_t m = GetReg(true, args.rm);
    uint64_t a = GetReg(true, args.ra);
    uint64_t result;
    switch (args.op) {
      case DataProc3Op::kMadd:
        result = a + n * m;
        break;
      case DataProc3Op::kMsub:
        result = a - n * m;
        break;
      case DataProc3Op::kSmaddl:
        result = a + SignExtend(n, 32) * SignExtend(m, 32);
        break;
      case DataProc3Op::kSmsubl:
        result = a - SignExtend(n, 32) * SignExtend(m, 32);
        break;
      case DataProc3Op::kUmaddl:
        result = a + uint64_t{static_cast<uint32_t>(n)} * static_cast<uint32_t>(m);
        break;
      case DataProc3Op::kUmsubl:
        result = a - uint64_t{static_cast<uint32_t>(n)} * static_cast<uint32_t>(m);
        break;
      case DataProc3Op::kSmulh:
        result = static_cast<uint64_t>(
            (__int128{static_cast<int64_t>(n)} * static_cast<int64_t>(m)) >> 64);
        break;
      case DataProc3Op::kUmulh:
        result = static_cast<uint64_t>((static_cast<unsigned __int128>(n) * m) >> 64);
        break;
    }
    SetReg(args.sf, args.rd, result);
  }

  void DataProc2(const DataProc2Args& args) {
    unsigned datasize = args.sf ? 64 : 32;
    uint64_t n = GetReg(args.sf, args.rn);
    uint64_t m = GetReg(args.sf, args.rm);
    uint64_t result;
    switch (args.op) {
      case DataProc2Op::kUdiv:
        result = m == 0 ? 0 : n / m;
        break;
      case DataProc2Op::kSdiv:
        result = SignedDivide(args.sf, n, m);
        break;
      case DataProc2Op::kLslv:
        result = ShiftValue(args.sf, n, Shift::kLSL, m % datasize);
        break;
      case DataProc2Op::kLsrv:
        result = ShiftValue(args.sf, n, Shift::kLSR, m % datasize);
        break;
      case DataProc2Op::kAsrv:
        result = ShiftValue(args.sf, n, Shift::kASR, m % datasize);
        break;
      case DataProc2Op::kRorv:
        result = ShiftValue(args.sf, n, Shift::kROR, m % datasize);
        break;
      case DataProc2Op::kCrc32:
      case DataProc2Op::kCrc32c:
        // Accumulator is always Wn; the data is the low 8/16/32/64 bits of Rm.
        result = Crc32Update(static_cast<uint32_t>(GetReg(false, args.rn)),
                             GetReg(true, args.rm),
                             1u << args.crc_size_log2,
                             args.op == DataProc2Op::kCrc32 ? kCrc32Poly : kCrc32cPoly);
        break;
    }
    SetReg(args.sf && args.op != DataProc2Op::kCrc32 && args.op != DataProc2Op::kCrc32c,
           args.rd,
           result);
  }

  void DataProc1(const DataProc1Args& args) {
    unsigned datasize = args.sf ? 64 : 32;
    uint64_t n = GetReg(args.sf, args.rn);
    uint64_t result;
    switch (args.op) {
      case DataProc1Op::kRbit:
        result = __builtin_bitreverse64(n) >> (64 - datasize);
        break;
      case DataProc1Op::kRev16:
        result = ((n & 0x00ff00ff00ff00ffULL) << 8) | ((n >> 8) & 0x00ff00ff00ff00ffULL);
        break;
      case DataProc1Op::kRev32:
        result = __builtin_bswap32(static_cast<uint32_t>(n)) |
                 (uint64_t{__builtin_bswap32(static_cast<uint32_t>(n >> 32))} << 32);
        break;
      case DataProc1Op::kRev:
        result = args.sf ? __builtin_bswap64(n) : __builtin_bswap32(static_cast<uint32_t>(n));
        break;
      case DataProc1Op::kClz:
        result = n == 0 ? datasize : __builtin_clzll(n) - (64 - datasize);
        break;
      case DataProc1Op::kCls: {
        // CountLeadingSignBits(x) = CountLeadingZeroBits(x<N-1:1> EOR x<N-2:0>).
        uint64_t diff = ((n >> 1) ^ n) & ((uint64_t{1} << (datasize - 1)) - 1);
        result = diff == 0 ? datasize - 1 : __builtin_clzll(diff) - (64 - datasize) - 1;
        break;
      }
    }
    SetReg(args.sf, args.rd, result);
  }

 private:
  uint64_t GetReg(bool sf, uint8_t reg) const {
    uint64_t value = reg == kRegZR ? 0 : reg == kRegSP ? cpu_.sp : cpu_.x[reg];
    return Truncate(sf, value);
  }

  // 32-bit writes zero the upper half, including writes to WSP.
  void SetReg(bool sf, uint8_t reg, uint64_t value) {
    value = Truncate(sf, value);
    if (reg == kRegZR) {
      return;
    }
    if (reg == kRegSP) {
      cpu_.sp = value;
    } else {
      cpu_.x[reg] = value;
    }
  }

  // SIMD&FP helpers (interpreter_simd.cc).
  void SimdLaneOp(const SimdArgs& args);
  void SimdWidthChangingOp(const SimdArgs& args);
  void SimdOtherOp(const SimdArgs& args);
  void SetSimdResult(const SimdArgs& args, __uint128_t value);
  // Scalar and vector FP (interpreter_fp.cc), cryptography (interpreter_crypto.cc).
  void SimdFp(const SimdArgs& args);
  void SimdCrypto(const SimdArgs& args);

  void Branch(uint64_t target) {
    cpu_.insn_addr = target;
    branch_taken_ = true;
  }

  // ---- Flags (layout: CPUState::FlagMask, semantics: Arm's; see docs/arm64-port.md) ----

  bool FlagN() const { return cpu_.flags & CPUState::kFlagNegative; }
  bool FlagZ() const { return cpu_.flags & CPUState::kFlagZero; }
  bool FlagC() const { return cpu_.flags & CPUState::kFlagCarry; }
  bool FlagV() const { return cpu_.flags & CPUState::kFlagOverflow; }

  void SetFlags(bool n, bool z, bool c, bool v) {
    cpu_.flags = static_cast<uint16_t>((n ? CPUState::kFlagNegative : 0) |
                                       (z ? CPUState::kFlagZero : 0) |
                                       (c ? CPUState::kFlagCarry : 0) |
                                       (v ? CPUState::kFlagOverflow : 0));
  }

  uint8_t GetNzcv() const {
    return static_cast<uint8_t>((FlagN() << 3) | (FlagZ() << 2) | (FlagC() << 1) | FlagV());
  }
  void SetNzcv(uint8_t nzcv) { SetFlags(nzcv & 8, nzcv & 4, nzcv & 2, nzcv & 1); }

  bool ConditionHolds(Cond cond) const {
    unsigned c = static_cast<unsigned>(cond);
    bool result;
    switch (c >> 1) {
      case 0b000:  // EQ / NE
        result = FlagZ();
        break;
      case 0b001:  // CS / CC
        result = FlagC();
        break;
      case 0b010:  // MI / PL
        result = FlagN();
        break;
      case 0b011:  // VS / VC
        result = FlagV();
        break;
      case 0b100:  // HI / LS
        result = FlagC() && !FlagZ();
        break;
      case 0b101:  // GE / LT
        result = FlagN() == FlagV();
        break;
      case 0b110:  // GT / LE
        result = FlagN() == FlagV() && !FlagZ();
        break;
      default:  // AL / NV: always true, never inverted
        return true;
    }
    return (c & 1) ? !result : result;
  }

  // AddWithCarry(); operands already truncated to the operation size.
  uint64_t AddWithCarry(bool sf, uint64_t x, uint64_t y, bool carry_in, bool set_flags) {
    uint64_t result;
    bool carry_out;
    if (sf) {
      unsigned __int128 sum = static_cast<unsigned __int128>(x) + y + carry_in;
      result = static_cast<uint64_t>(sum);
      carry_out = (sum >> 64) != 0;
    } else {
      uint64_t sum = static_cast<uint64_t>(static_cast<uint32_t>(x)) + static_cast<uint32_t>(y) +
                     carry_in;
      result = static_cast<uint32_t>(sum);
      carry_out = (sum >> 32) != 0;
    }
    if (set_flags) {
      // Signed overflow: both operands differ in sign from the result.
      bool overflow = Msb(sf, (x ^ result) & (y ^ result));
      SetFlags(Msb(sf, result), result == 0, carry_out, overflow);
    }
    return result;
  }

  uint64_t AddSub(bool sf, bool sub, bool set_flags, uint64_t x, uint64_t y) {
    return sub ? AddWithCarry(sf, x, Truncate(sf, ~y), true, set_flags)
               : AddWithCarry(sf, x, y, false, set_flags);
  }

  uint64_t Logical(bool sf, LogicalOp op, uint64_t x, uint64_t y) {
    uint64_t result;
    switch (op) {
      case LogicalOp::kAnd:
      case LogicalOp::kAnds:
        result = x & y;
        break;
      case LogicalOp::kOrr:
        result = x | y;
        break;
      case LogicalOp::kEor:
        result = x ^ y;
        break;
    }
    result = Truncate(sf, result);
    if (op == LogicalOp::kAnds) {
      SetFlags(Msb(sf, result), result == 0, false, false);
    }
    return result;
  }

  // SDIV: division by zero gives 0; INT_MIN / -1 wraps to INT_MIN.
  static uint64_t SignedDivide(bool sf, uint64_t n, uint64_t m) {
    if (m == 0) {
      return 0;
    }
    if (sf) {
      auto sn = static_cast<int64_t>(n);
      auto sm = static_cast<int64_t>(m);
      if (sm == -1) {
        return 0 - n;
      }
      return static_cast<uint64_t>(sn / sm);
    }
    auto sn = static_cast<int32_t>(n);
    auto sm = static_cast<int32_t>(m);
    if (sm == -1) {
      return static_cast<uint32_t>(0 - static_cast<uint32_t>(n));
    }
    return static_cast<uint32_t>(sn / sm);
  }

  void MemAccess(MemOp op, uint8_t size_log2, uint8_t rt, uint64_t addr) {
    unsigned size = 1u << size_log2;
    switch (op) {
      case MemOp::kStore:
        StoreValue(addr, GetReg(true, rt), size);
        break;
      case MemOp::kLoad: {
        uint64_t value = LoadValue(addr, size);
        if (!exception_raised_) {
          SetReg(true, rt, value);
        }
        break;
      }
      case MemOp::kLoadSigned32:
      case MemOp::kLoadSigned64: {
        uint64_t value = LoadValue(addr, size);
        if (!exception_raised_) {
          SetReg(op == MemOp::kLoadSigned64, rt, SignExtend(value, size * 8));
        }
        break;
      }
      case MemOp::kPrefetch:
        // Prefetches never fault.
        break;
      case MemOp::kLoadFp: {
        __uint128_t value = LoadVector(addr, size);
        if (!exception_raised_) {
          cpu_.v[rt] = value;
        }
        break;
      }
      case MemOp::kStoreFp:
        StoreVector(addr, cpu_.v[rt], size);
        break;
    }
  }

  // Exclusive monitor. Single registers (docs/jit.md, "Exclusives"): the
  // load records its address and value in CPUState; the store succeeds if
  // the address matches and memory still holds that value (one host CAS).
  // The translator's templates do the same. Pairs: upstream
  // MemoryRegionReservation (16-byte granule).
  void LoadExclusive(const OrderedArgs& args, uint64_t addr) {
    if (!CheckAtomicAccess(addr, (1u << args.size_log2) * (args.pair ? 2 : 1), false)) {
      return;
    }
    auto order = args.acquire ? std::memory_order_acquire : std::memory_order_relaxed;
    if (!args.pair) {
      uint64_t value = WithSize(args.size_log2, [&](auto t) -> uint64_t {
        return __atomic_load_n(ToHostAddr<decltype(t)>(addr),
                               args.acquire ? __ATOMIC_ACQUIRE : __ATOMIC_RELAXED);
      });
      cpu_.reservation_address = addr;
      cpu_.reservation_value = value;
      SetReg(true, args.rt, value);
    } else if (args.size_log2 == 2) {
      uint64_t value = MemoryRegionReservation::Load<uint64_t>(&cpu_, addr, order);
      SetReg(false, args.rt, value);
      SetReg(false, args.rt2, value >> 32);
    } else {
      auto value = MemoryRegionReservation::Load<__uint128_t>(&cpu_, addr, order);
      SetReg(true, args.rt, static_cast<uint64_t>(value));
      SetReg(true, args.rt2, static_cast<uint64_t>(value >> 64));
    }
  }

  void StoreExclusive(const OrderedArgs& args, uint64_t addr) {
    if (!CheckAtomicAccess(addr, (1u << args.size_log2) * (args.pair ? 2 : 1), true)) {
      return;
    }
    auto order = args.release ? std::memory_order_release : std::memory_order_relaxed;
    uint64_t first = GetReg(true, args.rt);
    uint64_t second = GetReg(true, args.rt2);
    uint32_t status;
    if (!args.pair) {
      GuestAddr reserved = cpu_.reservation_address;
      cpu_.reservation_address = kNullGuestAddr;
      status = static_cast<uint32_t>(WithSize(args.size_log2, [&](auto t) -> uint64_t {
        using T = decltype(t);
        if (reserved != addr) {
          return 1;
        }
        T expected = static_cast<T>(cpu_.reservation_value);
        return __atomic_compare_exchange_n(ToHostAddr<T>(addr), &expected, static_cast<T>(first),
                                           false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)
                   ? 0
                   : 1;
      }));
    } else if (args.size_log2 == 2) {
      uint64_t value = static_cast<uint32_t>(first) | (second << 32);
      status = MemoryRegionReservation::Store<uint64_t>(&cpu_, addr, value, order);
    } else {
      __uint128_t value = first | (static_cast<__uint128_t>(second) << 64);
      status = MemoryRegionReservation::Store<__uint128_t>(&cpu_, addr, value, order);
    }
    SetReg(false, args.rs, status);  // 0 = success, 1 = failure
  }

  void CompareAndSwap(const OrderedArgs& args, uint64_t addr) {
    uint64_t expected = GetReg(true, args.rs);
    uint64_t desired = GetReg(true, args.rt);
    uint64_t old = WithSize(args.size_log2, [&](auto t) -> uint64_t {
      using T = decltype(t);
      return CompareAndSwapValue<T>(addr, static_cast<T>(expected), static_cast<T>(desired));
    });
    SetReg(true, args.rs, old);
  }

  // CASP: rs/rs+1 hold the expected pair, rt/rt+1 the new pair; the first
  // register of each pair goes to the lower address.
  void CompareAndSwapPair(const OrderedArgs& args, uint64_t addr) {
    uint8_t rs2 = static_cast<uint8_t>(args.rs + 1);
    uint8_t rt2 = static_cast<uint8_t>(args.rt + 1);
    if (args.size_log2 == 2) {
      uint64_t expected = GetReg(false, args.rs) | (GetReg(false, rs2) << 32);
      uint64_t desired = GetReg(false, args.rt) | (GetReg(false, rt2) << 32);
      uint64_t old = CompareAndSwapValue<uint64_t>(addr, expected, desired);
      SetReg(false, args.rs, old);
      SetReg(false, rs2, old >> 32);
    } else {
      __uint128_t expected =
          GetReg(true, args.rs) | (static_cast<__uint128_t>(GetReg(true, rs2)) << 64);
      __uint128_t desired =
          GetReg(true, args.rt) | (static_cast<__uint128_t>(GetReg(true, rt2)) << 64);
      __uint128_t old = CompareAndSwapValue<__uint128_t>(addr, expected, desired);
      SetReg(true, args.rs, static_cast<uint64_t>(old));
      SetReg(true, rs2, static_cast<uint64_t>(old >> 64));
    }
  }

  // ---- Guest memory ----
  // On a fault the access returns 0 / does nothing and exception_raised_ is
  // set; the guest signal is already queued (guest_memory.h). Instructions
  // check exception_raised_ before writing registers or the base, so a
  // faulting instruction has no effect and can be restarted. Once an access
  // has faulted, the instruction's later accesses (the second register of a
  // pair, ...) are skipped: they would queue a second signal for an
  // instruction the guest sees fault once.

  // Data addresses. Linux runs EL0 with TCR_EL1.TBI0 set, so the top byte of
  // a data address is ignored (tagged pointers). Guest addresses are host
  // addresses; what an x86-64 host can't map (2^47 and up, non-canonical)
  // faults like an unmapped page here, without a host access: the host would
  // report a #GP as SI_KERNEL with no address.
  static constexpr uint64_t kTopByteMask = 0x00ffffffffffffff;
  static constexpr uint64_t kHostAddressLimit = uint64_t{1} << 47;

  // Untags addr; returns false and raises SIGSEGV/SEGV_MAPERR if the access
  // can't be done.
  bool PrepareDataAccess(uint64_t& addr, unsigned size) {
    if (exception_raised_) {
      return false;
    }
    addr &= kTopByteMask;
    if (addr >= kHostAddressLimit || kHostAddressLimit - addr < size) {
      RaiseSynchronousGuestSignal(SIGSEGV, SEGV_MAPERR, addr);
      exception_raised_ = true;
      return false;
    }
    return true;
  }

  uint64_t LoadValue(uint64_t addr, unsigned size) {
    if (!PrepareDataAccess(addr, size)) {
      return 0;
    }
    GuestLoadResult result = GuestLoad(ToHostAddr<const void>(addr), size);
    if (result.faulted) {
      exception_raised_ = true;
    }
    return result.value;
  }

  void StoreValue(uint64_t addr, uint64_t value, unsigned size) {
    if (!PrepareDataAccess(addr, size)) {
      return;
    }
    if (GuestStore(ToHostAddr<void>(addr), size, value)) {
      exception_raised_ = true;
    }
  }

  // SIMD&FP register-sized accesses (1 to 16 bytes, zero-extended). A 16-byte
  // access is two 8-byte ones; Arm only makes each 64-bit half single-copy atomic.
  __uint128_t LoadVector(uint64_t addr, unsigned size) {
    if (size <= 8) {
      return LoadValue(addr, size);
    }
    uint64_t low = LoadValue(addr, 8);
    uint64_t high = exception_raised_ ? 0 : LoadValue(addr + 8, 8);
    return low | (static_cast<__uint128_t>(high) << 64);
  }

  void StoreVector(uint64_t addr, __uint128_t value, unsigned size) {
    if (size <= 8) {
      return StoreValue(addr, static_cast<uint64_t>(value), size);
    }
    if (!ProbeStoreRange(addr, 16)) {
      return;
    }
    StoreValue(addr, static_cast<uint64_t>(value), 8);
    if (!exception_raised_) {
      StoreValue(addr + 8, static_cast<uint64_t>(value >> 64), 8);
    }
  }

  // Stores done as several host stores (pairs, 16-byte vectors, structures)
  // probe their whole range first, so that a fault leaves memory unchanged,
  // as a single host store does. (Arm allows a partial write; qemu doesn't
  // make one.) A range of at most 64 bytes spans at most two pages; a fault
  // in the second one is reported at its first byte.
  bool ProbeStoreRange(uint64_t addr, uint64_t size) {
    if (!PrepareDataAccess(addr, size)) {
      return false;
    }
    constexpr uint64_t kPageMask = ~uint64_t{4095};
    uint64_t second_page = (addr + size - 1) & kPageMask;
    if (GuestProbeWrite(ToHostAddr<void>(addr)) ||
        (second_page > addr && GuestProbeWrite(ToHostAddr<void>(second_page)))) {
      exception_raised_ = true;
      return false;
    }
    return true;
  }

  // Exclusives, load-acquire/store-release and atomics are done with host
  // atomics, which can't recover from a fault. So: the alignment fault Arm
  // requires for them (SIGBUS/BUS_ADRALN; no FEAT_LSE2), then a probe that
  // takes any translation or permission fault before the real access.
  // Untags addr for the caller's access.
  bool CheckAtomicAccess(uint64_t& addr, unsigned size, bool write) {
    if (addr & (size - 1)) {
      RaiseSynchronousGuestSignal(SIGBUS, BUS_ADRALN, addr & kTopByteMask);
      exception_raised_ = true;
      return false;
    }
    if (!PrepareDataAccess(addr, size)) {
      return false;
    }
    bool faulted = write ? GuestProbeWrite(ToHostAddr<void>(addr))
                         : GuestProbeRead(ToHostAddr<const void>(addr));
    if (faulted) {
      exception_raised_ = true;
      return false;
    }
    return true;
  }

  ThreadState* state_;
  CPUState& cpu_;
  const uint64_t pc_;
  bool branch_taken_ = false;
  bool exception_raised_ = false;
  bool ends_run_ = false;
};


}  // namespace arm64

}  // namespace berberis

#endif  // BERBERIS_SRC_ARM64_INTERPRETER_INTERPRETER_IMPL_H_
