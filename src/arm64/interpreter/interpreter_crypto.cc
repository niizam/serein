// A64 interpreter: cryptographic extension (FEAT_AES, FEAT_SHA1, FEAT_SHA256).
//
// Written from the Arm Architecture Reference Manual (DDI 0487): the
// instruction descriptions in chapter C7 and the shared pseudocode
// (AESSubBytes, AESShiftRows, AESMixColumns and inverses, SHAchoose,
// SHAparity, SHAmajority, SHA256hash). The AES S-box is computed from its
// definition (multiplicative inverse in GF(2^8) followed by the affine map).
// Clean-room: see docs/clean-room.md.

#include <array>
#include <cstdint>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_state.h"

#include "interpreter_impl.h"

namespace berberis::arm64 {

namespace {

using U128 = __uint128_t;
using State = std::array<uint8_t, 16>;  // byte i = bits [8i+7:8i]

State ToBytes(U128 v) {
  State s;
  for (int i = 0; i < 16; i++) {
    s[i] = static_cast<uint8_t>(v >> (8 * i));
  }
  return s;
}

U128 FromBytes(const State& s) {
  U128 v = 0;
  for (int i = 15; i >= 0; i--) {
    v = (v << 8) | s[i];
  }
  return v;
}

// Multiplication in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1.
uint8_t GfMul(uint8_t a, uint8_t b) {
  uint8_t result = 0;
  while (b) {
    if (b & 1) {
      result ^= a;
    }
    a = static_cast<uint8_t>((a << 1) ^ ((a & 0x80) ? 0x1b : 0));
    b >>= 1;
  }
  return result;
}

struct SBoxes {
  uint8_t forward[256];
  uint8_t inverse[256];

  SBoxes() {
    for (int x = 0; x < 256; x++) {
      // Inverse by exponentiation: x^254 (0 maps to 0).
      uint8_t inv = 1;
      uint8_t base = static_cast<uint8_t>(x);
      for (int e = 254; e; e >>= 1) {
        if (e & 1) {
          inv = GfMul(inv, base);
        }
        base = GfMul(base, base);
      }
      if (x == 0) {
        inv = 0;
      }
      // Affine map: b ^ rotl(b,1) ^ rotl(b,2) ^ rotl(b,3) ^ rotl(b,4) ^ 0x63.
      auto rotl = [](uint8_t b, int k) { return static_cast<uint8_t>((b << k) | (b >> (8 - k))); };
      uint8_t s = inv ^ rotl(inv, 1) ^ rotl(inv, 2) ^ rotl(inv, 3) ^ rotl(inv, 4) ^ 0x63;
      forward[x] = s;
      inverse[s] = static_cast<uint8_t>(x);
    }
  }
};

const SBoxes& GetSBoxes() {
  static const SBoxes boxes;
  return boxes;
}

// The state is column-major: byte r + 4c is row r, column c.
State ShiftRows(const State& in, bool inverse) {
  State out;
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 4; c++) {
      int src = inverse ? (c - r + 4) % 4 : (c + r) % 4;
      out[r + 4 * c] = in[r + 4 * src];
    }
  }
  return out;
}

State SubBytes(const State& in, bool inverse) {
  const SBoxes& boxes = GetSBoxes();
  State out;
  for (int i = 0; i < 16; i++) {
    out[i] = inverse ? boxes.inverse[in[i]] : boxes.forward[in[i]];
  }
  return out;
}

State MixColumns(const State& in, bool inverse) {
  static constexpr uint8_t kForward[4] = {2, 3, 1, 1};
  static constexpr uint8_t kInverse[4] = {14, 11, 13, 9};
  const uint8_t* k = inverse ? kInverse : kForward;
  State out;
  for (int c = 0; c < 4; c++) {
    for (int r = 0; r < 4; r++) {
      uint8_t acc = 0;
      for (int j = 0; j < 4; j++) {
        acc ^= GfMul(k[(j - r + 4) % 4], in[j + 4 * c]);
      }
      out[r + 4 * c] = acc;
    }
  }
  return out;
}

uint32_t Rol(uint32_t x, unsigned k) {
  return (x << k) | (x >> (32 - k));
}

uint32_t Ror(uint32_t x, unsigned k) {
  return (x >> k) | (x << (32 - k));
}

uint32_t Elem(U128 v, unsigned e) {
  return static_cast<uint32_t>(v >> (32 * e));
}

U128 SetElem(U128 v, unsigned e, uint32_t x) {
  U128 mask = static_cast<U128>(0xffffffff) << (32 * e);
  return (v & ~mask) | (static_cast<U128>(x) << (32 * e));
}

uint32_t ShaChoose(uint32_t x, uint32_t y, uint32_t z) {
  return ((y ^ z) & x) ^ z;
}

uint32_t ShaParity(uint32_t x, uint32_t y, uint32_t z) {
  return x ^ y ^ z;
}

uint32_t ShaMajority(uint32_t x, uint32_t y, uint32_t z) {
  return (x & y) | ((x | y) & z);
}

