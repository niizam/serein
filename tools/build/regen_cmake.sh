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

# Device flavour (NDK, x86_64 bionic): the guest-agnostic upstream modules and
# the ARM64 guest_state/guest_abi; src/arm64 builds the guest-specific ones.
python3 tools/build/bp2cmake.py \
  --root third_party/berberis --root third_party/native_bridge_support \
  --variant android --arch x86_64 \
  --module libberberis_base \
  --module libberberis_assembler \
  --module libberberis_instrument \
  --module libberberis_runtime_primitives \
  --module libberberis_tinyloader \
  --module libberberis_proxy_loader \
  --module libberberis_runtime \
  --module libberberis_exec_region \
  --module libberberis_guest_state_arm64 \
  --module libberberis_guest_abi_arm64 \
  --module libberberis_jni_gen_headers \
  --module libberberis_jni_headers \
  --module _libberberis_guest_loader_private_headers \
  --module libberberis_guest_loader_headers \
  --module libberberis_native_bridge_headers \
  --module libberberis_native_activity_headers \
  --module native_bridge_guest_linker_headers \
  --module libberberis_guest_os_primitives_headers \
  --module libberberis_kernel_api_headers \
  --module libberberis_code_gen_lib_headers \
  --module libberberis_calling_conventions_headers \
  --module libnative_bridge_support_accessor_headers \
  --aosp-map bionic/libc=third_party/bionic/libc \
  --out cmake/generated/android_x86_64.cmake
