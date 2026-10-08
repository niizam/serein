// Freestanding smoke test: raw syscalls only, no libc. Prints a line, echoes
// argc, and exits 42. Builds for riscv64 and aarch64 so it works with
// translators that implement only the base ISA (e.g. before distro libc's
// newer extensions are supported).
//
//   riscv64-linux-gnu-gcc -march=rv64gc -O2 -static -nostdlib -ffreestanding hello_nolibc.c
//   aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding hello_nolibc.c

typedef unsigned long u64;

#if defined(__riscv)
#define NR_write 64
#define NR_exit_group 94
static long sys3(long n, long a, long b, long c) {
  register long a7 __asm__("a7") = n;
  register long a0 __asm__("a0") = a;
  register long a1 __asm__("a1") = b;
  register long a2 __asm__("a2") = c;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2) : "memory");
  return a0;
}
#elif defined(__aarch64__)
#define NR_write 64
#define NR_exit_group 94
static long sys3(long n, long a, long b, long c) {
  register long x8 __asm__("x8") = n;
  register long x0 __asm__("x0") = a;
  register long x1 __asm__("x1") = b;
  register long x2 __asm__("x2") = c;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
  return x0;
}
#else
#error "unsupported arch"
#endif

static u64 slen(const char* s) {
  u64 n = 0;
  while (s[n]) n++;
  return n;
}

static void puts_(const char* s) { sys3(NR_write, 1, (long)s, (long)slen(s)); }

__attribute__((noreturn, used)) void c_start(long* sp) {
  long argc = sp[0];
  char digit[3] = {(char)('0' + argc % 10), '\n', 0};
  puts_("hello from nolibc, argc=");
  puts_(digit);
  sys3(NR_exit_group, 42, 0, 0);
  __builtin_unreachable();
}

#if defined(__riscv)
__asm__(".globl _start\n_start:\n  mv a0, sp\n  j c_start\n");
#else
__asm__(".globl _start\n_start:\n  mov x0, sp\n  b c_start\n");
#endif
