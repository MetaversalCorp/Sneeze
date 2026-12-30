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

# FindGlslang.cmake — Locate glslang shader compiler
#
# Sets:
#   Glslang_FOUND
#   GLSLANG_VALIDATOR   — Path to glslang executable

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find glslang")
endif ()

# glslang is a HOST tool (runs at build time to compile .comp -> .spv).
# For cross-compile (Android/iOS) the caller must stage a host-arch glslang
# into ${LIBS_DIR}/glslang/install/bin/ before configure — the target-arch
# binary from the Sneeze cross artifact can't run on the build host.
set (_ROOT "${LIBS_DIR}/glslang/install")

find_program (GLSLANG_VALIDATOR glslang
   PATHS "${_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (Glslang DEFAULT_MSG GLSLANG_VALIDATOR)

unset (_ROOT)
