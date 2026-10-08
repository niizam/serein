# Host unit tests. Mirrors pieces of berberis_host_tests.

add_executable(bb_base_tests ${BB_BASE_TEST_SRCS})
target_link_libraries(bb_base_tests PRIVATE bb_base GTest::gtest GTest::gtest_main)
add_test(NAME base COMMAND bb_base_tests)

add_executable(bb_assembler_tests ${BB_ASSEMBLER_TEST_SRCS}
  ${BB}/runtime_primitives/exec_region_anonymous.cc)
target_include_directories(bb_assembler_tests PRIVATE ${BB}/test_utils/include ${BB}/runtime_primitives/include)
target_link_libraries(bb_assembler_tests PRIVATE bb_assembler bb_base GTest::gtest GTest::gtest_main)
add_test(NAME assembler COMMAND bb_assembler_tests)
