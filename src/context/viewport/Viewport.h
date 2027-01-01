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

#ifndef SNEEZE_VIEWPORT_PRIVATE_H
#define SNEEZE_VIEWPORT_PRIVATE_H

#include "Types.h"
#include "gltf/Gltf.h"
#include "resource/Resource.h"
#include "Scene.h"

#include <unordered_map>
#include <memory>

struct UV_SPHERE
{
   std::vector<float>                                       aPositions;
   std::vector<float>                                       aNormals;
   std::vector<float>                                       aTexCoords;
   std::vector<uint32_t>                                    aIndices;
};

void GenerateUVSphere (UV_SPHERE& sphere, float dRadius, int nStacks, int nSlices, float dCenterX, float dCenterY, float dCenterZ);

// Centered unit cube spanning [-0.5, 0.5] on each axis, with per-face normals.
// Callers supply a world transform that maps this canonical cube to the target
// oriented box (dimensions and pivot are baked into that transform).
void GenerateUnitBox (UV_SPHERE& box);

// Flat annulus in the XY plane, centred on the origin, outer radius 1 and inner
// radius fInner, with +Z normals. u runs 0 at the inner edge to 1 at the outer
// edge, so a radial texture strip maps across the band. Callers scale it to
// the outer radius through the world transform.
void GenerateUnitRing (UV_SPHERE& ring, float fInner, int nSlices);

namespace SNEEZE
{
   // qwKey is the sphere's identity across frames (the emitting node), so the
   // renderer can keep, add and drop individual spheres instead of rebuilding
   // the scene whenever the set changes.
   struct SPHERE_DATA
   {
      uint64_t                                              qwKey           = 0;
      ECLIPS3::DPOINT3                                      dp3Position;
      ECLIPS3::FDIAGONAL3                                   fd3Radius;      // semi-axes along mOrient's axes
      RGB                                                   rgbColor;

      // The body's own orientation in the render frame (rotation only, unit
      // columns; identity = axis-aligned). A textured sphere's surface texture
      // is mapped to the unit sphere's local axes, so without this the texture
      // stays pinned to render-frame axes instead of turning with the body.
      ECLIPS3::FMATRIX44                                    mOrient         = { { 1.0f, 0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 0.0f, 1.0f } };

      const uint8_t*                                        pbTexturePixels = nullptr;
      DIM2                                                  dimTexture      = { 0, 0 };
      bool                                                  bEmissive       = false;
   };

   struct CURVE_POINT
   {
      ECLIPS3::DPOINT3                                      dp3Position;
      float                                                 fRadius;
   };

   // qwKey is the curve's identity across frames, unique among the submitted
   // curves (see SPHERE_DATA).
   struct CURVE_DATA
   {
      uint64_t                                              qwKey           = 0;
      std::vector<CURVE_POINT>                              aPoints;
      RGB                                                   rgbColor;
   };

#ifdef STARFIELD
   // The batched star field is switched off: STARFIELD is not defined, the
   // compositor submits no points, and stars in space are to return with the
   // shader work. The code is kept for reference until then.
   //
   // One point in the batched star field. Each point is self-luminous -- the
   // ENTIRE field is one ANARI sphere geometry with one scalar radius, so a
   // galaxy of thousands of stars costs a constant handful of GPU handles
   // instead of one geometry per point (which exhausts Filament's handle
   // pool). dp3Position is submit-relative metres; fRadius is sized by the
   // compositor to a constant on-screen angle.
   struct STARFIELD_POINT
   {
      ECLIPS3::DPOINT3                                      dp3Position;
      float                                                 fRadius;
      RGB                                                   rgbColor;
   };
#endif

   struct BOX_DATA
   {
      ECLIPS3::FMATRIX44                                    mWorld;                // column-major world transform (render space)
      RGB                                                   rgbColor;
   };

   // An in-scene UI panel: a textured, alpha-blended quad. The compositor bakes
   // the panel's world size into m16 (unit quad in the local XY plane, +Z
   // normal), so the renderer stays UI-agnostic -- it only sees a transform and
   // a pixel buffer, identical in spirit to a textured box.
   struct PANEL_DATA
   {
      ECLIPS3::FMATRIX44                                    mWorld;                    // column-major world transform (render space), size baked in
      const uint8_t*                                        pbPixels        = nullptr; // straight-alpha RGBA8, row-major, top-down
      DIM2                                                  dim             = { 0, 0 };
      uint32_t                                              nSerial         = 0;       // raster generation, engine-wide and unique (see Ui_Panel.cpp)
      uint64_t                                              qwObjectIx      = 0;       // composed OBJECTIX of the emitting node -- the panel's identity across frames
      uint8_t                                               bFilter         = 0;       // PANEL_PROPERTIES::eFILTER; unknown values mean mipmapped
   };

