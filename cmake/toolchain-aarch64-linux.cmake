# Copyright 2026 Metaversal Corporation
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Cross-compilation toolchain for Linux aarch64 (ARM 64-bit)
# Uses clang + libc++ — same stdlib as macOS and Android.
#
# Prerequisites (Ubuntu/Debian):
#   sudo apt install clang lld libc++-dev-arm64-cross libc++abi-dev-arm64-cross
#
# Usage (forwarded by the build scripts; can also be passed directly):
#   cmake -S deps -B deps/builds/linux-arm64/release/build -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-linux.cmake
#   cmake -S src  -B builds/linux-arm64/build              -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64-linux.cmake -G "Ninja Multi-Config"

set (CMAKE_SYSTEM_NAME    Linux)
set (CMAKE_SYSTEM_PROCESSOR aarch64)

find_program (_clang   NAMES clang-14 clang)
find_program (_clangpp NAMES clang++-14 clang++)
set (CMAKE_C_COMPILER   "${_clang}")
set (CMAKE_CXX_COMPILER "${_clangpp}")

set (CMAKE_C_COMPILER_TARGET   aarch64-linux-gnu)
set (CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)

# Use libc++ for consistent ABI across Linux/macOS/Android
set (CMAKE_CXX_FLAGS_INIT "-stdlib=libc++")
set (CMAKE_EXE_LINKER_FLAGS_INIT "-stdlib=libc++ -fuse-ld=lld")
set (CMAKE_SHARED_LINKER_FLAGS_INIT "-stdlib=libc++ -fuse-ld=lld")

set (CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set (CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set (CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set (CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
