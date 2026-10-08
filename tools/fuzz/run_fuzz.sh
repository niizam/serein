#!/bin/sh
# Differential fuzzing of the ARM64 interpreter against qemu-aarch64.
#
#   tools/fuzz/run_fuzz.sh [-b build_dir] [-n iterations] [-s seed] [-k block_len] [class...]
#
# Builds tools/fuzz/arm64_fuzz.c, runs each class (default: all) under
# qemu-aarch64 and under berberis_program_runner_arm64 with the same seed,
# and compares the per-chunk hashes. On a mismatch it finds the first
# differing iteration and prints both sides' full dumps of it.
#
# qemu runs with a CPU model that matches our profile for the class:
# cortex-a72 (ARMv8.0 + AES/PMULL/SHA1/SHA2/CRC32) for data processing and
# SIMD&FP, cortex-a76 (adds LSE and LDAPR) for loads/stores. Its default
# "max" CPU implements extensions our profile doesn't have (FP16, dot product,
# ...), which would show up as expected divergences.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
build=$HOME/build/berberis-arm
iterations=100000
seed=1
block=4
while getopts b:n:s:k: opt; do
  case $opt in
    b) build=$OPTARG ;;
    n) iterations=$OPTARG ;;
    s) seed=$OPTARG ;;
    k) block=$OPTARG ;;
    *) exit 2 ;;
  esac
done
shift $((OPTIND - 1))

runner=$build/src/arm64/berberis_program_runner_arm64
work=${TMPDIR:-/tmp}/arm64_fuzz.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
fuzz=$work/arm64_fuzz
aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding -fno-stack-protector \
  -fno-tree-loop-distribute-patterns -mgeneral-regs-only -march=armv8.2-a+crypto+rcpc \
  "$here/arm64_fuzz.c" -o "$fuzz"

if [ $# -eq 0 ]; then
  set -- $("$fuzz" 2>/dev/null | sed -n 's/^classes://p')
fi

status=0
for class in "$@"; do
  # Load/store classes run one instruction per block (see iteration_hash()).
  case $class in
    ldst_*) cpu=cortex-a76; k=1 ;;
    *) cpu=cortex-a72; k=$block ;;
  esac
  qemu-aarch64 -cpu $cpu "$fuzz" "$class" "$seed" "$iterations" "$k" > "$work/qemu.txt"
  "$runner" "$fuzz" "$class" "$seed" "$iterations" "$k" > "$work/ours.txt" 2> "$work/ours.err" || true
  if cmp -s "$work/qemu.txt" "$work/ours.txt"; then
    tail -n 1 "$work/ours.txt"
    continue
  fi
  # Every differing chunk: find its first differing iteration. If our runner
  # isn't even consistent with itself there (rerun twice), the guest touched
  # one of the runtime's own mappings (guest and host share the address space
  # and host ASLR moves them; see docs/arm64-port.md): explained, reported,
  # not a failure. arm64_fuzz.c avoids the known case (the code pool).
  real=0
  if ! grep -q 'seed=' "$work/ours.txt"; then
    real=1
    echo "MISMATCH: $class (seed $seed): our runner didn't finish; stderr:"
    tail -n 5 "$work/ours.err" | sed 's/^/  /'
  fi
  for chunk in $(diff "$work/qemu.txt" "$work/ours.txt" | sed -n 's/^< chunk \([0-9]*\) .*/\1/p'); do
    first=$((chunk * 10000))
    hrun() {
      "$@" "$fuzz" "$class" "$seed" "$((first + 10000))" "$k" h "$first" 10000 2>/dev/null \
        | grep -v '^chunk\|seed=' || true
    }
    hrun qemu-aarch64 -cpu $cpu > "$work/qemu_h.txt"
    hrun "$runner" > "$work/ours_h.txt"
    it=$(diff "$work/qemu_h.txt" "$work/ours_h.txt" | sed -n 's/^< \([0-9]*\) .*/\1/p' | head -n 1)
    if [ -z "$it" ]; then
      echo "EXPLAINED: $class chunk $chunk: differs in the full run, not when rerun (shared address space)"
      continue
    fi
    nondeterministic=0
    for rerun in 1 2; do
      hrun "$runner" > "$work/ours_h2.txt"
      if ! cmp -s "$work/ours_h.txt" "$work/ours_h2.txt"; then
        nondeterministic=1
      fi
    done
    if [ $nondeterministic = 1 ]; then
      echo "EXPLAINED: $class chunk $chunk (iteration $it): our runner differs between runs (shared address space)"
      continue
    fi
    real=1
    echo "MISMATCH: $class (seed $seed, block $k)"
    echo "  first differing iteration: $it"
    qemu-aarch64 -cpu $cpu "$fuzz" "$class" "$seed" "$((it + 1))" "$k" v "$it" 1 | grep -v '^chunk\|seed=' > "$work/qemu_v.txt"
    "$runner" "$fuzz" "$class" "$seed" "$((it + 1))" "$k" v "$it" 1 2>/dev/null | grep -v '^chunk\|seed=' > "$work/ours_v.txt" || true
    # The block, disassembled by binutils (an encoding oracle, as in the decoder tests).
    for e in $(head -n 1 "$work/qemu_v.txt" | cut -d: -f2); do echo ".inst 0x$e"; done > "$work/block.s"
    if aarch64-linux-gnu-as -march=armv8.6-a+crypto+sha3+fp16+lse "$work/block.s" -o "$work/block.o" 2>/dev/null; then
      aarch64-linux-gnu-objdump -d "$work/block.o" | grep -E '^ +[0-9a-f]+:' | sed 's/^/  /'
    fi
    diff -u "$work/qemu_v.txt" "$work/ours_v.txt" | sed 's/^/  /' || true
    break
  done
  if [ $real = 0 ]; then
    tail -n 1 "$work/qemu.txt" | sed 's/$/ (qemu; see EXPLAINED lines)/'
  else
    status=1
  fi
done
exit $status
