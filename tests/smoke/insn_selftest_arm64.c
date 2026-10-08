// Differential self-test for A64 integer instructions (freestanding, no libc).
//
// Each test case is one instruction form in inline asm. It runs over every
// pair of operands from kValues and four initial NZCV states, and the results
// plus the resulting NZCV are folded into one FNV-1a hash per case. The output
// (one "name hash" line per case) must be identical under qemu-aarch64 and
// under our interpreter; tests/smoke/insn_selftest_arm64.expected is the
// qemu output. With any argument, every individual result is printed instead,
// which makes a divergence easy to pin down with diff.
//
//   aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding -fno-stack-protector \
//       -mgeneral-regs-only -march=armv8.2-a+crc+lse+rcpc insn_selftest_arm64.c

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

static const u64 kValues[] = {
    0,
    1,
    2,
    31,
    32,
    63,
    64,
    0x7f,
    0x80,
    0xff,
    0x7fff,
    0x8000,
    0x7fffffff,
    0x80000000,
    0xffffffff,
    0x100000000,
    0x5555555555555555,
    0x123456789abcdef0,
    0x7fffffffffffffff,
    0x8000000000000000,
    0xfedcba9876543210,
    0xffffffffffffffff,
};

static const u64 kFlags[] = {0, 0x20000000 /* C */, 0x60000000 /* ZC */, 0x90000000 /* NV */};

static u64 mem[4] __attribute__((aligned(16)));

typedef void (*TestFn)(u64 a, u64 b, u64 flags_in, u64* res, u64* flags_out);

// body: asm using %[res] (initially 0), %[a], %[b], %[m] (pointer to mem,
// which holds {a, b, ~a, ~b}, 16-byte aligned); x9-x13 are scratch. NZCV is set from
// flags_in before the body.
#define T(fn, body)                                                                    \
  static void fn(u64 a, u64 b, u64 flags_in, u64* res_out, u64* flags_out) {           \
    u64 res = 0, fl;                                                                   \
    mem[0] = a;                                                                        \
    mem[1] = b;                                                                        \
    mem[2] = ~a;                                                                       \
    mem[3] = ~b;                                                                       \
    __asm__ volatile("msr nzcv, %[fin]\n" body "\nmrs %[fl], nzcv"                     \
                     : [res] "+&r"(res), [fl] "=&r"(fl)                                \
                     : [a] "r"(a), [b] "r"(b), [fin] "r"(flags_in), [m] "r"(mem)       \
                     : "x9", "x10", "x11", "x12", "x13", "memory", "cc");                                   \
    *res_out = res;                                                                    \
    *flags_out = fl;                                                                   \
  }

