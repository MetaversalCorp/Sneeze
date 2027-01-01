// Copyright 2026 Metaversal Corporation
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// ------------------------------------------------------------------------------------------------------------------------------------------------------
//  FILAMENT THREADING AND VSYNC CONSTRAINTS
// ------------------------------------------------------------------------------------------------------------------------------------------------------
//
//  Filament's API is not thread-safe. All Filament API calls for a given engine instance must be made from a single dedicated thread. Filament
//  offloads GPU work to an internal render thread, but the caller-facing API (beginFrame, render, endFrame) is a serial command queue. This
//  means all ANARI calls across all viewports must be serialized onto one compositor agent (agent 0). Multiple agents calling anariRenderFrame
//  concurrently against the same Filament engine will crash.
//
//  Filament's Vulkan backend hardcodes VK_PRESENT_MODE_FIFO_KHR (vsync ON) in VulkanPlatformSwapChainImpl.cpp. FIFO blocks beginFrame() until
//  the display's vsync releases a swapchain image - approximately 16.67ms at 60 Hz. This wait is baked into anariRenderFrame (not
//  anariFrameReady, which returns instantly). With one viewport, the compositor achieves 60 FPS with 16.5ms of idle vsync wait per frame.
//
//  THE PROBLEM: With N viewports rendered sequentially on one thread, each anariRenderFrame incurs its own vsync wait, so total frame time
//  is N * 16ms. Ten viewports = 6 FPS each. The vsync wait is a per-viewport multiplier, not a shared constant.
//
//  PROPOSED SOLUTIONS:
//
//  1. MAILBOX PRESENT MODE (preferred). Modify MetaversalCorp/filament to use VK_PRESENT_MODE_MAILBOX_KHR instead of FIFO_KHR. Mailbox
//     doesn't tear and doesn't block - the GPU renders as fast as it can, only the latest frame is shown at vsync. anariRenderFrame would
//     return in under 1ms. All viewports could render within a single vsync interval. Trade-off: the compositor would need its own frame
//     pacing (the metronome already provides infrastructure for this).
//
//  2. OFFSCREEN READBACK PATH. Render to ANARI framebuffers instead of native swapchains. No Filament swapchain = no per-viewport vsync.
//     The compositor reads pixels back and the host application presents them. This path already exists as the non-native-surface fallback.
//
//  3. HYBRID. Foreground viewport gets native surface rendering (direct GPU-to-screen). Background viewports render offscreen at reduced
//     priority. Only one viewport ever pays the vsync cost.
//
// ------------------------------------------------------------------------------------------------------------------------------------------------------

#include "AnariRenderer.h"
#include "hud/HudDisplay.h"
#include "scene/RmcObject.h"
#include "ui/Ui_Context.h"
#include <anari/anari.h>
#include <algorithm>
#include <set>
#include <unordered_set>

#define ANARI_RENDERER_TYPE ANARI_DATA_TYPE_DEFINE(514)
#undef ANARI_RENDERER

using namespace SNEEZE;

using RENDERER = VIEWPORT::RENDERER;

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define SNEEZE_ANARI_OVERRIDE_LIBDIR 1
#include <dlfcn.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#define ANARI_LOGE(fmt, ...) __android_log_print (ANDROID_LOG_ERROR, "Sneeze.Anari", fmt, ##__VA_ARGS__)
#define ANARI_LOGI(fmt, ...) __android_log_print (ANDROID_LOG_INFO,  "Sneeze.Anari", fmt, ##__VA_ARGS__)
#endif

#if defined(SNEEZE_ANARI_OVERRIDE_LIBDIR)
// ANARI's anchor-based lib-path detection uses dlsym(RTLD_DEFAULT, "_anari_anchor")
// + dladdr to find the dir it should dlopen devices from. That is unreliable when
// anari_static is linked into the main binary (Android linker-namespace isolation;
// iOS main-binary dir vs bundle Frameworks/ dir). Resolve the dir ourselves and
// pass it to anariLoadLibrary via the "name,path/" comma syntax.
static std::string GetLocalLibDir ()
{
   std::string sDir;
   Dl_info info;
   if (dladdr ((const void*) &GetLocalLibDir, &info) && info.dli_fname)
   {
      std::string sPath = info.dli_fname;
      auto nSlash = sPath.rfind ('/');
      if (nSlash != std::string::npos)
      {
         sDir = sPath.substr (0, nSlash + 1);
#if defined(__APPLE__) && TARGET_OS_IPHONE
         // iOS: dylibs are bundled in <App>.app/Frameworks/
         sDir += "Frameworks/";
#endif
      }
   }
   return sDir;
}
#endif

// ---------------------------------------------------------------------------
//  Retained scene state - ANARI objects that persist across frames
// ---------------------------------------------------------------------------

struct RENDERER::ANARI::SCENE_STATE
{
   bool bBuilt = false;
   bool bMorphGpu = false;

   ANARIArray1D  pSharedPositionArray = nullptr;
   ANARIArray1D  pSharedNormalArray   = nullptr;
   ANARIArray1D  pSharedIndexArray    = nullptr;

   ANARIArray1D  pBoxPositionArray = nullptr;
   ANARIArray1D  pBoxNormalArray   = nullptr;
   ANARIArray1D  pBoxIndexArray    = nullptr;

   ANARIArray1D  pQuadPositionArray = nullptr;
   ANARIArray1D  pQuadNormalArray   = nullptr;
   ANARIArray1D  pQuadUvArray       = nullptr;
   ANARIArray1D  pQuadIndexArray    = nullptr;

   std::vector<ANARILight> aLight;
   ANARIArray1D            pLightArray = nullptr;

   // Untextured spheres, curves and the star field are direct world surfaces
   // (no instance): adding or dropping one is a scene add/remove in Halogen,
   // and a geometry re-upload rebuilds only that surface's renderable.
   ANARIArray1D  pWorldSurfaceArray = nullptr;
   std::vector<ANARISurface> aWorldSurfaceHandle;  // host storage for pWorldSurfaceArray

   ANARIArray1D  pWorldInstanceArray = nullptr;
   std::vector<ANARIInstance> aWorldInstanceHandle; // host storage for pWorldInstanceArray
   size_t nBox_Bound = 0;                           // box pool slots included in the last bind

   // Handles awaiting release, outer-to-inner. Halogen no longer flushAndWait
   // on the native swapchain, so GPU may still be drawing the previous one or
   // two frames. aRetire is this frame's doomed objects; DrainRetired releases
   // only the generation that has aged two presented frames.
   std::vector<ANARIObject> aRetire;
   std::vector<ANARIObject> aRetireHold;
   std::vector<ANARIObject> aRetireGpu;

   // Spheres and curves are keyed by their data's qwKey. nSync is the last
   // sync pass that saw the entry; an entry left behind by a pass is retired.
   // bEmissive and rgbColor are fixed into the material when the entry is
   // created, and a textured entry's vertex colours are baked for its shape,
   // so a change to any of them recreates that one entry.
   struct SPHERE_ENTRY
   {
      uint64_t       nSync        = 0;
      bool           bTextured    = false;
      bool           bEmissive    = false;
      RGB            rgbColor     = {};
      const uint8_t* pTextureKey  = nullptr;
      ANARIGeometry  pGeometry    = nullptr;
      ANARIArray1D   pColorArray  = nullptr;
      ANARIMaterial  pMaterial    = nullptr;
      ANARISurface   pSurface     = nullptr;
      ANARIGroup     pGroup       = nullptr;
      ANARIInstance  pInstance    = nullptr;

      // The shape a textured entry's vertex colours were baked for (see
      // Sphere_Shape).
      ECLIPS3::FDIAGONAL3 fd3Shape       = { 1.0f, 1.0f, 1.0f, };

      // Last centre+radii pushed to ANARI. SPHERE_DATA is rebuilt from scratch
      // every frame, so it has no stable address -- unlike the glTF mesh path,
      // which keys off its persistent vertex-buffer pointer. Compare by value.
      ECLIPS3::FPOINT3    fp3Comm        = { 0.0f, 0.0f, 0.0f, };
      ECLIPS3::FDIAGONAL3 fd3CommR       = { 0.0f, 0.0f, 0.0f, };

      // Last orientation (3x3 basis columns) pushed to ANARI. A textured sphere
      // rides its body's spin, so the update guard must react to orientation,
      // not just centre+radii. Identity start.
      ECLIPS3::FMATRIX33  fm33CommOrient = { { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f, } };

   };

   struct CURVE_ENTRY
   {
      uint64_t      nSync       = 0;
      ANARIGeometry pGeometry   = nullptr;
      ANARIMaterial pMaterial   = nullptr;
      ANARISurface  pSurface    = nullptr;
      RGB           rgbColor    = {};
      std::vector<CURVE_POINT> aPointComm;   // last-committed control points
   };

   struct BOX_ENTRY
   {
      ANARIGeometry      pGeometry = nullptr;
      ANARIMaterial      pMaterial = nullptr;
      ANARISurface       pSurface  = nullptr;
      ANARIGroup         pGroup    = nullptr;
      ANARIInstance      pInstance = nullptr;
      ECLIPS3::FMATRIX44 mComm     = {};   // last-committed world transform
      RGB                rgbComm   = {};   // last-committed colour (debug boxes change type as the camera moves)
   };

   // One in-scene UI panel: an unlit, alpha-blended textured quad. Geometry is
   // the shared unit quad (pQuad* arrays); each panel owns its image/sampler/
   // material/instance. qwObjectIx is the panel's identity -- the emitting node,
   // which outlives any one UI_PANEL and any one pixel buffer. pPixelKey and
   // nSerial say which raster this entry currently holds on the GPU; either one
   // differing from the incoming panel means the image needs re-uploading.
   // Identity is deliberately not the pixel pointer: a destroyed panel's buffer
   // address is handed straight back out to the next panel of the same size.
   struct PANEL_ENTRY
   {
      uint64_t           qwObjectIx  = 0;
      const uint8_t*     pPixelKey   = nullptr;
      uint32_t           nSerial     = 0;
      int                nWidth      = 0;
      int                nHeight     = 0;
      uint8_t            bFilter     = PANEL_PROPERTIES::kMIPMAP;
      ANARIArray2D       pImageArray = nullptr;
      ANARIArray2D       pImage_Ping = nullptr;
      ANARISampler       pSampler    = nullptr;
      ANARIGeometry      pGeometry   = nullptr;
      ANARIMaterial      pMaterial   = nullptr;
      ANARISurface       pSurface    = nullptr;
      ANARIGroup         pGroup      = nullptr;
      ANARIInstance      pInstance   = nullptr;
      ECLIPS3::FMATRIX44 mComm       = {};   // last-committed world transform

   };

   // One placed glTF instance. Rigid draws keep one instance per primitive.
   // Skinned draws that share pInstanceOwner+nSkin fold into one instance whose
   // group lists every surface of that skeleton, so Halogen commitParameters /
   // setBones runs once per avatar rather than once per clothing/face/hair
   // primitive. Geometry arrays, materials, and surfaces are borrowed from
   // mapGeometry / mapGroup (refcounted) so the same primitive instanced N
   // times uploads once. bone.matrix is borrowed from mapBone, keyed by
   // pInstanceOwner+nSkin. pSkinGroup is the multi-surface group owned by this
   // entry; aSurfaceKey lists the mapGroup keys it holds. Rigid entries leave
   // those empty and use GroupKey for the single borrowed group.
   struct MESH_GEOMETRY_KEY
   {
      const float*    pfPosition    = nullptr;
      const float*    pfNormal      = nullptr;
      const float*    pfTexCoord    = nullptr;
      const float*    pfTexCoord1   = nullptr;
      const float*    pfTangent     = nullptr;
      const float*    pfColor       = nullptr;
      const uint16_t* puJoint       = nullptr;
      const float*    pfWeight      = nullptr;
      const uint32_t* puIndex       = nullptr;
      const float*    pfMorphPosition = nullptr;
      const void*     pBakeOwner    = nullptr;
      uint32_t        uCount_Vertex = 0;
      uint32_t        uCount_Index  = 0;
      uint32_t        uCount_Morph  = 0;
      uint32_t        nBakeDrawIx   = 0;
      uint32_t        nBakeWeightHash = 0;
      DEP::GLTF_PRIMITIVE::eTOPOLOGY eTopology = DEP::GLTF_PRIMITIVE::kTRIANGLES;

      bool operator== (const MESH_GEOMETRY_KEY& other) const
      {
         return pfPosition    == other.pfPosition
             && pfNormal      == other.pfNormal
             && pfTexCoord    == other.pfTexCoord
             && pfTexCoord1   == other.pfTexCoord1
             && pfTangent     == other.pfTangent
             && pfColor       == other.pfColor
             && puJoint       == other.puJoint
             && pfWeight      == other.pfWeight
             && puIndex       == other.puIndex
             && pfMorphPosition == other.pfMorphPosition
             && pBakeOwner    == other.pBakeOwner
             && uCount_Vertex == other.uCount_Vertex
             && uCount_Index  == other.uCount_Index
             && uCount_Morph  == other.uCount_Morph
             && nBakeDrawIx   == other.nBakeDrawIx
             && nBakeWeightHash == other.nBakeWeightHash
             && eTopology     == other.eTopology;
      }
   };

   struct MESH_GEOMETRY_KEY_HASH
   {
      size_t operator() (const MESH_GEOMETRY_KEY& Key) const
      {
         size_t n = reinterpret_cast<size_t> (Key.pfPosition);
         n ^= reinterpret_cast<size_t> (Key.pfNormal)    + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfTexCoord)  + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfTexCoord1) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfTangent)   + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfColor)     + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.puJoint)     + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfWeight)   + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.puIndex)    + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pfMorphPosition) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pBakeOwner) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.uCount_Vertex)    + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.uCount_Index)     + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.uCount_Morph)     + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.nBakeDrawIx)      + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.nBakeWeightHash)  + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eTopology)        + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   struct MESH_GROUP_KEY
   {
      MESH_GEOMETRY_KEY Geometry;
      const uint8_t*    pbTexture  = nullptr;
      const uint8_t*    pbEmissive = nullptr;
      const uint8_t*    pbMetallicRoughness = nullptr;
      const uint8_t*    pbNormal    = nullptr;
      const uint8_t*    pbOcclusion = nullptr;
      DEP::GLTF_TEXTURE::eWRAP eTextureWrapS  = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP eTextureWrapT  = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP eEmissiveWrapS = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP eEmissiveWrapT = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eFILTER eTextureFilter  = DEP::GLTF_TEXTURE::kLINEAR;
      DEP::GLTF_TEXTURE::eFILTER eEmissiveFilter = DEP::GLTF_TEXTURE::kLINEAR;
      int               nTextureTexCoord  = 0;
      int               nEmissiveTexCoord  = 0;
      float             aTextureUvMatrix[9]  = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
      float             aEmissiveUvMatrix[9] = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
      MESH_MAP          mapMetallicRoughness;
      MESH_MAP          mapNormal;
      MESH_MAP          mapOcclusion;
      float             fBaseR     = 1.0f;
      float             fBaseG     = 1.0f;
      float             fBaseB     = 1.0f;
      float             fBaseA     = 1.0f;
      float             fMetallic  = 1.0f;
      float             fRoughness = 1.0f;
      float             fEmissiveR = 0.0f;
      float             fEmissiveG = 0.0f;
      float             fEmissiveB = 0.0f;
      float             fNormalScale = 1.0f;
      float             fOcclusionStrength = 1.0f;
      bool                       bUnlit        = false;
      bool                       bDoubleSided  = false;
      DEP::GLTF_MATERIAL::eALPHA eAlpha        = DEP::GLTF_MATERIAL::kOPAQUE;
      float                      fAlphaCutoff  = 0.5f;

      bool operator== (const MESH_GROUP_KEY& other) const
      {
         return Geometry    == other.Geometry
             && pbTexture   == other.pbTexture
             && pbEmissive  == other.pbEmissive
             && pbMetallicRoughness == other.pbMetallicRoughness
             && pbNormal    == other.pbNormal
             && pbOcclusion == other.pbOcclusion
             && eTextureWrapS  == other.eTextureWrapS
             && eTextureWrapT  == other.eTextureWrapT
             && eEmissiveWrapS == other.eEmissiveWrapS
             && eEmissiveWrapT == other.eEmissiveWrapT
             && eTextureFilter  == other.eTextureFilter
             && eEmissiveFilter == other.eEmissiveFilter
             && nTextureTexCoord == other.nTextureTexCoord
             && nEmissiveTexCoord == other.nEmissiveTexCoord
             && std::memcmp (aTextureUvMatrix, other.aTextureUvMatrix, sizeof (aTextureUvMatrix)) == 0
             && std::memcmp (aEmissiveUvMatrix, other.aEmissiveUvMatrix, sizeof (aEmissiveUvMatrix)) == 0
             && mapMetallicRoughness.pbPixels == other.mapMetallicRoughness.pbPixels
             && mapMetallicRoughness.nTexCoord == other.mapMetallicRoughness.nTexCoord
             && mapMetallicRoughness.eWrapS == other.mapMetallicRoughness.eWrapS
             && mapMetallicRoughness.eWrapT == other.mapMetallicRoughness.eWrapT
             && mapMetallicRoughness.eFilter == other.mapMetallicRoughness.eFilter
             && std::memcmp (mapMetallicRoughness.aUvMatrix, other.mapMetallicRoughness.aUvMatrix, sizeof (mapMetallicRoughness.aUvMatrix)) == 0
             && mapNormal.pbPixels == other.mapNormal.pbPixels
             && mapNormal.nTexCoord == other.mapNormal.nTexCoord
             && mapNormal.eWrapS == other.mapNormal.eWrapS
             && mapNormal.eWrapT == other.mapNormal.eWrapT
             && mapNormal.eFilter == other.mapNormal.eFilter
             && std::memcmp (mapNormal.aUvMatrix, other.mapNormal.aUvMatrix, sizeof (mapNormal.aUvMatrix)) == 0
             && mapOcclusion.pbPixels == other.mapOcclusion.pbPixels
             && mapOcclusion.nTexCoord == other.mapOcclusion.nTexCoord
             && mapOcclusion.eWrapS == other.mapOcclusion.eWrapS
             && mapOcclusion.eWrapT == other.mapOcclusion.eWrapT
             && mapOcclusion.eFilter == other.mapOcclusion.eFilter
             && std::memcmp (mapOcclusion.aUvMatrix, other.mapOcclusion.aUvMatrix, sizeof (mapOcclusion.aUvMatrix)) == 0
             && fBaseR      == other.fBaseR
             && fBaseG      == other.fBaseG
             && fBaseB      == other.fBaseB
             && fBaseA      == other.fBaseA
             && fMetallic   == other.fMetallic
             && fRoughness  == other.fRoughness
             && fEmissiveR  == other.fEmissiveR
             && fEmissiveG  == other.fEmissiveG
             && fEmissiveB  == other.fEmissiveB
             && fNormalScale == other.fNormalScale
             && fOcclusionStrength == other.fOcclusionStrength
             && bUnlit      == other.bUnlit
             && bDoubleSided == other.bDoubleSided
             && eAlpha      == other.eAlpha
             && fAlphaCutoff == other.fAlphaCutoff;
      }
   };

   struct MESH_GROUP_KEY_HASH
   {
      MESH_GEOMETRY_KEY_HASH GeometryHash;

      size_t operator() (const MESH_GROUP_KEY& Key) const
      {
         size_t n = GeometryHash (Key.Geometry);
         n ^= reinterpret_cast<size_t> (Key.pbTexture) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pbEmissive) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pbMetallicRoughness) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pbNormal) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= reinterpret_cast<size_t> (Key.pbOcclusion) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eTextureWrapS) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eTextureWrapT) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.nTextureTexCoord) + 0x9e3779b9u + (n << 6) + (n >> 2);
         uint32_t nBits = 0;
         std::memcpy (&nBits, &Key.fBaseR, sizeof (nBits)); n ^= static_cast<size_t> (nBits) + 0x9e3779b9u + (n << 6) + (n >> 2);
         std::memcpy (&nBits, &Key.fMetallic, sizeof (nBits)); n ^= static_cast<size_t> (nBits) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.bUnlit) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.bDoubleSided) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eAlpha) + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   struct TEXTURE_KEY
   {
      const uint8_t*              pbPixels = nullptr;
      DEP::GLTF_TEXTURE::eWRAP    eWrapS    = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP    eWrapT    = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eFILTER  eFilter   = DEP::GLTF_TEXTURE::kLINEAR;
      bool                       bSrgb     = false;
      int                        nTexCoord = 0;
      float                      aUvMatrix[9] = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };

      bool operator== (const TEXTURE_KEY& other) const
      {
         return pbPixels == other.pbPixels
             &&  eWrapS  == other.eWrapS
             &&  eWrapT  == other.eWrapT
             &&  eFilter == other.eFilter
             &&  bSrgb   == other.bSrgb
             &&  nTexCoord == other.nTexCoord
             &&  std::memcmp (aUvMatrix, other.aUvMatrix, sizeof (aUvMatrix)) == 0;
      }
   };

   struct TEXTURE_KEY_HASH
   {
      size_t operator() (const TEXTURE_KEY& Key) const
      {
         size_t n = reinterpret_cast<size_t> (Key.pbPixels);
         n ^= static_cast<size_t> (Key.eWrapS) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eWrapT) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.eFilter) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.bSrgb) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.nTexCoord) + 0x9e3779b9u + (n << 6) + (n >> 2);
         uint32_t nBits = 0;
         std::memcpy (&nBits, &Key.aUvMatrix[0], sizeof (nBits));
         n ^= static_cast<size_t> (nBits) + 0x9e3779b9u + (n << 6) + (n >> 2);
         std::memcpy (&nBits, &Key.aUvMatrix[2], sizeof (nBits));
         n ^= static_cast<size_t> (nBits) + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   struct MESH_GEOMETRY_GPU
   {
      ANARIArray1D  pPositionArray = nullptr;
      ANARIArray1D  pNormalArray   = nullptr;
      ANARIArray1D  pUvArray       = nullptr;
      ANARIArray1D  pUv1Array      = nullptr;
      ANARIArray1D  pTangentArray  = nullptr;
      ANARIArray1D  pColorArray    = nullptr;
      ANARIArray1D  pJointArray    = nullptr;
      ANARIArray1D  pWeightArray   = nullptr;
      ANARIArray1D  pIndexArray    = nullptr;
      ANARIArray1D  pMorphPositionArray = nullptr;
      ANARIArray1D  pMorphNormalArray   = nullptr;
      ANARIArray1D  pMorphTangentArray  = nullptr;
      ANARIGeometry pGeometry      = nullptr;
      int           nRef           = 0;
   };

   struct MESH_GROUP_GPU
   {
      MESH_GEOMETRY_KEY GeometryKey;
      TEXTURE_KEY       keyTexture;
      TEXTURE_KEY       keyEmissive;
      TEXTURE_KEY       keyMetallicRoughness;
      TEXTURE_KEY       keyNormal;
      TEXTURE_KEY       keyOcclusion;
      ANARIMaterial     pMaterial   = nullptr;
      ANARISurface      pSurface    = nullptr;
      ANARIGroup        pGroup      = nullptr;
      int               nRef        = 0;
   };

   struct MESH_BONE_KEY
   {
      const void* pOwner = nullptr;
      int         nSkin  = -1;

      bool operator== (const MESH_BONE_KEY& other) const
      {
         return pOwner == other.pOwner
             && nSkin  == other.nSkin;
      }
   };

   struct MESH_BONE_KEY_HASH
   {
      size_t operator() (const MESH_BONE_KEY& Key) const
      {
         size_t n = reinterpret_cast<size_t> (Key.pOwner);
         n ^= static_cast<size_t> (Key.nSkin) + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   struct MESH_BONE_GPU
   {
      ANARIArray1D       pBoneArray  = nullptr;
      uint32_t           uCount_Bone = 0;
      std::vector<float> aBoneComm;
      int                nRef        = 0;
   };

   struct MESH_ENTRY
   {
      const void*                 pInstanceOwner = nullptr;
      uint32_t                    nDrawIx        = 0;
      MESH_GROUP_KEY              GroupKey       = {};
      std::vector<MESH_GROUP_KEY> aSurfaceKey;
      ANARIGroup                  pSkinGroup     = nullptr;
      ANARIInstance               pInstance      = nullptr;
      ANARIArray1D                pBoneArray     = nullptr;
      ANARIArray1D                pMorphArray    = nullptr;
      uint32_t                    uCount_Bone    = 0;
      uint32_t                    uCount_Morph   = 0;
      int                         nSkin          = -1;
      ECLIPS3::FMATRIX44          mComm          = {};
      std::vector<float>          aBoneComm;
      std::vector<float>          aMorphComm;
   };

   struct MESH_MORPH_KEY
   {
      const void* pOwner  = nullptr;
      uint32_t    nDrawIx = 0;

      bool operator== (const MESH_MORPH_KEY& other) const
      {
         return pOwner == other.pOwner
             && nDrawIx == other.nDrawIx;
      }
   };

   struct MESH_MORPH_KEY_HASH
   {
      size_t operator() (const MESH_MORPH_KEY& Key) const
      {
         size_t n = reinterpret_cast<size_t> (Key.pOwner);
         n ^= static_cast<size_t> (Key.nDrawIx) + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   struct MESH_MORPH_GPU
   {
      ANARIArray1D       pMorphArray  = nullptr;
      uint32_t           uCount_Morph = 0;
      std::vector<float> aMorphComm;
      int                nRef         = 0;
   };

   // Deduped GPU upload of a decoded image. nRef is the number of
   // MESH_GROUP_GPUs holding this sampler.
   struct TEXTURE_ENTRY
   {
      ANARIArray2D pImageArray = nullptr;
      ANARISampler pSampler    = nullptr;
      int          nRef        = 0;
   };

#ifdef STARFIELD
   // Batched star field: the whole point set is ONE ANARI sphere geometry
   // (position array + one scalar radius), one unlit material, one surface. A
   // galaxy of thousands of impostor points therefore costs a constant handful
   // of handles -- unlike a per-point sphere/curve, which is what exhausts
   // Filament's handle pool. Positions and radii are recomputed every frame
   // and re-uploaded by SyncStarfield when they differ from aStarComm, exactly
   // like curves. The vertex array is owned by pStarGeometry (it retains a ref
   // when set as a parameter), exactly like the per-curve / single-sphere paths
   // -- we do not keep a separate handle for it. Retiring pStarGeometry drops
   // the array with it.
   ANARIGeometry pStarGeometry = nullptr;
   ANARIMaterial pStarMaterial = nullptr;
   ANARISurface  pStarSurface  = nullptr;
   std::vector<STARFIELD_POINT> aStarComm;   // last-committed points
#endif

   uint64_t nSync = 0;
   std::unordered_map<uint64_t, SPHERE_ENTRY> mapSphere_Entry;
   std::unordered_map<uint64_t, CURVE_ENTRY>  mapCurve_Entry;
   std::vector<BOX_ENTRY>    aBox_Entry;
   std::vector<PANEL_ENTRY>  aPanel_Entry;
   std::vector<MESH_ENTRY>   aMesh_Entry;
   // The rigid draws in aMesh_Entry, by owner and draw index (Mesh_Shown).
   std::unordered_map<const void*, std::unordered_set<uint32_t>> mapShown;
   std::unordered_map<TEXTURE_KEY, TEXTURE_ENTRY, TEXTURE_KEY_HASH> mapTexture;
   std::unordered_map<MESH_GEOMETRY_KEY, MESH_GEOMETRY_GPU, MESH_GEOMETRY_KEY_HASH> mapGeometry;
   std::unordered_map<MESH_GROUP_KEY, MESH_GROUP_GPU, MESH_GROUP_KEY_HASH> mapGroup;
   std::unordered_map<MESH_BONE_KEY, MESH_BONE_GPU, MESH_BONE_KEY_HASH> mapBone;
   std::unordered_map<MESH_MORPH_KEY, MESH_MORPH_GPU, MESH_MORPH_KEY_HASH> mapMorph;
};

// ---------------------------------------------------------------------------

RENDERER::ANARI::ANARI (ENGINE* pEngine, const std::string& sLibrary) :
   m_pEngine            (pEngine),
   m_sLibrary           (sLibrary),
   m_pLibrary           (nullptr),
   m_pDevice            (nullptr),
   m_pWorld             (nullptr),
   m_pCamera            (nullptr),
   m_pRenderer          (nullptr),
   m_pFrame             (nullptr),
   m_pNativeSurface     (nullptr),
   m_pNativeWindow      (nullptr),
   m_bNativeSurface     (false),
   m_nWidth             (0),
   m_nHeight            (0),
   m_bUnitSphereReady   (false),
   m_bUnitBoxReady      (false),
   m_pSceneState        (new SCENE_STATE ()),
   m_bSceneDirty        (false),
   m_bLightingDirty     (false),
   m_bBoundingBoxOverlay (false),
   m_pHud                (nullptr),
   m_pHud_Display        (nullptr),
   m_bHud_Attached       (false),
   m_bOverlay            (false),
   m_bMorph              (false),
   m_dLoadElapsed        (0.0),
   m_dLastDisplaySeconds (0.0),
   m_nAdmitGeometry      (4),
   m_nAdmitInstance      (1),
   m_nAdmitCreatesLast   (0),
   m_nPendingUnique      (0),
   m_nPendingInstance    (0),
   m_dLastSubmitSeconds (0.0),
   m_dLastRenderSeconds (0.0),
   m_dLastGpuSeconds    (0.0),
   m_bLastPresented     (true),
   m_bPresentAfterCreate (false),
   m_bSkinCreateLast    (false)
{
}

RENDERER::ANARI::~ANARI ()
{
   // Filament (halogen's backend) can throw utils::PostconditionPanic during
   // Vulkan teardown on some drivers (e.g. llvmpipe / WSL software Vulkan):
   // "enumerate size error". The throw happens on the compositor thread inside
   // a destructor, so letting it escape std::terminates the process on exit.
   // Swallow teardown panics so shutdown stays graceful (the process is going
   // away regardless, so any leaked GPU resources are reclaimed by the OS).
   try
   {
      if (m_pDevice)
      {
         ReleaseScene ();

         // Out of the frame, its world is not drawn again; the first flush frame
         // below applies the emptying, and the display goes after the last.
         if (m_pHud_Display)
         {
            m_pHud_Display->Detach (m_pFrame);
            m_pHud_Display->Empty ();
         }

         // ReleaseScene only queues an empty world. Filament unregisters
         // Renderables on finalize, which is anariRenderFrame -- not commit.
         // A heavy fabric (hundreds of 100k-tri meshes) must get that empty
         // frame before the native swapchain / device die, or the next
         // context's nativeSurface on the same HWND comes up blank.
         // DrainRetired ages two GPU frames, so present empty worlds until
         // the queue is actually released; a lone drain would only shift it.
         if (m_pFrame)
         {
            int nFlush = 0;

            while (nFlush < 3)
            {
               anariCommitParameters (m_pDevice, m_pFrame);
               anariRenderFrame (m_pDevice, m_pFrame);
               anariFrameReady (m_pDevice, m_pFrame, ANARI_WAIT);
               DrainRetired ();
               nFlush++;
            }
         }

         delete m_pHud_Display;
         m_pHud_Display = nullptr;

         if (m_pFrame)
         {
            anariRelease (m_pDevice, m_pFrame);
            m_pFrame = nullptr;
         }
         if (m_pNativeSurface)
         {
            anariRelease (m_pDevice, reinterpret_cast<ANARIObject> (m_pNativeSurface));
            m_pNativeSurface = nullptr;
         }
         if (m_pRenderer)
         {
            anariRelease (m_pDevice, m_pRenderer);
            m_pRenderer = nullptr;
         }
         if (m_pCamera)
         {
            anariRelease (m_pDevice, m_pCamera);
            m_pCamera = nullptr;
         }
         if (m_pWorld)
         {
            anariRelease (m_pDevice, m_pWorld);
            m_pWorld = nullptr;
         }

         anariRelease (m_pDevice, m_pDevice);
         m_pDevice = nullptr;
      }
      if (m_pLibrary)
      {
         anariUnloadLibrary (m_pLibrary);
         m_pLibrary = nullptr;
      }
   }
   catch (...)
   {
      m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "ANARI",
         "exception during renderer teardown (ignored)");
   }

   delete m_pSceneState;
   m_pSceneState = nullptr;
   m_bNativeSurface = false;
}

void RENDERER::ANARI::SetNativeWindow (void* pHandle)
{
   m_pNativeWindow = pHandle;
}

bool RENDERER::ANARI::IsRenderingToNativeSurface () const
{
   return m_bNativeSurface;
}

// ---------------------------------------------------------------------------

namespace {

// Routes ANARI/Halogen status messages (including rejected parameters and
// unsupported subtypes) to the engine log. Registered via anariLoadLibrary so
// helium-based devices inherit it. May fire on the compositor thread.
void AnariStatusCallback (const void* userPtr, ANARIDevice /*device*/, ANARIObject /*source*/, ANARIDataType /*sourceType*/, ANARIStatusSeverity severity, ANARIStatusCode /*code*/, const char* message)
{
   SNEEZE::ENGINE* pEngine = const_cast<SNEEZE::ENGINE*> (reinterpret_cast<const SNEEZE::ENGINE*> (userPtr));
   if (!pEngine  ||  !message)
      return;

   IENGINE::eLOGLEVEL nLevel = IENGINE::kLOGLEVEL_Info;
   if (severity == ANARI_SEVERITY_FATAL_ERROR  ||  severity == ANARI_SEVERITY_ERROR)
      nLevel = IENGINE::kLOGLEVEL_Error;
   else if (severity == ANARI_SEVERITY_WARNING  ||  severity == ANARI_SEVERITY_PERFORMANCE_WARNING)
      nLevel = IENGINE::kLOGLEVEL_Warning;
   else if (severity == ANARI_SEVERITY_DEBUG)
      nLevel = IENGINE::kLOGLEVEL_Trace;

   pEngine->Log (nLevel, "ANARI", message);
}

// True if 'sName' appears in the null-terminated extension list returned by
// anariGetDeviceExtensions().
bool HasExtension (const char* const* pList, const char* sName)
{
   bool bFound = false;
   if (pList && sName)
   {
      for (const char* const* p = pList; *p; ++p)
      {
         if (std::strcmp (*p, sName) == 0)
            bFound = true;
      }
   }
   return bFound;
}

} // namespace

bool RENDERER::ANARI::Initialize (int nWidth, int nHeight)
{
   m_nWidth  = nWidth;
   m_nHeight = nHeight;
   m_aPixels.resize (nWidth * nHeight, 0);

#if defined(__ANDROID__)
   // Filament's DEFAULT backend on Android is OpenGL, whose engine init panics
   // unless a JavaVM* was captured via JNI_OnLoad. Halogen's .so is dlopen'd by
   // the ANARI runtime (not Java's System.loadLibrary), so JNI_OnLoad never
   // fires. Force Vulkan: it uses VK_KHR_android_surface on a raw
   // ANativeWindow* (supplied via HALOGEN_NATIVE_SURFACE below) - no JNI.
   // Halogen reads FILAMENT_BACKEND in its initDevice(); the equivalent
   // anariSetParameter("backend","vulkan") path is bypassed because Halogen
   // doesn't promote staged params before reading them.
   setenv ("FILAMENT_BACKEND", "vulkan", 0);
#endif

   bool bOk = false;

   std::string sLibraryArg = m_sLibrary;
#if defined(SNEEZE_ANARI_OVERRIDE_LIBDIR)
   // Explicitly steer ANARI to the bundled-native-lib dir so it does not rely
   // on the anchor-symbol fallback, which is unreliable on Android/iOS.
   std::string sLibDir = GetLocalLibDir ();
   if (!sLibDir.empty ())
   {
      sLibraryArg = m_sLibrary + "," + sLibDir;
#if defined(__ANDROID__)
      ANARI_LOGI ("lib dir: '%s'", sLibDir.c_str ());
#else
      m_pEngine->Log (IENGINE::kLOGLEVEL_Trace, "ANARI",
         "lib dir: '" + sLibDir + "'");
#endif
   }
   else
   {
#if defined(__ANDROID__)
      ANARI_LOGE ("could not resolve local lib dir via dladdr");
#else
      m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "ANARI",
         "could not resolve local lib dir via dladdr");
#endif
   }
#endif

#if defined(__ANDROID__)
   ANARI_LOGI ("loading library '%s'", sLibraryArg.c_str ());
#else
   m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "ANARI",
      "loading library '" + sLibraryArg + "'");
#endif
   m_pLibrary = anariLoadLibrary (sLibraryArg.c_str (), AnariStatusCallback, m_pEngine);
   if (!m_pLibrary)
   {
#if defined(__ANDROID__)
      ANARI_LOGE ("failed to load library '%s'", sLibraryArg.c_str ());
#else
      m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "ANARI",
         "failed to load library '" + sLibraryArg + "'");
#endif
   }
   else
   {
#if defined(__ANDROID__)
      ANARI_LOGI ("creating device 'default'");
#else
      m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "ANARI",
         "creating device 'default'");
