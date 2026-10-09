// ARM64 values for upstream's NativeBridge implementation
// (third_party/berberis/native_bridge/native_bridge.cc).

#include "berberis/native_bridge/native_bridge.h"

namespace berberis {

const char* kGuestIsa = "arm64";

// App libraries for this guest are extracted to .../lib/arm64.
const char* kSupportedLibraryPathSubstring = "/lib/arm64";

const android::NativeBridgeRuntimeValues kNativeBridgeRuntimeValues = {
    .os_arch = "aarch64",
    .cpu_abi = "arm64-v8a",
    .cpu_abi2 = nullptr,
    .supported_abis = nullptr,
    .abi_count = 0,
};

}  // namespace berberis
