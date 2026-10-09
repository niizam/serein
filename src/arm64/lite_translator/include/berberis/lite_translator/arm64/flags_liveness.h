// Whether guest NZCV is dead at an address: a bounded forward scan of guest
// code until the flags are written in full (dead) or may be read (live).
// Lets a flag-setting instruction followed by a reader of the host flags
// skip storing NZCV (docs/jit.md "Lazy flags").

#ifndef BERBERIS_LITE_TRANSLATOR_ARM64_FLAGS_LIVENESS_H_
#define BERBERIS_LITE_TRANSLATOR_ARM64_FLAGS_LIVENESS_H_

#include "berberis/guest_state/guest_addr.h"

namespace berberis::arm64 {

// True if every path from pc writes all of NZCV before anything may read
// it. Calls and returns end a path as dead (AAPCS64 neither passes nor
// preserves NZCV); unknown targets (BR), system instructions, unmapped code
// and running out of the scan budget count as live.
bool FlagsDeadAt(GuestAddr pc);

}  // namespace berberis::arm64

#endif  // BERBERIS_LITE_TRANSLATOR_ARM64_FLAGS_LIVENESS_H_