// SHA1C/SHA1P/SHA1M: four rounds on X = Vd (a, b, c, d), Y = e.
U128 Sha1Rounds(VecOp op, U128 x, uint32_t y, U128 w) {
  for (unsigned e = 0; e < 4; e++) {
    uint32_t b = Elem(x, 1), c = Elem(x, 2), d = Elem(x, 3);
    uint32_t t = op == VecOp::kSha1c ? ShaChoose(b, c, d)
                                     : (op == VecOp::kSha1p ? ShaParity(b, c, d)
                                                            : ShaMajority(b, c, d));
    y = y + Rol(Elem(x, 0), 5) + t + Elem(w, e);
    x = SetElem(x, 1, Rol(b, 30));
    // <Y, X> = ROL(Y : X, 32)
    uint32_t top = Elem(x, 3);
    x = (x << 32) | y;
    y = top;
  }
  return x;
}

// SHA256hash(X, Y, W, part1).
U128 Sha256Hash(U128 x, U128 y, U128 w, bool part1) {
  for (unsigned e = 0; e < 4; e++) {
    uint32_t chs = ShaChoose(Elem(y, 0), Elem(y, 1), Elem(y, 2));
    uint32_t maj = ShaMajority(Elem(x, 0), Elem(x, 1), Elem(x, 2));
    uint32_t y0 = Elem(y, 0), x0 = Elem(x, 0);
    uint32_t sigma1 = Ror(y0, 6) ^ Ror(y0, 11) ^ Ror(y0, 25);
    uint32_t sigma0 = Ror(x0, 2) ^ Ror(x0, 13) ^ Ror(x0, 22);
    uint32_t t1 = Elem(y, 3) + sigma1 + chs + Elem(w, e);
    x = SetElem(x, 3, t1 + Elem(x, 3));
    y = SetElem(y, 3, t1 + sigma0 + maj);
    // <Y, X> = ROL(Y : X, 32)
    uint32_t x_top = Elem(x, 3), y_top = Elem(y, 3);
    x = (x << 32) | y_top;
    y = (y << 32) | x_top;
  }
  return part1 ? x : y;
}

}  // namespace

void Interpreter::SimdCrypto(const SimdArgs& args) {
  const U128 d = cpu_.v[args.rd];
  const U128 n = cpu_.v[args.rn];
  const U128 m = cpu_.v[args.rm];
  U128 result;
  switch (args.op) {
    case VecOp::kAese:
      result = FromBytes(SubBytes(ShiftRows(ToBytes(d ^ n), false), false));
      break;
    case VecOp::kAesd:
      result = FromBytes(SubBytes(ShiftRows(ToBytes(d ^ n), true), true));
      break;
    case VecOp::kAesmc:
      result = FromBytes(MixColumns(ToBytes(n), false));
      break;
    case VecOp::kAesimc:
      result = FromBytes(MixColumns(ToBytes(n), true));
      break;
    case VecOp::kSha1c:
    case VecOp::kSha1p:
    case VecOp::kSha1m:
      result = Sha1Rounds(args.op, d, Elem(n, 0), m);
      break;
    case VecOp::kSha1su0:
      result = ((n << 64) | (d >> 64)) ^ d ^ m;
      break;
    case VecOp::kSha1h:
      result = Rol(Elem(n, 0), 30);
      break;
    case VecOp::kSha1su1: {
      U128 t = d ^ (n >> 32);
      result = 0;
      for (unsigned e = 0; e < 4; e++) {
        result = SetElem(result, e, Rol(Elem(t, e), 1));
      }
      result = SetElem(result, 3, Elem(result, 3) ^ Rol(Elem(t, 0), 2));
      break;
    }
    case VecOp::kSha256h:
      result = Sha256Hash(d, n, m, true);
      break;
    case VecOp::kSha256h2:
      result = Sha256Hash(n, d, m, false);
      break;
    case VecOp::kSha256su0: {
      U128 t = (n << 96) | (d >> 32);
      result = 0;
      for (unsigned e = 0; e < 4; e++) {
        uint32_t elt = Elem(t, e);
        elt = Ror(elt, 7) ^ Ror(elt, 18) ^ (elt >> 3);
        result = SetElem(result, e, elt + Elem(d, e));
      }
      break;
    }
    case VecOp::kSha256su1: {
      U128 t0 = (m << 96) | (n >> 32);
      result = 0;
      for (unsigned e = 0; e < 4; e++) {
        // Elements 2 and 3 use the first two results.
        uint32_t elt = e < 2 ? Elem(m, e + 2) : Elem(result, e - 2);
        elt = Ror(elt, 17) ^ Ror(elt, 19) ^ (elt >> 10);
        result = SetElem(result, e, elt + Elem(d, e) + Elem(t0, e));
      }
      break;
    }
    default:
      return Undefined();
  }
  cpu_.v[args.rd] = result;
}

}  // namespace berberis::arm64
