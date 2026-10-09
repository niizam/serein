// Integer SIMD templates of the ARM64 lite translator (docs/jit.md, M8):
// bit-exact SSE sequences for permutes and common lane operations. Semantics
// as in the interpreter (interpreter_simd.cc); anything else returns false.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>

#include "berberis/base/checks.h"
#include "berberis/guest_state/guest_state.h"
#include "berberis/lite_translator/arm64/lite_translator.h"
#include "berberis/runtime_primitives/platform.h"

namespace berberis::arm64 {

namespace {

using Assembler = LiteTranslator::Assembler;
using Operand = LiteTranslator::Operand;
using XMMRegister = Assembler::XMMRegister;


// Where each result byte comes from: a byte of Vn, Vm or Vd, or zero.
enum Source : uint8_t { kN, kM, kD, kZero };
struct ByteSource {
  Source reg = kZero;
  uint8_t byte = 0;
};
using ByteMap = std::array<ByteSource, 16>;

// The byte permutation an instruction performs, if it is one.
std::optional<ByteMap> PermuteByteMap(const SimdArgs& args) {
  ByteMap map{};
  const unsigned e = 1u << args.size;  // element bytes
  const unsigned width = args.q ? 16 : 8;
  const unsigned elements = width / e;
  auto set_element = [&](unsigned out, Source reg, unsigned in) {
    for (unsigned b = 0; b < e; b++) {
      map[out * e + b] = {reg, static_cast<uint8_t>(in * e + b)};
    }
  };
  if (args.scalar) {
    return std::nullopt;
  }
  switch (args.op) {
    case VecOp::kZip1:
    case VecOp::kZip2: {
      unsigned base = args.op == VecOp::kZip2 ? elements / 2 : 0;
      for (unsigned i = 0; i < elements / 2; i++) {
        set_element(2 * i, kN, base + i);
        set_element(2 * i + 1, kM, base + i);
      }
      return map;
    }
    case VecOp::kUzp1:
    case VecOp::kUzp2: {
      unsigned odd = args.op == VecOp::kUzp2 ? 1 : 0;
      for (unsigned i = 0; i < elements; i++) {
        unsigned j = 2 * i + odd;
        j < elements ? set_element(i, kN, j) : set_element(i, kM, j - elements);
      }
      return map;
    }
    case VecOp::kTrn1:
    case VecOp::kTrn2: {
      unsigned odd = args.op == VecOp::kTrn2 ? 1 : 0;
      for (unsigned i = 0; i < elements / 2; i++) {
        set_element(2 * i, kN, 2 * i + odd);
        set_element(2 * i + 1, kM, 2 * i + odd);
      }
      return map;
    }
    case VecOp::kExt:
      for (unsigned i = 0; i < width; i++) {
        unsigned j = i + args.imm;
        map[i] = j < width ? ByteSource{kN, static_cast<uint8_t>(j)}
                           : ByteSource{kM, static_cast<uint8_t>(j - width)};
      }
      return map;
    case VecOp::kRev64:
    case VecOp::kRev32:
    case VecOp::kRev16: {
      unsigned container = args.op == VecOp::kRev64 ? 8 : args.op == VecOp::kRev32 ? 4 : 2;
      if (e >= container) {
        return std::nullopt;
      }
      for (unsigned i = 0; i < elements; i++) {
        set_element(i, kN, i ^ (container / e - 1));
      }
      return map;
    }
    case VecOp::kDupElement:
      for (unsigned i = 0; i < elements; i++) {
        set_element(i, kN, args.imm);
      }
      return map;
    case VecOp::kXtn: {
      // size: the narrow element size; the "2" form writes the upper half
      // and keeps the lower one.
      unsigned out_base = args.q ? 8 : 0;
      for (unsigned i = 0; i < 8 / e; i++) {
        for (unsigned b = 0; b < e; b++) {
          map[out_base + i * e + b] = {kN, static_cast<uint8_t>(i * 2 * e + b)};
        }
      }
      if (args.q) {
        for (unsigned b = 0; b < 8; b++) {
          map[b] = {kD, static_cast<uint8_t>(b)};
        }
      }
      return map;
    }
    default:
      return std::nullopt;
  }
}

// 16-byte aligned pshufb masks, kept for the life of the translation.
const uint8_t* NewMask(const ByteMap& map, Source reg) {
  void* p = aligned_alloc(16, 16);
  CHECK(p);
  auto* mask = static_cast<uint8_t*>(p);
  for (unsigned i = 0; i < 16; i++) {
    mask[i] = map[i].reg == reg ? map[i].byte : 0x80;  // 0x80: zero
  }
  return mask;
}

}  // namespace

bool LiteTranslator::TrySimdPermute(const SimdArgs& args) {
  if (!host_platform::kHasSSSE3) {
    return false;
  }
  std::optional<ByteMap> map = PermuteByteMap(args);
  if (!map) {
    return false;
  }
  // result = OR over the sources of pshufb(source, its mask). Masks are
  // complete (bytes not from a source are zeroed), so the result needs no
  // further clearing for 64-bit forms.
  bool first = true;
  for (Source reg : {kN, kM, kD}) {
    bool used = false;
    for (const ByteSource& b : *map) {
      used |= b.reg == reg;
    }
    if (!used) {
      continue;
    }
    uint8_t vreg = reg == kN ? args.rn : reg == kM ? args.rm : args.rd;
    XMMRegister x = first ? as_.xmm0 : as_.xmm1;
    LoadV(x, vreg);
    as_.Movq(as_.rax, reinterpret_cast<int64_t>(NewMask(*map, reg)));
    as_.Pshufb(x, {.base = as_.rax});
    if (!first) {
      as_.Por(as_.xmm0, as_.xmm1);
    }
    first = false;
  }
  if (first) {  // no source: all zero
    as_.Pxor(as_.xmm0, as_.xmm0);
  }
  StoreV(args.rd, as_.xmm0);
  return true;
}

namespace {

// All-ones in every lane.
void Ones(Assembler& as, XMMRegister x) {
  as.Pcmpeqd(x, x);
}

// x ^= the sign bit of every lane (for unsigned compares with pcmpgt).
void FlipSigns(Assembler& as, XMMRegister x, uint8_t size, XMMRegister tmp) {
  if (size == 0) {
    as.Movq(as.rax, static_cast<int64_t>(0x8080808080808080ULL));
    as.Movq(tmp, as.rax);
    as.Punpcklqdq(tmp, tmp);
  } else {
    Ones(as, tmp);
    size == 1 ? as.Psllw(tmp, int8_t{15}) : size == 2 ? as.Pslld(tmp, int8_t{31})
                                                      : as.Psllq(tmp, int8_t{63});
  }
  as.Pxor(x, tmp);
}

void CmpEq(Assembler& as, uint8_t size, XMMRegister a, XMMRegister b) {
  size == 0   ? as.Pcmpeqb(a, b)
  : size == 1 ? as.Pcmpeqw(a, b)
  : size == 2 ? as.Pcmpeqd(a, b)
              : as.Pcmpeqq(a, b);
}

// a = (a > b) per signed lane.
void CmpGt(Assembler& as, uint8_t size, XMMRegister a, XMMRegister b) {
  size == 0   ? as.Pcmpgtb(a, b)
  : size == 1 ? as.Pcmpgtw(a, b)
  : size == 2 ? as.Pcmpgtd(a, b)
              : as.Pcmpgtq(a, b);
}

}  // namespace

bool LiteTranslator::TrySimdIntLane(const SimdArgs& args) {
  if (!host_platform::kHasSSE4_2 || !host_platform::kHasSSSE3) {
    return false;
  }
  const uint8_t size = args.size;
  // Scalar forms exist for D-sized lanes of compares and shifts.
  if (args.scalar && size != 3) {
    return false;
  }
  if (!args.scalar && !args.q && size == 3) {
    return false;  // reserved
  }
  XMMRegister n = as_.xmm0, m = as_.xmm1, t = as_.xmm2;
  auto load_nm = [&] {
    LoadV(n, args.rn);
    LoadV(m, args.rm);
  };
  switch (args.op) {
    case VecOp::kSmax:
    case VecOp::kSmin:
    case VecOp::kUmax:
    case VecOp::kUmin: {
      if (size == 3) {
        return false;
      }
      load_nm();
      bool max = args.op == VecOp::kSmax || args.op == VecOp::kUmax;
      bool sgn = args.op == VecOp::kSmax || args.op == VecOp::kSmin;
      if (max) {
        sgn ? (size == 0 ? as_.Pmaxsb(n, m) : size == 1 ? as_.Pmaxsw(n, m) : as_.Pmaxsd(n, m))
            : (size == 0 ? as_.Pmaxub(n, m) : size == 1 ? as_.Pmaxuw(n, m) : as_.Pmaxud(n, m));
      } else {
        sgn ? (size == 0 ? as_.Pminsb(n, m) : size == 1 ? as_.Pminsw(n, m) : as_.Pminsd(n, m))
            : (size == 0 ? as_.Pminub(n, m) : size == 1 ? as_.Pminuw(n, m) : as_.Pminud(n, m));
      }
      break;
    }
    case VecOp::kCmeq:
      load_nm();
      CmpEq(as_, size, n, m);
      break;
    case VecOp::kCmgt:  // n > m
      load_nm();
      CmpGt(as_, size, n, m);
      break;
    case VecOp::kCmge:  // NOT(m > n)
      load_nm();
      CmpGt(as_, size, m, n);
      Ones(as_, t);
      as_.Pxor(m, t);
      as_.Movdqa(n, m);
      break;
    case VecOp::kCmhi:  // n >u m
    case VecOp::kCmhs:  // NOT(m >u n)
      load_nm();
      FlipSigns(as_, n, size, t);
      FlipSigns(as_, m, size, t);
      if (args.op == VecOp::kCmhi) {
        CmpGt(as_, size, n, m);
      } else {
        CmpGt(as_, size, m, n);
        Ones(as_, t);
        as_.Pxor(m, t);
        as_.Movdqa(n, m);
      }
      break;
    case VecOp::kCmtst:  // (n AND m) != 0
      load_nm();
      as_.Pand(n, m);
      as_.Pxor(t, t);
      CmpEq(as_, size, n, t);
      Ones(as_, t);
      as_.Pxor(n, t);
      break;
    case VecOp::kCmeq0:
    case VecOp::kCmgt0:
    case VecOp::kCmge0:
    case VecOp::kCmle0:
    case VecOp::kCmlt0: {
      LoadV(n, args.rn);
      as_.Pxor(m, m);
      bool invert = false;
      switch (args.op) {
        case VecOp::kCmeq0:
          CmpEq(as_, size, n, m);
          break;
        case VecOp::kCmgt0:  // n > 0
          CmpGt(as_, size, n, m);
          break;
        case VecOp::kCmle0:  // NOT(n > 0)
          CmpGt(as_, size, n, m);
          invert = true;
          break;
        case VecOp::kCmlt0:  // 0 > n
          CmpGt(as_, size, m, n);
          as_.Movdqa(n, m);
          break;
        default:  // kCmge0: NOT(0 > n)
          CmpGt(as_, size, m, n);
          as_.Movdqa(n, m);
          invert = true;
          break;
      }
      if (invert) {
        Ones(as_, t);
        as_.Pxor(n, t);
      }
      break;
    }
    case VecOp::kUshr:
    case VecOp::kSshr:
    case VecOp::kShl: {
      // Counts of at least the lane width give 0 (logical) or the sign
      // (arithmetic) on x86, as on Arm.
      if (size == 0 || (args.op == VecOp::kSshr && size == 3)) {
        return false;
      }
      LoadV(n, args.rn);
      auto sh = static_cast<int8_t>(args.imm);
      switch (args.op) {
        case VecOp::kUshr:
          size == 1 ? as_.Psrlw(n, sh) : size == 2 ? as_.Psrld(n, sh) : as_.Psrlq(n, sh);
          break;
        case VecOp::kSshr:
          size == 1 ? as_.Psraw(n, sh) : as_.Psrad(n, sh);
          break;
        default:
          size == 1 ? as_.Psllw(n, sh) : size == 2 ? as_.Pslld(n, sh) : as_.Psllq(n, sh);
          break;
      }
      break;
    }
    case VecOp::kMul:
      if (args.indexed || (size != 1 && size != 2)) {
        return false;
      }
      load_nm();
      size == 1 ? as_.Pmullw(n, m) : as_.Pmulld(n, m);
      break;
    case VecOp::kNot:
      LoadV(n, args.rn);
      Ones(as_, t);
      as_.Pxor(n, t);
      break;
    case VecOp::kOrn:  // n OR NOT m
      load_nm();
      Ones(as_, t);
      as_.Pxor(m, t);
      as_.Por(n, m);
      break;
    case VecOp::kBsl:  // m ^ ((m ^ n) & d)
    case VecOp::kBit:  // d ^ ((d ^ n) & m)
    case VecOp::kBif:  // d ^ ((d ^ n) & ~m)
      load_nm();
      LoadV(t, args.rd);
      if (args.op == VecOp::kBsl) {
        as_.Pxor(n, m);
        as_.Pand(n, t);
        as_.Pxor(n, m);
      } else {
        as_.Pxor(n, t);  // d ^ n
        if (args.op == VecOp::kBit) {
          as_.Pand(n, m);
        } else {
          as_.Pandn(m, n);  // m = ~m & (d ^ n)
          as_.Movdqa(n, m);
        }
        as_.Pxor(n, t);
      }
      break;
    case VecOp::kAbs:
    case VecOp::kNeg:
      if (size == 3 && args.op == VecOp::kAbs) {
        return false;
      }
      LoadV(m, args.rn);
      as_.Pxor(n, n);
      size == 0   ? as_.Psubb(n, m)
      : size == 1 ? as_.Psubw(n, m)
      : size == 2 ? as_.Psubd(n, m)
                  : as_.Psubq(n, m);
      if (args.op == VecOp::kAbs) {  // max(x, -x); INT_MIN stays INT_MIN, as on Arm
        size == 0 ? as_.Pmaxsb(n, m) : size == 1 ? as_.Pmaxsw(n, m) : as_.Pmaxsd(n, m);
      }
      break;
    case VecOp::kAddp:
      if (args.scalar || size == 0) {
        return false;
      }
      load_nm();
      if (size == 3) {  // q only: [n0 + n1, m0 + m1]
        as_.Movdqa(t, n);
        as_.Punpcklqdq(n, m);
        as_.Punpckhqdq(t, m);
        as_.Paddq(n, t);
      } else {
        if (!args.q) {
          as_.Punpcklqdq(n, m);  // m:n of the low halves
          as_.Movdqa(m, n);
        }
        size == 1 ? as_.Phaddw(n, m) : as_.Phaddd(n, m);
      }
      break;
    default:
      return false;
  }
  StoreVResult(n, args);
  return true;
}

bool LiteTranslator::TrySimdWiden(const SimdArgs& args) {
  if (!host_platform::kHasSSE4_1 || args.scalar || args.indexed) {
    return false;
  }
  const uint8_t size = args.size;  // narrow lane size
  if (size > 2) {
    return false;
  }
  bool is_signed;
  switch (args.op) {
    case VecOp::kSshll:
    case VecOp::kSmull:
    case VecOp::kSmlal:
    case VecOp::kSmlsl:
    case VecOp::kSaddl:
    case VecOp::kSsubl:
    case VecOp::kSaddw:
    case VecOp::kSsubw:
      is_signed = true;
      break;
    case VecOp::kUshll:
    case VecOp::kUmull:
    case VecOp::kUmlal:
    case VecOp::kUmlsl:
    case VecOp::kUaddl:
    case VecOp::kUsubl:
    case VecOp::kUaddw:
    case VecOp::kUsubw:
      is_signed = false;
      break;
    default:
      return false;
  }
  bool multiply = args.op == VecOp::kSmull || args.op == VecOp::kUmull ||
                  args.op == VecOp::kSmlal || args.op == VecOp::kUmlal ||
                  args.op == VecOp::kSmlsl || args.op == VecOp::kUmlsl;
  if (multiply && size == 2 && is_signed) {
    return false;  // needs pmuldq
  }
  const int32_t half = args.q ? 8 : 0;  // the "2" forms use the upper half
  auto widen = [&](XMMRegister x, uint8_t vreg) {
    Operand src = VMem(vreg, half);
    if (is_signed) {
      size == 0 ? as_.Pmovsxbw(x, src) : size == 1 ? as_.Pmovsxwd(x, src) : as_.Pmovsxdq(x, src);
    } else {
      size == 0 ? as_.Pmovzxbw(x, src) : size == 1 ? as_.Pmovzxwd(x, src) : as_.Pmovzxdq(x, src);
    }
  };
  auto add = [&](XMMRegister a, XMMRegister b) {
    size == 0 ? as_.Paddw(a, b) : size == 1 ? as_.Paddd(a, b) : as_.Paddq(a, b);
  };
  auto sub = [&](XMMRegister a, XMMRegister b) {
    size == 0 ? as_.Psubw(a, b) : size == 1 ? as_.Psubd(a, b) : as_.Psubq(a, b);
  };
  XMMRegister n = as_.xmm0, m = as_.xmm1, d = as_.xmm2;
  switch (args.op) {
    case VecOp::kSshll:
    case VecOp::kUshll: {
      widen(n, args.rn);
      auto sh = static_cast<int8_t>(args.imm);
      if (sh) {
        size == 0 ? as_.Psllw(n, sh) : size == 1 ? as_.Pslld(n, sh) : as_.Psllq(n, sh);
      }
      StoreV(args.rd, n);
      return true;
    }
    case VecOp::kSaddw:
    case VecOp::kUaddw:
    case VecOp::kSsubw:
    case VecOp::kUsubw:
      LoadV(n, args.rn);
      widen(m, args.rm);
      (args.op == VecOp::kSaddw || args.op == VecOp::kUaddw) ? add(n, m) : sub(n, m);
      StoreV(args.rd, n);
      return true;
    default:
      break;
  }
  widen(n, args.rn);
  widen(m, args.rm);
  if (multiply) {
    size == 0 ? as_.Pmullw(n, m) : size == 1 ? as_.Pmulld(n, m) : as_.Pmuludq(n, m);
  } else if (args.op == VecOp::kSaddl || args.op == VecOp::kUaddl) {
    add(n, m);
  } else {
    sub(n, m);
  }
  if (args.op == VecOp::kSmlal || args.op == VecOp::kUmlal) {
    LoadV(d, args.rd);
    add(d, n);
    n = d;
  } else if (args.op == VecOp::kSmlsl || args.op == VecOp::kUmlsl) {
    LoadV(d, args.rd);
    sub(d, n);
    n = d;
  }
  StoreV(args.rd, n);
  return true;
}

bool LiteTranslator::TrySimdTable(const SimdArgs& args) {
  if ((args.op != VecOp::kTbl && args.op != VecOp::kTbx) || !host_platform::kHasSSSE3) {
    return false;
  }
  const unsigned tables = args.imm;  // 1..4 registers from rn
  XMMRegister idx = as_.xmm0, acc = as_.xmm1, t = as_.xmm2, x = as_.xmm3, c = as_.xmm4;
  LoadV(idx, args.rm);
  as_.Pxor(acc, acc);
  // c = 0x70 in every byte.
  as_.Movq(as_.rax, static_cast<int64_t>(0x7070707070707070ULL));
  as_.Movq(c, as_.rax);
  as_.Punpcklqdq(c, c);
  for (unsigned k = 0; k < tables; k++) {
    as_.Movdqa(x, idx);
    if (k) {
      // x -= 16 * k (bytes; wraps for smaller indices, which then saturate).
      as_.Movq(as_.rax, static_cast<int64_t>(0x0101010101010101ULL * (16 * k)));
      as_.Movq(t, as_.rax);
      as_.Punpcklqdq(t, t);
      as_.Psubb(x, t);
    }
    // In range (0..15): bit 7 clear, low four bits kept; otherwise bit 7 set,
    // which pshufb turns into zero.
    as_.Paddusb(x, c);
    LoadV(t, static_cast<uint8_t>((args.rn + k) % 32));
    as_.Pshufb(t, x);
    as_.Por(acc, t);
  }
  if (args.op == VecOp::kTbx) {
    // Out-of-range indices (>= 16 * tables) keep Vd's byte: mask = idx > limit.
    as_.Movq(as_.rax, static_cast<int64_t>(0x0101010101010101ULL * (16 * tables - 1)));
    as_.Movq(t, as_.rax);
    as_.Punpcklqdq(t, t);          // t = limit
    as_.Movdqa(x, idx);
    as_.Pmaxub(x, t);              // max(idx, limit)
    as_.Pcmpeqb(x, t);             // in range: idx <= limit
    LoadV(c, args.rd);
    as_.Pandn(x, c);               // Vd bytes where out of range
    as_.Por(acc, x);
  }
  StoreVResult(acc, args);
  return true;
}

}  // namespace berberis::arm64
