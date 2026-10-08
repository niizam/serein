// Force-included into every host C++ compile (cmake/flags.cmake).
// Bridges differences between modern glibc and the old glibc / bionic that
// AOSP host builds of Berberis assume. Keep this list small and documented.
#pragma once

#if defined(__cplusplus) && defined(__GLIBC__) || defined(__cplusplus) && !defined(__BIONIC__)
#include <ucontext.h>
// glibc >= 2.26 renamed `struct ucontext` to `ucontext_t`; bionic and old glibc
// still provide the struct name Berberis uses (guest_signal_handling.cc).
using ucontext = ucontext_t;
#endif
