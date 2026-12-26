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

#ifndef SNEEZE_GLTF_H
#define SNEEZE_GLTF_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Types.h"

namespace SNEEZE
{
   class ENGINE;

   namespace DEP
   {
      // A single drawable surface within a mesh. Triangles, triangle strips,
      // triangle fans (the last two become a triangle list) and the three
      // glTF line modes are loaded. LINE_STRIP and LINE_LOOP are stored as a
      // line list (index pairs): Filament has no line loop, and a 1px line has
      // no join, so the closed edge is just one more segment. Points and
      // Draco-compressed lines, strips and fans are not loaded.
      // Morph targets are stored as deltas and applied when the model is built
      // into draws, at the node's weights or, when it has none, the mesh's
      // default weights. The sum covers position, normal, tangent xyz,
      // texcoord and color. The weights are not animated. Targets no node
      // draws with a nonzero weight are dropped at load.
      // Vertex streams are flat and renderer-ready: positions/normals are
      // x,y,z triples, texcoords are u,v pairs, COLOR_0 is rgba, indices are
      // 32-bit. aBoundMin/Max is the position AABB (model space) when bBound
      // is true. A triangle primitive with no normals gets flat ones (its
      // vertices are split per triangle). Texcoords and color may be empty
      // when the source primitive omits them. aJoint / aWeight are JOINTS_0 / WEIGHTS_0
      // (4 influences per vertex) when the primitive is skinned; both empty
      // means a rigid mesh. Lines are not skinned.
      struct GLTF_PRIMITIVE
      {
         enum eTOPOLOGY
         {
            kTRIANGLES = 0,
            kLINES     = 1,
         };

         std::vector<float>    aPosition;
         std::vector<float>    aNormal;
         std::vector<float>    aTexCoord;
         std::vector<float>    aTexCoord1;      // TEXCOORD_1, or empty
         std::vector<float>    aTangent;        // xyzw TANGENT, or empty
         std::vector<float>    aColor;          // COLOR_0 rgba, or empty
         std::vector<uint32_t> aIndex;
         std::vector<uint16_t> aJoint;            // 4 indices per vertex, or empty
         std::vector<float>    aWeight;           // 4 weights per vertex, or empty
         // Mouth blend-shape deltas (A/I/U/E/O and the same aliases OpenNexus uses).
         // nSlot: 0 aa, 1 ih, 2 ee, 3 oh, 4 ou. fBind is the VRM bind weight in 0..1.
         // aDelta is xyz per vertex, same length as aPosition. aPositionRest is the
         // unmodified POSITION stream so lip sync can rewrite aPosition in place.
         struct GLTF_VISEME
         {
            int                nSlot  = 0;
            float              fBind  = 1.0f;
            std::vector<float> aDelta;
         };
         std::vector<GLTF_VISEME> aViseme;
         std::vector<float>       aPositionRest;
         int                   nMaterial = -1;   // index into GLTF_MODEL::aMaterial, -1 = none
         eTOPOLOGY             eTopology  = kTRIANGLES;
         float                 aBoundMin[3] = { 0.0f, 0.0f, 0.0f };
         float                 aBoundMax[3] = { 0.0f, 0.0f, 0.0f };
         bool                  bBound       = false;
         bool                  bFlatNormal  = false;  // no authored NORMAL; generated after morph weights

         // One morph target's deltas, present only for attributes the base
         // primitive has. aTangent is vec3 (the tangent's xyz; its w is not
         // morphed). aColor is vec4, with a zero alpha delta when the accessor
         // was vec3. Weights are applied per node, not here.
         struct MORPH
         {
            std::vector<float> aPosition;
            std::vector<float> aNormal;
            std::vector<float> aTangent;
            std::vector<float> aTexCoord;
            std::vector<float> aTexCoord1;
            std::vector<float> aColor;
         };

         std::vector<MORPH> aMorph;
      };

