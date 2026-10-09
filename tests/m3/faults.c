// M3 test: synchronous faults. For each fault the handler checks what the
// kernel reports (signal, si_code, si_addr, ucontext pc) and either skips the
// faulting instruction or fixes its cause and lets it re-execute. Also:
// destination and base registers untouched by a faulting load, stack
// overflow handled on an alternate stack, and an unhandled fault ending a
// child process. Output is deterministic.

#define _GNU_SOURCE
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static volatile int got_sig, got_code;
static volatile uintptr_t got_addr, got_pc;
static volatile int fix_mode;  // 0: skip the insn, 1: mprotect RW, 2: jump to resume_pc, 3: return to LR
static void* volatile fix_page;
static volatile uintptr_t resume_pc;
static long page_size;

static void Handler(int sig, siginfo_t* info, void* p) {
  ucontext_t* uc = (ucontext_t*)p;
  got_sig = sig;
  got_code = info->si_code;
  got_addr = (uintptr_t)info->si_addr;
  got_pc = uc->uc_mcontext.pc;
  if (fix_mode == 0) {
    uc->uc_mcontext.pc += 4;
  } else if (fix_mode == 1) {
    mprotect(fix_page, page_size, PROT_READ | PROT_WRITE);
  } else if (fix_mode == 2) {
    uc->uc_mcontext.pc = resume_pc;
  } else {
    uc->uc_mcontext.pc = uc->uc_mcontext.regs[30];
  }
}

static void Install(int sig) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = Handler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(sig, &sa, NULL);
}

static void Reset(void) {
  got_sig = got_code = 0;
  got_addr = got_pc = 0;
  fix_mode = 0;
}

extern char load_insn[], postidx_insn[], udf_insn[], brk_insn[], ldxr_insn[], ldadd_insn[];

static void TestLoadFault(void* bad) {
  Reset();
  uint64_t dst = 0x5555;
  asm volatile(
      "mov x1, %[dst]\n"
      ".globl load_insn\n"
      "load_insn: ldr x1, [%[addr]]\n"
      "mov %[dst], x1\n"
      : [dst] "+r"(dst)
      : [addr] "r"(bad)
      : "x1", "memory");
  printf("load: sig=%d maperr=%d addr_ok=%d pc_ok=%d dst_kept=%d\n", got_sig,
         got_code == SEGV_MAPERR, got_addr == (uintptr_t)bad, got_pc == (uintptr_t)load_insn,
         dst == 0x5555);

  Reset();
  uint64_t base = (uint64_t)bad;
  asm volatile(
      ".globl postidx_insn\n"
      "postidx_insn: ldr x1, [%[base]], #16\n"
      : [base] "+r"(base)
      :
      : "x1", "memory");
  printf("postidx: sig=%d pc_ok=%d base_kept=%d\n", got_sig, got_pc == (uintptr_t)postidx_insn,
         base == (uint64_t)bad);
}

static void TestLoad(void) {
  // The null page is never mapped (vm.mmap_min_addr). A page unmapped by the
  // test could be reused by the emulator's own allocations.
  TestLoadFault((char*)16);
}

// Addresses at or above 2^47 (after Top Byte Ignore): on an x86-64 host
// these are non-canonical, so the fault has to be reported as Linux on Arm
// does: SEGV_MAPERR with the address, tag bits cleared.
static void TestNonCanonical(void) {
  static const uint64_t kAddrs[] = {1ull << 50, (0xb4ull << 56) | (1ull << 50) | 0x40,
                                    (1ull << 55) | 8};
  for (unsigned i = 0; i < sizeof(kAddrs) / sizeof(kAddrs[0]); i++) {
    uint64_t bad = kAddrs[i], untagged = bad & ((1ull << 56) - 1);
    Reset();
    uint64_t dst = 0x5555;
    asm volatile("mov x1, %[dst]\n ldr x1, [%[addr]]\n mov %[dst], x1\n"
                 : [dst] "+r"(dst) : [addr] "r"(bad) : "x1", "memory");
    int load_ok = got_sig == SIGSEGV && got_code == SEGV_MAPERR && got_addr == untagged &&
                  dst == 0x5555;
    Reset();
    asm volatile("str %[v], [%[addr], #8]\n" :: [v] "r"(dst), [addr] "r"(bad) : "memory");
    int store_ok = got_sig == SIGSEGV && got_code == SEGV_MAPERR && got_addr == untagged + 8;
    Reset();
    asm volatile("movi v2.16b, #7\n ldr q2, [%[addr]]\n" :: [addr] "r"(bad) : "v2", "memory");
    int simd_ok = got_sig == SIGSEGV && got_code == SEGV_MAPERR && got_addr == untagged;
    printf("noncanonical %u: load=%d store=%d simd=%d\n", i, load_ok, store_ok, simd_ok);
  }
}