// Add/sub immediate and register.
T(adds_x, "adds %[res], %[a], %[b]")
T(adds_w, "adds %w[res], %w[a], %w[b]")
T(subs_x, "subs %[res], %[a], %[b]")
T(subs_w, "subs %w[res], %w[a], %w[b]")
T(adds_imm_x, "adds %[res], %[a], #4095")
T(subs_imm_w, "subs %w[res], %w[a], #1, lsl #12")
T(cmp_imm_x, "cmp %[a], #1")
T(cmn_imm_w, "cmn %w[a], #1")
T(add_lsl_x, "add %[res], %[a], %[b], lsl #7")
T(sub_asr_w, "sub %w[res], %w[a], %w[b], asr #9")
T(adds_lsr_x, "adds %[res], %[a], %[b], lsr #63")
T(subs_lsl_w, "subs %w[res], %w[a], %w[b], lsl #31")
T(negs_x, "negs %[res], %[b]")
T(add_sxtb_x, "add %[res], %[a], %w[b], sxtb #2")
T(subs_uxth_x, "subs %[res], %[a], %w[b], uxth #4")
T(adds_sxth_w, "adds %w[res], %w[a], %w[b], sxth")
T(sub_sxtw_x, "sub %[res], %[a], %w[b], sxtw #1")
T(add_uxtx_x, "add %[res], %[a], %[b], uxtx #3")
T(cmp_uxtb_w, "cmp %w[a], %w[b], uxtb")
// With carry.
T(adcs_x, "adcs %[res], %[a], %[b]")
T(adcs_w, "adcs %w[res], %w[a], %w[b]")
T(sbcs_x, "sbcs %[res], %[a], %[b]")
T(sbcs_w, "sbcs %w[res], %w[a], %w[b]")
T(adc_x, "adc %[res], %[a], %[b]")
T(ngc_w, "ngc %w[res], %w[b]")
// Logical.
T(ands_x, "ands %[res], %[a], %[b]")
T(ands_w, "ands %w[res], %w[a], %w[b]")
T(bics_x, "bics %[res], %[a], %[b], lsr #3")
T(bics_w, "bics %w[res], %w[a], %w[b], ror #17")
T(orr_ror_x, "orr %[res], %[a], %[b], ror #13")
T(eon_lsl_w, "eon %w[res], %w[a], %w[b], lsl #5")
T(orn_asr_x, "orn %[res], %[a], %[b], asr #3")
T(eor_ror_w, "eor %w[res], %w[a], %w[b], ror #31")
T(and_imm_x, "and %[res], %[a], #0xff00ff00ff00ff00")
T(ands_imm_w, "ands %w[res], %w[a], #0x80000001")
T(eor_imm_w, "eor %w[res], %w[a], #0x55555555")
T(orr_imm_x, "orr %[res], %[a], #0x7ffffffffffffffe")
T(tst_imm_x, "tst %[a], #0x8000000000000000")
// Conditional compare / select.
T(ccmp_ne_x, "ccmp %[a], %[b], #5, ne")
T(ccmn_lt_w, "ccmn %w[a], %w[b], #10, lt")
T(ccmp_hi_imm_x, "ccmp %[a], #17, #3, hi")
T(ccmn_vs_imm_w, "ccmn %w[a], #31, #12, vs")
T(ccmp_le_w, "ccmp %w[a], %w[b], #0, le")
T(csel_ge_x, "csel %[res], %[a], %[b], ge")
T(csinc_ls_w, "csinc %w[res], %w[a], %w[b], ls")
T(csinv_mi_x, "csinv %[res], %[a], %[b], mi")
T(csneg_vc_w, "csneg %w[res], %w[a], %w[b], vc")
T(cset_cc_x, "cset %[res], cc")
T(csetm_gt_w, "csetm %w[res], gt")
T(csel_eq_x, "csel %[res], %[a], %[b], eq")
T(csel_pl_x, "csel %[res], %[a], %[b], pl")
T(csel_cs_w, "csel %w[res], %w[a], %w[b], cs")
T(csel_vs_x, "csel %[res], %[a], %[b], vs")
// Multiply / divide.
T(mul_x, "mul %[res], %[a], %[b]")
T(mul_w, "mul %w[res], %w[a], %w[b]")
T(madd_x, "madd %[res], %[a], %[b], %[a]")
T(msub_w, "msub %w[res], %w[a], %w[b], %w[a]")
T(smull_x, "smull %[res], %w[a], %w[b]")
T(umull_x, "umull %[res], %w[a], %w[b]")
T(smaddl_x, "smaddl %[res], %w[a], %w[b], %[b]")
T(umsubl_x, "umsubl %[res], %w[a], %w[b], %[a]")
T(smulh_x, "smulh %[res], %[a], %[b]")
T(umulh_x, "umulh %[res], %[a], %[b]")
T(udiv_x, "udiv %[res], %[a], %[b]")
T(udiv_w, "udiv %w[res], %w[a], %w[b]")
T(sdiv_x, "sdiv %[res], %[a], %[b]")
T(sdiv_w, "sdiv %w[res], %w[a], %w[b]")
// Shifts.
T(lslv_x, "lsl %[res], %[a], %[b]")
T(lsrv_w, "lsr %w[res], %w[a], %w[b]")
T(asrv_x, "asr %[res], %[a], %[b]")
T(asrv_w, "asr %w[res], %w[a], %w[b]")
T(rorv_x, "ror %[res], %[a], %[b]")
T(rorv_w, "ror %w[res], %w[a], %w[b]")
T(asr_imm_w, "asr %w[res], %w[a], #31")
T(lsl_imm_x, "lsl %[res], %[a], #63")
T(lsr_imm_w, "lsr %w[res], %w[a], #7")
// Bitfield / extract / move wide.
T(sbfx_x, "sbfx %[res], %[a], #7, #13")
T(ubfx_w, "ubfx %w[res], %w[a], #3, #20")
T(bfi_x, "mov %[res], %[a]\nbfi %[res], %[b], #17, #9")
T(bfxil_w, "mov %w[res], %w[a]\nbfxil %w[res], %w[b], #5, #11")
T(sbfiz_x, "sbfiz %[res], %[a], #50, #10")
T(ubfiz_w, "ubfiz %w[res], %w[a], #30, #2")
T(sxtb_x, "sxtb %[res], %w[a]")
T(sxth_w, "sxth %w[res], %w[a]")
T(uxtb_w, "uxtb %w[res], %w[a]")
T(sxtw_x, "sxtw %[res], %w[a]")
T(extr_x, "extr %[res], %[a], %[b], #1")
T(extr_w, "extr %w[res], %w[a], %w[b], #31")
T(ror_imm_x, "ror %[res], %[a], #40")
T(movk_x, "mov %[res], %[a]\nmovk %[res], #0xbeef, lsl #32")
T(movk_w, "mov %w[res], %w[a]\nmovk %w[res], #0x1234, lsl #16")
T(movn_x, "mov %[res], #-0x10001")
// CRC32.
T(crc32b, "crc32b %w[res], %w[a], %w[b]")
T(crc32h, "crc32h %w[res], %w[a], %w[b]")
T(crc32w, "crc32w %w[res], %w[a], %w[b]")
T(crc32x, "crc32x %w[res], %w[a], %[b]")
T(crc32cb, "crc32cb %w[res], %w[a], %w[b]")
T(crc32ch, "crc32ch %w[res], %w[a], %w[b]")
T(crc32cw, "crc32cw %w[res], %w[a], %w[b]")
T(crc32cx, "crc32cx %w[res], %w[a], %[b]")
// One source.
T(rbit_x, "rbit %[res], %[a]")
T(rbit_w, "rbit %w[res], %w[a]")
T(rev16_x, "rev16 %[res], %[a]")
T(rev16_w, "rev16 %w[res], %w[a]")
T(rev32_x, "rev32 %[res], %[a]")
T(rev_x, "rev %[res], %[a]")
T(rev_w, "rev %w[res], %w[a]")
T(clz_x, "clz %[res], %[a]")
T(clz_w, "clz %w[res], %w[a]")
T(cls_x, "cls %[res], %[a]")
T(cls_w, "cls %w[res], %w[a]")
// Branches (result records which way they went).
T(b_lt, "cmp %[a], %[b]\nb.lt 1f\nmov %[res], #1\n1:")
T(b_hi, "cmp %[a], %[b]\nb.hi 1f\nmov %[res], #1\n1:")
T(b_ge_w, "cmp %w[a], %w[b]\nb.ge 1f\nmov %[res], #1\n1:")
T(b_le, "cmp %[a], %[b]\nb.le 1f\nmov %[res], #1\n1:")
T(b_vs, "adds xzr, %[a], %[b]\nb.vs 1f\nmov %[res], #1\n1:")
T(cbz_w, "cbz %w[a], 1f\nmov %[res], #1\n1:")
T(cbnz_x, "cbnz %[a], 1f\nmov %[res], #1\n1:")
T(tbz_63, "tbz %[a], #63, 1f\nmov %[res], #1\n1:")
T(tbnz_31, "tbnz %w[a], #31, 1f\nmov %[res], #1\n1:")
// Loads and stores on mem = {a, b, ~a, ~b}.
T(ldrsb_x, "ldrsb %[res], [%[m], #7]")
T(ldrsh_w, "ldrsh %w[res], [%[m], #6]")
T(ldrsw_x, "ldrsw %[res], [%[m], #12]")
T(ldrb_w, "ldrb %w[res], [%[m], #9]")
T(ldurh_w, "ldurh %w[res], [%[m], #3]")
T(ldur_x, "ldur %[res], [%[m], #5]")
T(ldp_w, "ldp %w[res], w9, [%[m], #4]\nadd %[res], %[res], x9, lsl #32")
T(ldpsw_x, "ldpsw %[res], x9, [%[m], #8]\neor %[res], %[res], x9")
T(ldr_reg_sxtw, "mov x9, #-8\nadd x10, %[m], #16\nldr %[res], [x10, w9, sxtw #0]")
T(ldr_reg_lsl, "mov x9, #3\nldr %w[res], [%[m], x9, lsl #2]")
T(strh_ldr, "strh %w[b], [%[m], #2]\nldr %[res], [%[m]]")
T(strb_pre, "mov x9, %[m]\nstrb %w[b], [x9, #5]!\nldr %[res], [%[m]]\nadd %[res], %[res], x9")
T(stp_post_w, "mov x9, %[m]\nstp %w[b], %w[a], [x9], #12\nldr %[res], [%[m]]\nsub %[res], %[res], x9")
T(stur_w, "stur %w[a], [%[m], #13]\nldr %[res], [%[m], #8]")

