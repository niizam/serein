// FRINTM/P/Z/N/I, FSQRT and SCVTF over special values, vector and scalar,
// with FPSR.IXC clear and set: the translator's inline forms (docs/jit.md).
// Expected from qemu.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arm_neon.h>
static uint64_t h = 1469598103934665603ull; static uint64_t fpsr_or;
static void mixb(const void* p, int n) { const uint8_t* b = p; for (int i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
  uint64_t f; __asm__ volatile("mrs %0, fpsr" : "=r"(f)); fpsr_or |= f << (8 * (n & 7)); __asm__ volatile("msr fpsr, %0" :: "r"(0ull)); }
int main(void) {
  static const uint32_t fv[] = {0, 0x80000000, 0x3f000000, 0xbf000000, 0x3fc00000, 0xc0200000, 0x4b000001, 0x4f000000,
    0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001, 0x00000001, 0x80000001, 0x3f7fffff, 0x40490fdb, 0xc0490fdb, 0x5f000000};
  static const int64_t iv[] = {0, 1, -1, 0x7fffffffffffffffll, (int64_t)0x8000000000000000ull, 123456789012345ll, 0x1000001, -0x1000001};
  for (int rep = 0; rep < 2; rep++) {
    for (unsigned i = 0; i < sizeof(fv) / 4; i++) {
      float f; memcpy(&f, &fv[i], 4); double d = f * 1.0000001;
      float32x4_t v = {f, -f, f * 3, f + 0.25f};
      float32x4_t r[4] = {vrndmq_f32(v), vrndpq_f32(v), vrndq_f32(v), vrndnq_f32(v)}; mixb(r, 64);
      float s[5]; double ds[5];
      __asm__ volatile("frintm %s0,%s5\n frintp %s1,%s5\n frintz %s2,%s5\n frintn %s3,%s5\n frinti %s4,%s5" : "=&w"(s[0]),"=&w"(s[1]),"=&w"(s[2]),"=&w"(s[3]),"=&w"(s[4]) : "w"(f)); mixb(s, 20);
      __asm__ volatile("frintm %d0,%d5\n frintp %d1,%d5\n frintz %d2,%d5\n frintn %d3,%d5\n frinti %d4,%d5" : "=&w"(ds[0]),"=&w"(ds[1]),"=&w"(ds[2]),"=&w"(ds[3]),"=&w"(ds[4]) : "w"(d)); mixb(ds, 40);
      float q; double dq; __asm__ volatile("fsqrt %s0,%s1" : "=w"(q) : "w"(f)); mixb(&q, 4);
      __asm__ volatile("fsqrt %d0,%d1" : "=w"(dq) : "w"(d)); mixb(&dq, 8);
      float64x2_t dv = {d, -d}; float64x2_t dr = vrndmq_f64(dv); mixb(&dr, 16);
    }
    for (unsigned i = 0; i < sizeof(iv) / 8; i++) {
      double d; float f; int64_t x = iv[i]; int32_t w = (int32_t)x;
      __asm__ volatile("fmov d1, %2\n scvtf %d0, d1" : "=w"(d) : "w"(0), "r"(x) : "v1"); mixb(&d, 8);
      __asm__ volatile("fmov s1, %w2\n scvtf %s0, s1" : "=w"(f) : "w"(0), "r"(w) : "v1"); mixb(&f, 4);
      int32x4_t vi = {w, -w, w * 3, 7}; float32x4_t vf = vcvtq_f32_s32(vi); mixb(&vf, 16);
    }
    __asm__ volatile("msr fpsr, %0" :: "r"(0x10ull));  // second pass with IXC set
  }
  printf("hash=%016llx fpsr=%016llx\n", (unsigned long long)h, (unsigned long long)fpsr_or);
}
