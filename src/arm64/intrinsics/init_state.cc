// berberis::intrinsics::InitState(), called by GuestThread::Create for each new
// guest thread (guest_os_primitives/guest_thread.cc).

namespace berberis::intrinsics {

void InitState() {
  // FP arithmetic is not implemented yet (M4). Once it runs on the host FPU,
  // this sets the host rounding mode and exception masks for the guest's
  // initial FPCR (all zero: round to nearest, no flush-to-zero).
}

}  // namespace berberis::intrinsics
