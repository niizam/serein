# assembler/Android.bp: generated assembler headers, libberberis_assembler, unit tests.

set(_A ${BB}/assembler)
set(_I ${_A}/instructions)
set(_GEN_ASM ${_A}/gen_asm.py)
set(_GEN_DEPS ${_A}/asm_defs.py)

set(_in_riscv32 ${_I}/insn_def_riscv.json ${_I}/insn_def_rv32.json)
set(_in_riscv64 ${_I}/insn_def_riscv.json ${_I}/insn_def_rv64.json)
set(_in_riscv ${_I}/insn_def_riscv.json)
set(_in_x86_32 ${_I}/insn_def_x86.json ${_I}/insn_def_x86_32.json)
set(_in_x86_64 ${_I}/insn_def_x86.json ${_I}/insn_def_x86_64.json)
set(_in_x86_common ${_I}/insn_def_x86.json)

set(_P berberis/assembler)
# name | mode | outputs | inputs
macro(_asm_gen name mode inputs)
  bb_genrule(NAME ${name} TOOL ${_GEN_ASM} TOOL_DEPS ${_GEN_DEPS}
             ARGS ${mode} OUTPUTS ${ARGN} INPUTS ${${inputs}})
  list(APPEND _asm_gen_targets ${name})
endmacro()

set(_asm_gen_targets)
_asm_gen(bb_asm_gen_riscv32 --binary-assembler _in_riscv32
  ${_P}/gen_assembler_common_riscv-inl.h ${_P}/gen_assembler_rv32-inl.h)
_asm_gen(bb_asm_gen_using_riscv32 --using _in_riscv32 ${_P}/gen_assembler_rv32-using-inl.h)
# riscv64 regenerates gen_assembler_common_riscv-inl.h with the same inputs'
# common part; write it to a separate dir to avoid duplicate OUTPUT rules.
bb_genrule(NAME bb_asm_gen_riscv64 TOOL ${_GEN_ASM} TOOL_DEPS ${_GEN_DEPS}
  ARGS --binary-assembler
  OUTPUTS riscv64_dup/${_P}/gen_assembler_common_riscv-inl.h ${_P}/gen_assembler_rv64-inl.h
  INPUTS ${_in_riscv64})
list(APPEND _asm_gen_targets bb_asm_gen_riscv64)
_asm_gen(bb_asm_gen_using_riscv64 --using _in_riscv64 ${_P}/gen_assembler_rv64-using-inl.h)
_asm_gen(bb_asm_gen_using_riscv --using _in_riscv ${_P}/gen_assembler_riscv-using-inl.h)
_asm_gen(bb_asm_gen_x86_32 --binary-assembler _in_x86_32
  ${_P}/gen_assembler_x86_32_and_x86_64-inl.h ${_P}/gen_assembler_x86_32-inl.h)
_asm_gen(bb_asm_gen_using_x86_32 --using _in_x86_32 ${_P}/gen_assembler_x86_32-using-inl.h)
bb_genrule(NAME bb_asm_gen_x86_64 TOOL ${_GEN_ASM} TOOL_DEPS ${_GEN_DEPS}
  ARGS --binary-assembler
  OUTPUTS x86_64_dup/${_P}/gen_assembler_x86_32_and_x86_64-inl.h ${_P}/gen_assembler_x86_64-inl.h
  INPUTS ${_in_x86_64})
list(APPEND _asm_gen_targets bb_asm_gen_x86_64)
_asm_gen(bb_asm_gen_using_x86_64 --using _in_x86_64 ${_P}/gen_assembler_x86_64-using-inl.h)
_asm_gen(bb_asm_gen_using_x86_common --using _in_x86_common ${_P}/gen_assembler_x86_common-using-inl.h)

add_library(bb_assembler_headers INTERFACE)
target_include_directories(bb_assembler_headers INTERFACE ${_A}/include ${BB_GEN})
target_link_libraries(bb_assembler_headers INTERFACE bb_base_headers)
add_dependencies(bb_assembler_headers ${_asm_gen_targets})

add_library(bb_assembler STATIC ${_A}/machine_code.cc)
target_compile_definitions(bb_assembler PUBLIC ${BB_GUEST_DEFS})
target_link_libraries(bb_assembler PUBLIC bb_assembler_headers)

# Test sources: gen_asm_tests_x86.py <out .S> <out .cc> <inputs> --fast
bb_genrule(NAME bb_asm_test_gen TOOL ${_A}/gen_asm_tests_x86.py TOOL_DEPS ${_GEN_ASM} ${_GEN_DEPS}
  OUTPUTS asm_tests/gen_asm_tests_ref.S asm_tests/gen_asm_tests_test.cc
  INPUTS ${_in_x86_64} TRAILING_ARGS --fast)
set(BB_ASSEMBLER_TEST_SRCS
  ${_A}/assembler_test.cc ${_A}/immediates_test.cc ${_A}/machine_code_test.cc
  ${bb_asm_test_gen_OUTPUTS})
