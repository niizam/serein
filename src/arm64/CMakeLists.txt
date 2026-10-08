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