#endif
      m_pDevice = anariNewDevice (m_pLibrary, "default");
      if (!m_pDevice)
      {
#if defined(__ANDROID__)
         ANARI_LOGE ("failed to create device from library '%s'", m_sLibrary.c_str ());
#else
         m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "ANARI",
            "failed to create device from library '" + m_sLibrary + "'");
#endif
         anariUnloadLibrary (m_pLibrary);
         m_pLibrary = nullptr;
      }
   }

   if (m_pDevice)
   {
      anariCommitParameters (m_pDevice, m_pDevice);

      const char* const* pExtensions = anariGetDeviceExtensions (reinterpret_cast<ANARILibrary> (m_pLibrary), "default");
      m_bOverlay = HasExtension (pExtensions, "HALOGEN_FRAME_OVERLAY")  &&  HasExtension (pExtensions, "HALOGEN_SAMPLER_CANVAS");
      m_bMorph   = HasExtension (pExtensions, "HALOGEN_GEOMETRY_MORPHING");
      if (m_pSceneState)
         m_pSceneState->bMorphGpu = m_bMorph;

      // Opt into direct-to-window rendering when the implementation advertises
      // Halogen's native-surface extension AND the app has provided a window.
      if (m_pNativeWindow)
      {
         if (HasExtension (pExtensions, "HALOGEN_NATIVE_SURFACE"))
         {
            ANARIObject ns = anariNewObject (m_pDevice, "nativeSurface", "default");
            if (ns)
            {
               // ANARI_VOID_POINTER takes the pointer value directly as the
               // 5th arg to anariSetParameter - NOT a pointer to it. The
               // C++ wrapper at anari_cpp_impl.hpp:530 dereferences one level
               // for this type; passing &m_pNativeWindow stores the wrong
               // value and crashes inside vkCreateAndroidSurfaceKHR on Vulkan.
               anariSetParameter (m_pDevice, ns, "nativeWindow", ANARI_VOID_POINTER, m_pNativeWindow);
               anariCommitParameters (m_pDevice, ns);
               m_pNativeSurface = reinterpret_cast<anari::api::Object*> (ns);
               m_bNativeSurface = true;
            }
         }
      }

      m_pEngine->Log (IENGINE::kLOGLEVEL_Trace, "ANARI",
         m_bNativeSurface ? "rendering path: native surface (direct-to-window)"
                          : "rendering path: offscreen readback");

      m_pWorld = anariNewWorld (m_pDevice);
      m_pCamera = anariNewCamera (m_pDevice, "perspective");
      m_pRenderer = anariNewRenderer (m_pDevice, "default");

      float afBackground[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
      anariSetParameter (m_pDevice, m_pRenderer, "background", ANARI_FLOAT32_VEC4, afBackground);
      RGB   rgbAmbient       = { 0.0f, 0.0f, 0.0f };
      float fAmbientRadiance = 0.0f;
      anariSetParameter (m_pDevice, m_pRenderer, "ambientColor", ANARI_FLOAT32_VEC3, &rgbAmbient);
      anariSetParameter (m_pDevice, m_pRenderer, "ambientRadiance", ANARI_FLOAT32, &fAmbientRadiance);
      anariCommitParameters (m_pDevice, m_pRenderer);

      m_pFrame = anariNewFrame (m_pDevice);
      uint32_t aSize[2] = { static_cast<uint32_t> (nWidth), static_cast<uint32_t> (nHeight) };
      anariSetParameter (m_pDevice, m_pFrame, "size", ANARI_UINT32_VEC2, aSize);
      ANARIDataType nColorType = ANARI_UFIXED8_RGBA_SRGB;
      anariSetParameter (m_pDevice, m_pFrame, "channel.color", ANARI_DATA_TYPE, &nColorType);
      anariSetParameter (m_pDevice, m_pFrame, "renderer", ANARI_RENDERER_TYPE, &m_pRenderer);
      anariSetParameter (m_pDevice, m_pFrame, "camera", ANARI_CAMERA, &m_pCamera);
      anariSetParameter (m_pDevice, m_pFrame, "world", ANARI_WORLD, &m_pWorld);
      if (m_pNativeSurface)
      {
         ANARIObject ns = reinterpret_cast<ANARIObject> (m_pNativeSurface);
         anariSetParameter (m_pDevice, m_pFrame, "nativeSurface", ANARI_OBJECT, &ns);
      }
      anariCommitParameters (m_pDevice, m_pFrame);

      bOk = true;
   }

   return bOk;
}

void RENDERER::ANARI::Resize (int nWidth, int nHeight)
{
   if (m_pDevice && m_pFrame)
   {
      m_nWidth  = nWidth;
      m_nHeight = nHeight;
      m_aPixels.resize (nWidth * nHeight, 0);

      uint32_t aSize[2] = { static_cast<uint32_t> (nWidth), static_cast<uint32_t> (nHeight) };
      anariSetParameter (m_pDevice, m_pFrame, "size", ANARI_UINT32_VEC2, aSize);
      anariCommitParameters (m_pDevice, m_pFrame);

//    if (m_pNativeSurface)
//       anariCommitParameters (m_pDevice, reinterpret_cast<ANARIObject> (m_pNativeSurface));
   }
}

// ---------------------------------------------------------------------------

void RENDERER::ANARI::SetCamera (const CAMERA_DATA& Camera_Data)
{
   float afPosition[3]  = { static_cast<float> (Camera_Data.dp3Position.dX),  static_cast<float> (Camera_Data.dp3Position.dY),  static_cast<float> (Camera_Data.dp3Position.dZ) };
   float afDirection[3] = { static_cast<float> (Camera_Data.dv3Direction.dX), static_cast<float> (Camera_Data.dv3Direction.dY), static_cast<float> (Camera_Data.dv3Direction.dZ) };
   float afUp[3]        = { static_cast<float> (Camera_Data.dv3Up.dX),        static_cast<float> (Camera_Data.dv3Up.dY),        static_cast<float> (Camera_Data.dv3Up.dZ) };

   anariSetParameter (m_pDevice, m_pCamera, "position",  ANARI_FLOAT32_VEC3, afPosition);
   anariSetParameter (m_pDevice, m_pCamera, "direction", ANARI_FLOAT32_VEC3, afDirection);
   anariSetParameter (m_pDevice, m_pCamera, "up",        ANARI_FLOAT32_VEC3, afUp);
   anariSetParameter (m_pDevice, m_pCamera, "fovy",      ANARI_FLOAT32, &Camera_Data.fFovY);
   anariSetParameter (m_pDevice, m_pCamera, "aspect",    ANARI_FLOAT32, &Camera_Data.fAspect);
   anariSetParameter (m_pDevice, m_pCamera, "near",      ANARI_FLOAT32, &Camera_Data.fNear);
   anariSetParameter (m_pDevice, m_pCamera, "far",       ANARI_FLOAT32, &Camera_Data.fFar);
   anariCommitParameters (m_pDevice, m_pCamera);
}

void RENDERER::ANARI::SetBackground (float fRed, float fGreen, float fBlue, float fAlpha)
{
   if (m_pDevice  &&  m_pRenderer)
   {
      float afBackground[4] = { fRed, fGreen, fBlue, fAlpha };
      anariSetParameter (m_pDevice, m_pRenderer, "background", ANARI_FLOAT32_VEC4, afBackground);
      anariCommitParameters (m_pDevice, m_pRenderer);
   }
}

void RENDERER::ANARI::SetLights (const std::vector<LIGHT_DATA>& aLight)
{
   if (aLight.size () != m_aLight.size ())
      m_bSceneDirty = true;

   m_aLight = aLight;
}

void RENDERER::ANARI::SetSceneLighting (const SCENE_LIGHT& Ambient, const SCENE_LIGHT& Directional)
{
   bool bChanged = false;
   bChanged |= (Ambient.rgbColor.fR != m_Ambient.rgbColor.fR  ||  Ambient.rgbColor.fG != m_Ambient.rgbColor.fG  ||  Ambient.rgbColor.fB != m_Ambient.rgbColor.fB  ||  Ambient.fIntensity != m_Ambient.fIntensity);
   bChanged |= (Directional.rgbColor.fR != m_Directional.rgbColor.fR  ||  Directional.rgbColor.fG != m_Directional.rgbColor.fG  ||  Directional.rgbColor.fB != m_Directional.rgbColor.fB  ||  Directional.fIntensity != m_Directional.fIntensity);
   bChanged |= (Directional.dv3Direction.dX != m_Directional.dv3Direction.dX  ||  Directional.dv3Direction.dY != m_Directional.dv3Direction.dY  ||  Directional.dv3Direction.dZ != m_Directional.dv3Direction.dZ);

   // A value change is patched in place by UpdateScene. Only the directional
   // light appearing or disappearing changes the light array, which rebuilds.
   if ((Directional.fIntensity > 0.0f) != (m_Directional.fIntensity > 0.0f))
      m_bSceneDirty = true;
   else if (bChanged)
      m_bLightingDirty = true;

   m_Ambient     = Ambient;
   m_Directional = Directional;
}

void RENDERER::ANARI::BeginFrame ()
{
   m_aSphere_Data.clear ();
   m_aCurve_Data.clear ();
#ifdef STARFIELD
   m_aStarfield_Data.clear ();
#endif
   m_aBox_Data.clear ();
   m_aPanel_Data.clear ();
   m_aMesh_Data.clear ();
}

void RENDERER::ANARI::SubmitSpheres (const std::vector<SPHERE_DATA>& aSphere_Data)
{
   m_aSphere_Data.insert (m_aSphere_Data.end (), aSphere_Data.begin (), aSphere_Data.end ());
}

void RENDERER::ANARI::SubmitCurves (const std::vector<CURVE_DATA>& aCurve_Data)
{
   m_aCurve_Data.insert (m_aCurve_Data.end (), aCurve_Data.begin (), aCurve_Data.end ());
}

#ifdef STARFIELD
void RENDERER::ANARI::SubmitStarfield (const std::vector<STARFIELD_POINT>& aStarfield_Data)
{
   m_aStarfield_Data.insert (m_aStarfield_Data.end (), aStarfield_Data.begin (), aStarfield_Data.end ());
}
#endif

void RENDERER::ANARI::SubmitBoxes (const std::vector<BOX_DATA>& aBox_Data)
{
   m_aBox_Data.insert (m_aBox_Data.end (), aBox_Data.begin (), aBox_Data.end ());
}

void RENDERER::ANARI::BoundingBoxOverlay (bool bEnable)
{
   m_bBoundingBoxOverlay = bEnable;
}

void RENDERER::ANARI::SubmitPanels (const std::vector<PANEL_DATA>& aPanel_Data)
{
   m_aPanel_Data.insert (m_aPanel_Data.end (), aPanel_Data.begin (), aPanel_Data.end ());
}

void RENDERER::ANARI::SubmitMeshes (const std::vector<MESH_DATA>& aMesh_Data)
{
   m_aMesh_Data.insert (m_aMesh_Data.end (), aMesh_Data.begin (), aMesh_Data.end ());
}

bool RENDERER::ANARI::Mesh_Shown (const void* pOwner, uint32_t nDrawIx) const
{
   bool bShown = false;

   if (m_pSceneState)
   {
      auto it = m_pSceneState->mapShown.find (pOwner);

      bShown = it != m_pSceneState->mapShown.end ()  &&  it->second.count (nDrawIx) != 0;
   }

   return bShown;
}

// Incremental instance sync: adding or removing a glTF mesh (or a box/panel)
// must not ReleaseScene/BuildScene the whole world. Filament/ANARI stay on this
// thread; we only create or release the objects that appeared or vanished, then
// rebuild the world's instance list. helium copies Array2D host pixels on
// anariRelease, so a removed mesh's GPU objects are dropped here in EndFrame
// before the compositor Node_Close frees the CPU buffers.
namespace
{
   // Bytes per element for the array types this renderer builds.
   size_t Array_ElementBytes (ANARIDataType eType)
   {
      size_t nBytes = 0;

      switch (eType)
      {
         case ANARI_FLOAT32:      nBytes = sizeof (float);         break;
         case ANARI_FLOAT32_VEC2: nBytes = 2 * sizeof (float);     break;
         case ANARI_FLOAT32_VEC3: nBytes = 3 * sizeof (float);     break;
         case ANARI_FLOAT32_VEC4: nBytes = 4 * sizeof (float);     break;
         case ANARI_FLOAT32_MAT4: nBytes = 16 * sizeof (float);    break;
         case ANARI_UINT32_VEC2:  nBytes = 2 * sizeof (uint32_t);  break;
         case ANARI_UINT32_VEC3:  nBytes = 3 * sizeof (uint32_t);  break;
         case ANARI_UINT32_VEC4:  nBytes = 4 * sizeof (uint32_t);  break;
         case ANARI_UFIXED8_VEC4: nBytes = 4 * sizeof (uint8_t);   break;
         default:                                                 break;
      }

      return nBytes;
   }

   // Hand ANARI its own storage instead of lending it ours.
   //
   // anariNewArray1D/2D with app memory and no deleter leaves helium holding a
   // bare POINTER to the caller's buffer (ArrayDataOwnership::SHARED) which it
   // reads on every device-side refresh and memcpys on release. That is only
   // safe while the buffer outlives the array -- and a glTF model's vertex
   // streams do not: NODE's destructor deletes the render model as soon as the
   // node closes, which on a scene switch happens outside the compositor's
   // release ordering. Nor do a textured sphere's vertex colours: the colour
   // cache drops them in the frame the sphere is retired, two frames before
   // its arrays are released. Passing null app memory makes the array MANAGED, so
   // helium allocates, owns and frees the copy and nothing points back at
   // Sneeze-side memory.
   ANARIArray1D NewArray1D_Copy (ANARIDevice pDevice, const void* pSource, ANARIDataType eType, uint64_t nCount)
   {
      ANARIArray1D pArray      = nullptr;
      size_t       nElementSize = Array_ElementBytes (eType);

      if (pSource  &&  nCount > 0  &&  nElementSize > 0)
      {
         pArray = anariNewArray1D (pDevice, nullptr, nullptr, nullptr, eType, nCount);

         void* pDest = anariMapArray (pDevice, pArray);
         if (pDest)
            std::memcpy (pDest, pSource, static_cast<size_t> (nCount) * nElementSize);
         anariUnmapArray (pDevice, pArray);
      }

      return pArray;
   }

   ANARIArray2D NewArray2D_Copy (ANARIDevice pDevice, const void* pSource, ANARIDataType eType, uint64_t nWidth, uint64_t nHeight)
   {
      ANARIArray2D pArray       = nullptr;
      size_t       nElementSize = Array_ElementBytes (eType);

      if (pSource  &&  nWidth > 0  &&  nHeight > 0  &&  nElementSize > 0)
      {
         pArray = anariNewArray2D (pDevice, nullptr, nullptr, nullptr, eType, nWidth, nHeight);

         void* pDest = anariMapArray (pDevice, pArray);
         if (pDest)
            std::memcpy (pDest, pSource, static_cast<size_t> (nWidth) * static_cast<size_t> (nHeight) * nElementSize);
         anariUnmapArray (pDevice, pArray);
      }

      return pArray;
   }

   // Never anariRelease a scene object the moment we stop wanting it.
   //
   // Halogen maps an ANARI surface to a Filament Renderable and an ANARI
   // material to a Filament MaterialInstance, and Filament asserts hard
   // ("destroying MaterialInstance ... which is still in use by Renderable",
   // Material.cpp:1412 -> abort) if the MaterialInstance dies while the
   // Renderable is still registered in its scene. Filament only unregisters the
   // Renderable when the ANARI world is FINALIZED -- and anariCommitParameters
   // merely queues that work in helium's DeferredCommitBuffer, which is not
   // flushed until anariRenderFrame. So dropping our references at sync time,
   // or in ReleaseScene, always destroys the material one step too early.
   //
   // Instead, doomed handles go on the retirement queue in outer-to-inner
   // order. EndFrame ages that queue two presented frames before anariRelease
   // (Halogen's native path no longer flushAndWait, so the GPU may still be
   // drawing the frame that unregistered them).
   void Retire (RENDERER::ANARI::SCENE_STATE& S, ANARIObject pObject)
   {
      if (pObject)
         S.aRetire.push_back (pObject);
   }

   const char* Anari_Wrap (DEP::GLTF_TEXTURE::eWRAP eWrap)
   {
      const char* sz = "repeat";
      if (eWrap == DEP::GLTF_TEXTURE::kCLAMP)
         sz = "clampToEdge";
      else if (eWrap == DEP::GLTF_TEXTURE::kMIRROR)
         sz = "mirrorRepeat";
      return sz;
   }

   const char* Anari_Filter (DEP::GLTF_TEXTURE::eFILTER eFilter)
   {
      const char* sz = "linear";
      if (eFilter == DEP::GLTF_TEXTURE::kNEAREST)
         sz = "nearest";
      return sz;
   }

   const char* Anari_Attribute (int nTexCoord)
   {
      return (nTexCoord == 1) ? "attribute1" : "attribute0";
   }

   void UvMatrix_ToAnariMat4 (const float aMat3[9], float aMat4[16])
   {
      std::memset (aMat4, 0, sizeof (float) * 16);
      aMat4[0]  = aMat3[0];
      aMat4[1]  = aMat3[1];
      aMat4[4]  = aMat3[3];
      aMat4[5]  = aMat3[4];
      aMat4[10] = 1.0f;
      aMat4[12] = aMat3[2];
      aMat4[13] = aMat3[5];
      aMat4[15] = 1.0f;
   }

   void Texture_KeyFill (RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY& Key, const uint8_t* pbPixels, DEP::GLTF_TEXTURE::eWRAP eWrapS, DEP::GLTF_TEXTURE::eWRAP eWrapT, DEP::GLTF_TEXTURE::eFILTER eFilter, bool bSrgb, int nTexCoord, const float aUvMatrix[9])
   {
      Key.pbPixels = pbPixels;
      Key.eWrapS   = eWrapS;
      Key.eWrapT   = eWrapT;
      Key.eFilter  = eFilter;
      Key.bSrgb    = bSrgb;
      Key.nTexCoord = nTexCoord;
      std::memcpy (Key.aUvMatrix, aUvMatrix, sizeof (Key.aUvMatrix));
   }

   RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Texture_KeyAlbedo (const MESH_DATA& Mesh_Data)
   {
      RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Key;
      Texture_KeyFill (Key, Mesh_Data.pbTexturePixels, Mesh_Data.eTextureWrapS, Mesh_Data.eTextureWrapT, Mesh_Data.eTextureFilter, true, Mesh_Data.nTextureTexCoord, Mesh_Data.aTextureUvMatrix);
      return Key;
   }

   RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Texture_KeyEmissive (const MESH_DATA& Mesh_Data)
   {
      RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Key;
      Texture_KeyFill (Key, Mesh_Data.pbEmissivePixels, Mesh_Data.eEmissiveWrapS, Mesh_Data.eEmissiveWrapT, Mesh_Data.eEmissiveFilter, true, Mesh_Data.nEmissiveTexCoord, Mesh_Data.aEmissiveUvMatrix);
      return Key;
   }

   RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Texture_KeyMap (const MESH_MAP& map, bool bSrgb)
   {
      RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY Key;
      Texture_KeyFill (Key, map.pbPixels, map.eWrapS, map.eWrapT, map.eFilter, bSrgb, map.nTexCoord, map.aUvMatrix);
      return Key;
   }

   const float* Mesh_UvStream (const MESH_DATA& Mesh_Data, int nTexCoord)
   {
      const float* p = Mesh_Data.pfTexCoord;
      if (nTexCoord == 1  &&  Mesh_Data.pfTexCoord1)
         p = Mesh_Data.pfTexCoord1;
      return p;
   }

   bool Mesh_AlbedoReady (const MESH_DATA& Mesh_Data)
   {
      return Mesh_Data.pbTexturePixels  &&  Mesh_Data.dimTexture.nW > 0  &&  Mesh_Data.dimTexture.nH > 0  &&  Mesh_UvStream (Mesh_Data, Mesh_Data.nTextureTexCoord);
   }

   bool Mesh_EmissiveReady (const MESH_DATA& Mesh_Data)
   {
      return Mesh_Data.pbEmissivePixels  &&  Mesh_Data.dimEmissive.nW > 0  &&  Mesh_Data.dimEmissive.nH > 0  &&  Mesh_UvStream (Mesh_Data, Mesh_Data.nEmissiveTexCoord);
   }

   bool Mesh_MapReady (const MESH_MAP& map, const MESH_DATA& Mesh_Data)
   {
      return map.pbPixels  &&  map.dim.nW > 0  &&  map.dim.nH > 0  &&  Mesh_UvStream (Mesh_Data, map.nTexCoord);
   }

   void TextureGpu_Release (RENDERER::ANARI::SCENE_STATE& S, const RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY& Key)
   {
      if (Key.pbPixels)
      {
         auto it = S.mapTexture.find (Key);

         if (it != S.mapTexture.end ())
         {
            it->second.nRef--;

            if (it->second.nRef <= 0)
            {
               Retire (S, it->second.pSampler);
               Retire (S, it->second.pImageArray);
               S.mapTexture.erase (it);
            }
         }
      }
   }

