// Opt-in profile of interpreter use (docs/jit.md, "Profiling"): how often
// each guest instruction runs in the interpreter, either called from
// translated code (no template), as a template's slow path, or interpreted
// outright (no translation for its PC). Enabled by the system property
// debug.berberis.profile=<seconds> (device) or BERBERIS_PROFILE=<seconds>
// (host); every <seconds> the busiest sites since the last report are
// logged with their PC and encoding.

#ifndef BERBERIS_RUNTIME_PRIMITIVES_ARM64_PROFILE_H_
#define BERBERIS_RUNTIME_PRIMITIVES_ARM64_PROFILE_H_

#include <cstdint>

#include "berberis/guest_state/guest_addr.h"

namespace berberis::arm64 {

enum class ProfileKind : uint8_t {
  kCall,         // interpreter call from translated code
  kSlowPath,     // a template's out-of-line interpreter call
  kInterpreted,  // run by the interpreter entry (no translation)
};

bool ProfileEnabled();

// A counter for a site in translated code; the code increments it. Lives as
// long as the process.
uint64_t* NewProfileCounter(ProfileKind kind, GuestAddr pc);

// Counts one instruction run by the interpreter entry.
void CountInterpretedInsn(GuestAddr pc);

// Logs the report now (at guest exit_group, for short programs).
void ReportProfile();

}  // namespace berberis::arm64

#endif  // BERBERIS_RUNTIME_PRIMITIVES_ARM64_PROFILE_H_
