// Runs single A64 encodings and reports whether each one executes, raises
// SIGILL or another signal. Used to ask an oracle (qemu-aarch64)
// about encodings where the fuzzer finds a divergence, typically
// CONSTRAINED UNPREDICTABLE should-be-one/zero fields.
//
//   aarch64-linux-gnu-gcc -O2 -static probe_insns.c -o probe_insns
//   qemu-aarch64 ./probe_insns probe_insns 9bdc77b2 ...
//
// Each encoding runs in a forked child (some translators hang when a SIGILL
// handler skips the instruction), from an RWX page, followed by RET. X0-X7
// point to a zeroed buffer so that most memory forms don't fault.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static long buffer[512];

int main(int argc, char** argv) {
  unsigned* code = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (code == MAP_FAILED) {
    perror("mmap");
    return 1;
  }
  for (int i = 1; i < argc; i++) {
    unsigned insn = strtoul(argv[i], NULL, 16);
    code[0] = insn;
    code[1] = 0xd65f03c0;  // ret
    __builtin___clear_cache((char*)code, (char*)(code + 2));
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
      long* b = buffer + 256;
      __asm__ volatile(
          "mov x0, %0\nmov x1, %0\nmov x2, %0\nmov x3, %0\n"
          "mov x4, %0\nmov x5, %0\nmov x6, %0\nmov x7, %0\n"
          "blr %1"
          :
          : "r"(b), "r"(code)
          : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
            "x13", "x14", "x15", "x16", "x17", "x30", "memory", "cc");
      _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    const char* result;
    char other[32];
    if (WIFEXITED(status)) {
      result = "ok";
    } else if (WTERMSIG(status) == 4) {
      result = "SIGILL";
    } else {
      snprintf(other, sizeof(other), "signal %d", WTERMSIG(status));
      result = other;
    }
    printf("%08x %s\n", insn, result);
  }
  return 0;
}
