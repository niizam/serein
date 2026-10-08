# Compiler flags mirroring Berberis's Soong defaults (third_party/berberis/Android.bp)
# plus the global defines Soong adds to every host build.

# AOSP builds against libc++; Berberis relies on libc++ behaviour
# (e.g. ArenaAllocator in std::basic_string, transitive includes).
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-stdlib=libc++>)
add_link_options(-stdlib=libc++)

add_compile_definitions(ANDROID)  # Soong defines ANDROID for host builds as well
add_compile_options(
  -Wall -Werror -Wextra -Wmost -Wover-aligned -Wunused -Wimplicit-fallthrough
  -Werror=reorder-init-list -Wdefaulted-function-deleted
)
# Subset of Soong's global clang flags (build/soong/cc/config/global.go) that
# upstream code depends on.
add_compile_options(-Wno-c99-designator)

# Guest selection (berberis_defaults / berberis_arm64_defaults).
if(BERBERIS_GUEST STREQUAL "riscv64")
  set(BB_GUEST_DEFS NATIVE_BRIDGE_GUEST_ARCH_RISCV64 BERBERIS_GUEST_LP64=1)
elseif(BERBERIS_GUEST STREQUAL "arm64")
  set(BB_GUEST_DEFS NATIVE_BRIDGE_GUEST_ARCH_ARM64 BERBERIS_GUEST_LP64=1)
else()
  message(FATAL_ERROR "unsupported BERBERIS_GUEST=${BERBERIS_GUEST}")
endif()