// Exclusives, acquire/release (single-threaded: store-exclusives succeed).
T(ldxr_stxr_x, "ldxr x9, [%[m]]\nadd x9, x9, %[b]\nstxr w10, x9, [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x10, lsl #32")
T(ldaxrb_stlxrb, "ldaxrb w9, [%[m], #0]\neor w9, w9, %w[b]\nstlxrb w10, w9, [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x10, lsl #40")
T(ldxrh_stxrh, "add x11, %[m], #6\nldxrh w9, [x11]\nadd w9, w9, %w[b]\nstxrh w10, w9, [x11]\nldr %[res], [%[m]]")
T(ldxp_stxp_x, "ldxp x9, x10, [%[m]]\neor x9, x9, x10\nstxp w11, x9, %[b], [%[m]]\nldp x9, %[res], [%[m]]\nadd %[res], %[res], x9\nadd %[res], %[res], x11, lsl #8")
T(ldaxp_stlxp_w, "ldaxp w9, w10, [%[m]]\nadd w9, w9, w10\nstlxp w11, w10, w9, [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x11, lsl #8")
T(stxr_no_reservation, "clrex\nstxr w10, %[b], [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x10")
T(stlrh_ldar, "stlrh %w[b], [%[m]]\nldar %[res], [%[m]]")
T(stlr_w_ldarb, "stlr %w[b], [%[m], #0]\nldarb %w[res], [%[m]]\nldr x9, [%[m]]\neor %[res], %[res], x9")
T(ldapr_x, "ldapr %[res], [%[m]]")
T(ldaprh_w, "add x9, %[m], #10\nldaprh %w[res], [x9]")
// LSE compare-and-swap (mem[0] = a: x9 = a succeeds, x9 = b succeeds only if a == b).
T(cas_x_hit, "mov x9, %[a]\ncas x9, %[b], [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9")
T(casal_w_try, "mov x9, %[b]\ncasal w9, %w[a], [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x9, lsl #1")
T(casb_try, "mov x9, %[b]\ncasb w9, %w[b], [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x9, lsl #3")
T(caslh_hit, "mov x9, %[a]\ncaslh w9, %w[b], [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9")
T(casp_x, "mov x10, %[a]\nmov x11, %[b]\nmvn x12, %[a]\nmov x13, %[a]\ncasp x10, x11, x12, x13, [%[m]]\nldp x9, %[res], [%[m]]\nadd %[res], %[res], x9\nadd %[res], %[res], x10\neor %[res], %[res], x11")
T(caspa_w_try, "mov x10, %[b]\nmov x11, %[a]\nmov x12, #5\nmov x13, #6\ncaspa w10, w11, w12, w13, [%[m]]\nldr %[res], [%[m]]\nadd %[res], %[res], x10\neor %[res], %[res], x11, lsl #7")
// LSE atomic read-modify-write (mem[0] = a, operand b; result mixes old value and memory).
T(ldadd_x, "ldadd %[b], x9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldaddal_w, "ldaddal %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldclrb, "ldclrb %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldeorh, "ldeorlh %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldset_x, "ldseta %[b], x9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldsmax_w, "ldsmax %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldsmin_x, "ldsmin %[b], x9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldsmaxb, "ldsmaxb %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldumax_w, "ldumax %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(ldumin_x, "lduminal %[b], x9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(lduminh, "lduminh %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(swp_x, "swp %[b], x9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(swpalb, "swpalb %w[b], w9, [%[m]]\nldr %[res], [%[m]]\neor %[res], %[res], x9, ror #11")
T(stadd_w, "stadd %w[b], [%[m]]\nldr %[res], [%[m]]")

// SIMD&FP cases: v0 = {a, b}, v1 = {~b, a ^ b}, v2 = {b, a}, v3 = {~a, ~b}
// (low doubleword first); the body leaves its result in v3 and both halves of
// v3 are hashed (the "flags" word is v3.d[1]). x9-x13 and v4-v7 are scratch.
#define TV(fn, body)                                                                   \
  static void fn(u64 a, u64 b, u64 flags_in, u64* res_out, u64* hi_out) {             \
    u64 lo, hi;                                                                        \
    mem[0] = a;                                                                        \
    mem[1] = b;                                                                        \
    mem[2] = ~a;                                                                       \
    mem[3] = ~b;                                                                       \
    __asm__ volatile("msr nzcv, %[fin]\n"                                              \
                     "fmov d0, %[a]\nmov v0.d[1], %[b]\n"                              \
                     "mvn x9, %[b]\nfmov d1, x9\neor x9, %[a], %[b]\nmov v1.d[1], x9\n" \
                     "fmov d2, %[b]\nmov v2.d[1], %[a]\n"                              \
                     "mvn x9, %[a]\nfmov d3, x9\nmvn x9, %[b]\nmov v3.d[1], x9\n"      \
                     body "\nmov %[lo], v3.d[0]\nmov %[hi], v3.d[1]"                   \
                     : [lo] "=&r"(lo), [hi] "=&r"(hi)                                  \
                     : [a] "r"(a), [b] "r"(b), [fin] "r"(flags_in), [m] "r"(mem)       \
                     : "x9", "x10", "x11", "x12", "x13", "v0", "v1", "v2", "v3", "v4", \
                       "v5", "v6", "v7", "memory", "cc");                              \
    *res_out = lo;                                                                     \
    *hi_out = hi;                                                                      \
  }

// SIMD logical.
TV(v_and, "and v3.16b, v0.16b, v1.16b")
TV(v_bic, "bic v3.16b, v0.16b, v1.16b")
TV(v_orr, "orr v3.16b, v0.16b, v2.16b")
TV(v_orn, "orn v3.8b, v0.8b, v1.8b")
TV(v_eor, "eor v3.16b, v0.16b, v1.16b")
TV(v_bsl, "bsl v3.16b, v0.16b, v1.16b")
TV(v_bit, "bit v3.16b, v0.16b, v1.16b")
TV(v_bif, "bif v3.8b, v0.8b, v2.8b")
TV(v_mov, "mov v3.16b, v1.16b")
// SIMD arithmetic and compares.
TV(v_add_b, "add v3.16b, v0.16b, v1.16b")
TV(v_add_h, "add v3.8h, v0.8h, v1.8h")
TV(v_add_s, "add v3.2s, v0.2s, v1.2s")
TV(v_add_d, "add v3.2d, v0.2d, v1.2d")
TV(v_add_scalar, "add d3, d0, d1")
TV(v_sub_s, "sub v3.4s, v0.4s, v1.4s")
TV(v_sub_scalar, "sub d3, d1, d0")
TV(v_mul_h, "mul v3.8h, v0.8h, v1.8h")
TV(v_mul_s, "mul v3.4s, v0.4s, v2.4s")
TV(v_mla_b, "mla v3.16b, v0.16b, v1.16b")
TV(v_mls_s, "mls v3.4s, v0.4s, v1.4s")
TV(v_cmeq_b, "cmeq v3.16b, v0.16b, v2.16b")
TV(v_cmtst_h, "cmtst v3.8h, v0.8h, v1.8h")
TV(v_cmgt_s, "cmgt v3.4s, v0.4s, v1.4s")
TV(v_cmhi_d, "cmhi v3.2d, v0.2d, v2.2d")
TV(v_cmge_b, "cmge v3.8b, v0.8b, v1.8b")
TV(v_cmhs_b, "cmhs v3.16b, v0.16b, v1.16b")
TV(v_cmeq_scalar, "cmeq d3, d0, d2")
TV(v_cmgt_scalar, "cmgt d3, d0, d1")
TV(v_sshl_b, "sshl v3.16b, v0.16b, v1.16b")
TV(v_ushl_d, "ushl v3.2d, v0.2d, v1.2d")
TV(v_sshl_s, "sshl v3.4s, v0.4s, v2.4s")
TV(v_ushl_scalar, "ushl d3, d0, d1")
TV(v_smax_b, "smax v3.16b, v0.16b, v1.16b")
TV(v_umax_h, "umax v3.8h, v0.8h, v1.8h")
TV(v_smin_s, "smin v3.4s, v0.4s, v1.4s")
TV(v_umin_b, "umin v3.8b, v0.8b, v1.8b")
TV(v_smaxp_b, "smaxp v3.16b, v0.16b, v1.16b")
TV(v_umaxp_s, "umaxp v3.4s, v0.4s, v1.4s")
TV(v_sminp_h, "sminp v3.8h, v0.8h, v1.8h")
TV(v_uminp_b, "uminp v3.16b, v0.16b, v1.16b")
TV(v_addp_d, "addp v3.2d, v0.2d, v1.2d")
TV(v_addp_s, "addp v3.4s, v0.4s, v1.4s")
TV(v_addp_scalar, "addp d3, v1.2d")
TV(v_sabd_b, "sabd v3.16b, v0.16b, v1.16b")
TV(v_uabd_s, "uabd v3.4s, v0.4s, v1.4s")
TV(v_saba_h, "saba v3.8h, v0.8h, v1.8h")
TV(v_uaba_b, "uaba v3.16b, v0.16b, v1.16b")
TV(v_shadd_b, "shadd v3.16b, v0.16b, v1.16b")
TV(v_uhadd_h, "uhadd v3.8h, v0.8h, v1.8h")
TV(v_srhadd_s, "srhadd v3.4s, v0.4s, v1.4s")
TV(v_urhadd_b, "urhadd v3.16b, v0.16b, v1.16b")
TV(v_shsub_h, "shsub v3.8h, v0.8h, v1.8h")
TV(v_uhsub_s, "uhsub v3.4s, v0.4s, v1.4s")
// Saturating add/sub; FPSR.QC folded into the high word.
TV(v_sqadd_b, "msr fpsr, xzr\nsqadd v3.16b, v0.16b, v1.16b\nmrs x9, fpsr\nmov x10, v3.d[1]\neor x10, x10, x9\nmov v3.d[1], x10")
TV(v_uqadd_h, "msr fpsr, xzr\nuqadd v3.8h, v0.8h, v1.8h\nmrs x9, fpsr\nmov x10, v3.d[1]\neor x10, x10, x9\nmov v3.d[1], x10")
TV(v_sqsub_s, "msr fpsr, xzr\nsqsub v3.4s, v0.4s, v1.4s\nmrs x9, fpsr\nmov x10, v3.d[1]\neor x10, x10, x9\nmov v3.d[1], x10")
TV(v_uqsub_d, "msr fpsr, xzr\nuqsub v3.2d, v0.2d, v1.2d\nmrs x9, fpsr\nmov x10, v3.d[1]\neor x10, x10, x9\nmov v3.d[1], x10")
TV(v_sqadd_scalar, "msr fpsr, xzr\nsqadd b3, b0, b1\nmrs x9, fpsr\nmov v3.d[1], x9")
TV(v_uqsub_scalar, "msr fpsr, xzr\nuqsub d3, d0, d1\nmrs x9, fpsr\nmov v3.d[1], x9")
// Two-register miscellaneous.
TV(v_rev64_b, "rev64 v3.16b, v0.16b")
TV(v_rev64_h, "rev64 v3.8h, v0.8h")
TV(v_rev64_s, "rev64 v3.2s, v1.2s")
TV(v_rev32_b, "rev32 v3.16b, v0.16b")
TV(v_rev32_h, "rev32 v3.8h, v1.8h")
TV(v_rev16_b, "rev16 v3.16b, v0.16b")
TV(v_saddlp_b, "saddlp v3.8h, v0.16b")
TV(v_saddlp_h, "saddlp v3.2s, v1.4h")
TV(v_uaddlp_s, "uaddlp v3.2d, v0.4s")
TV(v_sadalp_h, "sadalp v3.4s, v0.8h")
TV(v_uadalp_b, "uadalp v3.4h, v0.8b")
TV(v_cls_b, "cls v3.16b, v0.16b")
TV(v_cls_s, "cls v3.4s, v1.4s")
TV(v_clz_h, "clz v3.8h, v0.8h")
TV(v_clz_s, "clz v3.2s, v0.2s")
TV(v_cnt, "cnt v3.16b, v0.16b")
TV(v_not, "not v3.8b, v0.8b")
TV(v_rbit, "rbit v3.16b, v0.16b")
TV(v_cmgt0_b, "cmgt v3.16b, v0.16b, #0")
TV(v_cmge0_h, "cmge v3.8h, v0.8h, #0")
TV(v_cmeq0_s, "cmeq v3.4s, v0.4s, #0")
TV(v_cmle0_d, "cmle v3.2d, v0.2d, #0")
TV(v_cmlt0_b, "cmlt v3.8b, v1.8b, #0")
TV(v_cmeq0_scalar, "cmeq d3, d0, #0")
TV(v_abs_h, "abs v3.8h, v0.8h")
TV(v_abs_scalar, "abs d3, d0")
TV(v_neg_s, "neg v3.4s, v0.4s")
TV(v_neg_scalar, "neg d3, d1")
TV(v_xtn_b, "xtn v3.8b, v0.8h")
TV(v_xtn2_h, "xtn2 v3.8h, v0.4s")
TV(v_xtn_s, "xtn v3.2s, v1.2d")
TV(v_shll_h, "shll v3.8h, v0.8b, #8")
TV(v_shll2_d, "shll2 v3.2d, v0.4s, #32")
// Shift by immediate.
TV(v_sshr_b, "sshr v3.16b, v0.16b, #3")
TV(v_ushr_h, "ushr v3.8h, v0.8h, #16")
TV(v_ssra_s, "ssra v3.4s, v0.4s, #31")
TV(v_usra_d, "usra v3.2d, v0.2d, #64")
TV(v_srshr_b, "srshr v3.16b, v0.16b, #8")
TV(v_urshr_h, "urshr v3.8h, v0.8h, #1")
TV(v_srsra_s, "srsra v3.4s, v0.4s, #7")
TV(v_ursra_d, "ursra v3.2d, v0.2d, #63")
TV(v_urshr_d64, "urshr v3.2d, v0.2d, #64")
TV(v_srshr_d64, "srshr v3.2d, v0.2d, #64")
TV(v_shl_b, "shl v3.16b, v0.16b, #7")
TV(v_sli_h, "sli v3.8h, v0.8h, #5")
TV(v_sri_s, "sri v3.4s, v0.4s, #9")
TV(v_sri_d64, "sri v3.2d, v0.2d, #64")
TV(v_ushr_scalar64, "ushr d3, d0, #64")
TV(v_sshr_scalar64, "sshr d3, d0, #64")
TV(v_shl_scalar, "shl d3, d0, #63")
TV(v_sli_scalar, "sli d3, d0, #17")
TV(v_shrn_b, "shrn v3.8b, v0.8h, #5")
TV(v_shrn2_s, "shrn2 v3.4s, v0.2d, #32")
TV(v_rshrn_h, "rshrn v3.4h, v0.4s, #16")
TV(v_rshrn2_b, "rshrn2 v3.16b, v1.8h, #1")
TV(v_sshll_h, "sshll v3.8h, v0.8b, #3")
TV(v_ushll2_d, "ushll2 v3.2d, v0.4s, #31")
TV(v_sxtl_s, "sxtl v3.4s, v0.4h")
TV(v_uxtl2_h, "uxtl2 v3.8h, v1.16b")
// Three different.
TV(v_saddl_h, "saddl v3.8h, v0.8b, v1.8b")
TV(v_uaddl2_s, "uaddl2 v3.4s, v0.8h, v1.8h")
TV(v_saddw_d, "saddw v3.2d, v0.2d, v1.2s")
TV(v_uaddw2_h, "uaddw2 v3.8h, v0.8h, v1.16b")
TV(v_ssubl_s, "ssubl v3.4s, v0.4h, v1.4h")
TV(v_usubl2_d, "usubl2 v3.2d, v0.4s, v1.4s")
TV(v_ssubw2_h, "ssubw2 v3.8h, v0.8h, v1.16b")
TV(v_usubw_s, "usubw v3.4s, v0.4s, v1.4h")
TV(v_addhn_b, "addhn v3.8b, v0.8h, v1.8h")
TV(v_addhn2_s, "addhn2 v3.4s, v0.2d, v1.2d")
TV(v_raddhn_h, "raddhn v3.4h, v0.4s, v1.4s")
TV(v_subhn_s, "subhn v3.2s, v0.2d, v1.2d")
TV(v_rsubhn2_b, "rsubhn2 v3.16b, v0.8h, v1.8h")
TV(v_sabal_h, "sabal v3.8h, v0.8b, v1.8b")
TV(v_uabal2_s, "uabal2 v3.4s, v0.8h, v1.8h")
TV(v_sabdl_d, "sabdl v3.2d, v0.2s, v1.2s")
TV(v_uabdl2_h, "uabdl2 v3.8h, v0.16b, v1.16b")
TV(v_smlal_s, "smlal v3.4s, v0.4h, v1.4h")
TV(v_umlal2_d, "umlal2 v3.2d, v0.4s, v1.4s")
TV(v_smlsl_h, "smlsl v3.8h, v0.8b, v1.8b")
TV(v_umlsl_s, "umlsl v3.4s, v0.4h, v2.4h")
TV(v_smull_d, "smull v3.2d, v0.2s, v1.2s")
TV(v_umull2_h, "umull2 v3.8h, v0.16b, v1.16b")
TV(v_smull2_s, "smull2 v3.4s, v0.8h, v2.8h")
// Across lanes.
TV(v_saddlv_b, "saddlv h3, v0.16b")
TV(v_uaddlv_h, "uaddlv s3, v0.8h")
TV(v_uaddlv_s, "uaddlv d3, v1.4s")
TV(v_smaxv_b, "smaxv b3, v0.16b")
TV(v_umaxv_h, "umaxv h3, v0.4h")
TV(v_sminv_s, "sminv s3, v1.4s")
TV(v_uminv_b, "uminv b3, v0.8b")
TV(v_addv_b, "addv b3, v0.16b")
TV(v_addv_h, "addv h3, v1.8h")
TV(v_addv_s, "addv s3, v0.4s")
// Copies.
TV(v_dup_gen_b, "dup v3.16b, %w[a]")
TV(v_dup_gen_d, "dup v3.2d, %[b]")
TV(v_dup_gen_s, "dup v3.2s, %w[b]")
TV(v_dup_el_h, "dup v3.8h, v0.h[5]")
TV(v_dup_el_s, "dup v3.4s, v1.s[3]")
TV(v_dup_scalar_b, "mov b3, v0.b[11]")
TV(v_dup_scalar_d, "mov d3, v1.d[1]")
TV(v_ins_gen_b, "mov v3.b[9], %w[a]")
TV(v_ins_gen_d, "mov v3.d[0], %[b]")
TV(v_ins_el_s, "mov v3.s[2], v0.s[1]")
TV(v_ins_el_h, "mov v3.h[0], v1.h[7]")
TV(v_umov_h, "umov w9, v0.h[5]\nfmov d3, x9")
TV(v_umov_d, "mov x9, v1.d[1]\nmov v3.d[1], x9")
TV(v_umov_s, "mov w9, v0.s[3]\nmov v3.d[0], x9")
TV(v_smov_b, "smov x9, v0.b[3]\nmov v3.d[0], x9")
TV(v_smov_h_w, "smov w9, v1.h[6]\nmov v3.d[1], x9")
TV(v_smov_s, "smov x9, v0.s[2]\nmov v3.d[0], x9")
// Permutes, extract, table lookup.
TV(v_zip1_b, "zip1 v3.16b, v0.16b, v1.16b")
TV(v_zip2_h, "zip2 v3.8h, v0.8h, v1.8h")
TV(v_zip1_s2, "zip1 v3.2s, v0.2s, v1.2s")
TV(v_uzp1_s, "uzp1 v3.4s, v0.4s, v1.4s")
TV(v_uzp2_d, "uzp2 v3.2d, v0.2d, v1.2d")
TV(v_uzp2_b8, "uzp2 v3.8b, v0.8b, v1.8b")
TV(v_trn1_b8, "trn1 v3.8b, v0.8b, v1.8b")
TV(v_trn2_h4, "trn2 v3.4h, v0.4h, v1.4h")
TV(v_trn2_s, "trn2 v3.4s, v0.4s, v2.4s")
TV(v_ext_16, "ext v3.16b, v0.16b, v1.16b, #3")
TV(v_ext_8, "ext v3.8b, v0.8b, v1.8b, #5")
TV(v_tbl1, "movi v4.16b, #0x0f\nand v4.16b, v1.16b, v4.16b\ntbl v3.16b, {v0.16b}, v4.16b")
TV(v_tbl1_oob, "tbl v3.16b, {v0.16b}, v1.16b")
TV(v_tbl2, "movi v4.16b, #0x1f\nand v4.16b, v2.16b, v4.16b\ntbl v3.16b, {v0.16b, v1.16b}, v4.16b")
TV(v_tbl3, "movi v4.16b, #0x3f\nand v4.16b, v0.16b, v4.16b\ntbl v3.8b, {v0.16b, v1.16b, v2.16b}, v4.8b")
TV(v_tbl4, "movi v4.16b, #0x3f\nand v4.16b, v1.16b, v4.16b\ntbl v3.16b, {v0.16b, v1.16b, v2.16b, v3.16b}, v4.16b")
TV(v_tbx1, "movi v4.16b, #0x1f\nand v4.16b, v1.16b, v4.16b\ntbx v3.16b, {v0.16b}, v4.16b")
TV(v_tbx2_8, "tbx v3.8b, {v0.16b, v1.16b}, v2.8b")
// Modified immediates (combined with an input so the hash depends on it).
TV(v_movi_b, "movi v4.16b, #0xa5\neor v3.16b, v0.16b, v4.16b")
TV(v_movi_d, "movi v4.2d, #0xff00ff0000ffff00\neor v3.16b, v0.16b, v4.16b")
TV(v_movi_scalar_d, "movi d3, #0xff0000ff00ff00ff")
TV(v_movi_s_lsl, "movi v3.4s, #0x56, lsl #24")
TV(v_movi_s_msl, "movi v3.2s, #0x56, msl #16")
TV(v_mvni_h, "mvni v4.8h, #0x12, lsl #8\neor v3.16b, v0.16b, v4.16b")
TV(v_mvni_s_msl, "mvni v3.4s, #0x9a, msl #8")
TV(v_orr_imm_s, "orr v3.4s, #0x34, lsl #16")
TV(v_orr_imm_h, "orr v3.4h, #0x80")
TV(v_bic_imm_h, "bic v3.8h, #0xff")
TV(v_bic_imm_s2, "bic v3.2s, #0x80, lsl #24")
TV(v_fmov_vec_d, "fmov v4.2d, #-0.5\neor v3.16b, v1.16b, v4.16b")
TV(v_fmov_vec_s, "fmov v3.2s, #31.0")
// FMOV and bitwise scalar FP.
TV(f_fmov_s_w, "fmov s3, %w[a]")
TV(f_fmov_d_x, "fmov d3, %[b]")
TV(f_fmov_d1_x, "fmov v3.d[1], %[a]")
TV(f_fmov_w_s, "fmov w9, s1\nmov v3.d[0], x9")
TV(f_fmov_x_d1, "fmov x9, v0.d[1]\nmov v3.d[0], x9")
TV(f_fmov_ss, "fmov s3, s0")
TV(f_fmov_dd, "fmov d3, d1")
TV(f_fabs_s, "fabs s3, s0")
TV(f_fabs_d, "fabs d3, d1")
TV(f_fneg_s, "fneg s3, s1")
TV(f_fneg_d, "fneg d3, d0")
TV(f_fmov_imm_d, "fmov d3, #3.125")
TV(f_fmov_imm_s, "fmov s3, #-1.0")
TV(f_fcsel_s, "fcsel s3, s0, s1, eq")
TV(f_fcsel_d, "fcsel d3, d0, d1, lt")
TV(f_fcsel_d_hi, "fcsel d3, d1, d2, hi")
// SIMD&FP loads and stores on mem = {a, b, ~a, ~b}.
TV(m_ldr_b, "ldr b3, [%[m], #3]")
TV(m_ldr_h, "ldr h3, [%[m], #2]")
TV(m_ldr_s, "ldr s3, [%[m], #12]")
TV(m_ldr_q, "ldr q3, [%[m]]")
TV(m_ldur_d, "ldur d3, [%[m], #5]")
TV(m_ldr_q_reg, "mov x9, #1\nldr q3, [%[m], x9, lsl #4]")
TV(m_ldr_d_pre, "mov x9, %[m]\nldr d3, [x9, #8]!\nsub x9, x9, %[m]\nmov v3.d[1], x9")
TV(m_str_q_ldr, "str q1, [%[m]]\nldr q3, [%[m], #8]")
TV(m_str_s_post, "mov x9, %[m]\nstr s0, [x9], #4\nstr s1, [x9], #-2\nldr q3, [%[m]]\nmov x10, v3.d[1]\nadd x10, x10, x9\nmov v3.d[1], x10")
TV(m_stur_h, "stur h1, [%[m], #7]\nldr q3, [%[m]]")
TV(m_ldp_s, "ldp s3, s4, [%[m], #4]\nmov v3.s[1], v4.s[0]")
TV(m_ldp_q, "ldp q3, q4, [%[m]]\neor v3.16b, v3.16b, v4.16b")
TV(m_stp_d, "stp d1, d0, [%[m], #8]\nldr q3, [%[m]]")
TV(m_stp_q_pre, "mov x9, %[m]\nstp q0, q1, [x9, #0]!\nldp q3, q4, [%[m]]\nadd v3.2d, v3.2d, v4.2d")
TV(m_ld1_16b, "ld1 {v3.16b}, [%[m]]")
TV(m_ld1_2s, "ld1 {v3.2s}, [%[m]]")
TV(m_ld1_2regs, "ld1 {v3.8h, v4.8h}, [%[m]]\neor v3.16b, v3.16b, v4.16b")
TV(m_ld1_4regs, "ld1 {v4.8b, v5.8b, v6.8b, v7.8b}, [%[m]]\nmov v3.d[0], v4.d[0]\nmov v3.d[1], v7.d[0]")
TV(m_ld2_8b, "ld2 {v3.8b, v4.8b}, [%[m]]\nmov v3.d[1], v4.d[0]")
TV(m_ld2_4s, "ld2 {v3.4s, v4.4s}, [%[m]]\nadd v3.4s, v3.4s, v4.4s")
TV(m_ld3_8b, "ld3 {v3.8b, v4.8b, v5.8b}, [%[m]]\nmov v3.d[1], v5.d[0]\neor v3.8b, v3.8b, v4.8b")
TV(m_ld4_4h, "ld4 {v4.4h, v5.4h, v6.4h, v7.4h}, [%[m]]\nmov v3.d[0], v5.d[0]\nmov v3.d[1], v6.d[0]")
TV(m_ld1_lane, "ld1 {v3.s}[1], [%[m]]")
TV(m_ld2_lane, "ld2 {v3.h, v4.h}[5], [%[m]]\neor v3.16b, v3.16b, v4.16b")
TV(m_ld1r_h, "ld1r {v3.8h}, [%[m]]")
TV(m_ld2r_s, "ld2r {v3.2s, v4.2s}, [%[m]]\nmov v3.d[1], v4.d[0]")
TV(m_st1_2regs, "st1 {v0.16b, v1.16b}, [%[m]]\nldr q3, [%[m], #8]")
TV(m_st2_4s, "st2 {v0.4s, v1.4s}, [%[m]]\nldr q3, [%[m], #16]")
TV(m_st3_lane, "st3 {v0.b, v1.b, v2.b}[13], [%[m]]\nldr q3, [%[m]]")
TV(m_st4_8b, "st4 {v0.8b, v1.8b, v2.8b, v3.8b}, [%[m]]\nldr q3, [%[m], #8]")
TV(m_ld1_post_imm, "mov x9, %[m]\nld1 {v3.8h}, [x9], #16\nsub x9, x9, %[m]\nmov x10, v3.d[1]\neor x10, x10, x9\nmov v3.d[1], x10")
TV(m_ld1_post_reg, "mov x9, %[m]\nmov x10, #8\nld1 {v3.4h}, [x9], x10\nsub x9, x9, %[m]\nmov v3.d[1], x9")
TV(m_st1_lane_post, "mov x9, %[m]\nst1 {v1.d}[1], [x9], #8\nldr q3, [%[m]]\nsub x9, x9, %[m]\nmov x10, v3.d[1]\nadd x10, x10, x9\nmov v3.d[1], x10")
TV(m_ldr_lit_q, "ldr q3, 1f\nb 2f\n.balign 16\n1: .quad 0x0123456789abcdef, 0xfedcba9876543210\n2: eor v3.16b, v3.16b, v0.16b")

#define E(fn) {#fn, fn},
static const struct {
  const char* name;
  TestFn fn;
} kTests[] = {
    E(adds_x)
    E(adds_w)
    E(subs_x)
    E(subs_w)
    E(adds_imm_x)
    E(subs_imm_w)
    E(cmp_imm_x)
    E(cmn_imm_w)
    E(add_lsl_x)
    E(sub_asr_w)
    E(adds_lsr_x)
    E(subs_lsl_w)
    E(negs_x)
    E(add_sxtb_x)
    E(subs_uxth_x)
    E(adds_sxth_w)
    E(sub_sxtw_x)
    E(add_uxtx_x)
    E(cmp_uxtb_w)
    E(adcs_x)
    E(adcs_w)
    E(sbcs_x)
    E(sbcs_w)
    E(adc_x)
    E(ngc_w)
    E(ands_x)
    E(ands_w)
    E(bics_x)
    E(bics_w)
    E(orr_ror_x)
    E(eon_lsl_w)
    E(orn_asr_x)
    E(eor_ror_w)
    E(and_imm_x)
    E(ands_imm_w)
    E(eor_imm_w)
    E(orr_imm_x)
    E(tst_imm_x)
    E(ccmp_ne_x)
    E(ccmn_lt_w)
    E(ccmp_hi_imm_x)
    E(ccmn_vs_imm_w)
    E(ccmp_le_w)
    E(csel_ge_x)
    E(csinc_ls_w)
    E(csinv_mi_x)
    E(csneg_vc_w)
    E(cset_cc_x)
    E(csetm_gt_w)
    E(csel_eq_x)
    E(csel_pl_x)
    E(csel_cs_w)
    E(csel_vs_x)
    E(mul_x)
    E(mul_w)
    E(madd_x)
    E(msub_w)
    E(smull_x)
    E(umull_x)
    E(smaddl_x)
    E(umsubl_x)
    E(smulh_x)
    E(umulh_x)
    E(udiv_x)
    E(udiv_w)
    E(sdiv_x)
    E(sdiv_w)
    E(lslv_x)
    E(lsrv_w)
    E(asrv_x)
    E(asrv_w)
    E(rorv_x)
    E(rorv_w)
    E(asr_imm_w)
    E(lsl_imm_x)
    E(lsr_imm_w)
    E(sbfx_x)
    E(ubfx_w)
    E(bfi_x)
    E(bfxil_w)
    E(sbfiz_x)
    E(ubfiz_w)
    E(sxtb_x)
    E(sxth_w)
    E(uxtb_w)
    E(sxtw_x)
    E(extr_x)
    E(extr_w)
    E(ror_imm_x)
    E(movk_x)
    E(movk_w)
    E(movn_x)
    E(crc32b)
    E(crc32h)
    E(crc32w)
    E(crc32x)
    E(crc32cb)
    E(crc32ch)
    E(crc32cw)
    E(crc32cx)
    E(rbit_x)
    E(rbit_w)
    E(rev16_x)
    E(rev16_w)
    E(rev32_x)
    E(rev_x)
    E(rev_w)
    E(clz_x)
    E(clz_w)
    E(cls_x)
    E(cls_w)
    E(b_lt)
    E(b_hi)
    E(b_ge_w)
    E(b_le)
    E(b_vs)
    E(cbz_w)
    E(cbnz_x)
    E(tbz_63)
    E(tbnz_31)
    E(ldrsb_x)
    E(ldrsh_w)
    E(ldrsw_x)
    E(ldrb_w)
    E(ldurh_w)
    E(ldur_x)
    E(ldp_w)
    E(ldpsw_x)
    E(ldr_reg_sxtw)
    E(ldr_reg_lsl)
    E(strh_ldr)
    E(strb_pre)
    E(stp_post_w)
    E(stur_w)
    E(ldxr_stxr_x)
    E(ldaxrb_stlxrb)
    E(ldxrh_stxrh)
    E(ldxp_stxp_x)
    E(ldaxp_stlxp_w)
    E(stxr_no_reservation)
    E(stlrh_ldar)
    E(stlr_w_ldarb)
    E(ldapr_x)
    E(ldaprh_w)
    E(cas_x_hit)
    E(casal_w_try)
    E(casb_try)
    E(caslh_hit)
    E(casp_x)
    E(caspa_w_try)
    E(ldadd_x)
    E(ldaddal_w)
    E(ldclrb)
    E(ldeorh)
    E(ldset_x)
    E(ldsmax_w)
    E(ldsmin_x)
    E(ldsmaxb)
    E(ldumax_w)
    E(ldumin_x)
    E(lduminh)
    E(swp_x)
    E(swpalb)
    E(stadd_w)
    E(v_and)
    E(v_bic)
    E(v_orr)
    E(v_orn)
    E(v_eor)
    E(v_bsl)
    E(v_bit)
    E(v_bif)
    E(v_mov)
    E(v_add_b)
    E(v_add_h)
    E(v_add_s)
    E(v_add_d)
    E(v_add_scalar)
    E(v_sub_s)
    E(v_sub_scalar)
    E(v_mul_h)
    E(v_mul_s)
    E(v_mla_b)
    E(v_mls_s)
    E(v_cmeq_b)
    E(v_cmtst_h)
    E(v_cmgt_s)
    E(v_cmhi_d)
    E(v_cmge_b)
    E(v_cmhs_b)
    E(v_cmeq_scalar)
    E(v_cmgt_scalar)
    E(v_sshl_b)
    E(v_ushl_d)
    E(v_sshl_s)
    E(v_ushl_scalar)
    E(v_smax_b)
    E(v_umax_h)
    E(v_smin_s)
    E(v_umin_b)
    E(v_smaxp_b)
    E(v_umaxp_s)
    E(v_sminp_h)
    E(v_uminp_b)
    E(v_addp_d)
    E(v_addp_s)
    E(v_addp_scalar)
    E(v_sabd_b)
    E(v_uabd_s)
    E(v_saba_h)
    E(v_uaba_b)
    E(v_shadd_b)
    E(v_uhadd_h)
    E(v_srhadd_s)
    E(v_urhadd_b)
    E(v_shsub_h)
    E(v_uhsub_s)
    E(v_sqadd_b)
    E(v_uqadd_h)
    E(v_sqsub_s)
    E(v_uqsub_d)
    E(v_sqadd_scalar)
    E(v_uqsub_scalar)
    E(v_rev64_b)
    E(v_rev64_h)
    E(v_rev64_s)
    E(v_rev32_b)
    E(v_rev32_h)
    E(v_rev16_b)
    E(v_saddlp_b)
    E(v_saddlp_h)
    E(v_uaddlp_s)
    E(v_sadalp_h)
    E(v_uadalp_b)
    E(v_cls_b)
    E(v_cls_s)
    E(v_clz_h)
    E(v_clz_s)
    E(v_cnt)
    E(v_not)
    E(v_rbit)
    E(v_cmgt0_b)
    E(v_cmge0_h)
    E(v_cmeq0_s)
    E(v_cmle0_d)
    E(v_cmlt0_b)
    E(v_cmeq0_scalar)
    E(v_abs_h)
    E(v_abs_scalar)
    E(v_neg_s)
    E(v_neg_scalar)
    E(v_xtn_b)
    E(v_xtn2_h)
    E(v_xtn_s)
    E(v_shll_h)
    E(v_shll2_d)
    E(v_sshr_b)
    E(v_ushr_h)
    E(v_ssra_s)
    E(v_usra_d)
    E(v_srshr_b)
    E(v_urshr_h)
    E(v_srsra_s)
    E(v_ursra_d)
    E(v_urshr_d64)
    E(v_srshr_d64)
    E(v_shl_b)
    E(v_sli_h)
    E(v_sri_s)
    E(v_sri_d64)
    E(v_ushr_scalar64)
    E(v_sshr_scalar64)
    E(v_shl_scalar)
    E(v_sli_scalar)
    E(v_shrn_b)
    E(v_shrn2_s)
    E(v_rshrn_h)
    E(v_rshrn2_b)
    E(v_sshll_h)
    E(v_ushll2_d)
    E(v_sxtl_s)
    E(v_uxtl2_h)
    E(v_saddl_h)
    E(v_uaddl2_s)
    E(v_saddw_d)
    E(v_uaddw2_h)
    E(v_ssubl_s)
    E(v_usubl2_d)
    E(v_ssubw2_h)
    E(v_usubw_s)
    E(v_addhn_b)
    E(v_addhn2_s)
    E(v_raddhn_h)
    E(v_subhn_s)
    E(v_rsubhn2_b)
    E(v_sabal_h)
    E(v_uabal2_s)
    E(v_sabdl_d)
    E(v_uabdl2_h)
    E(v_smlal_s)
    E(v_umlal2_d)
    E(v_smlsl_h)
    E(v_umlsl_s)
    E(v_smull_d)
    E(v_umull2_h)
    E(v_smull2_s)
    E(v_saddlv_b)
    E(v_uaddlv_h)
    E(v_uaddlv_s)
    E(v_smaxv_b)
    E(v_umaxv_h)
    E(v_sminv_s)
    E(v_uminv_b)
    E(v_addv_b)
    E(v_addv_h)
    E(v_addv_s)
    E(v_dup_gen_b)
    E(v_dup_gen_d)
    E(v_dup_gen_s)
    E(v_dup_el_h)
    E(v_dup_el_s)
    E(v_dup_scalar_b)
    E(v_dup_scalar_d)
    E(v_ins_gen_b)
    E(v_ins_gen_d)
    E(v_ins_el_s)
    E(v_ins_el_h)
    E(v_umov_h)
    E(v_umov_d)
    E(v_umov_s)
    E(v_smov_b)
    E(v_smov_h_w)
    E(v_smov_s)
    E(v_zip1_b)
    E(v_zip2_h)
    E(v_zip1_s2)
    E(v_uzp1_s)
    E(v_uzp2_d)
    E(v_uzp2_b8)
    E(v_trn1_b8)
    E(v_trn2_h4)
    E(v_trn2_s)
    E(v_ext_16)
    E(v_ext_8)
    E(v_tbl1)
    E(v_tbl1_oob)
    E(v_tbl2)
    E(v_tbl3)
    E(v_tbl4)
    E(v_tbx1)
    E(v_tbx2_8)
    E(v_movi_b)
    E(v_movi_d)
    E(v_movi_scalar_d)
    E(v_movi_s_lsl)
    E(v_movi_s_msl)
    E(v_mvni_h)
    E(v_mvni_s_msl)
    E(v_orr_imm_s)
    E(v_orr_imm_h)
    E(v_bic_imm_h)
    E(v_bic_imm_s2)
    E(v_fmov_vec_d)
    E(v_fmov_vec_s)
    E(f_fmov_s_w)
    E(f_fmov_d_x)
    E(f_fmov_d1_x)
    E(f_fmov_w_s)
    E(f_fmov_x_d1)
    E(f_fmov_ss)
    E(f_fmov_dd)
    E(f_fabs_s)
    E(f_fabs_d)
    E(f_fneg_s)
    E(f_fneg_d)
    E(f_fmov_imm_d)
    E(f_fmov_imm_s)
    E(f_fcsel_s)
    E(f_fcsel_d)
    E(f_fcsel_d_hi)
    E(m_ldr_b)
    E(m_ldr_h)
    E(m_ldr_s)
    E(m_ldr_q)
    E(m_ldur_d)
    E(m_ldr_q_reg)
    E(m_ldr_d_pre)
    E(m_str_q_ldr)
    E(m_str_s_post)
    E(m_stur_h)
    E(m_ldp_s)
    E(m_ldp_q)
    E(m_stp_d)
    E(m_stp_q_pre)
    E(m_ld1_16b)
    E(m_ld1_2s)
    E(m_ld1_2regs)
    E(m_ld1_4regs)
    E(m_ld2_8b)
    E(m_ld2_4s)
    E(m_ld3_8b)
    E(m_ld4_4h)
    E(m_ld1_lane)
    E(m_ld2_lane)
    E(m_ld1r_h)
    E(m_ld2r_s)
    E(m_st1_2regs)
    E(m_st2_4s)
    E(m_st3_lane)
    E(m_st4_8b)
    E(m_ld1_post_imm)
    E(m_ld1_post_reg)
    E(m_st1_lane_post)
    E(m_ldr_lit_q)
};

__attribute__((noreturn, used)) void c_start(long* sp) {
  long argc = sp[0];
  int verbose = argc > 1;
  for (u64 t = 0; t < sizeof(kTests) / sizeof(kTests[0]); t++) {
    u64 hash = 0xcbf29ce484222325;  // FNV-1a
    for (u64 i = 0; i < sizeof(kValues) / sizeof(kValues[0]); i++) {
      for (u64 j = 0; j < sizeof(kValues) / sizeof(kValues[0]); j++) {
        for (u64 k = 0; k < sizeof(kFlags) / sizeof(kFlags[0]); k++) {
          u64 res, flags;
          kTests[t].fn(kValues[i], kValues[j], kFlags[k], &res, &flags);
          u64 words[2] = {res, flags};
          for (int w = 0; w < 2; w++) {
            for (int byte = 0; byte < 8; byte++) {
              hash = (hash ^ ((words[w] >> (8 * byte)) & 0xff)) * 0x100000001b3;
            }
          }
          if (verbose) {
            put_str(kTests[t].name);
            put_char(' ');
            put_hex(kValues[i]);
            put_char(' ');
            put_hex(kValues[j]);
            put_char(' ');
            put_hex(kFlags[k]);
            put_str(" -> ");
            put_hex(res);
            put_char(' ');
            put_hex(flags);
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