   bool TextureGpu_Acquire (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, const uint8_t* pbPixels, int nWidth, int nHeight, const RENDERER::ANARI::SCENE_STATE::TEXTURE_KEY& Key, ANARIArray2D& pImageArray, ANARISampler& pSampler)
   {
      bool bResult = false;

      if (pbPixels  &&  nWidth > 0  &&  nHeight > 0)
      {
         auto it = S.mapTexture.find (Key);

         if (it != S.mapTexture.end ())
         {
            it->second.nRef++;
            pImageArray = it->second.pImageArray;
            pSampler    = it->second.pSampler;
            bResult     = true;
         }
         else
         {
            RENDERER::ANARI::SCENE_STATE::TEXTURE_ENTRY Texture;
            float aInTransform[16];
            UvMatrix_ToAnariMat4 (Key.aUvMatrix, aInTransform);
            const char* szColorSpace = Key.bSrgb ? "sRGB" : "linear";

            Texture.pImageArray = NewArray2D_Copy (pDevice, pbPixels, ANARI_UFIXED8_VEC4, static_cast<uint64_t> (nWidth), static_cast<uint64_t> (nHeight));
            Texture.pSampler    = anariNewSampler (pDevice, "image2D");
            anariSetParameter (pDevice, Texture.pSampler, "image",       ANARI_ARRAY2D, &Texture.pImageArray);
            anariSetParameter (pDevice, Texture.pSampler, "inAttribute", ANARI_STRING,  Anari_Attribute (Key.nTexCoord));
            anariSetParameter (pDevice, Texture.pSampler, "inTransform", ANARI_FLOAT32_MAT4, aInTransform);
            anariSetParameter (pDevice, Texture.pSampler, "filter",      ANARI_STRING,  Anari_Filter (Key.eFilter));
            anariSetParameter (pDevice, Texture.pSampler, "wrapMode1",   ANARI_STRING,  Anari_Wrap (Key.eWrapS));
            anariSetParameter (pDevice, Texture.pSampler, "wrapMode2",   ANARI_STRING,  Anari_Wrap (Key.eWrapT));
            anariSetParameter (pDevice, Texture.pSampler, "colorSpace",  ANARI_STRING,  szColorSpace);
            anariCommitParameters (pDevice, Texture.pSampler);
            Texture.nRef = 1;

            S.mapTexture[Key] = Texture;
            pImageArray = Texture.pImageArray;
            pSampler    = Texture.pSampler;
            bResult     = (Texture.pImageArray != nullptr  &&  Texture.pSampler != nullptr);
         }
      }

      return bResult;
   }

   using SCENE_STATE = RENDERER::ANARI::SCENE_STATE;

   uint32_t Morph_WeightHash (const float* pfWeight, uint32_t nWeight)
   {
      uint32_t nHash = 2166136261u;

      if (pfWeight)
      {
         const uint8_t* pb = reinterpret_cast<const uint8_t*> (pfWeight);
         const size_t   nByte = static_cast<size_t> (nWeight) * sizeof (float);

         for (size_t nI = 0; nI < nByte; nI++)
         {
            nHash ^= pb[nI];
            nHash *= 16777619u;
         }
      }

      return nHash;
   }

   SCENE_STATE::MESH_GEOMETRY_KEY Mesh_GeometryKey (const SCENE_STATE& S, const MESH_DATA& Mesh_Data)
   {
      SCENE_STATE::MESH_GEOMETRY_KEY Key;
      Key.pfPosition    = Mesh_Data.pfPosition;
      Key.pfNormal      = Mesh_Data.pfNormal;
      Key.pfTexCoord    = Mesh_Data.pfTexCoord;
      Key.pfTexCoord1   = Mesh_Data.pfTexCoord1;
      Key.pfTangent     = Mesh_Data.pfTangent;
      Key.pfColor       = Mesh_Data.pfColor;
      Key.puJoint       = Mesh_Data.puJoint;
      Key.pfWeight      = Mesh_Data.pfWeight;
      Key.puIndex       = Mesh_Data.puIndex;
      Key.pfMorphPosition = Mesh_Data.pfMorphPosition;
      Key.uCount_Vertex = Mesh_Data.uCount_Vertex;
      Key.uCount_Index  = Mesh_Data.uCount_Index;
      Key.uCount_Morph  = Mesh_Data.uCount_Morph;
      Key.eTopology     = Mesh_Data.eTopology;
      // CPU fallback bakes weights into unique vertex buffers, so two avatars
      // with different faces cannot share one uploaded mesh.
      if (!S.bMorphGpu  &&  Mesh_Data.uCount_Morph > 0)
      {
         Key.pBakeOwner      = Mesh_Data.pInstanceOwner;
         Key.nBakeDrawIx     = Mesh_Data.nDrawIx;
         Key.nBakeWeightHash = Morph_WeightHash (Mesh_Data.pfMorphWeight, Mesh_Data.uCount_Morph);
      }
      return Key;
   }

   SCENE_STATE::MESH_GROUP_KEY Mesh_GroupKey (const SCENE_STATE& S, const MESH_DATA& Mesh_Data)
   {
      SCENE_STATE::MESH_GROUP_KEY Key;
      Key.Geometry    = Mesh_GeometryKey (S, Mesh_Data);
      Key.pbTexture   = Mesh_Data.pbTexturePixels;
      Key.pbEmissive  = Mesh_Data.pbEmissivePixels;
      Key.pbMetallicRoughness = Mesh_Data.mapMetallicRoughness.pbPixels;
      Key.pbNormal    = Mesh_Data.mapNormal.pbPixels;
      Key.pbOcclusion = Mesh_Data.mapOcclusion.pbPixels;
      Key.eTextureWrapS  = Mesh_Data.eTextureWrapS;
      Key.eTextureWrapT  = Mesh_Data.eTextureWrapT;
      Key.eEmissiveWrapS = Mesh_Data.eEmissiveWrapS;
      Key.eEmissiveWrapT = Mesh_Data.eEmissiveWrapT;
      Key.eTextureFilter  = Mesh_Data.eTextureFilter;
      Key.eEmissiveFilter = Mesh_Data.eEmissiveFilter;
      Key.nTextureTexCoord = Mesh_Data.nTextureTexCoord;
      Key.nEmissiveTexCoord = Mesh_Data.nEmissiveTexCoord;
      std::memcpy (Key.aTextureUvMatrix, Mesh_Data.aTextureUvMatrix, sizeof (Key.aTextureUvMatrix));
      std::memcpy (Key.aEmissiveUvMatrix, Mesh_Data.aEmissiveUvMatrix, sizeof (Key.aEmissiveUvMatrix));
      Key.mapMetallicRoughness = Mesh_Data.mapMetallicRoughness;
      Key.mapNormal    = Mesh_Data.mapNormal;
      Key.mapOcclusion = Mesh_Data.mapOcclusion;
      Key.fBaseR      = Mesh_Data.rgbaBaseColor.fR;
      Key.fBaseG      = Mesh_Data.rgbaBaseColor.fG;
      Key.fBaseB      = Mesh_Data.rgbaBaseColor.fB;
      Key.fBaseA      = Mesh_Data.rgbaBaseColor.fA;
      Key.fMetallic   = Mesh_Data.fMetallic;
      Key.fRoughness  = Mesh_Data.fRoughness;
      Key.fEmissiveR  = Mesh_Data.rgbEmissive.fR;
      Key.fEmissiveG  = Mesh_Data.rgbEmissive.fG;
      Key.fEmissiveB  = Mesh_Data.rgbEmissive.fB;
      Key.fNormalScale = Mesh_Data.fNormalScale;
      Key.fOcclusionStrength = Mesh_Data.fOcclusionStrength;
      Key.bUnlit      = Mesh_Data.bUnlit;
      Key.bDoubleSided = Mesh_Data.bDoubleSided;
      Key.eAlpha      = Mesh_Data.eAlpha;
      Key.fAlphaCutoff = Mesh_Data.fAlphaCutoff;
      return Key;
   }

   bool Mesh_IsSkinBatchable (const MESH_DATA& Mesh_Data)
   {
      bool bBatch = false;

      if (Mesh_Data.pInstanceOwner
       &&  Mesh_Data.nSkin >= 0
       &&  Mesh_Data.pfBoneMatrix
       &&  Mesh_Data.uCount_Bone > 0
       &&  Mesh_Data.uCount_Morph == 0)
         bBatch = true;

      return bBatch;
   }

   struct MESH_INSTANCE_KEY
   {
      const void* pOwner  = nullptr;
      uint32_t    nDrawIx = 0;
      int         nSkin   = -1;

      bool operator== (const MESH_INSTANCE_KEY& other) const
      {
         return pOwner  == other.pOwner
             && nDrawIx == other.nDrawIx
             && nSkin   == other.nSkin;
      }
   };

   struct MESH_INSTANCE_KEY_HASH
   {
      size_t operator() (const MESH_INSTANCE_KEY& Key) const
      {
         size_t n = reinterpret_cast<size_t> (Key.pOwner);
         n ^= static_cast<size_t> (Key.nDrawIx) + 0x9e3779b9u + (n << 6) + (n >> 2);
         n ^= static_cast<size_t> (Key.nSkin + 1) + 0x9e3779b9u + (n << 6) + (n >> 2);
         return n;
      }
   };

   MESH_INSTANCE_KEY Mesh_InstanceKey (const void* pOwner, uint32_t nDrawIx, int nSkin)
   {
      MESH_INSTANCE_KEY Key;
      Key.pOwner  = pOwner;
      Key.nDrawIx = nDrawIx;
      Key.nSkin   = nSkin;
      return Key;
   }

   MESH_INSTANCE_KEY Mesh_DataKey (const MESH_DATA& Mesh_Data)
   {
      MESH_INSTANCE_KEY Key;

      if (Mesh_IsSkinBatchable (Mesh_Data))
         Key = Mesh_InstanceKey (Mesh_Data.pInstanceOwner, 0, Mesh_Data.nSkin);
      else
         Key = Mesh_InstanceKey (Mesh_Data.pInstanceOwner, Mesh_Data.nDrawIx, -1);

      return Key;
   }

   MESH_INSTANCE_KEY Mesh_EntryKey (const SCENE_STATE::MESH_ENTRY& Mesh_Entry)
   {
      MESH_INSTANCE_KEY Key;

      if (Mesh_Entry.pSkinGroup)
         Key = Mesh_InstanceKey (Mesh_Entry.pInstanceOwner, 0, Mesh_Entry.nSkin);
      else
         Key = Mesh_InstanceKey (Mesh_Entry.pInstanceOwner, Mesh_Entry.nDrawIx, -1);

      return Key;
   }

   void Morph_AddPacked (std::vector<float>& aBase, const float* pfDelta, uint32_t nVertex, uint32_t nStride, float dWeight)
   {
      if (pfDelta  &&  dWeight != 0.0f  &&  aBase.size () == static_cast<size_t> (nVertex) * nStride)
      {
         for (uint32_t nI = 0; nI < nVertex * nStride; nI++)
            aBase[nI] += dWeight * pfDelta[nI];
      }
   }

   bool GeometryGpu_Acquire (ANARIDevice pDevice, SCENE_STATE& S, const MESH_DATA& Mesh_Data, SCENE_STATE::MESH_GEOMETRY_GPU*& pOut)
   {
      bool bResult = false;
      pOut = nullptr;

      SCENE_STATE::MESH_GEOMETRY_KEY Key = Mesh_GeometryKey (S, Mesh_Data);
      auto it = S.mapGeometry.find (Key);
      if (it != S.mapGeometry.end ())
      {
         it->second.nRef++;
         pOut = &it->second;
         bResult = true;
      }
      else
      {
         MESH_DATA Draw = Mesh_Data;
         std::vector<float> aBakePosition;
         std::vector<float> aBakeNormal;
         std::vector<float> aBakeTangent;
         std::vector<float> aBakeTexCoord;
         std::vector<float> aBakeTexCoord1;
         std::vector<float> aBakeColor;
         const bool bGpuMorph = S.bMorphGpu  &&  Mesh_Data.uCount_Morph > 0  &&  Mesh_Data.pfMorphPosition;

         if (!bGpuMorph  &&  Mesh_Data.uCount_Morph > 0  &&  Mesh_Data.pfPosition)
         {
            const uint32_t nVertex = Mesh_Data.uCount_Vertex;
            aBakePosition.assign (Mesh_Data.pfPosition, Mesh_Data.pfPosition + static_cast<size_t> (nVertex) * 3);
            if (Mesh_Data.pfNormal)
               aBakeNormal.assign (Mesh_Data.pfNormal, Mesh_Data.pfNormal + static_cast<size_t> (nVertex) * 3);
            if (Mesh_Data.pfTangent)
               aBakeTangent.assign (Mesh_Data.pfTangent, Mesh_Data.pfTangent + static_cast<size_t> (nVertex) * 4);
            if (Mesh_Data.pfTexCoord)
               aBakeTexCoord.assign (Mesh_Data.pfTexCoord, Mesh_Data.pfTexCoord + static_cast<size_t> (nVertex) * 2);
            if (Mesh_Data.pfTexCoord1)
               aBakeTexCoord1.assign (Mesh_Data.pfTexCoord1, Mesh_Data.pfTexCoord1 + static_cast<size_t> (nVertex) * 2);
            if (Mesh_Data.pfColor)
               aBakeColor.assign (Mesh_Data.pfColor, Mesh_Data.pfColor + static_cast<size_t> (nVertex) * 4);

            for (uint32_t nT = 0; nT < Mesh_Data.uCount_Morph; nT++)
            {
               const float dWeight = (Mesh_Data.pfMorphWeight) ? Mesh_Data.pfMorphWeight[nT] : 0.0f;
               if (Mesh_Data.pfMorphPosition)
                  Morph_AddPacked (aBakePosition, Mesh_Data.pfMorphPosition + static_cast<size_t> (nT) * nVertex * 3, nVertex, 3, dWeight);
               if (Mesh_Data.pfMorphNormal)
                  Morph_AddPacked (aBakeNormal, Mesh_Data.pfMorphNormal + static_cast<size_t> (nT) * nVertex * 3, nVertex, 3, dWeight);
               if (Mesh_Data.pfMorphTangent  &&  aBakeTangent.size () == static_cast<size_t> (nVertex) * 4)
               {
                  const float* pfDelta = Mesh_Data.pfMorphTangent + static_cast<size_t> (nT) * nVertex * 3;
                  for (uint32_t nV = 0; nV < nVertex; nV++)
                  {
                     aBakeTangent[nV * 4 + 0] += dWeight * pfDelta[nV * 3 + 0];
                     aBakeTangent[nV * 4 + 1] += dWeight * pfDelta[nV * 3 + 1];
                     aBakeTangent[nV * 4 + 2] += dWeight * pfDelta[nV * 3 + 2];
                  }
               }
               if (Mesh_Data.pfMorphTexCoord)
                  Morph_AddPacked (aBakeTexCoord, Mesh_Data.pfMorphTexCoord + static_cast<size_t> (nT) * nVertex * 2, nVertex, 2, dWeight);
               if (Mesh_Data.pfMorphTexCoord1)
                  Morph_AddPacked (aBakeTexCoord1, Mesh_Data.pfMorphTexCoord1 + static_cast<size_t> (nT) * nVertex * 2, nVertex, 2, dWeight);
               if (Mesh_Data.pfMorphColor)
                  Morph_AddPacked (aBakeColor, Mesh_Data.pfMorphColor + static_cast<size_t> (nT) * nVertex * 4, nVertex, 4, dWeight);
            }

            Draw.pfPosition = aBakePosition.data ();
            if (!aBakeNormal.empty ())
               Draw.pfNormal = aBakeNormal.data ();
            if (!aBakeTangent.empty ())
               Draw.pfTangent = aBakeTangent.data ();
            if (!aBakeTexCoord.empty ())
               Draw.pfTexCoord = aBakeTexCoord.data ();
            if (!aBakeTexCoord1.empty ())
               Draw.pfTexCoord1 = aBakeTexCoord1.data ();
            if (!aBakeColor.empty ())
               Draw.pfColor = aBakeColor.data ();
         }

         uint64_t nCount_Vertex = Draw.uCount_Vertex;
         const bool bLine = Draw.eTopology == DEP::GLTF_PRIMITIVE::kLINES;
         SCENE_STATE::MESH_GEOMETRY_GPU Gpu;

         Gpu.pPositionArray = NewArray1D_Copy (pDevice, Draw.pfPosition, ANARI_FLOAT32_VEC3, nCount_Vertex);
         Gpu.pGeometry      = anariNewGeometry (pDevice, bLine ? "line" : "triangle");
         anariSetParameter (pDevice, Gpu.pGeometry, "vertex.position", ANARI_ARRAY1D, &Gpu.pPositionArray);

         if (bLine  &&  Draw.pfColor)
         {
            Gpu.pColorArray = NewArray1D_Copy (pDevice, Draw.pfColor, ANARI_FLOAT32_VEC4, nCount_Vertex);
            anariSetParameter (pDevice, Gpu.pGeometry, "vertex.color", ANARI_ARRAY1D, &Gpu.pColorArray);
         }

         if (!bLine  &&  Draw.pfNormal)
         {
            Gpu.pNormalArray = NewArray1D_Copy (pDevice, Draw.pfNormal, ANARI_FLOAT32_VEC3, nCount_Vertex);
            anariSetParameter (pDevice, Gpu.pGeometry, "vertex.normal", ANARI_ARRAY1D, &Gpu.pNormalArray);
         }

         if (Draw.pfTexCoord)
         {
            Gpu.pUvArray = NewArray1D_Copy (pDevice, Draw.pfTexCoord, ANARI_FLOAT32_VEC2, nCount_Vertex);
            anariSetParameter (pDevice, Gpu.pGeometry, "vertex.attribute0", ANARI_ARRAY1D, &Gpu.pUvArray);
         }

         if (Draw.pfTexCoord1)
         {
            Gpu.pUv1Array = NewArray1D_Copy (pDevice, Draw.pfTexCoord1, ANARI_FLOAT32_VEC2, nCount_Vertex);
            anariSetParameter (pDevice, Gpu.pGeometry, "vertex.attribute1", ANARI_ARRAY1D, &Gpu.pUv1Array);
         }

         if (Draw.pfTangent)
         {
            Gpu.pTangentArray = NewArray1D_Copy (pDevice, Draw.pfTangent, ANARI_FLOAT32_VEC4, nCount_Vertex);
            anariSetParameter (pDevice, Gpu.pGeometry, "vertex.tangent", ANARI_ARRAY1D, &Gpu.pTangentArray);
         }

         if (!bLine  &&  Draw.puJoint  &&  Draw.pfWeight)
         {
            std::vector<uint32_t> aJoint32 (static_cast<size_t> (nCount_Vertex) * 4);
            for (size_t nI = 0; nI < aJoint32.size (); nI++)
               aJoint32[nI] = Draw.puJoint[nI];
            Gpu.pJointArray  = NewArray1D_Copy (pDevice, aJoint32.data (), ANARI_UINT32_VEC4, nCount_Vertex);
            Gpu.pWeightArray = NewArray1D_Copy (pDevice, Draw.pfWeight, ANARI_FLOAT32_VEC4, nCount_Vertex);
            if (Gpu.pJointArray  &&  Gpu.pWeightArray)
            {
               anariSetParameter (pDevice, Gpu.pGeometry, "vertex.joint",  ANARI_ARRAY1D, &Gpu.pJointArray);
               anariSetParameter (pDevice, Gpu.pGeometry, "vertex.weight", ANARI_ARRAY1D, &Gpu.pWeightArray);
            }
         }

         if (Draw.puIndex  &&  Draw.uCount_Index >= (bLine ? 2u : 3u))
         {
            if (bLine)
               Gpu.pIndexArray = NewArray1D_Copy (pDevice, Draw.puIndex, ANARI_UINT32_VEC2, Draw.uCount_Index / 2);
            else
               Gpu.pIndexArray = NewArray1D_Copy (pDevice, Draw.puIndex, ANARI_UINT32_VEC3, Draw.uCount_Index / 3);
            anariSetParameter (pDevice, Gpu.pGeometry, "primitive.index", ANARI_ARRAY1D, &Gpu.pIndexArray);
         }

         if (bGpuMorph)
         {
            const uint64_t nMorphVert = static_cast<uint64_t> (Draw.uCount_Morph) * nCount_Vertex;
            Gpu.pMorphPositionArray = NewArray1D_Copy (pDevice, Draw.pfMorphPosition, ANARI_FLOAT32_VEC3, nMorphVert);
            if (Gpu.pMorphPositionArray)
            {
               anariSetParameter (pDevice, Gpu.pGeometry, "morph.position", ANARI_ARRAY1D, &Gpu.pMorphPositionArray);
               anariSetParameter (pDevice, Gpu.pGeometry, "morph.count", ANARI_UINT32, &Draw.uCount_Morph);
            }
            if (Draw.pfMorphNormal)
            {
               Gpu.pMorphNormalArray = NewArray1D_Copy (pDevice, Draw.pfMorphNormal, ANARI_FLOAT32_VEC3, nMorphVert);
               if (Gpu.pMorphNormalArray)
                  anariSetParameter (pDevice, Gpu.pGeometry, "morph.normal", ANARI_ARRAY1D, &Gpu.pMorphNormalArray);
            }
            if (Draw.pfMorphTangent)
            {
               Gpu.pMorphTangentArray = NewArray1D_Copy (pDevice, Draw.pfMorphTangent, ANARI_FLOAT32_VEC3, nMorphVert);
               if (Gpu.pMorphTangentArray)
                  anariSetParameter (pDevice, Gpu.pGeometry, "morph.tangent", ANARI_ARRAY1D, &Gpu.pMorphTangentArray);
            }
         }

         anariCommitParameters (pDevice, Gpu.pGeometry);
         Gpu.nRef = 1;

         if (Gpu.pPositionArray  &&  Gpu.pGeometry)
         {
            auto Inserted = S.mapGeometry.emplace (Key, Gpu);
            pOut = &Inserted.first->second;
            bResult = true;
         }
         else
         {
            Retire (S, Gpu.pMorphTangentArray);
            Retire (S, Gpu.pMorphNormalArray);
            Retire (S, Gpu.pMorphPositionArray);
            Retire (S, Gpu.pIndexArray);
            Retire (S, Gpu.pUv1Array);
            Retire (S, Gpu.pTangentArray);
            Retire (S, Gpu.pColorArray);
            Retire (S, Gpu.pUvArray);
            Retire (S, Gpu.pWeightArray);
            Retire (S, Gpu.pJointArray);
            Retire (S, Gpu.pNormalArray);
            Retire (S, Gpu.pPositionArray);
            Retire (S, Gpu.pGeometry);
         }
      }

      return bResult;
   }

   void GeometryGpu_Release (SCENE_STATE& S, const SCENE_STATE::MESH_GEOMETRY_KEY& Key)
   {
      auto it = S.mapGeometry.find (Key);
      if (it != S.mapGeometry.end ())
      {
         it->second.nRef--;
         if (it->second.nRef <= 0)
         {
            Retire (S, it->second.pMorphTangentArray);
            Retire (S, it->second.pMorphNormalArray);
            Retire (S, it->second.pMorphPositionArray);
            Retire (S, it->second.pIndexArray);
            Retire (S, it->second.pUv1Array);
            Retire (S, it->second.pTangentArray);
            Retire (S, it->second.pColorArray);
            Retire (S, it->second.pUvArray);
            Retire (S, it->second.pWeightArray);
            Retire (S, it->second.pJointArray);
            Retire (S, it->second.pNormalArray);
            Retire (S, it->second.pPositionArray);
            Retire (S, it->second.pGeometry);
            S.mapGeometry.erase (it);
         }
      }
   }

   bool GroupGpu_Acquire (ANARIDevice pDevice, SCENE_STATE& S, const MESH_DATA& Mesh_Data, SCENE_STATE::MESH_GROUP_GPU*& pOut)
   {
      bool bResult = false;
      pOut = nullptr;

      SCENE_STATE::MESH_GROUP_KEY Key = Mesh_GroupKey (S, Mesh_Data);
      auto it = S.mapGroup.find (Key);
      if (it != S.mapGroup.end ())
      {
         it->second.nRef++;
         pOut = &it->second;
         bResult = true;
      }
      else
      {
         SCENE_STATE::MESH_GEOMETRY_GPU* pGeometry = nullptr;
         if (GeometryGpu_Acquire (pDevice, S, Mesh_Data, pGeometry)  &&  pGeometry)
         {
            bool         bTextured = Mesh_AlbedoReady (Mesh_Data);
            bool         bEmissive = Mesh_EmissiveReady (Mesh_Data);
            ANARIArray2D pImageArray = nullptr;
            ANARISampler pSampler    = nullptr;

            SCENE_STATE::MESH_GROUP_GPU Group;
            Group.GeometryKey  = Key.Geometry;
            Group.keyTexture    = Texture_KeyAlbedo (Mesh_Data);
            Group.keyEmissive   = Texture_KeyEmissive (Mesh_Data);
            Group.keyMetallicRoughness = Texture_KeyMap (Mesh_Data.mapMetallicRoughness, false);
            Group.keyNormal     = Texture_KeyMap (Mesh_Data.mapNormal, false);
            Group.keyOcclusion = Texture_KeyMap (Mesh_Data.mapOcclusion, false);
            Group.pMaterial    = anariNewMaterial (pDevice, Mesh_Data.bUnlit ? "unlit" : "physicallyBased");

            if (Mesh_Data.bUnlit)
            {
               if (bTextured  &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.pbTexturePixels, Mesh_Data.dimTexture.nW, Mesh_Data.dimTexture.nH, Group.keyTexture, pImageArray, pSampler))
                  anariSetParameter (pDevice, Group.pMaterial, "color", ANARI_SAMPLER, &pSampler);
               else
                  anariSetParameter (pDevice, Group.pMaterial, "color", ANARI_FLOAT32_VEC4, &Mesh_Data.rgbaBaseColor);
            }
            else
            {
               if (bTextured  &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.pbTexturePixels, Mesh_Data.dimTexture.nW, Mesh_Data.dimTexture.nH, Group.keyTexture, pImageArray, pSampler))
               {
                  anariSetParameter (pDevice, Group.pMaterial, "baseColor", ANARI_SAMPLER, &pSampler);
                  anariSetParameter (pDevice, Group.pMaterial, "baseColorFactor", ANARI_FLOAT32_VEC4, &Mesh_Data.rgbaBaseColor);
               }
               else
                  anariSetParameter (pDevice, Group.pMaterial, "baseColor", ANARI_FLOAT32_VEC4, &Mesh_Data.rgbaBaseColor);
               anariSetParameter (pDevice, Group.pMaterial, "metallic",  ANARI_FLOAT32,      &Mesh_Data.fMetallic);
               anariSetParameter (pDevice, Group.pMaterial, "roughness", ANARI_FLOAT32,      &Mesh_Data.fRoughness);
               anariSetParameter (pDevice, Group.pMaterial, "normalScale", ANARI_FLOAT32,   &Mesh_Data.fNormalScale);
               anariSetParameter (pDevice, Group.pMaterial, "occlusionStrength", ANARI_FLOAT32, &Mesh_Data.fOcclusionStrength);

               ANARIArray2D pEmissiveArray   = nullptr;
               ANARISampler pEmissiveSampler = nullptr;
               RGB          rgbEmissive      = Mesh_Data.rgbEmissive;
               if (bEmissive  &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.pbEmissivePixels, Mesh_Data.dimEmissive.nW, Mesh_Data.dimEmissive.nH, Group.keyEmissive, pEmissiveArray, pEmissiveSampler))
               {
                  anariSetParameter (pDevice, Group.pMaterial, "emissive", ANARI_SAMPLER, &pEmissiveSampler);
                  anariSetParameter (pDevice, Group.pMaterial, "emissiveFactor", ANARI_FLOAT32_VEC3, &rgbEmissive);
               }
               else
               {
                  if (Mesh_Data.pbEmissivePixels  &&  !bEmissive)
                  {
                     rgbEmissive.fR = 0.0f;
                     rgbEmissive.fG = 0.0f;
                     rgbEmissive.fB = 0.0f;
                  }
                  anariSetParameter (pDevice, Group.pMaterial, "emissive", ANARI_FLOAT32_VEC3, &rgbEmissive);
               }

               ANARIArray2D pOrmArray = nullptr;
               ANARISampler pOrmSampler = nullptr;
               if (Mesh_MapReady (Mesh_Data.mapMetallicRoughness, Mesh_Data)
                &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.mapMetallicRoughness.pbPixels, Mesh_Data.mapMetallicRoughness.dim.nW, Mesh_Data.mapMetallicRoughness.dim.nH, Group.keyMetallicRoughness, pOrmArray, pOrmSampler))
                  anariSetParameter (pDevice, Group.pMaterial, "metallicRoughness", ANARI_SAMPLER, &pOrmSampler);

