cmake_minimum_required(VERSION 3.24)

# zeta-providers: unified streaming model-provider layer.
# Third-party dependencies (curl, mbedTLS, zlib) are consumed only from
# pinned Git submodules under third_party/; no FetchContent and no
# build-time downloads. zeta-runtime is consumed from the pinned
# submodule under libs/; zeta-security is consumed as interface shape
# only (headers), per the SPEC constraint that credentials and egress
# decisions arrive through injected hooks.
project(zeta-providers VERSION 0.1.0 LANGUAGES C CXX)

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(ZETA_PROVIDERS_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ZETA_PROVIDERS_BUILD_THIRD_PARTY "Build pinned third-party submodules in-tree" ON)

# Sanitizers apply directory-wide (library, tests and in-tree upstreams
# alike) so every object is instrumented consistently; mixing
# instrumented and plain objects fails to link on Windows.
if(ZETA_PROVIDERS_SANITIZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    message(FATAL_ERROR "ZETA_PROVIDERS_SANITIZERS requires Clang or GNU")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

# Standalone builds are static-first (the musl static recipe reuses the
# same switches); when assembled into a larger tree, the outer build
# keeps control of BUILD_SHARED_LIBS.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND ZETA_PROVIDERS_BUILD_THIRD_PARTY)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared libraries" FORCE)
endif()

if(ZETA_PROVIDERS_BUILD_THIRD_PARTY)
  # --- zlib: static only, exposed to curl as ZLIB::ZLIB ---
  set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  set(ZLIB_BUILD_STATIC ON CACHE BOOL "" FORCE)
  # ON so zlibstatic joins an export set (curl's own export requires it).
  set(ZLIB_INSTALL ON CACHE BOOL "" FORCE)
  add_subdirectory(third_party/zlib)
  if(TARGET zlibstatic AND NOT TARGET ZLIB::ZLIB)
    add_library(ZLIB::ZLIB ALIAS zlibstatic)
  endif()
  if(TARGET zlibstatic)
    # curl resolves zlib through find_package(ZLIB); the in-tree target
    # already exists, so hand the module the eventual archive path.
    set(ZLIB_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib" CACHE PATH "zlib include dir (in-tree)" FORCE)
    set(ZLIB_LIBRARY "$<TARGET_FILE:zlibstatic>" CACHE FILEPATH "zlib library (in-tree)" FORCE)
  endif()

  # --- mbedTLS: static only. curl resolves it through its bundled
  # FindMbedTLS module, so hand that module the in-tree locations
  # (the generated package config only exists at generate time) ---
  set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
  set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
  set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
  set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
  # mbedTLS keys warning flags off the MSVC-simulation id, which
  # CMake sets for the GNU-driver clang on Windows; that driver
  # rejects /W3-style flags. Neutralize the id for this sub-build
  # only (POSIX compilers are unaffected) and restore it after.
  set(_zeta_saved_c_simulate_id "${CMAKE_C_SIMULATE_ID}")
  set(_zeta_saved_cxx_simulate_id "${CMAKE_CXX_SIMULATE_ID}")
  set(CMAKE_C_SIMULATE_ID "")
  set(CMAKE_CXX_SIMULATE_ID "")
  add_subdirectory(third_party/mbedtls)
  set(CMAKE_C_SIMULATE_ID "${_zeta_saved_c_simulate_id}")
  set(CMAKE_CXX_SIMULATE_ID "${_zeta_saved_cxx_simulate_id}")
  set(MBEDTLS_USE_STATIC_LIBS ON CACHE BOOL "" FORCE)
  set(MBEDTLS_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include" CACHE PATH "mbedTLS include dir (in-tree)" FORCE)
  # Plain paths (not $<TARGET_FILE:...>): curl exports these into
  # try_compile scratch projects where the in-tree targets do not
  # exist. Layout follows the mbedtls sub-build output directory.
  set(_zeta_mbedtls_libdir "${CMAKE_BINARY_DIR}/third_party/mbedtls/library")
  if(CMAKE_CONFIGURATION_TYPES)
    string(APPEND _zeta_mbedtls_libdir "/$<CONFIG>")
  endif()
  if(WIN32)
    set(MBEDTLS_LIBRARY "${_zeta_mbedtls_libdir}/mbedtls.lib" CACHE FILEPATH "mbedTLS tls library (in-tree)" FORCE)
    set(MBEDX509_LIBRARY "${_zeta_mbedtls_libdir}/mbedx509.lib" CACHE FILEPATH "mbedTLS x509 library (in-tree)" FORCE)
    set(MBEDCRYPTO_LIBRARY "${_zeta_mbedtls_libdir}/mbedcrypto.lib" CACHE FILEPATH "mbedTLS crypto library (in-tree)" FORCE)
  else()
    set(MBEDTLS_LIBRARY "${_zeta_mbedtls_libdir}/libmbedtls.a" CACHE FILEPATH "mbedTLS tls library (in-tree)" FORCE)
    set(MBEDX509_LIBRARY "${_zeta_mbedtls_libdir}/libmbedx509.a" CACHE FILEPATH "mbedTLS x509 library (in-tree)" FORCE)
    set(MBEDCRYPTO_LIBRARY "${_zeta_mbedtls_libdir}/libmbedcrypto.a" CACHE FILEPATH "mbedTLS crypto library (in-tree)" FORCE)
  endif()

  # --- curl: HTTP(S) only, mbedTLS backend, zlib compression ---
  set(CURL_ENABLE_SSL ON CACHE BOOL "" FORCE)
  # The CMake-config detection default is MSVC-only; our mbedTLS is
  # found through its build-tree package config instead.
  set(CURL_USE_CMAKECONFIG ON CACHE BOOL "" FORCE)
  set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_SCHANNEL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_MBEDTLS ON CACHE BOOL "" FORCE)
  set(CURL_USE_WOLFSSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_GNUTLS OFF CACHE BOOL "" FORCE)
  set(CURL_USE_RUSTLS OFF CACHE BOOL "" FORCE)
  set(CURL_ZLIB ON CACHE STRING "" FORCE)
  set(CURL_BROTLI OFF CACHE STRING "" FORCE)
  set(CURL_ZSTD OFF CACHE STRING "" FORCE)
  set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
  set(CURL_USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
  set(CURL_DISABLE_TESTS ON CACHE BOOL "" FORCE)
  set(CURL_DISABLE_DOCS ON CACHE BOOL "" FORCE)
  set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
  # curl's build-tree export(TARGETS) rejects the in-tree zlibstatic
  # alias graph; the assembled-tree consumption mode needs no export.
  set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/curl)
  # With curl exports disabled its archive is not installed by its
  # own rules; install it alongside so installed consumption can
  # link it (the package config wires it up in that case).
  if(TARGET libcurl_static)
    install(FILES $<TARGET_FILE:libcurl_static>
      DESTINATION ${CMAKE_INSTALL_LIBDIR})
  endif()
else()
  find_package(CURL REQUIRED)
  find_package(ZLIB REQUIRED)
  find_package(MbedTLS REQUIRED)
endif()

# --- zeta-runtime: pinned submodule, consumed as a library ---
set(ZETA_PROVIDERS_TESTING_SAVED ${BUILD_TESTING})
set(BUILD_TESTING OFF)
add_subdirectory(libs/zeta-runtime)
set(BUILD_TESTING ${ZETA_PROVIDERS_TESTING_SAVED})

# --- embedded CA bundle (optional file, generated header) ---
set(ZETA_PROVIDERS_CA_BUNDLE_INC "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/certs/ca-bundle.pem")
  set(ZETA_PROVIDERS_CA_BUNDLE_HPP "${ZETA_PROVIDERS_CA_BUNDLE_INC}/zeta_providers_ca_bundle.hpp")
  add_custom_command(
    OUTPUT "${ZETA_PROVIDERS_CA_BUNDLE_HPP}"
    COMMAND "${CMAKE_COMMAND}"
      "-DPEM_FILE=${CMAKE_CURRENT_SOURCE_DIR}/certs/ca-bundle.pem"
      "-DOUTPUT_FILE=${ZETA_PROVIDERS_CA_BUNDLE_HPP}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_pem.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/certs/ca-bundle.pem"
      "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_pem.cmake"
    COMMENT "Embedding CA bundle into zeta_providers"
    VERBATIM)
  add_custom_target(zeta_providers_ca_bundle DEPENDS "${ZETA_PROVIDERS_CA_BUNDLE_HPP}")
endif()

add_library(zeta_providers
  src/adapters.cpp
  src/broker.cpp
  src/ca_bundle.cpp
  src/catalog.cpp
  src/dispatch.cpp
  src/discovery.cpp
  src/error.cpp
  src/fetch_curl.cpp
  src/image.cpp
  src/model_catalog.cpp
  src/protocol.cpp
  src/registry.cpp
  src/retry.cpp
  src/security_shape.cpp
)
add_library(zeta_providers::zeta_providers ALIAS zeta_providers)

target_include_directories(zeta_providers PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(zeta_providers PUBLIC cxx_std_20)
set_target_properties(zeta_providers PROPERTIES
  CXX_STANDARD 20
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  OUTPUT_NAME zeta_providers)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(zeta_providers PRIVATE -Wall -Wextra -Wpedantic)
elseif(MSVC)
  target_compile_options(zeta_providers PRIVATE /W4)
endif()

# Internal headers live beside the sources and are never installed.
target_include_directories(zeta_providers PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# zeta-security headers are consumed for interface shape only; the
# security library itself is never linked (credentials and egress
# arrive through injected hooks).
target_include_directories(zeta_providers PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libs/zeta-security/include)
# BUILD_INTERFACE: the exported target must not reference the in-tree
# libcurl (not in any export set); the package config re-attaches an
# externally found CURL::libcurl for installed consumption.
target_link_libraries(zeta_providers PRIVATE "$<BUILD_INTERFACE:CURL::libcurl>")
# Public headers include zeta/runtime/value.hpp (message content), so
# the runtime link is part of this library interface.
target_link_libraries(zeta_providers PUBLIC zeta_runtime)
if(ZETA_PROVIDERS_BUILD_THIRD_PARTY)
  # mbedcrypto PUBLIC-links these in-tree archives; curl consumes
  # mbedTLS by file path, so pull them in explicitly for final links.
  foreach(_zeta_extra_archive everest p256m)
    if(TARGET ${_zeta_extra_archive})
      # BUILD_INTERFACE keeps the export check out of this build-only
      # link dependency (the archives are not installed separately).
      target_link_libraries(zeta_providers PRIVATE "$<BUILD_INTERFACE:${_zeta_extra_archive}>")
    endif()
  endforeach()
endif()
if(TARGET zeta_providers_ca_bundle)
  add_dependencies(zeta_providers zeta_providers_ca_bundle)
  target_include_directories(zeta_providers PRIVATE "${ZETA_PROVIDERS_CA_BUNDLE_INC}")
  target_compile_definitions(zeta_providers PRIVATE ZETA_PROVIDERS_HAVE_CA_BUNDLE=1)
endif()

find_package(Threads REQUIRED)
target_link_libraries(zeta_providers PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(zeta_providers PRIVATE ws2_32)
endif()

install(TARGETS zeta_providers EXPORT zeta-providers-targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT zeta-providers-targets
  FILE zeta-providers-targets.cmake
  NAMESPACE zeta_providers::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-providers)
configure_package_config_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/zeta-providers-config.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/zeta-providers-config.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-providers)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/zeta-providers-config-version.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/zeta-providers-config.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/zeta-providers-config-version.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-providers)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