      // Metallic-roughness PBR factors plus texture references (base color,
      // emissive, metallic-roughness, normal, occlusion). emissive[] is
      // emissiveFactor * KHR emissiveStrength.
      // bUnlit is KHR_materials_unlit only. VRMC_materials_mtoon is a lit
      // dielectric (UniVRM also stamps KHR unlit as a naive-viewer fallback;
      // a VRM loader must ignore that and keep lighting).
      // eAlpha is glTF alphaMode. MASK uses dAlphaCutoff (glTF default 0.5).
      // bDoubleSided is glTF doubleSided (default false).
      // Per-slot texCoord index plus KHR_texture_transform (identity when unset).
      // dTransmission is KHR_materials_transmission transmissionFactor (0 = opaque).
      struct GLTF_UVX
      {
         int   nTexCoord  = 0;
         float dOffset[2] = { 0.0f, 0.0f, };
         float dRotation   = 0.0f;
         float dScale[2]  = { 1.0f, 1.0f, };
      };

      struct GLTF_MATERIAL
      {
         enum eALPHA
         {
            kOPAQUE = 0,
            kMASK   = 1,
            kBLEND  = 2,
         };

         float  baseColor[4]      = { 1.0f, 1.0f, 1.0f, 1.0f, };
         float  dMetallic         = 1.0f;
         float  dRoughness        = 1.0f;
         float  emissive[3]       = { 0.0f, 0.0f, 0.0f, };   // emissiveFactor * emissiveStrength
         float  shadeColor[3]     = { 1.0f, 1.0f, 1.0f, };   // VRMC_materials_mtoon shadeColorFactor
         int    nBaseColorTexture = -1;           // index into GLTF_MODEL::aTexture, -1 = none
         int    nEmissiveTexture  = -1;           // index into GLTF_MODEL::aTexture, -1 = none
         int    nMetallicRoughnessTexture = -1;
         int    nNormalTexture    = -1;
         int    nOcclusionTexture = -1;
         float  dNormalScale      = 1.0f;
         float  dOcclusionStrength = 1.0f;
         float  dTransmission     = 0.0f;        // KHR_materials_transmission
         GLTF_UVX uvBaseColor;
         GLTF_UVX uvEmissive;
         GLTF_UVX uvMetallicRoughness;
         GLTF_UVX uvNormal;
         GLTF_UVX uvOcclusion;
         bool   bUnlit            = false;
         bool   bDoubleSided      = false;        // glTF doubleSided
         eALPHA eAlpha            = kOPAQUE;
         float  dAlphaCutoff      = 0.5f;
      };

      // One VRMC_node_constraint on a destination node. Rotation and roll copy
      // a delta from rest (no-op at bind). Aim orients nAxis at nSource in
      // world space and does change the bind pose.
      struct GLTF_CONSTRAINT
      {
         enum eKIND
         {
            kNONE     = 0,
            kROTATION = 1,
            kAIM      = 2,
            kROLL     = 3,
         };

         int    nNode   = -1;                     // destination node index
         int    nSource = -1;
         eKIND  eKind   = kNONE;
         int    nAxis   = 0;                      // aim: 0=+X .. 5=-Z; roll: 0=X, 1=Y, 2=Z
         double dWeight = 1.0;
      };

      // Raw encoded image bytes (PNG/JPEG/...) as embedded in the glTF. Decoding
      // to RGBA8 happens later, at the renderer layer, via SNEEZE::IMAGE::Decode.
      struct GLTF_TEXTURE
      {
         enum eWRAP
         {
            kREPEAT = 0,
            kCLAMP  = 1,
            kMIRROR = 2,
         };

         enum eFILTER
         {
            kNEAREST = 0,
            kLINEAR  = 1,
         };

         std::vector<uint8_t> aEncoded;
         eWRAP                eWrapS = kREPEAT;   // glTF sampler wrapS, default REPEAT
         eWRAP                eWrapT = kREPEAT;
         eFILTER              eMag   = kLINEAR;  // glTF magFilter, default LINEAR
         eFILTER              eMin   = kLINEAR;  // mipmap min-filters collapse to LINEAR
      };

      struct GLTF_MESH
      {
         std::vector<GLTF_PRIMITIVE> aPrimitive;
         std::vector<float>          aWeight;     // default morph weights; a node may override them
      };

