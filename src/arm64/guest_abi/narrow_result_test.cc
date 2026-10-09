// Narrow integer results of host functions called from the guest fill the
// whole of x0 (our guest_params_arch.h; docs/device.md).

#include "gtest/gtest.h"

#include <cstdint>

#include "berberis/guest_abi/function_wrappers.h"
#include "berberis/guest_abi/guest_params.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

namespace {

constexpr uint64_t kStale = 0xdead'beef'cafe'0000ULL;

TEST(NarrowResult, BoolFillsRegister) {
  ThreadState state{};
  state.cpu.x[0] = kStale;
  auto&& [ret] = GuestReturnReference<bool(int)>(&state);
  ret = true;
  EXPECT_EQ(state.cpu.x[0], 1u);
  bool read_back = ret;
  EXPECT_TRUE(read_back);
  ret = false;
  EXPECT_EQ(state.cpu.x[0], 0u);
}

TEST(NarrowResult, ZeroExtends) {
  ThreadState state{};

  state.cpu.x[0] = kStale;
  auto&& [ret_s8] = GuestReturnReference<int8_t()>(&state);
  ret_s8 = -1;
  EXPECT_EQ(state.cpu.x[0], 0xffu);

  state.cpu.x[0] = kStale;
  auto&& [ret_u16] = GuestReturnReference<uint16_t(...)>(&state);
  ret_u16 = 0x8001;
  EXPECT_EQ(state.cpu.x[0], 0x8001u);

  state.cpu.x[0] = kStale;
  auto&& [ret_s32] = GuestReturnReference<int (*)()>(&state);
  ret_s32 = -1;
  EXPECT_EQ(state.cpu.x[0], 0xffff'ffffu);

  enum class Small : int8_t { kMinusTwo = -2 };
  state.cpu.x[0] = kStale;
  auto&& [ret_enum] = GuestReturnReference<Small()>(&state);
  ret_enum = Small::kMinusTwo;
  EXPECT_EQ(state.cpu.x[0], 0xfeu);
}

TEST(NarrowResult, WideResultsUnchanged) {
  ThreadState state{};
  state.cpu.x[0] = kStale;
  auto&& [ret] = GuestReturnReference<int64_t()>(&state);
  ret = -1;
  EXPECT_EQ(state.cpu.x[0], ~uint64_t{0});
}

bool IsOdd(int value) {
  return (value & 1) != 0;
}

uint8_t LowByte(uint64_t value) {
  return static_cast<uint8_t>(value);
}

TEST(NarrowResult, Trampoline) {
  ThreadState state{};
  state.cpu.x[0] = kStale | 3;  // The int argument is 3.
  GetTrampolineFunc<bool(int)>()(reinterpret_cast<HostCode>(IsOdd), &state);
  EXPECT_EQ(state.cpu.x[0], 1u);

  state.cpu.x[0] = kStale | 0x80;
  GetTrampolineFunc<uint8_t(uint64_t)>()(reinterpret_cast<HostCode>(LowByte), &state);
  EXPECT_EQ(state.cpu.x[0], 0x80u);
}

}  // namespace

}  // namespace berberis
