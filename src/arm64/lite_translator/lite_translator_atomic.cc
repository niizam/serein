// Templates for load-acquire/store-release, compare-and-swap, LSE atomics
// single-register exclusives and DC ZVA (docs/jit.md). Semantics as in the
// interpreter (interpreter_impl.h: Ordered, Atomic, CacheMaintenance):
// sequentially consistent host atomics, the same value-based exclusive
// monitor, alignment faults raised by the interpreter, and memory faults
// before any effect. Pairs (CASP, LDXP/STXP) still call the interpreter.

#include <cstddef>
#include <cstdint>

#include "berberis/guest_state/guest_state.h"
#include "berberis/lite_translator/arm64/lite_translator.h"

namespace berberis::arm64 {

namespace {

using Assembler = LiteTranslator::Assembler;
using Condition = LiteTranslator::Condition;
using Operand = LiteTranslator::Operand;
using Register = LiteTranslator::Register;

// DCZID_EL0.BS = 4 (interpreter_impl.h kDcZvaBlockSize).
constexpr int32_t kDcZvaBlockSize = 64;

constexpr int32_t kReservationAddress = offsetof(ThreadState, cpu.reservation_address);
constexpr int32_t kReservationValue = offsetof(ThreadState, cpu.reservation_value);

Operand State(int32_t offset) {
  return {.base = Assembler::rbp, .disp = offset};
}

}  // namespace

void LiteTranslator::EmitAtomicAddress(uint8_t rn, unsigned size) {
  LoadReg(as_.rdx, rn, true);
  if (size > 1) {
    Assembler::Label* misaligned = as_.MakeLabel();
    as_.Testl(as_.rdx, static_cast<int32_t>(size - 1));
    as_.Jcc(Condition::kNotZero, *misaligned);
    interpret_paths_.push_back({misaligned, pc_, cache_});
  }
  ApplyTbi(as_.rdx);
}

void LiteTranslator::ZeroExtendRax(uint8_t size_log2) {
  switch (size_log2) {
    case 0:
      as_.Movzxbl(as_.rax, as_.rax);
      break;
    case 1:
      as_.Movzxwl(as_.rax, as_.rax);
      break;
    case 2:
      as_.Movl(as_.rax, as_.rax);
      break;
    default:
      break;
  }
}

void LiteTranslator::Ordered(const OrderedArgs& args) {
  if (args.pair) {
    return CallInterpreter(args);
  }
  const uint8_t size_log2 = args.size_log2;
  EmitAtomicAddress(args.rn, 1u << size_log2);
  Operand mem{.base = as_.rdx};
  switch (args.op) {
    case OrderedOp::kLoadAcquire:
      // x86 loads are acquire loads, and STLR below is a locked op, so an
      // LDAR after an STLR stays ordered (RCsc).
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.Movzxbl(as_.rax, mem);
          break;
        case 1:
          as_.Movzxwl(as_.rax, mem);
          break;
        case 2:
          as_.Movl(as_.rax, mem);
          break;
        default:
          as_.Movq(as_.rax, mem);
          break;
      }
      StoreReg(args.rt, as_.rax, true);
      return;
    case OrderedOp::kStoreRelease:
      // XCHG: a sequentially consistent store.
      LoadReg(as_.rax, args.rt, true);
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.Xchgb(as_.rax, mem);
          break;
        case 1:
          as_.Xchgw(as_.rax, mem);
          break;
        case 2:
          as_.Xchgl(as_.rax, mem);
          break;
        default:
          as_.Xchgq(as_.rax, mem);
          break;
      }
      return;
    case OrderedOp::kCompareAndSwap:
      // rax = expected; LOCK CMPXCHG leaves the old value in rax. It writes
      // even when the comparison fails, so it faults as CAS does.
      LoadReg(as_.rax, args.rs, true);
      LoadReg(as_.rcx, args.rt, true);
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.LockCmpXchgb(mem, as_.rcx);
          break;
        case 1:
          as_.LockCmpXchgw(mem, as_.rcx);
          break;
        case 2:
          as_.LockCmpXchgl(mem, as_.rcx);
          break;
        default:
          as_.LockCmpXchgq(mem, as_.rcx);
          break;
      }
      ZeroExtendRax(size_log2);
      StoreReg(args.rs, as_.rax, true);
      return;
    case OrderedOp::kLoadExclusive:
      // Record the address and the value seen (acquire or not: x86 loads
      // are acquire loads).
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.Movzxbl(as_.rax, mem);
          break;
        case 1:
          as_.Movzxwl(as_.rax, mem);
          break;
        case 2:
          as_.Movl(as_.rax, mem);
          break;
        default:
          as_.Movq(as_.rax, mem);
          break;
      }
      as_.Movq(State(kReservationAddress), as_.rdx);
      as_.Movq(State(kReservationValue), as_.rax);
      as_.Movq(State(kReservationValue + 8), 0);
      StoreReg(args.rt, as_.rax, true);
      return;
    case OrderedOp::kStoreExclusive: {
      // Succeeds iff the reservation is for this address and memory still
      // holds the value seen: LOCK CMPXCHG. The reservation is cleared
      // either way. A failing store still faults on an unwritable address,
      // as in the interpreter (which probes first): LOCK XADD of 0 there.
      Assembler::Label* mismatch = as_.MakeLabel();
      Assembler::Label* done = as_.MakeLabel();
      LoadReg(as_.rcx, args.rt, true);
      as_.Movq(as_.rax, State(kReservationValue));
      as_.Movq(as_.r8, State(kReservationAddress));
      as_.Movq(State(kReservationAddress), 0);
      as_.Cmpq(as_.r8, as_.rdx);
      as_.Jcc(Condition::kNotEqual, *mismatch);
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.LockCmpXchgb(mem, as_.rcx);
          break;
        case 1:
          as_.LockCmpXchgw(mem, as_.rcx);
          break;
        case 2:
          as_.LockCmpXchgl(mem, as_.rcx);
          break;
        default:
          as_.LockCmpXchgq(mem, as_.rcx);
          break;
      }
      as_.Setcc(Condition::kNotEqual, as_.r8);  // 0 = success, 1 = failure
      as_.Movzxbl(as_.r8, as_.r8);
      as_.Jmp(*done);
      as_.Bind(mismatch);
      as_.Xorl(as_.rax, as_.rax);
      RecoveryPoint();
      switch (size_log2) {
        case 0:
          as_.LockXaddb(mem, as_.rax);
          break;
        case 1:
          as_.LockXaddw(mem, as_.rax);
          break;
        case 2:
          as_.LockXaddl(mem, as_.rax);
          break;
        default:
          as_.LockXaddq(mem, as_.rax);
          break;
      }
      as_.Movl(as_.r8, 1);
      as_.Bind(done);
      StoreReg(args.rs, as_.r8, false);
      return;
    }
  }
}

