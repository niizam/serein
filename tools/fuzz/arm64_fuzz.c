// Differential instruction fuzzer for the ARM64 guest (freestanding, no libc).
//
// Runs random encodings from one instruction class with random register
// state and hashes everything observable: X0-X30, SP, NZCV, V0-V31, FPSR,
// FPCR, a guarded scratch page, and the signal (number, code, address, PC)
// if the block faulted. Run the same class and seed under qemu-aarch64 and
// under our runner; the output must be identical. tools/fuzz/run_fuzz.sh
// does that, and on a mismatch narrows it down to the first differing
// iteration (verbose mode prints each iteration's encodings and state).
//
//   arm64_fuzz <class> <seed> <iterations> [block_len] [v|h <first> <count>]
//
// `v` prints each iteration in the range in full (encodings, input and
// output state); `h` prints one "iteration hash" line each.
//
// Each iteration: random state -> `block_len` random instructions of the
// class (they stop at the first fault) -> state saved. Classes are fixed-bit
// patterns over the encoding space, so unallocated encodings inside a class
// are exercised too (both sides must raise SIGILL). Branches and system
// instructions are not fuzzed.
//
// Determinism: the code buffer and the scratch page live at fixed addresses
// (ADR/ADRP results and pointers in registers are hashed), the exclusive
// monitor is cleared before each block, and the scratch page is restored
// after each iteration.
//
// Speed: the prologue/epilogue page is never written (so qemu keeps its
// translation); each block goes into the next slot of a second page. The
// register state is chained: an iteration starts from the previous one's
// output with SP, NZCV, FPCR and a few X and V registers re-randomized (all
// of them every 64 iterations).
//
// Explained divergences are avoided by normalize(): encodings whose
// CONSTRAINED UNPREDICTABLE choice differs between qemu and us (the
// choice we follow) are rewritten to their canonical form.
//
//   aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding -fno-stack-protector \
//       -fno-tree-loop-distribute-patterns -mgeneral-regs-only \
//       -march=armv8.2-a+crypto+rcpc arm64_fuzz.c

typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

// The compiler may emit calls to these for struct copies.
void* memcpy(void* dst, const void* src, unsigned long n) {
  char* d = dst;
  const char* s = src;
  while (n--) {
    *d++ = *s++;
  }
  return dst;
}

void* memset(void* dst, int c, unsigned long n) {
  char* d = dst;
  while (n--) {
    *d++ = (char)c;
  }
  return dst;
}

// ---- Syscalls ----

#define NR_write 64
#define NR_exit_group 94
#define NR_rt_sigaction 134
#define NR_sigaltstack 132
#define NR_mmap 222
#define NR_rt_sigreturn 139

static long sys6(long n, long a, long b, long c, long d, long e, long f) {
  register long x8 __asm__("x8") = n;
  register long x0 __asm__("x0") = a;
  register long x1 __asm__("x1") = b;
  register long x2 __asm__("x2") = c;
  register long x3 __asm__("x3") = d;
  register long x4 __asm__("x4") = e;
  register long x5 __asm__("x5") = f;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                   : "memory");
  return x0;
}

static char out_buf[1 << 16];
static u64 out_len;

