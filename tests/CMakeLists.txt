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

zeta_providers_add_test(retry_spec retry_spec_test.cpp)
zeta_providers_add_test(protocol protocol_test.cpp)
zeta_providers_add_test(adapters_spec adapters_spec_test.cpp)
zeta_providers_add_test(broker_spec broker_spec_test.cpp)
zeta_providers_add_test(catalog_spec catalog_spec_test.cpp)
zeta_providers_add_test(dispatch_spec dispatch_spec_test.cpp)
zeta_providers_add_test(discovery_spec discovery_spec_test.cpp)
zeta_providers_add_test(image_spec image_spec_test.cpp)
zeta_providers_add_test(model_catalog_spec model_catalog_spec_test.cpp)
zeta_providers_add_test(fetch_transport fetch_transport_spec_test.cpp)
# Keep loopback fixtures isolated from proxies configured for external traffic.
set_tests_properties(fetch_transport PROPERTIES TIMEOUT 60
  ENVIRONMENT "NO_PROXY=127.0.0.1,localhost,::1;no_proxy=127.0.0.1,localhost,::1")
add_test(NAME count_gate COMMAND ${CMAKE_COMMAND}
  -DTEST_FILE=${CMAKE_BINARY_DIR}/tests/CTestTestfile.cmake
  -DBASELINE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/baseline_count.txt
  -P ${CMAKE_CURRENT_SOURCE_DIR}/count_gate.cmake)
set_tests_properties(retry_spec PROPERTIES TIMEOUT 60)