      // A node in the glTF hierarchy. transform is the node's local transform
      // (column-major, translation in adElement[12..14]); children compose under it.
      struct GLTF_NODE
      {
         ECLIPS3::DMATRIX44  transform = {};
         ECLIPS3::DPOINT3    dp3Translation = { 0.0, 0.0, 0.0, };        // authored rest TRS
         ECLIPS3::DQUAT4     dq4Rotation    = { 0.0, 0.0, 0.0, 1.0, };
         ECLIPS3::DDIAGONAL3 dd3Scale       = { 1.0, 1.0, 1.0, };
         int                 nMesh     = -1;         // index into GLTF_MODEL::aMesh, -1 = none
         int                 nSkin     = -1;         // index into GLTF_MODEL::aSkin, -1 = none
         int                 nCamera   = -1;         // index into GLTF_MODEL::aCamera, -1 = none
         int                 nExternalAsset = -1;    // index into GLTF_MODEL::aExternalAsset, -1 = none
         bool                bVisible  = true;       // node.visible or KHR_node_visibility; false hides the node and its subtree
         bool                bVolume   = false;      // an authored bounding volume reduced to one sphere
         ECLIPS3::DPOINT3    dp3VolumeCenter = { 0.0, 0.0, 0.0, };   // node-local, the volume's TRS applied
         double              dVolumeRadius = 0.0;
         std::vector<int>    aChild;
         std::vector<float>  aWeight;              // overrides the mesh's morph weights when non-empty
      };

      // One glTF camera. A perspective camera with bZFar false has an infinite
      // far plane. Cameras are recorded only; nothing aims the view at one.
      struct GLTF_CAMERA
      {
         std::string sName;
         bool        bPerspective = true;
         bool        bZFar        = false;   // perspective: false means infinite
         double      dYFov        = 0.0;     // perspective, radians
         double      dAspect      = 0.0;     // perspective, 0 when the asset omits it
         double      dZNear       = 0.0;
         double      dZFar        = 0.0;
         double      dXMag        = 0.0;     // orthographic
         double      dYMag        = 0.0;
      };

      // One scene: a name and its root node indices.
      struct GLTF_SCENE
      {
         std::string      sName;
         std::vector<int> aRoot;
      };

      // One glTF animation channel (node TRS). Animation morph weights are not loaded.
      // Viseme blend shapes are stored on GLTF_PRIMITIVE::aViseme.
      struct GLTF_CHANNEL
      {
         enum ePATH
         {
            kTRANSLATION = 1,
            kROTATION    = 2,
            kSCALE       = 3,
         };

         enum eINTERP
         {
            kLINEAR = 0,
            kSTEP   = 1,
            kCUBIC  = 2,
         };

         int               nNode   = -1;
         ePATH             ePath   = kTRANSLATION;
         eINTERP           eInterp = kLINEAR;
         std::vector<float> aTime;
         std::vector<float> aValue;               // 3 floats/key (T/S) or 4 (R); cubic stores 3x that
      };

      struct GLTF_ANIMATION
      {
         std::string               sName;
         double                    dDuration = 0.0;
         std::vector<GLTF_CHANNEL> aChannel;
      };

      // One VRMC_vrm / VRMC_vrm_animation humanoid bone: the VRM bone name
      // (hips, leftUpperArm, ...) and the glTF node it maps to.
      struct GLTF_HUMANOID
      {
         std::string sName;
         int         nNode = -1;
      };

      // A glTF skin: joint node indices and matching inverse-bind matrices
      // (identity when the accessor is omitted). nSkeleton is the optional
      // skeleton root node, or -1.
      struct GLTF_SKIN
      {
         std::vector<int>                aJoint;
         std::vector<ECLIPS3::DMATRIX44> aInverseBind;
         int                             nSkeleton = -1;
      };

      // glTF 2.1 files[]. A file is either a uri or a bufferView of its asset.
      struct GLTF_FILE
      {
         std::string sUri;
         std::string sMime;
         int         nBufferView = -1;
         struct ALIAS
         {
            std::string sAlias;
            int         nFile = -1;
         };
         std::vector<ALIAS> aAlias;
      };

      struct GLTF_EXTERNAL_ASSET
      {
         int nFile = -1;
      };

