#!/bin/sh
# Fuzzing campaign: at least TARGET executed instructions per class, as
# parallel seed shards of run_fuzz.sh (the M4 exit criterion uses 10^8).
#
#   tools/fuzz/campaign.sh [-t target] [-n shard_iterations] [-j jobs] [-b build_dir] outdir [class...]
#
# A short qemu pilot measures instructions executed per iteration for each
# class (blocks stop at the first fault), which sets the number of shards.
# Shard s of a class uses seed 1000 + s. Results: outdir/<class>.<seed>.txt
# and a summary in outdir/summary.txt.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
target=100000000
shard=2000000
jobs=12
build=$HOME/build/berberis-arm
while getopts t:n:j:b: opt; do
  case $opt in
    t) target=$OPTARG ;;
    n) shard=$OPTARG ;;
    j) jobs=$OPTARG ;;
    b) build=$OPTARG ;;
    *) exit 2 ;;
  esac
done
shift $((OPTIND - 1))
out=$1
shift
mkdir -p "$out"

fuzz=$out/arm64_fuzz
aarch64-linux-gnu-gcc -O2 -static -nostdlib -ffreestanding -fno-stack-protector \
  -fno-tree-loop-distribute-patterns -mgeneral-regs-only -march=armv8.2-a+crypto+rcpc \
  "$here/arm64_fuzz.c" -o "$fuzz"
if [ $# -eq 0 ]; then
  set -- $("$fuzz" 2>/dev/null | sed -n 's/^classes://p')
fi

: > "$out/jobs.txt"
for class in "$@"; do
  case $class in
    ldst_*) cpu=cortex-a76; k=1 ;;
    *) cpu=cortex-a72; k=4 ;;
  esac
  executed=$(qemu-aarch64 -cpu $cpu "$fuzz" "$class" 999 20000 $k | sed -n 's/.* executed=\([0-9]*\).*/\1/p')
  shards=$(( (target * 20000 + shard * executed - 1) / (shard * executed) ))
  echo "$class: $executed instructions per 20000 iterations -> $shards shards" >> "$out/summary.txt"
  s=0
  while [ $s -lt $shards ]; do
    echo "$class $((1000 + s))" >> "$out/jobs.txt"
    s=$((s + 1))
  done
done

xargs -P "$jobs" -L 1 sh -c \
  "TMPDIR='$out' '$here/run_fuzz.sh' -b '$build' -n $shard -s \$1 \$0 > '$out/'\$0.\$1.txt 2>&1 || true" \
  < "$out/jobs.txt"

{
  echo "== totals (executed instructions per class)"
  for class in "$@"; do
    total=$(cat "$out/$class".*.txt | sed -n 's/.* executed=\([0-9]*\).*/\1/p' | awk '{t += $1} END {print t + 0}')
    echo "$class $total"
  done
  echo "== mismatches"
  grep -h -A3 '^MISMATCH' "$out"/*.*.txt || echo none
  echo "== explained"
  grep -h '^EXPLAINED' "$out"/*.*.txt || echo none
} >> "$out/summary.txt"
cat "$out/summary.txt"