static void TestStoreRestart(void) {
  Reset();
  char* page = mmap(NULL, page_size, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  fix_page = page;
  fix_mode = 1;
  volatile uint64_t* p = (volatile uint64_t*)(page + 24);
  *p = 0x1122334455667788ULL;  // faults, handler makes the page writable, store re-executes
  printf("store: sig=%d accerr=%d addr_ok=%d value_ok=%d\n", got_sig, got_code == SEGV_ACCERR,
         got_addr == (uintptr_t)p, *p == 0x1122334455667788ULL);

  // Same with a SIMD store pair (32 bytes).
  Reset();
  mprotect(page, page_size, PROT_READ);
  fix_mode = 1;
  asm volatile(
      "movi v0.16b, #0x11\n"
      "movi v1.16b, #0x22\n"
      "stp q0, q1, [%[addr]]\n"
      :
      : [addr] "r"(page + 64)
      : "v0", "v1", "memory");
  printf("stp_q: sig=%d accerr=%d bytes=%02x%02x\n", got_sig, got_code == SEGV_ACCERR,
         (unsigned char)page[64], (unsigned char)page[64 + 16]);
  munmap(page, page_size);
}

static void TestIllegal(void) {
  Reset();
  asm volatile(
      ".globl udf_insn\n"
      "udf_insn: udf #0\n" ::: "memory");
  printf("udf: sig=%d illopc=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == ILL_ILLOPC,
         got_addr == (uintptr_t)udf_insn, got_pc == (uintptr_t)udf_insn);

  Reset();
  asm volatile(
      ".globl brk_insn\n"
      "brk_insn: brk #0x123\n" ::: "memory");
  printf("brk: sig=%d brkpt=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == TRAP_BRKPT,
         got_addr == (uintptr_t)brk_insn, got_pc == (uintptr_t)brk_insn);
}

static void TestAlignment(void) {
  static uint64_t buf[4] __attribute__((aligned(16)));
  char* misaligned = (char*)buf + 12;  // an 8-byte access here crosses 16 bytes

  Reset();
  asm volatile(
      ".globl ldxr_insn\n"
      "ldxr_insn: ldxr x1, [%[addr]]\n"
      "clrex\n"
      :
      : [addr] "r"(misaligned)
      : "x1", "memory");
  printf("ldxr: sig=%d adraln=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == BUS_ADRALN,
         got_addr == (uintptr_t)misaligned, got_pc == (uintptr_t)ldxr_insn);

  Reset();
  asm volatile(
      ".arch_extension lse\n"
      "mov x2, #1\n"
      ".globl ldadd_insn\n"
      "ldadd_insn: ldadd x2, x1, [%[addr]]\n"
      :
      : [addr] "r"(misaligned)
      : "x1", "x2", "memory");
  printf("ldadd: sig=%d adraln=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == BUS_ADRALN,
         got_addr == (uintptr_t)misaligned, got_pc == (uintptr_t)ldadd_insn);
}

extern char pc_resume[];

static void TestPc(void) {
  // Branch to a misaligned address.
  Reset();
  fix_mode = 2;
  resume_pc = (uintptr_t)pc_resume;
  uintptr_t target = (uintptr_t)pc_resume + 2;
  asm volatile(
      "br %[target]\n"
      ".globl pc_resume\n"
      "pc_resume:\n"
      :
      : [target] "r"(target)
      : "memory");
  printf("misaligned_pc: sig=%d adraln=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == BUS_ADRALN,
         got_addr == target, got_pc == target);

  // Branch to a readable but non-executable page.
  Reset();
  fix_mode = 3;
  uint32_t* page = mmap(NULL, page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  page[0] = 0xd65f03c0;  // ret
  asm volatile("blr %[target]\n" : : [target] "r"(page) : "x30", "memory");
  printf("noexec: sig=%d accerr=%d addr_ok=%d pc_ok=%d\n", got_sig, got_code == SEGV_ACCERR,
         got_addr == (uintptr_t)page, got_pc == (uintptr_t)page);
  munmap(page, page_size);
}

static sigjmp_buf overflow_jmp;
static char altstack[64 * 1024];
static volatile int overflow_sig, overflow_on_alt;

static void OverflowHandler(int sig) {
  char local;
  overflow_sig = sig;
  overflow_on_alt = &local >= altstack && &local < altstack + sizeof(altstack);
  siglongjmp(overflow_jmp, 1);
}

static int Recurse(volatile char* prev, int depth) {
  volatile char frame[256];
  if (depth < 0) return 0;  // never: keeps the compiler from flagging the recursion
  frame[0] = (char)depth;
  frame[255] = prev ? prev[0] : 0;
  return Recurse(frame, depth + 1) + frame[0];
}

static void* OverflowThread(void* arg) {
  (void)arg;
  stack_t ss = {.ss_sp = altstack, .ss_size = sizeof(altstack)};
  sigaltstack(&ss, NULL);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = OverflowHandler;
  sa.sa_flags = SA_ONSTACK;
  sigaction(SIGSEGV, &sa, NULL);
  if (sigsetjmp(overflow_jmp, 1) == 0) {
    Recurse(NULL, 0);
  }
  return NULL;
}

static void TestStackOverflow(void) {
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 128 * 1024);
  pthread_t t;
  pthread_create(&t, &attr, OverflowThread, NULL);
  pthread_join(t, NULL);
  printf("overflow: sig=%d on_altstack=%d\n", (int)overflow_sig, (int)overflow_on_alt);
  Install(SIGSEGV);
}

static void TestUnhandled(void) {
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    signal(SIGSEGV, SIG_DFL);
    volatile int* volatile null_page = (int*)16;
    *null_page = 1;
    _exit(0);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  printf("unhandled: signaled=%d sig=%d\n", WIFSIGNALED(status), WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

static const struct {
  const char* name;
  void (*fn)(void);
} kSections[] = {
    {"load", TestLoad},           {"store", TestStoreRestart}, {"illegal", TestIllegal},
    {"alignment", TestAlignment}, {"pc", TestPc},              {"overflow", TestStackOverflow},
    {"unhandled", TestUnhandled}, {"noncanonical", TestNonCanonical},
};

// Runs every section, or only those named on the command line.
int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  page_size = sysconf(_SC_PAGESIZE);
  Install(SIGSEGV);
  Install(SIGBUS);
  Install(SIGILL);
  Install(SIGTRAP);
  for (size_t i = 0; i < sizeof(kSections) / sizeof(kSections[0]); i++) {
    int selected = argc == 1;
    for (int a = 1; a < argc; a++) {
      selected |= strcmp(argv[a], kSections[i].name) == 0;
    }
    if (selected) kSections[i].fn();
  }
  return 42;
}
