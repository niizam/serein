// Concurrent atomics with explicit A64 sequences: exclusives of each size
// (LDXR/STXR, LDAXR/STLXR), CAS, LSE read-modify-writes and an LDAXR/STLR
// spinlock, from 8 threads. Every total is exact if the operations are
// atomic and the store-exclusives fail when they must.

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

enum { kThreads = 8, kIterations = 100000 };

static uint64_t llsc64;
static uint32_t llsc32;
static uint16_t llsc16;
static uint8_t llsc8;  // wraps: compared modulo 256
static uint64_t cas64;
static uint64_t lse_add;
static uint32_t lse_set_bits;
static int64_t lse_smax;
static uint64_t lock_word;
static uint64_t locked_plain;  // only under lock_word
static int go;

static void Llsc64Add(uint64_t* p) {
  uint64_t tmp;
  uint32_t status;
  __asm__ volatile(
      "1: ldaxr %0, [%2]\n"
      "   add %0, %0, #1\n"
      "   stlxr %w1, %0, [%2]\n"
      "   cbnz %w1, 1b\n"
      : "=&r"(tmp), "=&r"(status)
      : "r"(p)
      : "memory");
}

static void Llsc32Add(uint32_t* p) {
  uint32_t tmp, status;
  __asm__ volatile(
      "1: ldxr %w0, [%2]\n"
      "   add %w0, %w0, #1\n"
      "   stxr %w1, %w0, [%2]\n"
      "   cbnz %w1, 1b\n"
      : "=&r"(tmp), "=&r"(status)
      : "r"(p)
      : "memory");
}

static void Llsc16Add(uint16_t* p) {
  uint32_t tmp, status;
  __asm__ volatile(
      "1: ldaxrh %w0, [%2]\n"
      "   add %w0, %w0, #1\n"
      "   stxrh %w1, %w0, [%2]\n"
      "   cbnz %w1, 1b\n"
      : "=&r"(tmp), "=&r"(status)
      : "r"(p)
      : "memory");
}

static void Llsc8Add(uint8_t* p) {
  uint32_t tmp, status;
  __asm__ volatile(
      "1: ldxrb %w0, [%2]\n"
      "   add %w0, %w0, #1\n"
      "   stlxrb %w1, %w0, [%2]\n"
      "   cbnz %w1, 1b\n"
      : "=&r"(tmp), "=&r"(status)
      : "r"(p)
      : "memory");
}

static void Cas64Add(uint64_t* p) {
  uint64_t old = *(volatile uint64_t*)p;
  for (;;) {
    uint64_t expected = old;
    __asm__ volatile(
        ".arch armv8.1-a\n"
        "casal %0, %2, [%1]\n"
        : "+r"(old)
        : "r"(p), "r"(expected + 1)
        : "memory");
    if (old == expected) {
      return;
    }
  }
}

static void LseOps(int id, int i) {
  uint64_t one = 1;
  uint32_t bit = 1u << ((id * 4 + i) % 32);
  int64_t value = (int64_t)id * kIterations + i - 50000;
  uint64_t old64;
  uint32_t old32;
  __asm__ volatile(
      ".arch armv8.1-a\n"
      "ldaddal %3, %0, [%4]\n"
      "ldset %w5, %w1, [%6]\n"
      "stsmax %7, [%8]\n"
      : "=&r"(old64), "=&r"(old32), "+m"(lse_add)
      : "r"(one), "r"(&lse_add), "r"(bit), "r"(&lse_set_bits), "r"(value), "r"(&lse_smax)
      : "memory");
}

static void Lock(void) {
  uint64_t tmp;
  uint32_t status;
  __asm__ volatile(
      "1: ldaxr %0, [%2]\n"
      "   cbnz %0, 1b\n"
      "   mov %0, #1\n"
      "   stxr %w1, %0, [%2]\n"
      "   cbnz %w1, 1b\n"
      : "=&r"(tmp), "=&r"(status)
      : "r"(&lock_word)
      : "memory");
}

static void Unlock(void) {
  __asm__ volatile("stlr xzr, [%0]\n" : : "r"(&lock_word) : "memory");
}

static void* Worker(void* arg) {
  int id = (int)(intptr_t)arg;
  while (!__atomic_load_n(&go, __ATOMIC_ACQUIRE)) {
  }
  for (int i = 0; i < kIterations; i++) {
    Llsc64Add(&llsc64);
    Llsc32Add(&llsc32);
    Llsc16Add(&llsc16);
    Llsc8Add(&llsc8);
    Cas64Add(&cas64);
    LseOps(id, i);
    Lock();
    locked_plain++;
    Unlock();
  }
  return NULL;
}

int main(void) {
  pthread_t threads[kThreads];
  lse_smax = INT64_MIN;
  for (int i = 0; i < kThreads; i++) {
    pthread_create(&threads[i], NULL, Worker, (void*)(intptr_t)i);
  }
  __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
  for (int i = 0; i < kThreads; i++) {
    pthread_join(threads[i], NULL);
  }
  printf("llsc64=%llu llsc32=%u llsc16=%u llsc8=%u cas64=%llu\n",
         (unsigned long long)llsc64, llsc32, llsc16, llsc8, (unsigned long long)cas64);
  printf("lse_add=%llu lse_set_bits=%08x lse_smax=%lld locked=%llu\n",
         (unsigned long long)lse_add, lse_set_bits, (long long)lse_smax,
         (unsigned long long)locked_plain);
  return 0;
}
