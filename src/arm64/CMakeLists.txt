# ARM64 guest for Berberis (our code). Mirrors the upstream per-guest layout
# (decoder, interpreter, runtime_primitives, kernel_api, program_runner) and
# builds against the upstream ARM64 guest_state. See docs/arm64-port.md.
#
# Targets are named bb_<module>_arm64; tests are bb_arm64_<module>_tests.

# ---- decoder (header-only) ----
add_library(bb_decoder_arm64 INTERFACE)
target_include_directories(bb_decoder_arm64 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/decoder/include)

add_executable(bb_arm64_decoder_tests decoder/decoder_test.cc)
target_link_libraries(bb_arm64_decoder_tests PRIVATE bb_decoder_arm64 GTest::gtest_main)
add_test(NAME arm64_decoder COMMAND bb_arm64_decoder_tests)

# ---- runtime_primitives: UndefinedInsn(), exclusive monitor ----
# Plus upstream's guest-agnostic exclusive monitor, built against the ARM64 CPUState.
add_library(bb_runtime_primitives_arm64 STATIC
  runtime_primitives/interpret_helpers_arm64.cc
  ${BB}/runtime_primitives/memory_region_reservation.cc)
target_link_libraries(bb_runtime_primitives_arm64 PUBLIC
  bp_libberberis_runtime_primitives_headers bp_libberberis_guest_state_arm64 bp_libberberis_base)
# 16-byte compare-and-exchange (exclusive pairs, CASP) inline as cmpxchg16b, as upstream does.
target_compile_options(bb_runtime_primitives_arm64 PUBLIC -mcx16)

# ---- kernel_api: temporary M2 syscall shim (replaced by kernel_api/arm64 in M3) ----
add_library(bb_kernel_api_arm64 STATIC kernel_api/run_guest_syscall_arm64.cc)
target_link_libraries(bb_kernel_api_arm64 PUBLIC
  bp_libberberis_kernel_api_headers bp_libberberis_guest_state_arm64 bp_libberberis_base)

# ---- interpreter ----
add_library(bb_interpreter_arm64 STATIC interpreter/interpreter.cc)
target_include_directories(bb_interpreter_arm64 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/interpreter/include)
target_link_libraries(bb_interpreter_arm64
  PUBLIC bp_libberberis_guest_state_arm64
  PRIVATE bb_decoder_arm64 bb_kernel_api_arm64
  PUBLIC bb_runtime_primitives_arm64)

add_executable(bb_arm64_interpreter_tests interpreter/interpreter_test.cc)
target_link_libraries(bb_arm64_interpreter_tests PRIVATE bb_interpreter_arm64 GTest::gtest_main)
add_test(NAME arm64_interpreter COMMAND bb_arm64_interpreter_tests)

# ---- program runner (static executables, M2 shape; see docs/arm64-port.md) ----
add_executable(bb_program_runner_arm64 program_runner/main.cc)
set_target_properties(bb_program_runner_arm64 PROPERTIES OUTPUT_NAME berberis_program_runner_arm64)
target_link_libraries(bb_program_runner_arm64 PRIVATE
  bb_interpreter_arm64 bp_libberberis_tinyloader bp_libberberis_guest_state_arm64 bp_libberberis_base)
