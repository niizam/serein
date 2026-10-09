// Opt-in debug tracing for the ARM64 guest (futexes, sigactions, signal
// delivery), for diagnosing hangs in guest code. Enabled by the system
// property debug.berberis.trace=1 (device) or the environment variable
// BERBERIS_TRACE=1 (host); read once per process. Logs go to logcat/stderr
// with the "berberis" tag.

#ifndef BERBERIS_RUNTIME_PRIMITIVES_ARM64_DEBUG_TRACE_H_
#define BERBERIS_RUNTIME_PRIMITIVES_ARM64_DEBUG_TRACE_H_

namespace berberis::arm64 {

bool DebugTraceEnabled();

}  // namespace berberis::arm64

#endif  // BERBERIS_RUNTIME_PRIMITIVES_ARM64_DEBUG_TRACE_H_
