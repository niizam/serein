// Static glibc smoke test (the M2 exit criterion): libc startup, stdio,
// printf integer formatting, string functions and exit status.
//
//   aarch64-linux-gnu-gcc -O2 -static hello_glibc.c

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%s|%d|%x|%ld", "glibc", argc, 0xbeef, -1234567890123L);
  printf("hello from glibc, argc=%d, %s, len=%zu\n", argc, buf, strlen(argv[0]) > 0 ? strlen(buf) : 0);
  return 42;
}
