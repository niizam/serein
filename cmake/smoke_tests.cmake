# End-to-end smoke tests: run freestanding guest programs (tests/smoke/) under
# the program runners and check output + exit code. Guest programs are built
# with distro cross compilers when available.

find_program(BB_RISCV64_CC riscv64-linux-gnu-gcc)
find_program(BB_AARCH64_CC aarch64-linux-gnu-gcc)

set(_smoke_src ${CMAKE_SOURCE_DIR}/tests/smoke/hello_nolibc.c)
set(_smoke_flags -O2 -static -nostdlib -ffreestanding -fno-stack-protector)

# bb_guest_program(<name> <compiler> <extra flags...>) -> ${CMAKE_BINARY_DIR}/guest/<name>
function(bb_guest_program name cc)
  set(out ${CMAKE_BINARY_DIR}/guest/${name})
  add_custom_command(OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/guest
    COMMAND ${cc} ${ARGN} ${_smoke_flags} ${_smoke_src} -o ${out}
    DEPENDS ${_smoke_src}
    COMMENT "guest program ${name}"
    VERBATIM)
  add_custom_target(guest_${name} ALL DEPENDS ${out})
endfunction()

# bb_smoke_test(<test> <runner target> <guest program>): expects the nolibc
# hello output with argc=3 and exit status 42.
function(bb_smoke_test test runner prog)
  add_test(NAME ${test}
    COMMAND sh -c "out=$(\"$0\" \"$1\" a b); rc=$?; echo \"$out\"; [ $rc -eq 42 ] && [ \"$out\" = 'hello from nolibc, argc=3' ]"
            $<TARGET_FILE:${runner}> ${CMAKE_BINARY_DIR}/guest/${prog})
endfunction()

if(BB_RISCV64_CC)
  bb_guest_program(hello_nolibc_riscv64 ${BB_RISCV64_CC} -march=rv64gc -mabi=lp64d)
  bb_smoke_test(smoke_riscv64_hello bp_berberis_program_runner_riscv64 hello_nolibc_riscv64)
else()
  message(STATUS "riscv64-linux-gnu-gcc not found: riscv64 smoke test disabled")
endif()

if(BB_AARCH64_CC)
  bb_guest_program(hello_nolibc_arm64 ${BB_AARCH64_CC})
  bb_smoke_test(smoke_arm64_hello bb_program_runner_arm64 hello_nolibc_arm64)
else()
  message(STATUS "aarch64-linux-gnu-gcc not found: arm64 smoke test disabled")
endif()
