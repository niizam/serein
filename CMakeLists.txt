cmake_minimum_required(VERSION 3.25)

# Optimized with debug info unless asked otherwise: the interpreter is 5-10x
# slower at -O0, which makes the differential tests slow.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

project(berberis_arm LANGUAGES C CXX ASM)

# Standalone (non-Soong) build of the Berberis subset we use, plus our ARM
# guest work. See docs/design.md section 3 and docs/build.md.
#
#   cmake -S . -B ~/build/berberis-arm -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang
#   ninja -C ~/build/berberis-arm && ctest --test-dir ~/build/berberis-arm

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)          # Soong uses gnu++20
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "Berberis requires clang (uses clang-only warnings and builtins)")
endif()


set(BB ${CMAKE_SOURCE_DIR}/third_party/berberis)
set(NBS ${CMAKE_SOURCE_DIR}/third_party/native_bridge_support)
set(BB_GEN ${CMAKE_BINARY_DIR}/gen)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

enable_testing()
include(cmake/toolchain.cmake)
include(cmake/helpers.cmake)
if(ANDROID)  # NDK toolchain: the device flavour
  include(cmake/android.cmake)
  return()
endif()
include(cmake/deps.cmake)
include(cmake/flags.cmake)
# Upstream Berberis modules, generated from Android.bp by tools/build/regen_cmake.sh.
include(cmake/generated/host_x86_64.cmake)
# Our ARM64 guest (decoder, interpreter, runner). Before smoke tests, which use its runner.
add_subdirectory(src/arm64)
include(cmake/smoke_tests.cmake)

# Unit tests of the upstream ARM64 guest scaffolding. Upstream only runs these
# inside an ARM64 build of berberis_host_tests.
# - guest_state/arm64: runnable now.
# - guest_abi/arm64 (libberberis_guest_abi_arm64_unit_tests): needs an ARM64
#   runtime (RunGuestCall, guest function wrapping, guest mmap) that does not
#   exist yet; it is compiled (target below) but not linked into a test until M2/M3.
add_executable(bb_arm64_guest_state_tests src/tests/empty.cc)
target_link_libraries(bb_arm64_guest_state_tests PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,bp_libberberis_cpu_state_arm64_unit_test>"
  bp_libberberis_guest_state_arm64 bp_libberberis_base GTest::gtest_main)
add_test(NAME arm64_guest_state COMMAND bb_arm64_guest_state_tests)
add_custom_target(bb_arm64_guest_abi_compile_check ALL
  DEPENDS bp_libberberis_guest_abi_arm64_unit_tests bp_libberberis_guest_abi_arm64)

# The generated berberis_host_tests entry runs everything, including the
# known failures listed in docs/build.md (one of which aborts the binary).
# CI-style entry: everything except exactly those known failures.
set(BB_KNOWN_FAILING_TESTS
  MachineIRReadFlagsOptimizer.CheckSuccessorNodeFailsIfUsingRegisters
  MachineIRReadFlagsOptimizer.CheckSuccessorNodeFailsIfNotExit
  MachineIRReadFlagsOptimizer.CheckSuccessorNodeInEdges
  MachineIRReadFlagsOptimizer.CheckSuccessorNodeLiveIn
  MachineIRReadFlagsOptimizer.IsEligibleReadFlagChecksSuccessorNode
  MachineIRReadFlagsOptimizer.IsEligibleReadFlagChecksSuccPostLoopNode
  GuestThreadTest.PthreadExitRunsLocalDtors
  Riscv64InterpreterTest.TestVslide1down
  Riscv64InterpreterTest.TestVfslide1down
)
list(JOIN BB_KNOWN_FAILING_TESTS ":" _bb_known)
set_property(TEST berberis_host_tests PROPERTY DISABLED TRUE)
add_test(NAME berberis_host_tests_known_good
  COMMAND bp_berberis_host_tests "--gtest_filter=-${_bb_known}"
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
