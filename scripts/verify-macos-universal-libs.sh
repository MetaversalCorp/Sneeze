#!/usr/bin/env bash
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

# Verify every static archive and dylib under a deps install tree is a fat
# binary containing both arm64 and x86_64 (macOS universal CI).
#
# Host-only or header-only deps are skipped — they are not linked into
# libSneeze (glslang is find_program() only; jwt-cpp/nlohmann-json are headers).
set -euo pipefail

ROOT="${1:?install root (e.g. libs-macos/boringssl/install)}"
if [ ! -d "$ROOT" ]; then
   echo "verify-macos-universal-libs: skip (no directory): $ROOT"
   exit 0
fi

DEP_NAME="$(basename "$(dirname "$ROOT")")"
case "$DEP_NAME" in
   glslang|jwt-cpp|nlohmann-json|SPIRV-Headers|asio|websocketpp|SneezeSDK)
      echo "verify-macos-universal-libs: skip host/headers-only dep: $DEP_NAME"
      exit 0
      ;;
esac

FAIL=0
while IFS= read -r -d '' FILE; do
   INFO=$(lipo -info "$FILE" 2>/dev/null) || continue
   echo "=== $FILE ==="
   echo "$INFO"
   if echo "$INFO" | grep -q "Architectures in the fat file"; then
      echo "$INFO" | grep -q arm64 || { echo "ERROR: missing arm64 in fat file: $FILE"; FAIL=1; }
      echo "$INFO" | grep -q x86_64 || { echo "ERROR: missing x86_64 in fat file: $FILE"; FAIL=1; }
   else
      echo "ERROR: not a universal fat binary: $FILE"
      FAIL=1
   fi
done < <(find "$ROOT" \( -name '*.a' -o -name '*.dylib' \) -print0)

if [ "$FAIL" -ne 0 ]; then
   exit 1
fi
