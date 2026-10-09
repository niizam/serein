// CPU benchmark for comparing ARM64 translators (docs/roadmap.md, M6/M8):
// integer, memory and FP kernels typical of game/app hot loops. Prints a
// checksum (must match across translators) and per-kernel times.
//
//   aarch64-linux-gnu-gcc -O2 -static cpu_bench.c -o cpu_bench_arm64
//   gcc -O2 cpu_bench.c -o cpu_bench_x86      # native reference

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static double Now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// CRC-32 (table-driven): loads, shifts, xors.
static uint32_t Crc32(const uint8_t* p, size_t n) {
  static uint32_t table[256];
  if (!table[1]) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
  }
  uint32_t crc = ~0u;
  for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
  return ~crc;
}

// LZ77-style back-reference copies (the inner loop of inflate).
static uint32_t LzCopy(uint8_t* buf, size_t n) {
  uint32_t seed = 1;
  size_t pos = 64;
  while (pos < n) {
    seed = seed * 1103515245u + 12345u;
    size_t dist = 1 + (seed >> 16) % 63, len = 3 + (seed >> 8) % 32;
    for (size_t i = 0; i < len && pos < n; i++, pos++) buf[pos] = buf[pos - dist] + 1;
  }
  return Crc32(buf, n);
}

// Insertion-heavy integer sort (branches, compares).
static uint32_t SortInts(uint32_t* a, size_t n) {
  uint32_t seed = 7;
  for (size_t i = 0; i < n; i++) a[i] = (seed = seed * 1664525u + 1013904223u);
  for (size_t gap = n / 2; gap > 0; gap /= 2)
    for (size_t i = gap; i < n; i++) {
      uint32_t v = a[i];
      size_t j = i;
      for (; j >= gap && a[j - gap] > v; j -= gap) a[j] = a[j - gap];
      a[j] = v;
    }
  return a[0] ^ a[n / 2] ^ a[n - 1];
}

// Single-precision 4x4 matrix transforms (FP mul/add).
static uint32_t MatrixFp(int iters) {
  float m[16], v[4] = {1, 2, 3, 4};
  for (int i = 0; i < 16; i++) m[i] = (i % 5) * 0.25f - 0.5f;
  for (int it = 0; it < iters; it++) {
    float r[4];
    for (int i = 0; i < 4; i++)
      r[i] = m[i * 4] * v[0] + m[i * 4 + 1] * v[1] + m[i * 4 + 2] * v[2] + m[i * 4 + 3] * v[3];
    for (int i = 0; i < 4; i++) v[i] = r[i] * 0.5f + 1.0f;
  }
  uint32_t bits;
  memcpy(&bits, &v[3], 4);
  return bits;
}

static uint8_t g_buf[1 << 20];
static uint32_t g_ints[1 << 16];

int main(void) {
  double t0 = Now();
  uint32_t sum = LzCopy(g_buf, sizeof(g_buf));
  for (int i = 0; i < 7; i++) sum ^= Crc32(g_buf, sizeof(g_buf)) + i;
  double t1 = Now();
  sum ^= SortInts(g_ints, sizeof(g_ints) / sizeof(g_ints[0]));
  double t2 = Now();
  sum ^= MatrixFp(2000000);
  double t3 = Now();
  printf("checksum=%08x\n", sum);
  fprintf(stderr, "lz+crc %.3fs  sort %.3fs  fp %.3fs  total %.3fs\n", t1 - t0, t2 - t1,
          t3 - t2, t3 - t0);
  return 0;
}
