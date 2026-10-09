// /proc/cpuinfo and /proc/self/auxv for ARM64 guests.
//
// /proc/self/auxv: the kernel's copy is the host's (x86 AT_HWCAP bits,
// AT_PLATFORM "x86_64"); guests that parse it instead of calling getauxval
// get the vector the guest was started with.
//
// /proc/cpuinfo: guests read /proc/cpuinfo to count CPUs and to detect features (Unity
// counts "processor" lines and falls back to the device's primary ABI,
// x86_64, when it can't). The host file describes x86 CPUs, and upstream's
// TryTranslateProcCpuinfoPath (open_emulation.cc) redirects the path to an
// image-provided text file that a stock image doesn't have. So we generate
// the text ourselves, in the format of Linux's arch/arm64/kernel/cpuinfo.c
// (c_show): one block per online CPU, the advertised HWCAPs, and the MIDR
// fields of the MIDR_EL1 the interpreter reports.

#include "berberis/kernel_api/arm64/proc_emulation.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "berberis/runtime_primitives/arm64/hwcap.h"

namespace berberis {

namespace {

// MIDR_EL1 as read by MRS (interpreter_impl.h kMidrEl1): implementer 0x00,
// variant 0, part 0x000, revision 0.
constexpr unsigned kMidrImplementer = 0x00;
constexpr unsigned kMidrVariant = 0x0;
constexpr unsigned kMidrPart = 0x000;
constexpr unsigned kMidrRevision = 0;

// Names of AT_HWCAP bits, in bit order (Linux's hwcap_str).
constexpr const char* kHwcapNames[] = {
    "fp",    "asimd", "evtstrm", "aes",     "pmull", "sha1",   "sha2",  "crc32",
    "atomics", "fphp", "asimdhp", "cpuid", "asimdrdm", "jscvt", "fcma", "lrcpc",
};

// CPU numbers from a sysfs list such as "0-3,6".
std::string OnlineCpus() {
  std::string list = "0";
  if (FILE* f = fopen("/sys/devices/system/cpu/online", "re")) {
    char buf[256];
    if (fgets(buf, sizeof(buf), f)) {
      list = buf;
    }
    fclose(f);
  }
  return list;
}

std::string GenerateCpuinfo() {
  std::string features;
  for (size_t bit = 0; bit < sizeof(kHwcapNames) / sizeof(kHwcapNames[0]); bit++) {
    if (arm64::kGuestHwcap & (uint64_t{1} << bit)) {
      features += ' ';
      features += kHwcapNames[bit];
    }
  }

  std::string text;
  std::string list = OnlineCpus();
  const char* p = list.c_str();
  while (*p >= '0' && *p <= '9') {
    char* end;
    long first = strtol(p, &end, 10);
    long last = first;
    if (*end == '-') {
      last = strtol(end + 1, &end, 10);
    }
    for (long cpu = first; cpu <= last; cpu++) {
      char block[512];
      snprintf(block, sizeof(block),
               "processor\t: %ld\n"
               "BogoMIPS\t: 2.00\n"
               "Features\t:%s\n"
               "CPU implementer\t: 0x%02x\n"
               "CPU architecture: 8\n"
               "CPU variant\t: 0x%x\n"
               "CPU part\t: 0x%03x\n"
               "CPU revision\t: %u\n\n",
               cpu, features.c_str(), kMidrImplementer, kMidrVariant, kMidrPart, kMidrRevision);
      text += block;
    }
    p = *end == ',' ? end + 1 : end;
  }
  return text;
}

std::vector<uint64_t>& GuestAuxv() {
  static std::vector<uint64_t> auxv;
  return auxv;
}

bool IsSameFile(int dirfd, const char* path, int host_flags, const char* proc_path) {
  struct stat path_stat;
  struct stat proc_stat;
  int stat_flags = (host_flags & O_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0;
  return fstatat(dirfd, path, &path_stat, stat_flags) == 0 && stat(proc_path, &proc_stat) == 0 &&
         !S_ISLNK(path_stat.st_mode) && path_stat.st_ino == proc_stat.st_ino &&
         path_stat.st_dev == proc_stat.st_dev;
}

// A fresh read-only file holding data, so each opener has its own offset and
// writes fail as they do on the real file.
int OpenReadOnlyCopy(const char* name, const void* data, size_t size, int host_flags) {
  int fd = memfd_create(name, MFD_CLOEXEC);
  if (fd == -1) {
    return -1;
  }
  if (write(fd, data, size) != static_cast<ssize_t>(size)) {
    close(fd);
    return -1;
  }
  char self_path[64];
  snprintf(self_path, sizeof(self_path), "/proc/self/fd/%d", fd);
  int ro_fd = open(self_path, O_RDONLY | (host_flags & O_CLOEXEC));
  close(fd);
  return ro_fd;
}

}  // namespace

void SetGuestAuxv(const uint64_t* auxv, size_t size_bytes) {
  GuestAuxv().assign(auxv, auxv + size_bytes / sizeof(uint64_t));
}

int TryOpenGuestProcFile(int dirfd, const char* path, int host_flags) {
  if ((host_flags & O_ACCMODE) != O_RDONLY || path == nullptr ||
      strncmp(path, "/proc/", 6) != 0) {
    // ART's bind mount over /proc/cpuinfo keeps the /proc path; relative
    // paths into /proc are rare enough to leave to the host.
    return -2;
  }
  if (IsSameFile(dirfd, path, host_flags, "/proc/cpuinfo")) {
    static const std::string text = GenerateCpuinfo();
    return OpenReadOnlyCopy("cpuinfo", text.data(), text.size(), host_flags);
  }
  const std::vector<uint64_t>& auxv = GuestAuxv();
  if (!auxv.empty() && IsSameFile(dirfd, path, host_flags, "/proc/self/auxv")) {
    return OpenReadOnlyCopy("auxv", auxv.data(), auxv.size() * sizeof(uint64_t), host_flags);
  }
  return -2;
}

}  // namespace berberis
