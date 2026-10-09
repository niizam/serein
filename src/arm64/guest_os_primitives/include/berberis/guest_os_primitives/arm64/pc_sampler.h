#ifndef BERBERIS_GUEST_OS_PRIMITIVES_ARM64_PC_SAMPLER_H_
#define BERBERIS_GUEST_OS_PRIMITIVES_ARM64_PC_SAMPLER_H_

namespace berberis::arm64 {

// Opt-in guest PC sampler for diagnosing busy loops in guest code: with the
// system property debug.berberis.sample=<ms> (device) or the environment
// variable BERBERIS_SAMPLE=<ms> (host), a host thread logs, every <ms>, the
// guest PC and LR of each guest thread whose PC moved since the last sample.
// Idempotent; cheap when disabled.
void StartGuestPcSamplerIfEnabled();

}  // namespace berberis::arm64

#endif  // BERBERIS_GUEST_OS_PRIMITIVES_ARM64_PC_SAMPLER_H_
