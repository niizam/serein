#ifndef BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_
#define BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace berberis {

// Guest views of /proc files that describe the CPU, the process start-up
// state or its mappings, and of the dynamic linker's file: the host's
// describe x86 (proc_emulation_arm64.cc).

// Records the auxv the guest was started with (pairs ending with AT_NULL),
// for /proc/self/auxv. Called by the program runner and the guest loader.
void SetGuestAuxv(const uint64_t* auxv, size_t size_bytes);

// Records the path of the guest's dynamic linker (guest loader only; the
// program runner's guests are static). Enables the two views below.
void SetGuestLinkerPath(const char* path);

// If dirfd/path (opened read-only with host_flags) is /proc/cpuinfo (also
// the file a NativeBridge app process has bind-mounted over it) or this
// process's auxv, returns a read-only fd with the guest's contents, or -1
// with errno set. With a guest linker path set, the same holds for this
// process's maps (see RewriteMapsForGuest) and for the host's linker, which
// opens the guest linker. Returns -2 for any other file.
int TryOpenGuestProcFile(int dirfd, const char* path, int host_flags);

// /proc/self/maps text as the guest sees it: the host linker's mappings left
// out and the guest linker's shown under the host linker's canonical path.
std::string RewriteMapsForGuest(std::string_view maps, std::string_view guest_linker_path);

}  // namespace berberis

#endif  // BERBERIS_KERNEL_API_ARM64_PROC_EMULATION_H_
