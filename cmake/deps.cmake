# External dependencies: AOSP liblog/libcutils headers with a host shim,
# libbase subset, gtest.

set(TP ${CMAKE_SOURCE_DIR}/third_party)

# liblog: real public headers, minimal host implementation (stderr).
add_library(bb_liblog STATIC ${CMAKE_SOURCE_DIR}/src/host_compat/liblog_host.cc)
target_include_directories(bb_liblog PUBLIC ${TP}/liblog/include ${TP}/libcutils/include)

# libbase (android-base): only the pieces Berberis uses.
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
# Upstream libbase is not built with Berberis's warning set.
# (Berberis warning flags are added after deps; see cmake/flags.cmake.)

# JNI headers (libnativehelper include_jni).
add_library(bb_jni_headers INTERFACE)
target_include_directories(bb_jni_headers INTERFACE ${TP}/libnativehelper/include_jni)

find_package(ZLIB REQUIRED)

# gtest built from Ubuntu's bundled sources so it uses libc++ like the rest.
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
add_subdirectory(/usr/src/googletest ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL SYSTEM)
