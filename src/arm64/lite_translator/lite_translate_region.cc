#include "berberis/lite_translator/arm64/lite_translate_region.h"

#include <cstdint>
#include <cstring>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/lite_translator/arm64/lite_translator.h"

namespace berberis::arm64 {

namespace {

// Long enough to cover typical straight-line blocks; regions also end at
// every branch.
constexpr int kMaxRegionInsns = 256;

}  // namespace

std::tuple<bool, GuestAddr> TryLiteTranslateRegion(GuestAddr start_pc,
                                                   GuestAddr end_pc,
                                                   MachineCode* machine_code) {
  LiteTranslator translator(machine_code);
  Decoder<LiteTranslator> decoder(&translator);
  GuestAddr pc = start_pc;
  for (int count = 0;; count++) {
    if (pc >= end_pc || count >= kMaxRegionInsns || !translator.has_room_for_recovery()) {
      translator.ExitRegion(pc);
      break;
    }
    uint32_t insn;
    memcpy(&insn, ToHostAddr<const void>(pc), sizeof(insn));
    translator.StartInsn(pc);
    decoder.Decode(insn);
    if (!translator.success()) {
      if (pc == start_pc) {
        return {false, pc};
      }
      // The interpreter runs this instruction (its PC gets an interpret entry).
      translator.ExitRegion(pc);
      break;
    }
    pc += 4;
    if (translator.region_end()) {
      break;
    }
  }
  translator.EmitRecoveryCode();
  translator.Finalize();
  return {true, pc};
}

}  // namespace berberis::arm64