void LiteTranslator::Atomic(const AtomicArgs& args) {
  const uint8_t size_log2 = args.size_log2;
  EmitAtomicAddress(args.rn, 1u << size_log2);
  Operand mem{.base = as_.rdx};
  LoadReg(as_.rcx, args.rs, true);

  if (args.op == AtomicOp::kSwp || args.op == AtomicOp::kAdd) {
    as_.Movq(as_.rax, as_.rcx);
    RecoveryPoint();
    bool swap = args.op == AtomicOp::kSwp;
    switch (size_log2) {
      case 0:
        swap ? as_.Xchgb(as_.rax, mem) : as_.LockXaddb(mem, as_.rax);
        break;
      case 1:
        swap ? as_.Xchgw(as_.rax, mem) : as_.LockXaddw(mem, as_.rax);
        break;
      case 2:
        swap ? as_.Xchgl(as_.rax, mem) : as_.LockXaddl(mem, as_.rax);
        break;
      default:
        swap ? as_.Xchgq(as_.rax, mem) : as_.LockXaddq(mem, as_.rax);
        break;
    }
    ZeroExtendRax(size_log2);
    StoreReg(args.rt, as_.rax, true);
    return;
  }

  // Compare-and-swap loop: rax = old value, r8 = new value.
  bool is_signed = args.op == AtomicOp::kSmax || args.op == AtomicOp::kSmin;
  if (args.op != AtomicOp::kClr && args.op != AtomicOp::kEor && args.op != AtomicOp::kSet) {
    // Min/max compare 64-bit values extended from the access size.
    switch (size_log2) {
      case 0:
        is_signed ? as_.Movsxbq(as_.rcx, as_.rcx) : as_.Movzxbl(as_.rcx, as_.rcx);
        break;
      case 1:
        is_signed ? as_.Movsxwq(as_.rcx, as_.rcx) : as_.Movzxwl(as_.rcx, as_.rcx);
        break;
      case 2:
        is_signed ? as_.Movsxlq(as_.rcx, as_.rcx) : as_.Movl(as_.rcx, as_.rcx);
        break;
      default:
        break;
    }
  } else if (args.op == AtomicOp::kClr) {
    as_.Notq(as_.rcx);
  }
  RecoveryPoint();
  switch (size_log2) {
    case 0:
      as_.Movzxbl(as_.rax, mem);
      break;
    case 1:
      as_.Movzxwl(as_.rax, mem);
      break;
    case 2:
      as_.Movl(as_.rax, mem);
      break;
    default:
      as_.Movq(as_.rax, mem);
      break;
  }
  Assembler::Label* retry = as_.MakeLabel();
  as_.Bind(retry);
  as_.Movq(as_.r8, as_.rax);
  switch (args.op) {
    case AtomicOp::kClr:
      as_.Andq(as_.r8, as_.rcx);
      break;
    case AtomicOp::kEor:
      as_.Xorq(as_.r8, as_.rcx);
      break;
    case AtomicOp::kSet:
      as_.Orq(as_.r8, as_.rcx);
      break;
    default: {
      if (is_signed) {
        switch (size_log2) {
          case 0:
            as_.Movsxbq(as_.r8, as_.r8);
            break;
          case 1:
            as_.Movsxwq(as_.r8, as_.r8);
            break;
          case 2:
            as_.Movsxlq(as_.r8, as_.r8);
            break;
          default:
            break;
        }
      }
      as_.Cmpq(as_.r8, as_.rcx);
      // Keep the old value unless the operand wins.
      Condition operand_wins = args.op == AtomicOp::kSmax   ? Condition::kLess
                               : args.op == AtomicOp::kSmin ? Condition::kGreater
                               : args.op == AtomicOp::kUmax ? Condition::kBelow
                                                            : Condition::kAbove;
      as_.Cmovq(operand_wins, as_.r8, as_.rcx);
      break;
    }
  }
  // A read-only page faults here (after a successful load): nothing written.
  RecoveryPoint();
  switch (size_log2) {
    case 0:
      as_.LockCmpXchgb(mem, as_.r8);
      break;
    case 1:
      as_.LockCmpXchgw(mem, as_.r8);
      break;
    case 2:
      as_.LockCmpXchgl(mem, as_.r8);
      break;
    default:
      as_.LockCmpXchgq(mem, as_.r8);
      break;
  }
  // On failure rax has the current value (its low bytes; the rest is from
  // the previous attempt, so re-extend it).
  Assembler::Label* done = as_.MakeLabel();
  as_.Jcc(Condition::kZero, *done);
  ZeroExtendRax(size_log2);
  as_.Jmp(*retry);
  as_.Bind(done);
  ZeroExtendRax(size_log2);
  StoreReg(args.rt, as_.rax, true);
}

void LiteTranslator::CacheMaintenance(const CacheOpArgs& args) {
  switch (args.op) {
    case CacheOp::kDcClean:
    case CacheOp::kDcCleanInvalidate:
      return;  // coherent host memory
    case CacheOp::kIcInvalidate:
      // Invalidates translations, possibly this region's: end it first.
      return Fail();
    case CacheOp::kDcZva:
      break;
  }
  // The aligned block lies within one page: if the first store doesn't
  // fault, none does.
  LoadReg(as_.rdx, args.rt, true);
  ApplyTbi(as_.rdx);
  as_.Andq(as_.rdx, -kDcZvaBlockSize);
  as_.Pxor(as_.xmm0, as_.xmm0);
  for (int32_t offset = 0; offset < kDcZvaBlockSize; offset += 16) {
    RecoveryPoint();
    as_.Movdqu({.base = as_.rdx, .disp = offset}, as_.xmm0);
  }
}

}  // namespace berberis::arm64