               ANARIArray2D pNormalArray = nullptr;
               ANARISampler pNormalSampler = nullptr;
               if (Mesh_MapReady (Mesh_Data.mapNormal, Mesh_Data)
                &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.mapNormal.pbPixels, Mesh_Data.mapNormal.dim.nW, Mesh_Data.mapNormal.dim.nH, Group.keyNormal, pNormalArray, pNormalSampler))
                  anariSetParameter (pDevice, Group.pMaterial, "normal", ANARI_SAMPLER, &pNormalSampler);

               ANARIArray2D pAoArray = nullptr;
               ANARISampler pAoSampler = nullptr;
               if (Mesh_MapReady (Mesh_Data.mapOcclusion, Mesh_Data)
                &&  TextureGpu_Acquire (pDevice, S, Mesh_Data.mapOcclusion.pbPixels, Mesh_Data.mapOcclusion.dim.nW, Mesh_Data.mapOcclusion.dim.nH, Group.keyOcclusion, pAoArray, pAoSampler))
                  anariSetParameter (pDevice, Group.pMaterial, "occlusion", ANARI_SAMPLER, &pAoSampler);
            }
            if (Mesh_Data.eAlpha == DEP::GLTF_MATERIAL::kMASK)
            {
               anariSetParameter (pDevice, Group.pMaterial, "alphaMode",   ANARI_STRING,  "mask");
               anariSetParameter (pDevice, Group.pMaterial, "alphaCutoff", ANARI_FLOAT32, &Mesh_Data.fAlphaCutoff);
            }
            else if (Mesh_Data.eAlpha == DEP::GLTF_MATERIAL::kBLEND)
               anariSetParameter (pDevice, Group.pMaterial, "alphaMode", ANARI_STRING, "blend");
            const uint8_t bDoubleSided = Mesh_Data.bDoubleSided ? 1 : 0;
            anariSetParameter (pDevice, Group.pMaterial, "doubleSided", ANARI_BOOL, &bDoubleSided);
            anariCommitParameters (pDevice, Group.pMaterial);

            Group.pSurface = anariNewSurface (pDevice);
            anariSetParameter (pDevice, Group.pSurface, "geometry", ANARI_GEOMETRY, &pGeometry->pGeometry);
            anariSetParameter (pDevice, Group.pSurface, "material", ANARI_MATERIAL, &Group.pMaterial);
            anariCommitParameters (pDevice, Group.pSurface);

            ANARIArray1D pSurfaceArray = anariNewArray1D (pDevice, &Group.pSurface, nullptr, nullptr, ANARI_SURFACE, 1);
            Group.pGroup = anariNewGroup (pDevice);
            anariSetParameter (pDevice, Group.pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
            anariCommitParameters (pDevice, Group.pGroup);
            anariRelease (pDevice, pSurfaceArray);

            Group.nRef = 1;
            auto Inserted = S.mapGroup.emplace (Key, Group);
            pOut = &Inserted.first->second;
            bResult = true;
         }
      }

      return bResult;
   }

   void GroupGpu_Release (SCENE_STATE& S, const SCENE_STATE::MESH_GROUP_KEY& Key)
   {
      auto it = S.mapGroup.find (Key);
      if (it != S.mapGroup.end ())
      {
         it->second.nRef--;
         if (it->second.nRef <= 0)
         {
            TextureGpu_Release (S, it->second.keyTexture);
            TextureGpu_Release (S, it->second.keyEmissive);
            TextureGpu_Release (S, it->second.keyMetallicRoughness);
            TextureGpu_Release (S, it->second.keyNormal);
            TextureGpu_Release (S, it->second.keyOcclusion);
            Retire (S, it->second.pGroup);
            Retire (S, it->second.pSurface);
            Retire (S, it->second.pMaterial);
            GeometryGpu_Release (S, it->second.GeometryKey);
            S.mapGroup.erase (it);
         }
      }
   }

   bool BoneGpu_Acquire (ANARIDevice pDevice, SCENE_STATE& S, const MESH_DATA& Mesh_Data, SCENE_STATE::MESH_BONE_GPU*& pOut)
   {
      bool bResult = false;
      pOut = nullptr;

      if (Mesh_Data.pInstanceOwner  &&  Mesh_Data.nSkin >= 0  &&  Mesh_Data.pfBoneMatrix  &&  Mesh_Data.uCount_Bone > 0)
      {
         uint32_t nBone = Mesh_Data.uCount_Bone;
         if (nBone > 255)
            nBone = 255;

         SCENE_STATE::MESH_BONE_KEY Key;
         Key.pOwner = Mesh_Data.pInstanceOwner;
         Key.nSkin  = Mesh_Data.nSkin;

         auto it = S.mapBone.find (Key);
         if (it != S.mapBone.end ())
         {
            it->second.nRef++;
            pOut = &it->second;
            bResult = true;
         }
         else
         {
            SCENE_STATE::MESH_BONE_GPU Gpu;
            Gpu.pBoneArray = NewArray1D_Copy (pDevice, Mesh_Data.pfBoneMatrix, ANARI_FLOAT32_MAT4, nBone);
            if (Gpu.pBoneArray)
            {
               Gpu.uCount_Bone = nBone;
               Gpu.aBoneComm.assign (Mesh_Data.pfBoneMatrix, Mesh_Data.pfBoneMatrix + static_cast<size_t> (nBone) * 16);
               Gpu.nRef = 1;
               auto Inserted = S.mapBone.emplace (Key, std::move (Gpu));
               pOut = &Inserted.first->second;
               bResult = true;
            }
         }
      }

      return bResult;
   }

   void BoneGpu_Release (SCENE_STATE& S, const void* pOwner, int nSkin)
   {
      SCENE_STATE::MESH_BONE_KEY Key;
      Key.pOwner = pOwner;
      Key.nSkin  = nSkin;

      auto it = S.mapBone.find (Key);
      if (it != S.mapBone.end ())
      {
         it->second.nRef--;
         if (it->second.nRef <= 0)
         {
            Retire (S, it->second.pBoneArray);
            S.mapBone.erase (it);
         }
      }
   }

   bool MorphGpu_Acquire (ANARIDevice pDevice, SCENE_STATE& S, const MESH_DATA& Mesh_Data, SCENE_STATE::MESH_MORPH_GPU*& pOut)
   {
      bool bResult = false;
      pOut = nullptr;

      if (S.bMorphGpu  &&  Mesh_Data.pInstanceOwner  &&  Mesh_Data.uCount_Morph > 0  &&  Mesh_Data.pfMorphWeight)
      {
         uint32_t nWeight = Mesh_Data.uCount_Morph;
         if (nWeight > 256)
            nWeight = 256;

         SCENE_STATE::MESH_MORPH_KEY Key;
         Key.pOwner  = Mesh_Data.pInstanceOwner;
         Key.nDrawIx = Mesh_Data.nDrawIx;

         auto it = S.mapMorph.find (Key);
         if (it != S.mapMorph.end ())
         {
            it->second.nRef++;
            pOut = &it->second;
            bResult = true;
         }
         else
         {
            SCENE_STATE::MESH_MORPH_GPU Gpu;
            Gpu.pMorphArray = NewArray1D_Copy (pDevice, Mesh_Data.pfMorphWeight, ANARI_FLOAT32, nWeight);
            if (Gpu.pMorphArray)
            {
               Gpu.uCount_Morph = nWeight;
               Gpu.aMorphComm.assign (Mesh_Data.pfMorphWeight, Mesh_Data.pfMorphWeight + nWeight);
               Gpu.nRef = 1;
               auto Inserted = S.mapMorph.emplace (Key, std::move (Gpu));
               pOut = &Inserted.first->second;
               bResult = true;
            }
         }
      }

      return bResult;
   }

   void MorphGpu_Release (SCENE_STATE& S, const void* pOwner, uint32_t nDrawIx)
   {
      SCENE_STATE::MESH_MORPH_KEY Key;
      Key.pOwner  = pOwner;
      Key.nDrawIx = nDrawIx;

      auto it = S.mapMorph.find (Key);
      if (it != S.mapMorph.end ())
      {
         it->second.nRef--;
         if (it->second.nRef <= 0)
         {
            Retire (S, it->second.pMorphArray);
            S.mapMorph.erase (it);
         }
      }
   }

   void MeshEntry_BindMorph (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry, const MESH_DATA& Mesh_Data)
   {
      if (S.bMorphGpu  &&  Mesh_Data.uCount_Morph > 0  &&  Mesh_Data.pfMorphWeight)
      {
         SCENE_STATE::MESH_MORPH_GPU* pMorph = nullptr;
         if (MorphGpu_Acquire (pDevice, S, Mesh_Data, pMorph)  &&  pMorph)
         {
            Mesh_Entry.pMorphArray  = pMorph->pMorphArray;
            Mesh_Entry.uCount_Morph = pMorph->uCount_Morph;
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "morph.weight", ANARI_ARRAY1D, &Mesh_Entry.pMorphArray);
         }
      }
   }

   void MeshEntry_ReleaseSurfaces (SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry)
   {
      if (!Mesh_Entry.aSurfaceKey.empty ())
      {
         for (const SCENE_STATE::MESH_GROUP_KEY& Key : Mesh_Entry.aSurfaceKey)
            GroupGpu_Release (S, Key);
         Mesh_Entry.aSurfaceKey.clear ();
      }
      else if (Mesh_Entry.pInstance)
         GroupGpu_Release (S, Mesh_Entry.GroupKey);

      Retire (S, Mesh_Entry.pSkinGroup);
      Mesh_Entry.pSkinGroup = nullptr;
      Mesh_Entry.GroupKey   = SCENE_STATE::MESH_GROUP_KEY ();
   }

   bool Mesh_SkinSurfaceHas (const SCENE_STATE::MESH_ENTRY& Mesh_Entry, const SCENE_STATE::MESH_GROUP_KEY& Key)
   {
      bool bHas = false;

      for (const SCENE_STATE::MESH_GROUP_KEY& Have : Mesh_Entry.aSurfaceKey)
      {
         if (Have == Key)
            bHas = true;
      }

      return bHas;
   }

   bool MeshEntry_RebuildSkinGroup (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry)
   {
      bool                     bResult = false;
      std::vector<ANARISurface> aSurface;

      (void) S;

      aSurface.reserve (Mesh_Entry.aSurfaceKey.size ());
      for (const SCENE_STATE::MESH_GROUP_KEY& Key : Mesh_Entry.aSurfaceKey)
      {
         auto it = S.mapGroup.find (Key);
         if (it != S.mapGroup.end ()  &&  it->second.pSurface)
            aSurface.push_back (it->second.pSurface);
      }

      if (!aSurface.empty ()  &&  Mesh_Entry.pInstance)
      {
         ANARIArray1D pSurfaceArray = anariNewArray1D (pDevice, aSurface.data (), nullptr, nullptr, ANARI_SURFACE, aSurface.size ());

         if (Mesh_Entry.pSkinGroup)
         {
            anariSetParameter (pDevice, Mesh_Entry.pSkinGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
            anariCommitParameters (pDevice, Mesh_Entry.pSkinGroup);
            anariRelease (pDevice, pSurfaceArray);
            bResult = true;
         }
         else
         {
            ANARIGroup pGroup = anariNewGroup (pDevice);

            anariSetParameter (pDevice, pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
            anariCommitParameters (pDevice, pGroup);
            anariRelease (pDevice, pSurfaceArray);

            Mesh_Entry.pSkinGroup = pGroup;
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "group", ANARI_GROUP, &Mesh_Entry.pSkinGroup);
            anariCommitParameters (pDevice, Mesh_Entry.pInstance);
            bResult = true;
         }
      }

      return bResult;
   }

   bool MeshEntry_AddSkinSurfaces (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry, const std::vector<const MESH_DATA*>& aDraw)
   {
      bool bAdded = false;

      for (const MESH_DATA* pDraw : aDraw)
      {
         SCENE_STATE::MESH_GROUP_GPU* pGroup = nullptr;
         SCENE_STATE::MESH_GROUP_KEY  Key    = Mesh_GroupKey (S, *pDraw);

         if (Mesh_SkinSurfaceHas (Mesh_Entry, Key))
            continue;

         if (GroupGpu_Acquire (pDevice, S, *pDraw, pGroup)  &&  pGroup)
         {
            Mesh_Entry.aSurfaceKey.push_back (Key);
            bAdded = true;
         }
      }

      if (bAdded)
         MeshEntry_RebuildSkinGroup (pDevice, S, Mesh_Entry);

      return bAdded;
   }

   void MeshEntry_BindBones (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry, const MESH_DATA& Mesh_Data)
   {
      if (Mesh_Data.pfBoneMatrix  &&  Mesh_Data.uCount_Bone > 0)
      {
         uint32_t nBone = Mesh_Data.uCount_Bone;
         if (nBone > 255)
            nBone = 255;

         Mesh_Entry.nSkin = Mesh_Data.nSkin;

         SCENE_STATE::MESH_BONE_GPU* pBone = nullptr;
         if (BoneGpu_Acquire (pDevice, S, Mesh_Data, pBone)  &&  pBone)
         {
            Mesh_Entry.pBoneArray  = pBone->pBoneArray;
            Mesh_Entry.uCount_Bone = pBone->uCount_Bone;
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
         }
         else
         {
            Mesh_Entry.nSkin      = -1;
            Mesh_Entry.pBoneArray = NewArray1D_Copy (pDevice, Mesh_Data.pfBoneMatrix, ANARI_FLOAT32_MAT4, nBone);
            if (Mesh_Entry.pBoneArray)
            {
               anariSetParameter (pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
               Mesh_Entry.uCount_Bone = nBone;
               Mesh_Entry.aBoneComm.assign (Mesh_Data.pfBoneMatrix, Mesh_Data.pfBoneMatrix + static_cast<size_t> (nBone) * 16);
            }
         }
      }
   }

   void MeshEntry_CreateSkin (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry, const std::vector<const MESH_DATA*>& aDraw)
   {
      if (!aDraw.empty ())
      {
         const MESH_DATA& Mesh_Data = *aDraw[0];

         Mesh_Entry.pInstanceOwner = Mesh_Data.pInstanceOwner;
         Mesh_Entry.nDrawIx        = 0;
         Mesh_Entry.nSkin          = Mesh_Data.nSkin;
         Mesh_Entry.pInstance      = anariNewInstance (pDevice, "transform");
         if (Mesh_Entry.pInstance)
         {
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, Mesh_Data.mWorld.afElement);
            MeshEntry_BindBones (pDevice, S, Mesh_Entry, Mesh_Data);
            if (!MeshEntry_AddSkinSurfaces (pDevice, S, Mesh_Entry, aDraw)  ||  !Mesh_Entry.pSkinGroup)
            {
               MeshEntry_ReleaseSurfaces (S, Mesh_Entry);
               Retire (S, Mesh_Entry.pInstance);
               Mesh_Entry.pInstance = nullptr;
               if (Mesh_Entry.pInstanceOwner  &&  Mesh_Entry.nSkin >= 0  &&  Mesh_Entry.pBoneArray)
                  BoneGpu_Release (S, Mesh_Entry.pInstanceOwner, Mesh_Entry.nSkin);
               else
                  Retire (S, Mesh_Entry.pBoneArray);
               Mesh_Entry.pBoneArray  = nullptr;
               Mesh_Entry.uCount_Bone = 0;
            }
            else
               Mesh_Entry.mComm = Mesh_Data.mWorld;
         }
      }
   }

   void MeshEntry_Retire (SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry)
   {
      if (Mesh_Entry.pInstance  &&  Mesh_Entry.nSkin < 0)
      {
         auto it = S.mapShown.find (Mesh_Entry.pInstanceOwner);

         if (it != S.mapShown.end ())
         {
            it->second.erase (Mesh_Entry.nDrawIx);
            if (it->second.empty ())
               S.mapShown.erase (it);
         }
      }

      MeshEntry_ReleaseSurfaces (S, Mesh_Entry);
      if (Mesh_Entry.pInstanceOwner  &&  Mesh_Entry.nSkin >= 0  &&  Mesh_Entry.pBoneArray)
         BoneGpu_Release (S, Mesh_Entry.pInstanceOwner, Mesh_Entry.nSkin);
      else
         Retire (S, Mesh_Entry.pBoneArray);
      if (Mesh_Entry.pInstanceOwner  &&  Mesh_Entry.pMorphArray)
         MorphGpu_Release (S, Mesh_Entry.pInstanceOwner, Mesh_Entry.nDrawIx);
      Retire (S, Mesh_Entry.pInstance);
      Mesh_Entry = SCENE_STATE::MESH_ENTRY ();
   }

   void MeshEntry_Create (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::MESH_ENTRY& Mesh_Entry, const MESH_DATA& Mesh_Data)
   {
      SCENE_STATE::MESH_GROUP_GPU* pGroup = nullptr;

      Mesh_Entry.pInstanceOwner = Mesh_Data.pInstanceOwner;
      Mesh_Entry.nDrawIx        = Mesh_Data.nDrawIx;

      if (GroupGpu_Acquire (pDevice, S, Mesh_Data, pGroup)  &&  pGroup)
      {
         Mesh_Entry.GroupKey  = Mesh_GroupKey (S, Mesh_Data);
         Mesh_Entry.pInstance = anariNewInstance (pDevice, "transform");
         if (Mesh_Entry.pInstance)
         {
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "group", ANARI_GROUP, &pGroup->pGroup);
            anariSetParameter (pDevice, Mesh_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, Mesh_Data.mWorld.afElement);
            Mesh_Entry.nSkin = Mesh_Data.nSkin;
            if (Mesh_Data.pfBoneMatrix  &&  Mesh_Data.uCount_Bone > 0)
            {
               uint32_t nBone = Mesh_Data.uCount_Bone;
               if (nBone > 255)
                  nBone = 255;
               SCENE_STATE::MESH_BONE_GPU* pBone = nullptr;
               if (BoneGpu_Acquire (pDevice, S, Mesh_Data, pBone)  &&  pBone)
               {
                  Mesh_Entry.pBoneArray  = pBone->pBoneArray;
                  Mesh_Entry.uCount_Bone = pBone->uCount_Bone;
                  anariSetParameter (pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
               }
               else
               {
                  Mesh_Entry.nSkin      = -1;
                  Mesh_Entry.pBoneArray = NewArray1D_Copy (pDevice, Mesh_Data.pfBoneMatrix, ANARI_FLOAT32_MAT4, nBone);
                  if (Mesh_Entry.pBoneArray)
                  {
                     anariSetParameter (pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
                     Mesh_Entry.uCount_Bone = nBone;
                     Mesh_Entry.aBoneComm.assign (Mesh_Data.pfBoneMatrix, Mesh_Data.pfBoneMatrix + static_cast<size_t> (nBone) * 16);
                  }
               }
            }
            MeshEntry_BindMorph (pDevice, S, Mesh_Entry, Mesh_Data);
            anariCommitParameters (pDevice, Mesh_Entry.pInstance);
            Mesh_Entry.mComm = Mesh_Data.mWorld;
            if (Mesh_Entry.nSkin < 0)
               S.mapShown[Mesh_Entry.pInstanceOwner].insert (Mesh_Entry.nDrawIx);
         }
         else
         {
            GroupGpu_Release (S, Mesh_Entry.GroupKey);
            Mesh_Entry.GroupKey = SCENE_STATE::MESH_GROUP_KEY ();
         }
      }
   }

   void BoxEntry_Retire (RENDERER::ANARI::SCENE_STATE& S, RENDERER::ANARI::SCENE_STATE::BOX_ENTRY& Box_Entry)
   {
      Retire (S, Box_Entry.pInstance);
      Retire (S, Box_Entry.pGroup);
      Retire (S, Box_Entry.pSurface);
      Retire (S, Box_Entry.pMaterial);
      Retire (S, Box_Entry.pGeometry);
      Box_Entry = RENDERER::ANARI::SCENE_STATE::BOX_ENTRY ();
   }

   void PanelEntry_Retire (RENDERER::ANARI::SCENE_STATE& S, RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY& Panel_Entry)
   {
      Retire (S, Panel_Entry.pInstance);
      Retire (S, Panel_Entry.pGroup);
      Retire (S, Panel_Entry.pSurface);
      Retire (S, Panel_Entry.pMaterial);
      Retire (S, Panel_Entry.pSampler);
      Retire (S, Panel_Entry.pImageArray);
      Retire (S, Panel_Entry.pImage_Ping);
      Retire (S, Panel_Entry.pGeometry);
      Panel_Entry = RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY ();
   }

   // A material is never re-committed once its surface has been finalized.
   // Halogen's Material::commitParameters destroys its filament MaterialInstance
   // and builds a fresh one, and helium runs every commitParameters() in a flush
   // before the first finalize(). So re-committing a live material destroys an
   // instance the surface's Renderable is still bound to, which trips an assert
   // inside filament and aborts the process. Recolouring a box means a brand new
   // material object instead -- see the colour branch in SyncBoxes.
   ANARIMaterial BoxMaterial_Create (ANARIDevice pDevice, const RGB& rgbColor)
   {
      ANARIMaterial pMaterial  = anariNewMaterial (pDevice, "physicallyBased");
      float         fMetallic  = 0.0f;
      float         fRoughness = 0.85f;
      float         fOpacity   = 0.75f;   // TEMP debug: box translucency (0 = invisible, 1 = solid)

      // Halogen's blend material is Filament "transparent", which expects
      // PREMULTIPLIED alpha, but the shader leaves rgb un-premultiplied. So
      // premultiply here (rgb *= opacity) and pass the same opacity as alpha.
      // Without this the box color is added at full brightness regardless of
      // opacity -- overlaps blow out to white and changing opacity does
      // nothing visible.
      float afBaseColor[4] = { rgbColor.fR * fOpacity, rgbColor.fG * fOpacity, rgbColor.fB * fOpacity, 1.0f };
      anariSetParameter (pDevice, pMaterial, "baseColor", ANARI_FLOAT32_VEC4, afBaseColor);
      anariSetParameter (pDevice, pMaterial, "metallic",  ANARI_FLOAT32,      &fMetallic);
      anariSetParameter (pDevice, pMaterial, "roughness", ANARI_FLOAT32,      &fRoughness);
      anariSetParameter (pDevice, pMaterial, "opacity",   ANARI_FLOAT32,      &fOpacity);
      anariSetParameter (pDevice, pMaterial, "alphaMode", ANARI_STRING,       "blend");
      anariCommitParameters (pDevice, pMaterial);

      return pMaterial;
   }

   void BoxEntry_Create (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, RENDERER::ANARI::SCENE_STATE::BOX_ENTRY& Box_Entry, const BOX_DATA& Box_Data)
   {
      Box_Entry.pGeometry = anariNewGeometry (pDevice, "triangle");
      anariSetParameter (pDevice, Box_Entry.pGeometry, "vertex.position", ANARI_ARRAY1D, &S.pBoxPositionArray);
      anariSetParameter (pDevice, Box_Entry.pGeometry, "vertex.normal",   ANARI_ARRAY1D, &S.pBoxNormalArray);
      anariSetParameter (pDevice, Box_Entry.pGeometry, "primitive.index", ANARI_ARRAY1D, &S.pBoxIndexArray);
      anariCommitParameters (pDevice, Box_Entry.pGeometry);

      Box_Entry.pMaterial = BoxMaterial_Create (pDevice, Box_Data.rgbColor);

      Box_Entry.pSurface = anariNewSurface (pDevice);
      anariSetParameter (pDevice, Box_Entry.pSurface, "geometry", ANARI_GEOMETRY, &Box_Entry.pGeometry);
      anariSetParameter (pDevice, Box_Entry.pSurface, "material", ANARI_MATERIAL, &Box_Entry.pMaterial);
      anariCommitParameters (pDevice, Box_Entry.pSurface);

      ANARIArray1D pSurfaceArray = anariNewArray1D (pDevice, &Box_Entry.pSurface, nullptr, nullptr, ANARI_SURFACE, 1);
      Box_Entry.pGroup = anariNewGroup (pDevice);
      anariSetParameter (pDevice, Box_Entry.pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
      anariCommitParameters (pDevice, Box_Entry.pGroup);
      anariRelease (pDevice, pSurfaceArray);

      Box_Entry.pInstance = anariNewInstance (pDevice, "transform");
      anariSetParameter (pDevice, Box_Entry.pInstance, "group", ANARI_GROUP, &Box_Entry.pGroup);
      anariSetParameter (pDevice, Box_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, Box_Data.mWorld.afElement);
      anariCommitParameters (pDevice, Box_Entry.pInstance);
      Box_Entry.mComm = Box_Data.mWorld;
      Box_Entry.rgbComm = Box_Data.rgbColor;
   }

   // image2D wants CPU RGBA8; Halogen's convertToRGBA8 decodes plain
   // UFIXED8 variants (the _SRGB forms fall through to black), so use
   // UFIXED8_VEC4. Pixels arrive straight-alpha from the panel.
   // RmlUi writes sRGB-encoded colour. The sampler's "sRGB" colour space
   // decodes it before blending; read as linear, the view's output encode
   // lifts every panel colour and widens the glyph edges.
   void PanelEntry_BindImage (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY& Panel_Entry, const PANEL_DATA& Panel_Data)
   {
      Panel_Entry.pImageArray = NewArray2D_Copy (pDevice, Panel_Data.pbPixels, ANARI_UFIXED8_VEC4, Panel_Data.dim.nW, Panel_Data.dim.nH);

      // "mipmap" is a Halogen extension; other devices ignore it and mip as usual.
      uint8_t bFilter = Panel_Data.bFilter;
      if (bFilter != PANEL_PROPERTIES::kNEAREST  &&  bFilter != PANEL_PROPERTIES::kLINEAR)
         bFilter = PANEL_PROPERTIES::kMIPMAP;

      const char*   szFilter = (bFilter == PANEL_PROPERTIES::kNEAREST) ? "nearest" : "linear";
      const uint8_t bMipmap  = (bFilter == PANEL_PROPERTIES::kMIPMAP) ? 1 : 0;

      Panel_Entry.pSampler = anariNewSampler (pDevice, "image2D");
      anariSetParameter (pDevice, Panel_Entry.pSampler, "image",     ANARI_ARRAY2D, &Panel_Entry.pImageArray);
      anariSetParameter (pDevice, Panel_Entry.pSampler, "filter",    ANARI_STRING,  szFilter);
      anariSetParameter (pDevice, Panel_Entry.pSampler, "mipmap",    ANARI_BOOL,    &bMipmap);
      anariSetParameter (pDevice, Panel_Entry.pSampler, "colorSpace", ANARI_STRING, "sRGB");
      anariSetParameter (pDevice, Panel_Entry.pSampler, "wrapMode1", ANARI_STRING,  "clampToEdge");
      anariSetParameter (pDevice, Panel_Entry.pSampler, "wrapMode2", ANARI_STRING,  "clampToEdge");
      anariCommitParameters (pDevice, Panel_Entry.pSampler);

      // HALOGEN_MATERIAL_UNLIT: emits the sampled texel directly, lighting-
      // independent -- the correct model for UI. Per-texel alpha rides the
      // texture under alphaMode "blend".
      Panel_Entry.pMaterial = anariNewMaterial (pDevice, "unlit");
      anariSetParameter (pDevice, Panel_Entry.pMaterial, "alphaMode", ANARI_STRING, "blend");
      anariSetParameter (pDevice, Panel_Entry.pMaterial, "color", ANARI_SAMPLER, &Panel_Entry.pSampler);
      anariCommitParameters (pDevice, Panel_Entry.pMaterial);

      Panel_Entry.nWidth  = Panel_Data.dim.nW;
      Panel_Entry.nHeight = Panel_Data.dim.nH;
      Panel_Entry.bFilter = Panel_Data.bFilter;
      Panel_Entry.nSerial = Panel_Data.nSerial;
   }

   // Helium skips commitParameters unless a parameter actually changed, so
   // ping-pong two image2Ds of the same size and re-set "image". Halogen
   // setImage's the existing Filament texture and skips mipgen on reuse.
   // Linear filter keeps rounded-rect edges smooth. Do not commit the material.
   void PanelEntry_RefreshImage (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE&, RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY& Panel_Entry, const PANEL_DATA& Panel_Data)
   {
      if (Panel_Entry.pSampler
       &&  Panel_Data.pbPixels
       &&  Panel_Data.dim.nW == Panel_Entry.nWidth
       &&  Panel_Data.dim.nH == Panel_Entry.nHeight
       &&  Panel_Data.dim.nW > 0
       &&  Panel_Data.dim.nH > 0)
      {
         ANARIArray2D pBack = Panel_Entry.pImage_Ping;
         if (!pBack)
            pBack = NewArray2D_Copy (pDevice, Panel_Data.pbPixels, ANARI_UFIXED8_VEC4, static_cast<uint64_t> (Panel_Data.dim.nW), static_cast<uint64_t> (Panel_Data.dim.nH));
         else
         {
            void* pDest = anariMapArray (pDevice, pBack);
            if (pDest)
            {
               const size_t nBytes = static_cast<size_t> (Panel_Data.dim.nW) * static_cast<size_t> (Panel_Data.dim.nH) * Array_ElementBytes (ANARI_UFIXED8_VEC4);
               std::memcpy (pDest, Panel_Data.pbPixels, nBytes);
            }
            anariUnmapArray (pDevice, pBack);
         }

         if (pBack)
         {
            Panel_Entry.pImage_Ping  = Panel_Entry.pImageArray;
            Panel_Entry.pImageArray  = pBack;
            anariSetParameter (pDevice, Panel_Entry.pSampler, "image", ANARI_ARRAY2D, &Panel_Entry.pImageArray);
            anariCommitParameters (pDevice, Panel_Entry.pSampler);
            Panel_Entry.pPixelKey = Panel_Data.pbPixels;
            Panel_Entry.nSerial   = Panel_Data.nSerial;
         }
      }
   }

   void PanelEntry_Create (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY& Panel_Entry, const PANEL_DATA& Panel_Data)
   {
      Panel_Entry.qwObjectIx = Panel_Data.qwObjectIx;
      Panel_Entry.pPixelKey  = Panel_Data.pbPixels;

      Panel_Entry.pGeometry = anariNewGeometry (pDevice, "triangle");
      anariSetParameter (pDevice, Panel_Entry.pGeometry, "vertex.position",   ANARI_ARRAY1D, &S.pQuadPositionArray);
      anariSetParameter (pDevice, Panel_Entry.pGeometry, "vertex.normal",     ANARI_ARRAY1D, &S.pQuadNormalArray);
      anariSetParameter (pDevice, Panel_Entry.pGeometry, "vertex.attribute0", ANARI_ARRAY1D, &S.pQuadUvArray);
      anariSetParameter (pDevice, Panel_Entry.pGeometry, "primitive.index",   ANARI_ARRAY1D, &S.pQuadIndexArray);
      anariCommitParameters (pDevice, Panel_Entry.pGeometry);

      PanelEntry_BindImage (pDevice, Panel_Entry, Panel_Data);

      Panel_Entry.pSurface = anariNewSurface (pDevice);
      anariSetParameter (pDevice, Panel_Entry.pSurface, "geometry", ANARI_GEOMETRY, &Panel_Entry.pGeometry);
      anariSetParameter (pDevice, Panel_Entry.pSurface, "material", ANARI_MATERIAL, &Panel_Entry.pMaterial);
      anariCommitParameters (pDevice, Panel_Entry.pSurface);

      ANARIArray1D pSurfaceArray = anariNewArray1D (pDevice, &Panel_Entry.pSurface, nullptr, nullptr, ANARI_SURFACE, 1);
      Panel_Entry.pGroup = anariNewGroup (pDevice);
      anariSetParameter (pDevice, Panel_Entry.pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
      anariCommitParameters (pDevice, Panel_Entry.pGroup);
      anariRelease (pDevice, pSurfaceArray);

      Panel_Entry.pInstance = anariNewInstance (pDevice, "transform");
      anariSetParameter (pDevice, Panel_Entry.pInstance, "group", ANARI_GROUP, &Panel_Entry.pGroup);
      anariSetParameter (pDevice, Panel_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, Panel_Data.mWorld.afElement);
      anariCommitParameters (pDevice, Panel_Entry.pInstance);
      Panel_Entry.mComm = Panel_Data.mWorld;
   }

   void BoxShared_Ensure (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, const UV_SPHERE& UnitBox)
   {
      if (!S.pBoxPositionArray  &&  !UnitBox.aPositions.empty ())
      {
         uint64_t nBoxVertexCount   = UnitBox.aPositions.size () / 3;
         uint64_t nBoxTriangleCount = UnitBox.aIndices.size () / 3;
         S.pBoxPositionArray = anariNewArray1D (pDevice, UnitBox.aPositions.data (), nullptr, nullptr, ANARI_FLOAT32_VEC3, nBoxVertexCount);
         S.pBoxNormalArray   = anariNewArray1D (pDevice, UnitBox.aNormals.data (),   nullptr, nullptr, ANARI_FLOAT32_VEC3, nBoxVertexCount);
         S.pBoxIndexArray    = anariNewArray1D (pDevice, UnitBox.aIndices.data (),   nullptr, nullptr, ANARI_UINT32_VEC3,  nBoxTriangleCount);
      }
   }

   void PanelShared_Ensure (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S)
   {
      if (!S.pQuadPositionArray)
      {
         // Shared unit quad in the local XY plane, +Z normal, attribute0 = UVs.
         // V is flipped vs. position: ANARI/Filament sample v=0 at the bottom
         // while the UI canvas is top-down, so the quad's top edge maps to v=1
         // to keep the document upright. Double-sided (front + reversed
         // winding) so back-face culling can't hide a panel turned away from
         // the camera.
         static const float aQuadPosition[12] = { -0.5f, -0.5f, 0.0f,  0.5f, -0.5f, 0.0f,  0.5f, 0.5f, 0.0f,  -0.5f, 0.5f, 0.0f };
         static const float aQuadNormal[12]   = {  0.0f,  0.0f, 1.0f,  0.0f,  0.0f, 1.0f,  0.0f, 0.0f, 1.0f,   0.0f, 0.0f, 1.0f };
         static const float aQuadUv[8]        = {  0.0f,  0.0f,  1.0f,  0.0f,  1.0f, 1.0f,  0.0f, 1.0f };
         static const uint32_t aQuadIndex[12] = { 0, 1, 2,  0, 2, 3,   0, 2, 1,  0, 3, 2 };

         S.pQuadPositionArray = anariNewArray1D (pDevice, aQuadPosition, nullptr, nullptr, ANARI_FLOAT32_VEC3, 4);
         S.pQuadNormalArray   = anariNewArray1D (pDevice, aQuadNormal,   nullptr, nullptr, ANARI_FLOAT32_VEC3, 4);
         S.pQuadUvArray       = anariNewArray1D (pDevice, aQuadUv,       nullptr, nullptr, ANARI_FLOAT32_VEC2, 4);
         S.pQuadIndexArray    = anariNewArray1D (pDevice, aQuadIndex,    nullptr, nullptr, ANARI_UINT32_VEC3, 4);
      }
   }

   void Mesh_DrawMap (const std::vector<MESH_DATA>& aMesh_Data, std::unordered_map<MESH_INSTANCE_KEY, const MESH_DATA*, MESH_INSTANCE_KEY_HASH>& mapDraw)
   {
      mapDraw.reserve (aMesh_Data.size ());
      for (const MESH_DATA& Mesh_Data : aMesh_Data)
      {
         if (Mesh_IsDrawable (Mesh_Data))
            mapDraw.emplace (Mesh_DataKey (Mesh_Data), &Mesh_Data);
      }
   }

   struct MESH_CLUSTER
   {
      MESH_INSTANCE_KEY             Key;
      std::vector<const MESH_DATA*> aDraw;
   };

   void Mesh_Cluster (const std::vector<MESH_DATA>& aMesh_Data, std::vector<MESH_CLUSTER>& aCluster)
   {
      std::unordered_map<MESH_INSTANCE_KEY, size_t, MESH_INSTANCE_KEY_HASH> mapIx;

      aCluster.clear ();
      mapIx.reserve (aMesh_Data.size ());

      for (const MESH_DATA& Mesh_Data : aMesh_Data)
      {
         if (!Mesh_IsDrawable (Mesh_Data))
            continue;

         MESH_INSTANCE_KEY Key = Mesh_DataKey (Mesh_Data);
         auto it = mapIx.find (Key);
         if (it == mapIx.end ())
         {
            MESH_CLUSTER Cluster;
            Cluster.Key = Key;
            Cluster.aDraw.push_back (&Mesh_Data);
            mapIx.emplace (Key, aCluster.size ());
            aCluster.push_back (std::move (Cluster));
         }
         else
            aCluster[it->second].aDraw.push_back (&Mesh_Data);
      }
   }

   size_t Mesh_ClusterUniqueGroups (const SCENE_STATE& S, const MESH_CLUSTER& Cluster)
   {
      size_t nUnique = 0;

      for (size_t i = 0; i < Cluster.aDraw.size (); i++)
      {
         SCENE_STATE::MESH_GROUP_KEY Key    = Mesh_GroupKey (S, *Cluster.aDraw[i]);
         bool                        bFirst = true;

         for (size_t j = 0; j < i; j++)
         {
            if (Mesh_GroupKey (S, *Cluster.aDraw[j]) == Key)
               bFirst = false;
         }

         if (bFirst)
            nUnique++;
      }

      return nUnique;
   }

   bool Mesh_SkinClusterReady (const SCENE_STATE& S, const SCENE_STATE::MESH_ENTRY& Mesh_Entry, const MESH_CLUSTER& Cluster)
   {
      bool bReady = true;

      if (!Mesh_Entry.pInstance  ||  Mesh_Entry.pSkinGroup == nullptr)
         bReady = false;

      for (const MESH_DATA* pDraw : Cluster.aDraw)
      {
         if (!Mesh_SkinSurfaceHas (Mesh_Entry, Mesh_GroupKey (S, *pDraw)))
            bReady = false;
      }

      if (Mesh_ClusterUniqueGroups (S, Cluster) != Mesh_Entry.aSurfaceKey.size ())
         bReady = false;

      uint32_t nBone = 0;
      if (!Cluster.aDraw.empty ())
      {
         nBone = Cluster.aDraw[0]->uCount_Bone;
         if (nBone > 255)
            nBone = 255;
      }
      if (Mesh_Entry.uCount_Bone != nBone)
         bReady = false;

      return bReady;
   }

   bool Mesh_IsTextured (const MESH_DATA& Mesh_Data)
   {
      return Mesh_AlbedoReady (Mesh_Data);
   }

   bool Mesh_IsEmissiveTextured (const MESH_DATA& Mesh_Data)
   {
      return Mesh_EmissiveReady (Mesh_Data);
   }

   bool Mesh_NeedsTextureUpload (const RENDERER::ANARI::SCENE_STATE& S, const MESH_DATA& Mesh_Data)
   {
      bool bNeed = false;

      if (Mesh_AlbedoReady (Mesh_Data)  &&  S.mapTexture.find (Texture_KeyAlbedo (Mesh_Data)) == S.mapTexture.end ())
         bNeed = true;
      if (Mesh_EmissiveReady (Mesh_Data)  &&  S.mapTexture.find (Texture_KeyEmissive (Mesh_Data)) == S.mapTexture.end ())
         bNeed = true;
      if (Mesh_MapReady (Mesh_Data.mapMetallicRoughness, Mesh_Data)  &&  S.mapTexture.find (Texture_KeyMap (Mesh_Data.mapMetallicRoughness, false)) == S.mapTexture.end ())
         bNeed = true;
      if (Mesh_MapReady (Mesh_Data.mapNormal, Mesh_Data)  &&  S.mapTexture.find (Texture_KeyMap (Mesh_Data.mapNormal, false)) == S.mapTexture.end ())
         bNeed = true;
      if (Mesh_MapReady (Mesh_Data.mapOcclusion, Mesh_Data)  &&  S.mapTexture.find (Texture_KeyMap (Mesh_Data.mapOcclusion, false)) == S.mapTexture.end ())
         bNeed = true;

      return bNeed;
   }

   // New GPU geometry (and unique texture uploads) per EndFrame. Instance-only
   // creates reuse an already-uploaded primitive and are capped separately so
   // a Tester01-style repeat does not count as four mesh uploads. Remaining
   // draws stay on this frame's submit list and are admitted later; a collapse
   // that drops them from the list means they are never created.
   //
   // Triangle budget: doughnut1Mb is ~100k tris per primitive. Admitting four
   // of those in one flush used to stall the compositor inside Halogen's
   // flushAndWait (camera, frame timings, and URL Cancel all freeze). The first
   // new geometry of a frame is always allowed even when it exceeds the
   // budget, so a single huge primitive still uploads; further creates wait.
   //
   // Display-time governor: the compositor reports the previous presented
   // frame's wall time (scene + submit + present, before the 60 Hz sleep).
   // While unique geometry is still pending, admit at least four meshes per
   // frame, and more while the last frame stayed inside the time budget.
   // A rigid copy of geometry already on the GPU is admitted with that same
   // budget. Skinned VRM copies stay at one instance per create frame.
   // EndFrame skips anariRenderFrame only after a skinned create, so
   // Filament can present the previous swapchain image on the next tick
   // instead of stacking Builder.skinning work until presents drop to 1 Hz.
   // Rigid uploads present on the same frame.
   static constexpr size_t   MAX_MESH_CREATES_PER_FRAME     = 4;
   static constexpr size_t   MAX_MESH_CREATES_CEILING       = 32;
   static constexpr size_t   MAX_MESH_INSTANCES_PER_FRAME   = 1;
   static constexpr size_t   MAX_MESH_INSTANCES_CEILING     = 1;
   static constexpr size_t   MAX_TEXTURE_UPLOADS_PER_FRAME  = 4;
   static constexpr size_t   MAX_TEXTURE_UPLOADS_CEILING    = 32;
   static constexpr uint32_t MAX_NEW_TRIANGLES_PER_FRAME    = 65536;
   static constexpr uint32_t MAX_NEW_TRIANGLES_CEILING      = 262144;
   static constexpr double   TARGET_DISPLAY_SECONDS         = 0.020;

   struct MESH_ADMIT_BUDGET
   {
      size_t   nMaxGeometry;
      size_t   nMaxInstance;
      size_t   nMaxTexture;
      uint32_t nMaxTriangles;
   };

   void Mesh_AdmitAdjust (double dLastDisplaySeconds, bool bLastPresented, size_t nAdmitCreatesLast, size_t nPendingUnique, size_t nPendingInstance, size_t& nAdmitGeometry, size_t& nAdmitInstance)
   {
      (void) bLastPresented;

      if (nPendingUnique > 0  ||  nPendingInstance > 0)
      {
         // Rigid uploads may climb toward the ceiling while the last frame
         // stayed inside the time budget. A slow frame halves the budget, and
         // it does not fall below the streaming floor. Skinned copies stay at
         // one instance a frame.
         if (nPendingUnique > 0)
         {
            if (nAdmitGeometry < MAX_MESH_CREATES_PER_FRAME)
               nAdmitGeometry = MAX_MESH_CREATES_PER_FRAME;

            if (dLastDisplaySeconds > TARGET_DISPLAY_SECONDS)
            {
               if (nAdmitCreatesLast > 0)
               {
                  nAdmitGeometry = nAdmitGeometry / 2;
                  if (nAdmitGeometry < MAX_MESH_CREATES_PER_FRAME)
                     nAdmitGeometry = MAX_MESH_CREATES_PER_FRAME;
               }
            }
            else if (dLastDisplaySeconds > 0.0  &&  nAdmitCreatesLast > 0)
            {
               nAdmitGeometry += 2;
               if (nAdmitGeometry > MAX_MESH_CREATES_CEILING)
                  nAdmitGeometry = MAX_MESH_CREATES_CEILING;
            }
         }

         nAdmitInstance = MAX_MESH_INSTANCES_PER_FRAME;
      }
      else if (dLastDisplaySeconds > TARGET_DISPLAY_SECONDS)
      {
         if (nAdmitCreatesLast > 0)
         {
            nAdmitGeometry = nAdmitGeometry / 2;
            if (nAdmitGeometry < 1)
               nAdmitGeometry = 1;
         }
      }
      else if (dLastDisplaySeconds > 0.0)
      {
         if (nAdmitCreatesLast > 0)
         {
            nAdmitGeometry += 2;
            if (nAdmitGeometry > MAX_MESH_CREATES_CEILING)
               nAdmitGeometry = MAX_MESH_CREATES_CEILING;
         }
      }

      if (nAdmitInstance < 1)
         nAdmitInstance = MAX_MESH_INSTANCES_PER_FRAME;
      if (nAdmitInstance > MAX_MESH_INSTANCES_CEILING)
         nAdmitInstance = MAX_MESH_INSTANCES_CEILING;
   }

   MESH_ADMIT_BUDGET Mesh_AdmitBudget (size_t nAdmitGeometry, size_t nAdmitInstance)
   {
      MESH_ADMIT_BUDGET Budget;
      uint64_t          nTriangles = 0;

      Budget.nMaxGeometry  = nAdmitGeometry;
      Budget.nMaxInstance  = nAdmitInstance;
      if (Budget.nMaxInstance < 1)
         Budget.nMaxInstance = 1;
      Budget.nMaxTexture   = nAdmitGeometry;
      if (Budget.nMaxTexture > MAX_TEXTURE_UPLOADS_CEILING)
         Budget.nMaxTexture = MAX_TEXTURE_UPLOADS_CEILING;

      nTriangles = static_cast<uint64_t> (MAX_NEW_TRIANGLES_PER_FRAME) * nAdmitGeometry / MAX_MESH_CREATES_PER_FRAME;
      if (nTriangles < 1)
         nTriangles = 1;
      if (nTriangles > MAX_NEW_TRIANGLES_CEILING)
         nTriangles = MAX_NEW_TRIANGLES_CEILING;
      Budget.nMaxTriangles = static_cast<uint32_t> (nTriangles);

      return Budget;
   }

   uint32_t Mesh_TriangleCount (const MESH_DATA& Mesh_Data)
   {
      uint32_t nTriangles = 0;

      if (Mesh_Data.puIndex  &&  Mesh_Data.uCount_Index >= 3)
         nTriangles = Mesh_Data.uCount_Index / 3;
      else if (Mesh_Data.uCount_Vertex >= 3)
         nTriangles = Mesh_Data.uCount_Vertex / 3;

      return nTriangles;
   }

   bool Mesh_CanAdmit (const SCENE_STATE& S, const MESH_DATA& Mesh_Data, size_t nCreate_Geometry, size_t nCreate_Instance, size_t nCreate_Texture, uint32_t nCreate_Triangles, const MESH_ADMIT_BUDGET& Budget, bool& bNewGeometry, bool& bNeedsTexture)
   {
      bool     bAdmit         = false;
      bool     bNewGroup      = S.mapGroup.find (Mesh_GroupKey (S, Mesh_Data)) == S.mapGroup.end ();
      uint32_t nThisTriangles = Mesh_TriangleCount (Mesh_Data);

      bNewGeometry  = S.mapGeometry.find (Mesh_GeometryKey (S, Mesh_Data)) == S.mapGeometry.end ();
      bNeedsTexture = bNewGroup  &&  Mesh_NeedsTextureUpload (S, Mesh_Data);

      if (bNeedsTexture  &&  nCreate_Texture >= Budget.nMaxTexture)
         bAdmit = false;
      else if (bNewGeometry)
      {
         if (nCreate_Geometry >= Budget.nMaxGeometry)
            bAdmit = false;
         else if (nCreate_Geometry > 0  &&  nCreate_Triangles + nThisTriangles > Budget.nMaxTriangles)
            bAdmit = false;
         else
            bAdmit = true;
      }
      else if (Mesh_Data.nSkin >= 0)
         bAdmit = nCreate_Instance < Budget.nMaxInstance;
      else
         bAdmit = nCreate_Geometry < Budget.nMaxGeometry;

      return bAdmit;
   }

   size_t Mesh_PendingUnique (const SCENE_STATE& S, const std::vector<MESH_DATA>& aMesh_Data)
   {
      std::unordered_set<SCENE_STATE::MESH_GEOMETRY_KEY, SCENE_STATE::MESH_GEOMETRY_KEY_HASH> setPending;
      size_t nPending = 0;

      for (const MESH_DATA& Mesh_Data : aMesh_Data)
      {
         if (Mesh_IsDrawable (Mesh_Data))
         {
            SCENE_STATE::MESH_GEOMETRY_KEY Key = Mesh_GeometryKey (S, Mesh_Data);

            if (S.mapGeometry.find (Key) == S.mapGeometry.end ())
               setPending.insert (Key);
         }
      }

      nPending = setPending.size ();
      return nPending;
   }

   size_t Mesh_PendingInstance (const SCENE_STATE& S, const std::vector<MESH_CLUSTER>& aCluster)
   {
      std::unordered_set<MESH_INSTANCE_KEY, MESH_INSTANCE_KEY_HASH> setHave;
      size_t nPending = 0;

      setHave.reserve (S.aMesh_Entry.size ());
      for (const RENDERER::ANARI::SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
         setHave.insert (Mesh_EntryKey (Mesh_Entry));

      for (const MESH_CLUSTER& Cluster : aCluster)
      {
         if (setHave.find (Cluster.Key) == setHave.end ())
            nPending++;
      }

      return nPending;
   }

   void Mesh_LogGpuUpload (SNEEZE::ENGINE* pEngine, const MESH_DATA& Mesh_Data, uint32_t nTriangles, size_t nCreate_Geometry, const MESH_ADMIT_BUDGET& Budget, const SCENE_STATE& S, const std::vector<MESH_DATA>& aMesh_Data, double dLoadElapsed)
   {
      // The per-upload GPU log stays OFF: one frame can admit many meshes when a
      // detailed area streams in, and logging each one floods the console and
      // hurts frame time. Uncomment the block below (and drop the (void) casts)
      // to diagnose upload/admission behaviour.
      (void) pEngine; (void) Mesh_Data; (void) nTriangles; (void) nCreate_Geometry;
      (void) Budget; (void) S; (void) aMesh_Data; (void) dLoadElapsed;

      // if (pEngine)
      // {
      //    char szTime[32];
      //    std::snprintf (szTime, sizeof (szTime), "%.3f", dLoadElapsed);
      //    pEngine->Log (IENGINE::kLOGLEVEL_Info, "ANARI",
      //       std::string ("mesh GPU upload t=") + szTime + "s"
      //       + " vertices=" + std::to_string (Mesh_Data.uCount_Vertex)
      //       + " triangles=" + std::to_string (nTriangles)
      //       + " frame=" + std::to_string (nCreate_Geometry) + "/" + std::to_string (Budget.nMaxGeometry)
      //       + " loaded=" + std::to_string (S.mapGeometry.size ())
      //       + " pending=" + std::to_string (Mesh_PendingUnique (S, aMesh_Data)));
      // }
   }

   void Mesh_AccountCreate (SNEEZE::ENGINE* pEngine, const MESH_DATA& Mesh_Data, bool bNewGeometry, bool bNeedsTexture, size_t& nCreate_Geometry, size_t& nCreate_Instance, size_t& nCreate_Texture, uint32_t& nCreate_Triangles, const MESH_ADMIT_BUDGET& Budget, const SCENE_STATE& S, const std::vector<MESH_DATA>& aMesh_Data, double dLoadElapsed)
   {
      if (bNewGeometry)
      {
         uint32_t nTriangles = Mesh_TriangleCount (Mesh_Data);

         nCreate_Geometry++;
         nCreate_Triangles += nTriangles;

         Mesh_LogGpuUpload (pEngine, Mesh_Data, nTriangles, nCreate_Geometry, Budget, S, aMesh_Data, dLoadElapsed);
      }
      else if (Mesh_Data.nSkin >= 0)
         nCreate_Instance++;
      else
         nCreate_Geometry++;

      if (bNeedsTexture)
         nCreate_Texture++;
   }

   bool SceneNeedsInstanceSync (const RENDERER::ANARI::SCENE_STATE& S, const std::vector<BOX_DATA>& aBox_Data, const std::vector<PANEL_DATA>& aPanel_Data, const std::vector<MESH_DATA>& aMesh_Data, bool bBoundingBoxOverlay)
   {
      bool bSync = false;

      // The live box count is bound as a prefix of the pool, so any change to
      // it -- growth, a view-cull dip, or the overlay being toggled -- needs a
      // rebind. That is a handle-array swap, not object churn.
      size_t nWantBoxBind = bBoundingBoxOverlay ? aBox_Data.size () : 0;
      if (nWantBoxBind != S.nBox_Bound)
         bSync = true;

      if (!bSync  &&  aPanel_Data.size () != S.aPanel_Entry.size ())
         bSync = true;

      if (!bSync)
      {
         std::vector<MESH_CLUSTER> aCluster;
         Mesh_Cluster (aMesh_Data, aCluster);

         if (aCluster.size () != S.aMesh_Entry.size ())
            bSync = true;

         if (!bSync)
         {
            std::unordered_map<MESH_INSTANCE_KEY, size_t, MESH_INSTANCE_KEY_HASH> mapEntry;
            mapEntry.reserve (S.aMesh_Entry.size ());
            for (size_t i = 0; i < S.aMesh_Entry.size (); i++)
               mapEntry.emplace (Mesh_EntryKey (S.aMesh_Entry[i]), i);

            if (mapEntry.size () != S.aMesh_Entry.size ())
               bSync = true;

            for (size_t nC = 0; !bSync  &&  nC < aCluster.size (); nC++)
            {
               const MESH_CLUSTER& Cluster = aCluster[nC];
               auto it = mapEntry.find (Cluster.Key);
               if (it == mapEntry.end ())
                  bSync = true;
               else if (Cluster.Key.nSkin >= 0)
               {
                  if (!Mesh_SkinClusterReady (S, S.aMesh_Entry[it->second], Cluster))
                     bSync = true;
               }
               else
               {
                  const MESH_DATA& Mesh_Data = *Cluster.aDraw[0];
                  const SCENE_STATE::MESH_ENTRY& Mesh_Entry = S.aMesh_Entry[it->second];
                  if (!(Mesh_Entry.GroupKey == Mesh_GroupKey (S, Mesh_Data))
                   ||  Mesh_Entry.uCount_Bone != (Mesh_Data.uCount_Bone > 255 ? 255 : Mesh_Data.uCount_Bone))
                     bSync = true;
               }
            }
         }
      }

      // Identity is compared by position, so a reordered traversal also forces a
      // sync -- UpdateScene pairs entries to panels by index. A size or filter
      // change needs the entry rebuilt (see SyncPanels); a new pixel buffer at
      // the same size does not, because UpdateScene re-uploads into the
      // existing entry.
      if (!bSync)
      {
         for (size_t i = 0; i < aPanel_Data.size (); i++)
         {
            if (aPanel_Data[i].qwObjectIx != S.aPanel_Entry[i].qwObjectIx
             ||  aPanel_Data[i].dim.nW    != S.aPanel_Entry[i].nWidth
             ||  aPanel_Data[i].dim.nH    != S.aPanel_Entry[i].nHeight
             ||  aPanel_Data[i].bFilter   != S.aPanel_Entry[i].bFilter)
            {
               bSync = true;
               break;
            }
         }
      }

      return bSync;
   }

   bool Mesh_SkinListHasKey (const SCENE_STATE& S, const std::vector<const MESH_DATA*>& aDraw, const SCENE_STATE::MESH_GROUP_KEY& Key)
   {
      bool bHas = false;

      for (const MESH_DATA* pDraw : aDraw)
      {
         if (Mesh_GroupKey (S, *pDraw) == Key)
            bHas = true;
      }

      return bHas;
   }

   void Mesh_SkinCollectAdds (SCENE_STATE& S, const MESH_CLUSTER& Cluster, const SCENE_STATE::MESH_ENTRY* pExisting, size_t& nCreate_Geometry, size_t nCreate_Instance, size_t& nCreate_Texture, uint32_t& nCreate_Triangles, const MESH_ADMIT_BUDGET& Budget, SNEEZE::ENGINE* pEngine, const std::vector<MESH_DATA>& aMesh_Data, double dLoadElapsed, std::vector<const MESH_DATA*>& aAdd)
   {
      aAdd.clear ();

      for (const MESH_DATA* pDraw : Cluster.aDraw)
      {
         SCENE_STATE::MESH_GROUP_KEY Key   = Mesh_GroupKey (S, *pDraw);
         bool                        bHave = false;

         if (pExisting)
            bHave = Mesh_SkinSurfaceHas (*pExisting, Key);
         if (!bHave  &&  !Mesh_SkinListHasKey (S, aAdd, Key)  &&  S.mapGroup.find (Key) != S.mapGroup.end ())
            aAdd.push_back (pDraw);
      }

      for (const MESH_DATA* pDraw : Cluster.aDraw)
      {
         SCENE_STATE::MESH_GROUP_KEY Key           = Mesh_GroupKey (S, *pDraw);
         bool                        bHave         = false;
         bool                        bNewGeometry  = false;
         bool                        bNeedsTexture = false;

         if (pExisting)
            bHave = Mesh_SkinSurfaceHas (*pExisting, Key);
         if (!bHave  &&  !Mesh_SkinListHasKey (S, aAdd, Key)  &&  Mesh_CanAdmit (S, *pDraw, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, bNewGeometry, bNeedsTexture))
         {
            aAdd.push_back (pDraw);
            if (bNewGeometry  ||  bNeedsTexture)
               Mesh_AccountCreate (pEngine, *pDraw, bNewGeometry, bNeedsTexture, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, S, aMesh_Data, dLoadElapsed);
         }
      }
   }

   bool SyncMeshes (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, const std::vector<MESH_DATA>& aMesh_Data, SNEEZE::ENGINE* pEngine, double dLoadElapsed, double dLastDisplaySeconds, bool bLastPresented, size_t& nAdmitGeometry, size_t& nAdmitInstance, size_t& nAdmitCreatesLast, size_t& nPendingUnique, size_t& nPendingInstance, bool& bSkinCreate)
   {
      bool              bDirty            = false;
      size_t            nCreate_Geometry  = 0;
      size_t            nCreate_Instance  = 0;
      size_t            nCreate_Texture   = 0;
      uint32_t          nCreate_Triangles = 0;
      MESH_ADMIT_BUDGET Budget;
      std::vector<MESH_CLUSTER> aCluster;

      bSkinCreate = false;

      Mesh_Cluster (aMesh_Data, aCluster);
      // Ground first, so a heavy fabric upload cannot keep the tiles that
      // replace a coarser one waiting while the ground under it opens.
      std::stable_partition (aCluster.begin (), aCluster.end (), [] (const MESH_CLUSTER& Cluster) { return Cluster.aDraw[0]->bTile; });
      nPendingUnique   = Mesh_PendingUnique (S, aMesh_Data);
      nPendingInstance = Mesh_PendingInstance (S, aCluster);
      Mesh_AdmitAdjust (dLastDisplaySeconds, bLastPresented, nAdmitCreatesLast, nPendingUnique, nPendingInstance, nAdmitGeometry, nAdmitInstance);
      Budget = Mesh_AdmitBudget (nAdmitGeometry, nAdmitInstance);

      std::vector<char> aUsed (S.aMesh_Entry.size (), 0);
      std::vector<RENDERER::ANARI::SCENE_STATE::MESH_ENTRY> aNext;
      std::unordered_map<MESH_INSTANCE_KEY, size_t, MESH_INSTANCE_KEY_HASH> mapEntry;

      mapEntry.reserve (S.aMesh_Entry.size ());
      for (size_t i = 0; i < S.aMesh_Entry.size (); i++)
         mapEntry.emplace (Mesh_EntryKey (S.aMesh_Entry[i]), i);

      for (const MESH_CLUSTER& Cluster : aCluster)
      {
         int nFound = -1;
         auto itEntry = mapEntry.find (Cluster.Key);
         if (itEntry != mapEntry.end ()  &&  !aUsed[itEntry->second])
            nFound = static_cast<int> (itEntry->second);

         if (Cluster.Key.nSkin >= 0)
         {
            std::vector<const MESH_DATA*>      aAdd;
            const SCENE_STATE::MESH_ENTRY*     pExisting = nullptr;

            if (nFound >= 0)
               pExisting = &S.aMesh_Entry[static_cast<size_t> (nFound)];

            Mesh_SkinCollectAdds (S, Cluster, pExisting, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, pEngine, aMesh_Data, dLoadElapsed, aAdd);

            if (nFound >= 0)
            {
               aUsed[static_cast<size_t> (nFound)] = 1;
               RENDERER::ANARI::SCENE_STATE::MESH_ENTRY Mesh_Entry = S.aMesh_Entry[static_cast<size_t> (nFound)];

               if (!aAdd.empty ())
               {
                  MeshEntry_AddSkinSurfaces (pDevice, S, Mesh_Entry, aAdd);
                  bSkinCreate = true;
                  bDirty = true;
               }

               aNext.push_back (Mesh_Entry);
            }
            else if (!aAdd.empty ())
            {
               bool   bNeedInstanceSlot = true;
               bool   bUploading        = false;
               size_t nUnique           = Mesh_ClusterUniqueGroups (S, Cluster);

               for (const MESH_DATA* pDraw : aAdd)
               {
                  if (S.mapGeometry.find (Mesh_GeometryKey (S, *pDraw)) == S.mapGeometry.end ())
                  {
                     bNeedInstanceSlot = false;
                     bUploading        = true;
                  }
               }

               if ((bUploading  ||  aAdd.size () == nUnique)  &&  (!bNeedInstanceSlot  ||  nCreate_Instance < Budget.nMaxInstance))
               {
                  RENDERER::ANARI::SCENE_STATE::MESH_ENTRY Mesh_Entry;

                  MeshEntry_CreateSkin (pDevice, S, Mesh_Entry, aAdd);
                  if (Mesh_Entry.pInstance)
                  {
                     if (bNeedInstanceSlot)
                        nCreate_Instance++;
                     aNext.push_back (Mesh_Entry);
                     bSkinCreate = true;
                     bDirty = true;
                  }
               }
            }
         }
         else
         {
            const MESH_DATA& Mesh_Data = *Cluster.aDraw[0];

            if (nFound >= 0)
            {
               aUsed[static_cast<size_t> (nFound)] = 1;
               RENDERER::ANARI::SCENE_STATE::MESH_ENTRY Mesh_Entry = S.aMesh_Entry[static_cast<size_t> (nFound)];

               if (!(Mesh_Entry.GroupKey == Mesh_GroupKey (S, Mesh_Data)))
               {
                  bool bNewGeometry  = false;
                  bool bNeedsTexture = false;

                  if (Mesh_CanAdmit (S, Mesh_Data, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, bNewGeometry, bNeedsTexture))
                  {
                     MeshEntry_Retire (S, Mesh_Entry);
                     MeshEntry_Create (pDevice, S, Mesh_Entry, Mesh_Data);
                     Mesh_AccountCreate (pEngine, Mesh_Data, bNewGeometry, bNeedsTexture, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, S, aMesh_Data, dLoadElapsed);
                     bDirty = true;
                  }
               }

               aNext.push_back (Mesh_Entry);
            }
            else
            {
               bool bNewGeometry  = false;
               bool bNeedsTexture = false;

               if (Mesh_CanAdmit (S, Mesh_Data, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, bNewGeometry, bNeedsTexture))
               {
                  RENDERER::ANARI::SCENE_STATE::MESH_ENTRY Mesh_Entry;
                  MeshEntry_Create (pDevice, S, Mesh_Entry, Mesh_Data);
                  Mesh_AccountCreate (pEngine, Mesh_Data, bNewGeometry, bNeedsTexture, nCreate_Geometry, nCreate_Instance, nCreate_Texture, nCreate_Triangles, Budget, S, aMesh_Data, dLoadElapsed);
                  aNext.push_back (Mesh_Entry);
                  bDirty = true;
               }
            }
         }
      }

      for (size_t i = 0; i < S.aMesh_Entry.size (); i++)
      {
         if (!aUsed[i])
         {
            MeshEntry_Retire (S, S.aMesh_Entry[i]);
            bDirty = true;
         }
      }

      if (bDirty  ||  aNext.size () != S.aMesh_Entry.size ())
         S.aMesh_Entry = std::move (aNext);
      else
      {
         for (size_t i = 0; i < aNext.size (); i++)
         {
            MESH_INSTANCE_KEY KeyOld = Mesh_EntryKey (S.aMesh_Entry[i]);
            MESH_INSTANCE_KEY KeyNew = Mesh_EntryKey (aNext[i]);
            if (!(KeyOld == KeyNew))
            {
               S.aMesh_Entry = std::move (aNext);
               break;
            }
         }
      }

      nAdmitCreatesLast = nCreate_Geometry + nCreate_Instance + nCreate_Texture;
      nPendingUnique    = Mesh_PendingUnique (S, aMesh_Data);
      nPendingInstance  = Mesh_PendingInstance (S, aCluster);

      if (pEngine  &&  nCreate_Instance > 0)
      {
         char szTime[32];

         std::snprintf (szTime, sizeof (szTime), "%.3f", dLoadElapsed);
         pEngine->Log (IENGINE::kLOGLEVEL_Info, "ANARI",
            std::string ("mesh instance create t=") + szTime + "s"
            + " admitted=" + std::to_string (nCreate_Instance) + "/" + std::to_string (Budget.nMaxInstance)
            + " loaded=" + std::to_string (S.aMesh_Entry.size ())
            + " pending=" + std::to_string (nPendingInstance));
      }

      return bDirty;
   }

   bool SyncBoxes (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, const UV_SPHERE& UnitBox, bool bUnitBoxReady, const std::vector<BOX_DATA>& aBox_Data)
   {
      bool bDirty = false;
      (void) bUnitBoxReady;

      // Grow-only. Developer bounding boxes are view-culled, so the submitted
      // count chatters as the camera moves. Releasing the extras on every dip
      // churns geometry/material/instance objects, so spare slots are kept and
      // only the live prefix [0, aBox_Data.size()) is bound into the world. That
      // is what hides the spares -- omission from the instance list, never a
      // zero-scale transform (Filament treats that as singular and culls the
      // instance for good) and never opacity 0.
      if (!aBox_Data.empty ())
         BoxShared_Ensure (pDevice, S, UnitBox);

      if (S.pBoxPositionArray)
      {
         while (S.aBox_Entry.size () < aBox_Data.size ())
         {
            RENDERER::ANARI::SCENE_STATE::BOX_ENTRY Box_Entry;
            BoxEntry_Create (pDevice, S, Box_Entry, aBox_Data[S.aBox_Entry.size ()]);
            S.aBox_Entry.push_back (Box_Entry);
            bDirty = true;
         }
      }

      return bDirty;
   }

   bool SyncPanels (ANARIDevice pDevice, RENDERER::ANARI::SCENE_STATE& S, const std::vector<PANEL_DATA>& aPanel_Data)
   {
      bool bDirty = false;
      std::vector<char> aUsed (S.aPanel_Entry.size (), 0);
      std::vector<RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY> aNext;

      if (!aPanel_Data.empty ())
         PanelShared_Ensure (pDevice, S);

      for (const PANEL_DATA& Panel_Data : aPanel_Data)
      {
         int nFound = -1;
         for (size_t i = 0; i < S.aPanel_Entry.size (); i++)
         {
            if (!aUsed[i]  &&  S.aPanel_Entry[i].qwObjectIx == Panel_Data.qwObjectIx)
            {
               nFound = static_cast<int> (i);
               break;
            }
         }

         // A panel that changed raster size or filter keeps its identity but
         // cannot keep its entry: the refresh path ping-pongs two image2Ds and
         // needs both at one size, and the filter is fixed when the sampler is
         // built. Retiring it here and falling through to the create below is
         // what rebuilds the image, sampler and material.
         if (nFound >= 0  &&  (S.aPanel_Entry[static_cast<size_t> (nFound)].nWidth != Panel_Data.dim.nW  ||  S.aPanel_Entry[static_cast<size_t> (nFound)].nHeight != Panel_Data.dim.nH  ||  S.aPanel_Entry[static_cast<size_t> (nFound)].bFilter != Panel_Data.bFilter))
         {
            aUsed[static_cast<size_t> (nFound)] = 1;
            PanelEntry_Retire (S, S.aPanel_Entry[static_cast<size_t> (nFound)]);
            nFound = -1;
         }

         if (nFound >= 0)
         {
            aUsed[static_cast<size_t> (nFound)] = 1;
            aNext.push_back (S.aPanel_Entry[static_cast<size_t> (nFound)]);
         }
         else
         {
            RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY Panel_Entry;
            PanelEntry_Create (pDevice, S, Panel_Entry, Panel_Data);
            aNext.push_back (Panel_Entry);
            bDirty = true;
         }
      }

      for (size_t i = 0; i < S.aPanel_Entry.size (); i++)
      {
         if (!aUsed[i])
         {
            PanelEntry_Retire (S, S.aPanel_Entry[i]);
            bDirty = true;
         }
      }

      S.aPanel_Entry = std::move (aNext);
      return bDirty;
   }

   bool Rgb_Same (const RGB& rgbA, const RGB& rgbB)
   {
      return rgbA.fR == rgbB.fR  &&  rgbA.fG == rgbB.fG  &&  rgbA.fB == rgbB.fB;
   }

   bool Sphere_IsTextured (const SPHERE_DATA& Sphere_Data)
   {
      return Sphere_Data.pbTexturePixels  &&  Sphere_Data.dimTexture.nW > 0  &&  Sphere_Data.dimTexture.nH > 0;
   }

   // A sphere's shape: its semi-axes over its X semi-axis.
   ECLIPS3::FDIAGONAL3 Sphere_Shape (const SPHERE_DATA& Sphere_Data)
   {
      const ECLIPS3::FDIAGONAL3 fd3R = Sphere_Data.fd3Radius;

      return { 1.0f, fd3R.fY / fd3R.fX, fd3R.fZ / fd3R.fX };
   }

   // A star held at its minimum size is rescaled every frame, which moves its
   // shape by float rounding, so shapes closer than this are the same.
   static constexpr float SPHERE_SHAPE_TOLERANCE = 1.0e-5f;

   bool Shape_Same (const ECLIPS3::FDIAGONAL3& fd3A, const ECLIPS3::FDIAGONAL3& fd3B)
   {
      return std::fabs (fd3A.fY - fd3B.fY) <= SPHERE_SHAPE_TOLERANCE  &&  std::fabs (fd3A.fZ - fd3B.fZ) <= SPHERE_SHAPE_TOLERANCE;
   }

   SPHERE_COLOR_CACHE::key_type Sphere_ColorKey (const uint8_t* pbTexturePixels, const ECLIPS3::FDIAGONAL3& fd3Shape)
   {
      return { pbTexturePixels, { fd3Shape.fY, fd3Shape.fZ } };
   }

   // Scale (semi-axes) then rotate (body frame): each basis column of the
   // orientation is scaled by its semi-axis, so the textured unit sphere
   // becomes the body's ellipsoid, oriented to the body instead of to
   // render-space axes.
   ECLIPS3::FMATRIX44 Sphere_Transform (const SPHERE_DATA& Sphere_Data)
   {
      const ECLIPS3::FDIAGONAL3 fd3R       = Sphere_Data.fd3Radius;
      const ECLIPS3::FMATRIX33  fm33Orient = Sphere_Data.mOrient.Cartesian ();
      const ECLIPS3::FPOINT3    fp3Center  = Sphere_Data.dp3Position.Float ();
      ECLIPS3::FMATRIX44        mTransform = ECLIPS3::FMATRIX33::Basis (fm33Orient.Column (0) * fd3R.fX, fm33Orient.Column (1) * fd3R.fY, fm33Orient.Column (2) * fd3R.fZ).Homogeneous ();

      mTransform.Column (3, { fp3Center.fX, fp3Center.fY, fp3Center.fZ, 1.0f });

      return mTransform;
   }

   // Both the textured sphere's transform and the non-textured sphere's baked
   // geometry are a pure function of centre + radii + orientation, so an
   // entry whose last commit matches all three needs no update -- this is what
   // stops the per-frame commitSphere / buffer teardown in Halogen.
   // Orientation matters because a textured body rides its spin; a
   // non-textured sphere keeps identity here, so that test is a no-op.
   bool SphereEntry_IsCurrent (const SCENE_STATE::SPHERE_ENTRY& Sphere_Entry, const SPHERE_DATA& Sphere_Data)
   {
      const ECLIPS3::FPOINT3    fp3Center  = Sphere_Data.dp3Position.Float ();
      const ECLIPS3::FDIAGONAL3 fd3Radius  = Sphere_Data.fd3Radius;
      const ECLIPS3::FMATRIX33  fm33Orient = Sphere_Data.mOrient.Cartesian ();
      bool                      bCurrent   = fp3Center.fX == Sphere_Entry.fp3Comm.fX  &&  fp3Center.fY == Sphere_Entry.fp3Comm.fY  &&  fp3Center.fZ == Sphere_Entry.fp3Comm.fZ  &&  fd3Radius.fX == Sphere_Entry.fd3CommR.fX  &&  fd3Radius.fY == Sphere_Entry.fd3CommR.fY  &&  fd3Radius.fZ == Sphere_Entry.fd3CommR.fZ;

      for (int i = 0; i < 9; i++)
         bCurrent = bCurrent  &&  fm33Orient.afElement[i] == Sphere_Entry.fm33CommOrient.afElement[i];

      return bCurrent;
   }

   void SphereEntry_Commit (SCENE_STATE::SPHERE_ENTRY& Sphere_Entry, const SPHERE_DATA& Sphere_Data)
   {
      Sphere_Entry.fp3Comm        = Sphere_Data.dp3Position.Float ();
      Sphere_Entry.fd3CommR       = Sphere_Data.fd3Radius;
      Sphere_Entry.fm33CommOrient = Sphere_Data.mOrient.Cartesian ();
   }

   void SphereEntry_Retire (SCENE_STATE& S, SCENE_STATE::SPHERE_ENTRY& Sphere_Entry)
   {
      Retire (S, Sphere_Entry.pInstance);
      Retire (S, Sphere_Entry.pGroup);
      Retire (S, Sphere_Entry.pSurface);
      Retire (S, Sphere_Entry.pMaterial);
      Retire (S, Sphere_Entry.pColorArray);
      Retire (S, Sphere_Entry.pGeometry);
      Sphere_Entry = SCENE_STATE::SPHERE_ENTRY ();
   }

   // A texture's pixels and an authored colour are sRGB-encoded; the shaders
   // light and blend linear values, as a model's sampler (colorSpace "sRGB")
   // already receives them.
   float Srgb_Decode (float fSrgb)
   {
      return (fSrgb <= 0.04045f) ? fSrgb / 12.92f : std::pow ((fSrgb + 0.055f) / 1.055f, 2.4f);
   }

   // A textured sphere is the shared unit UV sphere carrying the texture as
   // vertex colours (decoded to linear), placed by its own instance. An
   // untextured sphere is an ANARI "sphere" geometry on a direct world surface,
   // which has one radius: the largest semi-axis.
   void SphereEntry_Create (ANARIDevice pDevice, SCENE_STATE& S, SCENE_STATE::SPHERE_ENTRY& Sphere_Entry, const SPHERE_DATA& Sphere_Data, const UV_SPHERE& UnitSphere, SPHERE_COLOR_CACHE& mapColorCache)
   {
      Sphere_Entry.bEmissive = Sphere_Data.bEmissive;
      Sphere_Entry.rgbColor  = Sphere_Data.rgbColor;

      if (Sphere_IsTextured (Sphere_Data))
      {
         const uint64_t nVertexCount = UnitSphere.aPositions.size () / 3;

         Sphere_Entry.bTextured   = true;
         Sphere_Entry.pTextureKey = Sphere_Data.pbTexturePixels;
         Sphere_Entry.fd3Shape    = Sphere_Shape (Sphere_Data);

         const ECLIPS3::FDIAGONAL3& fd3Shape = Sphere_Entry.fd3Shape;

         auto itColor = mapColorCache.find (Sphere_ColorKey (Sphere_Data.pbTexturePixels, fd3Shape));
         if (itColor == mapColorCache.end ())
         {
            // An emissive body renders "unlit" (full brightness, no shading), so its
            // texture shows as authored. A lit body is "matte" (shaded) and is
            // brightened by the scene lights.
            float afDecode[256];
            for (int n = 0; n < 256; n++)
               afDecode[n] = Srgb_Decode (static_cast<float> (n) / 255.0f);

            // The texture is equirectangular in geodetic latitude and
            // longitude. A vertex lands on the ellipsoid at its unit-sphere
            // point scaled by the semi-axes, so it takes the colour at the
            // latitude and longitude of the surface normal there, (x / a,
            // y / b, z / c). The longitude moves by the normal's turn from the
            // unit-sphere point, so the seam's two copies keep their own ends
            // of the texture.
            std::vector<float> aColor;
            aColor.reserve (nVertexCount * 4);
            for (uint64_t i = 0; i < nVertexCount; i++)
            {
               double dX     = UnitSphere.aPositions[i * 3];
               double dY     = UnitSphere.aPositions[i * 3 + 1];
               double dZ     = UnitSphere.aPositions[i * 3 + 2];
               double dNX    = dX / fd3Shape.fX;
               double dNY    = dY / fd3Shape.fY;
               double dNZ    = dZ / fd3Shape.fZ;
               double dTurn  = std::remainder (std::atan2 (dNY, dNX) - std::atan2 (dY, dX), ECLIPS3::TWO_PI);
               float  fU     = UnitSphere.aTexCoords[i * 2] + static_cast<float> (dTurn / ECLIPS3::TWO_PI);
               float  fV     = static_cast<float> (0.5 - std::atan2 (dNZ, std::sqrt (dNX * dNX + dNY * dNY)) / ECLIPS3::PI);
               int nPixelX = static_cast<int> (fU * (Sphere_Data.dimTexture.nW - 1) + 0.5f);
               int nPixelY = static_cast<int> (fV * (Sphere_Data.dimTexture.nH - 1) + 0.5f);
               if (nPixelX < 0) nPixelX = 0;
               if (nPixelX >= Sphere_Data.dimTexture.nW)  nPixelX = Sphere_Data.dimTexture.nW - 1;
               if (nPixelY < 0) nPixelY = 0;
               if (nPixelY >= Sphere_Data.dimTexture.nH) nPixelY = Sphere_Data.dimTexture.nH - 1;
               int nOffset = (nPixelY * Sphere_Data.dimTexture.nW + nPixelX) * 4;
               aColor.push_back (afDecode[Sphere_Data.pbTexturePixels[nOffset]]);
               aColor.push_back (afDecode[Sphere_Data.pbTexturePixels[nOffset + 1]]);
               aColor.push_back (afDecode[Sphere_Data.pbTexturePixels[nOffset + 2]]);
               aColor.push_back (static_cast<float> (Sphere_Data.pbTexturePixels[nOffset + 3]) / 255.0f);
            }
            itColor = mapColorCache.emplace (Sphere_ColorKey (Sphere_Data.pbTexturePixels, fd3Shape), std::move (aColor)).first;
         }

         const std::vector<float>& aColor = itColor->second;
         Sphere_Entry.pColorArray = NewArray1D_Copy (pDevice, aColor.data (), ANARI_FLOAT32_VEC4, nVertexCount);

         Sphere_Entry.pGeometry = anariNewGeometry (pDevice, "triangle");
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "vertex.position", ANARI_ARRAY1D, &S.pSharedPositionArray);
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "vertex.normal",   ANARI_ARRAY1D, &S.pSharedNormalArray);
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "vertex.color",    ANARI_ARRAY1D, &Sphere_Entry.pColorArray);
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "primitive.index",  ANARI_ARRAY1D, &S.pSharedIndexArray);
         anariCommitParameters (pDevice, Sphere_Entry.pGeometry);

         // An emissive body (a star) is self-luminous: its surface must show at
         // full brightness with no dependence on scene lighting. "unlit" displays
         // the vertex-colour texture as-is (no shading), so the star's texture
         // renders exactly as authored even when nothing lights it; a lit body
         // stays "matte" (diffuse, shaded by the scene lights). The COLOR vertex
         // attribute -- the streamed surface texture -- is carried the same way by
         // both shaders, so the sun keeps its texture either way.
         const char* pszSphereMat = Sphere_Data.bEmissive ? "unlit" : "matte";
         Sphere_Entry.pMaterial = anariNewMaterial (pDevice, pszSphereMat);
         float afMaterialColor[3] = { 1.0f, 1.0f, 1.0f };
         anariSetParameter (pDevice, Sphere_Entry.pMaterial, "color", ANARI_FLOAT32_VEC3, afMaterialColor);
         anariCommitParameters (pDevice, Sphere_Entry.pMaterial);

         Sphere_Entry.pSurface = anariNewSurface (pDevice);
         anariSetParameter (pDevice, Sphere_Entry.pSurface, "geometry", ANARI_GEOMETRY, &Sphere_Entry.pGeometry);
         anariSetParameter (pDevice, Sphere_Entry.pSurface, "material", ANARI_MATERIAL, &Sphere_Entry.pMaterial);
         anariCommitParameters (pDevice, Sphere_Entry.pSurface);

         ANARIArray1D pSurfaceArray = anariNewArray1D (pDevice, &Sphere_Entry.pSurface, nullptr, nullptr, ANARI_SURFACE, 1);
         Sphere_Entry.pGroup = anariNewGroup (pDevice);
         anariSetParameter (pDevice, Sphere_Entry.pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
         anariCommitParameters (pDevice, Sphere_Entry.pGroup);
         anariRelease (pDevice, pSurfaceArray);

         const ECLIPS3::FMATRIX44 mTransform = Sphere_Transform (Sphere_Data);

         Sphere_Entry.pInstance = anariNewInstance (pDevice, "transform");
         anariSetParameter (pDevice, Sphere_Entry.pInstance, "group", ANARI_GROUP, &Sphere_Entry.pGroup);
         anariSetParameter (pDevice, Sphere_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, mTransform.afElement);
         anariCommitParameters (pDevice, Sphere_Entry.pInstance);
      }
      else
      {
         Sphere_Entry.bTextured   = false;
         Sphere_Entry.pTextureKey = nullptr;

         Sphere_Entry.pGeometry = anariNewGeometry (pDevice, "sphere");
         float afPosition[3] = { static_cast<float> (Sphere_Data.dp3Position.dX), static_cast<float> (Sphere_Data.dp3Position.dY), static_cast<float> (Sphere_Data.dp3Position.dZ) };
         float fRadius       = Sphere_Data.fd3Radius.Maximum ();
         ANARIArray1D pPositionArray = anariNewArray1D (pDevice, &afPosition, nullptr, nullptr, ANARI_FLOAT32_VEC3, 1);
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "vertex.position", ANARI_ARRAY1D, &pPositionArray);
         anariSetParameter (pDevice, Sphere_Entry.pGeometry, "radius", ANARI_FLOAT32, &fRadius);
         anariCommitParameters (pDevice, Sphere_Entry.pGeometry);
         anariRelease (pDevice, pPositionArray);

         // A star glows on its own -- its appearance must NOT depend on being
         // lit. "matte" is diffuse (needs a light source), so an untextured star
         // rendered matte goes black the instant nothing illuminates it. "unlit"
         // shows its colour at full brightness with no shading -- exactly a
         // self-luminous star -- and is the same shader the textured star uses.
         Sphere_Entry.pMaterial = anariNewMaterial (pDevice, Sphere_Data.bEmissive ? "unlit" : "matte");
         float afColor[3] = { Srgb_Decode (Sphere_Data.rgbColor.fR), Srgb_Decode (Sphere_Data.rgbColor.fG), Srgb_Decode (Sphere_Data.rgbColor.fB) };
         anariSetParameter (pDevice, Sphere_Entry.pMaterial, "color", ANARI_FLOAT32_VEC3, afColor);
         anariCommitParameters (pDevice, Sphere_Entry.pMaterial);

         Sphere_Entry.pSurface = anariNewSurface (pDevice);
         anariSetParameter (pDevice, Sphere_Entry.pSurface, "geometry", ANARI_GEOMETRY, &Sphere_Entry.pGeometry);
         anariSetParameter (pDevice, Sphere_Entry.pSurface, "material", ANARI_MATERIAL, &Sphere_Entry.pMaterial);
         anariCommitParameters (pDevice, Sphere_Entry.pSurface);
      }

      SphereEntry_Commit (Sphere_Entry, Sphere_Data);
   }

   void SphereEntry_Update (ANARIDevice pDevice, SCENE_STATE::SPHERE_ENTRY& Sphere_Entry, const SPHERE_DATA& Sphere_Data)
   {
      if (!SphereEntry_IsCurrent (Sphere_Entry, Sphere_Data))
      {
         SphereEntry_Commit (Sphere_Entry, Sphere_Data);

         if (Sphere_Entry.bTextured)
         {
            const ECLIPS3::FMATRIX44 mTransform = Sphere_Transform (Sphere_Data);
            anariSetParameter (pDevice, Sphere_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, mTransform.afElement);
            anariCommitParameters (pDevice, Sphere_Entry.pInstance);
         }
         else
         {
            float afPosition[3] = { static_cast<float> (Sphere_Data.dp3Position.dX), static_cast<float> (Sphere_Data.dp3Position.dY), static_cast<float> (Sphere_Data.dp3Position.dZ) };
            float fRadius       = Sphere_Data.fd3Radius.Maximum ();
            ANARIArray1D pPositionArray = anariNewArray1D (pDevice, &afPosition, nullptr, nullptr, ANARI_FLOAT32_VEC3, 1);
            anariSetParameter (pDevice, Sphere_Entry.pGeometry, "vertex.position", ANARI_ARRAY1D, &pPositionArray);
            anariSetParameter (pDevice, Sphere_Entry.pGeometry, "radius", ANARI_FLOAT32, &fRadius);
            anariCommitParameters (pDevice, Sphere_Entry.pGeometry);
            anariRelease (pDevice, pPositionArray);
         }
      }
   }

   // Spheres are matched to entries by qwKey: a new key creates one entry, a
   // vanished key retires one, and a kept key is updated in place. A change of
   // texture, emissive or colour recreates just that entry. bInstanceDirty /
   // bSurfaceDirty report a change to the textured (instance) or untextured
   // (direct surface) membership, which the caller rebinds.
   void SyncSpheres (ANARIDevice pDevice, SCENE_STATE& S, const std::vector<SPHERE_DATA>& aSphere_Data, const UV_SPHERE& UnitSphere, SPHERE_COLOR_CACHE& mapColorCache, bool& bInstanceDirty, bool& bSurfaceDirty)
   {
      for (const SPHERE_DATA& Sphere_Data : aSphere_Data)
      {
         bool bTextured = Sphere_IsTextured (Sphere_Data);
         auto it        = S.mapSphere_Entry.find (Sphere_Data.qwKey);

         if (it != S.mapSphere_Entry.end ()  &&  it->second.nSync != S.nSync)
         {
            const SCENE_STATE::SPHERE_ENTRY& Sphere_Entry = it->second;
            bool bChanged = Sphere_Entry.bTextured != bTextured
                        ||  Sphere_Entry.bEmissive != Sphere_Data.bEmissive
                        ||  (bTextured  &&  Sphere_Entry.pTextureKey != Sphere_Data.pbTexturePixels)
                        ||  (bTextured  &&  !Shape_Same (Sphere_Entry.fd3Shape, Sphere_Shape (Sphere_Data)))
                        ||  (!bTextured  &&  !Rgb_Same (Sphere_Entry.rgbColor, Sphere_Data.rgbColor));

            if (bChanged)
            {
               if (it->second.bTextured)
                  bInstanceDirty = true;
               else
                  bSurfaceDirty = true;

               SphereEntry_Retire (S, it->second);
               S.mapSphere_Entry.erase (it);
               it = S.mapSphere_Entry.end ();
            }
         }

         if (it == S.mapSphere_Entry.end ())
         {
            SCENE_STATE::SPHERE_ENTRY& Sphere_Entry = S.mapSphere_Entry[Sphere_Data.qwKey];
            SphereEntry_Create (pDevice, S, Sphere_Entry, Sphere_Data, UnitSphere, mapColorCache);
            Sphere_Entry.nSync = S.nSync;

            if (bTextured)
               bInstanceDirty = true;
            else
               bSurfaceDirty = true;
         }
         else if (it->second.nSync != S.nSync)
         {
            it->second.nSync = S.nSync;
            SphereEntry_Update (pDevice, it->second, Sphere_Data);
         }
      }

      for (auto it = S.mapSphere_Entry.begin (); it != S.mapSphere_Entry.end ();)
      {
         if (it->second.nSync != S.nSync)
         {
            if (it->second.bTextured)
               bInstanceDirty = true;
            else
               bSurfaceDirty = true;

            SphereEntry_Retire (S, it->second);
            it = S.mapSphere_Entry.erase (it);
         }
         else
            ++it;
      }

      // The colour cache is keyed by pixel address and shape, and a freed
      // texture's address can be handed to the next texture loaded, so an entry
      // lives only while a textured sphere uses it.
      if (bInstanceDirty)
      {
         std::set<SPHERE_COLOR_CACHE::key_type> setUsed;

         for (const auto& Pair : S.mapSphere_Entry)
         {
            if (Pair.second.bTextured)
               setUsed.insert (Sphere_ColorKey (Pair.second.pTextureKey, Pair.second.fd3Shape));
         }

         for (auto it = mapColorCache.begin (); it != mapColorCache.end ();)
         {
            if (setUsed.count (it->first) == 0)
               it = mapColorCache.erase (it);
            else
               ++it;
         }
      }
   }

   // Unlit: a curve is an overlay, drawn in its own colour whatever the lights.
   ANARIMaterial CurveMaterial_Create (ANARIDevice pDevice, const RGB& rgbColor)
   {
      ANARIMaterial pMaterial = anariNewMaterial (pDevice, "unlit");
      float afColor[3] = { rgbColor.fR, rgbColor.fG, rgbColor.fB };
      anariSetParameter (pDevice, pMaterial, "color", ANARI_FLOAT32_VEC3, afColor);
      anariCommitParameters (pDevice, pMaterial);
      return pMaterial;
   }

   // Compared field by field: CURVE_POINT has padding after fRadius, so a
   // byte compare (or hash) of the array sees garbage and never matches.
   bool Curve_PointsSame (const std::vector<CURVE_POINT>& aPointA, const std::vector<CURVE_POINT>& aPointB)
   {
      bool bSame = (aPointA.size () == aPointB.size ());
      for (size_t i = 0; bSame  &&  i < aPointA.size (); i++)
      {
         bSame = aPointA[i].dp3Position.dX == aPointB[i].dp3Position.dX
             &&  aPointA[i].dp3Position.dY == aPointB[i].dp3Position.dY
             &&  aPointA[i].dp3Position.dZ == aPointB[i].dp3Position.dZ
             &&  aPointA[i].fRadius      == aPointB[i].fRadius;
      }
      return bSame;
   }

   // Re-tessellates the curve (commitCurve: Catmull-Rom + parallel-transport
   // frames + fresh GPU buffers). Radius goes with position: the compositor
   // derives each point's tube radius from the live camera distance.
   void CurveEntry_Upload (ANARIDevice pDevice, SCENE_STATE::CURVE_ENTRY& Curve_Entry, const CURVE_DATA& Curve_Data)
   {
      std::vector<float> aPosition;
      std::vector<float> aRadius;
      aPosition.reserve (Curve_Data.aPoints.size () * 3);
      aRadius.reserve (Curve_Data.aPoints.size ());
      for (const CURVE_POINT& Point : Curve_Data.aPoints)
      {
         aPosition.push_back (static_cast<float> (Point.dp3Position.dX));
         aPosition.push_back (static_cast<float> (Point.dp3Position.dY));
         aPosition.push_back (static_cast<float> (Point.dp3Position.dZ));
         aRadius.push_back (Point.fRadius);
      }

      ANARIArray1D pPositionArray = anariNewArray1D (pDevice, aPosition.data (), nullptr, nullptr, ANARI_FLOAT32_VEC3, Curve_Data.aPoints.size ());
      ANARIArray1D pRadiusArray   = anariNewArray1D (pDevice, aRadius.data (),   nullptr, nullptr, ANARI_FLOAT32,      Curve_Data.aPoints.size ());
      anariSetParameter (pDevice, Curve_Entry.pGeometry, "vertex.position", ANARI_ARRAY1D, &pPositionArray);
      anariSetParameter (pDevice, Curve_Entry.pGeometry, "vertex.radius", ANARI_ARRAY1D, &pRadiusArray);
      anariCommitParameters (pDevice, Curve_Entry.pGeometry);
      anariRelease (pDevice, pPositionArray);
      anariRelease (pDevice, pRadiusArray);

      Curve_Entry.aPointComm = Curve_Data.aPoints;
   }

   void CurveEntry_Create (ANARIDevice pDevice, SCENE_STATE::CURVE_ENTRY& Curve_Entry, const CURVE_DATA& Curve_Data)
   {
      Curve_Entry.pGeometry = anariNewGeometry (pDevice, "curve");
      CurveEntry_Upload (pDevice, Curve_Entry, Curve_Data);

      Curve_Entry.rgbColor  = Curve_Data.rgbColor;
      Curve_Entry.pMaterial = CurveMaterial_Create (pDevice, Curve_Data.rgbColor);

      Curve_Entry.pSurface = anariNewSurface (pDevice);
      anariSetParameter (pDevice, Curve_Entry.pSurface, "geometry", ANARI_GEOMETRY, &Curve_Entry.pGeometry);
      anariSetParameter (pDevice, Curve_Entry.pSurface, "material", ANARI_MATERIAL, &Curve_Entry.pMaterial);
      anariCommitParameters (pDevice, Curve_Entry.pSurface);
   }

   void CurveEntry_Retire (SCENE_STATE& S, SCENE_STATE::CURVE_ENTRY& Curve_Entry)
   {
      Retire (S, Curve_Entry.pSurface);
      Retire (S, Curve_Entry.pMaterial);
      Retire (S, Curve_Entry.pGeometry);
      Curve_Entry = SCENE_STATE::CURVE_ENTRY ();
   }

   // Curves are matched to entries by qwKey, like spheres. A kept curve is
   // re-uploaded only when its points changed, and gets a fresh material only
   // when its colour changed. Returns true when the set of curves changed.
   bool SyncCurves (ANARIDevice pDevice, SCENE_STATE& S, const std::vector<CURVE_DATA>& aCurve_Data)
   {
      bool bDirty = false;

      for (const CURVE_DATA& Curve_Data : aCurve_Data)
      {
         if (!Curve_Data.aPoints.empty ())
         {
            auto it = S.mapCurve_Entry.find (Curve_Data.qwKey);
            if (it == S.mapCurve_Entry.end ())
            {
               SCENE_STATE::CURVE_ENTRY& Curve_Entry = S.mapCurve_Entry[Curve_Data.qwKey];
               CurveEntry_Create (pDevice, Curve_Entry, Curve_Data);
               Curve_Entry.nSync = S.nSync;
               bDirty = true;
            }
            else if (it->second.nSync != S.nSync)
            {
               SCENE_STATE::CURVE_ENTRY& Curve_Entry = it->second;
               Curve_Entry.nSync = S.nSync;

               // Swap in a fresh material rather than re-committing this one;
               // the old one stays alive on the retirement queue until the
               // frame that rebuilds the renderable has finished.
               if (!Rgb_Same (Curve_Entry.rgbColor, Curve_Data.rgbColor))
               {
                  Retire (S, Curve_Entry.pMaterial);
                  Curve_Entry.rgbColor  = Curve_Data.rgbColor;
                  Curve_Entry.pMaterial = CurveMaterial_Create (pDevice, Curve_Data.rgbColor);
                  anariSetParameter (pDevice, Curve_Entry.pSurface, "material", ANARI_MATERIAL, &Curve_Entry.pMaterial);
                  anariCommitParameters (pDevice, Curve_Entry.pSurface);
               }

               if (!Curve_PointsSame (Curve_Entry.aPointComm, Curve_Data.aPoints))
                  CurveEntry_Upload (pDevice, Curve_Entry, Curve_Data);
            }
         }
      }

      for (auto it = S.mapCurve_Entry.begin (); it != S.mapCurve_Entry.end ();)
      {
         if (it->second.nSync != S.nSync)
         {
            CurveEntry_Retire (S, it->second);
            it = S.mapCurve_Entry.erase (it);
            bDirty = true;
         }
         else
            ++it;
      }

      return bDirty;
   }

#ifdef STARFIELD
   bool Starfield_PointsSame (const std::vector<STARFIELD_POINT>& aPointA, const std::vector<STARFIELD_POINT>& aPointB)
   {
      bool bSame = (aPointA.size () == aPointB.size ());
      for (size_t i = 0; bSame  &&  i < aPointA.size (); i++)
      {
         bSame = aPointA[i].dp3Position.dX == aPointB[i].dp3Position.dX
             &&  aPointA[i].dp3Position.dY == aPointB[i].dp3Position.dY
             &&  aPointA[i].dp3Position.dZ == aPointB[i].dp3Position.dZ
             &&  aPointA[i].fRadius      == aPointB[i].fRadius;
      }
      return bSame;
   }

   // One scalar radius for the whole batch = the largest impostor's radius,
   // so even the farthest system clears a pixel; nearer ones render a touch
   // larger, which reads fine for a star field. A change in the number of
   // points is just a longer or shorter vertex array on the same geometry.
   void Starfield_Upload (ANARIDevice pDevice, SCENE_STATE& S, const std::vector<STARFIELD_POINT>& aStarfield_Data)
   {
      std::vector<float> aPosition;
      aPosition.reserve (aStarfield_Data.size () * 3);

      float fMaxRadius = 0.0f;
      for (const STARFIELD_POINT& Star : aStarfield_Data)
      {
         aPosition.push_back (static_cast<float> (Star.dp3Position.dX));
         aPosition.push_back (static_cast<float> (Star.dp3Position.dY));
         aPosition.push_back (static_cast<float> (Star.dp3Position.dZ));
         if (Star.fRadius > fMaxRadius)
            fMaxRadius = Star.fRadius;
      }

      ANARIArray1D pPositionArray = anariNewArray1D (pDevice, aPosition.data (), nullptr, nullptr, ANARI_FLOAT32_VEC3, aStarfield_Data.size ());
      anariSetParameter (pDevice, S.pStarGeometry, "vertex.position", ANARI_ARRAY1D, &pPositionArray);
      anariSetParameter (pDevice, S.pStarGeometry, "radius", ANARI_FLOAT32, &fMaxRadius);
      anariCommitParameters (pDevice, S.pStarGeometry);
      anariRelease (pDevice, pPositionArray);

      S.aStarComm = aStarfield_Data;
   }

   // Every impostor point is a vertex of a single "sphere" geometry: N
   // positions share ONE scalar radius and ONE unlit material color -> one
   // geometry, one material, one surface for the entire galaxy. This is the
   // whole reason the field exists as its own primitive: thousands of per-point
   // spheres/curves each allocate their own geometry+material+surface and
   // exhaust Filament's handle pool, whereas this stays constant no matter how
   // many systems stream in. "unlit" makes the points self-luminous (a star
   // glows on its own). Per-vertex radius/color are deliberately NOT used:
   // Halogen only honors the scalar "radius" on sphere geometry (per-vertex
   // radius is a curve-only feature here, and a "sphere" with vertex.radius set
   // falls back to the 1 m default -> sub-pixel -> invisible at galaxy scale).
   // Returns true when the field appeared or disappeared.
   bool SyncStarfield (ANARIDevice pDevice, SCENE_STATE& S, const std::vector<STARFIELD_POINT>& aStarfield_Data)
   {
      bool bDirty = false;

      if (aStarfield_Data.empty ())
      {
         if (S.pStarGeometry)
         {
            Retire (S, S.pStarSurface);  S.pStarSurface  = nullptr;
            Retire (S, S.pStarMaterial); S.pStarMaterial = nullptr;
            Retire (S, S.pStarGeometry); S.pStarGeometry = nullptr;
            S.aStarComm.clear ();
            bDirty = true;
         }
      }
      else if (!S.pStarGeometry)
      {
         S.pStarGeometry = anariNewGeometry (pDevice, "sphere");
         Starfield_Upload (pDevice, S, aStarfield_Data);

         S.pStarMaterial = anariNewMaterial (pDevice, "unlit");
         float afStarColor[3] = { 1.0f, 0.96f, 0.88f };
         anariSetParameter (pDevice, S.pStarMaterial, "color", ANARI_FLOAT32_VEC3, afStarColor);
         anariCommitParameters (pDevice, S.pStarMaterial);

         S.pStarSurface = anariNewSurface (pDevice);
         anariSetParameter (pDevice, S.pStarSurface, "geometry", ANARI_GEOMETRY, &S.pStarGeometry);
         anariSetParameter (pDevice, S.pStarSurface, "material", ANARI_MATERIAL, &S.pStarMaterial);
         anariCommitParameters (pDevice, S.pStarSurface);
         bDirty = true;
      }
      else if (!Starfield_PointsSame (S.aStarComm, aStarfield_Data))
         Starfield_Upload (pDevice, S, aStarfield_Data);

      return bDirty;
   }
#endif

   // Binds the direct world surfaces: untextured spheres, curves and, when
   // STARFIELD is defined, the star field. Halogen re-adds direct surfaces to the scene on every world
   // finalize, so swapping the list costs no renderable rebuilds.
   void BindWorldSurfaces (ANARIDevice pDevice, ANARIWorld pWorld, SCENE_STATE& S)
   {
      std::vector<ANARISurface> aHandle;
      aHandle.reserve (S.mapSphere_Entry.size () + S.mapCurve_Entry.size () + 1);

      for (const auto& Pair : S.mapSphere_Entry)
      {
         if (!Pair.second.bTextured  &&  Pair.second.pSurface)
            aHandle.push_back (Pair.second.pSurface);
      }

      for (const auto& Pair : S.mapCurve_Entry)
      {
         if (Pair.second.pSurface)
            aHandle.push_back (Pair.second.pSurface);
      }

#ifdef STARFIELD
      if (S.pStarSurface)
         aHandle.push_back (S.pStarSurface);
#endif

      if (aHandle != S.aWorldSurfaceHandle  ||  (!aHandle.empty ()  &&  !S.pWorldSurfaceArray))
      {
         S.aWorldSurfaceHandle = std::move (aHandle);

         if (!S.aWorldSurfaceHandle.empty ())
         {
            ANARIArray1D pWorldSurfaceArray = anariNewArray1D (pDevice, S.aWorldSurfaceHandle.data (), nullptr, nullptr, ANARI_SURFACE, S.aWorldSurfaceHandle.size ());
            anariSetParameter (pDevice, pWorld, "surface", ANARI_ARRAY1D, &pWorldSurfaceArray);
            if (S.pWorldSurfaceArray)
               Retire (S, S.pWorldSurfaceArray);
            S.pWorldSurfaceArray = pWorldSurfaceArray;
         }
         else
         {
            anariUnsetParameter (pDevice, pWorld, "surface");
            if (S.pWorldSurfaceArray)
            {
               Retire (S, S.pWorldSurfaceArray);
               S.pWorldSurfaceArray = nullptr;
            }
         }
      }
   }

   // Syncs spheres, curves (and the star field) against this frame's data and
   // rebinds the world's direct surfaces if their set changed. Returns true
   // when the textured spheres' instance set changed; the caller rebinds the
   // world instances.
#ifdef STARFIELD
   bool SyncDrawables (ANARIDevice pDevice, ANARIWorld pWorld, SCENE_STATE& S, const std::vector<SPHERE_DATA>& aSphere_Data, const std::vector<CURVE_DATA>& aCurve_Data, const std::vector<STARFIELD_POINT>& aStarfield_Data, const UV_SPHERE& UnitSphere, SPHERE_COLOR_CACHE& mapColorCache)
#else
   bool SyncDrawables (ANARIDevice pDevice, ANARIWorld pWorld, SCENE_STATE& S, const std::vector<SPHERE_DATA>& aSphere_Data, const std::vector<CURVE_DATA>& aCurve_Data, const UV_SPHERE& UnitSphere, SPHERE_COLOR_CACHE& mapColorCache)
#endif
   {
      bool bInstanceDirty = false;
      bool bSurfaceDirty  = false;

      S.nSync++;
      SyncSpheres (pDevice, S, aSphere_Data, UnitSphere, mapColorCache, bInstanceDirty, bSurfaceDirty);
      bSurfaceDirty = SyncCurves (pDevice, S, aCurve_Data)  ||  bSurfaceDirty;
#ifdef STARFIELD
      bSurfaceDirty = SyncStarfield (pDevice, S, aStarfield_Data)  ||  bSurfaceDirty;
#endif

      if (bSurfaceDirty)
         BindWorldSurfaces (pDevice, pWorld, S);

      return bInstanceDirty;
   }

   // nBox_Bind is how many box pool slots to include, counted from the front.
   // The pool is grow-only, so this is the live prefix -- spare slots past it
   // are simply left out of the world.
   void BindWorldInstances (ANARIDevice pDevice, ANARIWorld pWorld, RENDERER::ANARI::SCENE_STATE& S, size_t nBox_Bind)
   {
      std::vector<ANARIInstance> aHandle;

      for (const auto& Pair : S.mapSphere_Entry)
      {
         if (Pair.second.pInstance)
            aHandle.push_back (Pair.second.pInstance);
      }

      if (nBox_Bind > S.aBox_Entry.size ())
         nBox_Bind = S.aBox_Entry.size ();

      for (size_t i = 0; i < nBox_Bind; i++)
      {
         if (S.aBox_Entry[i].pInstance)
            aHandle.push_back (S.aBox_Entry[i].pInstance);
      }

      for (const RENDERER::ANARI::SCENE_STATE::PANEL_ENTRY& Panel_Entry : S.aPanel_Entry)
      {
         if (Panel_Entry.pInstance)
            aHandle.push_back (Panel_Entry.pInstance);
      }

      for (const RENDERER::ANARI::SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
      {
         if (Mesh_Entry.pInstance)
            aHandle.push_back (Mesh_Entry.pInstance);
      }

      bool bSame = (nBox_Bind == S.nBox_Bound  &&  S.pWorldInstanceArray  &&  aHandle.size () == S.aWorldInstanceHandle.size ());
      if (bSame)
      {
         for (size_t i = 0; i < aHandle.size (); i++)
         {
            if (aHandle[i] != S.aWorldInstanceHandle[i])
            {
               bSame = false;
               break;
            }
         }
      }

      if (!bSame)
      {
         S.aWorldInstanceHandle = std::move (aHandle);

         if (!S.aWorldInstanceHandle.empty ())
         {
            ANARIArray1D pWorldInstanceArray = anariNewArray1D (pDevice, S.aWorldInstanceHandle.data (), nullptr, nullptr, ANARI_INSTANCE, S.aWorldInstanceHandle.size ());
            anariSetParameter (pDevice, pWorld, "instance", ANARI_ARRAY1D, &pWorldInstanceArray);
            if (S.pWorldInstanceArray)
               Retire (S, S.pWorldInstanceArray);
            S.pWorldInstanceArray = pWorldInstanceArray;
         }
         else
         {
            anariUnsetParameter (pDevice, pWorld, "instance");
            if (S.pWorldInstanceArray)
            {
               Retire (S, S.pWorldInstanceArray);
               S.pWorldInstanceArray = nullptr;
            }
         }

         S.nBox_Bound = nBox_Bind;
      }
   }
}

void RENDERER::ANARI::EndFrame ()
{
   auto tpSubmitStart = std::chrono::steady_clock::now ();
   bool bGpuCreate    = false;

   // Spheres, curves and the star field sync incrementally every frame (see
   // SyncDrawables), so only a first build or an explicit invalidation
   // rebuilds the whole scene.
   if (!m_pSceneState->bBuilt  ||  m_bSceneDirty)
   {
      ReleaseScene ();
      BuildScene (m_aBox_Data, m_aPanel_Data, m_aMesh_Data);

      m_bSceneDirty    = false;
      m_bLightingDirty = false;
      bGpuCreate    = m_bSkinCreateLast;
   }
   else
   {
      if (!m_bUnitBoxReady)
      {
         GenerateUnitBox (m_pUnitBox);
         m_bUnitBoxReady = true;
      }

#ifdef STARFIELD
      bool bSphereBind = SyncDrawables (m_pDevice, m_pWorld, *m_pSceneState, m_aSphere_Data, m_aCurve_Data, m_aStarfield_Data, m_pUnitSphere, m_pColorCache);
#else
      bool bSphereBind = SyncDrawables (m_pDevice, m_pWorld, *m_pSceneState, m_aSphere_Data, m_aCurve_Data, m_pUnitSphere, m_pColorCache);
#endif

      if (SceneNeedsInstanceSync (*m_pSceneState, m_aBox_Data, m_aPanel_Data, m_aMesh_Data, m_bBoundingBoxOverlay)  &&  !m_bPresentAfterCreate)
      {
         bool bBind = bSphereBind;
         bBind = SyncBoxes (m_pDevice, *m_pSceneState, m_pUnitBox, m_bUnitBoxReady, m_aBox_Data)  ||  bBind;
         bBind = SyncPanels (m_pDevice, *m_pSceneState, m_aPanel_Data)  ||  bBind;
         bBind = SyncMeshes (m_pDevice, *m_pSceneState, m_aMesh_Data, m_pEngine, m_dLoadElapsed, m_dLastDisplaySeconds, m_bLastPresented, m_nAdmitGeometry, m_nAdmitInstance, m_nAdmitCreatesLast, m_nPendingUnique, m_nPendingInstance, m_bSkinCreateLast)  ||  bBind;
         size_t nBoxBind = m_bBoundingBoxOverlay ? m_aBox_Data.size () : 0;
         if (nBoxBind > m_pSceneState->aBox_Entry.size ())
            nBoxBind = m_pSceneState->aBox_Entry.size ();

         if (bBind  ||  nBoxBind != m_pSceneState->nBox_Bound)
            BindWorldInstances (m_pDevice, m_pWorld, *m_pSceneState, nBoxBind);

         bGpuCreate = m_bSkinCreateLast;
      }
      else
      {
         if (m_bPresentAfterCreate)
         {
            m_nAdmitCreatesLast = 0;
            m_bSkinCreateLast   = false;
         }

         if (bSphereBind)
            BindWorldInstances (m_pDevice, m_pWorld, *m_pSceneState, m_pSceneState->nBox_Bound);
      }

      UpdateScene (m_aBox_Data, m_aPanel_Data, m_aMesh_Data);
   }

   Hud_Update ();

   anariCommitParameters (m_pDevice, m_pWorld);
   anariCommitParameters (m_pDevice, m_pFrame);

   auto tpRenderStart = std::chrono::steady_clock::now ();
   m_dLastSubmitSeconds = std::chrono::duration<double> (tpRenderStart - tpSubmitStart).count ();

   if (bGpuCreate)
   {
      m_bPresentAfterCreate = true;
      m_bLastPresented      = false;
      m_dLastRenderSeconds  = 0.0;

      if (m_pEngine)
         m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "ANARI", "skip present after skinned create");
   }
   else
   {
      anariRenderFrame (m_pDevice, m_pFrame);

      // Halogen's frameReady ignores the wait mask and returns as soon as
      // renderFrame has returned. DrainRetired ages the retirement queue two
      // frames before anariRelease so Filament is not still drawing a group we
      // rebuilt this frame (VRM unique meshes admit one surface per frame).
      anariFrameReady (m_pDevice, m_pFrame, ANARI_WAIT);
      DrainRetired ();

      m_bLastPresented = true;
      if (m_pDevice  &&  m_pFrame)
      {
         uint32_t nPresented = 1;

         if (anariGetProperty (m_pDevice, m_pFrame, "presented", ANARI_UINT32, &nPresented, sizeof (nPresented), ANARI_NO_WAIT))
            m_bLastPresented = (nPresented != 0);

         // TEMPORARY -- for the rendering diagnostics.
         float fGpuSeconds = 0.0f;

         if (anariGetProperty (m_pDevice, m_pFrame, "duration", ANARI_FLOAT32, &fGpuSeconds, sizeof (fGpuSeconds), ANARI_NO_WAIT))
            m_dLastGpuSeconds = fGpuSeconds;
      }

      m_bPresentAfterCreate = !m_bLastPresented;

      auto tpRenderEnd = std::chrono::steady_clock::now ();
      m_dLastRenderSeconds = std::chrono::duration<double> (tpRenderEnd - tpRenderStart).count ();

      if (!m_bNativeSurface)
      {
         uint32_t nW = 0, nH = 0;
         ANARIDataType nType = ANARI_UNKNOWN;
         const void* pData = anariMapFrame (m_pDevice, m_pFrame, "channel.color", &nW, &nH, &nType);

         if (pData)
         {
            std::memcpy (m_aPixels.data (), pData, nW * nH * sizeof (uint32_t));
            anariUnmapFrame (m_pDevice, m_pFrame, "channel.color");
         }
      }
   }
}