   // One drawable surface extracted from a loaded glTF/GLB: an indexed triangle
   // mesh or a 1px line list, with a baked world transform and a
   // metallic-roughness material. Line draws (eTopology kLINES) are forced
   // unlit; pfColor is COLOR_0 and multiplies the material color. Vertex
   // streams and optional decoded maps are borrowed pointers --
   // the caller owns the backing storage for the lifetime of the submission
   // (mirrors PANEL_DATA). Normals/texcoords/color/indices/texture may be absent.
   // Skinned draws also borrow JOINTS_0 / WEIGHTS_0 and a per-instance bone
   // palette (16 floats per bone, column-major). Pose changes update the palette
   // only; rest-pose positions stay put.
   struct MESH_MAP
   {
      const uint8_t*           pbPixels = nullptr;
      DIM2                     dim      = { 0, 0 };
      DEP::GLTF_TEXTURE::eWRAP  eWrapS   = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP  eWrapT   = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eFILTER eFilter = DEP::GLTF_TEXTURE::kLINEAR;
      int                      nTexCoord = 0;
      float                    aUvMatrix[9] = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
   };

   struct MESH_DATA
   {
      ECLIPS3::FMATRIX44                                    mWorld          = {};        // column-major world transform (render space)
      const float*                                          pfPosition      = nullptr;   // xyz triples (rest pose when skinned)
      const float*                                          pfNormal        = nullptr;   // xyz triples, or null
      const float*                                          pfTexCoord      = nullptr;   // uv pairs (TEXCOORD_0), or null
      const float*                                          pfTexCoord1     = nullptr;   // uv pairs (TEXCOORD_1), or null
      const float*                                          pfTangent       = nullptr;   // xyzw tangents, or null
      const float*                                          pfColor         = nullptr;   // rgba COLOR_0, or null
      const uint16_t*                                       puJoint         = nullptr;   // 4 indices per vertex, or null
      const float*                                          pfWeight        = nullptr;   // 4 weights per vertex, or null
      const float*                                          pfBoneMatrix    = nullptr;   // 16 floats per bone, or null
      const float*                                          pfMorphPosition = nullptr;   // target-major xyz deltas, or null
      const float*                                          pfMorphNormal   = nullptr;   // target-major xyz deltas, or null
      const float*                                          pfMorphTangent  = nullptr;   // target-major xyz deltas, or null
      const float*                                          pfMorphTexCoord = nullptr;   // target-major uv deltas, CPU fallback
      const float*                                          pfMorphTexCoord1 = nullptr;
      const float*                                          pfMorphColor    = nullptr;   // target-major rgba deltas, CPU fallback
      const float*                                          pfMorphWeight   = nullptr;   // one weight per target, or null
      uint32_t                                              uCount_Morph    = 0;
      uint32_t                                              uCount_Vertex   = 0;
      uint32_t                                              uCount_Index    = 0;         // total indices (multiple of 3, or of 2 for lines)
      DEP::GLTF_PRIMITIVE::eTOPOLOGY                        eTopology       = DEP::GLTF_PRIMITIVE::kTRIANGLES;
      uint32_t                                              uCount_Bone     = 0;
      int                                                   nSkin           = -1;        // index into the model's skins, -1 = rigid
      int                                                   nNode           = -1;        // glTF node that emitted this draw, -1 = none
      const uint32_t*                                       puIndex         = nullptr;
      RGBA                                                  rgbaBaseColor   = { 1.0f, 1.0f, 1.0f, 1.0f };
      float                                                 fMetallic       = 1.0f;
      float                                                 fRoughness      = 1.0f;
      RGB                                                   rgbEmissive     = { 0.0f, 0.0f, 0.0f };
      float                                                 fNormalScale    = 1.0f;
      float                                                 fOcclusionStrength = 1.0f;
      const uint8_t*                                        pbTexturePixels = nullptr;   // decoded RGBA8 (straight alpha), or null
      DIM2                                                  dimTexture      = { 0, 0 };
      DEP::GLTF_TEXTURE::eWRAP                              eTextureWrapS   = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP                              eTextureWrapT   = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eFILTER                            eTextureFilter  = DEP::GLTF_TEXTURE::kLINEAR;
      int                                                   nTextureTexCoord = 0;
      float                                                 aTextureUvMatrix[9] = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
      const uint8_t*                                        pbEmissivePixels = nullptr;  // decoded RGBA8 emissive map, or null
      DIM2                                                  dimEmissive     = { 0, 0 };
      DEP::GLTF_TEXTURE::eWRAP                              eEmissiveWrapS  = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eWRAP                              eEmissiveWrapT  = DEP::GLTF_TEXTURE::kREPEAT;
      DEP::GLTF_TEXTURE::eFILTER                            eEmissiveFilter = DEP::GLTF_TEXTURE::kLINEAR;
      int                                                   nEmissiveTexCoord = 0;
      float                                                 aEmissiveUvMatrix[9] = { 1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
      MESH_MAP                                              mapMetallicRoughness;
      MESH_MAP                                              mapNormal;
      MESH_MAP                                              mapOcclusion;
      bool                                                  bUnlit          = false;
      bool                                                  bDoubleSided    = false;     // glTF doubleSided
      DEP::GLTF_MATERIAL::eALPHA                            eAlpha          = DEP::GLTF_MATERIAL::kOPAQUE;
      float                                                 fAlphaCutoff    = 0.5f;
      // Stable per placed draw so SyncMeshes can instance the same vertex
      // buffers N times. pInstanceOwner is the scene NODE*; nDrawIx is the
      // slot in that node's GLTF_RENDER_MODEL::aMesh.
      const void*                                           pInstanceOwner  = nullptr;
      uint32_t                                              nDrawIx         = 0;
      float                                                 aBoundMin[3]    = { 0.0f, 0.0f, 0.0f };
      float                                                 aBoundMax[3]    = { 0.0f, 0.0f, 0.0f };
      bool                                                  bBound          = false;
      bool                                                  bTile           = false;     // 3D Tiles ground, admitted ahead of other meshes
   };

