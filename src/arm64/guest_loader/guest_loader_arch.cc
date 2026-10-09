// ARM64 pieces of upstream's guest loader (third_party/berberis/guest_loader):
// where the guest system lives, and the initial guest stack the guest linker
// starts with.
//
// The paths follow native_bridge_support's layout, which Android images with
// an ARM64 native bridge use: /system/bin/arm64/{linker64,app_process64} and
// /system/lib64/arm64/.

#include "guest_loader_impl.h"

#include <sys/auxv.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>

#include "berberis/base/bit_util.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/kernel_api/arm64/proc_emulation.h"  // SetGuest{Auxv,LinkerPath}
#include "berberis/kernel_api/exec_emulation.h"  // DemangleGuestEnvp
#include "berberis/runtime_primitives/arm64/hwcap.h"

namespace berberis {

const char* kAppProcessPath = "/system/bin/arm64/app_process64";
const char* kPtInterpPath = "/system/bin/arm64/linker64";
const char* kVdsoPath = "/system/lib64/arm64/libnative_bridge_vdso.so";
const char* kProxyPrefix = "libberberis_proxy_";

namespace {

constexpr size_t kStackAlignment = 16;  // AAPCS64: SP is 16-byte aligned

}  // namespace

// The Linux entry frame: argc, argv, envp, auxv (as the kernel builds it).
GuestAddr InitKernelArgs(GuestAddr guest_sp,
                         size_t argc,
                         const char* argv[],
                         char* envp[],
                         GuestAddr linker_base_addr,
                         GuestAddr main_executable_entry_point,
                         GuestAddr phdr,
                         size_t phdr_count,
                         GuestAddr ehdr_vdso,
                         const uint8_t (*random_bytes)[16]) {
  const uint64_t auxv[] = {
      AT_HWCAP,        arm64::kGuestHwcap,
      AT_HWCAP2,       arm64::kGuestHwcap2,
      AT_PLATFORM,     ToGuestAddr(arm64::kGuestPlatform),
      AT_RANDOM,       ToGuestAddr(random_bytes),
      AT_SECURE,       false,
      AT_BASE,         linker_base_addr,
      AT_PHDR,         phdr,
      AT_PHNUM,        phdr_count,
      AT_ENTRY,        main_executable_entry_point,
      AT_PAGESZ,       static_cast<uint64_t>(sysconf(_SC_PAGESIZE)),
      AT_CLKTCK,       static_cast<uint64_t>(sysconf(_SC_CLK_TCK)),
      AT_SYSINFO_EHDR, ehdr_vdso,
      AT_UID,          getuid(),
      AT_EUID,         geteuid(),
      AT_GID,          getgid(),
      AT_EGID,         getegid(),
      AT_NULL,
  };

  SetGuestAuxv(auxv, sizeof(auxv));  // for /proc/self/auxv
  SetGuestLinkerPath(kPtInterpPath);  // for /proc/self/maps and the linker's file

  size_t envp_count = 0;  // environment variables + nullptr
  while (envp[envp_count++] != nullptr) {
  }

  guest_sp -= sizeof(uint64_t) +               // argc
              sizeof(uint64_t) * (argc + 1) +  // argv + nullptr
              sizeof(uint64_t) * envp_count +  // envp + nullptr
              sizeof(auxv);
  guest_sp = AlignDown(guest_sp, kStackAlignment);

  uint64_t* curr = ToHostAddr<uint64_t>(guest_sp);
  *curr++ = argc;
  for (size_t i = 0; i < argc; ++i) {
    *curr++ = reinterpret_cast<uint64_t>(argv[i]);
  }
  *curr++ = kNullGuestAddr;
  curr = reinterpret_cast<uint64_t*>(DemangleGuestEnvp(reinterpret_cast<char**>(curr), envp));
  memcpy(curr, auxv, sizeof(auxv));

  return guest_sp;
}

}  // namespace berberis
