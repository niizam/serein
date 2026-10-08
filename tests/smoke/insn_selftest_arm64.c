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
