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

# FindJwtCpp.cmake — Locate jwt-cpp headers from local build.
#
# jwt-cpp is header-only; the depot install copies its include/ tree to
# LIBS_DIR/jwt-cpp/install/include.
#
# Sets:
#   JwtCpp_FOUND
#   JWT_CPP_INCLUDE   — Include directory (headers under jwt-cpp/*)

if (NOT LIBS_DIR)
   message (FATAL_ERROR "LIBS_DIR must be set to find jwt-cpp")
endif ()

set (_ROOT "${LIBS_DIR}/jwt-cpp/install")

find_path (JWT_CPP_INCLUDE jwt-cpp/jwt.h
   PATHS "${_ROOT}/include" NO_DEFAULT_PATH REQUIRED)

include (FindPackageHandleStandardArgs)
find_package_handle_standard_args (JwtCpp DEFAULT_MSG JWT_CPP_INCLUDE)

unset (_ROOT)
