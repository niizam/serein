# Compiler flags mirroring Berberis's Soong defaults (third_party/berberis/Android.bp)
# plus a subset of Soong's global flags.
# Berberis warning set and host shims. Included after cmake/deps.cmake so
# that external dependencies (libbase, gtest) are not affected.

add_compile_options(
  -Wall -Werror -Wextra -Wmost -Wover-aligned -Wunused -Wimplicit-fallthrough
  -Werror=reorder-init-list -Wdefaulted-function-deleted
)
# Subset of Soong's global clang flags (build/soong/cc/config/global.go) that
# upstream code depends on.
add_compile_options(-Wno-c99-designator)
# Diagnostics newer than AOSP's clang that upstream code trips over.
add_compile_options(-Wno-missing-designated-field-initializers -Wno-vla-cxx-extension
  -Wno-deprecated-anon-enum-enum-conversion -Wno-cast-function-type-mismatch)
# Keep visible but non-fatal: clang 21 flags variables upstream's clang doesn't.
add_compile_options(-Wno-error=unused-variable)

# Host-only glibc compatibility shims.
if(NOT ANDROID)
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include ${CMAKE_SOURCE_DIR}/src/host_compat/include/host_compat_glibc.h>")
endif()

# Guest selection is per module: Soong defaults (berberis_defaults,
# berberis_arm64_defaults, ...) carry -DNATIVE_BRIDGE_GUEST_ARCH_* themselves.
