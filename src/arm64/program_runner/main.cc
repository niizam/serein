// berberis_program_runner_arm64: runs a static AArch64 Linux executable on an
// x86-64 host.
//
// Same start-up as upstream's GuestLoader::StartExecutable, minus the dynamic
// linker and vDSO (docs/arm64-port.md section 4): InitBerberis, TinyLoader
// maps the executable through MmapForGuest (so GuestMapShadow knows its code),
// the main GuestThread gets the Linux entry stack (argc, argv, envp, auxv),
// and ExecuteGuestCall runs it until exit_group. Threads and signals go
// through upstream guest_os_primitives.

#include <elf.h>
#include <fcntl.h>
#include <malloc.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "berberis/base/bit_util.h"
#include "berberis/base/checks.h"
#include "berberis/base/config_globals.h"
#include "berberis/base/file.h"
#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_os_primitives/guest_thread_manager.h"
#include "berberis/guest_os_primitives/scoped_pending_signals.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/kernel_api/sys_mman_emulation.h"
#include "berberis/runtime/berberis.h"
#include "berberis/runtime_primitives/runtime_library.h"
#include "berberis/runtime_primitives/virtual_guest_call_frame.h"
#include "berberis/tiny_loader/loaded_elf_file.h"
#include "berberis/tiny_loader/tiny_loader.h"

namespace berberis {

namespace {

constexpr size_t kStackAlignment = 16;  // AAPCS64: SP is 16-byte aligned

// AT_HWCAP: the target feature set ("fp asimd aes pmull
// sha1 sha2 crc32 atomics"), all implemented. Bits from Linux's
// arch/arm64/include/uapi/asm/hwcap.h. LRCPC and DCPOP are implemented too
// but not advertised.
constexpr uint64_t kHwcapFp = 1 << 0;
constexpr uint64_t kHwcapAsimd = 1 << 1;
constexpr uint64_t kHwcapAes = 1 << 3;
constexpr uint64_t kHwcapPmull = 1 << 4;
constexpr uint64_t kHwcapSha1 = 1 << 5;
constexpr uint64_t kHwcapSha2 = 1 << 6;
constexpr uint64_t kHwcapCrc32 = 1 << 7;
constexpr uint64_t kHwcapAtomics = 1 << 8;
constexpr uint64_t kGuestHwcap = kHwcapFp | kHwcapAsimd | kHwcapAes | kHwcapPmull | kHwcapSha1 |
                                 kHwcapSha2 | kHwcapCrc32 | kHwcapAtomics;
constexpr uint64_t kGuestHwcap2 = 0;

void Usage(const char* argv0) {
  fprintf(stderr, "Usage: %s guest_executable [arg1 [arg2 ...]]\n", argv0);
}

bool IsAarch64Executable(const char* path, std::string* error_msg) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    *error_msg = std::string("cannot open: ") + strerror(errno);
    return false;
  }
  Elf64_Ehdr header;
  ssize_t size = pread(fd, &header, sizeof(header), 0);
  close(fd);
  if (size != sizeof(header) || memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
      header.e_ident[EI_CLASS] != ELFCLASS64) {
    *error_msg = "not a 64-bit ELF file";
    return false;
  }
  if (header.e_machine != EM_AARCH64) {
    *error_msg = "not an AArch64 executable (e_machine " + std::to_string(header.e_machine) + ")";
    return false;
  }
  return true;
}

