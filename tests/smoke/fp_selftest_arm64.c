// Differential self-test for A64 floating-point instructions (freestanding).
//
// Each case is one instruction form in inline asm. It runs over every pair
// of operands from kValues (a third operand is derived from the pair) under
// several FPCR settings (rounding modes, FZ, DN, AHP), with FPSR cleared
// first and again with FPSR.IXC preset (a translator may take a host-FP fast
// path only once IXC, which is sticky, is set; see docs/jit.md). The result register v3, FPSR and NZCV are folded into one FNV-1a
// hash per case. The output ("name hash" per case) must be identical under
// qemu-aarch64 and our interpreter; fp_selftest_arm64.expected is the qemu
// output. With a case name as argument, only that case runs and every
// individual result is printed, which makes a divergence easy to pin down.
//
//   aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding -fno-stack-protector \
//       -march=armv8-a+crypto fp_selftest_arm64.c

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

static void put_hex(u64 v) {
  for (int i = 60; i >= 0; i -= 4) {
    put_char("0123456789abcdef"[(v >> i) & 0xf]);
  }
}

static int str_eq(const char* a, const char* b) {
  while (*a && *a == *b) {
    a++, b++;
  }
  return *a == *b;
}

// Doubles, pairs of singles (high:low) and quadruples of halves.
static const u64 kValues[] = {
    0x0000000000000000,  // +0
    0x8000000000000000,  // -0
    0x3ff0000000000000,  // 1.0
    0xbff8000000000000,  // -1.5
    0x4004000000000000,  // 2.5
    0x3fb999999999999a,  // 0.1
    0x7fefffffffffffff,  // max
    0x0010000000000000,  // min normal
    0x000fffffffffffff,  // max denormal
    0x8000000000000001,  // -min denormal
    0x7ff0000000000000,  // inf
    0xfff0000000000000,  // -inf
    0x7ff8000000000123,  // qNaN with payload
    0xfff4000000000456,  // -sNaN with payload
    0x41dfffffffc00000,  // 2^31 - 1
    0xc1e0000000000000,  // -2^31
    0x43e0000000000000,  // 2^63
    0x41efffffffff0000,  // 2^32 - 0.5
    0x3fe0000000000001,  // 0.5 + ulp
    0x3ca0000000000000,  // 2^-53
    0xbfefffffffffffff,  // -(1 - ulp/2)
    0x40200000bdcccccd,  // singles: 2.5, -0.1
    0x7f7fffff00800000,  // max, min normal
    0x007fffff80000001,  // max denormal, -min denormal
    0x7f800000ff800000,  // inf, -inf
    0x7fc00123ffa00456,  // qNaN, -sNaN
    0x4f000000cf000000,  // 2^31, -2^31
    0x5f0000004f800000,  // 2^63, 2^32
    0x3f0000014b000001,  // 0.5 + ulp, 2^23 + 1
    0xbf80000033000000,  // -1, 2^-25
    0x477fe00038800000,  // 65504 (half max), 2^-14 (half min normal)
    0x477ff00033800000,  // 65520 (rounds to half inf), 2^-24 (half min denormal)
    0x7bff7c013c00fe00,  // halves: max, sNaN, 1.0, -qNaN
    0x0001fc0083ff4248,  // halves: min denormal, -inf, -max denormal, 3.14
};

#define N_VALUES (sizeof(kValues) / sizeof(kValues[0]))

static const u64 kFpcr[] = {
    0x00000000,  // RN
    0x00400000,  // RP
    0x00800000,  // RM
    0x00c00000,  // RZ
    0x01000000,  // FZ
    0x06000000,  // AHP, DN
};

#define N_FPCR (sizeof(kFpcr) / sizeof(kFpcr[0]))

