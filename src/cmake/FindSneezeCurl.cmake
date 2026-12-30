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

# FindSneezeCurl.cmake — Locate curl from local build
#
# Sets:
#   SneezeCurl_FOUND
#   CURL_LIB       — Library path
#   CURL_INCLUDE   — Include directory

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find curl")
endif ()

set (_ROOT "${LIBS_DIR}/curl/install")

if (WIN32)
   find_library (CURL_LIB NAMES libcurl_a libcurl_a-d libcurl libcurl-d
      PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
else ()
   find_library (CURL_LIB NAMES curl
      PATHS "${_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
endif ()

find_path (CURL_INCLUDE curl/curl.h
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (SneezeCurl DEFAULT_MSG CURL_LIB CURL_INCLUDE)

unset (_ROOT)
