#!/bin/sh
# Regenerates the ARM64 guest syscall tables with upstream Berberis's generators
# (third_party/berberis/kernel_api/tools, see its README.md), from the
# kernel-derived kernel_syscalls.json / kernel_api_arm64.json it ships.
#
# Usage: tools/build/regen_arm64_syscalls.sh   (from the repository root)
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
tools=$root/third_party/berberis/kernel_api/tools
out_k=$root/src/arm64/kernel_api
out_g=$root/src/arm64/guest_os_primitives

python3 -B "$tools/gen_kernel_syscalls_translation.py" arm64 x86_64 \
  > "$out_k/gen_syscall_emulation_arm64_to_x86_64-inl.h"
python3 -B "$tools/gen_kernel_syscalls_mapping.py" arm64 x86_64 "$tools/kernel_syscalls.json" \
  > "$out_g/gen_syscall_numbers_x86_64.cc"
mkdir -p "$out_g/include/berberis/guest_os_primitives"
python3 -B "$tools/gen_kernel_syscalls_numbers.py" arm64 x86_64 "$tools/kernel_syscalls.json" \
  > "$out_g/include/berberis/guest_os_primitives/gen_syscall_numbers_arch.h"
echo "regenerated:"
echo "  $out_k/gen_syscall_emulation_arm64_to_x86_64-inl.h"
echo "  $out_g/gen_syscall_numbers_x86_64.cc"
echo "  $out_g/include/berberis/guest_os_primitives/gen_syscall_numbers_arch.h"