// Puts the HUD in the frame, up to date, or takes it out. The caller commits the
// frame.
void RENDERER::ANARI::Hud_Update ()
{
   if (m_pHud  &&  m_bOverlay)
   {
      if (!m_pHud_Display)
         m_pHud_Display = new HUD::DISPLAY (m_pHud, m_pDevice);

      m_pHud_Display->Update (m_nWidth, m_nHeight);

      if (!m_bHud_Attached)
      {
         m_pHud_Display->Attach (m_pFrame);
         m_bHud_Attached = true;
      }
   }
   else if (m_bHud_Attached)
   {
      m_pHud_Display->Detach (m_pFrame);
      m_bHud_Attached = false;
   }
}

void RENDERER::ANARI::InvalidateScene ()
{
   m_bSceneDirty = true;
}

// The frames that finish the release (see DrainRetired) are the next scene's.
void RENDERER::ANARI::Scene_Release ()
{
   ReleaseScene ();

   m_aSphere_Data.clear ();
   m_aCurve_Data.clear ();
#ifdef STARFIELD
   m_aStarfield_Data.clear ();
#endif
   m_aBox_Data.clear ();
   m_aPanel_Data.clear ();
   m_aMesh_Data.clear ();
   m_aLight.clear ();

   m_nAdmitGeometry      = 4;
   m_nAdmitInstance      = 1;
   m_nAdmitCreatesLast   = 0;
   m_nPendingUnique      = 0;
   m_nPendingInstance    = 0;
   m_bPresentAfterCreate = false;
   m_bSkinCreateLast     = false;

   SetBackground (0.0f, 0.0f, 0.0f, 1.0f);
}

