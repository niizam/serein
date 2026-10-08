// berberis::intrinsics::InitState(), called by GuestThread::Create for each new
// guest thread (guest_os_primitives/guest_thread.cc).

namespace berberis::intrinsics {

void InitState() {
  // Nothing to set up: guest FP arithmetic is done in software
  // (interpreter/fp_arm64.h), with FPCR and FPSR kept in CPUState
  // (cached_fpcr, emulated_fpsr) rather than in the host's MXCSR. A JIT
  // that uses the host FPU (M6) sets MXCSR from the guest's FPCR here.
}

}  // namespace berberis::intrinsics