// in = {a, b, c, fpcr, nzcv, fpsr}. Before the body: v0 = {a, b}, v1 = {b, c},
// v2 = {c, a}, v3 = {c, b} (low doubleword first); x9 = a, x10 = b, x11 = c.
// out = {v3.d[0], v3.d[1], FPSR, NZCV}. x12, x13 and v4-v7 are scratch.
#define T(fn, body)                                                                   \
  static void fn(const u64* in, u64* out) {                                           \
    u64 lo, hi, fpsr, nzcv;                                                           \
    __asm__ volatile(                                                                 \
        "ldp x9, x10, [%[in]]\n"                                                      \
        "ldp x11, x12, [%[in], #16]\n"                                                \
        "ldr x13, [%[in], #40]\n"                                                     \
        "msr fpsr, x13\n"                                                             \
        "ldr x13, [%[in], #32]\n"                                                     \
        "fmov d0, x9\nmov v0.d[1], x10\n"                                             \
        "fmov d1, x10\nmov v1.d[1], x11\n"                                            \
        "fmov d2, x11\nmov v2.d[1], x9\n"                                             \
        "fmov d3, x11\nmov v3.d[1], x10\n"                                            \
        "msr fpcr, x12\nmsr nzcv, x13\n" body                                        \
        "\nmrs %[fpsr], fpsr\nmrs %[nzcv], nzcv\nmsr fpcr, xzr\n"                     \
        "mov %[lo], v3.d[0]\nmov %[hi], v3.d[1]"                                      \
        : [lo] "=&r"(lo), [hi] "=&r"(hi), [fpsr] "=&r"(fpsr), [nzcv] "=&r"(nzcv)      \
        : [in] "r"(in)                                                                \
        : "x9", "x10", "x11", "x12", "x13", "v0", "v1", "v2", "v3", "v4", "v5", "v6", \
          "v7", "memory", "cc");                                                      \
    out[0] = lo;                                                                      \
    out[1] = hi;                                                                      \
    out[2] = fpsr;                                                                    \
    out[3] = nzcv;                                                                    \
  }

