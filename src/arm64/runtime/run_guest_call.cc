// ARM64 implementation of RunGuestCall (berberis/runtime_primitives/runtime_library.h):
// calls a guest function from the host with arguments packed by guest_abi.
//
// AAPCS64: integer arguments and results in X0-X7, SIMD&FP ones in V0-V7, the
// rest on the stack, which is 16-byte aligned at the call.

#include "berberis/runtime_primitives/runtime_library.h"

#include <cstring>

#include "berberis/base/bit_util.h"
#include "berberis/calling_conventions/calling_conventions_arm64.h"
#include "berberis/guest_abi/guest_arguments.h"
#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_os_primitives/guest_thread_manager.h"
#include "berberis/guest_os_primitives/scoped_pending_signals.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/instrument/guest_call.h"
#include "berberis/runtime_primitives/virtual_guest_call_frame.h"

namespace berberis {

void RunGuestCall(GuestAddr pc, GuestArgumentBuffer* buf) {
  GuestThread* thread = GetCurrentGuestThread();
  ThreadState* state = thread->state();
  CPUState& cpu = state->cpu;

  ScopedPendingSignalsEnabler scoped_pending_signals_enabler(thread);

  ScopedVirtualGuestCallFrame virtual_guest_call_frame(&cpu, pc);

  memcpy(cpu.x, buf->argv, buf->argc * sizeof(buf->argv[0]));
  memcpy(cpu.v, buf->simd_argv, buf->simd_argc * sizeof(buf->simd_argv[0]));

  cpu.sp = AlignDown(cpu.sp - buf->stack_argc, arm64::CallingConventions::kStackAlignmentBeforeCall);
  memcpy(ToHostAddr<void>(cpu.sp), buf->stack_argv, buf->stack_argc);

  if (kInstrumentWrappers) {
    OnWrappedGuestCall(state, pc);
  }

  ExecuteGuestCall(state);

  if (kInstrumentWrappers) {
    OnWrappedGuestReturn(state, pc);
  }

  memcpy(buf->argv, cpu.x, buf->resc * sizeof(buf->argv[0]));
  memcpy(buf->simd_argv, cpu.v, buf->simd_resc * sizeof(buf->simd_argv[0]));
}

}  // namespace berberis
