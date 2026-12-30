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

# FindFastgltf.cmake -- Locate fastgltf (static lib + headers)
#
# Sets:
#   Fastgltf_FOUND
#   FASTGLTF_INCLUDE   -- Include directory
#   FASTGLTF_LIB       -- Static library; may include a separate simdjson
#                         archive when fastgltf was built against an external
#                         simdjson (normally vendored into libfastgltf.a).

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find fastgltf")
endif ()

set (_ROOT "${LIBS_DIR}/fastgltf/install")

find_path (FASTGLTF_INCLUDE fastgltf/core.hpp
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

find_library (FASTGLTF_LIB NAMES fastgltf
   PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)

# Belt-and-suspenders: some fastgltf builds install simdjson as its own static
# lib instead of compiling it into libfastgltf.a.
find_library (_FASTGLTF_SIMDJSON NAMES simdjson fastgltf_simdjson
   PATHS "${_ROOT}/lib" NO_DEFAULT_PATH)
if (_FASTGLTF_SIMDJSON)
   list (APPEND FASTGLTF_LIB ${_FASTGLTF_SIMDJSON})
endif ()

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (Fastgltf DEFAULT_MSG FASTGLTF_INCLUDE FASTGLTF_LIB)

unset (_ROOT)
unset (_FASTGLTF_SIMDJSON)
