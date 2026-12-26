#!/usr/bin/env bash
# Apply the Scene Assembler reflectance tweak onto the current Halogen checkout.
# Safe to run repeatedly; skips when physicallyBased.mat already has trim logic.
# Does not move the Halogen pin and does not turn off MSAA, bloom, or shadows.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HALOGEN="${HALOGEN_ROOT:-$ROOT/deps/repos/Halogen}"
PATCH="$(dirname "$0")/opennexus-pbr-viewport.patch"

if [[ ! -d "$HALOGEN/.git" ]]; then
   echo "[halogen-pbr] skip: no Halogen git checkout at $HALOGEN"
   exit 0
fi

if rg -q 'isTrim' "$HALOGEN/src/materials/physicallyBased.mat" 2>/dev/null; then
   echo "[halogen-pbr] already applied"
   exit 0
fi

echo "[halogen-pbr] applying patch to $HALOGEN"
cd "$HALOGEN"
git apply "$PATCH"
echo "[halogen-pbr] done — rebuild Halogen (scripts/build-linux.sh --only halogen)"
