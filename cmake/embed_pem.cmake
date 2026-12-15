# Generates a header defining ZETA_PROVIDERS_CA_BUNDLE_LITERAL from a PEM
# file. Invoked at build time with -DPEM_FILE=... -DOUTPUT_FILE=...
if(NOT DEFINED PEM_FILE OR NOT DEFINED OUTPUT_FILE)
  message(FATAL_ERROR "embed_pem.cmake requires PEM_FILE and OUTPUT_FILE")
endif()

file(STRINGS "${PEM_FILE}" _pem_lines)
get_filename_component(_out_dir "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

file(WRITE "${OUTPUT_FILE}" "#pragma once\n")
file(APPEND "${OUTPUT_FILE}" "#define ZETA_PROVIDERS_CA_BUNDLE_LITERAL \\\n")
foreach(_line IN LISTS _pem_lines)
  string(REPLACE "\\" "\\\\" _escaped "${_line}")
  string(REPLACE "\"" "\\\"" _escaped "${_escaped}")
  file(APPEND "${OUTPUT_FILE}" "  \"${_escaped}\\n\" \\\n")
endforeach()
file(APPEND "${OUTPUT_FILE}" "  \"\"\n")
