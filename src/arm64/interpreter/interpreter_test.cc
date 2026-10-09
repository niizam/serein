// Unit tests for the A64 interpreter. Encodings come from aarch64-linux-gnu-as;
// expected values follow the Arm ARM pseudocode. Broader semantic coverage is
// the differential test against qemu (tests/smoke/insn_selftest.c).

#include "berberis/interpreter/arm64/interpreter.h"

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <vector>

#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "gtest/gtest.h"

namespace berberis {
namespace {

class Arm64InterpreterTest : public ::testing::Test {
 protected:
  Arm64InterpreterTest() { state_.thread = guest_thread_.get(); }

  // Executes `code` from its first word until insn_addr leaves it at the end.
  // Non-instruction words can be embedded if the code branches over them.
  void Run(std::initializer_list<uint32_t> code) {
    code_.assign(code);
    state_.cpu.insn_addr = ToGuestAddr(code_.data());
    GuestAddr end = ToGuestAddr(code_.data() + code_.size());
    for (int steps = 0; state_.cpu.insn_addr != end; steps++) {
      ASSERT_LT(steps, 1000) << "runaway guest code";
      InterpretInsn(&state_);
    }
  }

  // Executes exactly one instruction and returns the new pc offset relative to it.
  int64_t Step(uint32_t insn) {
    code_.assign({insn});
    state_.cpu.insn_addr = ToGuestAddr(code_.data());
    InterpretInsn(&state_);
    return static_cast<int64_t>(state_.cpu.insn_addr - ToGuestAddr(code_.data()));
  }

  uint64_t& X(int i) { return state_.cpu.x[i]; }

  uint32_t Nzcv() const {
    uint16_t f = state_.cpu.flags;
    return ((f & CPUState::kFlagNegative) ? 8 : 0) | ((f & CPUState::kFlagZero) ? 4 : 0) |
           ((f & CPUState::kFlagCarry) ? 2 : 0) | ((f & CPUState::kFlagOverflow) ? 1 : 0);
  }

  void SetNzcv(uint32_t nzcv) {
    state_.cpu.flags = static_cast<uint16_t>(((nzcv & 8) ? CPUState::kFlagNegative : 0) |
                                             ((nzcv & 4) ? CPUState::kFlagZero : 0) |
                                             ((nzcv & 2) ? CPUState::kFlagCarry : 0) |
                                             ((nzcv & 1) ? CPUState::kFlagOverflow : 0));
  }

