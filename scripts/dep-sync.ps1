# Copyright 2026 Metaversal Corporation
#
# Shared helper for build-windows.ps1. Dependency order and pins now come from
# the manifest (deps/dependencies.json) via tools/DepGraph/depgraph.py, and the
# read-only checkout gate lives in deps/verify.cmake -- so the old
# $DepsOrdered-vs-CMake cross-check and pin regexes are gone. This file keeps
# only stamp invalidation: drop a dep's .done stamp when its recipe, a recipe
# sidecar (the PATCH_COMMAND scripts in $DepSidecars), or the deps CMakeLists
# changed, so the next -Deps rebuilds it.
#
# The CMakeLists check compares contents, not times, and leaves out the
# SNEEZE_DEPS list: adding or removing a dep builds only that dep, while any
# other edit still rebuilds every dep. The hash is kept beside the stamps; with
# none recorded yet, the old rule applies (CMakeLists newer than the stamp).

# Keep in step with the sidecar list in scripts/ci-dep-fingerprint.sh.
$DepSidecars = @{
   'filament' = @('filament-view-job.cmake', 'filament-vulkan-import.cmake', 'filament-shader-highp.cmake')
   'rmlui'    = @('rmlui-element-lifetime.cmake')
}

function Get-DepCMakeHash ([string] $DepsSourceDir) {
   $text   = [IO.File]::ReadAllText((Join-Path $DepsSourceDir 'CMakeLists.txt')) -replace "`r`n", "`n"
   $text   = [regex]::Replace($text, '(?ms)^set \(SNEEZE_DEPS\b.*?^\)', '')
   $sha    = [Security.Cryptography.SHA256]::Create()
   $result = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text))) -replace '-', ''
   return $result
}

function Update-DepStamps {
   param (
      [Parameter(Mandatory)] [string]   $DepsSourceDir,
      [Parameter(Mandatory)] [string[]] $Deps,
      [Parameter(Mandatory)] [string]   $StampDir
   )

   New-Item -ItemType Directory -Force -Path $StampDir | Out-Null

   $cmakeLists  = Get-Item (Join-Path $DepsSourceDir 'CMakeLists.txt')
   $hashFile    = Join-Path $StampDir 'CMakeLists.hash'
   $hash        = Get-DepCMakeHash $DepsSourceDir
   $hashKnown   = Test-Path $hashFile
   $hashChanged = $hashKnown -and ((Get-Content -Raw $hashFile).Trim() -ne $hash)
   $invalidated = New-Object 'System.Collections.Generic.List[string]'

   foreach ($dep in $Deps) {
      $cmakeFile = Join-Path $DepsSourceDir "$dep.cmake"
      $stampFile = Join-Path $StampDir "$dep.done"

      if (-not (Test-Path $stampFile)) {
         continue
      }

      $stampTime = (Get-Item $stampFile).LastWriteTimeUtc
      $reason    = $null

      if ((Test-Path $cmakeFile) -and (Get-Item $cmakeFile).LastWriteTimeUtc -gt $stampTime) {
         $reason = 'recipe'
      }
      elseif ($DepSidecars.ContainsKey($dep)) {
         foreach ($name in $DepSidecars[$dep]) {
            $sidecar = Join-Path $DepsSourceDir $name
            if ((Test-Path $sidecar) -and (Get-Item $sidecar).LastWriteTimeUtc -gt $stampTime) {
               $reason = 'recipe'
            }
         }
      }
      if (-not $reason) {
         if ($hashKnown) {
            if ($hashChanged) { $reason = 'CMakeLists' }
         }
         elseif ($cmakeLists.LastWriteTimeUtc -gt $stampTime) {
            $reason = 'CMakeLists'
         }
      }

      if ($reason) {
         Remove-Item -Force -ErrorAction SilentlyContinue $stampFile
         $invalidated.Add("$dep ($reason)")
      }
   }

   if ($invalidated.Count -gt 0) {
      Write-Host "  Dep stamps cleared (newer CMake): $($invalidated -join ', ')"
   }

   Set-Content -NoNewline -Path $hashFile -Value $hash
}
