#include "berberis/runtime_primitives/arm64/debug_trace.h"

#include <cstdlib>

#if defined(__BIONIC__)
#include <sys/system_properties.h>
#endif

namespace berberis::arm64 {

bool DebugTraceEnabled() {
  static const bool enabled = [] {
#if defined(__BIONIC__)
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.berberis.trace", value) > 0 && value[0] == '1') {
      return true;
    }
#endif
    const char* env = getenv("BERBERIS_TRACE");
    return env && env[0] == '1';
  }();
  return enabled;
}

}  // namespace berberis::arm64
