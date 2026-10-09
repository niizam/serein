# Device flavour: Android NDK, x86_64 bionic (docs/build.md, "Device build").
#
#   cmake -S . -B ~/build/berberis-android -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=x86_64 -DANDROID_PLATFORM=30
#
# Builds the ARM64 NativeBridge library and its host proxy libraries from the
# same sources as the host flavour; no host tests.

set(TP ${CMAKE_SOURCE_DIR}/third_party)

# liblog: the device's, with AOSP's public headers (log/log.h etc.).
add_library(bb_liblog INTERFACE)
target_include_directories(bb_liblog INTERFACE ${TP}/liblog/include ${TP}/libcutils/include)
target_link_libraries(bb_liblog INTERFACE log)

# libbase (android-base): the same subset as the host flavour.
add_library(bb_libbase STATIC
  ${TP}/libbase/file.cpp
  ${TP}/libbase/stringprintf.cpp
  ${TP}/libbase/strings.cpp
  ${TP}/libbase/logging.cpp
  ${TP}/libbase/threads.cpp
  ${TP}/libbase/posix_strerror_r.cpp
)
target_include_directories(bb_libbase PUBLIC ${TP}/libbase/include)
target_link_libraries(bb_libbase PUBLIC bb_liblog)

add_library(bb_jni_headers INTERFACE)
target_include_directories(bb_jni_headers INTERFACE ${TP}/libnativehelper/include_jni)

find_package(ZLIB REQUIRED)

include(cmake/flags.cmake)
include(cmake/generated/android_x86_64.cmake)
add_subdirectory(src/arm64)
