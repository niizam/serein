#!/bin/sh
# Runs a guest program and prints its stdout followed by "exit=<status>", the
# format of the tests/m3/*.expected files.
#   run_guest.sh <emulator> <program> [args...]
# <emulator> is berberis_program_runner_arm64 or qemu-aarch64
# (which takes argv[0] after the program path, and prefixes its own log lines
# with "[tid] "; those go to stderr and are dropped).
emu=$1
shift
case $(basename "$emu") in
  *) "$emu" "$@" ;;
esac
echo "exit=$?"
