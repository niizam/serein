# Helpers for translating Soong module definitions.

# bb_genrule(NAME <target> TOOL <script.py> [TOOL_DEPS <py>...] ARGS <args...>
#            OUTPUTS <rel-paths...> INPUTS <files...>)
# Runs `python3 TOOL ARGS... <abs outputs...> <inputs...>`, i.e. Soong's
# "$(location tool) <args> $(out) $(in)" pattern. Outputs land under ${BB_GEN}.
function(bb_genrule)
  cmake_parse_arguments(G "" "NAME;TOOL" "TOOL_DEPS;ARGS;OUTPUTS;INPUTS;TRAILING_ARGS" ${ARGN})
  set(outs)
  foreach(o ${G_OUTPUTS})
    list(APPEND outs ${BB_GEN}/${o})
    get_filename_component(d ${BB_GEN}/${o} DIRECTORY)
    file(MAKE_DIRECTORY ${d})
  endforeach()
  add_custom_command(
    OUTPUT ${outs}
    COMMAND ${Python3_EXECUTABLE} -B ${G_TOOL} ${G_ARGS} ${outs} ${G_INPUTS} ${G_TRAILING_ARGS}
    DEPENDS ${G_TOOL} ${G_TOOL_DEPS} ${G_INPUTS}
    COMMENT "genrule ${G_NAME}"
    VERBATIM)
  add_custom_target(${G_NAME} DEPENDS ${outs})
  set(${G_NAME}_OUTPUTS ${outs} PARENT_SCOPE)
endfunction()

# Prefix a list of paths with a directory.
function(bb_prefix out dir)
  set(r)
  foreach(f ${ARGN})
    list(APPEND r ${dir}/${f})
  endforeach()
  set(${out} ${r} PARENT_SCOPE)
endfunction()
