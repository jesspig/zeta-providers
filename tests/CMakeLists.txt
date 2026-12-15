# Shared stand-in server and TLS fixture for the integration tests.
add_library(zeta_providers_test_support STATIC
  standin_server.cpp
  tls_fixture.cpp)
target_link_libraries(zeta_providers_test_support
  PUBLIC zeta_providers MbedTLS::mbedtls)
target_include_directories(zeta_providers_test_support
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(WIN32)
  target_link_libraries(zeta_providers_test_support PUBLIC ws2_32)
endif()

# Test executables are registered through one helper so the sanitizer
# runtime wiring stays identical for every test (runtime paradigm):
# ASan executables need the Clang runtime DLL directory on PATH at test
# time (Windows), resolved from the compiler resource dir.
function(zeta_providers_add_test name source)
  add_executable(zp_${name} ${source})
  target_link_libraries(zp_${name} PRIVATE zeta_providers zeta_providers_test_support)
  target_include_directories(zp_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../src)
  add_test(NAME ${name} COMMAND zp_${name})
  if(ZETA_PROVIDERS_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir OUTPUT_VARIABLE _zp_resdir OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(EXISTS "${_zp_resdir}/lib/windows")
      set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_append:${_zp_resdir}/lib/windows")
    endif()
  endif()
endfunction()

zeta_providers_add_test(sse_parser sse_parser_test.cpp)
zeta_providers_add_test(normalize normalize_test.cpp)
zeta_providers_add_test(retry_policy retry_policy_test.cpp)
zeta_providers_add_test(streaming streaming_test.cpp)
zeta_providers_add_test(retry retry_test.cpp)
zeta_providers_add_test(cancel cancel_test.cpp)
zeta_providers_add_test(tls tls_test.cpp)
zeta_providers_add_test(hooks hooks_test.cpp)
target_link_libraries(zp_hooks PRIVATE zeta_runtime)
add_test(NAME count_gate COMMAND ${CMAKE_COMMAND}
  -DTEST_FILE=${CMAKE_BINARY_DIR}/tests/CTestTestfile.cmake
  -DBASELINE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/baseline_count.txt
  -P ${CMAKE_CURRENT_SOURCE_DIR}/count_gate.cmake)
set_tests_properties(cancel PROPERTIES TIMEOUT 60)
