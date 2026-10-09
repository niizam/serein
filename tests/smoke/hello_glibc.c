// Static glibc smoke test (the M2 exit criterion): libc startup, stdio,
// printf integer formatting, string functions, uname and /proc/cpuinfo (the
// guest's machine, not the host's) and exit status.
//
//   aarch64-linux-gnu-gcc -O2 -static hello_glibc.c

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>

int main(int argc, char** argv) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%s|%d|%x|%ld", "glibc", argc, 0xbeef, -1234567890123L);
  struct utsname u;
  if (uname(&u) != 0) return 1;
  // One block per online CPU, with the advertised features.
  int processors = 0, features_ok = 1;
  FILE* f = fopen("/proc/cpuinfo", "r");
  char line[256];
  while (f && fgets(line, sizeof(line), f)) {
    if (strncmp(line, "processor\t:", 11) == 0) processors++;
    if (strncmp(line, "Features\t:", 10) == 0 &&
        strcmp(line, "Features\t: fp asimd aes pmull sha1 sha2 crc32 atomics\n") != 0) {
      features_ok = 0;
    }
  }
  if (f) fclose(f);
  printf("hello from glibc, argc=%d, %s, len=%zu, machine=%s, cpuinfo=%s\n", argc, buf,
         strlen(argv[0]) > 0 ? strlen(buf) : 0, u.machine,
         processors == get_nprocs() && features_ok ? "ok" : "wrong");
  return 42;
}
