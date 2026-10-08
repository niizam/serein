// The parts of berberis/runtime_primitives/runtime_library.h the ARM64 guest
// needs so far.

#include "berberis/runtime_primitives/runtime_library.h"

#include "berberis/guest_state/guest_addr.h"

namespace berberis {

// Called when guest code may have changed (mprotect, munmap, ...; through
// GuestMapShadow). The interpreter decodes every instruction from memory, so
// there is nothing to invalidate. The JIT (M6) must drop translations here.
void InvalidateGuestRange(GuestAddr, GuestAddr) {}

}  // namespace berberis