// Releases the retirement generation that has aged two presented frames.
// Same-frame anariRelease of a skinned group (or the world's instance array)
// races Filament's GPU, which no longer flushAndWait on the native swapchain.
void RENDERER::ANARI::DrainRetired ()
{
   if (m_pSceneState  &&  m_pDevice)
   {
      for (ANARIObject pObject : m_pSceneState->aRetireGpu)
         anariRelease (m_pDevice, pObject);

      m_pSceneState->aRetireGpu.clear ();
      m_pSceneState->aRetireGpu.swap (m_pSceneState->aRetireHold);
      m_pSceneState->aRetireHold.swap (m_pSceneState->aRetire);
   }
}

const uint32_t* RENDERER::ANARI::GetFrameBuffer () const
{
   const uint32_t* pPixels = nullptr;
   if (!m_bNativeSurface)
      pPixels = m_aPixels.data ();
   return pPixels;
}

int RENDERER::ANARI::GetWidth () const
{
   return m_nWidth;
}

int RENDERER::ANARI::GetHeight () const
{
   return m_nHeight;
}

// ---------------------------------------------------------------------------
//  ReleaseScene - free all retained ANARI handles
// ---------------------------------------------------------------------------

void RENDERER::ANARI::ReleaseScene ()
{
   if (!m_pSceneState  ||  !m_pDevice)
      return;

   SCENE_STATE& S = *m_pSceneState;

   // Empty the world first so the frame that follows this rebuild finalizes it
   // without the old instances and lights, which is what lets Filament drop
   // their Renderables. Everything below is retired, not released -- see
   // Retire() for why releasing here aborts the process.
   anariUnsetParameter (m_pDevice, m_pWorld, "instance");
   anariUnsetParameter (m_pDevice, m_pWorld, "surface");
   anariUnsetParameter (m_pDevice, m_pWorld, "light");
   anariCommitParameters (m_pDevice, m_pWorld);

   for (auto& Pair : S.mapSphere_Entry)
      SphereEntry_Retire (S, Pair.second);
   S.mapSphere_Entry.clear ();
   m_pColorCache.clear ();

   for (auto& Pair : S.mapCurve_Entry)
      CurveEntry_Retire (S, Pair.second);
   S.mapCurve_Entry.clear ();

#ifdef STARFIELD
   // Batched star field: surface -> material -> geometry, retired outer-to-inner
   // like everything else. The vertex arrays are owned by the geometry and go
   // with it, so the next BuildScene treats the field as fresh.
   Retire (S, S.pStarSurface);  S.pStarSurface  = nullptr;
   Retire (S, S.pStarMaterial); S.pStarMaterial = nullptr;
   Retire (S, S.pStarGeometry); S.pStarGeometry = nullptr;
   S.aStarComm.clear ();
#endif

   for (SCENE_STATE::BOX_ENTRY& Box_Entry : S.aBox_Entry)
      BoxEntry_Retire (S, Box_Entry);
   S.aBox_Entry.clear ();

   for (SCENE_STATE::PANEL_ENTRY& Panel_Entry : S.aPanel_Entry)
      PanelEntry_Retire (S, Panel_Entry);
   S.aPanel_Entry.clear ();

   for (SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
      MeshEntry_Retire (S, Mesh_Entry);
   S.aMesh_Entry.clear ();
   S.mapShown.clear ();

   // MeshEntry_Retire drops group/geometry/texture refs. Force-clear anything
   // left behind if a refcount drifted, so teardown never leaves live GPU
   // objects after the empty-world flush.
   for (auto& Pair : S.mapGroup)
   {
      Retire (S, Pair.second.pGroup);
      Retire (S, Pair.second.pSurface);
      Retire (S, Pair.second.pMaterial);
   }
   S.mapGroup.clear ();

   for (auto& Pair : S.mapGeometry)
   {
      Retire (S, Pair.second.pMorphTangentArray);
      Retire (S, Pair.second.pMorphNormalArray);
      Retire (S, Pair.second.pMorphPositionArray);
      Retire (S, Pair.second.pIndexArray);
      Retire (S, Pair.second.pUv1Array);
      Retire (S, Pair.second.pTangentArray);
      Retire (S, Pair.second.pUvArray);
      Retire (S, Pair.second.pWeightArray);
      Retire (S, Pair.second.pJointArray);
      Retire (S, Pair.second.pNormalArray);
      Retire (S, Pair.second.pPositionArray);
      Retire (S, Pair.second.pGeometry);
   }
   S.mapGeometry.clear ();

   for (auto& Pair : S.mapBone)
      Retire (S, Pair.second.pBoneArray);
   S.mapBone.clear ();

   for (auto& Pair : S.mapMorph)
      Retire (S, Pair.second.pMorphArray);
   S.mapMorph.clear ();

   for (auto& Pair : S.mapTexture)
   {
      Retire (S, Pair.second.pSampler);
      Retire (S, Pair.second.pImageArray);
   }
   S.mapTexture.clear ();

   Retire (S, S.pQuadIndexArray);    S.pQuadIndexArray    = nullptr;
   Retire (S, S.pQuadUvArray);       S.pQuadUvArray       = nullptr;
   Retire (S, S.pQuadNormalArray);   S.pQuadNormalArray   = nullptr;
   Retire (S, S.pQuadPositionArray); S.pQuadPositionArray = nullptr;

   Retire (S, S.pWorldInstanceArray); S.pWorldInstanceArray = nullptr;
   Retire (S, S.pWorldSurfaceArray);  S.pWorldSurfaceArray  = nullptr;
   Retire (S, S.pLightArray);         S.pLightArray         = nullptr;
   for (ANARILight pLight : S.aLight)  Retire (S, pLight);
   S.aLight.clear ();
   Retire (S, S.pSharedIndexArray);    S.pSharedIndexArray    = nullptr;
   Retire (S, S.pSharedNormalArray);   S.pSharedNormalArray   = nullptr;
   Retire (S, S.pSharedPositionArray); S.pSharedPositionArray = nullptr;

   Retire (S, S.pBoxIndexArray);    S.pBoxIndexArray    = nullptr;
   Retire (S, S.pBoxNormalArray);   S.pBoxNormalArray   = nullptr;
   Retire (S, S.pBoxPositionArray); S.pBoxPositionArray = nullptr;

   S.aWorldInstanceHandle.clear ();
   S.aWorldSurfaceHandle.clear ();
   S.nBox_Bound = 0;
   S.bBuilt = false;
}

// ---------------------------------------------------------------------------
//  BuildScene - create all ANARI objects and retain handles
// ---------------------------------------------------------------------------

void RENDERER::ANARI::BuildScene (const std::vector<BOX_DATA>& aBox_Data, const std::vector<PANEL_DATA>& aPanel_Data, const std::vector<MESH_DATA>& aMesh_Data)
{
   SCENE_STATE& S = *m_pSceneState;

   if (!m_bUnitSphereReady)
   {
      GenerateUVSphere (m_pUnitSphere, 1.0f, 64, 128, 0.0f, 0.0f, 0.0f);
      m_bUnitSphereReady = true;
   }

   if (!m_bUnitBoxReady)
   {
      GenerateUnitBox (m_pUnitBox);
      m_bUnitBoxReady = true;
   }

   uint64_t nVertexCount   = m_pUnitSphere.aPositions.size () / 3;
   uint64_t nTriangleCount = m_pUnitSphere.aIndices.size () / 3;

   S.pSharedPositionArray = anariNewArray1D (m_pDevice, m_pUnitSphere.aPositions.data (), nullptr, nullptr, ANARI_FLOAT32_VEC3, nVertexCount);
   S.pSharedNormalArray   = anariNewArray1D (m_pDevice, m_pUnitSphere.aNormals.data (), nullptr, nullptr, ANARI_FLOAT32_VEC3, nVertexCount);
   S.pSharedIndexArray    = anariNewArray1D (m_pDevice, m_pUnitSphere.aIndices.data (), nullptr, nullptr, ANARI_UINT32_VEC3, nTriangleCount);

   // --- Spheres and curves (keyed; textured spheres join the world
   //     instances bound below) ---

#ifdef STARFIELD
   SyncDrawables (m_pDevice, m_pWorld, S, m_aSphere_Data, m_aCurve_Data, m_aStarfield_Data, m_pUnitSphere, m_pColorCache);
#else
   SyncDrawables (m_pDevice, m_pWorld, S, m_aSphere_Data, m_aCurve_Data, m_pUnitSphere, m_pColorCache);
#endif

   // --- Boxes (one instance per box, unit cube + per-box transform) ---

   if (m_bBoundingBoxOverlay  &&  !aBox_Data.empty ())
      BoxShared_Ensure (m_pDevice, S, m_pUnitBox);

   if (S.pBoxPositionArray)
   {
      for (const BOX_DATA& Box_Data : aBox_Data)
      {
         SCENE_STATE::BOX_ENTRY Box_Entry;
         BoxEntry_Create (m_pDevice, S, Box_Entry, Box_Data);
         S.aBox_Entry.push_back (Box_Entry);
      }
   }

   // --- Panels (unlit, alpha-blended textured quads; one instance per panel) ---

   if (!aPanel_Data.empty ())
   {
      PanelShared_Ensure (m_pDevice, S);

      for (const PANEL_DATA& Panel_Data : aPanel_Data)
      {
         SCENE_STATE::PANEL_ENTRY Panel_Entry;
         PanelEntry_Create (m_pDevice, S, Panel_Entry, Panel_Data);
         S.aPanel_Entry.push_back (Panel_Entry);
      }
   }

   // --- Meshes (loaded glTF; one ANARI instance per rigid draw, or one
   //     instance per skeleton for skinned draws that share owner+skin) ---
   //
   // The node's world transform rides the ANARI instance (set below and
   // refreshed each frame by UpdateScene) exactly like spheres, boxes and
   // panels. Vertex streams pass through model-local and untouched, so a moving
   // node or a shifting render scale is a cheap 16-float matrix swap rather than
   // a full CPU re-bake + re-upload of every vertex. New unique geometry is
   // admitted a few uploads per frame; instance-only creates of an already-
   // resident primitive are capped separately. Later frames finish via SyncMeshes.

   SyncMeshes (m_pDevice, S, aMesh_Data, m_pEngine, m_dLoadElapsed, m_dLastDisplaySeconds, m_bLastPresented, m_nAdmitGeometry, m_nAdmitInstance, m_nAdmitCreatesLast, m_nPendingUnique, m_nPendingInstance, m_bSkinCreateLast);

   // --- World instance array (textured spheres, boxes, panels, meshes) ---

   BindWorldInstances (m_pDevice, m_pWorld, S, S.aBox_Entry.size ());

   // --- Scene lights ---
   //
   // Each star contributes a point light at its world position; the primary
   // fabric additionally contributes the scene-global ambient and directional.

   // Scene-global ambient: routed to the renderer's own ambient term, fed from
   // the scene's ambient property (not an ANARI light object -- Halogen ignores
   // an ANARI "ambient" light). Default intensity zero => no ambient added.
   RGB   rgbAmbient       = m_Ambient.rgbColor;
   float fAmbientRadiance = m_Ambient.fIntensity;
   anariSetParameter (m_pDevice, m_pRenderer, "ambientColor", ANARI_FLOAT32_VEC3, &rgbAmbient);
   anariSetParameter (m_pDevice, m_pRenderer, "ambientRadiance", ANARI_FLOAT32, &fAmbientRadiance);
   anariCommitParameters (m_pDevice, m_pRenderer);

   // Scene-global directional ("sun"): one ANARI directional light built from the
   // scene's directional property, omitted when its intensity is zero.
   if (m_Directional.fIntensity > 0.0f)
   {
      ANARILight pLight = anariNewLight (m_pDevice, "directional");
      float afDirection[3] = { static_cast<float> (m_Directional.dv3Direction.dX), static_cast<float> (m_Directional.dv3Direction.dY), static_cast<float> (m_Directional.dv3Direction.dZ) };
      float fIrradiance    = m_Directional.fIntensity;
      anariSetParameter (m_pDevice, pLight, "direction", ANARI_FLOAT32_VEC3, afDirection);
      anariSetParameter (m_pDevice, pLight, "color", ANARI_FLOAT32_VEC3, &m_Directional.rgbColor);
      anariSetParameter (m_pDevice, pLight, "irradiance", ANARI_FLOAT32, &fIrradiance);
      anariCommitParameters (m_pDevice, pLight);
      S.aLight.push_back (pLight);
   }

   // Placed lights (point / spot) gathered during traversal. Ambient and
   // directional are scene-global and handled above, never as LIGHT_DATA.
   for (const LIGHT_DATA& Light : m_aLight)
   {
      if (Light.eType == LIGHT_DATA::kSPOT  ||  Light.eType == LIGHT_DATA::kSPOT__DEPRECATED)
      {
         ANARILight pLight = anariNewLight (m_pDevice, "spot");
         float afPosition[3]  = { static_cast<float> (Light.dp3Position.dX), static_cast<float> (Light.dp3Position.dY), static_cast<float> (Light.dp3Position.dZ) };
         float afDirection[3] = { static_cast<float> (Light.dv3Direction.dX), static_cast<float> (Light.dv3Direction.dY), static_cast<float> (Light.dv3Direction.dZ) };
         float fIntensity     = Light.fIntensity;
         float fOpeningAngle  = Light.fOpeningAngle;
         float fFalloffAngle  = Light.fFalloffAngle;
         anariSetParameter (m_pDevice, pLight, "position", ANARI_FLOAT32_VEC3, afPosition);
         anariSetParameter (m_pDevice, pLight, "direction", ANARI_FLOAT32_VEC3, afDirection);
         anariSetParameter (m_pDevice, pLight, "color", ANARI_FLOAT32_VEC3, &Light.rgbColor);
         anariSetParameter (m_pDevice, pLight, "intensity", ANARI_FLOAT32, &fIntensity);
         anariSetParameter (m_pDevice, pLight, "openingAngle", ANARI_FLOAT32, &fOpeningAngle);
         anariSetParameter (m_pDevice, pLight, "falloffAngle", ANARI_FLOAT32, &fFalloffAngle);
         if (Light.fRadius > 0.0f)
         {
            float fRadius = Light.fRadius;
            anariSetParameter (m_pDevice, pLight, "falloff", ANARI_FLOAT32, &fRadius);
         }
         // Global: bypass froxel culling so a far-placed light still lights the scene.
         bool bGlobal = Light.bGlobal;
         anariSetParameter (m_pDevice, pLight, "global", ANARI_BOOL, &bGlobal);
         anariCommitParameters (m_pDevice, pLight);
         S.aLight.push_back (pLight);
      }
      else if (Light.eType == LIGHT_DATA::kPOINT  ||  Light.eType == LIGHT_DATA::kPOINT__DEPRECATED)
      {
         ANARILight pLight = anariNewLight (m_pDevice, "point");
         float afPosition[3] = { static_cast<float> (Light.dp3Position.dX), static_cast<float> (Light.dp3Position.dY), static_cast<float> (Light.dp3Position.dZ) };
         float fIntensity    = Light.fIntensity;
         anariSetParameter (m_pDevice, pLight, "position", ANARI_FLOAT32_VEC3, afPosition);
         anariSetParameter (m_pDevice, pLight, "color", ANARI_FLOAT32_VEC3, &Light.rgbColor);
         anariSetParameter (m_pDevice, pLight, "intensity", ANARI_FLOAT32, &fIntensity);
         if (Light.fRadius > 0.0f)
         {
            float fRadius = Light.fRadius;
            anariSetParameter (m_pDevice, pLight, "falloff", ANARI_FLOAT32, &fRadius);
         }
         // Global: bypass froxel culling so a far-placed light still lights the scene.
         bool bGlobal = Light.bGlobal;
         anariSetParameter (m_pDevice, pLight, "global", ANARI_BOOL, &bGlobal);
         anariCommitParameters (m_pDevice, pLight);
         S.aLight.push_back (pLight);
      }
   }

   S.pLightArray = anariNewArray1D (m_pDevice, S.aLight.data (), nullptr, nullptr, ANARI_LIGHT, S.aLight.size ());
   anariSetParameter (m_pDevice, m_pWorld, "light", ANARI_ARRAY1D, &S.pLightArray);

   S.bBuilt = true;
}

// ---------------------------------------------------------------------------
//  UpdateScene - update box, panel, mesh and light state (no object creation)
// ---------------------------------------------------------------------------

void RENDERER::ANARI::UpdateScene (const std::vector<BOX_DATA>& aBox_Data, const std::vector<PANEL_DATA>& aPanel_Data, const std::vector<MESH_DATA>& aMesh_Data)
{
   SCENE_STATE& S = *m_pSceneState;

   // Halogen Instance::commitParameters writes transform and bones onto the
   // Filament entities World::finalize created, so placement and pose changes
   // commit the instance only. Spheres, curves and the star field are updated
   // by SyncDrawables; a direct surface whose geometry is re-uploaded
   // rebuilds its own renderable.

   for (size_t i = 0; i < aBox_Data.size ()  &&  i < S.aBox_Entry.size (); i++)
   {
      SCENE_STATE::BOX_ENTRY& Box_Entry = S.aBox_Entry[i];
      if (!Box_Entry.pInstance  ||  !Box_Entry.pMaterial)
         continue;

      const RGB& rgb = aBox_Data[i].rgbColor;
      if (Box_Entry.rgbComm.fR != rgb.fR  ||  Box_Entry.rgbComm.fG != rgb.fG  ||  Box_Entry.rgbComm.fB != rgb.fB)
      {
         // Swap in a fresh material rather than re-committing this one, and keep
         // the old handle alive on the retirement queue until the frame that
         // rebuilds the Renderable has finished. See BoxMaterial_Create.
         Retire (S, Box_Entry.pMaterial);
         Box_Entry.pMaterial = BoxMaterial_Create (m_pDevice, rgb);
         anariSetParameter (m_pDevice, Box_Entry.pSurface, "material", ANARI_MATERIAL, &Box_Entry.pMaterial);
         anariCommitParameters (m_pDevice, Box_Entry.pSurface);
         Box_Entry.rgbComm = rgb;
      }

      const float* pfWorld = aBox_Data[i].mWorld.afElement;
      if (std::memcmp (&Box_Entry.mComm, &aBox_Data[i].mWorld, sizeof (Box_Entry.mComm)) != 0)
      {
         Box_Entry.mComm = aBox_Data[i].mWorld;
         anariSetParameter (m_pDevice, Box_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, pfWorld);
         anariCommitParameters (m_pDevice, Box_Entry.pInstance);
      }
   }

   for (size_t i = 0; i < aPanel_Data.size ()  &&  i < S.aPanel_Entry.size (); i++)
   {
      SCENE_STATE::PANEL_ENTRY& Panel_Entry = S.aPanel_Entry[i];
      const PANEL_DATA&         Panel_Data  = aPanel_Data[i];

      if (Panel_Entry.nSerial != Panel_Data.nSerial  ||  Panel_Entry.pPixelKey != Panel_Data.pbPixels)
         PanelEntry_RefreshImage (m_pDevice, S, Panel_Entry, Panel_Data);

      if (std::memcmp (&Panel_Entry.mComm, &Panel_Data.mWorld, sizeof (Panel_Entry.mComm)) != 0)
      {
         Panel_Entry.mComm = Panel_Data.mWorld;
         anariSetParameter (m_pDevice, Panel_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, Panel_Data.mWorld.afElement);
         anariCommitParameters (m_pDevice, Panel_Entry.pInstance);
      }
   }

   std::unordered_set<SCENE_STATE::MESH_BONE_KEY, SCENE_STATE::MESH_BONE_KEY_HASH> setBoneDirty;
   std::unordered_map<MESH_INSTANCE_KEY, const MESH_DATA*, MESH_INSTANCE_KEY_HASH> mapDraw;
   bool bTransformDirty = false;

   Mesh_DrawMap (aMesh_Data, mapDraw);

   for (SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
   {
      if (!Mesh_Entry.pInstance)
         continue;

      auto itDraw = mapDraw.find (Mesh_EntryKey (Mesh_Entry));
      if (itDraw == mapDraw.end ())
         continue;

      const MESH_DATA* pMesh_Data = itDraw->second;

      if (std::memcmp (&Mesh_Entry.mComm, &pMesh_Data->mWorld, sizeof (Mesh_Entry.mComm)) != 0)
      {
         Mesh_Entry.mComm = pMesh_Data->mWorld;
         anariSetParameter (m_pDevice, Mesh_Entry.pInstance, "transform", ANARI_FLOAT32_MAT4, pMesh_Data->mWorld.afElement);
         anariCommitParameters (m_pDevice, Mesh_Entry.pInstance);
         bTransformDirty = true;
      }

      if (Mesh_Entry.pBoneArray  &&  pMesh_Data->pfBoneMatrix  &&  Mesh_Entry.uCount_Bone > 0)
      {
         const size_t nFloat = static_cast<size_t> (Mesh_Entry.uCount_Bone) * 16;
         if (Mesh_Entry.pInstanceOwner  &&  Mesh_Entry.nSkin >= 0)
         {
            SCENE_STATE::MESH_BONE_KEY Key;
            Key.pOwner = Mesh_Entry.pInstanceOwner;
            Key.nSkin  = Mesh_Entry.nSkin;
            auto it = S.mapBone.find (Key);
            if (it != S.mapBone.end ())
            {
               SCENE_STATE::MESH_BONE_GPU& Bone = it->second;
               if (Bone.aBoneComm.size () != nFloat
                ||  std::memcmp (Bone.aBoneComm.data (), pMesh_Data->pfBoneMatrix, nFloat * sizeof (float)) != 0)
               {
                  void* pDest = anariMapArray (m_pDevice, Bone.pBoneArray);
                  if (pDest)
                     std::memcpy (pDest, pMesh_Data->pfBoneMatrix, nFloat * sizeof (float));
                  anariUnmapArray (m_pDevice, Bone.pBoneArray);
                  Bone.aBoneComm.assign (pMesh_Data->pfBoneMatrix, pMesh_Data->pfBoneMatrix + nFloat);
                  setBoneDirty.insert (Key);
               }
            }
         }
         else if (Mesh_Entry.aBoneComm.size () != nFloat
               ||  std::memcmp (Mesh_Entry.aBoneComm.data (), pMesh_Data->pfBoneMatrix, nFloat * sizeof (float)) != 0)
         {
            void* pDest = anariMapArray (m_pDevice, Mesh_Entry.pBoneArray);
            if (pDest)
               std::memcpy (pDest, pMesh_Data->pfBoneMatrix, nFloat * sizeof (float));
            anariUnmapArray (m_pDevice, Mesh_Entry.pBoneArray);
            Mesh_Entry.aBoneComm.assign (pMesh_Data->pfBoneMatrix, pMesh_Data->pfBoneMatrix + nFloat);
            anariUnsetParameter (m_pDevice, Mesh_Entry.pInstance, "bone.matrix");
            anariSetParameter (m_pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
            anariCommitParameters (m_pDevice, Mesh_Entry.pInstance);
         }
      }
   }

   // Per-frame skin refresh: re-seat bone.matrix on instances whose palette
   // changed this frame (VRM skinning dirty-set pass), preserved alongside the
   // positional-light patch below.
   for (SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
   {
      if (!Mesh_Entry.pInstance  ||  !Mesh_Entry.pBoneArray)
         continue;
      if (!Mesh_Entry.pInstanceOwner  ||  Mesh_Entry.nSkin < 0)
         continue;

      SCENE_STATE::MESH_BONE_KEY Key;
      Key.pOwner = Mesh_Entry.pInstanceOwner;
      Key.nSkin  = Mesh_Entry.nSkin;
      if (setBoneDirty.find (Key) != setBoneDirty.end ())
      {
         anariUnsetParameter (m_pDevice, Mesh_Entry.pInstance, "bone.matrix");
         anariSetParameter (m_pDevice, Mesh_Entry.pInstance, "bone.matrix", ANARI_ARRAY1D, &Mesh_Entry.pBoneArray);
         anariCommitParameters (m_pDevice, Mesh_Entry.pInstance);
      }
   }

   // Per-frame morph refresh: re-seat morph.weight when a draw's face weights
   // changed. Geometry stays put; Halogen calls setMorphWeights.
   if (S.bMorphGpu)
   {
      std::unordered_set<SCENE_STATE::MESH_MORPH_KEY, SCENE_STATE::MESH_MORPH_KEY_HASH> setMorphDirty;

      for (const MESH_DATA& Mesh_Data : aMesh_Data)
      {
         if (!Mesh_Data.pInstanceOwner  ||  Mesh_Data.uCount_Morph == 0  ||  !Mesh_Data.pfMorphWeight)
            continue;

         SCENE_STATE::MESH_MORPH_KEY Key;
         Key.pOwner  = Mesh_Data.pInstanceOwner;
         Key.nDrawIx = Mesh_Data.nDrawIx;
         auto it = S.mapMorph.find (Key);
         if (it != S.mapMorph.end ())
         {
            const size_t nFloat = it->second.uCount_Morph;
            if (it->second.aMorphComm.size () != nFloat
             ||  std::memcmp (it->second.aMorphComm.data (), Mesh_Data.pfMorphWeight, nFloat * sizeof (float)) != 0)
            {
               void* pDest = anariMapArray (m_pDevice, it->second.pMorphArray);
               if (pDest)
                  std::memcpy (pDest, Mesh_Data.pfMorphWeight, nFloat * sizeof (float));
               anariUnmapArray (m_pDevice, it->second.pMorphArray);
               it->second.aMorphComm.assign (Mesh_Data.pfMorphWeight, Mesh_Data.pfMorphWeight + nFloat);
               setMorphDirty.insert (Key);
            }
         }
      }

      for (SCENE_STATE::MESH_ENTRY& Mesh_Entry : S.aMesh_Entry)
      {
         if (!Mesh_Entry.pInstance  ||  !Mesh_Entry.pMorphArray  ||  !Mesh_Entry.pInstanceOwner)
            continue;

         SCENE_STATE::MESH_MORPH_KEY Key;
         Key.pOwner  = Mesh_Entry.pInstanceOwner;
         Key.nDrawIx = Mesh_Entry.nDrawIx;
         if (setMorphDirty.find (Key) != setMorphDirty.end ())
         {
            anariUnsetParameter (m_pDevice, Mesh_Entry.pInstance, "morph.weight");
            anariSetParameter (m_pDevice, Mesh_Entry.pInstance, "morph.weight", ANARI_ARRAY1D, &Mesh_Entry.pMorphArray);
            anariCommitParameters (m_pDevice, Mesh_Entry.pInstance);
         }
      }
   }

   // Placed (point / spot) lights change every frame -- their position moves
   // with any orbit they sit on and with each submit-origin snap, and the
   // star's intensity follows the camera's distance -- yet BuildScene only runs
   // on a light-COUNT change, freezing those values. Patch each positional light
   // in place here (no rebuild) so it stays glued to the geometry it lights.
   // S.aLight is laid out as [optional directional] ++ (point/spot in m_aLight
   // order), so the positional block starts at base = |aLight| - |m_aLight|
   // (m_aLight is point/spot only).
   bool bLightDirty = false;

   // Scene-global ambient and directional values (SetSceneLighting). The
   // directional, when present, is S.aLight[0].
   if (m_bLightingDirty)
   {
      RGB   rgbAmbient       = m_Ambient.rgbColor;
      float fAmbientRadiance = m_Ambient.fIntensity;
      anariSetParameter (m_pDevice, m_pRenderer, "ambientColor", ANARI_FLOAT32_VEC3, &rgbAmbient);
      anariSetParameter (m_pDevice, m_pRenderer, "ambientRadiance", ANARI_FLOAT32, &fAmbientRadiance);
      anariCommitParameters (m_pDevice, m_pRenderer);

      if (m_Directional.fIntensity > 0.0f  &&  S.aLight.size () > m_aLight.size ()  &&  S.aLight[0])
      {
         float afDirection[3] = { static_cast<float> (m_Directional.dv3Direction.dX), static_cast<float> (m_Directional.dv3Direction.dY), static_cast<float> (m_Directional.dv3Direction.dZ) };
         float fIrradiance    = m_Directional.fIntensity;
         anariSetParameter (m_pDevice, S.aLight[0], "direction", ANARI_FLOAT32_VEC3, afDirection);
         anariSetParameter (m_pDevice, S.aLight[0], "color", ANARI_FLOAT32_VEC3, &m_Directional.rgbColor);
         anariSetParameter (m_pDevice, S.aLight[0], "irradiance", ANARI_FLOAT32, &fIrradiance);
         anariCommitParameters (m_pDevice, S.aLight[0]);
         bLightDirty = true;
      }

      m_bLightingDirty = false;
   }

   if (S.aLight.size () >= m_aLight.size ())
   {
      size_t nBase = S.aLight.size () - m_aLight.size ();

      for (size_t i = 0; i < m_aLight.size (); i++)
      {
         const LIGHT_DATA& Light  = m_aLight[i];
         ANARILight        pLight = S.aLight[nBase + i];

         bool bSpot  = (Light.eType == LIGHT_DATA::kSPOT   ||  Light.eType == LIGHT_DATA::kSPOT__DEPRECATED);
         bool bPoint = (Light.eType == LIGHT_DATA::kPOINT  ||  Light.eType == LIGHT_DATA::kPOINT__DEPRECATED);

         if (!pLight  ||  (!bSpot  &&  !bPoint))
            continue;

         float afPosition[3] = { static_cast<float> (Light.dp3Position.dX), static_cast<float> (Light.dp3Position.dY), static_cast<float> (Light.dp3Position.dZ) };
         float fIntensity    = Light.fIntensity;
         anariSetParameter (m_pDevice, pLight, "position", ANARI_FLOAT32_VEC3, afPosition);
         anariSetParameter (m_pDevice, pLight, "intensity", ANARI_FLOAT32, &fIntensity);
         anariSetParameter (m_pDevice, pLight, "color", ANARI_FLOAT32_VEC3, &Light.rgbColor);

         if (Light.fRadius > 0.0f)
         {
            float fRadius = Light.fRadius;
            anariSetParameter (m_pDevice, pLight, "falloff", ANARI_FLOAT32, &fRadius);
         }

         // Global: bypass froxel culling so a far-placed light still lights the scene.
         bool bGlobal = Light.bGlobal;
         anariSetParameter (m_pDevice, pLight, "global", ANARI_BOOL, &bGlobal);

         if (bSpot)
         {
            float afDirection[3] = { static_cast<float> (Light.dv3Direction.dX), static_cast<float> (Light.dv3Direction.dY), static_cast<float> (Light.dv3Direction.dZ) };
            float fOpeningAngle  = Light.fOpeningAngle;
            float fFalloffAngle  = Light.fFalloffAngle;
            anariSetParameter (m_pDevice, pLight, "direction", ANARI_FLOAT32_VEC3, afDirection);
            anariSetParameter (m_pDevice, pLight, "openingAngle", ANARI_FLOAT32, &fOpeningAngle);
            anariSetParameter (m_pDevice, pLight, "falloffAngle", ANARI_FLOAT32, &fFalloffAngle);
         }

         anariCommitParameters (m_pDevice, pLight);
         bLightDirty = true;
      }
   }

   // Force one World::finalize so the moved transforms actually reach Filament.
   // helium's setParameter only bumps an object's parameter clock when the value
   // differs, so re-setting the same instance-array handle would be a no-op;
   // unset-then-set the identical handle to make the change register. The
   // anariCommitParameters(m_pWorld) already issued each frame in EndFrame then
   // runs exactly one finalize -- no geometry buffers are rebuilt.
   if (bTransformDirty  &&  S.pWorldInstanceArray)
   {
      anariUnsetParameter (m_pDevice, m_pWorld, "instance");
      anariSetParameter (m_pDevice, m_pWorld, "instance", ANARI_ARRAY1D, &S.pWorldInstanceArray);
   }

   // The light array is observed the same way -- re-seat the identical handle so
   // the re-committed positional lights reach Filament on the same finalize.
   if (bLightDirty  &&  S.pLightArray)
   {
      anariUnsetParameter (m_pDevice, m_pWorld, "light");
      anariSetParameter (m_pDevice, m_pWorld, "light", ANARI_ARRAY1D, &S.pLightArray);
   }
}