static void flush(void) {
  sys6(NR_write, 1, (long)out_buf, (long)out_len, 0, 0, 0);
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

static void put_hex(u64 v, int digits) {
  for (int i = 4 * (digits - 1); i >= 0; i -= 4) {
    put_char("0123456789abcdef"[(v >> i) & 0xf]);
  }
}

static void put_dec(u64 v) {
  char tmp[24];
  int n = 0;
  do {
    tmp[n++] = '0' + v % 10;
    v /= 10;
  } while (v);
  while (n) {
    put_char(tmp[--n]);
  }
}

static __attribute__((noreturn)) void die(const char* msg) {
  put_str("error: ");
  put_str(msg);
  put_char('\n');
  flush();
  sys6(NR_exit_group, 2, 0, 0, 0, 0, 0);
  __builtin_unreachable();
}

static int str_eq(const char* a, const char* b) {
  while (*a && *a == *b) {
    a++, b++;
  }
  return *a == *b;
}

static u64 parse_u64(const char* s) {
  u64 v = 0;
  if (s[0] == '0' && s[1] == 'x') {
    for (s += 2; *s; s++) {
      v = v * 16 + (*s <= '9' ? *s - '0' : (*s | 0x20) - 'a' + 10);
    }
    return v;
  }
  for (; *s; s++) {
    v = v * 10 + (*s - '0');
  }
  return v;
}

// ---- Classes: encoding = (random & ~mask) | value ----

static const struct {
  const char* name;
  u32 mask, value;
  int memory;  // registers mostly point into the scratch page
} kClasses[] = {
    {"dp_imm", 0x1c000000, 0x10000000, 0},          // data processing, immediate
    {"dp_reg", 0x0e000000, 0x0a000000, 0},          // data processing, register
    {"ldst_gp", 0x0e000000, 0x08000000, 1},         // loads/stores, general registers (incl. atomics)
    {"ldst_simd", 0x0e000000, 0x0c000000, 1},       // loads/stores, SIMD&FP registers
    {"ldst_atomic", 0x3f200c00, 0x38200000, 1},     // LSE atomic memory operations
    {"ldst_excl", 0x3f000000, 0x08000000, 1},       // exclusives, ordered, CAS(P)
    {"fp_scalar", 0x5e000000, 0x1e000000, 0},       // scalar FP (all of op0 = x1111, bit 30 = 0)
    // The narrower FP classes fix M = S = 0 and type<1> = 0 (S or D), which
    // the broad fp_scalar class leaves random.
    {"fp_dp", 0xffa00000, 0x1e200000, 0},           // scalar FP data processing, compares, FP<->int
    {"fp_conv", 0x7fa0fc00, 0x1e200000, 0},         // FP<->integer (sf random)
    {"fp_fixed", 0x7fa00000, 0x1e000000, 0},        // FP<->fixed point (sf random)
    {"fp_3src", 0xff800000, 0x1f000000, 0},         // FMADD and friends
    {"simd_vec", 0x9e000000, 0x0e000000, 0},        // AdvSIMD vector (all)
    {"simd_scalar", 0xde000000, 0x5e000000, 0},     // AdvSIMD scalar (all, incl. SHA)
    {"simd_same", 0x9f200400, 0x0e200400, 0},       // vector three same
    {"simd_misc", 0x9f3e0c00, 0x0e200800, 0},       // vector two-register misc
    {"simd_diff", 0x9f200c00, 0x0e200000, 0},       // vector three different
    {"simd_indexed", 0x9f000400, 0x0f000000, 0},    // vector by element
    {"simd_shift", 0x9f800400, 0x0f000400, 0},      // shift by immediate, modified immediate
    {"simd_permute", 0x9f208400, 0x0e000000, 0},    // copy, permute, extract, table
    {"simd_across", 0x9f3e0c00, 0x0e300800, 0},     // across lanes
    {"crypto", 0xfff00c00, 0x4e200800, 0},          // AES (plus neighbours in two-reg misc)
    {"crypto_sha", 0xff208c00, 0x5e000000, 0},      // SHA three-register (plus neighbours)
};

#define N_CLASSES (sizeof(kClasses) / sizeof(kClasses[0]))

// Rewrites encodings with a known, explained divergence (see the header).
// Each case: what qemu does, what we do.
static u32 normalize(u32 insn) {
  // SMULH/UMULH with Ra != 11111 (should-be-one): qemu UNDEFINED, we
  // executes as SMULH/UMULH.
  if ((insn & 0xff608000) == 0x9b400000) {
    insn |= 0x1f << 10;
  }
  // CAS, CASA, CASL, CASAL (all sizes) with Rt2 != 11111 (should-be-one):
  // qemu UNDEFINED, we execute as CAS.
  if ((insn & 0x3fa00000) == 0x08a00000) {
    insn |= 0x1f << 10;
  }
  // LDAPR, LDAPRH, LDAPRB with Rs != 11111 (should-be-one): qemu UNDEFINED,
  // we execute as LDAPR.
  if ((insn & 0x3fe0fc00) == 0x38a0c000) {
    insn |= 0x1f << 16;
  }
  // Store-exclusive (STXR, STLXR, STXP, STLXP) and CASP: base forced to SP,
  // which is aligned and mapped. The Arm pseudocode (ExclusiveMonitorsPass)
  // raises the alignment fault before looking at the monitor, as we do; qemu
  // and we just fail a store-exclusive without a reservation.
  if ((insn & 0x3fc00000) == 0x08000000) {
    insn |= 0x1f << 5;
  }
  // LDAR/STLR family (o2 = 1, o1 = 0) with Rs or Rt2 != 11111 (should-be-one):
  // qemu UNDEFINED, we execute. And o0 = 0 is LDLAR/STLLR (FEAT_LOR,
  // ARMv8.1): UNDEFINED in our profile but implemented by
  // qemu's cortex-a76 model, which we need for LSE and LDAPR; made LDAR/STLR.
  if ((insn & 0x3fa00000) == 0x08800000) {
    insn |= (0x1f << 16) | (1 << 15) | (0x1f << 10);
  }
  // CASP, CASPA, CASPL, CASPAL (size 0x) with Rt2 != 11111 (should-be-one):
  // qemu UNDEFINED, we execute.
  if ((insn & 0xbfa00000) == 0x08200000) {
    insn |= 0x1f << 10;
  }
  return insn;
}

// ---- PRNG (splitmix64) ----

static u64 g_rng;

static u64 rnd(void) {
  u64 z = (g_rng += 0x9e3779b97f4a7c15);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
  z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
  return z ^ (z >> 31);
}

static u64 rnd_below(u64 n) {
  return rnd() % n;
}

// ---- Fixed memory layout ----

#define CODE_ADDR 0x5a0000000000UL    // code buffer (RWX)
#define SCRATCH_ADDR 0x5b0000000000UL // guard page, scratch page, guard page
#define PAGE 4096UL
#define WINDOW (SCRATCH_ADDR + PAGE)

#define MAX_BLOCK 16

// State block layout shared with the asm template (offsets in bytes).
struct State {
  u64 x[31];      // 0
  u64 sp;         // 248
  u64 nzcv;       // 256
  u64 fpsr;       // 264
  u64 fpcr;       // 272
  u64 slot;       // 280: where the prologue jumps (not part of the state)
  u64 v[64];      // 288: v0 low, v0 high, v1 low, ...
};

struct Host {
  u64 x19_30[12];  // 0
  u64 sp;          // 96
};

// State copy, a word at a time (a byte loop would dominate an iteration
// under an interpreter). The slot pointer isn't state.
static void copy_state(struct State* dst, const struct State* src) {
  u64* d = (u64*)dst;
  const u64* s = (const u64*)src;
  for (u64 i = 0; i < sizeof(struct State) / 8; i++) {
    d[i] = s[i];
  }
  dst->slot = 0;
}

struct State g_in __attribute__((aligned(16)));
struct State g_out __attribute__((aligned(16)));
struct Host g_host __attribute__((aligned(16)));

// Signal outcome of the last block (signo = 0: ran to the end).
static struct {
  u64 signo, code, addr, pc;
} g_sig;

static u8 g_shadow[PAGE];

// ---- Code template (first code page): [pool][prologue][epilogue] ----

extern const u8 tmpl_start[], tmpl_epilogue[], tmpl_end[];

// Slots on the second code page: [ldr x29; ldr x30; block; b epilogue].
#define SLOT_BYTES 128
#define SLOT_HEADER 8
#define N_SLOTS (PAGE / SLOT_BYTES)
void fuzz_enter(u64 code);

__asm__(
    ".text\n"
    ".balign 16\n"
    ".globl tmpl_start\n"
    "tmpl_start:\n"
    "pool_in: .quad g_in\n"
    "pool_out: .quad g_out\n"
    "pool_host: .quad g_host\n"
    ".quad 0\n"
    // Prologue: load the state with x30 as the base, x30 last.
    "ldr x30, pool_in\n"
    "clrex\n"
    "ldp q0, q1, [x30, #288]\n"
    "ldp q2, q3, [x30, #320]\n"
    "ldp q4, q5, [x30, #352]\n"
    "ldp q6, q7, [x30, #384]\n"
    "ldp q8, q9, [x30, #416]\n"
    "ldp q10, q11, [x30, #448]\n"
    "ldp q12, q13, [x30, #480]\n"
    "ldp q14, q15, [x30, #512]\n"
    "ldp q16, q17, [x30, #544]\n"
    "ldp q18, q19, [x30, #576]\n"
    "ldp q20, q21, [x30, #608]\n"
    "ldp q22, q23, [x30, #640]\n"
    "ldp q24, q25, [x30, #672]\n"
    "ldp q26, q27, [x30, #704]\n"
    "ldp q28, q29, [x30, #736]\n"
    "ldp q30, q31, [x30, #768]\n"
    "ldr x0, [x30, #256]\n"
    "msr nzcv, x0\n"
    "ldr x0, [x30, #272]\n"
    "msr fpcr, x0\n"
    "ldr x0, [x30, #264]\n"
    "msr fpsr, x0\n"
    "ldr x0, [x30, #248]\n"
    "mov sp, x0\n"
    "ldp x0, x1, [x30, #0]\n"
    "ldp x2, x3, [x30, #16]\n"
    "ldp x4, x5, [x30, #32]\n"
    "ldp x6, x7, [x30, #48]\n"
    "ldp x8, x9, [x30, #64]\n"
    "ldp x10, x11, [x30, #80]\n"
    "ldp x12, x13, [x30, #96]\n"
    "ldp x14, x15, [x30, #112]\n"
    "ldp x16, x17, [x30, #128]\n"
    "ldp x18, x19, [x30, #144]\n"
    "ldp x20, x21, [x30, #160]\n"
    "ldp x22, x23, [x30, #176]\n"
    "ldp x24, x25, [x30, #192]\n"
    "ldp x26, x27, [x30, #208]\n"
    "ldr x28, [x30, #224]\n"
    // The slot starts with "ldr x29, [x30, #232]; ldr x30, [x30, #240]".
    "ldr x29, [x30, #280]\n"
    "br x29\n"
    // Epilogue: x0 goes to TPIDR_EL0 (no TLS here) to free a base register.
    ".globl tmpl_epilogue\n"
    "tmpl_epilogue:\n"
    "msr tpidr_el0, x0\n"
    "ldr x0, pool_out\n"
    "str x1, [x0, #8]\n"
    "stp x2, x3, [x0, #16]\n"
    "stp x4, x5, [x0, #32]\n"
    "stp x6, x7, [x0, #48]\n"
    "stp x8, x9, [x0, #64]\n"
    "stp x10, x11, [x0, #80]\n"
    "stp x12, x13, [x0, #96]\n"
    "stp x14, x15, [x0, #112]\n"
    "stp x16, x17, [x0, #128]\n"
    "stp x18, x19, [x0, #144]\n"
    "stp x20, x21, [x0, #160]\n"
    "stp x22, x23, [x0, #176]\n"
    "stp x24, x25, [x0, #192]\n"
    "stp x26, x27, [x0, #208]\n"
    "stp x28, x29, [x0, #224]\n"
    "str x30, [x0, #240]\n"
    "mrs x1, tpidr_el0\n"
    "str x1, [x0, #0]\n"
    "mov x1, sp\n"
    "str x1, [x0, #248]\n"
    "mrs x1, nzcv\n"
    "str x1, [x0, #256]\n"
    "mrs x1, fpsr\n"
    "str x1, [x0, #264]\n"
    "mrs x1, fpcr\n"
    "str x1, [x0, #272]\n"
    "stp q0, q1, [x0, #288]\n"
    "stp q2, q3, [x0, #320]\n"
    "stp q4, q5, [x0, #352]\n"
    "stp q6, q7, [x0, #384]\n"
    "stp q8, q9, [x0, #416]\n"
    "stp q10, q11, [x0, #448]\n"
    "stp q12, q13, [x0, #480]\n"
    "stp q14, q15, [x0, #512]\n"
    "stp q16, q17, [x0, #544]\n"
    "stp q18, q19, [x0, #576]\n"
    "stp q20, q21, [x0, #608]\n"
    "stp q22, q23, [x0, #640]\n"
    "stp q24, q25, [x0, #672]\n"
    "stp q26, q27, [x0, #704]\n"
    "stp q28, q29, [x0, #736]\n"
    "stp q30, q31, [x0, #768]\n"
    "msr fpcr, xzr\n"
    "msr fpsr, xzr\n"
    "ldr x9, pool_host\n"
    "ldp x19, x20, [x9, #0]\n"
    "ldp x21, x22, [x9, #16]\n"
    "ldp x23, x24, [x9, #32]\n"
    "ldp x25, x26, [x9, #48]\n"
    "ldp x27, x28, [x9, #64]\n"
    "ldp x29, x30, [x9, #80]\n"
    "ldr x10, [x9, #96]\n"
    "mov sp, x10\n"
    "ret\n"
    ".globl tmpl_end\n"
    "tmpl_end:\n"
    // fuzz_enter(code): save the callee-saved state, jump to the prologue.
    ".globl fuzz_enter\n"
    "fuzz_enter:\n"
    "adrp x9, g_host\n"
    "add x9, x9, :lo12:g_host\n"
    "stp x19, x20, [x9, #0]\n"
    "stp x21, x22, [x9, #16]\n"
    "stp x23, x24, [x9, #32]\n"
    "stp x25, x26, [x9, #48]\n"
    "stp x27, x28, [x9, #64]\n"
    "stp x29, x30, [x9, #80]\n"
    "mov x10, sp\n"
    "str x10, [x9, #96]\n"
    "br x0\n"
    // Signal return trampoline.
    "restore_rt:\n"
    "mov x8, #139\n"
    "svc #0\n");

extern const u8 restore_rt[];

// ---- Signals ----

struct KSigaction {
  void (*handler)(int, void*, void*);
  u64 flags;
  const void* restorer;
  u64 mask;
};

#define SA_SIGINFO 4UL
#define SA_ONSTACK 0x08000000UL
#define SA_RESTORER 0x04000000UL
#define SA_NODEFER 0x40000000UL

struct SigInfo {
  int signo, errno_, code, pad;
  u64 addr;
};

// struct ucontext / sigcontext for arm64 (asm/ucontext.h, asm/sigcontext.h).
struct MContext {
  u64 fault_address;
  u64 regs[31];
  u64 sp;
  u64 pc;
  u64 pstate;
  u8 reserved[4096] __attribute__((aligned(16)));
};

struct UContext {
  u64 flags;
  u64 link;
  u64 ss_sp;
  int ss_flags, ss_pad;
  u64 ss_size;
  u64 sigmask;
  u8 sigmask_pad[120];
  struct MContext mc __attribute__((aligned(16)));
};

struct FpsimdContext {
  u32 magic, size;
  u32 fpsr, fpcr;
  u64 v[64];
};

static void handler(int signo, void* info_, void* uc_) {
  struct SigInfo* info = info_;
  struct UContext* uc = uc_;
  struct MContext* mc = &uc->mc;
  for (int i = 0; i < 31; i++) {
    g_out.x[i] = mc->regs[i];
  }
  g_out.sp = mc->sp;
  g_out.nzcv = mc->pstate & 0xf0000000;
  struct FpsimdContext* fp = (struct FpsimdContext*)mc->reserved;
  if (fp->magic != 0x46508001) {
    die("no fpsimd_context in the signal frame");
  }
  g_out.fpsr = fp->fpsr;
  g_out.fpcr = fp->fpcr;
  for (int i = 0; i < 64; i++) {
    g_out.v[i] = fp->v[i];
  }
  g_sig.signo = signo;
  g_sig.code = info->code;
  g_sig.addr = signo == 11 || signo == 7 ? info->addr : 0;  // SIGSEGV, SIGBUS
  // Beyond the host's address space qemu reports si_addr = 0 for addresses
  // beyond its guest space, the kernel (and we) the untagged address.
  if (g_sig.addr >= (1UL << 47)) {
    g_sig.addr = 0;
  }
  g_sig.pc = mc->pc - CODE_ADDR;
  // Resume as if fuzz_enter returned.
  for (int i = 0; i < 12; i++) {
    mc->regs[19 + i] = g_host.x19_30[i];
  }
  mc->sp = g_host.sp;
  mc->pc = g_host.x19_30[11];
  fp->fpcr = 0;
  fp->fpsr = 0;
}

// The alternate signal stack is mapped far from everything else: a block can
// leave SP pointing anywhere, and if that is inside the alternate stack the
// kernel (and qemu) push the frame below it, over whatever lies there. Our
// runner doesn't write a frame to guest memory at all.
#define ALTSTACK_ADDR 0x5c0000000000UL
#define ALTSTACK_SIZE (1UL << 16)

static void install_handlers(void) {
  struct {
    u64 sp;
    int flags, pad;
    u64 size;
  } ss = {ALTSTACK_ADDR, 0, 0, ALTSTACK_SIZE};
  if (sys6(NR_sigaltstack, (long)&ss, 0, 0, 0, 0, 0) != 0) {
    die("sigaltstack");
  }
  static const int kSignals[] = {4, 5, 7, 8, 11};  // ILL, TRAP, BUS, FPE, SEGV
  for (unsigned i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); i++) {
    struct KSigaction sa = {handler, SA_SIGINFO | SA_ONSTACK | SA_RESTORER | SA_NODEFER,
                            restore_rt, 0};
    if (sys6(NR_rt_sigaction, kSignals[i], (long)&sa, 0, 8, 0, 0) != 0) {
      die("rt_sigaction");
    }
  }
}

