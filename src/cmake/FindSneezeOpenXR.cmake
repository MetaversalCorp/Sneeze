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

# FindSneezeOpenXR.cmake — Locate OpenXR loader from local build
#
# Sets:
#   SneezeOpenXR_FOUND
#   OPENXR_LOADER_LIB   — Library path
#   OPENXR_INCLUDE       — Include directory

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find OpenXR")
endif ()

set (_ROOT "${LIBS_DIR}/OpenXR-SDK/install")

find_library (OPENXR_LOADER_LIB NAMES openxr_loader openxr_loaderd
   PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_path (OPENXR_INCLUDE openxr/openxr.h
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (SneezeOpenXR DEFAULT_MSG
   OPENXR_LOADER_LIB OPENXR_INCLUDE)

unset (_ROOT)
