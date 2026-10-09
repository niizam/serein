#!/bin/sh
# Checks one M3 program under one emulator.
#   check_oracle.sh <emulator> <runner> <program> <expected> [<args file>]
# Without an args file: the emulator's output must equal <expected>.
# With one: the emulator runs only the sections listed in it (an oracle with
# documented divergences, docs/arm64-port.md section 6), and its output must
# equal our runner's for the same sections.
dir=$(dirname "$0")
emu=$1 runner=$2 prog=$3 expected=$4 args_file=$5
if [ -n "$args_file" ] && [ -f "$args_file" ]; then
  args=$(cat "$args_file")
  # shellcheck disable=SC2086
  theirs=$("$dir/run_guest.sh" "$emu" "$prog" $args)
  # shellcheck disable=SC2086
  ours=$("$dir/run_guest.sh" "$runner" "$prog" $args)
  if [ "$theirs" != "$ours" ]; then
    printf '%s\n' "$ours" > /tmp/check_oracle_ours.$$
    printf '%s\n' "$theirs" | diff -u /tmp/check_oracle_ours.$$ -
    rm -f /tmp/check_oracle_ours.$$
    exit 1
  fi
  exit 0
fi
"$dir/run_guest.sh" "$emu" "$prog" | diff -u "$expected" -
