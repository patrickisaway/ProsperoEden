# PS5 Lichii - cross-compile Lichii for the console with the title's payload SDK (ps5/tools/setup-sdk.sh).
# The SDK's wrappers add the target, its sysroot and the flags the console needs (emulated TLS, no PLT, no stack
# protector, IEEE denormals); never search the build host's headers or libraries.
# SPDX-License-Identifier: GPL-3.0-or-later
set(CMAKE_SYSTEM_NAME FreeBSD)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER "$ENV{PS5_PAYLOAD_SDK}/bin/prospero-clang")
set(CMAKE_CXX_COMPILER "$ENV{PS5_PAYLOAD_SDK}/bin/prospero-clang++")
set(CMAKE_ASM_COMPILER "$ENV{PS5_PAYLOAD_SDK}/bin/prospero-clang")
set(CMAKE_AR "$ENV{PS5_PAYLOAD_SDK}/bin/prospero-ar")
set(CMAKE_RANLIB "$ENV{PS5_PAYLOAD_SDK}/bin/prospero-ranlib")
set(CMAKE_FIND_ROOT_PATH "$ENV{PS5_PAYLOAD_SDK};$ENV{PS5_LICHII_DEPS}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Configure checks link a console executable (the SDK's wrapper links against the console's libc and kernel stubs),
# so a function the console lacks is found missing; nothing built here runs on the build host.
# Frame pointers: console backtraces are frame-pointer walks. Sections: the link is large.
set(CMAKE_C_FLAGS_INIT "-fno-omit-frame-pointer -ffunction-sections -fdata-sections -march=znver2")
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_C_FLAGS_INIT}")