// Builds the Linux process entry frame below stack_top:
//   sp -> argc, argv[0..argc-1], NULL, envp[...], NULL, auxv pairs, AT_NULL
// Strings stay where the host has them: guest addresses are host addresses.
GuestAddr InitInitialStack(GuestAddr stack_top,
                           int argc,
                           char* argv[],
                           char* envp[],
                           const LoadedElfFile& elf) {
  static uint8_t random_bytes[16];  // AT_RANDOM: seeds the guest libc's stack protector
  if (getentropy(random_bytes, sizeof(random_bytes)) != 0) {
    memset(random_bytes, 0x5a, sizeof(random_bytes));
  }

  const uint64_t auxv[] = {
      AT_HWCAP,  kGuestHwcap,
      AT_HWCAP2, kGuestHwcap2,
      AT_PAGESZ, static_cast<uint64_t>(sysconf(_SC_PAGESIZE)),
      AT_CLKTCK, static_cast<uint64_t>(sysconf(_SC_CLK_TCK)),
      AT_PHDR,   ToGuestAddr(elf.phdr_table()),
      AT_PHENT,  sizeof(Elf64_Phdr),
      AT_PHNUM,  elf.phdr_count(),
      AT_BASE,   0,  // no interpreter (static executable)
      AT_FLAGS,  0,
      AT_ENTRY,  ToGuestAddr(elf.entry_point()),
      AT_UID,    getuid(),
      AT_EUID,   geteuid(),
      AT_GID,    getgid(),
      AT_EGID,   getegid(),
      AT_SECURE, 0,
      AT_RANDOM, ToGuestAddr(random_bytes),
      AT_EXECFN, ToGuestAddr(argv[0]),
      AT_NULL,   0,
  };

  size_t envc = 0;
  while (envp[envc] != nullptr) {
    envc++;
  }

  size_t frame_size = sizeof(uint64_t) * (1 + (argc + 1) + (envc + 1)) + sizeof(auxv);
  GuestAddr sp = stack_top - frame_size;
  sp = AlignDown(sp, kStackAlignment);

  auto* p = ToHostAddr<uint64_t>(sp);
  *p++ = argc;
  for (int i = 0; i < argc; i++) {
    *p++ = ToGuestAddr(argv[i]);
  }
  *p++ = kNullGuestAddr;
  for (size_t i = 0; i < envc; i++) {
    *p++ = ToGuestAddr(envp[i]);
  }
  *p++ = kNullGuestAddr;
  memcpy(p, auxv, sizeof(auxv));
  return sp;
}

}  // namespace

}  // namespace berberis

int main(int argc, char* argv[], char* envp[]) {
#if defined(__GLIBC__)
  // As upstream program_runner: keep glibc malloc off brk, which belongs to the guest.
  mallopt(M_MMAP_THRESHOLD, 0);
  mallopt(M_TRIM_THRESHOLD, -1);
#endif

  if (argc < 2 || argv[1][0] == '-') {
    berberis::Usage(argv[0]);
    return -1;
  }
  const char* path = argv[1];

  std::string error_msg;
  if (!berberis::IsAarch64Executable(path, &error_msg)) {
    fprintf(stderr, "%s: %s: %s\n", argv[0], path, error_msg.c_str());
    return -1;
  }
  std::string real_path;
  if (!berberis::Realpath(path, &real_path)) {
    fprintf(stderr, "%s: cannot resolve %s\n", argv[0], path);
    return -1;
  }

  berberis::InitBerberis();

  LoadedElfFile elf;
  if (!TinyLoader::LoadFromFile(real_path.c_str(),
                                sysconf(_SC_PAGESIZE),
                                &berberis::MmapForGuest,
                                &berberis::MunmapForGuest,
                                &elf,
                                &error_msg)) {
    fprintf(stderr, "%s: unable to load %s: %s\n", argv[0], path, error_msg.c_str());
    return -1;
  }
  if (elf.e_type() != ET_EXEC) {
    fprintf(stderr, "%s: %s is not a static executable (only ET_EXEC for now)\n", argv[0], path);
    return -1;
  }
  // For readlink("/proc/self/exe") and friends.
  berberis::SetMainExecutableRealPath(real_path);

  berberis::GuestThread* main_thread = berberis::GetCurrentGuestThread();
  berberis::ThreadState* state = main_thread->state();
  berberis::CPUState& cpu = state->cpu;

  berberis::ScopedPendingSignalsEnabler scoped_pending_signals_enabler(main_thread);
  berberis::ScopedVirtualGuestCallFrame virtual_guest_call_frame(
      &cpu, berberis::ToGuestAddr(elf.entry_point()));

  // Guest argv starts at the executable: argv[1..].
  cpu.sp = berberis::InitInitialStack(cpu.sp, argc - 1, argv + 1, envp, elf);

  // Other threads may read envp and auxv on the main thread's stack after it exits.
  main_thread->DisallowStackUnmap();

  berberis::ExecuteGuestCall(state);

  LOG_ALWAYS_FATAL("%s didn't exit()", path);
}
