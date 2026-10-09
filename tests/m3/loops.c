// Loops translated as in-region loops (docs/jit.md): registers and SIMD
// accumulators kept across iterations, back-edges of every kind, and a loop
// that only ends when a signal handler sets a flag (the loop must notice
// pending signals). Output must match qemu.

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/time.h>
#include <arm_neon.h>

static volatile int g_stop;
static void OnAlarm(int sig) { (void)sig; g_stop = 1; }

__attribute__((noinline)) static uint64_t IntLoop(uint64_t n) {
  uint64_t a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, i = 0;
  // Nine live values: more than the register cache holds.
  do {
    a = a * 3 + b;
    b ^= c << 1;
    c += d >> 2;
    d = d * 5 + e;
    e -= f;
    f = (f << 7) | (f >> 57);
    g += h * i;
    h = h + a - c;
    i++;
  } while (i != n);
  return a ^ b ^ c ^ d ^ e ^ f ^ g ^ h;
}

__attribute__((noinline)) static uint32_t CondLoop(const uint32_t* v, int n) {
  uint32_t sum = 0, count = 0;
  int i = 0;
  while (i < n) {  // b.cond back-edge
    if (v[i] & 1) {
      sum += v[i];
    } else {
      count++;
    }
    i++;
  }
  return sum * 31 + count;
}

__attribute__((noinline)) static uint64_t BitLoop(uint64_t x) {
  uint64_t steps = 0;
  while ((x & 1) == 0 && x) {  // tbz-style back-edge
    x >>= 1;
    steps++;
  }
  return steps * 1000 + x;
}

__attribute__((noinline)) static float SimdLoop(const float* p, int n) {
  float32x4_t acc0 = vdupq_n_f32(0), acc1 = vdupq_n_f32(1);
  for (int i = 0; i + 4 <= n; i += 4) {
    float32x4_t x = vld1q_f32(p + i);
    acc0 = vfmaq_f32(acc0, x, x);
    acc1 = vmulq_f32(acc1, vaddq_f32(x, vdupq_n_f32(1.0f)));
    acc1 = vminq_f32(acc1, vdupq_n_f32(1e6f));
  }
  return vaddvq_f32(acc0) + vaddvq_f32(acc1);
}

__attribute__((noinline)) static uint64_t SpinUntilSignal(void) {
  uint64_t n = 0;
  while (!g_stop) {  // ends only through the signal handler's store
    n++;
  }
  return n > 0;
}

int main(void) {
  static uint32_t v[1000];
  static float p[1024];
  for (int i = 0; i < 1000; i++) v[i] = (uint32_t)(i * 2654435761u);
  for (int i = 0; i < 1024; i++) p[i] = (float)((i % 17) - 8) / 8.0f;
  printf("int=%016llx\n", (unsigned long long)IntLoop(100000));
  printf("cond=%u\n", CondLoop(v, 1000));
  printf("bit=%llu\n", (unsigned long long)BitLoop(0x1234000000000000ull));
  printf("simd=%.6f\n", SimdLoop(p, 1024));
  signal(SIGALRM, OnAlarm);
  struct itimerval t = {{0, 0}, {0, 50000}};
  setitimer(ITIMER_REAL, &t, NULL);
  printf("spin=%llu\n", (unsigned long long)SpinUntilSignal());
  return 0;
}
