// AT_HWCAP/AT_HWCAP2 reported to ARM64 guests (program runner and NativeBridge
// guest loader alike).
//
// The target feature set ("fp asimd aes pmull sha1 sha2
// crc32 atomics"), all implemented. Bits from Linux's
// arch/arm64/include/uapi/asm/hwcap.h. LRCPC and DCPOP are implemented too
// but not advertised.

#ifndef BERBERIS_RUNTIME_PRIMITIVES_ARM64_HWCAP_H_
#define BERBERIS_RUNTIME_PRIMITIVES_ARM64_HWCAP_H_

#include <cstdint>

namespace berberis::arm64 {

inline constexpr uint64_t kHwcapFp = 1 << 0;
inline constexpr uint64_t kHwcapAsimd = 1 << 1;
inline constexpr uint64_t kHwcapAes = 1 << 3;
inline constexpr uint64_t kHwcapPmull = 1 << 4;
inline constexpr uint64_t kHwcapSha1 = 1 << 5;
inline constexpr uint64_t kHwcapSha2 = 1 << 6;
inline constexpr uint64_t kHwcapCrc32 = 1 << 7;
inline constexpr uint64_t kHwcapAtomics = 1 << 8;
inline constexpr uint64_t kGuestHwcap = kHwcapFp | kHwcapAsimd | kHwcapAes | kHwcapPmull |
                                        kHwcapSha1 | kHwcapSha2 | kHwcapCrc32 | kHwcapAtomics;
inline constexpr uint64_t kGuestHwcap2 = 0;

// System registers that read as constants (interpreter and translator).
// DC ZVA zeroes 64 bytes: DCZID_EL0.BS = log2(64 / 4) = 4, DZP = 0.
inline constexpr uint64_t kDcZvaBlockSize = 64;
inline constexpr uint64_t kDczidEl0 = 4;
// CTR_EL0: RES1 bit 31, CWG = ERG = DminLine = IminLine = 4 (64 bytes),
// L1Ip = PIPT, IDC = DIC = 0 (guests must clean/invalidate explicitly).
inline constexpr uint64_t kCtrEl0 = 0x8444c004;
// MIDR_EL1: implementer 0x00 ("reserved for software use"), architecture
// 0xf (features in ID registers), part 0, revision 0. Claims no real CPU, so
// guest libraries pick their generic code paths.
inline constexpr uint64_t kMidrEl1 = 0x000f0000;

// AT_PLATFORM string: Linux's ELF_PLATFORM for arm64
// (arch/arm64/include/asm/elf.h).
inline constexpr char kGuestPlatform[] = "aarch64";

}  // namespace berberis::arm64

#endif  // BERBERIS_RUNTIME_PRIMITIVES_ARM64_HWCAP_H_