// ---- Memory ----

#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_FIXED_NOREPLACE 0x100000

static void map_fixed(u64 addr, u64 size, int prot) {
  long r = sys6(NR_mmap, addr, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if ((u64)r != addr) {
    die("mmap at a fixed address");
  }
}

static void sync_code(u64 start, u64 end) {
  for (u64 a = start & ~63UL; a < end; a += 64) {
    __asm__ volatile("dc cvau, %0" : : "r"(a) : "memory");
  }
  __asm__ volatile("dsb ish" : : : "memory");
  for (u64 a = start & ~63UL; a < end; a += 64) {
    __asm__ volatile("ic ivau, %0" : : "r"(a) : "memory");
  }
  __asm__ volatile("dsb ish\nisb" : : : "memory");
}

// ---- Random state ----

// Our runner shares its address space with the guest, and upstream maps its
// host code pool with MAP_32BIT, i.e. somewhere in [1 GiB, 2 GiB) chosen by
// ASLR. A load or store there would hit the runtime instead of faulting as
// under qemu, differently from run to run. So for load/store classes no
// register holds a value near that range at the start of a block (values
// loaded there, e.g. 32-bit floats, would otherwise come back as bases).
static void avoid_runtime_range(void) {
  for (int i = 0; i < 31; i++) {
    if (g_in.x[i] >= 0x3ff00000 && g_in.x[i] < 0x80100000) {
      g_in.x[i] &= 0xfffff;
    }
  }
}

static const u64 kXSpecials[] = {
    0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
    0x100000000, 0x7fffffffffffffff, 0x8000000000000000, 0xffffffffffffffff, 63, 64, 32, 31,
};

static const u64 kFpSpecials64[] = {
    0x0000000000000000, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000,
    0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000, 0x7ff4000000000001,
    0xfff8000000000123, 0x0000000000000001, 0x000fffffffffffff, 0x0010000000000000,
    0x7fefffffffffffff, 0x3fe0000000000000, 0x4330000000000000, 0x43e0000000000000,
    0xc3e0000000000000, 0x41dfffffffc00000, 0x3fefffffffffffff, 0x4000000000000000,
};

static const u32 kFpSpecials32[] = {
    0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000,
    0x7fa00001, 0xffc00123, 0x00000001, 0x007fffff, 0x00800000, 0x7f7fffff, 0x3f000000,
    0x4b000000, 0x5f000000, 0xdf000000, 0x4f000000, 0x3f7fffff, 0x477fe000, 0x33800000,
    0x38800000,
};

static const u32 kHalfSpecials[] = {0x0000, 0x8000, 0x3c00, 0x7c00, 0xfc00, 0x7e00, 0x7d01,
                                    0x0001, 0x03ff, 0x0400, 0x7bff, 0x3800};

static u64 random_x(int memory) {
  u64 r = rnd();
  switch (rnd_below(memory ? 8 : 4)) {
    case 0:
      return kXSpecials[rnd_below(sizeof(kXSpecials) / sizeof(kXSpecials[0]))];
    case 1:
      return (r & 0xff) - 0x80;  // small, either sign
    case 2:
    case 3:
      return r;
    case 4:  // small offsets and indexes
      return r & 0xff;
    case 5:  // tagged pointer into the scratch page (TBI)
      return (WINDOW + ((r >> 8) & 0xfff)) | (r << 56);
    default:  // into the scratch page, sometimes aligned
      return WINDOW + ((r >> 8) & 0xfff & ~((1UL << (r & 3) * 2) - 1));
  }
}

static u64 random_lane64(void) {
  u64 r = rnd();
  switch (rnd_below(6)) {
    case 0:
    case 1:
      return kFpSpecials64[rnd_below(sizeof(kFpSpecials64) / sizeof(kFpSpecials64[0]))] ^
             ((r & 1) << 63);
    case 2: {  // two singles
      u64 lo = kFpSpecials32[r % (sizeof(kFpSpecials32) / 4)];
      u64 hi = kFpSpecials32[(r >> 8) % (sizeof(kFpSpecials32) / 4)];
      return lo | (hi << 32);
    }
    case 3: {  // four halves
      u64 v = 0;
      for (int i = 0; i < 4; i++) {
        v |= (u64)kHalfSpecials[(r >> (8 * i)) % (sizeof(kHalfSpecials) / 4)] << (16 * i);
      }
      return v;
    }
    case 4:  // a number near 1 (exact or close results)
      return (0x3fe0000000000000 + (r & 0x003fffffffffffff)) ^ (r & 0x8000000000000000);
    default:
      return r;
  }
}

static const u64 kFpcrValues[] = {0x00000000, 0x00400000, 0x00800000, 0x00c00000,
                                  0x01000000, 0x02000000, 0x04000000, 0x07c00000};

static void random_state_partial(int memory) {
  for (int i = 0; i < 4; i++) {
    g_in.x[rnd_below(31)] = random_x(memory);
    u64 v = rnd_below(32);
    g_in.v[2 * v] = random_lane64();
    g_in.v[2 * v + 1] = random_lane64();
  }
  g_in.sp = WINDOW + 0x800 + (rnd_below(64) << 4) - 0x200;
  g_in.nzcv = rnd() & 0xf0000000;
  g_in.fpcr = rnd_below(2) ? 0 : kFpcrValues[rnd_below(sizeof(kFpcrValues) / sizeof(kFpcrValues[0]))];
  g_in.fpsr = rnd_below(2) ? 0x10 : 0;  // IXC: enables the host-FP fast paths
}

static void random_state(int memory) {
  for (int i = 0; i < 31; i++) {
    g_in.x[i] = random_x(memory);
  }
  g_in.sp = WINDOW + 0x800 + (rnd_below(64) << 4) - 0x200;
  g_in.nzcv = rnd() & 0xf0000000;
  g_in.fpcr = rnd_below(2) ? 0 : kFpcrValues[rnd_below(sizeof(kFpcrValues) / sizeof(kFpcrValues[0]))];
  g_in.fpsr = rnd_below(2) ? 0x10 : 0;  // IXC: enables the host-FP fast paths
  for (int i = 0; i < 64; i++) {
    g_in.v[i] = random_lane64();
  }
}

// ---- Hashing ----

static u64 g_hash;

static void hash_u64(u64 v) {
  g_hash = (g_hash ^ v) * 0x100000001b3;
  g_hash ^= g_hash >> 29;
}

static int g_verbose;

static u64 iteration_hash(int memory) {
  u64 saved = g_hash;
  g_hash = 0xcbf29ce484222325;
  // A load that takes a data abort leaves its destination registers UNKNOWN
  // (qemu writes those loaded before the fault, we write none), and a store
  // that takes one leaves its memory UNKNOWN (qemu sometimes writes the
  // first part, we probe first and write nothing). So with one instruction
  // per block (memory classes) a data abort hashes the input registers and
  // not the scratch page; the PC and the signal are still compared.
  int data_abort = memory && (g_sig.signo == 11 || g_sig.signo == 7);
  if (data_abort) {
    for (int i = 0; i < 31; i++) {
      g_out.x[i] = g_in.x[i];
    }
    for (int i = 0; i < 64; i++) {
      g_out.v[i] = g_in.v[i];
    }
  }
  for (int i = 0; i < 31; i++) {
    hash_u64(g_out.x[i]);
  }
  hash_u64(g_out.sp);
  hash_u64(g_out.nzcv);
  hash_u64(g_out.fpsr);
  hash_u64(g_out.fpcr);
  for (int i = 0; i < 64; i++) {
    hash_u64(g_out.v[i]);
  }
  hash_u64(g_sig.signo);
  hash_u64(g_sig.code);
  hash_u64(g_sig.addr);
  hash_u64(g_sig.pc);
  // Scratch page (only loads/stores can change it): changed words and their
  // offsets, then restore it.
  if (memory) {
    u64* window = (u64*)WINDOW;
    u64* shadow = (u64*)g_shadow;
    for (u64 i = 0; i < PAGE / 8; i++) {
      if (window[i] != shadow[i]) {
        if (!data_abort) {
          hash_u64(i);
          hash_u64(window[i]);
        }
        if (g_verbose) {
          put_str(" mem[+");
          put_hex(i * 8, 3);
          put_str("]=");
          put_hex(window[i], 16);
          put_str(" (was ");
          put_hex(shadow[i], 16);
          put_str(")\n");
        }
        window[i] = shadow[i];
      }
    }
  }
  u64 h = g_hash;
  g_hash = saved;
  return h;
}

static void dump_state(const struct State* s) {
  for (int i = 0; i < 31; i++) {
    put_str(" x");
    put_dec(i);
    put_char('=');
    put_hex(s->x[i], 16);
    if (i % 4 == 3) {
      put_char('\n');
    }
  }
  put_str(" sp=");
  put_hex(s->sp, 16);
  put_str(" nzcv=");
  put_hex(s->nzcv >> 28, 1);
  put_str(" fpsr=");
  put_hex(s->fpsr, 8);
  put_str(" fpcr=");
  put_hex(s->fpcr, 8);
  put_char('\n');
  for (int i = 0; i < 32; i++) {
    put_str(" v");
    put_dec(i);
    put_char('=');
    put_hex(s->v[2 * i + 1], 16);
    put_hex(s->v[2 * i], 16);
    if (i % 3 == 2) {
      put_char('\n');
    }
  }
  put_char('\n');
}

// ---- Main ----

__attribute__((noreturn, used)) void c_start(long* sp) {
  long argc = sp[0];
  char** argv = (char**)(sp + 1);
  if (argc < 4) {
    put_str("usage: arm64_fuzz <class> <seed> <iterations> [block_len] [v|h <first> <count>]\nclasses:");
    for (u64 c = 0; c < N_CLASSES; c++) {
      put_char(' ');
      put_str(kClasses[c].name);
    }
    put_char('\n');
    flush();
    sys6(NR_exit_group, 1, 0, 0, 0, 0, 0);
  }
  u64 cls = N_CLASSES;
  for (u64 c = 0; c < N_CLASSES; c++) {
    if (str_eq(argv[1], kClasses[c].name)) {
      cls = c;
    }
  }
  if (cls == N_CLASSES) {
    die("unknown class");
  }
  u64 seed = parse_u64(argv[2]);
  u64 iterations = parse_u64(argv[3]);
  u64 block = argc > 4 ? parse_u64(argv[4]) : 4;
  u64 verbose_first = ~0UL, verbose_count = 0;
  int hashes_only = 0;
  if (argc > 7 && (str_eq(argv[5], "v") || str_eq(argv[5], "h"))) {
    hashes_only = str_eq(argv[5], "h");
    verbose_first = parse_u64(argv[6]);
    verbose_count = parse_u64(argv[7]);
  }
  if (block < 1 || block > MAX_BLOCK) {
    die("block_len must be 1..16");
  }

  map_fixed(CODE_ADDR, 2 * PAGE, PROT_READ | PROT_WRITE | PROT_EXEC);
  map_fixed(SCRATCH_ADDR, PAGE, 0);
  map_fixed(WINDOW, PAGE, PROT_READ | PROT_WRITE);
  map_fixed(WINDOW + PAGE, PAGE, 0);
  u8* code = (u8*)CODE_ADDR;
  for (u64 i = 0; i < (u64)(tmpl_end - tmpl_start); i++) {
    code[i] = tmpl_start[i];
  }
  sync_code(CODE_ADDR, CODE_ADDR + (tmpl_end - tmpl_start));
  const u64 epilogue = CODE_ADDR + (tmpl_epilogue - tmpl_start);
  map_fixed(ALTSTACK_ADDR, ALTSTACK_SIZE, PROT_READ | PROT_WRITE);
  install_handlers();

  // Scratch page contents: fixed pattern, restored after each iteration.
  g_rng = 0x5eed;
  for (u64 i = 0; i < PAGE / 8; i++) {
    u64 v = random_lane64();
    ((u64*)g_shadow)[i] = v;
    ((u64*)WINDOW)[i] = v;
  }

  g_rng = seed;
  u64 chunk_hash = 0xcbf29ce484222325;
  u64 total_hash = 0xcbf29ce484222325;
  u64 signals = 0;
  const u64 kChunk = 10000;
  const int memory = kClasses[cls].memory;
  u64 executed = 0;
  random_state(memory);
  for (u64 it = 0; it < iterations; it++) {
    u32 insns[MAX_BLOCK];
    u64 slot = CODE_ADDR + PAGE + (it % N_SLOTS) * SLOT_BYTES;
    u32* p = (u32*)slot;
    *p++ = 0xf94077dd;  // ldr x29, [x30, #232]
    *p++ = 0xf9407bde;  // ldr x30, [x30, #240]
    for (u64 k = 0; k < block; k++) {
      insns[k] = normalize(((u32)rnd() & ~kClasses[cls].mask) | kClasses[cls].value);
      *p++ = insns[k];
    }
    *p = 0x14000000 | (u32)(((epilogue - (u64)p) / 4) & 0x3ffffff);  // b epilogue
    sync_code(slot, (u64)(p + 1));

    if (it % 64 == 0) {
      random_state(memory);
    } else {
      copy_state(&g_in, &g_out);
      random_state_partial(memory);
    }
    if (memory) {
      avoid_runtime_range();
    }
    g_in.slot = slot;
    g_sig.signo = g_sig.code = g_sig.addr = 0;
    g_sig.pc = 4 * block;
    fuzz_enter(CODE_ADDR + sizeof(u64) * 4);
    if (g_sig.signo) {
      g_sig.pc -= slot + SLOT_HEADER - CODE_ADDR;
      signals++;
      executed += g_sig.pc / 4 + 1;
    } else {
      executed += block;
    }

    int selected = it >= verbose_first && it - verbose_first < verbose_count;
    int verbose = selected && !hashes_only;
    if (verbose) {
      put_str("== iteration ");
      put_dec(it);
      put_str(":");
      for (u64 k = 0; k < block; k++) {
        put_char(' ');
        put_hex(insns[k], 8);
      }
      put_str("\n in:\n");
      dump_state(&g_in);
    }
    g_verbose = verbose;
    u64 h = iteration_hash(memory);
    if (selected && hashes_only) {
      put_dec(it);
      put_char(' ');
      put_hex(h, 16);
      put_char('\n');
    }
    if (verbose) {
      put_str(" out: signal=");
      put_dec(g_sig.signo);
      put_str(" code=");
      put_dec(g_sig.code);
      put_str(" addr=");
      put_hex(g_sig.addr, 16);
      put_str(" pc=+");
      put_dec(g_sig.pc);
      put_str(" hash=");
      put_hex(h, 16);
      put_char('\n');
      dump_state(&g_out);
    }
    chunk_hash = (chunk_hash ^ h) * 0x100000001b3;
    if ((it + 1) % kChunk == 0 || it + 1 == iterations) {
      if (verbose_count == 0) {
        put_str("chunk ");
        put_dec(it / kChunk);
        put_char(' ');
        put_hex(chunk_hash, 16);
        put_char('\n');
      }
      total_hash = (total_hash ^ chunk_hash) * 0x100000001b3;
      chunk_hash = 0xcbf29ce484222325;
    }
  }
  put_str(kClasses[cls].name);
  put_str(" seed=");
  put_dec(seed);
  put_str(" iterations=");
  put_dec(iterations);
  put_str(" block=");
  put_dec(block);
  put_str(" executed=");
  put_dec(executed);
  put_str(" faulting_blocks=");
  put_dec(signals);
  put_str(" hash=");
  put_hex(total_hash, 16);
  put_char('\n');
  flush();
  sys6(NR_exit_group, 0, 0, 0, 0, 0, 0);
  __builtin_unreachable();
}

__asm__(".globl _start\n_start:\n  mov x0, sp\n  b c_start\n");
