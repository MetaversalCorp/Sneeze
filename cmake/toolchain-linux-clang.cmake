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

# Native Linux x86_64 toolchain — clang + libc++
# Same stdlib as macOS and Android NDK.
#
# Prerequisites (Ubuntu 22.04+):
#   sudo apt install clang lld libc++-dev libc++abi-dev
# Prerequisites (Ubuntu 20.04):
#   Install clang-14 from apt.llvm.org, then symlink or use versioned names.
#
# Usage (forwarded by the build scripts; can also be passed directly):
#   cmake -S deps -B deps/builds/linux-x64/release/build -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-linux-clang.cmake
#   cmake -S src  -B builds/linux-x64/build              -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-linux-clang.cmake -G "Ninja Multi-Config"

# Use versioned clang if available (apt.llvm.org on older distros), else bare name
find_program (_clang   NAMES clang clang-14)
find_program (_clangpp NAMES clang++ clang++-14)
find_program (_lld     NAMES lld ld.lld lld-14 ld.lld-14)

set (CMAKE_C_COMPILER   "${_clang}")
set (CMAKE_CXX_COMPILER "${_clangpp}")

set (CMAKE_CXX_FLAGS_INIT "-stdlib=libc++")
set (CMAKE_EXE_LINKER_FLAGS_INIT "-stdlib=libc++ -fuse-ld=lld -Wl,--allow-shlib-undefined")
set (CMAKE_SHARED_LINKER_FLAGS_INIT "-stdlib=libc++ -fuse-ld=lld")
