// Differential self-test for AArch64 `DC ZVA` (data cache zero by address).
//
// DC ZVA zeroes the 64-byte block (DCZID_EL0.BS = 4) containing the address
// in the source register, aligned down to a 64-byte boundary. The interpreter
// models it as memset(addr & ~63, 0, 64); the lite translator emits four
// 16-byte zero stores with recovery points.
//
// This program issues DC ZVA repeatedly and prints:
//   block_nonzero=<n>    number of nonzero bytes in the zeroed block [64,128)
//   outside_nonzero=<n>  number of nonzero bytes outside that block
//   hash=<hex>           FNV-1a 64 of the whole 256-byte buffer
// All three must match the golden. If DC ZVA is skipped, block_nonzero=64
// and the hash diverges.
//
// The same guest also serves as the interpreter golden for the heavy-tier
// DC ZVA differential in the Benthic Systems fork (Benthic-Systems/serein,
// branch digitalis-opt), where the heavy decoder must bail out to lite
// instead of NOPing this instruction.
//
// Build:
//   aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding \
//       -fno-stack-protector -march=armv8-a dczva_selftest_arm64.c -o dczva

typedef unsigned long u64;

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

static char out_buf[4096];
static u64 out_len;

static void flush(void) {
  sys3(NR_write, 1, (long)out_buf, (long)out_len);
  out_len = 0;
}

static void put_char(char c) {
  if (out_len == sizeof(out_buf)) {
    flush();
  }
  out_buf[out_len++] = c;
}

static void put_str(const char* s) {
  while (*s) {
    put_char(*s++);
  }
}

static void put_dec(u64 v) {
  char tmp[24];
  int n = 0;
  if (v == 0) {
    put_char('0');
    return;
  }
  while (v) {
    tmp[n++] = '0' + (v % 10);
    v /= 10;
  }
  while (n) {
    put_char(tmp[--n]);
  }
}

static void put_hex(u64 v) {
  for (int i = 60; i >= 0; i -= 4) {
    put_char("0123456789abcdef"[(v >> i) & 0xf]);
  }
}

// 64-byte aligned so the DC ZVA block boundaries are unambiguous.
static unsigned char g_buf[256] __attribute__((aligned(64)));

// Initialized data keeps the RW LOAD segment's p_filesz nonzero so the
// program runner accepts the ELF (a pure-BSS freestanding binary has a RW
// segment whose p_offset lies past the end of the file).
__attribute__((used)) static unsigned char g_data[16] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

__attribute__((noreturn, used)) void c_start(long* sp) {
  (void)sp;
  u64 hash = 14695981039346656037ULL;
  u64 block_nonzero = 0;
  u64 outside_nonzero = 0;

  // Repeat so DC ZVA is exercised many times (also enough entries for a
  // two-gear runner to gear this region up to heavy in the fork's setup).
  for (int it = 0; it < 256; ++it) {
    for (int i = 0; i < 256; ++i) {
      g_buf[i] = (unsigned char)(0x5A + (i & 0x3f));  // never zero
    }

    // &g_buf[96] is 32 bytes into the block starting at g_buf+64, so DC ZVA
    // must zero exactly g_buf[64..128) after aligning down.
    unsigned long addr = (unsigned long)&g_buf[96];
    __asm__ volatile("dc zva, %0" : : "r"(addr) : "memory");
  }

  for (int i = 0; i < 256; ++i) {
    if (i >= 64 && i < 128) {
      if (g_buf[i] != 0) block_nonzero++;
    } else {
      if (g_buf[i] != 0) outside_nonzero++;
    }
    hash ^= g_buf[i];
    hash *= 1099511628211ULL;
  }
  for (int i = 0; i < 16; ++i) {
    hash ^= g_data[i];
  }

  put_str("block_nonzero=");
  put_dec(block_nonzero);
  put_char('\n');
  put_str("outside_nonzero=");
  put_dec(outside_nonzero);
  put_char('\n');
  put_str("hash=");
  put_hex(hash);
  put_char('\n');
  flush();

  sys3(NR_exit_group, 0, 0, 0);
  __builtin_unreachable();
}

__asm__(".globl _start\n_start:\n  mov x0, sp\n  b c_start\n");
