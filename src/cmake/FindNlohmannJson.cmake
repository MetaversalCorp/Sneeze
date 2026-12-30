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

# FindNlohmannJson.cmake — Locate nlohmann/json headers
#
# Sets:
#   NlohmannJson_FOUND
#   NLOHMANN_JSON_INCLUDE   — Include directory

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find nlohmann/json")
endif ()

set (_ROOT "${LIBS_DIR}/nlohmann-json/install")

find_path (NLOHMANN_JSON_INCLUDE nlohmann/json.hpp
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (NlohmannJson DEFAULT_MSG NLOHMANN_JSON_INCLUDE)

unset (_ROOT)
