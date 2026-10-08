// ARM64 implementation of berberis/runtime_primitives/virtual_guest_call_frame.h.
//
// A guest function that follows AAPCS64 preserves SP, X19-X29 and returns by
// branching to the address in LR (X30). The constructor emulates the frame a
// caller would build before calling it:
//
//   stp  x29, x30, [sp, #-16]!
//   mov  x29, sp
//   <arguments are placed after the constructor: X0-X7, V0-V7, stack>
//   lr = <stop address>          // execution stops when the callee returns
//   pc = <callee>
//
// and the destructor tears it down:
//
//   mov  sp, x29
//   ldp  x29, x30, [sp], #16
//
// The frame lives on the guest stack, so a guest unwinder can walk through it.

#include "berberis/runtime_primitives/virtual_guest_call_frame.h"

#include <cstdint>

#include "berberis/base/checks.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"

namespace berberis {

namespace {

constexpr int kFp = 29;
constexpr int kLr = 30;

}  // namespace

GuestAddr ScopedVirtualGuestCallFrame::g_return_address_ = {};

ScopedVirtualGuestCallFrame::ScopedVirtualGuestCallFrame(CPUState* cpu, GuestAddr pc) : cpu_(cpu) {
  // stp x29, x30, [sp, #-16]!
  cpu_->sp -= 16;
  uint64_t* frame = ToHostAddr<uint64_t>(cpu_->sp);
  frame[0] = cpu_->x[kFp];
  frame[1] = cpu_->x[kLr];
  // mov x29, sp
  cpu_->x[kFp] = cpu_->sp;

  // For the checks in the destructor.
  stack_pointer_ = cpu_->x[kFp];
  link_register_ = cpu_->x[kLr];
  program_counter_ = cpu_->insn_addr;

  // As for 'blr <callee>' with the stop address as the return address.
  cpu_->x[kLr] = g_return_address_;
  cpu_->insn_addr = pc;
}

ScopedVirtualGuestCallFrame::~ScopedVirtualGuestCallFrame() {
  // The callee returned to the stop address...
  CHECK_EQ(g_return_address_, cpu_->insn_addr);
  // ... and preserved the frame pointer, as AAPCS64 requires.
  CHECK_EQ(stack_pointer_, cpu_->x[kFp]);

  // mov sp, x29
  cpu_->sp = cpu_->x[kFp];
  // ldp x29, x30, [sp], #16
  const uint64_t* frame = ToHostAddr<const uint64_t>(cpu_->sp);
  cpu_->x[kFp] = frame[0];
  cpu_->x[kLr] = frame[1];
  cpu_->sp += 16;

  cpu_->insn_addr = program_counter_;

  // The saved frame on the guest stack was not overwritten.
  CHECK_EQ(link_register_, cpu_->x[kLr]);
}

}  // namespace berberis
