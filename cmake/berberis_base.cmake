# base/Android.bp: libberberis_base_headers, libberberis_base, libberberis_base_unit_tests

add_library(bb_base_headers INTERFACE)
target_include_directories(bb_base_headers INTERFACE ${BB}/base/include)
target_link_libraries(bb_base_headers INTERFACE bb_libbase bb_liblog)

bb_prefix(_base_srcs ${BB}/base
  config_globals.cc
  config_globals_custom.cc
  exec_region.cc
  format_buffer.cc
  large_mmap.cc
  maps_snapshot.cc
  mapped_file_fragment.cc
  memfd_backed_mmap.cc
  mmap_posix.cc
  prctl_helpers.cc
  tracing.cc
  raw_syscall_x86_64.S
)
add_library(bb_base STATIC ${_base_srcs})
target_compile_definitions(bb_base PUBLIC ${BB_GUEST_DEFS})
target_link_libraries(bb_base PUBLIC bb_base_headers)

bb_prefix(BB_BASE_TEST_SRCS ${BB}/base
  arena_test.cc
  arena_zeroed_array_test.cc
  bit_util_test.cc
  forever_alloc_test.cc
  forever_pool_test.cc
  format_buffer_test.cc
  lock_free_stack_test.cc
  large_mmap_test.cc
  maps_snapshot_test.cc
  memfd_backed_mmap_test.cc
  mmap_pool_test.cc
  mmap_test.cc
  pointer_and_counter_test.cc
)