      // A faithful CPU image of a loaded glTF/GLB: the geometry, materials,
      // textures, skins, animations, cameras, scenes, and the node hierarchy of the selected scene.
      struct GLTF_MODEL
      {
         std::vector<GLTF_MESH>       aMesh;
         std::vector<GLTF_MATERIAL>   aMaterial;
         std::vector<GLTF_TEXTURE>    aTexture;
         std::vector<GLTF_NODE>       aNode;
         std::vector<GLTF_SKIN>       aSkin;
         std::vector<GLTF_ANIMATION>  aAnimation;
         std::vector<GLTF_SCENE>      aScene;
         int                          nScene = -1; // index into aScene that aRoot came from, -1 when the asset has none
         std::vector<int>             aRoot;      // root node indices of the selected scene
         std::vector<GLTF_CAMERA>     aCamera;
         std::vector<GLTF_CONSTRAINT> aConstraint;
         std::vector<GLTF_HUMANOID>   aHumanoid;  // VRMC_vrm / VRMC_vrm_animation / VRM 0 bone map
         bool                         bLegacyVrm = false; // extensions.VRM (0.x), not VRMC_vrm

         // aFileBytes holds the bufferView bytes of a file an external asset
         // uses, so the render build can instance it without the original GLB.
         // Empty when the file is a uri, or unused.
         std::vector<GLTF_FILE>            aFile;
         std::vector<std::vector<uint8_t>> aFileBytes;
         std::vector<GLTF_EXTERNAL_ASSET>  aExternalAsset;
      };

      // How many external assets one file may name. Past this the load fails,
      // so one file cannot start an unbounded set of fetches.
      static constexpr int GLTF_EXTERNAL_MAX = 256;

      // One file a glTF names by URI instead of embedding: an external buffer
      // (.bin) or image. sUri is as the glTF writes it, percent-decoded, and is
      // the key in GLTF_EXTERNAL_MAP.
      struct GLTF_EXTERNAL
      {
         std::string sUri;
         bool        bBuffer = false;   // a buffer the geometry needs; otherwise an image, whose absence only leaves a texture empty
      };

      // The bytes of the external files, by GLTF_EXTERNAL::sUri. The pointers
      // are read during Load only.
      typedef std::unordered_map<std::string, const std::vector<uint8_t>*> GLTF_EXTERNAL_MAP;

      class GLTF
      {
      public:
         GLTF (ENGINE* pEngine);
         ~GLTF ();

         bool Initialize ();

         // Parses a glTF, GLB, or VRM 1.0 (.vrm = GLB) blob into a GLTF_MODEL.
         // A glTF that names external buffers or images loads only when
         // pExternal has them (see External_List); a missing buffer fails the
         // load, a missing image leaves its texture empty.
         // nScene selects which scene's roots aRoot receives: below 0 means
         // the asset's default scene (scene 0 when it names none). An index
         // past the asset's scenes fails the load.
         static bool Load (const uint8_t* pData, size_t nLen, GLTF_MODEL& model, std::string& sError, const GLTF_EXTERNAL_MAP* pExternal = nullptr, int nScene = -1);

         // Applies morph weights to a copy of a primitive: position, normal,
         // tangent xyz, texcoord and color deltas, then flat normals when the
         // primitive has no authored ones. aWeight aligns with aMorph; a
         // missing weight is 0. out does not carry the targets.
         static void Morph_Bake (const GLTF_PRIMITIVE& prim, const std::vector<float>& aWeight, GLTF_PRIMITIVE& out);

         // The external buffers and images a glTF/GLB needs, each once. Images
         // no texture uses are left out. Returns false when it cannot be parsed.
         static bool External_List (const uint8_t* pData, size_t nLen, std::vector<GLTF_EXTERNAL>& aExternal, std::string& sError);

         // The bytes of files[nFile] when it is a bufferView, pointing into
         // pData or into a buffer in pExternal. Nothing is copied. A uri file
         // or a bad index fails.
         static bool File_Slice (const uint8_t* pData, size_t nLen, int nFile, const GLTF_EXTERNAL_MAP* pExternal, const uint8_t*& pOut, size_t& nOut, std::string& sError);

      private:
         ENGINE* m_pEngine;
         bool    m_bInitialized;
      };
   } // namespace DEP
}
#endif // SNEEZE_GLTF_H
