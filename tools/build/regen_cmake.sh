#!/usr/bin/env bash
# Regenerate cmake/generated/*.cmake from the vendored Android.bp files.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 tools/build/bp2cmake.py \
  --root third_party/berberis --root third_party/native_bridge_support \
  --variant host --arch x86_64 \
  --module berberis_program_runner_riscv64 \
  --module berberis_host_tests \
  --module libberberis_guest_state_arm64 \
  --module libberberis_guest_abi_arm64 \
  --module libberberis_cpu_state_arm64_unit_test \
  --module libberberis_guest_abi_arm64_unit_tests \
  --exclude libberberis_emulated_libvulkan_api_checker \
  --aosp-map bionic/libc=third_party/bionic/libc \
  --out cmake/generated/host_x86_64.cmake
