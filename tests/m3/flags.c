// Lazy flags (docs/jit.md): a flag-setting instruction followed by a reader
// of the host flags skips storing NZCV when a scan of the guest code shows
// the flags dead afterwards. These sequences keep NZCV live past that reader
// on one path or another, so the stored flags must be right: fall-through
// and taken paths of B.cond reading them, CBZ splits, carry used by ADC
// after a CSEL, CCMP chains, a call making them dead, and a load that faults
// with NZCV live across it (the handler skips the load). Output must match
// qemu.

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>

static const uint64_t kVals[] = {0, 1, 2, 0x7fffffffffffffffull, 0x8000000000000000ull,
                                 0xffffffffffffffffull, 0x80000000ull, 0x7fffffffull, 42};
#define N (sizeof(kVals) / sizeof(kVals[0]))

static uint64_t h = 1469598103934665603ull;
static void Mix(uint64_t v) {
  h ^= v;
  h *= 1099511628211ull;
}

// B.cond whose fall-through reads the flags again (CSEL), and whose target
// reads them too (CSINC).
static uint64_t FallAndTarget(uint64_t a, uint64_t b) {
  uint64_t r;
  asm volatile(
      "cmp %[a], %[b]\n"
      "b.eq 1f\n"
      "csel %[r], %[a], %[b], hi\n"
      "b 2f\n"
      "1: csinc %[r], %[a], %[b], lt\n"
      "2:\n"
      : [r] "=&r"(r)
      : [a] "r"(a), [b] "r"(b)
      : "cc");
  return r;
}

// Flags dead on the fall-through (overwritten), live at the target via a
// CBZ split where one side reads them.
static uint64_t CbzSplit(uint64_t a, uint64_t b) {
  uint64_t r = 0;
  asm volatile(
      "subs xzr, %[a], %[b]\n"
      "b.mi 1f\n"
      "cmp %[b], #3\n"
      "cset %[r], ne\n"
      "b 3f\n"
      "1: cbz %[b], 2f\n"
      "mov %[r], #7\n"
      "b 3f\n"
      "2: cset %[r], vs\n"
      "3:\n"
      : [r] "+&r"(r)
      : [a] "r"(a), [b] "r"(b)
      : "cc");
  return r;
}

// ADDS, then CSEL (reads), then ADC (reads C again).
static uint64_t CarryAfterCsel(uint64_t a, uint64_t b) {
  uint64_t r, s;
  asm volatile(
      "adds %[s], %[a], %[b]\n"
      "csel %[r], %[a], %[b], cs\n"
      "adc %[r], %[r], xzr\n"
      : [r] "=&r"(r), [s] "=&r"(s)
      : [a] "r"(a), [b] "r"(b)
      : "cc");
  return r ^ s;
}

// CMP, CCMP chain, B.cond, then CSET on the fall-through.
static uint64_t CcmpChain(uint64_t a, uint64_t b) {
  uint64_t r;
  asm volatile(
      "cmp %[a], #2\n"
      "ccmp %[b], #1, #4, ne\n"
      "b.gt 1f\n"
      "cset %[r], eq\n"
      "b 2f\n"
      "1: cset %[r], ge\n"
      "2:\n"
      : [r] "=&r"(r)
      : [a] "r"(a), [b] "r"(b)
      : "cc");
  return r;
}

static __attribute__((noinline)) uint64_t Callee(uint64_t x) {
  return x * 3;
}

// Flags dead because of a call (AAPCS64: NZCV not preserved).
static uint64_t DeadAtCall(uint64_t a, uint64_t b) {
  uint64_t r = a < b ? Callee(a) : Callee(b) + 1;
  return r;
}

static volatile uintptr_t g_skip_pc;
static void SkipHandler(int sig, siginfo_t* info, void* p) {
  (void)sig;
  (void)info;
  ucontext_t* uc = (ucontext_t*)p;
  uc->uc_mcontext.pc += 4;  // skip the faulting load
}

// NZCV live across a load that faults: the handler skips it and the flags
// are read after it.
static uint64_t LiveAcrossFault(uint64_t a, uint64_t b) {
  uint64_t r, junk = 0;
  asm volatile(
      "cmp %[a], %[b]\n"
      "b.eq 1f\n"
      "ldr %[j], [%[bad]]\n"
      "csel %[r], %[a], %[b], lo\n"
      "b 2f\n"
      "1: mov %[r], #5\n"
      "2:\n"
      : [r] "=&r"(r), [j] "+&r"(junk)
      : [a] "r"(a), [b] "r"(b), [bad] "r"(16)
      : "cc", "memory");
  return r;
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = SkipHandler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, NULL);
  static const struct {
    const char* name;
    uint64_t (*fn)(uint64_t, uint64_t);
  } kTests[] = {{"fall_and_target", FallAndTarget}, {"cbz_split", CbzSplit},
                {"carry_after_csel", CarryAfterCsel}, {"ccmp_chain", CcmpChain},
                {"dead_at_call", DeadAtCall}, {"live_across_fault", LiveAcrossFault}};
  for (unsigned t = 0; t < sizeof(kTests) / sizeof(kTests[0]); t++) {
    h = 1469598103934665603ull;
    for (int rep = 0; rep < 3; rep++) {  // translated after the first calls
      for (unsigned i = 0; i < N; i++) {
        for (unsigned j = 0; j < N; j++) {
          Mix(kTests[t].fn(kVals[i], kVals[j]));
        }
      }
    }
    printf("%s %016llx\n", kTests[t].name, (unsigned long long)h);
  }
  return 0;
}
