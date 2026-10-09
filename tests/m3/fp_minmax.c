// FMAX/FMIN/FMAXNM/FMINNM over special values (signed zeros, quiet and
// signalling NaNs, infinities, denormals), vector and scalar, single and
// double: the translator's inline zero and NaN rules (docs/jit.md). The
// expected hash and FPSR bits come from qemu.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arm_neon.h>
static const uint32_t sv[] = {0, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000,
  0x7fc00000, 0xffc00001, 0x7f800001, 0xff812345, 0x00000001, 0x80000001, 0x7f7fffff, 0x7fffffff};
#define N (sizeof(sv) / sizeof(sv[0]))
static uint64_t h = 1469598103934665603ull;
static uint32_t fpsr_or;
static void mix(float32x4_t r) {
  uint32_t o[4]; memcpy(o, &r, 16);
  for (int l = 0; l < 4; l++) { h ^= o[l]; h *= 1099511628211ull; }
  uint64_t f; __asm__ volatile("mrs %0, fpsr" : "=r"(f)); fpsr_or |= f;
  __asm__ volatile("msr fpsr, %0" :: "r"(0ull));
}
int main(void) {
  for (unsigned i = 0; i < N; i++) for (unsigned j = 0; j < N; j++) for (unsigned k = 0; k < N; k++) {
    uint32_t a[4] = {sv[i], sv[j], 0x40000000, sv[k]}, b[4] = {sv[j], sv[k], sv[i], 0};
    float32x4_t va, vb; memcpy(&va, a, 16); memcpy(&vb, b, 16);
    __asm__ volatile("msr fpsr, %0" :: "r"(0ull));
    mix(vmaxq_f32(va, vb)); mix(vminq_f32(va, vb));
    mix(vmaxnmq_f32(va, vb)); mix(vminnmq_f32(va, vb));
    float32x2_t lo = vget_low_f32(va), lb = vget_low_f32(vb);
    mix(vcombine_f32(vmax_f32(lo, lb), vmin_f32(lo, lb)));
    float s1 = vgetq_lane_f32(va, 0), s2 = vgetq_lane_f32(vb, 0);
    float n1, n2; __asm__ volatile("fmaxnm %s0, %s2, %s3\n fminnm %s1, %s2, %s3" : "=&w"(n1), "=&w"(n2) : "w"(s1), "w"(s2)); float32x4_t sc = {n1, n2, 0, 0};
    float rmax, rmin; __asm__ volatile("fmax %s0, %s2, %s3\n fmin %s1, %s2, %s3" : "=&w"(rmax), "=&w"(rmin) : "w"(s1), "w"(s2));
    sc[2] = rmax; sc[3] = rmin; mix(sc);
    float64x2_t da = vcvt_f64_f32(lo), db = vcvt_f64_f32(lb);
    float64x2_t dr = vmaxq_f64(da, db); float32x4_t dd; memcpy(&dd, &dr, 16); mix(dd);
    dr = vminnmq_f64(da, db); memcpy(&dd, &dr, 16); mix(dd);
  }
  printf("hash=%016llx fpsr=%08x\n", (unsigned long long)h, fpsr_or);
  return 0;
}
