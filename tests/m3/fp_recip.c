// FRECPE estimates for every 2-step mantissa at eleven exponents (normal,
// denormal, boundary, infinity and NaN inputs), vector and scalar: the
// translator's vectorised estimate (docs/jit.md). Expected from qemu.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arm_neon.h>
int main(void) {
  static const int exps[] = {0, 1, 2, 126, 127, 128, 200, 252, 253, 254, 255};
  uint64_t h = 1469598103934665603ull;
  for (unsigned k = 0; k < sizeof(exps) / sizeof(exps[0]); k++) {
    for (uint32_t m = 0; m < (1u << 23); m += 4) {
      uint32_t in[4];
      for (int l = 0; l < 4; l++) in[l] = ((uint32_t)(l & 1) << 31) | ((uint32_t)exps[k] << 23) | (m + l);
      float32x4_t v;
      memcpy(&v, in, 16);
      float32x4_t r = vrecpeq_f32(v);
      float s = vrecpes_f32(vgetq_lane_f32(v, 2));
      uint32_t out[5];
      memcpy(out, &r, 16);
      memcpy(&out[4], &s, 4);
      for (int l = 0; l < 5; l++) { h ^= out[l]; h *= 1099511628211ull; }
    }
  }
  uint32_t fpsr;
  __asm__ volatile("mrs %x0, fpsr" : "=r"(fpsr));
  printf("hash=%016llx fpsr=%08x\n", (unsigned long long)h, fpsr);
  return 0;
}