  ThreadState state_{};
  // Syscalls disable pending guest signals on the current GuestThread, as upstream's tests.
  std::unique_ptr<GuestThread, decltype(&GuestThread::Destroy)> guest_thread_{
      GuestThread::CreateForTest(&state_), GuestThread::Destroy};
  std::vector<uint32_t> code_;
};

constexpr uint32_t kN = 8, kZ = 4, kC = 2, kV = 1;

TEST_F(Arm64InterpreterTest, AddSubImmAndFlags) {
  X(2) = ~uint64_t{0};
  Run({0xb1000441});  // adds x1, x2, #1
  EXPECT_EQ(X(1), 0u);
  EXPECT_EQ(Nzcv(), kZ | kC);

  X(2) = 0xffffffff7fffffff;
  X(1) = 0x1234;
  Run({0x31000441});  // adds w1, w2, #1
  EXPECT_EQ(X(1), 0x80000000u);
  EXPECT_EQ(Nzcv(), kN | kV);

  X(4) = 7;
  Run({0xf1001c9f});  // cmp x4, #7
  EXPECT_EQ(Nzcv(), kZ | kC);
  X(4) = 6;
  Run({0xf1001c9f});
  EXPECT_EQ(Nzcv(), kN);  // borrow: C clear
  X(4) = 0x8000000000000000;
  Run({0xf1001c9f});
  EXPECT_EQ(Nzcv(), kC | kV);

  X(1) = 0xffffffff;
  Run({0x3100043f});  // cmn w1, #1
  EXPECT_EQ(Nzcv(), kZ | kC);

  X(3) = 0xffffffff00000002;
  Run({0x51001062});  // sub w2, w3, #4
  EXPECT_EQ(X(2), 0xfffffffeu);

  state_.cpu.sp = 0x1000;
  Run({0x910043ff});  // add sp, sp, #0x10
  EXPECT_EQ(state_.cpu.sp, 0x1010u);
}

TEST_F(Arm64InterpreterTest, MovesAndLogicalImm) {
  Run({0xb203e7e0});  // mov x0, #0x6666666666666666
  EXPECT_EQ(X(0), 0x6666666666666666u);
  X(0) = 0x1234;
  Run({0xf2eccce0});  // movk x0, #0x6667, lsl #48
  EXPECT_EQ(X(0), 0x6667000000001234u);
  X(1) = 0x1234567812345678;
  Run({0x12800001});  // movn w1, #0
  EXPECT_EQ(X(1), 0xffffffffu);
  X(8) = 1;
  Run({0xd2800bc8});  // movz x8, #0x5e
  EXPECT_EQ(X(8), 0x5eu);

  X(1) = 0x12345;
  state_.cpu.sp = 0;
  Run({0x12001c3f});  // and wsp, w1, #0xff
  EXPECT_EQ(state_.cpu.sp, 0x45u);
  X(3) = 0x8000000000000000;
  Run({0xf2089c62});  // ands x2, x3, #0xff00ff00ff00ff00
  EXPECT_EQ(X(2), 0x8000000000000000u);
  EXPECT_EQ(Nzcv(), kN);
  X(1) = 0x7fffffff;
  Run({0x7201003f});  // tst w1, #0x80000000
  EXPECT_EQ(Nzcv(), kZ);
}

TEST_F(Arm64InterpreterTest, Bitfield) {
  X(0) = 0x8000000000000010;
  Run({0x9342fc00});  // asr x0, x0, #2
  EXPECT_EQ(X(0), 0xe000000000000004u);
  X(2) = 0x2a8;
  Run({0x53031841});  // ubfx w1, w2, #3, #4
  EXPECT_EQ(X(1), 5u);
  X(1) = 0x1111111111111111;
  X(2) = 0xabcd;
  Run({0xb3783c41});  // bfi x1, x2, #8, #16
  EXPECT_EQ(X(1), 0x1111111111abcd11u);
  X(4) = 0x80000000;
  Run({0x93407c83});  // sxtw x3, w4
  EXPECT_EQ(X(3), 0xffffffff80000000u);
  X(2) = 0xf000000000000000;
  Run({0xd37cfc41});  // lsr x1, x2, #60
  EXPECT_EQ(X(1), 0xfu);
  X(2) = 0x1f;
  Run({0xd3440c41});  // lsl x1, x2, #60 (ubfiz x1, x2, #60, #4)
  EXPECT_EQ(X(1), 0xf000000000000000u);
  X(2) = 0xf80;
  Run({0x13042c41});  // sbfx w1, w2, #4, #8
  EXPECT_EQ(X(1), 0xfffffff8u);
  X(1) = 0xffffffffaabbccdd;
  X(2) = 0x1234;
  Run({0x33083c41});  // bfxil w1, w2, #8, #8
  EXPECT_EQ(X(1), 0xaabbcc12u);
  X(2) = 0x0123456789abcdef;
  X(3) = 0xfedcba9876543210;
  Run({0x93c34441});  // extr x1, x2, x3, #17
  EXPECT_EQ(X(1), 0xe6f7ff6e5d4c3b2au);
  X(2) = 0x12345678;
  Run({0x13821441});  // ror w1, w2, #5
  EXPECT_EQ(X(1), 0xc091a2b3u);
}

TEST_F(Arm64InterpreterTest, LogicalAndAddSubRegister) {
  X(2) = 0xffffffff;
  X(3) = 0x81;
  Run({0x0ae31c41});  // bic w1, w2, w3, ror #7
  EXPECT_EQ(X(1), 0xfdfffffeu);
  X(2) = 0xff;
  X(3) = 0x8000000000000000;
  Run({0xaaa3fc41});  // orn x1, x2, x3, asr #63
  EXPECT_EQ(X(1), 0xffu);
  X(2) = 0x0f0f0f0f;
  X(3) = 0x00ff00ff;
  Run({0x4a230041});  // eon w1, w2, w3
  EXPECT_EQ(X(1), 0xf00ff00fu);  // w2 ^ ~w3
  X(2) = 0xf0;
  X(3) = 0x0f;
  Run({0xea030041});  // ands x1, x2, x3
  EXPECT_EQ(X(1), 0u);
  EXPECT_EQ(Nzcv(), kZ);

  X(0) = 3;
  Run({0x8b000800});  // add x0, x0, x0, lsl #2
  EXPECT_EQ(X(0), 15u);
  X(0) = 10;
  X(1) = 0x8000000000000000;
  Run({0xcb81fc00});  // sub x0, x0, x1, asr #63
  EXPECT_EQ(X(0), 11u);
  X(2) = 0;
  X(3) = 0x80000000;
  Run({0x6b437c41});  // subs w1, w2, w3, lsr #31
  EXPECT_EQ(X(1), 0xffffffffu);
  EXPECT_EQ(Nzcv(), kN);

  state_.cpu.sp = 0x1000;
  X(2) = 0xffffffff00000003;
  Run({0x8b224be1});  // add x1, sp, w2, uxtw #2
  EXPECT_EQ(X(1), 0x100cu);
  X(1) = 0x10;
  Run({0xcb2163ff});  // sub sp, sp, x1
  EXPECT_EQ(state_.cpu.sp, 0xff0u);
  X(1) = 0x10;
  X(2) = 0x1ff;
  Run({0x6b22003f});  // cmp w1, w2, uxtb
  EXPECT_EQ(Nzcv(), kN);
  X(2) = 0;
  Run({0xcb0203e1});  // neg x1, x2
  EXPECT_EQ(X(1), 0u);
  X(2) = 0x80000000;
  Run({0x6b0203e1});  // negs w1, w2
  EXPECT_EQ(X(1), 0x80000000u);
  EXPECT_EQ(Nzcv(), kN | kV);
}

TEST_F(Arm64InterpreterTest, Carry) {
  SetNzcv(0);
  X(2) = 10;
  X(3) = 3;
  Run({0xda030041});  // sbc x1, x2, x3  (C=0: x2 - x3 - 1)
  EXPECT_EQ(X(1), 6u);
  SetNzcv(kC);
  Run({0xda030041});
  EXPECT_EQ(X(1), 7u);
  SetNzcv(kC);
  X(2) = 0x7ffffffe;
  X(3) = 1;
  Run({0x3a030041});  // adcs w1, w2, w3
  EXPECT_EQ(X(1), 0x80000000u);
  EXPECT_EQ(Nzcv(), kN | kV);
  SetNzcv(kC);
  X(2) = ~uint64_t{0};
  X(3) = 0;
  Run({0x9a030041});  // adc x1, x2, x3
  EXPECT_EQ(X(1), 0u);
}

TEST_F(Arm64InterpreterTest, ConditionalCompareAndSelect) {
  SetNzcv(kZ);
  X(1) = 1;
  X(2) = 2;
  Run({0xfa421024});  // ccmp x1, x2, #4, ne  -> condition false: NZCV = #4
  EXPECT_EQ(Nzcv(), kZ);
  SetNzcv(0);
  Run({0xfa421024});  // condition true: flags of 1 - 2
  EXPECT_EQ(Nzcv(), kN);
  SetNzcv(kN);  // GE false
  Run({0x3a45a82f});  // ccmn w1, #5, #0xf, ge
  EXPECT_EQ(Nzcv(), kN | kZ | kC | kV);
  SetNzcv(0);
  X(1) = 0xfffffffb;  // -5
  Run({0x3a45a82f});
  EXPECT_EQ(Nzcv(), kZ | kC);

  X(2) = 22;
  X(3) = 33;
  SetNzcv(kZ);
  Run({0x9a830041});  // csel x1, x2, x3, eq
  EXPECT_EQ(X(1), 22u);
  SetNzcv(0);
  Run({0x9a830041});
  EXPECT_EQ(X(1), 33u);
  SetNzcv(0);  // LT false
  Run({0x1a83b441});  // csinc w1, w2, w3, lt
  EXPECT_EQ(X(1), 34u);
  SetNzcv(kZ);  // HI false
  Run({0xda838041});  // csinv x1, x2, x3, hi
  EXPECT_EQ(X(1), ~uint64_t{33});
  Run({0x5a83e441});  // csneg w1, w2, w3, al
  EXPECT_EQ(X(1), 22u);
  SetNzcv(0);
  Run({0x9a9f07e1});  // cset x1, ne
  EXPECT_EQ(X(1), 1u);
}

TEST_F(Arm64InterpreterTest, MultiplyDivide) {
  X(2) = 0x10000;
  X(3) = 0x10000;
  X(4) = 5;
  Run({0x1b031041});  // madd w1, w2, w3, w4
  EXPECT_EQ(X(1), 5u);
  X(2) = 6;
  X(3) = 7;
  Run({0x9b037c41});  // mul x1, x2, x3
  EXPECT_EQ(X(1), 42u);
  X(2) = 0xfffffffe;  // -2
  X(3) = 3;
  X(4) = 100;
  Run({0x9b231041});  // smaddl x1, w2, w3, x4
  EXPECT_EQ(X(1), 94u);
  Run({0x9ba31041});  // umaddl x1, w2, w3, x4
  EXPECT_EQ(X(1), 100u + 0xfffffffeull * 3);
  X(1) = static_cast<uint64_t>(-3);
  X(0) = 0x7fffffffffffffff;
  Run({0x9b407c20});  // smulh x0, x1, x0
  EXPECT_EQ(X(0), 0xfffffffffffffffeu);
  X(2) = ~uint64_t{0};
  X(3) = ~uint64_t{0};
  Run({0x9bc37c41});  // umulh x1, x2, x3
  EXPECT_EQ(X(1), 0xfffffffffffffffeu);

  X(2) = 100;
  X(3) = 0;
  Run({0x9ac30841});  // udiv x1, x2, x3
  EXPECT_EQ(X(1), 0u);
  X(3) = 7;
  Run({0x9ac30841});
  EXPECT_EQ(X(1), 14u);
  X(2) = 0x80000000;
  X(3) = 0xffffffff;
  Run({0x1ac30c41});  // sdiv w1, w2, w3: INT_MIN / -1
  EXPECT_EQ(X(1), 0x80000000u);
  X(2) = 0xfffffff9;  // -7
  X(3) = 2;
  Run({0x1ac30c41});
  EXPECT_EQ(X(1), 0xfffffffdu);  // rounds toward zero
}

TEST_F(Arm64InterpreterTest, VariableShifts) {
  X(2) = 1;
  X(3) = 33;
  Run({0x1ac32041});  // lsl w1, w2, w3  (shift amount mod 32)
  EXPECT_EQ(X(1), 2u);
  X(2) = 0x80000000;
  X(3) = 31;
  Run({0x1ac32841});  // asr w1, w2, w3
  EXPECT_EQ(X(1), 0xffffffffu);
  X(2) = 0x8000000000000000;
  X(3) = 63;
  Run({0x9ac32841});  // asr x1, x2, x3
  EXPECT_EQ(X(1), ~uint64_t{0});
  X(2) = 0x12345678;
  X(3) = 5 + 64;
  Run({0x1ac32c41});  // ror w1, w2, w3
  EXPECT_EQ(X(1), 0xc091a2b3u);
}

TEST_F(Arm64InterpreterTest, Crc32) {
  uint64_t data;
  memcpy(&data, "12345678", 8);
  X(2) = 0xffffffff;
  X(3) = data;
  Run({0x9ac34c41});  // crc32x w1, w2, x3
  X(2) = X(1);
  X(3) = '9';
  Run({0x1ac34041});  // crc32b w1, w2, w3
  EXPECT_EQ(~X(1) & 0xffffffff, 0xcbf43926u);  // CRC-32 check value

  X(2) = 0xffffffff;
  X(3) = data;
  Run({0x9ac35c41});  // crc32cx w1, w2, x3
  X(2) = X(1);
  X(3) = '9';
  Run({0x1ac35041});  // crc32cb w1, w2, w3
  EXPECT_EQ(~X(1) & 0xffffffff, 0xe3069283u);  // CRC-32C check value
}

TEST_F(Arm64InterpreterTest, BitOps) {
  X(2) = 1;
  Run({0xdac00041});  // rbit x1, x2
  EXPECT_EQ(X(1), 0x8000000000000000u);
  X(2) = 0x11223344aabbccdd;
  Run({0x5ac00441});  // rev16 w1, w2
  EXPECT_EQ(X(1), 0xbbaaddccu);
  Run({0xdac00841});  // rev32 x1, x2
  EXPECT_EQ(X(1), 0x44332211ddccbbaau);
  Run({0xdac00c41});  // rev x1, x2
  EXPECT_EQ(X(1), 0xddccbbaa44332211u);
  Run({0x5ac00841});  // rev w1, w2
  EXPECT_EQ(X(1), 0xddccbbaau);
  X(2) = 0;
  Run({0xdac01041});  // clz x1, x2
  EXPECT_EQ(X(1), 64u);
  X(2) = 0x0000ffff;
  Run({0x5ac01441});  // cls w1, w2
  EXPECT_EQ(X(1), 15u);
  X(2) = 0;
  Run({0x5ac01441});
  EXPECT_EQ(X(1), 31u);
  X(2) = 0xffffffff;
  Run({0x5ac01441});
  EXPECT_EQ(X(1), 31u);
}

TEST_F(Arm64InterpreterTest, LoadsAndStores) {
  alignas(16) uint64_t mem[8] = {};
  state_.cpu.sp = ToGuestAddr(&mem[4]);
  X(29) = 0x2929;
  X(30) = 0x3030;
  Run({0xa9be7bfd});  // stp x29, x30, [sp, #-32]!
  EXPECT_EQ(state_.cpu.sp, ToGuestAddr(&mem[0]));
  EXPECT_EQ(mem[0], 0x2929u);
  EXPECT_EQ(mem[1], 0x3030u);
  X(29) = X(30) = 0;
  Run({0xa8c27bfd});  // ldp x29, x30, [sp], #32
  EXPECT_EQ(X(29), 0x2929u);
  EXPECT_EQ(X(30), 0x3030u);
  EXPECT_EQ(state_.cpu.sp, ToGuestAddr(&mem[4]));

  uint8_t bytes[8] = {0x80, 0x7f, 0xfe, 0xff, 1, 2, 3, 4};
  X(2) = ToGuestAddr(&bytes[1]);
  Run({0x38dffc41});  // ldrsb w1, [x2, #-1]!
  EXPECT_EQ(X(1), 0xffffff80u);
  EXPECT_EQ(X(2), ToGuestAddr(&bytes[0]));
  X(2) = ToGuestAddr(&bytes[2]);
  Run({0x78802441});  // ldrsh x1, [x2], #2
  EXPECT_EQ(X(1), 0xfffffffffffffffeu);
  EXPECT_EQ(X(2), ToGuestAddr(&bytes[4]));
  X(1) = ToGuestAddr(&bytes[0]);
  X(2) = 3;
  Run({0x38626820});  // ldrb w0, [x1, x2]
  EXPECT_EQ(X(0), 0xffu);
  X(2) = ToGuestAddr(&bytes[0]);
  Run({0x79400441});  // ldrh w1, [x2, #2]
  EXPECT_EQ(X(1), 0xfffeu);

  uint64_t dwords[4] = {100, 101, 102, 103};
  X(2) = ToGuestAddr(&dwords[3]);
  X(3) = 0xabcdef00fffffffe;  // W3 = -2; upper half ignored by SXTW
  Run({0xf863d841});  // ldr x1, [x2, w3, sxtw #3]
  EXPECT_EQ(X(1), 101u);
}

// Linux runs EL0 with TBI: the top byte of a data address is ignored.
TEST_F(Arm64InterpreterTest, TaggedAddresses) {
  alignas(16) uint64_t mem[4] = {0x1111, 0, 0, 0};
  X(2) = ToGuestAddr(mem) | (uint64_t{0xb4} << 56);
  X(3) = 0x3333;
  X(4) = 0x4444;
  X(5) = 5;
  Run({0xf9400041,    // ldr x1, [x2]
       0xa9009043,    // stp x3, x4, [x2, #8]
       0xf8e50046});  // ldaddal x5, x6, [x2]
  EXPECT_EQ(X(1), 0x1111u);
  EXPECT_EQ(mem[1], 0x3333u);
  EXPECT_EQ(mem[2], 0x4444u);
  EXPECT_EQ(X(6), 0x1111u);
  EXPECT_EQ(mem[0], 0x1116u);
  EXPECT_EQ(X(2) >> 56, 0xb4u);  // the register keeps its tag
}

// How an instruction ended, as the translator's run loop sees it.
TEST_F(Arm64InterpreterTest, InsnResult) {
  code_.assign({0x91000400,    // add x0, x0, #1
                0x14000002,    // b .+8
                0x91000400,
                0xd4000001});  // svc #0
  state_.cpu.insn_addr = ToGuestAddr(code_.data());
  EXPECT_EQ(InterpretInsn(&state_), InsnResult::kNext);
  EXPECT_EQ(InterpretInsn(&state_), InsnResult::kBranch);
  X(8) = 172;  // getpid
  EXPECT_EQ(InterpretInsn(&state_), InsnResult::kStop);
  EXPECT_EQ(state_.cpu.insn_addr, ToGuestAddr(code_.data() + 4));
}

TEST_F(Arm64InterpreterTest, LoadStoreRegisterOffsetAndPairs) {
  uint32_t words[4] = {10, 11, 12, 13};
  X(2) = ToGuestAddr(&words[0]);
  X(3) = 2;
  Run({0xb8637841});  // ldr w1, [x2, x3, lsl #2]
  EXPECT_EQ(X(1), 12u);
  X(1) = 0xffffffff0000002a;
  Run({0xb8237841});  // str w1, [x2, x3, lsl #2]
  EXPECT_EQ(words[2], 42u);
  EXPECT_EQ(words[3], 13u);  // 32-bit store
  X(3) = ToGuestAddr(&words[0]);
  X(1) = 0xfffffffe;
  X(2) = 7;
  Run({0x29000861});  // stp w1, w2, [x3]
  EXPECT_EQ(words[0], 0xfffffffeu);
  EXPECT_EQ(words[1], 7u);
  X(3) = ToGuestAddr(&words[2]);
  Run({0x697f0861});  // ldpsw x1, x2, [x3, #-8]
  EXPECT_EQ(X(1), 0xfffffffffffffffeu);
  EXPECT_EQ(X(2), 7u);
  X(2) = ToGuestAddr(&words[1]);
  X(1) = 0x99;
  Run({0xb81fc041});  // stur w1, [x2, #-4]
  EXPECT_EQ(words[0], 0x99u);

  alignas(8) uint64_t q[3] = {};
  X(2) = ToGuestAddr(&q[0]);
  X(1) = 0x1122334455667788;
  Run({0xf8008c41});  // str x1, [x2, #8]!
  EXPECT_EQ(q[1], 0x1122334455667788u);
  EXPECT_EQ(X(2), ToGuestAddr(&q[1]));

  // ldr x2, .+8 ; b .+12 ; <64-bit literal>
  Run({0x58000042, 0x14000003, 0x89abcdef, 0x01234567});
  EXPECT_EQ(X(2), 0x0123456789abcdefu);
}

TEST_F(Arm64InterpreterTest, Exclusives) {
  alignas(16) uint64_t mem[2] = {0x1111, 0x2222};
  X(1) = ToGuestAddr(&mem[0]);
  X(5) = ToGuestAddr(&mem[0]);
  Run({0xc85f7c20});  // ldxr x0, [x1]
  EXPECT_EQ(X(0), 0x1111u);
  X(4) = 0x3333;
  X(3) = 7;
  Run({0xc8037ca4});  // stxr w3, x4, [x5]
  EXPECT_EQ(X(3), 0u);  // success
  EXPECT_EQ(mem[0], 0x3333u);
  X(3) = 7;
  Run({0xc8037ca4});  // no reservation any more
  EXPECT_EQ(X(3), 1u);
  EXPECT_EQ(mem[0], 0x3333u);

  // A plain store between the exclusives changes the value: the store fails.
  Run({0xc85f7c20});  // ldxr x0, [x1]
  mem[0] = 0x4444;
  Run({0xc8037ca4});  // stxr w3, x4, [x5]
  EXPECT_EQ(X(3), 1u);
  EXPECT_EQ(mem[0], 0x4444u);

  // CLREX drops the reservation.
  Run({0xc85f7c20, 0xd5033f5f});  // ldxr x0, [x1]; clrex
  Run({0xc8037ca4});
  EXPECT_EQ(X(3), 1u);

  // Pairs.
  X(2) = ToGuestAddr(&mem[0]);
  X(6) = ToGuestAddr(&mem[0]);
  Run({0xc87f0440});  // ldxp x0, x1, [x2]
  EXPECT_EQ(X(0), 0x4444u);
  EXPECT_EQ(X(1), 0x2222u);
  X(4) = 0xaaaa;
  X(5) = 0xbbbb;
  Run({0xc82314c4});  // stxp w3, x4, x5, [x6]
  EXPECT_EQ(X(3), 0u);
  EXPECT_EQ(mem[0], 0xaaaau);
  EXPECT_EQ(mem[1], 0xbbbbu);
  Run({0x887f8440});  // ldaxp w0, w1, [x2]
  EXPECT_EQ(X(0), 0xaaaau);
  EXPECT_EQ(X(1), 0u);  // high half of mem[0]
  X(4) = 0x12345678;
  X(5) = 0x9abcdef0;
  Run({0x882394c4});  // stlxp w3, w4, w5, [x6]
  EXPECT_EQ(X(3), 0u);
  EXPECT_EQ(mem[0], 0x9abcdef012345678u);
  EXPECT_EQ(mem[1], 0xbbbbu);
}

TEST_F(Arm64InterpreterTest, AcquireRelease) {
  uint64_t mem = 0x8899aabbccddeeff;
  X(1) = ToGuestAddr(&mem);
  Run({0x08dffc20});  // ldarb w0, [x1]
  EXPECT_EQ(X(0), 0xffu);
  Run({0xf8bfc020});  // ldapr x0, [x1]
  EXPECT_EQ(X(0), 0x8899aabbccddeeffu);
  X(0) = 0xffffffff00000001;
  Run({0x889ffc20});  // stlr w0, [x1]
  EXPECT_EQ(mem, 0x8899aabb00000001u);
}

TEST_F(Arm64InterpreterTest, CompareAndSwap) {
  uint64_t mem = 5;
  X(2) = ToGuestAddr(&mem);
  X(0) = 5;
  X(1) = 9;
  Run({0xc8a07c41});  // cas x0, x1, [x2]
  EXPECT_EQ(mem, 9u);
  EXPECT_EQ(X(0), 5u);  // old value
  X(0) = 5;
  X(1) = 11;
  Run({0xc8a07c41});  // mismatch: memory unchanged, x0 = old value
  EXPECT_EQ(mem, 9u);
  EXPECT_EQ(X(0), 9u);

  mem = 0x1ff;
  X(0) = 0xffffffffffffffff;  // only the low byte is compared
  X(1) = 0x22;
  Run({0x08e07c41});  // casab w0, w1, [x2]
  EXPECT_EQ(mem, 0x122u);
  EXPECT_EQ(X(0), 0xffu);

  alignas(16) uint64_t pair[2] = {1, 2};
  X(4) = ToGuestAddr(&pair[0]);
  X(0) = 1;
  X(1) = 2;
  X(2) = 3;
  X(3) = 4;
  Run({0x48207c82});  // casp x0, x1, x2, x3, [x4]
  EXPECT_EQ(pair[0], 3u);
  EXPECT_EQ(pair[1], 4u);
  EXPECT_EQ(X(0), 1u);
  EXPECT_EQ(X(1), 2u);
  Run({0x48207c82});  // now mismatching
  EXPECT_EQ(pair[0], 3u);
  EXPECT_EQ(X(0), 3u);
  EXPECT_EQ(X(1), 4u);

  uint64_t wpair = 0x0000000200000001;
  state_.cpu.sp = ToGuestAddr(&wpair);
  X(4) = 1;
  X(5) = 2;
  X(6) = 0x30;
  X(7) = 0x40;
  Run({0x0864ffe6});  // caspal w4, w5, w6, w7, [sp]
  EXPECT_EQ(wpair, 0x0000004000000030u);
}

TEST_F(Arm64InterpreterTest, LseAtomics) {
  uint64_t mem = 10;
  X(2) = ToGuestAddr(&mem);
  X(0) = 5;
  Run({0xf8200041});  // ldadd x0, x1, [x2]
  EXPECT_EQ(X(1), 10u);
  EXPECT_EQ(mem, 15u);
  mem = 0xff;
  X(0) = 0x0f;
  Run({0x38201041});  // ldclrb w0, w1, [x2]
  EXPECT_EQ(X(1), 0xffu);
  EXPECT_EQ(mem, 0xf0u);
  mem = 0x00000000fffffff0;  // -16 as int32
  X(0) = 3;
  Run({0xb8204041});  // ldsmax w0, w1, [x2]
  EXPECT_EQ(X(1), 0xfffffff0u);
  EXPECT_EQ(mem, 3u);
  X(0) = 0xfffffffe;  // -2
  Run({0xb8206041});  // ldumax w0, w1, [x2]: unsigned 0xfffffffe > 3
  EXPECT_EQ(mem, 0xfffffffeu);
  mem = 7;
  X(0) = ~uint64_t{0};
  Run({0xf8205041});  // ldsmin x0, x1, [x2]
  EXPECT_EQ(mem, ~uint64_t{0});
  X(0) = 1;
  Run({0xf8e07041});  // lduminal x0, x1, [x2]
  EXPECT_EQ(mem, 1u);
  X(0) = 0x77;
  Run({0xf8208041});  // swp x0, x1, [x2]
  EXPECT_EQ(X(1), 1u);
  EXPECT_EQ(mem, 0x77u);
  X(0) = 1;
  Run({0xb820005f});  // stadd w0, [x2]
  EXPECT_EQ(mem, 0x78u);
}

TEST_F(Arm64InterpreterTest, Branches) {
  EXPECT_EQ(Step(0x14000100), 0x400);  // b .+0x400
  EXPECT_EQ(Step(0x97ffff00), -0x400);  // bl .-0x400
  EXPECT_EQ(X(30), ToGuestAddr(code_.data()) + 4);

  SetNzcv(kZ);
  EXPECT_EQ(Step(0x54ffffc1), 4);   // b.ne .-8, not taken
  SetNzcv(0);
  EXPECT_EQ(Step(0x54ffffc1), -8);  // taken
  SetNzcv(kN | kV);
  EXPECT_EQ(Step(0x5400004a), 8);  // b.ge: N == V
  SetNzcv(kC | kZ);
  EXPECT_EQ(Step(0x54000048), 4);  // b.hi: needs C && !Z

  X(0) = 1;
  EXPECT_EQ(Step(0x340000c0), 4);  // cbz w0, .+0x18: not taken
  X(0) = 0xffffffff00000000;
  EXPECT_EQ(Step(0x340000c0), 0x18);  // W0 == 0: taken
  X(1) = 0x100000000;
  EXPECT_EQ(Step(0xb4000041), 4);  // cbz x1, .+8: X1 != 0, not taken
  X(1) = 1;
  EXPECT_EQ(Step(0x37000041), 8);  // tbnz w1, #0
  X(1) = uint64_t{1} << 40;
  EXPECT_EQ(Step(0xb6400041), 4);  // tbz x1, #40, not taken

  X(16) = 0x4000;
  Step(0xd61f0200);  // br x16
  EXPECT_EQ(state_.cpu.insn_addr, 0x4000u);
  X(30) = 0x5000;
  Step(0xd63f03c0);  // blr x30: target read before X30 is written
  EXPECT_EQ(state_.cpu.insn_addr, 0x5000u);
  EXPECT_EQ(X(30), ToGuestAddr(code_.data()) + 4);
  X(30) = 0x6000;
  Step(0xd65f03c0);  // ret
  EXPECT_EQ(state_.cpu.insn_addr, 0x6000u);
}

TEST_F(Arm64InterpreterTest, PcRelative) {
  Step(0x100091a3);  // adr x3, .+0x1234
  EXPECT_EQ(X(3), ToGuestAddr(code_.data()) + 0x1234);
  Step(0xf0ffffe0);  // adrp x0, page - 1
  EXPECT_EQ(X(0), (ToGuestAddr(code_.data()) & ~uint64_t{0xfff}) - 0x1000);
}

TEST_F(Arm64InterpreterTest, SystemRegisters) {
  SetNzcv(kN | kC);
  Run({0xd53b4201});  // mrs x1, nzcv
  EXPECT_EQ(X(1), 0xa0000000u);
  X(1) = 0x50000000;
  Run({0xd51b4201});  // msr nzcv, x1
  EXPECT_EQ(Nzcv(), kZ | kV);
  X(2) = 0xdead0000;
  Run({0xd51bd042});  // msr tpidr_el0, x2
  EXPECT_EQ(GetTlsAddr(state_), 0xdead0000u);
  Run({0xd53bd041});  // mrs x1, tpidr_el0
  EXPECT_EQ(X(1), 0xdead0000u);
  Run({0xd503201f, 0xd5033bbf, 0xd5033fdf, 0xd5033f5f});  // nop; dmb ish; isb; clrex
}

TEST_F(Arm64InterpreterTest, FpControlAndIdRegisters) {
  X(1) = 0xffffffffffffffff;
  Run({0xd51b4401, 0xd53b4400});  // msr fpcr, x1; mrs x0, fpcr
  EXPECT_EQ(X(0), 0x07c00000u);    // only AHP, DN, FZ, RMode stick
  X(3) = 0xffffffff;
  Run({0xd51b4423, 0xd53b4422});  // msr fpsr, x3; mrs x2, fpsr
  EXPECT_EQ(X(2), 0x0800009fu);    // QC + cumulative exception flags
  Run({0xd53b00e4, 0xd53b0025, 0xd5380006});  // mrs dczid_el0, ctr_el0, midr_el1
  EXPECT_EQ(X(4), 4u);
  EXPECT_EQ(X(5), 0x8444c004u);
  EXPECT_EQ(X(6), 0x000f0000u);
}

TEST_F(Arm64InterpreterTest, CacheMaintenance) {
  alignas(64) uint8_t block[192];
  memset(block, 0xaa, sizeof(block));
  X(7) = ToGuestAddr(&block[64 + 13]);  // any address inside the block
  Run({0xd50b7427});  // dc zva, x7
  for (int i = 0; i < 192; i++) {
    EXPECT_EQ(block[i], (i >= 64 && i < 128) ? 0 : 0xaa) << i;
  }
  X(8) = ToGuestAddr(block);
  Run({0xd50b7b28});  // dc cvau, x8: no effect on memory
  EXPECT_EQ(block[0], 0xaa);
  // IC IVAU invalidates translations, which needs the runtime's translation
  // cache; tests/m3/mmap.c covers it (rewritten RWX code, lite mode).
}

TEST_F(Arm64InterpreterTest, Syscall) {
  X(8) = 172;  // getpid
  Run({0xd4000001});  // svc #0
  EXPECT_EQ(X(0), static_cast<uint64_t>(getpid()));
  X(8) = 0xfff;  // unknown
  Run({0xd4000001});
  EXPECT_EQ(static_cast<int64_t>(X(0)), -ENOSYS);
}

TEST_F(Arm64InterpreterTest, UndefinedRaisesSigill) {
  EXPECT_EXIT(Step(0x00000000), ::testing::KilledBySignal(SIGILL),
              "Undefined arm64 instruction 0x00000000");
}

TEST_F(Arm64InterpreterTest, BrkRaisesSigtrap) {
  EXPECT_EXIT(Step(0xd4207d00), ::testing::KilledBySignal(SIGTRAP), "");
}

}  // namespace
}  // namespace berberis
