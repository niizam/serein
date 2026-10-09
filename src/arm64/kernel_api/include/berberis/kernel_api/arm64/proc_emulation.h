#ifndef BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_
#define BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_

#include <cstddef>
#include <cstdint>

namespace berberis {

// Guest views of /proc files that describe the CPU or the process start-up
// state: the host's describe x86 (proc_emulation_arm64.cc).

// Records the auxv the guest was started with (pairs ending with AT_NULL),
// for /proc/self/auxv. Called by the program runner and the guest loader.
void SetGuestAuxv(const uint64_t* auxv, size_t size_bytes);

// If dirfd/path (opened read-only with host_flags) is /proc/cpuinfo (also
// the file a NativeBridge app process has bind-mounted over it) or this
// process's auxv, returns a read-only fd with the guest's contents, or -1
// with errno set. Returns -2 for any other file.
int TryOpenGuestProcFile(int dirfd, const char* path, int host_flags);

}  // namespace berberis

#endif  // BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_