   // A draw the renderer draws. A rigid draw whose vertices all sit on one
   // point is not one: it shows nothing, and a renderer may refuse its empty
   // box. Streamed 3D tiles carry them.
   bool Mesh_IsDrawable (const MESH_DATA& Mesh_Data);

   // One cut prism in world metres, taken from a resident node's Cut and frame.
   struct CUT_PRISM
   {
      ECLIPS3::DMATRIX44 mWorld = {};
      NODE_CUT           Cut;
   };

   // Clipped copy of one tile draw. Mesh pointers refer into these vectors,
   // so a CUT_MESH must not be copied or moved after Bind.
   struct CUT_MESH
   {
      std::vector<float>    aPosition;
      std::vector<float>    aNormal;
      std::vector<float>    aTexCoord;
      std::vector<float>    aTexCoord1;
      std::vector<float>    aTangent;
      std::vector<float>    aColor;
      std::vector<uint32_t> aIndex;
      MESH_DATA             Mesh;
      bool                  bCut = false;

      void Bind ();
   };

   // Clips Src, placed by mWorld, against every prism. False when nothing
   // was removed, so the caller can keep the shared tile buffers.
   bool Cut_Mesh (const MESH_DATA& Src, const ECLIPS3::DMATRIX44& mWorld, const std::vector<CUT_PRISM>& aCut, CUT_MESH& Out);

   // Shape of the cuts, independent of where they sit. The tile pose relative
   // to each cut is compared separately, so a parent that turns does not
   // invalidate a clip whose hole stays fixed on that parent.
   uint64_t Cut_Key (const std::vector<CUT_PRISM>& aCut);
   void Cut_Relative (const ECLIPS3::DMATRIX44& mWorld, const std::vector<CUT_PRISM>& aCut, std::vector<ECLIPS3::DMATRIX44>& aRelative);
   bool Cut_Moved (const std::vector<ECLIPS3::DMATRIX44>& aWas, const std::vector<ECLIPS3::DMATRIX44>& aNow);

