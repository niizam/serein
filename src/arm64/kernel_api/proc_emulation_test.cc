// The guest's view of /proc/self/maps (proc_emulation_arm64.cc).

#include "gtest/gtest.h"

#include <string>

#include "berberis/kernel_api/arm64/proc_emulation.h"

namespace berberis {

namespace {

constexpr char kGuestLinker[] = "/system/bin/arm64/linker64";

TEST(GuestMaps, LinkersSwapped) {
  const std::string maps =
      "5f2a00000-5f2a1f000 r--p 00000000 fd:00 1234                           "
      "/apex/com.android.runtime/bin/linker64\n"
      "5f2a1f000-5f2b4c000 r-xp 0001f000 fd:00 1234                           "
      "/apex/com.android.runtime/bin/linker64\n"
      "6000000000-6000001000 rw-p 00000000 00:00 0                            [anon:x]\n"
      "7000000000-7000030000 r--p 00000000 fd:00 77                           "
      "/system/bin/arm64/linker64\n"
      "7000030000-7000100000 r-xp 00030000 fd:00 77                           "
      "/system/bin/arm64/linker64\n"
      "7ffd0000-7ffd1000 rw-p 00000000 00:00 0 \n"
      "8000000000-8000001000 r--p 00000000 fd:00 99                           "
      "/system/lib64/arm64/liblinker64_helper.so\n";
  const std::string expected =
      "6000000000-6000001000 rw-p 00000000 00:00 0                            [anon:x]\n"
      "7000000000-7000030000 r--p 00000000 fd:00 77                           "
      "/apex/com.android.runtime/bin/linker64\n"
      "7000030000-7000100000 r-xp 00030000 fd:00 77                           "
      "/apex/com.android.runtime/bin/linker64\n"
      "7ffd0000-7ffd1000 rw-p 00000000 00:00 0 \n"
      "8000000000-8000001000 r--p 00000000 fd:00 99                           "
      "/system/lib64/arm64/liblinker64_helper.so\n";
  EXPECT_EQ(RewriteMapsForGuest(maps, kGuestLinker), expected);
}

TEST(GuestMaps, NoTrailingNewlineAndAnonymous) {
  EXPECT_EQ(RewriteMapsForGuest("1000-2000 ---p 00000000 00:00 0", kGuestLinker),
            "1000-2000 ---p 00000000 00:00 0");
  EXPECT_EQ(RewriteMapsForGuest("1000-2000 r--p 0 fd:00 7 /system/bin/arm64/linker64",
                                kGuestLinker),
            "1000-2000 r--p 0 fd:00 7 /apex/com.android.runtime/bin/linker64");
  EXPECT_EQ(RewriteMapsForGuest("", kGuestLinker), "");
}

}  // namespace

}  // namespace berberis
