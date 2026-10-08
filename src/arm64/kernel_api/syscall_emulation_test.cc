// Tests of the ARM64 guest syscall layer on the x86-64 host.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>

#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/kernel_api/open_emulation.h"
#include "berberis/kernel_api/run_guest_syscall.h"
#include "gtest/gtest.h"

namespace berberis {
namespace {

// arm64 values (arch/arm64/include/uapi/asm/fcntl.h).
constexpr int kArm64Directory = 0040000;
constexpr int kArm64NoFollow = 0100000;
constexpr int kArm64Direct = 0200000;
constexpr int kArm64LargeFile = 0400000;

TEST(Arm64OpenFlags, ToHost) {
  EXPECT_EQ(ToHostOpenFlags(O_RDWR | O_CREAT | O_CLOEXEC), O_RDWR | O_CREAT | O_CLOEXEC);
  EXPECT_EQ(ToHostOpenFlags(kArm64Directory), O_DIRECTORY);
  EXPECT_EQ(ToHostOpenFlags(kArm64NoFollow), O_NOFOLLOW);
  EXPECT_EQ(ToHostOpenFlags(kArm64Direct), O_DIRECT);
  EXPECT_EQ(ToHostOpenFlags(kArm64LargeFile), 0100000);
  EXPECT_EQ(ToHostOpenFlags(kArm64Directory | kArm64Direct | O_NONBLOCK),
            O_DIRECTORY | O_DIRECT | O_NONBLOCK);
}

TEST(Arm64OpenFlags, RoundTrip) {
  for (int flags : {0, O_WRONLY | O_APPEND, kArm64Directory | kArm64NoFollow,
                    kArm64Direct | kArm64LargeFile | O_SYNC, O_PATH | kArm64NoFollow}) {
    EXPECT_EQ(ToGuestOpenFlags(ToHostOpenFlags(flags)), flags) << std::oct << flags;
  }
}

class Arm64SyscallTest : public ::testing::Test {
 protected:
  Arm64SyscallTest() { state_.thread = guest_thread_.get(); }

  long Syscall(uint64_t nr, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0,
               uint64_t a4 = 0, uint64_t a5 = 0) {
    state_.cpu.x[8] = nr;
    uint64_t args[] = {a0, a1, a2, a3, a4, a5};
    memcpy(state_.cpu.x, args, sizeof(args));
    RunGuestSyscall(&state_);
    return static_cast<long>(state_.cpu.x[0]);
  }
  ThreadState state_{};
  // Syscalls disable pending guest signals on the current GuestThread, as upstream's tests.
  std::unique_ptr<GuestThread, decltype(&GuestThread::Destroy)> guest_thread_{
      GuestThread::CreateForTest(&state_), GuestThread::Destroy};
};

// asm-generic syscall numbers.
constexpr uint64_t kNrClose = 57;
constexpr uint64_t kNrOpenat = 56;
constexpr uint64_t kNrNewfstatat = 79;
constexpr uint64_t kNrGetpid = 172;
constexpr uint64_t kNrMunmap = 215;
constexpr uint64_t kNrMmap = 222;

TEST_F(Arm64SyscallTest, OpenatTranslatesFlags) {
  // With the arm64 O_DIRECTORY value, opening a regular file must fail with ENOTDIR.
  long fd = Syscall(kNrOpenat, static_cast<uint64_t>(AT_FDCWD), ToGuestAddr("/proc/self/exe"),
                    kArm64Directory);
  EXPECT_EQ(fd, -ENOTDIR);
  fd = Syscall(kNrOpenat, static_cast<uint64_t>(AT_FDCWD), ToGuestAddr("/"), kArm64Directory);
  ASSERT_GE(fd, 0);
  EXPECT_EQ(Syscall(kNrClose, fd), 0);
}

TEST_F(Arm64SyscallTest, NewfstatatFillsGuestStat) {
  // asm-generic struct stat: st_mode at offset 16, st_size at 48, 128 bytes total.
  alignas(8) uint8_t guest_stat[128];
  memset(guest_stat, 0xcc, sizeof(guest_stat));
  ASSERT_EQ(Syscall(kNrNewfstatat, static_cast<uint64_t>(AT_FDCWD), ToGuestAddr("/"),
                    ToGuestAddr(guest_stat), 0),
            0);
  uint32_t mode;
  memcpy(&mode, guest_stat + 16, sizeof(mode));
  EXPECT_TRUE(S_ISDIR(mode));
}

TEST_F(Arm64SyscallTest, MmapAndMunmap) {
  long addr = Syscall(kNrMmap, 0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                      static_cast<uint64_t>(-1), 0);
  ASSERT_GT(addr, 0);
  *ToHostAddr<int>(static_cast<GuestAddr>(addr)) = 42;
  EXPECT_EQ(Syscall(kNrMunmap, static_cast<uint64_t>(addr), 4096), 0);
}

TEST_F(Arm64SyscallTest, PassThroughAndUnknown) {
  EXPECT_EQ(Syscall(kNrGetpid), getpid());
  EXPECT_EQ(Syscall(0xfff), -ENOSYS);
  EXPECT_EQ(Syscall(258), -ENOSYS);  // riscv_hwprobe's number: not an arm64 syscall
}

}  // namespace
}  // namespace berberis