   // A loaded glTF model prepared for rendering. Owns all backing storage: the
   // source CPU model (vertex/index/material/skin data) and the decoded textures.
   // Unlit primitives flip UV V in place (glTF V=0-at-top -> Filament default
   // flipUV); physicallyBased keeps glTF UVs because that .mat is compiled with
   // flipUV false. Same-material primitives on one mesh are concatenated
   // before emit (one surface per material in that mesh). Skinned same-material
   // primitives on different meshes are concatenated after emit (joint space is
   // shared; rigid instancing is not). aMesh is the flattened, renderer-ready
   // draw list -- one MESH_DATA per remaining primitive, with the node hierarchy
   // baked into each mWorld transform for rigid meshes. Skinned primitives keep
   // rest-pose positions plus JOINTS_0 /
   // WEIGHTS_0; mWorld is only the Y-up conversion (glTF ignores the mesh-node
   // transform). Bind-pose bone palettes live in aBonePalette (one per skin).
   // Authored rest local transforms live in aRest (one per node), filled at
   // build from TRS so pose can reset without recopying the child index tree.
   // GPU skinning in Halogen applies those palettes per instance; a pose change
   // updates bone.matrix without rewriting vertex buffers. Rigid TRS clips pose
   // by rewriting per-NODE draw worlds (mConvert * posed node global), not the
   // shared aMesh rest transforms. Each MESH_DATA holds
   // borrowed pointers into model / aTexturePixel / aMaterialEmissivePixel / aBonePalette / aMerged, so a
   // GLTF_RENDER_MODEL must outlive any frame that submits aMesh to the renderer.
   // RESOURCE_MANAGER shares one model across nodes whose files match.
   // Per-instance palettes, posed rigid worlds, and a working node tree live
   // on the NODE.
   struct GLTF_RENDER_MODEL
   {
      DEP::GLTF_MODEL                                       model;
      std::vector<std::vector<uint8_t>>                     aTexturePixel;                          // decoded RGBA8, one per source texture
      std::vector<int>                                      aTextureWidth;
      std::vector<int>                                      aTextureHeight;
      std::vector<std::vector<uint8_t>>                     aMaterialPixel;                         // unused (factors stay uniforms)
      std::vector<std::vector<uint8_t>>                     aMaterialEmissivePixel;                 // unused (factors stay uniforms)
      std::vector<std::vector<float>>                       aBonePalette;                           // 16 floats per bone, one vector per skin
      std::vector<ECLIPS3::DMATRIX44>                       aRest;                                  // authored rest local transform, one per node
      ECLIPS3::DMATRIX44                                    mConvert        = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0, } }; // placement * Y-up Rx(+90)
      struct MESH_STREAM
      {
         std::vector<float>                                 aPosition;
         std::vector<float>                                 aNormal;
         std::vector<float>                                 aTexCoord;
         std::vector<float>                                 aTexCoord1;
         std::vector<float>                                 aTangent;
         std::vector<uint16_t>                              aJoint;
         std::vector<float>                                 aWeight;
         std::vector<uint32_t>                              aIndex;
      };
      std::vector<MESH_STREAM>                              aMerged;                                // concatenated skinned draws; aMesh borrows these

      // One node's morphed copy of a primitive. aMesh borrows its streams, so
      // the copy lives as long as the render model. Two nodes with the same
      // mesh, primitive and weights share one.
      struct MORPH_BAKE
      {
         int                                nMesh = -1;
         int                                nPrim = -1;
         std::vector<float>                 aWeight;
         std::unique_ptr<DEP::GLTF_PRIMITIVE> pPrim;
      };

      std::vector<MORPH_BAKE>                               aMorphBake;  // CPU fallback only

      // Packed rest morphs for one draw. aMesh borrows these streams. Weights
      // start as the node or mesh defaults; the NODE copies them so two
      // instances can change independently.
      struct MORPH_DRAW
      {
         std::vector<float>       aPosition;
         std::vector<float>       aNormal;
         std::vector<float>       aTangent;
         std::vector<float>       aTexCoord;
         std::vector<float>       aTexCoord1;
         std::vector<float>       aColor;
         std::vector<float>       aWeight;
         std::vector<std::string> aTargetName;
         uint32_t                 nTarget = 0;
      };

      std::vector<MORPH_DRAW>                               aMorphDraw;

      // A glTF 2.1 external asset instantiated under one node. sUrl is resolved
      // by the compositor. mInstance places the child's already-converted
      // meshes (it undoes one Y-up conversion, so the child's own conversion
      // is the only one). dp3Center/dRadius are the node's bounding sphere in
      // this model's space, after the Y-up conversion. Packaged (bufferView)
      // assets are built into aPackaged and their draws are already in aMesh.
      struct GLTF_EXTERNAL_DRAW
      {
         std::string        sUrl;
         ECLIPS3::DMATRIX44 mInstance = {};
         bool               bVolume   = false;
         ECLIPS3::DPOINT3   dp3Center = { 0.0, 0.0, 0.0 };
         double             dRadius   = 0.0;
      };