// Scalar arithmetic.
T(fadd_s, "fadd s3, s0, s1")
T(fadd_d, "fadd d3, d0, d1")
T(fsub_s, "fsub s3, s0, s1")
T(fsub_d, "fsub d3, d0, d1")
T(fmul_s, "fmul s3, s0, s1")
T(fmul_d, "fmul d3, d0, d1")
T(fdiv_s, "fdiv s3, s0, s1")
T(fdiv_d, "fdiv d3, d0, d1")
T(fnmul_s, "fnmul s3, s0, s1")
T(fnmul_d, "fnmul d3, d0, d1")
T(fmax_s, "fmax s3, s0, s1")
T(fmax_d, "fmax d3, d0, d1")
T(fmin_s, "fmin s3, s0, s1")
T(fmin_d, "fmin d3, d0, d1")
T(fmaxnm_s, "fmaxnm s3, s0, s1")
T(fmaxnm_d, "fmaxnm d3, d0, d1")
T(fminnm_s, "fminnm s3, s0, s1")
T(fminnm_d, "fminnm d3, d0, d1")
T(fabs_s, "fabs s3, s0")
T(fneg_d, "fneg d3, d0")
T(fsqrt_s, "fsqrt s3, s0")
T(fsqrt_d, "fsqrt d3, d0")
T(fmadd_s, "fmadd s3, s0, s1, s2")
T(fmadd_d, "fmadd d3, d0, d1, d2")
T(fmsub_s, "fmsub s3, s0, s1, s2")
T(fmsub_d, "fmsub d3, d0, d1, d2")
T(fnmadd_s, "fnmadd s3, s0, s1, s2")
T(fnmadd_d, "fnmadd d3, d0, d1, d2")
T(fnmsub_s, "fnmsub s3, s0, s1, s2")
T(fnmsub_d, "fnmsub d3, d0, d1, d2")
// Compares (result in NZCV).
T(fcmp_s, "fcmp s0, s1")
T(fcmp_d, "fcmp d0, d1")
T(fcmpe_s, "fcmpe s0, s1")
T(fcmpe_d, "fcmpe d0, d1")
T(fcmp_zero_s, "fcmp s0, #0.0")
T(fcmpe_zero_d, "fcmpe d0, #0.0")
T(fccmp_s, "fccmp s0, s1, #6, ne")
T(fccmp_d, "fccmp d0, d1, #9, ge")
T(fccmpe_d, "fccmpe d0, d1, #2, hi")
T(fcsel_d, "fcsel d3, d0, d1, lt")
// Precision conversions.
T(fcvt_s_d, "fcvt s3, d0")
T(fcvt_d_s, "fcvt d3, s0")
T(fcvt_h_s, "fcvt h3, s0")
T(fcvt_s_h, "fcvt s3, h0")
T(fcvt_h_d, "fcvt h3, d0")
T(fcvt_d_h, "fcvt d3, h0")
// FP to integer.
#define TO_INT(op)                                  \
  T(op##_w_s, #op " w12, s0\nfmov d3, x12")         \
  T(op##_x_d, #op " x12, d0\nfmov d3, x12")         \
  T(op##_w_d, #op " w12, d0\nfmov d3, x12")         \
  T(op##_x_s, #op " x12, s0\nfmov d3, x12")
TO_INT(fcvtns)
TO_INT(fcvtnu)
TO_INT(fcvtps)
TO_INT(fcvtpu)
TO_INT(fcvtms)
TO_INT(fcvtmu)
TO_INT(fcvtzs)
TO_INT(fcvtzu)
TO_INT(fcvtas)
TO_INT(fcvtau)
T(fcvtzs_w_s_fixed, "fcvtzs w12, s0, #8\nfmov d3, x12")
T(fcvtzu_x_d_fixed, "fcvtzu x12, d0, #33\nfmov d3, x12")
T(fcvtzs_x_d_fixed64, "fcvtzs x12, d0, #64\nfmov d3, x12")
T(fcvtzu_w_s_fixed32, "fcvtzu w12, s0, #32\nfmov d3, x12")
// Integer to FP.
T(scvtf_s_w, "scvtf s3, w10")
T(scvtf_s_x, "scvtf s3, x10")
T(scvtf_d_w, "scvtf d3, w10")
T(scvtf_d_x, "scvtf d3, x10")
T(ucvtf_s_w, "ucvtf s3, w10")
T(ucvtf_s_x, "ucvtf s3, x10")
T(ucvtf_d_w, "ucvtf d3, w10")
T(ucvtf_d_x, "ucvtf d3, x10")
T(scvtf_s_w_fixed, "scvtf s3, w10, #16")
T(ucvtf_d_x_fixed64, "ucvtf d3, x10, #64")
T(scvtf_d_w_fixed1, "scvtf d3, w10, #1")
// Round to integral.
T(frintn_s, "frintn s3, s0")
T(frintn_d, "frintn d3, d0")
T(frintp_s, "frintp s3, s0")
T(frintp_d, "frintp d3, d0")
T(frintm_s, "frintm s3, s0")
T(frintm_d, "frintm d3, d0")
T(frintz_s, "frintz s3, s0")
T(frintz_d, "frintz d3, d0")
T(frinta_s, "frinta s3, s0")
T(frinta_d, "frinta d3, d0")
T(frintx_s, "frintx s3, s0")
T(frintx_d, "frintx d3, d0")
T(frinti_s, "frinti s3, s0")
T(frinti_d, "frinti d3, d0")
// Vector arithmetic.
T(v_fadd_4s, "fadd v3.4s, v0.4s, v1.4s")
T(v_fadd_2s, "fadd v3.2s, v0.2s, v1.2s")
T(v_fadd_2d, "fadd v3.2d, v0.2d, v1.2d")
T(v_fsub_4s, "fsub v3.4s, v0.4s, v1.4s")
T(v_fsub_2d, "fsub v3.2d, v0.2d, v1.2d")
T(v_fmul_4s, "fmul v3.4s, v0.4s, v1.4s")
T(v_fmul_2d, "fmul v3.2d, v0.2d, v1.2d")
T(v_fdiv_4s, "fdiv v3.4s, v0.4s, v1.4s")
T(v_fdiv_2d, "fdiv v3.2d, v0.2d, v1.2d")
T(v_fmax_4s, "fmax v3.4s, v0.4s, v1.4s")
T(v_fmin_2d, "fmin v3.2d, v0.2d, v1.2d")
T(v_fmaxnm_2d, "fmaxnm v3.2d, v0.2d, v1.2d")
T(v_fminnm_4s, "fminnm v3.4s, v0.4s, v1.4s")
T(v_fabd_4s, "fabd v3.4s, v0.4s, v1.4s")
T(v_fabd_2d, "fabd v3.2d, v0.2d, v1.2d")
T(v_fmla_4s, "fmla v3.4s, v0.4s, v1.4s")
T(v_fmla_2d, "fmla v3.2d, v0.2d, v1.2d")
T(v_fmls_4s, "fmls v3.4s, v0.4s, v1.4s")
T(v_fmls_2d, "fmls v3.2d, v0.2d, v1.2d")
T(v_fmulx_4s, "fmulx v3.4s, v0.4s, v1.4s")
T(v_fmulx_2d, "fmulx v3.2d, v0.2d, v1.2d")
T(v_frecps_4s, "frecps v3.4s, v0.4s, v1.4s")
T(v_frecps_2d, "frecps v3.2d, v0.2d, v1.2d")
T(v_frsqrts_4s, "frsqrts v3.4s, v0.4s, v1.4s")
T(v_frsqrts_2d, "frsqrts v3.2d, v0.2d, v1.2d")
T(v_fabs_4s, "fabs v3.4s, v0.4s")
T(v_fneg_2d, "fneg v3.2d, v0.2d")
T(v_fsqrt_4s, "fsqrt v3.4s, v0.4s")
T(v_fsqrt_2d, "fsqrt v3.2d, v0.2d")
// Vector compares.
T(v_fcmeq_4s, "fcmeq v3.4s, v0.4s, v1.4s")
T(v_fcmeq_2d, "fcmeq v3.2d, v0.2d, v1.2d")
T(v_fcmge_4s, "fcmge v3.4s, v0.4s, v1.4s")
T(v_fcmge_2d, "fcmge v3.2d, v0.2d, v1.2d")
T(v_fcmgt_4s, "fcmgt v3.4s, v0.4s, v1.4s")
T(v_fcmgt_2d, "fcmgt v3.2d, v0.2d, v1.2d")
T(v_facge_4s, "facge v3.4s, v0.4s, v1.4s")
T(v_facgt_2d, "facgt v3.2d, v0.2d, v1.2d")
T(v_fcmeq0_4s, "fcmeq v3.4s, v0.4s, #0.0")
T(v_fcmge0_2d, "fcmge v3.2d, v0.2d, #0.0")
T(v_fcmgt0_4s, "fcmgt v3.4s, v0.4s, #0.0")
T(v_fcmle0_2d, "fcmle v3.2d, v0.2d, #0.0")
T(v_fcmlt0_4s, "fcmlt v3.4s, v0.4s, #0.0")
// Scalar forms of AdvSIMD FP.
T(fabd_s, "fabd s3, s0, s1")
T(fabd_d, "fabd d3, d0, d1")
T(fmulx_s, "fmulx s3, s0, s1")
T(fmulx_d, "fmulx d3, d0, d1")
T(frecps_s, "frecps s3, s0, s1")
T(frsqrts_d, "frsqrts d3, d0, d1")
T(fcmeq_s, "fcmeq s3, s0, s1")
T(fcmge_d, "fcmge d3, d0, d1")
T(fcmgt_s, "fcmgt s3, s0, s1")
T(facge_d, "facge d3, d0, d1")
T(facgt_s, "facgt s3, s0, s1")
T(fcmeq0_d, "fcmeq d3, d0, #0.0")
T(fcmlt0_s, "fcmlt s3, s0, #0.0")
T(fcmle0_s, "fcmle s3, s0, #0.0")
// Pairwise and across lanes.
T(v_faddp_4s, "faddp v3.4s, v0.4s, v1.4s")
T(v_faddp_2d, "faddp v3.2d, v0.2d, v1.2d")
T(v_fmaxp_4s, "fmaxp v3.4s, v0.4s, v1.4s")
T(v_fminp_2d, "fminp v3.2d, v0.2d, v1.2d")
T(v_fmaxnmp_4s, "fmaxnmp v3.4s, v0.4s, v1.4s")
T(v_fminnmp_2s, "fminnmp v3.2s, v0.2s, v1.2s")
T(faddp_s, "faddp s3, v0.2s")
T(faddp_d, "faddp d3, v0.2d")
T(fmaxp_d, "fmaxp d3, v0.2d")
T(fminnmp_s, "fminnmp s3, v0.2s")
T(fmaxv_4s, "fmaxv s3, v0.4s")
T(fminv_4s, "fminv s3, v0.4s")
T(fmaxnmv_4s, "fmaxnmv s3, v0.4s")
T(fminnmv_4s, "fminnmv s3, v0.4s")
// Estimates.
T(v_frecpe_4s, "frecpe v3.4s, v0.4s")
T(v_frecpe_2d, "frecpe v3.2d, v0.2d")
T(v_frsqrte_4s, "frsqrte v3.4s, v0.4s")
T(v_frsqrte_2d, "frsqrte v3.2d, v0.2d")
T(frecpe_s, "frecpe s3, s0")
T(frsqrte_d, "frsqrte d3, d0")
T(frecpx_s, "frecpx s3, s0")
T(frecpx_d, "frecpx d3, d0")
T(v_urecpe_4s, "urecpe v3.4s, v0.4s")
T(v_ursqrte_4s, "ursqrte v3.4s, v0.4s")
// Vector round to integral.
T(v_frintn_4s, "frintn v3.4s, v0.4s")
T(v_frintp_2d, "frintp v3.2d, v0.2d")
T(v_frintm_4s, "frintm v3.4s, v0.4s")
T(v_frintz_2d, "frintz v3.2d, v0.2d")
T(v_frinta_4s, "frinta v3.4s, v0.4s")
T(v_frintx_2d, "frintx v3.2d, v0.2d")
T(v_frinti_4s, "frinti v3.4s, v0.4s")
// Vector and scalar conversions.
T(v_fcvtns_4s, "fcvtns v3.4s, v0.4s")
T(v_fcvtnu_2d, "fcvtnu v3.2d, v0.2d")
T(v_fcvtps_2d, "fcvtps v3.2d, v0.2d")
T(v_fcvtpu_4s, "fcvtpu v3.4s, v0.4s")
T(v_fcvtms_4s, "fcvtms v3.4s, v0.4s")
T(v_fcvtmu_2d, "fcvtmu v3.2d, v0.2d")
T(v_fcvtzs_4s, "fcvtzs v3.4s, v0.4s")
T(v_fcvtzu_2d, "fcvtzu v3.2d, v0.2d")
T(v_fcvtas_2d, "fcvtas v3.2d, v0.2d")
T(v_fcvtau_4s, "fcvtau v3.4s, v0.4s")
T(fcvtzs_s, "fcvtzs s3, s0")
T(fcvtnu_d, "fcvtnu d3, d0")
T(fcvtas_s, "fcvtas s3, s0")
T(v_scvtf_4s, "scvtf v3.4s, v0.4s")
T(v_ucvtf_2d, "ucvtf v3.2d, v0.2d")
T(scvtf_s, "scvtf s3, s0")
T(ucvtf_d, "ucvtf d3, d0")
T(v_scvtf_4s_fixed, "scvtf v3.4s, v0.4s, #3")
T(v_ucvtf_2d_fixed, "ucvtf v3.2d, v0.2d, #50")
T(v_fcvtzs_4s_fixed, "fcvtzs v3.4s, v0.4s, #10")
T(v_fcvtzu_2d_fixed, "fcvtzu v3.2d, v0.2d, #64")
T(fcvtzs_s_fixed, "fcvtzs s3, s0, #1")
T(ucvtf_s_fixed, "ucvtf s3, s0, #32")
T(v_fcvtn_4h, "fcvtn v3.4h, v0.4s")
T(v_fcvtn2_4s, "fcvtn2 v3.4s, v0.2d")
T(v_fcvtl_4s, "fcvtl v3.4s, v0.4h")
T(v_fcvtl2_2d, "fcvtl2 v3.2d, v0.4s")
T(v_fcvtl2_4s, "fcvtl2 v3.4s, v0.8h")
T(v_fcvtxn_2s, "fcvtxn v3.2s, v0.2d")
T(v_fcvtxn2_4s, "fcvtxn2 v3.4s, v0.2d")
T(fcvtxn_s, "fcvtxn s3, d0")
// By element.
T(e_fmla_4s, "fmla v3.4s, v0.4s, v1.s[3]")
T(e_fmla_2d, "fmla v3.2d, v0.2d, v1.d[1]")
T(e_fmls_2s, "fmls v3.2s, v0.2s, v1.s[0]")
T(e_fmul_4s, "fmul v3.4s, v0.4s, v1.s[2]")
T(e_fmul_2d, "fmul v3.2d, v0.2d, v1.d[0]")
T(e_fmulx_4s, "fmulx v3.4s, v0.4s, v1.s[1]")
T(e_fmulx_2d, "fmulx v3.2d, v0.2d, v1.d[1]")
T(e_fmul_s, "fmul s3, s0, v1.s[3]")
T(e_fmla_d, "fmla d3, d0, v1.d[1]")
T(e_fmls_s, "fmls s3, s0, v1.s[2]")
T(e_fmulx_s, "fmulx s3, s0, v1.s[1]")
// Several operations accumulating flags.
T(chain, "fadd s4, s0, s1\nfmul d5, d0, d1\nfcvtzs w12, d2\nfdiv v3.4s, v0.4s, v1.4s\nadd v3.2d, v3.2d, v4.2d\nadd v3.2d, v3.2d, v5.2d")

#define E(fn) {#fn, fn},
static const struct {
  const char* name;
  void (*fn)(const u64* in, u64* out);
} kTests[] = {
    E(fadd_s) E(fadd_d) E(fsub_s) E(fsub_d) E(fmul_s) E(fmul_d) E(fdiv_s) E(fdiv_d)
    E(fnmul_s) E(fnmul_d) E(fmax_s) E(fmax_d) E(fmin_s) E(fmin_d) E(fmaxnm_s) E(fmaxnm_d)
    E(fminnm_s) E(fminnm_d) E(fabs_s) E(fneg_d) E(fsqrt_s) E(fsqrt_d) E(fmadd_s) E(fmadd_d)
    E(fmsub_s) E(fmsub_d) E(fnmadd_s) E(fnmadd_d) E(fnmsub_s) E(fnmsub_d)
    E(fcmp_s) E(fcmp_d) E(fcmpe_s) E(fcmpe_d) E(fcmp_zero_s) E(fcmpe_zero_d) E(fccmp_s)
    E(fccmp_d) E(fccmpe_d) E(fcsel_d)
    E(fcvt_s_d) E(fcvt_d_s) E(fcvt_h_s) E(fcvt_s_h) E(fcvt_h_d) E(fcvt_d_h)
#define E_TO_INT(op) E(op##_w_s) E(op##_x_d) E(op##_w_d) E(op##_x_s)
    E_TO_INT(fcvtns) E_TO_INT(fcvtnu) E_TO_INT(fcvtps) E_TO_INT(fcvtpu) E_TO_INT(fcvtms)
    E_TO_INT(fcvtmu) E_TO_INT(fcvtzs) E_TO_INT(fcvtzu) E_TO_INT(fcvtas) E_TO_INT(fcvtau)
    E(fcvtzs_w_s_fixed) E(fcvtzu_x_d_fixed) E(fcvtzs_x_d_fixed64) E(fcvtzu_w_s_fixed32)
    E(scvtf_s_w) E(scvtf_s_x) E(scvtf_d_w) E(scvtf_d_x) E(ucvtf_s_w) E(ucvtf_s_x)
    E(ucvtf_d_w) E(ucvtf_d_x) E(scvtf_s_w_fixed) E(ucvtf_d_x_fixed64) E(scvtf_d_w_fixed1)
    E(frintn_s) E(frintn_d) E(frintp_s) E(frintp_d) E(frintm_s) E(frintm_d) E(frintz_s)
    E(frintz_d) E(frinta_s) E(frinta_d) E(frintx_s) E(frintx_d) E(frinti_s) E(frinti_d)
    E(v_fadd_4s) E(v_fadd_2s) E(v_fadd_2d) E(v_fsub_4s) E(v_fsub_2d) E(v_fmul_4s)
    E(v_fmul_2d) E(v_fdiv_4s) E(v_fdiv_2d) E(v_fmax_4s) E(v_fmin_2d) E(v_fmaxnm_2d)
    E(v_fminnm_4s) E(v_fabd_4s) E(v_fabd_2d) E(v_fmla_4s) E(v_fmla_2d) E(v_fmls_4s)
    E(v_fmls_2d) E(v_fmulx_4s) E(v_fmulx_2d) E(v_frecps_4s) E(v_frecps_2d) E(v_frsqrts_4s)
    E(v_frsqrts_2d) E(v_fabs_4s) E(v_fneg_2d) E(v_fsqrt_4s) E(v_fsqrt_2d)
    E(v_fcmeq_4s) E(v_fcmeq_2d) E(v_fcmge_4s) E(v_fcmge_2d) E(v_fcmgt_4s) E(v_fcmgt_2d)
    E(v_facge_4s) E(v_facgt_2d) E(v_fcmeq0_4s) E(v_fcmge0_2d) E(v_fcmgt0_4s) E(v_fcmle0_2d)
    E(v_fcmlt0_4s)
    E(fabd_s) E(fabd_d) E(fmulx_s) E(fmulx_d) E(frecps_s) E(frsqrts_d) E(fcmeq_s) E(fcmge_d)
    E(fcmgt_s) E(facge_d) E(facgt_s) E(fcmeq0_d) E(fcmlt0_s) E(fcmle0_s)
    E(v_faddp_4s) E(v_faddp_2d) E(v_fmaxp_4s) E(v_fminp_2d) E(v_fmaxnmp_4s) E(v_fminnmp_2s)
    E(faddp_s) E(faddp_d) E(fmaxp_d) E(fminnmp_s) E(fmaxv_4s) E(fminv_4s) E(fmaxnmv_4s)
    E(fminnmv_4s)
    E(v_frecpe_4s) E(v_frecpe_2d) E(v_frsqrte_4s) E(v_frsqrte_2d) E(frecpe_s) E(frsqrte_d)
    E(frecpx_s) E(frecpx_d) E(v_urecpe_4s) E(v_ursqrte_4s)
    E(v_frintn_4s) E(v_frintp_2d) E(v_frintm_4s) E(v_frintz_2d) E(v_frinta_4s)
    E(v_frintx_2d) E(v_frinti_4s)
    E(v_fcvtns_4s) E(v_fcvtnu_2d) E(v_fcvtps_2d) E(v_fcvtpu_4s) E(v_fcvtms_4s)
    E(v_fcvtmu_2d) E(v_fcvtzs_4s) E(v_fcvtzu_2d) E(v_fcvtas_2d) E(v_fcvtau_4s)
    E(fcvtzs_s) E(fcvtnu_d) E(fcvtas_s) E(v_scvtf_4s) E(v_ucvtf_2d) E(scvtf_s) E(ucvtf_d)
    E(v_scvtf_4s_fixed) E(v_ucvtf_2d_fixed) E(v_fcvtzs_4s_fixed) E(v_fcvtzu_2d_fixed)
    E(fcvtzs_s_fixed) E(ucvtf_s_fixed) E(v_fcvtn_4h) E(v_fcvtn2_4s) E(v_fcvtl_4s)
    E(v_fcvtl2_2d) E(v_fcvtl2_4s) E(v_fcvtxn_2s) E(v_fcvtxn2_4s) E(fcvtxn_s)
    E(e_fmla_4s) E(e_fmla_2d) E(e_fmls_2s) E(e_fmul_4s) E(e_fmul_2d) E(e_fmulx_4s)
    E(e_fmulx_2d) E(e_fmul_s) E(e_fmla_d) E(e_fmls_s) E(e_fmulx_s)
    E(chain)
};

__attribute__((noreturn, used)) void c_start(long* sp) {
  long argc = sp[0];
  const char* only = argc > 1 ? (const char*)sp[2] : 0;
  for (u64 t = 0; t < sizeof(kTests) / sizeof(kTests[0]); t++) {
    if (only && !str_eq(only, kTests[t].name)) {
      continue;
    }
    u64 hash = 0xcbf29ce484222325;  // FNV-1a
    for (u64 i = 0; i < N_VALUES; i++) {
      for (u64 j = 0; j < N_VALUES; j++) {
        for (u64 k = 0; k < 2 * N_FPCR; k++) {
          u64 in[6] = {kValues[i], kValues[j], kValues[(i * 5 + j * 3 + 1) % N_VALUES],
                       kFpcr[k % N_FPCR], ((i ^ j) & 15) << 28, k < N_FPCR ? 0 : 0x10};
          u64 out[4];
          kTests[t].fn(in, out);
          for (int w = 0; w < 4; w++) {
            for (int byte = 0; byte < 8; byte++) {
              hash = (hash ^ ((out[w] >> (8 * byte)) & 0xff)) * 0x100000001b3;
            }
          }
          if (only) {
            put_hex(in[0]);
            put_char(' ');
            put_hex(in[1]);
            put_char(' ');
            put_hex(in[2]);
            put_char(' ');
            put_hex(in[3]);
            put_str(" -> ");
            put_hex(out[1]);
            put_hex(out[0]);
            put_str(" fpsr=");
            put_hex(out[2]);
            put_str(" nzcv=");
            put_hex(out[3]);
            put_char('\n');
          }
        }
      }
    }
    put_str(kTests[t].name);
    put_char(' ');
    put_hex(hash);
    put_char('\n');
  }
  flush();
  sys3(NR_exit_group, 0, 0, 0);
  __builtin_unreachable();
}

__asm__(".globl _start\n_start:\n  mov x0, sp\n  b c_start\n");
