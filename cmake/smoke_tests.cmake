# End-to-end smoke tests: run freestanding guest programs (tests/smoke/) under
# the program runners and check output + exit code. Guest programs are built
# with distro cross compilers when available.

find_program(BB_RISCV64_CC riscv64-linux-gnu-gcc)
find_program(BB_AARCH64_CC aarch64-linux-gnu-gcc)

set(_smoke_src ${CMAKE_SOURCE_DIR}/tests/smoke/hello_nolibc.c)
set(_smoke_flags -O2 -static -nostdlib -ffreestanding -fno-stack-protector)

# bb_guest_program_src(<name> <compiler> <source> <extra flags...>) -> ${CMAKE_BINARY_DIR}/guest/<name>
function(bb_guest_program_src name cc src)
  set(out ${CMAKE_BINARY_DIR}/guest/${name})
  add_custom_command(OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/guest
    COMMAND ${cc} ${ARGN} ${_smoke_flags} ${src} -o ${out}
    DEPENDS ${src}
    COMMENT "guest program ${name}"
    VERBATIM)
  add_custom_target(guest_${name} ALL DEPENDS ${out})
endfunction()

# bb_guest_program_libc(<name> <compiler> <source>): static program linked with
# the cross toolchain's libc (glibc).
function(bb_guest_program_libc name cc src)
  set(out ${CMAKE_BINARY_DIR}/guest/${name})
  add_custom_command(OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/guest
    COMMAND ${cc} -O2 -static ${src} -o ${out}
    DEPENDS ${src}
    COMMENT "guest program ${name}"
    VERBATIM)
  add_custom_target(guest_${name} ALL DEPENDS ${out})
endfunction()

