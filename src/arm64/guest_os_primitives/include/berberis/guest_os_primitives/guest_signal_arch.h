// Guest struct sigaction as the arm64 rt_sigaction syscall takes it
// (asm-generic/signal.h with SA_RESTORER defined, as arch/arm64 does).
// Included from berberis/guest_os_primitives/guest_signal.h users after
// Guest_sigset_t is defined.

#ifndef BERBERIS_GUEST_OS_PRIMITIVES_GUEST_SIGNAL_ARCH_H_
#define BERBERIS_GUEST_OS_PRIMITIVES_GUEST_SIGNAL_ARCH_H_

namespace berberis {

struct Guest_sigaction {
  // Prefix avoids conflict with 'sa_sigaction', which is a macro.
  GuestAddr guest_sa_sigaction;
  unsigned long sa_flags;
  GuestAddr sa_restorer;
  Guest_sigset_t sa_mask;
};

#if defined(NATIVE_BRIDGE_GUEST_ARCH_ARM64)
CHECK_STRUCT_LAYOUT(Guest_sigaction, 256, 64);
CHECK_FIELD_LAYOUT(Guest_sigaction, guest_sa_sigaction, 0, 64);
CHECK_FIELD_LAYOUT(Guest_sigaction, sa_flags, 64, 64);
CHECK_FIELD_LAYOUT(Guest_sigaction, sa_restorer, 128, 64);
CHECK_FIELD_LAYOUT(Guest_sigaction, sa_mask, 192, 64);
#else
#error "This header is for the arm64 guest."
#endif

}  // namespace berberis

#endif  // BERBERIS_GUEST_OS_PRIMITIVES_GUEST_SIGNAL_ARCH_H_
