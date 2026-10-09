#ifndef BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATE_REGION_H_
#define BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATE_REGION_H_

#include <tuple>

#include "berberis/assembler/machine_code.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/lite_translator/arm64/lite_translator.h"

namespace berberis::arm64 {

// Translates guest code from start_pc (not beyond end_pc) into machine_code.
// Returns false if not even the first instruction has a template; otherwise
// true and the address after the last translated instruction. `plan`: the
// loop plan of a previous translation of the same region (or null);
// `recorded`: where to return this translation's (may be null).
std::tuple<bool, GuestAddr> TryLiteTranslateRegion(GuestAddr start_pc,
                                                   GuestAddr end_pc,
                                                   MachineCode* machine_code,
                                                   const LiteTranslator::LoopPlan* plan = nullptr,
                                                   LiteTranslator::LoopPlan* recorded = nullptr);

}  // namespace berberis::arm64

#endif  // BERBERIS_LITE_TRANSLATOR_ARM64_LITE_TRANSLATE_REGION_H_