# bb_guest_program(<name> <compiler> <extra flags...>): the nolibc hello.
function(bb_guest_program name cc)
  bb_guest_program_src(${name} ${cc} ${_smoke_src} ${ARGN})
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

  # Static glibc program: the M2 exit criterion.
  bb_guest_program_libc(hello_glibc_arm64 ${BB_AARCH64_CC} ${CMAKE_SOURCE_DIR}/tests/smoke/hello_glibc.c)
  add_test(NAME smoke_arm64_glibc_hello
    COMMAND sh -c "out=$(\"$0\" \"$1\" a b); rc=$?; echo \"$out\"; [ $rc -eq 42 ] && [ \"$out\" = 'hello from glibc, argc=3, glibc|3|beef|-1234567890123, len=27, machine=aarch64, cpuinfo=ok' ]"
            $<TARGET_FILE:bb_program_runner_arm64> ${CMAKE_BINARY_DIR}/guest/hello_glibc_arm64)

  # Differential instruction test: the runner's output must equal the golden
  # output, which was produced by qemu-aarch64 (see the source's header).
  set(_selftest_expected ${CMAKE_SOURCE_DIR}/tests/smoke/insn_selftest_arm64.expected)
  bb_guest_program_src(insn_selftest_arm64 ${BB_AARCH64_CC}
    ${CMAKE_SOURCE_DIR}/tests/smoke/insn_selftest_arm64.c -mgeneral-regs-only -march=armv8.2-a+crc+lse+rcpc+crypto)
  add_test(NAME smoke_arm64_insn_selftest
    COMMAND sh -c "\"$0\" \"$1\" | diff -u \"$2\" -"
            $<TARGET_FILE:bb_program_runner_arm64> ${CMAKE_BINARY_DIR}/guest/insn_selftest_arm64
            ${_selftest_expected})
  # Keeps the golden file honest: qemu must still produce it.
  find_program(BB_QEMU_AARCH64 qemu-aarch64)
  if(BB_QEMU_AARCH64)
    add_test(NAME smoke_arm64_insn_selftest_qemu
      COMMAND sh -c "\"$0\" \"$1\" | diff -u \"$2\" -"
              ${BB_QEMU_AARCH64} ${CMAKE_BINARY_DIR}/guest/insn_selftest_arm64 ${_selftest_expected})
  endif()

  # FP differential test (M4): FP forms under several FPCR settings; result,
  # FPSR and NZCV must hash as under qemu-aarch64.
  set(_fp_selftest_expected ${CMAKE_SOURCE_DIR}/tests/smoke/fp_selftest_arm64.expected)
  bb_guest_program_src(fp_selftest_arm64 ${BB_AARCH64_CC}
    ${CMAKE_SOURCE_DIR}/tests/smoke/fp_selftest_arm64.c -march=armv8-a+crypto)
  add_test(NAME smoke_arm64_fp_selftest
    COMMAND sh -c "\"$0\" \"$1\" | diff -u \"$2\" -"
            $<TARGET_FILE:bb_program_runner_arm64> ${CMAKE_BINARY_DIR}/guest/fp_selftest_arm64
            ${_fp_selftest_expected})
  if(BB_QEMU_AARCH64)
    add_test(NAME smoke_arm64_fp_selftest_qemu
      COMMAND sh -c "\"$0\" \"$1\" | diff -u \"$2\" -"
              ${BB_QEMU_AARCH64} ${CMAKE_BINARY_DIR}/guest/fp_selftest_arm64 ${_fp_selftest_expected})
  endif()

  # DC ZVA differential test: `dc zva, Xt` zeroes the 64-byte block containing
  # Xt. The golden encodes the interpreter/lite semantics (align down to 64
  # bytes, zero exactly that block). qemu-user is deliberately not used as
  # the oracle here: its DC ZVA block model diverges from Linux (it zeroed
  # the whole test buffer when this golden was produced).
  set(_dczva_expected ${CMAKE_SOURCE_DIR}/tests/smoke/dczva_selftest_arm64.expected)
  bb_guest_program_src(dczva_selftest_arm64 ${BB_AARCH64_CC}
    ${CMAKE_SOURCE_DIR}/tests/smoke/dczva_selftest_arm64.c -march=armv8-a)
  add_test(NAME smoke_arm64_dczva
    COMMAND sh -c "\"$0\" \"$1\" | diff -u \"$2\" -"
            $<TARGET_FILE:bb_program_runner_arm64> ${CMAKE_BINARY_DIR}/guest/dczva_selftest_arm64
            ${_dczva_expected})

  # M3 suite (tests/m3/): static glibc programs exercising threads, signals,
  # faults, memory mapping, futexes and file I/O. Each must print exactly its
  # golden .expected file (stdout + "exit=N"), which follows the kernel and is
  # produced by qemu-aarch64 (corrected where qemu diverges from Linux); see
  # tools/test/m3_oracles.sh and docs/arm64-port.md section 6.
  function(bb_arm64_m3_test name)
    set(src ${CMAKE_SOURCE_DIR}/tests/m3/${name}.c)
    set(out ${CMAKE_BINARY_DIR}/guest/m3_${name})
    add_custom_command(OUTPUT ${out}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/guest
      COMMAND ${BB_AARCH64_CC} -O2 -static -pthread -Wall -Wno-unused-result ${src} -o ${out}
      DEPENDS ${src}
      COMMENT "guest program m3_${name}"
      VERBATIM)
    add_custom_target(guest_m3_${name} ALL DEPENDS ${out})
    set(check "\"$0\" \"$1\" \"$2\" | diff -u \"$3\" -")
    add_test(NAME arm64_m3_${name}
      COMMAND sh -c "${check}" ${CMAKE_SOURCE_DIR}/tests/m3/run_guest.sh
              $<TARGET_FILE:bb_program_runner_arm64> ${out} ${CMAKE_SOURCE_DIR}/tests/m3/${name}.expected)
    set_tests_properties(arm64_m3_${name} PROPERTIES TIMEOUT 120)
    if(BB_QEMU_AARCH64)
      # With tests/m3/<name>.qemu-aarch64.args: only those sections, compared with our runner.
      add_test(NAME arm64_m3_${name}_qemu
        COMMAND ${CMAKE_SOURCE_DIR}/tests/m3/check_oracle.sh ${BB_QEMU_AARCH64}
                $<TARGET_FILE:bb_program_runner_arm64> ${out}
                ${CMAKE_SOURCE_DIR}/tests/m3/${name}.expected
                ${CMAKE_SOURCE_DIR}/tests/m3/${name}.qemu-aarch64.args)
    endif()
  endfunction()

  foreach(t threads signals faults mmap futex fileio process atomics loops flags fp_minmax fp_recip
           fp_round)
    bb_arm64_m3_test(${t})
  endforeach()
else()
  message(STATUS "aarch64-linux-gnu-gcc not found: arm64 smoke test disabled")
endif()