      std::vector<GLTF_EXTERNAL_DRAW>                       aExternal;
      std::vector<std::unique_ptr<GLTF_RENDER_MODEL>>       aPackaged;
      std::vector<MESH_DATA>                                aMesh;                                  // renderer-ready draw list
      ECLIPS3::DPOINT3                                      dp3Center       = { 0.0, 0.0, 0.0 };    // model-space AABB center (post-placement)
      double                                                dRadius         = 0.0;                  // bounding-sphere radius about dp3Center
   };

   // Flattens the selected scene's node hierarchy (each node composed under
   // matPlacement), decodes base-color and emissive textures to RGBA8, merges same-material
   // primitives within each mesh and skinned same-material primitives across
   // meshes, resolves materials, computes bounds, and fills out with a
   // renderer-ready draw list. Takes ownership of model. Returns true when at
   // least one drawable primitive was produced.
   // pExternal holds the uri files the model's packaged children alias; it is
   // read during the call only.
   bool Gltf_Render_Model_Build (DEP::GLTF_MODEL model, const ECLIPS3::DMATRIX44& matPlacement, GLTF_RENDER_MODEL& out, const DEP::GLTF_EXTERNAL_MAP* pExternal = nullptr);

   // A lit 3D Tiles mesh sits on a body: its authored or flat triangle normals
   // facet the ground and turn skirt triangles into dark wedges. When the
   // placed centre is more than 100 km from the origin, every triangle vertex
   // normal becomes the direction from the origin through that vertex, in the
   // draw's own space, so the light agrees across triangles, skirts and tile edges.
   void Gltf_Tile_Normals (GLTF_RENDER_MODEL& Model);

   // Samples clip nClip at time dTime (seconds, not wrapped here), reapplies
   // VRMC_node_constraint, and writes one packed palette per skin into aPalette.
   // Rigid draws also write posed worlds into pMeshWorld (one FMATRIX44 per aMesh
   // entry = mConvert * posed node global) when pMeshWorld is non-null. Does not
   // mutate render.model or render.aMesh. aNode is a persistent workspace:
   // children are copied when its size disagrees with the model, then only TRS
   // is reset each call. The 4-argument overloads allocate a scratch tree.
   // Returns false when the clip is missing and the model has no skins.
   bool Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, uint32_t nClip, double dTime, std::vector<std::vector<float>>& aPalette);
   bool Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, const DEP::GLTF_ANIMATION& anim, double dTime, std::vector<std::vector<float>>& aPalette);
   bool Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, const DEP::GLTF_ANIMATION& anim, double dTime, std::vector<DEP::GLTF_NODE>& aNode, std::vector<std::vector<float>>& aPalette, std::vector<ECLIPS3::FMATRIX44>* pMeshWorld = nullptr);

   // Retarget clip 0 of a VRMA (VRMC_vrm_animation) onto modelDst's humanoid
   // nodes. Rotation uses the spec rest-pose sandwich; hips translation is
   // scaled by dest/src rest hips height. Expressions and lookAt are skipped.
   // animOut node indices refer to modelDst. Returns false when nothing mapped.
   bool Gltf_Vrma_Retarget (const DEP::GLTF_MODEL& modelSrc, const DEP::GLTF_MODEL& modelDst, DEP::GLTF_ANIMATION& animOut);

   struct CAMERA_DATA
   {
      ECLIPS3::DPOINT3                                      dp3Position;
      ECLIPS3::DVECTOR3                                     dv3Direction;
      ECLIPS3::DVECTOR3                                     dv3Up;
      float                                                 fFovY;
      float                                                 fAspect;
      float                                                 fNear;
      float                                                 fFar;
   };

   struct LIGHT_DATA
   {
      enum eTYPE
      {
         kNONE              = 0,
         kPOINT             = 1,
         kSPOT              = 2,
         kPOINT__DEPRECATED = 3,
         kSPOT__DEPRECATED  = 4
      };

      int                                                   eType           = kPOINT;
      ECLIPS3::DPOINT3                                      dp3Position     = { 0.0, 0.0,  0.0 };     // point / spot world position
      ECLIPS3::DVECTOR3                                     dv3Direction    = { 0.0, 0.0, -1.0 };     // directional travel / spot aim (world, unit)
      RGB                                                   rgbColor        = { 1.0f, 1.0f, 0.95f };
      float                                                 fIntensity      = 4.0f;                   // point/spot intensity, ambient radiance, directional irradiance
      float                                                 fOpeningAngle   = 0.0f;                   // spot cone opening, radians (full half-angle)
      float                                                 fFalloffAngle   = 0.0f;                   // spot cone penumbra, radians
      float                                                 fRadius         = 0.0f;                   // point/spot influence radius (metres); sizes the shadow-map far plane. 0 = let the device pick
      bool                                                  bGlobal         = false;                 // bypass froxel culling: evaluate on every fragment (stars, far-placed lights)
   };

   class VIEWPORT::RENDERER
   {
   public:
      class ANARI;

      virtual ~RENDERER () = default;

      virtual void SetNativeWindow (void* pHandle) { (void) pHandle; }
      virtual bool IsRenderingToNativeSurface () const { return false; }

      virtual bool Initialize (int nWidth, int nHeight) = 0;
      virtual void Resize (int nWidth, int nHeight) = 0;

      virtual void SetCamera     (const CAMERA_DATA& pCamera) = 0;
      virtual void SetBackground (float dRed, float dGreen, float dBlue, float dAlpha) { (void) dRed; (void) dGreen; (void) dBlue; (void) dAlpha; }
      virtual void SetLights        (const std::vector<LIGHT_DATA>& aLight_Data) { (void) aLight_Data; }
      virtual void SetSceneLighting (const SCENE_LIGHT& Ambient, const SCENE_LIGHT& Directional) { (void) Ambient; (void) Directional; }
      virtual void BeginFrame    () = 0;
      virtual void SubmitSpheres (const std::vector<SPHERE_DATA>& aSphere_Data) = 0;
      virtual void SubmitCurves  (const std::vector<CURVE_DATA>&  aCurve_Data)  = 0;
#ifdef STARFIELD
      virtual void SubmitStarfield (const std::vector<STARFIELD_POINT>& aStarfield_Data) = 0;
#endif
      // Boxes are kept for later use (nothing submits one today; see BOX_BUILD).
      virtual void SubmitBoxes   (const std::vector<BOX_DATA>&    aBox_Data)   { (void) aBox_Data; }
      virtual void BoundingBoxOverlay (bool bEnable) { (void) bEnable; }
      virtual void SubmitPanels  (const std::vector<PANEL_DATA>&  aPanel_Data) { (void) aPanel_Data; }
      virtual void SubmitMeshes  (const std::vector<MESH_DATA>&   aMesh_Data)  { (void) aMesh_Data; }
      // Drawn over the scene by the frames that follow; nullptr draws none.
      virtual void Hud           (HUD* pHud) { (void) pHud; }
      virtual void LoadElapsed   (double dSeconds) { (void) dSeconds; }
      virtual void DisplayElapsed (double dSeconds) { (void) dSeconds; }
      virtual bool Mesh_Streaming () const { return false; }
      // A rigid draw (owner and draw index, as submitted) the renderer has
      // admitted and is drawing.
      virtual bool Mesh_Shown (const void* pOwner, uint32_t nDrawIx) const { (void) pOwner; (void) nDrawIx; return true; }
      virtual void EndFrame () = 0;

      // Forces a full scene rebuild on the next frame (e.g. after a scene swap).
      virtual void InvalidateScene () {}

      // Lets go of everything the scene submitted, and draws nothing: what is on
      // the window stays there. The next frame starts a scene from scratch.
      virtual void Scene_Release () = 0;

      virtual const uint32_t* GetFrameBuffer () const = 0;
      virtual int GetWidth () const = 0;
      virtual int GetHeight () const = 0;
      virtual int SubmittedSpheres () const { return 0; }
      virtual int SubmittedCurves () const { return 0; }
      virtual int SubmittedMeshes () const { return 0; }

      virtual double GetLastSubmitSeconds () const { return 0.0; }
      virtual double GetLastRenderSeconds () const { return 0.0; }
      // GPU time of the newest frame the GPU has finished, 0 when unknown.
      virtual double GetLastGpuSeconds    () const { return 0.0; }
      virtual bool   LastPresented        () const { return true; }
   };

   // Persistent compositor state (forward-declared on VIEWPORT in the public
   // header). JOB_COMPOSITOR is destroyed on VIEWPORT::Deactivate and recreated
   // on Activate, so state held on the job would reset on every tab switch: the
   // compositor would mistake the reactivation for a fresh scene load and
   // re-run its one-shot camera placement. The SCENE and the camera VIEW both
   // survive a tab switch, so the state that describes them must too. Held
   // here, a recreated job inherits the framing latch, scene-swap latch, last
   // reach, and learned extents, so a reactivation leaves the camera exactly
   // where the user left it. A real scene load (new SCENE object on navigate /
   // F5) still resets it, because m_pScene_Last then differs from the live
   // scene.
   //
   // The trail and surface caches let an orbit trail or a body's guides be
   // re-emitted unchanged from frame to frame, and rebuilt only once the drawn
   // result would be visibly stale. Entries are keyed like the renderer's
   // (see SPHERE_DATA) and dropped the first frame their node is not traversed.
   struct VIEWPORT::COMPOSITOR_STATE
   {
      // One orbit trail as last built. Points are world metres; the rest is the
      // state the build saw, against which the live state is measured.
      struct TRAIL_CACHE
      {
         uint64_t                          nFrame                = 0;        // last frame the trail's node was traversed
         bool                              bBuilt                = false;
         std::vector<CURVE_POINT>          aPoints;                          // metres; fRadius in metres
         ECLIPS3::DPOINT3                  dp3Origin             = { 0.0, 0.0, 0.0 };   // parent frame origin, metres
         ECLIPS3::DVECTOR3                 dv3Head               = { 0.0, 0.0, 0.0 };   // body position relative to dp3Origin, metres
         ECLIPS3::DMATRIX33                dm33Basis             = {};       // parent frame rotation (upper 3x3 over its scale)
         double                            dReach                = 0.0;      // farthest trail point from dp3Origin, metres
         ECLIPS3::DPOINT3                  dp3Eye                = { 0.0, 0.0, 0.0 };   // camera position the build saw, metres
         double                            dEyeNear              = 0.0;      // nearest trail point to dp3Eye, metres
         double                            dFactor               = 0.0;      // spread factor on the orbit points
         double                            dScreenFrac           = 0.0;      // tube radius as a fraction of camera distance
         double                            dTrailLength          = 0.0;      // share of a full orbit it covers
      };

      // One surface or system: the pixel-gate latches for its sphere and guides,
      // and the guides as last built. Guide points are world metres.
      struct SURFACE_CACHE
      {
         uint64_t                          nFrame                = 0;        // last frame the node was traversed
         bool                              bSphere               = false;    // sphere drawn (pixel-gate latch; a star always is)
         bool                              bGuide                = false;    // guides drawn (pixel-gate latch)
         std::vector<CURVE_DATA>           aGuide;                           // metres
         ECLIPS3::DPOINT3                  dp3Center             = { 0.0, 0.0, 0.0 };   // metres
         ECLIPS3::DVECTOR3                 adv3Axis[4]           = {};       // X, Y, Z and barycenter directions
         double                            dReach                = 0.0;      // how far the guides reach from the centre, metres
         ECLIPS3::DPOINT3                  dp3Eye                = { 0.0, 0.0, 0.0 };   // camera at build, metres
         double                            dNear                 = 0.0;      // guides' nearest distance to the camera at build, metres
         double                            dScreenFrac           = 0.0;      // tube radius as a fraction of camera distance at build
      };

      // One ring: its unit geometry (see GenerateUnitRing), rebuilt only when
      // the inner/outer ratio changes, and the mesh it is submitted as. The
      // ring's size and frame ride in the submitted transform, so nothing here
      // depends on the camera or the frame.
      struct RING_CACHE
      {
         uint64_t                          nFrame                = 0;        // last frame the ring's node was traversed
         float                             fInner                = 0.0f;     // inner radius over outer radius
         UV_SPHERE                         Geometry;
         MESH_DATA                         Mesh_Data;
      };

      // One body label: its name drawn into straight-alpha RGBA8 pixels (top
      // row first) at full strength, and the copy submitted at its fade. A new
      // fade rewrites the copy in place under a new serial.
      struct LABEL_CACHE
      {
         uint64_t                          nFrame                = 0;        // last frame the label was gathered
         std::string                       sName;                            // the name aPixel holds; empty = not yet drawn
         std::vector<uint8_t>              aPixel;
         std::vector<uint8_t>              aPixel_Fade;
         DIM2                              dim                   = { 0, 0 };
         int                               nFade                 = -1;       // fade step aPixel_Fade holds, -1 = none
         uint32_t                          nSerial               = 0;
      };

      double                               m_dReach              = 0.0;      // scene reach last frame, metres
      bool                                 m_bFramed             = false;    // camera placed once for this scene

      // Submitted positions are relative to this point (see Submit_Origin): the
      // eye as of its last snap, in the frame m_pOrigin_Frame names.
      ECLIPS3::DPOINT3                     m_dp3Origin_Submit    = { 0.0, 0.0, 0.0 };   // metres
      const NODE*                          m_pOrigin_Frame       = nullptr;  // compared, never dereferenced
      bool                                 m_bOrigin_Submit      = false;    // origin set

      // The SCENE object seen last frame. A new SCENE pointer means the tree was
      // torn down and rebuilt (initial load or F5/URL navigation), which re-arms
      // one-shot camera placement -- distinct from an incidental
      // Scene_Invalidate, which only means "a body streamed in, rebuild the
      // renderer scene."
      SCENE*                               m_pScene_Last         = nullptr;

      // Which way is up (see View_Up in Compositor.cpp): last frame's region
      // and the node whose axes gave its up, so a new source within one body
      // can be told from a crossing. Compared, never dereferenced; null after
      // a placement. m_dv3Up_Target is the up the view was turning toward
      // last frame (WORLD axes): while the eye is still, up turns only as far
      // as that has moved since (see Up_Limit).
      const NODE*                          m_pUp_Region          = nullptr;
      const NODE*                          m_pUp_Source          = nullptr;
      ECLIPS3::DVECTOR3                    m_dv3Up_Target        = { 0.0, 0.0, 1.0 };

      // Inside a body the eye rides it: the root it rode last frame and that
      // node's world rotation then (unit columns), so the next frame can turn
      // the eye (and an up that the root gives) by how far it has turned since.
      // m_pRide_Node is compared, never dereferenced; null = not riding.
      const NODE*                          m_pRide_Node          = nullptr;
      ECLIPS3::DMATRIX33                   m_dm33Ride            = {};

      uint64_t                             m_nFrame              = 0;

      // Terrestrial cull ratio for this tab (see Cull_Terrestrial_Adjust).
      // 0 means the next frame starts it at TERRESTRIAL_LOAD_ANGULAR_RATIO.
      double                               m_dCull_Terrestrial   = 0.0;

      // Tile screen-space error cutoff for this tab (see Tile_Sse_Adjust),
      // and the bytes of the tiles this frame's selection asks for, which
      // drive it. 0 means the next frame starts it at TILESET_SSE_MAX.
      double                               m_dTile_Sse           = 0.0;
      size_t                               m_nTile_Bytes_Select  = 0;

      std::unordered_map<uint64_t, double>        m_mapExtent;
      std::unordered_map<uint64_t, TRAIL_CACHE>   m_mapTrail;
      std::unordered_map<uint64_t, SURFACE_CACHE> m_mapSurface;
      std::unordered_map<uint64_t, RING_CACHE>    m_mapRing;
      std::unordered_map<uint64_t, LABEL_CACHE>   m_mapLabel;

      // The resources this viewport draws, one hold per node and slot (slot 0
      // the node's resource, 1 its VRMA animation, 2 the animation retargeted
      // onto its model), keyed like the renderer's. A hold not asked for in a
      // frame is released at the end of that frame, after its last submit.
      // m_mapHold_Tile holds each 3D Tiles content URL of a tileset node,
      // with the renderer slot of each of its meshes and when the selection
      // last asked for it, and when it was last drawn. A loading one not asked
      // for is released TILESET_HOLD_KEEP_SEC later; loaded ones not drawn are kept up to
      // TILESET_HOLD_SPARE per node, oldest released first, and spare holds
      // are also released while tile models exceed TILESET_MEMORY_MAX_MB.
      // Nodes are compared, never dereferenced.
      // nFrameDrawn and mDrawn are the last frame this tile was selected and
      // its transform relative to the tileset node. A replaced tile stays up a
      // few frames, lowered, and mDrawn is composed with the node's current
      // world matrix so a turning or rescaled parent does not leave it behind.
      struct TILE_HOLD
      {
         RESOURCE_HOLD                         Hold;
         std::vector<uint32_t>                 aDrawIx;
         std::chrono::steady_clock::time_point tpAsked;
         uint64_t                              nFrameDrawn  = 0;
         uint64_t                              nFrameSelected = 0;   // first frame of the current run as the selection
         ECLIPS3::DMATRIX44                    mDrawn       = {};
         bool                                  bDrawnZUp    = false;
         uint64_t                              qwCut        = 0;
         std::vector<ECLIPS3::DMATRIX44>       aCutRel;
         std::vector<std::unique_ptr<CUT_MESH>> aCut;
      };

      std::unordered_map<uint64_t, RESOURCE_HOLD>                                    m_mapHold;
      std::unordered_map<const NODE*, std::unordered_map<std::string, TILE_HOLD>>   m_mapHold_Tile;
      // One hold per scene node per external-asset URL. Released the frame it
      // was not asked for, same as m_mapHold. Nodes are compared, never dereferenced.
      std::unordered_map<const NODE*, std::unordered_map<std::string, RESOURCE_HOLD>> m_mapHold_External;
      uint32_t                                                                       m_nTileDraw_Next = 1;
      // Tiles already on screen a cut may still clip this frame
      // (TILESET_CUT_PER_FRAME), refilled the first time one asks in a frame.
      uint64_t                                                                       m_nFrame_Cut     = 0;
      uint32_t                                                                       m_nCut_Left      = 0;
      // Per tileset node, the last frame every tile it selected was on screen.
      // A tile replaced before then has been covered and lingers no longer
      // than TILESET_LINGER_FRAMES. Dropped with the node's m_mapHold_Tile.
      std::unordered_map<const NODE*, uint64_t>                                      m_mapTile_Shown;
   };
}

#endif // SNEEZE_VIEWPORT_PRIVATE_H
