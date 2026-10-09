#include "berberis/lite_translator/arm64/lite_translate_region.h"

#include <cstdint>
#include <cstring>

#include "berberis/decoder/arm64/decoder.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/lite_translator/arm64/lite_translator.h"

namespace berberis::arm64 {

// Regions follow the fall-through path across conditional branches (taken
// branches exit) and end at unconditional branches, after
// LiteTranslator::kMaxRegionInsns instructions or before end_pc.

std::tuple<bool, GuestAddr> TryLiteTranslateRegion(GuestAddr start_pc,
                                                   GuestAddr end_pc,
                                                   MachineCode* machine_code,
                                                   const LiteTranslator::LoopPlan* plan,
                                                   LiteTranslator::LoopPlan* recorded) {
  LiteTranslator translator(machine_code);
  Decoder<LiteTranslator> decoder(&translator);
  translator.BeginRegion(start_pc, end_pc, plan);
  GuestAddr pc = start_pc;
  for (int count = 0;; count++) {
    if (pc >= end_pc || count >= LiteTranslator::kMaxRegionInsns) {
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
  if (recorded != nullptr) {
    *recorded = translator.recorded_loop_plan();
  }
  return {true, pc};
}

}  // namespace berberis::arm64
