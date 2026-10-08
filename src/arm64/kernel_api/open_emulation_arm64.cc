// ARM64 guest part of berberis/kernel_api/open_emulation.h: open(2) flag
// conversion between the arm64 and x86-64 Linux ABIs.
//
// Linux arm64 (arch/arm64/include/uapi/asm/fcntl.h) uses the 32-bit ARM values
// for four flags; every other flag has the asm-generic value, as on x86-64:
//
//   flag          arm64      x86-64 / generic
//   O_DIRECTORY   0040000    0200000
//   O_NOFOLLOW    0100000    0400000
//   O_DIRECT      0200000    0040000
//   O_LARGEFILE   0400000    0100000
//
// O_TMPFILE (__O_TMPFILE | O_DIRECTORY) is covered through O_DIRECTORY.

#include "berberis/kernel_api/open_emulation.h"

#include <fcntl.h>

#include "berberis/base/tracing.h"

namespace berberis {

#if !defined(__x86_64__)
#error Open flags conversion is only implemented for x86-64 hosts
#endif

namespace {

constexpr int kGuestDirectory = 0040000;
constexpr int kGuestNoFollow = 0100000;
constexpr int kGuestDirect = 0200000;
constexpr int kGuestLargeFile = 0400000;

// glibc defines O_LARGEFILE as 0 on 64-bit hosts; the kernel value is generic.
constexpr int kHostLargeFile = 0100000;

static_assert(O_DIRECTORY == 0200000);
static_assert(O_NOFOLLOW == 0400000);
static_assert(O_DIRECT == 0040000);

constexpr int kSwappedGuestFlags = kGuestDirectory | kGuestNoFollow | kGuestDirect | kGuestLargeFile;
constexpr int kSwappedHostFlags = O_DIRECTORY | O_NOFOLLOW | O_DIRECT | kHostLargeFile;

// Flags with the same value on both sides.
constexpr int kCommonFlags = O_ACCMODE | O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC | O_APPEND |
                             O_NONBLOCK | O_DSYNC | FASYNC | O_NOATIME | O_CLOEXEC | O_SYNC |
                             O_PATH | (O_TMPFILE & ~O_DIRECTORY);
static_assert((kCommonFlags & kSwappedGuestFlags) == 0);
static_assert((kCommonFlags & kSwappedHostFlags) == 0);

struct FlagPair {
  int guest;
  int host;
};

constexpr FlagPair kSwapped[] = {
    {kGuestDirectory, O_DIRECTORY},
    {kGuestNoFollow, O_NOFOLLOW},
    {kGuestDirect, O_DIRECT},
    {kGuestLargeFile, kHostLargeFile},
};

}  // namespace

const char* kGuestCpuinfoPath = "/system/etc/cpuinfo.arm64.txt";

int ToHostOpenFlags(int guest_flags) {
  int unknown = guest_flags & ~(kCommonFlags | kSwappedGuestFlags);
  if (unknown) {
    TRACE("Unrecognized guest open flags: original=0x%x unsupported=0x%x. Passing to host as is.",
          guest_flags,
          unknown);
  }
  int host_flags = guest_flags & ~kSwappedGuestFlags;
  for (auto [guest, host] : kSwapped) {
    if (guest_flags & guest) {
      host_flags |= host;
    }
  }
  return host_flags;
}

int ToGuestOpenFlags(int host_flags) {
  int unknown = host_flags & ~(kCommonFlags | kSwappedHostFlags);
  if (unknown) {
    TRACE("Unrecognized host open flags: original=0x%x unsupported=0x%x. Passing to guest as is.",
          host_flags,
          unknown);
  }
  int guest_flags = host_flags & ~kSwappedHostFlags;
  for (auto [guest, host] : kSwapped) {
    if (host_flags & host) {
      guest_flags |= guest;
    }
  }
  return guest_flags;
}

}  // namespace berberis
