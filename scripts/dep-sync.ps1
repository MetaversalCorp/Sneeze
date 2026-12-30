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

# Shared helper for build-windows.ps1 and build-android.ps1. Dependency order and
# pins come from the manifest (deps/dependencies.json) via
# tools/DepGraph/depgraph.py, and the read-only checkout gate lives in
# deps/verify.cmake. This file keeps only stamp invalidation.
#
# Every dep tracks on its own whether it is current. Its .done stamp is dropped
# when its own recipe (deps/<dep>.cmake, or a recipe sidecar:
# filament-view-job.cmake, filament-vulkan-import.cmake, filament-shader-highp.cmake,
# rmlui-element-lifetime.cmake) is newer than the stamp,
# and with it the stamps of every dep built on it. Nothing shared, including
# deps/CMakeLists.txt, ever drops a stamp. Needs Get-DepDependents from the
# calling script.

function Update-DepStamps {
   param (
      [Parameter(Mandatory)] [string]   $DepsSourceDir,
      [Parameter(Mandatory)] [string[]] $Deps,
      [Parameter(Mandatory)] [string]   $StampDir
   )

   New-Item -ItemType Directory -Force -Path $StampDir | Out-Null

   $invalidated = New-Object 'System.Collections.Generic.List[string]'

   foreach ($dep in $Deps) {
      $stampFile = Join-Path $StampDir "$dep.done"

      if (Test-Path $stampFile) {
         $stampTime = (Get-Item $stampFile).LastWriteTimeUtc
         $recipe    = @(Join-Path $DepsSourceDir "$dep.cmake")
         if ($dep -eq 'filament') {
            $recipe += Join-Path $DepsSourceDir 'filament-view-job.cmake'
            $recipe += Join-Path $DepsSourceDir 'filament-vulkan-import.cmake'
            $recipe += Join-Path $DepsSourceDir 'filament-shader-highp.cmake'
         }
         if ($dep -eq 'rmlui')    { $recipe += Join-Path $DepsSourceDir 'rmlui-element-lifetime.cmake' }

         $changed = $false
         foreach ($file in $recipe) {
            if ((Test-Path $file) -and (Get-Item $file).LastWriteTimeUtc -gt $stampTime) { $changed = $true }
         }

         if ($changed) {
            Remove-Item -Force -ErrorAction SilentlyContinue $stampFile
            $invalidated.Add("$dep (recipe)")
            foreach ($dependent in Get-DepDependents $dep) {
               $dependentStamp = Join-Path $StampDir "$dependent.done"
               if (Test-Path $dependentStamp) {
                  Remove-Item -Force -ErrorAction SilentlyContinue $dependentStamp
                  $invalidated.Add("$dependent (built on $dep)")
               }
            }
         }
      }
   }

   if ($invalidated.Count -gt 0) {
      Write-Host "  Dep stamps cleared: $($invalidated -join ', ')"
   }
}
