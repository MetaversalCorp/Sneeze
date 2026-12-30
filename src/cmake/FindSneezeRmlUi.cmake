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

# FindSneezeRmlUi.cmake — Locate RmlUi from local build
#
# Sets:
#   SneezeRmlUi_FOUND
#   RMLUI_CORE_LIB       — rmlui core library
#   RMLUI_DEBUGGER_LIB   — rmlui debugger library
#   RMLUI_INCLUDE         — Include directory

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find RmlUi")
endif ()

set (_ROOT "${LIBS_DIR}/RmlUi/install")

find_library (RMLUI_CORE_LIB rmlui
   PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_library (RMLUI_DEBUGGER_LIB rmlui_debugger
   PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_path (RMLUI_INCLUDE RmlUi/Core.h
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (SneezeRmlUi DEFAULT_MSG
   RMLUI_CORE_LIB RMLUI_DEBUGGER_LIB RMLUI_INCLUDE)

unset (_ROOT)
