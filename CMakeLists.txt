cmake_minimum_required(VERSION 3.25)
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
include(cmake/deps.cmake)
include(cmake/flags.cmake)
# Upstream Berberis modules, generated from Android.bp by tools/build/regen_cmake.sh.
include(cmake/generated/host_x86_64.cmake)
