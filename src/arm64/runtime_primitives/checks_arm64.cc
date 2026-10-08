// ARM64 implementation of berberis/runtime_primitives/checks.h.

#include "berberis/runtime_primitives/checks.h"

namespace berberis {

bool IsProgramCounterProperlyAlignedForArch(GuestAddr pc) {
  // A64 instructions are 4 bytes and 4-byte aligned; a misaligned PC raises a
  // PC alignment fault (DDI 0487, D1.3.4 / "PC alignment checking").
  return (pc & 0x3) == 0;
}

}  // namespace berberis
