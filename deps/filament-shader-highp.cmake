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
#
# ExternalProject PATCH_COMMAND for filament. Holds punctual-light intensity
# and distance attenuation in highp in the shader sources matc embeds.
# Mobile shaders default to mediump (float16, max 65504): a star sits ~1e11 m
# away with a ~1e22 intensity, so the intensity overflows to Inf and the
# squared distance overflows while the falloff underflows to 0, and the star
# lights nothing on Quest. Desktop shaders are highp already, so this changes
# only the mobile output. The host matc carries these sources, so the patch
# must be in place when the host filament is built.
# Idempotent: already-patched blocks are skipped. Does not move HEAD.
#
# Invoke as:
#   cmake -DSOURCE_DIR=<filament clone> -P filament-shader-highp.cmake

if (NOT DEFINED SOURCE_DIR)
   message (FATAL_ERROR "filament-shader-highp.cmake requires -DSOURCE_DIR=<filament clone>")
endif ()

function (Shader_Patch sFile sOld sNew)
   set (_file "${SOURCE_DIR}/shaders/src/${sFile}")
   if (NOT EXISTS "${_file}")
      message (FATAL_ERROR "filament-shader-highp.cmake: missing ${_file}")
   endif ()

   file (READ "${_file}" _src)
   set (_crlf FALSE)
   if (_src MATCHES "\r\n")
      set (_crlf TRUE)
      string (REPLACE "\r\n" "\n" _src "${_src}")
   endif ()

   string (FIND "${_src}" "${sNew}" _ixNew)
   if (_ixNew EQUAL -1)
      string (FIND "${_src}" "${sOld}" _ixOld)
      if (_ixOld EQUAL -1)
         message (FATAL_ERROR "filament-shader-highp.cmake: expected text not found in ${sFile}. Update this script.")
      endif ()

      string (REPLACE "${sOld}" "${sNew}" _src "${_src}")
      if (_crlf)
         string (REPLACE "\n" "\r\n" _src "${_src}")
      endif ()
      file (WRITE "${_file}" "${_src}")
   endif ()
endfunction ()

Shader_Patch ("common_graphics.fs"
[===[
float computePreExposedIntensity(const highp float intensity, const highp float exposure) {
]===]
[===[
highp float computePreExposedIntensity(const highp float intensity, const highp float exposure) {
]===])

Shader_Patch ("surface_light_punctual.fs"
[===[
float getSquareFalloffAttenuation(float distanceSquare, float falloff) {
    float factor = distanceSquare * falloff;
    float smoothFactor = saturate(1.0 - factor * factor);
]===]
[===[
highp float getSquareFalloffAttenuation(highp float distanceSquare, highp float falloff) {
    highp float factor = distanceSquare * falloff;
    highp float smoothFactor = saturate(1.0 - factor * factor);
]===])

Shader_Patch ("surface_light_punctual.fs"
[===[
float getDistanceAttenuation(const highp vec3 posToLight, float falloff) {
    float distanceSquare = dot(posToLight, posToLight);
    float attenuation = getSquareFalloffAttenuation(distanceSquare, falloff);
]===]
[===[
highp float getDistanceAttenuation(const highp vec3 posToLight, highp float falloff) {
    highp float distanceSquare = dot(posToLight, posToLight);
    highp float attenuation = getSquareFalloffAttenuation(distanceSquare, falloff);
]===])

Shader_Patch ("surface_light_punctual.fs"
[===[
float getDistanceAttenuationNoFar(const highp vec3 posToLight, float falloff) {
    float distanceSquare = dot(posToLight, posToLight);
    float attenuation = getSquareFalloffAttenuation(distanceSquare, falloff);
]===]
[===[
highp float getDistanceAttenuationNoFar(const highp vec3 posToLight, highp float falloff) {
    highp float distanceSquare = dot(posToLight, posToLight);
    highp float attenuation = getSquareFalloffAttenuation(distanceSquare, falloff);
]===])

Shader_Patch ("surface_lighting.fs"
[===[
struct Light {
    vec4 colorIntensity;  // rgb, pre-exposed intensity
    vec3 l;
    float attenuation;
]===]
[===[
struct Light {
    highp vec4 colorIntensity;  // rgb, pre-exposed intensity
    vec3 l;
    highp float attenuation;
]===])

Shader_Patch ("surface_material_inputs.fs"
[===[
struct LightData {
    vec4  colorIntensity;
    vec3  l;
    float NdotL;
    vec3  worldPosition;
    float attenuation;
]===]
[===[
struct LightData {
    highp vec4  colorIntensity;
    vec3  l;
    float NdotL;
    vec3  worldPosition;
    highp float attenuation;
]===])
