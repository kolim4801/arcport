# SPDX-License-Identifier: GPL-3.0-or-later
# Cross-compile to aarch64 Linux (e.g. the Khadas VIM1S, Amlogic S905Y4).
#
# Needs the gcc-aarch64-linux-gnu toolchain and aarch64 SDL2 and zlib dev
# packages in the sysroot (find_package(ZLIB REQUIRED) gates parity-compare).
# These are NOT installed on the x86_64 CI box, so the arm64 build
# is exercised in a Lima arm64 VM / native arm64 runner; tools/ci-local.sh skips
# this configure when the cross compiler is absent.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(_triple aarch64-linux-gnu)
set(CMAKE_C_COMPILER ${_triple}-gcc)

# Look for libraries/headers in the cross sysroot, but run host programs.
set(CMAKE_FIND_ROOT_PATH /usr/${_triple})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Debian multiarch installs the arm64 zlib (zlib1g-dev:arm64) as
# /usr/lib/aarch64-linux-gnu/libz.{a,so} with headers in the shared
# /usr/include — both outside the /usr/aarch64-linux-gnu root, so
# FIND_ROOT_PATH ... ONLY hides them from find_package(ZLIB). Hand the
# paths to CMake as explicit cache vars (the standard cross-compile
# workaround; same candidates as tools/vim1s-cross-build.sh, B-115).
# Skips cleanly when already set via -D, and is a no-op without arm64 zlib
# (find_package(ZLIB REQUIRED) then fails with its usual message).
if(NOT DEFINED ZLIB_LIBRARY)
  foreach(_z /usr/lib/${_triple}/libz.a /usr/${_triple}/lib/libz.a
              /usr/lib/${_triple}/libz.so /usr/${_triple}/lib/libz.so)
    if(EXISTS "${_z}")
      set(ZLIB_LIBRARY "${_z}" CACHE FILEPATH "zlib library (${_triple})")
      break()
    endif()
  endforeach()
endif()
if(NOT DEFINED ZLIB_INCLUDE_DIR)
  foreach(_i /usr/include /usr/${_triple}/include)
    if(EXISTS "${_i}/zlib.h")
      set(ZLIB_INCLUDE_DIR "${_i}" CACHE PATH "zlib headers (${_triple})")
      break()
    endif()
  endforeach()
endif()

# Use the cross pkg-config if present (for SDL2 discovery).
find_program(_pkgconf ${_triple}-pkg-config)
if(_pkgconf)
  set(PKG_CONFIG_EXECUTABLE ${_pkgconf})
endif()
