# Toolchain-wide flags: apply to every target, including external deps.

# AOSP builds against libc++; Berberis relies on libc++ behaviour
# (e.g. ArenaAllocator in std::basic_string, transitive includes).
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-stdlib=libc++>)
add_link_options(-stdlib=libc++)

add_compile_definitions(ANDROID)  # Soong defines ANDROID for host builds as well

# AOSP links with lld. Besides matching upstream, lld resolves symbols across
# static archives regardless of order, which Berberis's circular static-lib
# dependencies (e.g. runtime <-> runtime_primitives) rely on.
add_link_options(-fuse-ld=lld)
