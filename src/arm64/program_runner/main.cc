// berberis_program_runner_arm64: runs a static AArch64 Linux executable on an
// x86-64 host with the ARM64 interpreter.
//
// M2 shape (docs/arm64-port.md section 2): TinyLoader maps the executable,
// we build the Linux initial stack (argc, argv, envp, auxv), then interpret
// forever; the guest leaves through exit/exit_group. Dynamic executables, the
// full GuestLoader path and threads come with M3.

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
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/interpreter/arm64/interpreter.h"
#include "berberis/tiny_loader/loaded_elf_file.h"
#include "berberis/tiny_loader/tiny_loader.h"

namespace berberis {

namespace {

constexpr size_t kGuestStackSize = 8 * 1024 * 1024;
constexpr size_t kStackAlignment = 16;  // AAPCS64: SP is 16-byte aligned

// AT_HWCAP advertises only what the interpreter implements. FP and ASIMD
// (HWCAP_FP = 1 << 0, HWCAP_ASIMD = 1 << 1) and the rest of the target
// profile get added as they land (M4).
constexpr uint64_t kGuestHwcap = 0;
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

// Builds the Linux process entry stack at the top of [stack, stack + size):
//   sp -> argc, argv[0..argc-1], NULL, envp[...], NULL, auxv pairs, AT_NULL
// Strings stay where the host has them: guest addresses are host addresses.
GuestAddr InitInitialStack(void* stack,
                           size_t size,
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
  GuestAddr sp = ToGuestAddr(stack) + size - frame_size;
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
  LoadedElfFile elf;
  if (!TinyLoader::LoadFromFile(path, &elf, &error_msg)) {
    fprintf(stderr, "%s: unable to load %s: %s\n", argv[0], path, error_msg.c_str());
    return -1;
  }
  if (elf.e_type() != ET_EXEC) {
    fprintf(stderr, "%s: %s is not a static executable (M2 supports only ET_EXEC)\n", argv[0], path);
    return -1;
  }

  void* stack = mmap(nullptr,
                     berberis::kGuestStackSize,
                     PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK,
                     -1,
                     0);
  if (stack == MAP_FAILED) {
    perror("mmap guest stack");
    return -1;
  }

  berberis::ThreadState* state = berberis::CreateThreadState();
  if (state == nullptr) {
    fprintf(stderr, "%s: cannot allocate guest thread state\n", argv[0]);
    return -1;
  }
  // Guest argv starts at the executable: argv[1..].
  state->cpu.sp =
      berberis::InitInitialStack(stack, berberis::kGuestStackSize, argc - 1, argv + 1, envp, elf);
  state->cpu.insn_addr = berberis::ToGuestAddr(elf.entry_point());

  berberis::InitInterpreter();
  while (true) {
    berberis::InterpretInsn(state);
  }
}
