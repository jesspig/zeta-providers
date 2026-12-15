# POSIX musl full-static toolchain (CI recipe, preset "musl-static").
#
# Expects a musl cross compiler on PATH (or MUSL_CXX set explicitly),
# for example the musl.cc x86_64-linux-musl toolchain or a distro
# musl-gcc package inside the CI container. The build is fully
# static: CMAKE_EXE_LINKER_FLAGS pins -static, and third-party
# dependencies come only from the pinned submodules.

if(NOT DEFINED MUSL_CXX AND DEFINED ENV{MUSL_CXX})
  set(MUSL_CXX "$ENV{MUSL_CXX}")
endif()
if(NOT MUSL_CXX)
  set(MUSL_CXX "musl-g++")
endif()
string(REPLACE "g++" "gcc" MUSL_C "${MUSL_CXX}")

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER "${MUSL_C}")
set(CMAKE_CXX_COMPILER "${MUSL_CXX}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

add_link_options(-static)
