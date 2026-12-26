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

#include "Viewport.h"
#include <Image.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

using namespace SNEEZE;
using namespace ECLIPS3;

namespace
{
   struct MODEL_CACHE_ENTRY
   {
      GLTF_RENDER_MODEL* pModel = nullptr;
      int                nRef   = 0;
      std::string        sKey;
   };
   std::mutex                                                    s_mutexCache;
   std::unordered_map<std::string, MODEL_CACHE_ENTRY*>           s_mapCache;
   std::unordered_map<GLTF_RENDER_MODEL*, MODEL_CACHE_ENTRY*>    s_mapCacheByPtr;

   bool Texture_Decoded (const GLTF_RENDER_MODEL& out, int nTex);
   bool Blend_IsInvisible (const GLTF_RENDER_MODEL& out, int nMat);
   constexpr float dTransmission_Clear = 0.9f;

   void UvMatrix_FromKhr (const DEP::GLTF_UVX& uv, float aOut[9])
   {
      const float c  = std::cos (uv.dRotation);
      const float s  = std::sin (uv.dRotation);
      const float sx = uv.dScale[0];
      const float sy = uv.dScale[1];
      aOut[0] = sx * c;
      aOut[1] = sx * s;
      aOut[2] = uv.dOffset[0];
      aOut[3] = -sy * s;
      aOut[4] = sy * c;
      aOut[5] = uv.dOffset[1];
      aOut[6] = 0.0f;
      aOut[7] = 0.0f;
      aOut[8] = 1.0f;
   }

   bool UvMatrix_Equal (const float a[9], const float b[9])
   {
      bool bOk = true;
      for (int n = 0; n < 9; n++)
      {
         if (a[n] != b[n])
            bOk = false;
      }
      return bOk;
   }

   DEP::GLTF_TEXTURE::eFILTER Filter_Mag (const DEP::GLTF_TEXTURE& tex)
   {
      return tex.eMag;
   }

   void Mesh_BindMap (MESH_MAP& map, const GLTF_RENDER_MODEL& out, int nTex, const DEP::GLTF_UVX& uv)
   {
      if (Texture_Decoded (out, nTex))
      {
         const DEP::GLTF_TEXTURE& tex = out.model.aTexture[static_cast<size_t> (nTex)];
         map.pbPixels  = out.aTexturePixel[static_cast<size_t> (nTex)].data ();
         map.dim.nW    = out.aTextureWidth[nTex];
         map.dim.nH    = out.aTextureHeight[nTex];
         map.eWrapS    = tex.eWrapS;
         map.eWrapT    = tex.eWrapT;
         map.eFilter   = Filter_Mag (tex);
         map.nTexCoord = uv.nTexCoord;
         UvMatrix_FromKhr (uv, map.aUvMatrix);
      }
   }

   bool Mesh_MapEqual (const MESH_MAP& a, const MESH_MAP& b)
   {
      bool bOk = false;
      if (a.pbPixels == b.pbPixels
       &&  a.dim.nW == b.dim.nW
       &&  a.dim.nH == b.dim.nH
       &&  a.eWrapS == b.eWrapS
       &&  a.eWrapT == b.eWrapT
       &&  a.eFilter == b.eFilter
       &&  a.nTexCoord == b.nTexCoord
       &&  UvMatrix_Equal (a.aUvMatrix, b.aUvMatrix))
         bOk = true;
      return bOk;
   }

   // Same-material primitives on one mesh share local space, so they can be
   // one surface. Rigid draws on different meshes stay separate so GPU
   // instancing (shared vertex pointers, per-node transform) is not baked
   // away. Skinned draws are merged across meshes after emit -- they share
   // joint space, so concatenating same-material primitives cuts Filament
   // renderables without changing the posed result.
   bool Primitive_Compatible (const DEP::GLTF_PRIMITIVE& primA, const DEP::GLTF_PRIMITIVE& primB)
   {
      bool bResult = false;
      bool bMorph  = !primA.aMorph.empty ()  ||  !primB.aMorph.empty ()  ||  primA.bFlatNormal  ||  primB.bFlatNormal;

      if (!primA.aViseme.empty () || !primB.aViseme.empty ())
         return false;

      if (!bMorph
       &&  !primA.aPosition.empty ()  &&  !primB.aPosition.empty ()
       &&  primA.nMaterial == primB.nMaterial
       &&  primA.eTopology == primB.eTopology
       &&  primA.aNormal.empty () == primB.aNormal.empty ()
       &&  primA.aTexCoord.empty () == primB.aTexCoord.empty ()
       &&  primA.aTexCoord1.empty () == primB.aTexCoord1.empty ()
       &&  primA.aTangent.empty () == primB.aTangent.empty ()
       &&  primA.aColor.empty () == primB.aColor.empty ()
       &&  primA.aJoint.empty () == primB.aJoint.empty ()
       &&  primA.aWeight.empty () == primB.aWeight.empty ()
       &&  (primA.aPosition.size () % 3) == 0
       &&  (primB.aPosition.size () % 3) == 0)
      {
         const uint32_t nStride = (primA.eTopology == DEP::GLTF_PRIMITIVE::kLINES) ? 2u : 3u;
         bool bIndexOk = true;
         if (!primA.aIndex.empty ()  &&  (primA.aIndex.size () % nStride) != 0)
            bIndexOk = false;
         if (!primB.aIndex.empty ()  &&  (primB.aIndex.size () % nStride) != 0)
            bIndexOk = false;
         if (primA.aIndex.empty ()  &&  ((primA.aPosition.size () / 3) % nStride) != 0)
            bIndexOk = false;
         if (primB.aIndex.empty ()  &&  ((primB.aPosition.size () / 3) % nStride) != 0)
            bIndexOk = false;
         bResult = bIndexOk;
      }

      return bResult;
   }

   void Bound_ExpandVertex (DEP::GLTF_PRIMITIVE& out, float fX, float fY, float fZ)
   {
      if (!out.bBound)
      {
         out.aBoundMin[0] = fX;
         out.aBoundMin[1] = fY;
         out.aBoundMin[2] = fZ;
         out.aBoundMax[0] = fX;
         out.aBoundMax[1] = fY;
         out.aBoundMax[2] = fZ;
         out.bBound       = true;
      }
      else
      {
         if (fX < out.aBoundMin[0]) out.aBoundMin[0] = fX;
         if (fY < out.aBoundMin[1]) out.aBoundMin[1] = fY;
         if (fZ < out.aBoundMin[2]) out.aBoundMin[2] = fZ;
         if (fX > out.aBoundMax[0]) out.aBoundMax[0] = fX;
         if (fY > out.aBoundMax[1]) out.aBoundMax[1] = fY;
         if (fZ > out.aBoundMax[2]) out.aBoundMax[2] = fZ;
      }
   }

   DEP::GLTF_PRIMITIVE Primitive_Concat (const std::vector<DEP::GLTF_PRIMITIVE>& aPrim, const std::vector<size_t>& aGroup)
   {
      DEP::GLTF_PRIMITIVE out;

      if (!aGroup.empty ())
      {
         bool bAnyIndex = false;
         for (size_t nG : aGroup)
         {
            if (!aPrim[nG].aIndex.empty ())
               bAnyIndex = true;
         }

         out.nMaterial = aPrim[aGroup[0]].nMaterial;
         out.eTopology = aPrim[aGroup[0]].eTopology;

         for (size_t nG : aGroup)
         {
            const DEP::GLTF_PRIMITIVE& prim = aPrim[nG];
            const uint32_t nVertexBase = static_cast<uint32_t> (out.aPosition.size () / 3);

            out.aPosition.insert (out.aPosition.end (), prim.aPosition.begin (), prim.aPosition.end ());
            if (!prim.aNormal.empty ())
               out.aNormal.insert (out.aNormal.end (), prim.aNormal.begin (), prim.aNormal.end ());
            if (!prim.aTexCoord.empty ())
               out.aTexCoord.insert (out.aTexCoord.end (), prim.aTexCoord.begin (), prim.aTexCoord.end ());
            if (!prim.aTexCoord1.empty ())
               out.aTexCoord1.insert (out.aTexCoord1.end (), prim.aTexCoord1.begin (), prim.aTexCoord1.end ());
            if (!prim.aTangent.empty ())
               out.aTangent.insert (out.aTangent.end (), prim.aTangent.begin (), prim.aTangent.end ());
            if (!prim.aColor.empty ())
               out.aColor.insert (out.aColor.end (), prim.aColor.begin (), prim.aColor.end ());
            if (!prim.aJoint.empty ())
               out.aJoint.insert (out.aJoint.end (), prim.aJoint.begin (), prim.aJoint.end ());
            if (!prim.aWeight.empty ())
               out.aWeight.insert (out.aWeight.end (), prim.aWeight.begin (), prim.aWeight.end ());

            if (bAnyIndex)
            {
               if (!prim.aIndex.empty ())
               {
                  for (uint32_t nIndex : prim.aIndex)
                     out.aIndex.push_back (nIndex + nVertexBase);
               }
               else
               {
                  const uint32_t nVertex = static_cast<uint32_t> (prim.aPosition.size () / 3);
                  for (uint32_t n = 0; n < nVertex; n++)
                     out.aIndex.push_back (n + nVertexBase);
               }
            }

            if (prim.bBound)
            {
               Bound_ExpandVertex (out, prim.aBoundMin[0], prim.aBoundMin[1], prim.aBoundMin[2]);
               Bound_ExpandVertex (out, prim.aBoundMax[0], prim.aBoundMax[1], prim.aBoundMax[2]);
            }
            else
            {
               const size_t nVertex = prim.aPosition.size () / 3;
               for (size_t nV = 0; nV < nVertex; nV++)
                  Bound_ExpandVertex (out, prim.aPosition[nV * 3], prim.aPosition[nV * 3 + 1], prim.aPosition[nV * 3 + 2]);
            }
         }
      }

      return out;
   }

   void Mesh_MergeSameMaterial (DEP::GLTF_MESH& mesh)
   {
      const size_t nCount = mesh.aPrimitive.size ();
      if (nCount >= 2)
      {
         std::vector<DEP::GLTF_PRIMITIVE> aMerged;
         std::vector<uint8_t>             aUsed (nCount, 0);

         for (size_t nI = 0; nI < nCount; nI++)
         {
            if (!aUsed[nI]  &&  !mesh.aPrimitive[nI].aPosition.empty ())
            {
               std::vector<size_t> aGroup;
               aGroup.push_back (nI);
               for (size_t nJ = nI + 1; nJ < nCount; nJ++)
               {
                  if (!aUsed[nJ]  &&  Primitive_Compatible (mesh.aPrimitive[nI], mesh.aPrimitive[nJ]))
                     aGroup.push_back (nJ);
               }

               if (aGroup.size () == 1)
                  aMerged.push_back (std::move (mesh.aPrimitive[nI]));
               else
                  aMerged.push_back (Primitive_Concat (mesh.aPrimitive, aGroup));

               for (size_t nG : aGroup)
                  aUsed[nG] = 1;
            }
         }

         mesh.aPrimitive = std::move (aMerged);
      }
   }

   bool Uvx_Equal (const DEP::GLTF_UVX& uvA, const DEP::GLTF_UVX& uvB)
   {
      return uvA.nTexCoord == uvB.nTexCoord  &&  uvA.dOffset[0] == uvB.dOffset[0]  &&  uvA.dOffset[1] == uvB.dOffset[1]  &&  uvA.dRotation == uvB.dRotation  &&  uvA.dScale[0] == uvB.dScale[0]  &&  uvA.dScale[1] == uvB.dScale[1];
   }

   bool Material_Equal (const DEP::GLTF_MATERIAL& matA, const DEP::GLTF_MATERIAL& matB)
   {
      bool bEqual = matA.dMetallic == matB.dMetallic  &&  matA.dRoughness == matB.dRoughness
                &&  matA.nBaseColorTexture == matB.nBaseColorTexture  &&  matA.nEmissiveTexture == matB.nEmissiveTexture
                &&  matA.nMetallicRoughnessTexture == matB.nMetallicRoughnessTexture  &&  matA.nNormalTexture == matB.nNormalTexture  &&  matA.nOcclusionTexture == matB.nOcclusionTexture
                &&  matA.dNormalScale == matB.dNormalScale  &&  matA.dOcclusionStrength == matB.dOcclusionStrength  &&  matA.dTransmission == matB.dTransmission
                &&  Uvx_Equal (matA.uvBaseColor, matB.uvBaseColor)  &&  Uvx_Equal (matA.uvEmissive, matB.uvEmissive)  &&  Uvx_Equal (matA.uvMetallicRoughness, matB.uvMetallicRoughness)
                &&  Uvx_Equal (matA.uvNormal, matB.uvNormal)  &&  Uvx_Equal (matA.uvOcclusion, matB.uvOcclusion)
                &&  matA.bUnlit == matB.bUnlit  &&  matA.bDoubleSided == matB.bDoubleSided  &&  matA.eAlpha == matB.eAlpha  &&  matA.dAlphaCutoff == matB.dAlphaCutoff;

      for (int i = 0; i < 4; i++)
         bEqual = bEqual  &&  matA.baseColor[i] == matB.baseColor[i];
      for (int i = 0; i < 3; i++)
         bEqual = bEqual  &&  matA.emissive[i] == matB.emissive[i]  &&  matA.shadeColor[i] == matB.shadeColor[i];

      return bEqual;
   }

   // Two indexed primitives over the same vertex data (one accessor set read
   // twice) with materials that draw alike.
   bool Primitive_SharedStreams (const DEP::GLTF_MODEL& model, const DEP::GLTF_PRIMITIVE& primA, const DEP::GLTF_PRIMITIVE& primB)
   {
      bool bShared = primA.aMorph.empty ()  &&  primB.aMorph.empty ()  &&  !primA.bFlatNormal  &&  !primB.bFlatNormal
                  &&  !primA.aIndex.empty ()  &&  !primB.aIndex.empty ()  &&  primA.eTopology == primB.eTopology;

      if (bShared  &&  primA.nMaterial != primB.nMaterial)
      {
         const int nMaterial = static_cast<int> (model.aMaterial.size ());

         bShared = primA.nMaterial >= 0  &&  primB.nMaterial >= 0  &&  primA.nMaterial < nMaterial  &&  primB.nMaterial < nMaterial
               &&  Material_Equal (model.aMaterial[static_cast<size_t> (primA.nMaterial)], model.aMaterial[static_cast<size_t> (primB.nMaterial)]);
      }

      return bShared
         &&  primA.aPosition == primB.aPosition  &&  primA.aNormal == primB.aNormal  &&  primA.aTexCoord == primB.aTexCoord  &&  primA.aTexCoord1 == primB.aTexCoord1
         &&  primA.aTangent == primB.aTangent  &&  primA.aColor == primB.aColor  &&  primA.aJoint == primB.aJoint  &&  primA.aWeight == primB.aWeight;
   }

   // Joins such primitives into one draw over one copy of the vertices; the
   // same-material merge would otherwise copy the vertices once per primitive.
   void Mesh_MergeSharedStreams (const DEP::GLTF_MODEL& model, DEP::GLTF_MESH& mesh)
   {
      const size_t nCount = mesh.aPrimitive.size ();

      if (nCount >= 2)
      {
         std::vector<DEP::GLTF_PRIMITIVE> aMerged;
         std::vector<uint8_t>             aUsed (nCount, 0);

         for (size_t nI = 0; nI < nCount; nI++)
         {
            if (!aUsed[nI])
            {
               DEP::GLTF_PRIMITIVE& prim = mesh.aPrimitive[nI];

               for (size_t nJ = nI + 1; nJ < nCount; nJ++)
               {
                  if (!aUsed[nJ]  &&  Primitive_SharedStreams (model, prim, mesh.aPrimitive[nJ]))
                  {
                     prim.aIndex.insert (prim.aIndex.end (), mesh.aPrimitive[nJ].aIndex.begin (), mesh.aPrimitive[nJ].aIndex.end ());
                     aUsed[nJ] = 1;
                  }
               }

               aMerged.push_back (std::move (prim));
               aUsed[nI] = 1;
            }
         }

         mesh.aPrimitive = std::move (aMerged);
      }
   }

   void Model_MergeSameMaterial (DEP::GLTF_MODEL& model)
   {
      for (DEP::GLTF_MESH& mesh : model.aMesh)
      {
         Mesh_MergeSharedStreams (model, mesh);
         Mesh_MergeSameMaterial (mesh);
      }
   }

   // The rotation of a transform, its scale divided out.
   DQUAT4 Mat4_Rotation (const DMATRIX44& mat)
   {
      DPOINT3    dp3Position;
      DQUAT4     dq4Rotation;
      DDIAGONAL3 dd3Scale;

      mat.Decompose (dp3Position, dq4Rotation, dd3Scale);

      return dq4Rotation;
   }

   DVECTOR3 Aim_Vector (int nAxis)
   {
      DVECTOR3 dv3Aim = { 0.0, 1.0, 0.0 };
      if (nAxis == 0)
         dv3Aim = {  1.0,  0.0,  0.0 };
      else if (nAxis == 1)
         dv3Aim = { -1.0,  0.0,  0.0 };
      else if (nAxis == 2)
         dv3Aim = {  0.0,  1.0,  0.0 };
      else if (nAxis == 3)
         dv3Aim = {  0.0, -1.0,  0.0 };
      else if (nAxis == 4)
         dv3Aim = {  0.0,  0.0,  1.0 };
      else if (nAxis == 5)
         dv3Aim = {  0.0,  0.0, -1.0 };
      return dv3Aim;
   }

   DVECTOR3 Roll_Vector (int nAxis)
   {
      DVECTOR3 dv3Roll = { 0.0, 1.0, 0.0 };
      if (nAxis == 0)
         dv3Roll = { 1.0, 0.0, 0.0 };
      else if (nAxis == 2)
         dv3Roll = { 0.0, 0.0, 1.0 };
      return dv3Roll;
   }

   void Node_Parents (const std::vector<DEP::GLTF_NODE>& aNode, std::vector<int>& aParent)
   {
      const int nNode = static_cast<int> (aNode.size ());
      aParent.assign (static_cast<size_t> (nNode), -1);
      for (int nI = 0; nI < nNode; nI++)
      {
         for (int nChild : aNode[static_cast<size_t> (nI)].aChild)
         {
            if (nChild >= 0  &&  nChild < nNode)
               aParent[static_cast<size_t> (nChild)] = nI;
         }
      }
   }

   void Node_Globals (const std::vector<DEP::GLTF_NODE>& aNode, std::vector<DMATRIX44>& aGlobal)
   {
      const int nNode = static_cast<int> (aNode.size ());
      std::vector<int> aParent;
      Node_Parents (aNode, aParent);

      aGlobal.assign (static_cast<size_t> (nNode), DMATRIX44::Identity ());
      std::vector<uint8_t> aDone (static_cast<size_t> (nNode), 0);

      std::vector<int> aStack;
      aStack.reserve (static_cast<size_t> (nNode));

      for (int nStart = 0; nStart < nNode; nStart++)
      {
         aStack.clear ();
         int nWalk = nStart;
         while (nWalk >= 0  &&  aDone[static_cast<size_t> (nWalk)] == 0)
         {
            aStack.push_back (nWalk);
            nWalk = aParent[static_cast<size_t> (nWalk)];
         }

         while (!aStack.empty ())
         {
            const int nNodeIx = aStack.back ();
            aStack.pop_back ();
            const int nParent = aParent[static_cast<size_t> (nNodeIx)];
            if (nParent >= 0)
               aGlobal[static_cast<size_t> (nNodeIx)] = aGlobal[static_cast<size_t> (nParent)] * aNode[static_cast<size_t> (nNodeIx)].transform;
            else
               aGlobal[static_cast<size_t> (nNodeIx)] = aNode[static_cast<size_t> (nNodeIx)].transform;
            aDone[static_cast<size_t> (nNodeIx)] = 1;
         }
      }
   }

   void Node_SetRotation (DEP::GLTF_NODE& node, const DQUAT4& dq4Rotation)
   {
      DPOINT3    dp3Position;
      DQUAT4     dq4Old;
      DDIAGONAL3 dd3Scale;
      node.transform.Decompose (dp3Position, dq4Old, dd3Scale);
      node.transform = DMATRIX44::Compose (dp3Position, dq4Rotation.Unit (), dd3Scale);
   }

   void Constraint_ApplyOne (std::vector<DEP::GLTF_NODE>& aNode, const DEP::GLTF_CONSTRAINT& constraint, const std::vector<DMATRIX44>& aRest, const std::vector<DMATRIX44>& aGlobal, const std::vector<int>& aParent)
   {
      const int nDest   = constraint.nNode;
      const int nSource = constraint.nSource;
      const int nNode   = static_cast<int> (aNode.size ());

      if (nDest >= 0  &&  nDest < nNode  &&  nSource >= 0  &&  nSource < nNode)
      {
      DQUAT4 dq4DstRest = Mat4_Rotation (aRest[static_cast<size_t> (nDest)]);
      DQUAT4 dq4SrcRest = Mat4_Rotation (aRest[static_cast<size_t> (nSource)]);
      DQUAT4 dq4SrcNow  = Mat4_Rotation (aNode[static_cast<size_t> (nSource)].transform);

      DQUAT4 dq4Out = dq4DstRest;
      double dWeight = constraint.dWeight;
      if (dWeight < 0.0)
         dWeight = 0.0;
      if (dWeight > 1.0)
         dWeight = 1.0;

      if (constraint.eKind == DEP::GLTF_CONSTRAINT::kROTATION)
      {
         DQUAT4 dq4Delta = dq4SrcRest.Conjugate () * dq4SrcNow;
         dq4Out = dq4DstRest * dq4Delta;
      }
      else if (constraint.eKind == DEP::GLTF_CONSTRAINT::kROLL)
      {
         DQUAT4   dq4Delta = dq4SrcRest.Conjugate () * dq4SrcNow;
         DVECTOR3 dv3Axis  = Roll_Vector (constraint.nAxis);
         DVECTOR3 dv3Twist = dq4Delta.Rotate (dv3Axis);
         DQUAT4   dq4Swing = DQUAT4::Arc (dv3Axis, dv3Twist);
         DQUAT4   dq4Twist = dq4Swing.Conjugate () * dq4Delta;
         dq4Out = dq4DstRest * dq4Twist;
      }
      else if (constraint.eKind == DEP::GLTF_CONSTRAINT::kAIM)
      {
         const DMATRIX44& matDst = aGlobal[static_cast<size_t> (nDest)];
         const DMATRIX44& matSrc = aGlobal[static_cast<size_t> (nSource)];
         DVECTOR3 dv3To = (matSrc * DPOINT3 { 0.0, 0.0, 0.0 }) - (matDst * DPOINT3 { 0.0, 0.0, 0.0 });
         if (dv3To.Length () > 1.0e-8)
         {
            DQUAT4   dq4DstWorld = Mat4_Rotation (matDst);
            DVECTOR3 dv3From     = dq4DstWorld.Rotate (Aim_Vector (constraint.nAxis));
            DQUAT4   dq4World    = DQUAT4::Arc (dv3From, dv3To) * dq4DstWorld;
            DQUAT4   dq4Parent   = DQUAT4::Identity ();
            const int nParent = aParent[static_cast<size_t> (nDest)];
            if (nParent >= 0  &&  nParent < nNode)
               dq4Parent = Mat4_Rotation (aGlobal[static_cast<size_t> (nParent)]);
            dq4Out = dq4Parent.Conjugate () * dq4World;
         }
      }

      dq4Out = dq4DstRest.Interpolate (dq4Out, dWeight);
      Node_SetRotation (aNode[static_cast<size_t> (nDest)], dq4Out);
      }
   }

   void Constraint_ApplyNodes (std::vector<DEP::GLTF_NODE>& aNode, const std::vector<DEP::GLTF_CONSTRAINT>& aConstraint, const std::vector<DMATRIX44>& aRest)
   {
      if (!aConstraint.empty ()  &&  aRest.size () == aNode.size ())
      {
         std::vector<int> aParent;
         Node_Parents (aNode, aParent);

         const int nPass = 2;

         for (int nI = 0; nI < nPass; nI++)
         {
            std::vector<DMATRIX44> aGlobal;
            Node_Globals (aNode, aGlobal);
            for (const DEP::GLTF_CONSTRAINT& constraint : aConstraint)
               Constraint_ApplyOne (aNode, constraint, aRest, aGlobal, aParent);
         }
      }
   }

   void Constraint_Apply (DEP::GLTF_MODEL& model)
   {
      std::vector<DMATRIX44> aRest;
      aRest.reserve (model.aNode.size ());
      for (const DEP::GLTF_NODE& node : model.aNode)
         aRest.push_back (node.transform);
      Constraint_ApplyNodes (model.aNode, model.aConstraint, aRest);
   }

   void Skin_Palette (const DEP::GLTF_SKIN& skin, const std::vector<DMATRIX44>& aGlobal, std::vector<DMATRIX44>& aPalette)
   {
      aPalette.assign (skin.aJoint.size (), DMATRIX44::Identity ());
      for (size_t nI = 0; nI < skin.aJoint.size (); nI++)
      {
         const int nJoint = skin.aJoint[nI];
         DMATRIX44 matIbm = DMATRIX44::Identity ();
         if (nI < skin.aInverseBind.size ())
            matIbm = skin.aInverseBind[nI];

         if (nJoint >= 0  &&  nJoint < static_cast<int> (aGlobal.size ()))
            aPalette[nI] = aGlobal[static_cast<size_t> (nJoint)] * matIbm;
         else
            aPalette[nI] = matIbm;
      }
   }

   void Palette_Pack (const std::vector<DMATRIX44>& aPalette, std::vector<float>& aOut)
   {
      size_t nBone = aPalette.size ();
      if (nBone > 255)
         nBone = 255;

      aOut.resize (nBone * 16);
      for (size_t nI = 0; nI < nBone; nI++)
      {
         for (int nK = 0; nK < 16; nK++)
            aOut[nI * 16 + static_cast<size_t> (nK)] = static_cast<float> (aPalette[nI].adElement[nK]);
      }
   }

   void Mesh_Emit (GLTF_RENDER_MODEL& out, int nMesh, const DMATRIX44& matWorld, const DMATRIX44& matInstance, int nSkin, int nNode)
   {
      const DEP::GLTF_MESH& mesh = out.model.aMesh[nMesh];
      std::vector<float>    aWeight;

      if (nNode >= 0  &&  nNode < static_cast<int> (out.model.aNode.size ())  &&  !out.model.aNode[static_cast<size_t> (nNode)].aWeight.empty ())
         aWeight = out.model.aNode[static_cast<size_t> (nNode)].aWeight;
      else
         aWeight = mesh.aWeight;

      for (size_t nPrim = 0; nPrim < mesh.aPrimitive.size (); nPrim++)
      {
         const DEP::GLTF_PRIMITIVE* pPrim = &mesh.aPrimitive[nPrim];

         if (!pPrim->aMorph.empty ())
         {
            GLTF_RENDER_MODEL::MORPH_BAKE* pBake = nullptr;

            for (GLTF_RENDER_MODEL::MORPH_BAKE& bake : out.aMorphBake)
            {
               if (bake.nMesh == nMesh  &&  bake.nPrim == static_cast<int> (nPrim)  &&  bake.aWeight == aWeight)
                  pBake = &bake;
            }

            if (pBake == nullptr)
            {
               GLTF_RENDER_MODEL::MORPH_BAKE bake;

               bake.nMesh   = nMesh;
               bake.nPrim   = static_cast<int> (nPrim);
               bake.aWeight = aWeight;
               bake.pPrim   = std::make_unique<DEP::GLTF_PRIMITIVE> ();
               DEP::GLTF::Morph_Bake (*pPrim, aWeight, *bake.pPrim);
               out.aMorphBake.push_back (std::move (bake));
               pBake = &out.aMorphBake.back ();
            }

            pPrim = pBake->pPrim.get ();
         }

         const DEP::GLTF_PRIMITIVE& prim = *pPrim;

         if (prim.aPosition.empty ())
            continue;
         if (Blend_IsInvisible (out, prim.nMaterial))
            continue;

         MESH_DATA data;
         data.uCount_Vertex = static_cast<uint32_t> (prim.aPosition.size () / 3);
         data.pfPosition    = prim.aPosition.data ();
         data.bViseme       = !prim.aViseme.empty ();
         data.eTopology     = prim.eTopology;
         data.nNode         = nNode;
         data.bBound        = prim.bBound;
         data.aBoundMin[0]  = prim.aBoundMin[0];
         data.aBoundMin[1]  = prim.aBoundMin[1];
         data.aBoundMin[2]  = prim.aBoundMin[2];
         data.aBoundMax[0]  = prim.aBoundMax[0];
         data.aBoundMax[1]  = prim.aBoundMax[1];
         data.aBoundMax[2]  = prim.aBoundMax[2];

         if (!prim.aNormal.empty ())
            data.pfNormal = prim.aNormal.data ();

         const bool bLine = prim.eTopology == DEP::GLTF_PRIMITIVE::kLINES;
         const bool bSkinned = !bLine
            &&  nSkin >= 0
            &&  nSkin < static_cast<int> (out.aBonePalette.size ())
            &&  !out.aBonePalette[static_cast<size_t> (nSkin)].empty ()
            &&  !prim.aJoint.empty ()
            &&  prim.aJoint.size () == static_cast<size_t> (data.uCount_Vertex) * 4
            &&  prim.aWeight.size () == prim.aJoint.size ();

         const DMATRIX44& matDraw = bSkinned ? matInstance : matWorld;
         data.mWorld = matDraw.Float ();

         if (bSkinned)
         {
            data.nSkin        = nSkin;
            data.puJoint      = prim.aJoint.data ();
            data.pfWeight     = prim.aWeight.data ();
            data.pfBoneMatrix = out.aBonePalette[static_cast<size_t> (nSkin)].data ();
            data.uCount_Bone  = static_cast<uint32_t> (out.aBonePalette[static_cast<size_t> (nSkin)].size () / 16);
         }
         if (!prim.aTexCoord.empty ())
            data.pfTexCoord = prim.aTexCoord.data ();
         if (!prim.aTexCoord1.empty ())
            data.pfTexCoord1 = prim.aTexCoord1.data ();
         if (!prim.aTangent.empty ())
            data.pfTangent = prim.aTangent.data ();
         if (prim.aColor.size () == static_cast<size_t> (data.uCount_Vertex) * 4)
            data.pfColor = prim.aColor.data ();
         if (!prim.aIndex.empty ())
         {
            // Authored indices only. Winding reverse / dual-emit aborted
            // Filament SurfaceOrientation on Pico (SIGABRT). Double-sided
            // materials below are the safe visibility path.
            data.puIndex      = prim.aIndex.data ();
            data.uCount_Index = static_cast<uint32_t> (prim.aIndex.size ());
         }

         if (prim.nMaterial >= 0  &&  prim.nMaterial < static_cast<int> (out.model.aMaterial.size ()))
         {
            const DEP::GLTF_MATERIAL& mat = out.model.aMaterial[prim.nMaterial];
            data.rgbaBaseColor.fR = mat.baseColor[0];
            data.rgbaBaseColor.fG = mat.baseColor[1];
            data.rgbaBaseColor.fB = mat.baseColor[2];
            data.rgbaBaseColor.fA = mat.baseColor[3];
            // Keep authored metal and roughness. Ambient above zero builds the studio
            // specular cubemap (Viewport.md), which is what makes them visible.
            // Emissive stays capped so the Hello World screens do not blow out.
            const float fMetal = static_cast<float> (mat.dMetallic);
            const float fRough = static_cast<float> (mat.dRoughness);
            data.fMetallic        = fMetal < 0.f ? 0.f : (fMetal > 1.f ? 1.f : fMetal);
            data.fRoughness       = fRough < 0.045f ? 0.045f : (fRough > 1.f ? 1.f : fRough);
            // Hello World / capsule.glb theater screens ship emissive (1,1,1);
            // without tonemap headroom that floods the frame white.
            data.rgbEmissive.fR   = std::min (mat.emissive[0], 0.35f);
            data.rgbEmissive.fG   = std::min (mat.emissive[1], 0.35f);
            data.rgbEmissive.fB   = std::min (mat.emissive[2], 0.35f);
            data.fNormalScale     = mat.dNormalScale;
            data.fOcclusionStrength = mat.dOcclusionStrength;
            data.bUnlit           = mat.bUnlit;
            // Auto-rig / kit GLBs often ship single-sided. Draw both faces.
            // Orientation (matConvert) unchanged.
            data.bDoubleSided     = true;
            data.eAlpha           = mat.eAlpha;
            data.fAlphaCutoff     = mat.dAlphaCutoff;

            int nTex = mat.nBaseColorTexture;
            if (Texture_Decoded (out, nTex))
            {
               const DEP::GLTF_TEXTURE& tex = out.model.aTexture[static_cast<size_t> (nTex)];
               data.pbTexturePixels = out.aTexturePixel[nTex].data ();
               data.dimTexture.nW = out.aTextureWidth[nTex];
               data.dimTexture.nH = out.aTextureHeight[nTex];
               data.eTextureWrapS = tex.eWrapS;
               data.eTextureWrapT = tex.eWrapT;
               data.eTextureFilter = tex.eMag;
               data.nTextureTexCoord = mat.uvBaseColor.nTexCoord;
               UvMatrix_FromKhr (mat.uvBaseColor, data.aTextureUvMatrix);
            }
            else
            {
               // No usable albedo — force dielectric so untextured assets stay lit.
               data.fMetallic = 0.0f;
            }

            const int nEmissive = mat.nEmissiveTexture;
            if (Texture_Decoded (out, nEmissive))
            {
               const DEP::GLTF_TEXTURE& tex = out.model.aTexture[static_cast<size_t> (nEmissive)];
               data.pbEmissivePixels = out.aTexturePixel[nEmissive].data ();
               data.dimEmissive.nW = out.aTextureWidth[nEmissive];
               data.dimEmissive.nH = out.aTextureHeight[nEmissive];
               data.eEmissiveWrapS = tex.eWrapS;
               data.eEmissiveWrapT = tex.eWrapT;
               data.eEmissiveFilter = tex.eMag;
               data.nEmissiveTexCoord = mat.uvEmissive.nTexCoord;
               UvMatrix_FromKhr (mat.uvEmissive, data.aEmissiveUvMatrix);
            }
            else if (nEmissive >= 0)
            {
               data.rgbEmissive.fR = 0.0f;
               data.rgbEmissive.fG = 0.0f;
               data.rgbEmissive.fB = 0.0f;
            }

            Mesh_BindMap (data.mapMetallicRoughness, out, mat.nMetallicRoughnessTexture, mat.uvMetallicRoughness);
            Mesh_BindMap (data.mapNormal, out, mat.nNormalTexture, mat.uvNormal);
            Mesh_BindMap (data.mapOcclusion, out, mat.nOcclusionTexture, mat.uvOcclusion);

            if (mat.dTransmission > 0.0f  &&  mat.dTransmission < dTransmission_Clear)
            {
               data.eAlpha = DEP::GLTF_MATERIAL::kBLEND;
               data.rgbaBaseColor.fA *= (1.0f - mat.dTransmission);
            }
         }

         // A 1px line has no surface to light. The material color and alpha
         // still apply; the Halogen line geometry multiplies in COLOR_0.
         if (data.eTopology == DEP::GLTF_PRIMITIVE::kLINES)
            data.bUnlit = true;

         out.aMesh.push_back (data);
      }
   }

   bool Mesh_SkinnedCompatible (const MESH_DATA& a, const MESH_DATA& b)
   {
      bool bOk = false;

      if (a.bViseme || b.bViseme)
         return false;

      if (a.nSkin >= 0  &&  a.nSkin == b.nSkin
       &&  a.puJoint  &&  b.puJoint
       &&  a.pfWeight  &&  b.pfWeight
       &&  a.uCount_Vertex > 0  &&  b.uCount_Vertex > 0
       &&  ((a.pfNormal == nullptr) == (b.pfNormal == nullptr))
       &&  ((a.pfTexCoord == nullptr) == (b.pfTexCoord == nullptr))
       &&  ((a.pfTexCoord1 == nullptr) == (b.pfTexCoord1 == nullptr))
       &&  ((a.pfTangent == nullptr) == (b.pfTangent == nullptr))
       &&  a.pbTexturePixels == b.pbTexturePixels
       &&  a.dimTexture.nW == b.dimTexture.nW
       &&  a.dimTexture.nH == b.dimTexture.nH
       &&  a.eTextureWrapS == b.eTextureWrapS
       &&  a.eTextureWrapT == b.eTextureWrapT
       &&  a.eTextureFilter == b.eTextureFilter
       &&  a.nTextureTexCoord == b.nTextureTexCoord
       &&  UvMatrix_Equal (a.aTextureUvMatrix, b.aTextureUvMatrix)
       &&  a.pbEmissivePixels == b.pbEmissivePixels
       &&  a.dimEmissive.nW == b.dimEmissive.nW
       &&  a.dimEmissive.nH == b.dimEmissive.nH
       &&  a.eEmissiveWrapS == b.eEmissiveWrapS
       &&  a.eEmissiveWrapT == b.eEmissiveWrapT
       &&  a.eEmissiveFilter == b.eEmissiveFilter
       &&  a.nEmissiveTexCoord == b.nEmissiveTexCoord
       &&  UvMatrix_Equal (a.aEmissiveUvMatrix, b.aEmissiveUvMatrix)
       &&  Mesh_MapEqual (a.mapMetallicRoughness, b.mapMetallicRoughness)
       &&  Mesh_MapEqual (a.mapNormal, b.mapNormal)
       &&  Mesh_MapEqual (a.mapOcclusion, b.mapOcclusion)
       &&  a.rgbaBaseColor.fR == b.rgbaBaseColor.fR
       &&  a.rgbaBaseColor.fG == b.rgbaBaseColor.fG
       &&  a.rgbaBaseColor.fB == b.rgbaBaseColor.fB
       &&  a.rgbaBaseColor.fA == b.rgbaBaseColor.fA
       &&  a.fMetallic == b.fMetallic
       &&  a.fRoughness == b.fRoughness
       &&  a.fNormalScale == b.fNormalScale
       &&  a.fOcclusionStrength == b.fOcclusionStrength
       &&  a.rgbEmissive.fR == b.rgbEmissive.fR
       &&  a.rgbEmissive.fG == b.rgbEmissive.fG
       &&  a.rgbEmissive.fB == b.rgbEmissive.fB
       &&  a.bUnlit == b.bUnlit
       &&  a.bDoubleSided == b.bDoubleSided
       &&  a.eAlpha == b.eAlpha
       &&  a.fAlphaCutoff == b.fAlphaCutoff)
         bOk = true;

      return bOk;
   }

   void Mesh_BoundExpand (MESH_DATA& out, const MESH_DATA& src)
   {
      if (src.bBound)
      {
         if (!out.bBound)
         {
            out.aBoundMin[0] = src.aBoundMin[0];
            out.aBoundMin[1] = src.aBoundMin[1];
            out.aBoundMin[2] = src.aBoundMin[2];
            out.aBoundMax[0] = src.aBoundMax[0];
            out.aBoundMax[1] = src.aBoundMax[1];
            out.aBoundMax[2] = src.aBoundMax[2];
            out.bBound       = true;
         }
         else
         {
            if (src.aBoundMin[0] < out.aBoundMin[0]) out.aBoundMin[0] = src.aBoundMin[0];
            if (src.aBoundMin[1] < out.aBoundMin[1]) out.aBoundMin[1] = src.aBoundMin[1];
            if (src.aBoundMin[2] < out.aBoundMin[2]) out.aBoundMin[2] = src.aBoundMin[2];
            if (src.aBoundMax[0] > out.aBoundMax[0]) out.aBoundMax[0] = src.aBoundMax[0];
            if (src.aBoundMax[1] > out.aBoundMax[1]) out.aBoundMax[1] = src.aBoundMax[1];
            if (src.aBoundMax[2] > out.aBoundMax[2]) out.aBoundMax[2] = src.aBoundMax[2];
         }
      }
   }

   MESH_DATA Mesh_ConcatDraws (GLTF_RENDER_MODEL& out, const std::vector<size_t>& aGroup)
   {
      MESH_DATA                 data;
      GLTF_RENDER_MODEL::MESH_STREAM stream;
      bool                      bAnyIndex = false;

      if (!aGroup.empty ())
      {
         data = out.aMesh[aGroup[0]];

         for (size_t nG : aGroup)
         {
            if (out.aMesh[nG].puIndex  &&  out.aMesh[nG].uCount_Index > 0)
               bAnyIndex = true;
         }

         data.pfPosition    = nullptr;
         data.pfNormal      = nullptr;
         data.pfTexCoord    = nullptr;
         data.pfTexCoord1   = nullptr;
         data.pfTangent     = nullptr;
         data.puJoint       = nullptr;
         data.pfWeight      = nullptr;
         data.puIndex       = nullptr;
         data.uCount_Vertex = 0;
         data.uCount_Index  = 0;
         data.bBound        = false;

         for (size_t nG : aGroup)
         {
            const MESH_DATA& src = out.aMesh[nG];
            const uint32_t nVertexBase = static_cast<uint32_t> (stream.aPosition.size () / 3);
            const uint32_t nVertex     = src.uCount_Vertex;

            stream.aPosition.insert (stream.aPosition.end (), src.pfPosition, src.pfPosition + static_cast<size_t> (nVertex) * 3);
            if (src.pfNormal)
               stream.aNormal.insert (stream.aNormal.end (), src.pfNormal, src.pfNormal + static_cast<size_t> (nVertex) * 3);
            if (src.pfTexCoord)
               stream.aTexCoord.insert (stream.aTexCoord.end (), src.pfTexCoord, src.pfTexCoord + static_cast<size_t> (nVertex) * 2);
            if (src.pfTexCoord1)
               stream.aTexCoord1.insert (stream.aTexCoord1.end (), src.pfTexCoord1, src.pfTexCoord1 + static_cast<size_t> (nVertex) * 2);
            if (src.pfTangent)
               stream.aTangent.insert (stream.aTangent.end (), src.pfTangent, src.pfTangent + static_cast<size_t> (nVertex) * 4);
            if (src.puJoint)
               stream.aJoint.insert (stream.aJoint.end (), src.puJoint, src.puJoint + static_cast<size_t> (nVertex) * 4);
            if (src.pfWeight)
               stream.aWeight.insert (stream.aWeight.end (), src.pfWeight, src.pfWeight + static_cast<size_t> (nVertex) * 4);

            if (bAnyIndex)
            {
               if (src.puIndex  &&  src.uCount_Index > 0)
               {
                  for (uint32_t nI = 0; nI < src.uCount_Index; nI++)
                     stream.aIndex.push_back (src.puIndex[nI] + nVertexBase);
               }
               else
               {
                  for (uint32_t n = 0; n < nVertex; n++)
                     stream.aIndex.push_back (n + nVertexBase);
               }
            }

            Mesh_BoundExpand (data, src);
         }

         out.aMerged.push_back (std::move (stream));
         GLTF_RENDER_MODEL::MESH_STREAM& live = out.aMerged.back ();
         data.uCount_Vertex = static_cast<uint32_t> (live.aPosition.size () / 3);
         data.pfPosition    = live.aPosition.data ();
         if (!live.aNormal.empty ())
            data.pfNormal = live.aNormal.data ();
         if (!live.aTexCoord.empty ())
            data.pfTexCoord = live.aTexCoord.data ();
         if (!live.aTexCoord1.empty ())
            data.pfTexCoord1 = live.aTexCoord1.data ();
         if (!live.aTangent.empty ())
            data.pfTangent = live.aTangent.data ();
         if (!live.aJoint.empty ())
            data.puJoint = live.aJoint.data ();
         if (!live.aWeight.empty ())
            data.pfWeight = live.aWeight.data ();
         if (!live.aIndex.empty ())
         {
            data.puIndex      = live.aIndex.data ();
            data.uCount_Index = static_cast<uint32_t> (live.aIndex.size ());
         }
      }

      return data;
   }

   void Mesh_MergeSkinnedDraws (GLTF_RENDER_MODEL& out)
   {
      const size_t nCount = out.aMesh.size ();
      if (nCount >= 2)
      {
         std::vector<MESH_DATA> aNext;
         std::vector<uint8_t>   aUsed (nCount, 0);

         out.aMerged.clear ();
         out.aMerged.reserve (nCount);
         aNext.reserve (nCount);

         for (size_t nI = 0; nI < nCount; nI++)
         {
            if (!aUsed[nI])
            {
               if (out.aMesh[nI].nSkin < 0  ||  !out.aMesh[nI].puJoint  ||  !out.aMesh[nI].pfWeight)
               {
                  aNext.push_back (out.aMesh[nI]);
                  aUsed[nI] = 1;
               }
               else
               {
                  std::vector<size_t> aGroup;
                  aGroup.push_back (nI);
                  for (size_t nJ = nI + 1; nJ < nCount; nJ++)
                  {
                     if (!aUsed[nJ]  &&  Mesh_SkinnedCompatible (out.aMesh[nI], out.aMesh[nJ]))
                        aGroup.push_back (nJ);
                  }

                  if (aGroup.size () == 1)
                     aNext.push_back (out.aMesh[nI]);
                  else
                     aNext.push_back (Mesh_ConcatDraws (out, aGroup));

                  for (size_t nG : aGroup)
                     aUsed[nG] = 1;
               }
            }
         }

         out.aMesh = std::move (aNext);
      }
   }

   // World-space (post-draw-transform) AABB of the built draw list, reduced to a
   // center and a bounding-sphere radius so a caller can frame the model.
   // Uses each primitive's CPU AABB (8 corners) instead of walking every vertex.
   void Bounds_Compute (GLTF_RENDER_MODEL& out)
   {
      DPOINT3 dp3Min = {  std::numeric_limits<double>::max (),  std::numeric_limits<double>::max (),  std::numeric_limits<double>::max (), };
      DPOINT3 dp3Max = { -std::numeric_limits<double>::max (), -std::numeric_limits<double>::max (), -std::numeric_limits<double>::max (), };
      bool    bAny   = false;

      for (const MESH_DATA& mesh : out.aMesh)
      {
         if (!mesh.bBound)
            continue;

         const DMATRIX44 mWorld = mesh.mWorld.Double ();

         for (int nCorner = 0; nCorner < 8; nCorner++)
         {
            DPOINT3 dp3Corner = mWorld * DPOINT3 { (nCorner & 1) ? mesh.aBoundMax[0] : mesh.aBoundMin[0], (nCorner & 2) ? mesh.aBoundMax[1] : mesh.aBoundMin[1], (nCorner & 4) ? mesh.aBoundMax[2] : mesh.aBoundMin[2] };

            dp3Min = { std::min (dp3Min.dX, dp3Corner.dX), std::min (dp3Min.dY, dp3Corner.dY), std::min (dp3Min.dZ, dp3Corner.dZ) };
            dp3Max = { std::max (dp3Max.dX, dp3Corner.dX), std::max (dp3Max.dY, dp3Corner.dY), std::max (dp3Max.dZ, dp3Corner.dZ) };
            bAny   = true;
         }
      }

      if (bAny)
      {
         out.dp3Center = ((dp3Min.Vector () + dp3Max.Vector ()) * 0.5).Point ();
         out.dRadius   = 0.5 * (dp3Max - dp3Min).Length ();
      }
   }

   void Mesh_World_Set (MESH_DATA& mesh, const DMATRIX44& mWorld)
   {
      mesh.mWorld = (mWorld * mesh.mWorld.Double ()).Float ();
   }

   double Mat4_MaxColumn (const DMATRIX44& m)
   {
      double dMax = 0.0;

      for (int nCol = 0; nCol < 3; nCol++)
      {
         const double d = std::sqrt (m.adElement[nCol * 4] * m.adElement[nCol * 4] + m.adElement[nCol * 4 + 1] * m.adElement[nCol * 4 + 1] + m.adElement[nCol * 4 + 2] * m.adElement[nCol * 4 + 2]);

         if (d > dMax)
            dMax = d;
      }

      return dMax;
   }

   void External_Copy (GLTF_RENDER_MODEL& out, const GLTF_RENDER_MODEL& child, const DMATRIX44& mInstance)
   {
      for (MESH_DATA mesh : child.aMesh)
      {
         Mesh_World_Set (mesh, mInstance);
         out.aMesh.push_back (mesh);
      }

      for (const GLTF_RENDER_MODEL::GLTF_EXTERNAL_DRAW& draw : child.aExternal)
      {
         GLTF_RENDER_MODEL::GLTF_EXTERNAL_DRAW next = draw;
         double                                dScale = Mat4_MaxColumn (mInstance);

         next.mInstance = mInstance * draw.mInstance;
         next.dp3Center = mInstance * draw.dp3Center;
         next.dRadius   *= dScale;
         out.aExternal.push_back (next);
      }
   }

   // Inverse of the glTF Y-up conversion Rx(+90) alone, without the placement.
   DMATRIX44 Convert_Inverse ()
   {
      DMATRIX44 m = {};

      m.adElement[0]  = 1.0;
      m.adElement[6]  = -1.0;
      m.adElement[9]  = 1.0;
      m.adElement[15] = 1.0;

      return m;
   }

   // The child's own Load needs its buffers and images under the names its JSON
   // uses; the parent's aliases map each name to a uri file it already fetched.
   void Package_External (const DEP::GLTF_FILE& File, const DEP::GLTF_MODEL& model, const std::vector<uint8_t>& aBytes, const DEP::GLTF_EXTERNAL_MAP* pExternal, DEP::GLTF_EXTERNAL_MAP& mapChild)
   {
      std::vector<DEP::GLTF_EXTERNAL> aNeed;
      std::string                     sError;

      if (pExternal  &&  DEP::GLTF::External_List (aBytes.data (), aBytes.size (), aNeed, sError))
      {
         for (const DEP::GLTF_EXTERNAL& Need : aNeed)
         {
            for (const DEP::GLTF_FILE::ALIAS& Alias : File.aAlias)
            {
               if (Alias.sAlias == Need.sUri  &&  Alias.nFile >= 0  &&  Alias.nFile < static_cast<int> (model.aFile.size ()))
               {
                  DEP::GLTF_EXTERNAL_MAP::const_iterator it = pExternal->find (model.aFile[static_cast<size_t> (Alias.nFile)].sUri);

                  if (it != pExternal->end ())
                     mapChild[Need.sUri] = it->second;
               }
            }
         }
      }
   }

   void Node_Walk (GLTF_RENDER_MODEL& out, int nNode, const DMATRIX44& matParent, const DMATRIX44& matInstance, std::unordered_map<int, int>& mapPack, bool& bFail, const DEP::GLTF_EXTERNAL_MAP* pExternal)
   {
      if (!bFail  &&  nNode >= 0  &&  nNode < static_cast<int> (out.model.aNode.size ())  &&  out.model.aNode[nNode].bVisible)
      {
         const DEP::GLTF_NODE& node = out.model.aNode[nNode];
         DMATRIX44 matWorld = matParent * node.transform;

         if (node.nMesh >= 0  &&  node.nMesh < static_cast<int> (out.model.aMesh.size ()))
         {
            // A node with nSkin poses its mesh in joint space. Rest-pose verts stay
            // in model space; GPU skinning applies aBonePalette. mWorld is only
            // matInstance (Y-up convert).
            Mesh_Emit (out, node.nMesh, matWorld, matInstance, node.nSkin, nNode);
         }

         if (node.nExternalAsset >= 0  &&  node.nExternalAsset < static_cast<int> (out.model.aExternalAsset.size ()))
         {
            const int nFile = out.model.aExternalAsset[static_cast<size_t> (node.nExternalAsset)].nFile;

            if (nFile >= 0  &&  nFile < static_cast<int> (out.model.aFile.size ()))
            {
               const DEP::GLTF_FILE& File = out.model.aFile[static_cast<size_t> (nFile)];
               const DMATRIX44       matPlace = matWorld * Convert_Inverse ();

               if (File.nBufferView >= 0)
               {
                  int nPack = -1;
                  std::unordered_map<int, int>::iterator it = mapPack.find (nFile);

                  if (it != mapPack.end ())
                     nPack = it->second;
                  else if (static_cast<size_t> (nFile) < out.model.aFileBytes.size ()  &&  !out.model.aFileBytes[static_cast<size_t> (nFile)].empty ())
                  {
                     DEP::GLTF_MODEL child;
                     std::string     sError;
                     const std::vector<uint8_t>& aBytes = out.model.aFileBytes[static_cast<size_t> (nFile)];
                     DEP::GLTF_EXTERNAL_MAP      mapChild;

                     Package_External (File, out.model, aBytes, pExternal, mapChild);

                     if (DEP::GLTF::Load (aBytes.data (), aBytes.size (), child, sError, mapChild.empty () ? nullptr : &mapChild))
                     {
                        std::unique_ptr<GLTF_RENDER_MODEL> pChild (new GLTF_RENDER_MODEL ());
                        if (Gltf_Render_Model_Build (std::move (child), DMATRIX44::Identity (), *pChild, &mapChild))
                        {
                           nPack = static_cast<int> (out.aPackaged.size ());
                           out.aPackaged.push_back (std::move (pChild));
                           mapPack[nFile] = nPack;
                        }
                        else
                           bFail = true;
                     }
                     else
                        bFail = true;
                  }
                  else
                     bFail = true;

                  if (!bFail  &&  nPack >= 0)
                     External_Copy (out, *out.aPackaged[static_cast<size_t> (nPack)], matPlace);
               }
               else if (!File.sUri.empty ())
               {
                  GLTF_RENDER_MODEL::GLTF_EXTERNAL_DRAW draw;
                  const double dScale = Mat4_MaxColumn (matWorld);

                  draw.sUrl      = File.sUri;
                  draw.mInstance = matPlace;
                  draw.bVolume   = node.bVolume;
                  draw.dp3Center  = matWorld * node.dp3VolumeCenter;
                  draw.dRadius    = node.dVolumeRadius * dScale;
                  out.aExternal.push_back (draw);
               }
            }
         }

         // A hidden node hides its whole subtree (KHR_node_visibility / node.visible).
         for (int nChild : node.aChild)
            Node_Walk (out, nChild, matWorld, matInstance, mapPack, bFail, pExternal);
      }
   }

   void TexCoord_FlipV_Unlit (DEP::GLTF_MODEL& model)
   {
      for (DEP::GLTF_MESH& mesh : model.aMesh)
      {
         for (DEP::GLTF_PRIMITIVE& prim : mesh.aPrimitive)
         {
            bool bUnlit = false;
            if (prim.nMaterial >= 0  &&  prim.nMaterial < static_cast<int> (model.aMaterial.size ()))
               bUnlit = model.aMaterial[static_cast<size_t> (prim.nMaterial)].bUnlit;
            if (bUnlit)
         {
            const size_t nUVCount = prim.aTexCoord.size () / 2;
            for (size_t i = 0; i < nUVCount; i++)
               prim.aTexCoord[i * 2 + 1] = 1.0f - prim.aTexCoord[i * 2 + 1];
               const size_t nUV1Count = prim.aTexCoord1.size () / 2;
               for (size_t i = 0; i < nUV1Count; i++)
                  prim.aTexCoord1[i * 2 + 1] = 1.0f - prim.aTexCoord1[i * 2 + 1];

               // v' = 1 - (v + w dv) = (1 - v) - w dv, so the delta flips sign.
               for (DEP::GLTF_PRIMITIVE::MORPH& morph : prim.aMorph)
               {
                  for (size_t i = 0; i + 1 < morph.aTexCoord.size (); i += 2)
                     morph.aTexCoord[i + 1] = -morph.aTexCoord[i + 1];
                  for (size_t i = 0; i + 1 < morph.aTexCoord1.size (); i += 2)
                     morph.aTexCoord1[i + 1] = -morph.aTexCoord1[i + 1];
               }
            }
         }
      }
   }

   bool Texture_Decoded (const GLTF_RENDER_MODEL& out, int nTex)
   {
      bool bDecoded = false;

      if (nTex >= 0  &&  nTex < static_cast<int> (out.aTexturePixel.size ())
       &&  out.aTextureWidth[nTex] > 0  &&  out.aTextureHeight[nTex] > 0
       &&  out.aTexturePixel[static_cast<size_t> (nTex)].size ()
             == static_cast<size_t> (out.aTextureWidth[nTex]) * static_cast<size_t> (out.aTextureHeight[nTex]) * 4)
         bDecoded = true;

      return bDecoded;
   }

   void Texture_DownscaleMax (int& nWidth, int& nHeight, std::vector<uint8_t>& aPixel, int nMax)
   {
      while ((nWidth > nMax  ||  nHeight > nMax)  &&  nWidth > 0  &&  nHeight > 0
          &&  aPixel.size () == static_cast<size_t> (nWidth) * static_cast<size_t> (nHeight) * 4)
      {
         const int nW2 = (nWidth  > 1) ? (nWidth  / 2) : 1;
         const int nH2 = (nHeight > 1) ? (nHeight / 2) : 1;
         std::vector<uint8_t> aOut (static_cast<size_t> (nW2) * static_cast<size_t> (nH2) * 4);

         for (int nY = 0; nY < nH2; nY++)
         {
            const int nY0 = nY * 2;
            int       nY1 = nY0 + 1;
            if (nY1 >= nHeight)
               nY1 = nY0;

            for (int nX = 0; nX < nW2; nX++)
            {
               const int nX0 = nX * 2;
               int       nX1 = nX0 + 1;
               if (nX1 >= nWidth)
                  nX1 = nX0;

               const size_t n00 = (static_cast<size_t> (nY0) * static_cast<size_t> (nWidth) + static_cast<size_t> (nX0)) * 4;
               const size_t n10 = (static_cast<size_t> (nY0) * static_cast<size_t> (nWidth) + static_cast<size_t> (nX1)) * 4;
               const size_t n01 = (static_cast<size_t> (nY1) * static_cast<size_t> (nWidth) + static_cast<size_t> (nX0)) * 4;
               const size_t n11 = (static_cast<size_t> (nY1) * static_cast<size_t> (nWidth) + static_cast<size_t> (nX1)) * 4;
               const size_t nD  = (static_cast<size_t> (nY)  * static_cast<size_t> (nW2)    + static_cast<size_t> (nX))  * 4;

               for (int nC = 0; nC < 4; nC++)
               {
                  const unsigned nSum = static_cast<unsigned> (aPixel[n00 + nC]) + aPixel[n10 + nC] + aPixel[n01 + nC] + aPixel[n11 + nC];
                  aOut[nD + nC] = static_cast<uint8_t> (nSum / 4);
               }
            }
         }

         aPixel  = std::move (aOut);
         nWidth  = nW2;
         nHeight = nH2;
      }
   }

   // UniVRM often leaves cutout decals marked OPAQUE (eyeline, hair cards,
   // face overlays). 3ds Max / Sketchfab foliage and antenna cards often author
   // BLEND on a binary-alpha PNG. The PNG still carries a real alpha channel;
   // RGB in the discarded texels is typically black, which draws as solid
   // black (OPAQUE) or a ghostly overlay (BLEND with no depth write) when
   // Halogen does not mask. Promote both to MASK when the albedo is a hard
   // cutout. BLEND with a large mid-alpha band (glass, soft smoke) stays BLEND.
   void Alpha_PromoteFromTexture (GLTF_RENDER_MODEL& out)
   {
      for (size_t nMat = 0; nMat < out.model.aMaterial.size (); nMat++)
      {
         DEP::GLTF_MATERIAL& mat = out.model.aMaterial[nMat];
         if (mat.eAlpha == DEP::GLTF_MATERIAL::kOPAQUE
          ||  mat.eAlpha == DEP::GLTF_MATERIAL::kBLEND)
         {
            const int nTex = mat.nBaseColorTexture;
            if (nTex >= 0  &&  nTex < static_cast<int> (out.aTexturePixel.size ())
             &&  out.aTextureWidth[nTex] > 0  &&  out.aTextureHeight[nTex] > 0)
            {
               const std::vector<uint8_t>& aPixel = out.aTexturePixel[static_cast<size_t> (nTex)];
               const size_t nCount = aPixel.size () / 4;
               if (aPixel.size () == static_cast<size_t> (out.aTextureWidth[nTex]) * static_cast<size_t> (out.aTextureHeight[nTex]) * 4
                &&  nCount > 0)
               {
                  bool   bLow  = false;
                  bool   bHigh = false;
                  size_t nMid  = 0;
                  for (size_t nI = 0; nI < nCount; nI++)
                  {
                     const uint8_t nA = aPixel[nI * 4 + 3];
                     if (nA < 128)
                        bLow = true;
                     else if (nA >= 200)
                        bHigh = true;
                     else
                        nMid++;
                     if (bLow  &&  bHigh  &&  mat.eAlpha == DEP::GLTF_MATERIAL::kOPAQUE)
                        break;
                  }
                  if (bLow  &&  bHigh)
                  {
                     if (mat.eAlpha == DEP::GLTF_MATERIAL::kOPAQUE)
                        mat.eAlpha = DEP::GLTF_MATERIAL::kMASK;
                     else if (nMid * 10 < nCount)
                        mat.eAlpha = DEP::GLTF_MATERIAL::kMASK;
                  }
               }
            }
         }
      }
   }

   // Sketchfab / 3ds Max often author a second hull as BLEND with RGB near
   // white and alpha 0 on every texel (or baseColorFactor alpha 0). Filament
   // "transparent" blending expects premultiplied RGB, so that overlay adds
   // full lighting -- a white wash over the real albedo. Do not emit it.
   // Soft-alpha glass (factor or texels with alpha > 0) still draws.
   // KHR_materials_transmission is not a Halogen shader feature: a clear
   // crystal (transmissionFactor ~1, typically OPAQUE white PBR) is the same
   // white plate. Skip it. Partial transmission is drawn as BLEND in Mesh_Emit.
   bool Blend_IsInvisible (const GLTF_RENDER_MODEL& out, int nMat)
   {
      bool bInvisible = false;

      if (nMat >= 0  &&  nMat < static_cast<int> (out.model.aMaterial.size ()))
      {
         const DEP::GLTF_MATERIAL& mat = out.model.aMaterial[static_cast<size_t> (nMat)];
         if (mat.dTransmission >= dTransmission_Clear)
            bInvisible = true;
         else if (mat.eAlpha == DEP::GLTF_MATERIAL::kBLEND)
         {
            if (mat.baseColor[3] <= 0.0f)
               bInvisible = true;
            else
            {
               const uint8_t* pPixel = nullptr;
               size_t         nBytes = 0;
               if (static_cast<size_t> (nMat) < out.aMaterialPixel.size ()
                &&  !out.aMaterialPixel[static_cast<size_t> (nMat)].empty ())
               {
                  pPixel = out.aMaterialPixel[static_cast<size_t> (nMat)].data ();
                  nBytes = out.aMaterialPixel[static_cast<size_t> (nMat)].size ();
               }
               else if (Texture_Decoded (out, mat.nBaseColorTexture))
               {
                  pPixel = out.aTexturePixel[static_cast<size_t> (mat.nBaseColorTexture)].data ();
                  nBytes = out.aTexturePixel[static_cast<size_t> (mat.nBaseColorTexture)].size ();
               }

               if (pPixel  &&  nBytes >= 4)
               {
                  bool bAny = false;
                  for (size_t nI = 3; nI < nBytes; nI += 4)
                  {
                     if (pPixel[nI] != 0)
                     {
                        bAny = true;
                        break;
                     }
                  }
                  if (!bAny)
                     bInvisible = true;
               }
            }
         }
      }

      return bInvisible;
   }

   void Node_Compose (DEP::GLTF_NODE& node)
   {
      node.transform = DMATRIX44::Compose (node.dp3Translation, node.dq4Rotation.Unit (), node.dd3Scale);
   }

   void Rest_FromTrs (const std::vector<DEP::GLTF_NODE>& aNode, std::vector<DMATRIX44>& aRest)
   {
      aRest.resize (aNode.size ());
      for (size_t nI = 0; nI < aNode.size (); nI++)
      {
         const DEP::GLTF_NODE& node = aNode[nI];
         aRest[nI] = DMATRIX44::Compose (node.dp3Translation, node.dq4Rotation.Unit (), node.dd3Scale);
      }
   }

   void Pose_Reset (const DEP::GLTF_MODEL& model, const std::vector<DMATRIX44>& aRest, std::vector<DEP::GLTF_NODE>& aNode)
   {
      if (aNode.size () != model.aNode.size ())
         aNode = model.aNode;
      else
      {
         for (size_t nI = 0; nI < aNode.size (); nI++)
         {
            aNode[nI].dp3Translation = model.aNode[nI].dp3Translation;
            aNode[nI].dq4Rotation    = model.aNode[nI].dq4Rotation;
            aNode[nI].dd3Scale       = model.aNode[nI].dd3Scale;
         }
      }

      if (aRest.size () == aNode.size ())
      {
         for (size_t nI = 0; nI < aNode.size (); nI++)
            aNode[nI].transform = aRest[nI];
      }
      else
      {
         for (DEP::GLTF_NODE& node : aNode)
            Node_Compose (node);
      }
   }

   void Channel_Span (const std::vector<float>& aTime, double dTime, size_t& n0, size_t& n1, double& dU, double& dDt)
   {
      n0 = 0;
      n1 = 0;
      dU = 0.0;
      dDt = 0.0;

      if (aTime.size () == 1)
      {
         n0 = 0;
         n1 = 0;
      }
      else if (!aTime.empty ())
      {
         if (dTime <= aTime[0])
         {
            n0 = 0;
            n1 = 0;
         }
         else if (dTime >= aTime.back ())
         {
            n0 = aTime.size () - 1;
            n1 = n0;
         }
         else
         {
            while (n0 + 1 < aTime.size ()  &&  aTime[n0 + 1] < dTime)
               n0++;
            n1 = n0 + 1;
            dDt = aTime[n1] - aTime[n0];
            if (dDt > 1.0e-12)
               dU = (dTime - aTime[n0]) / dDt;
         }
      }
   }

   void Channel_Read (const DEP::GLTF_CHANNEL& channel, size_t nKey, int nStride, int nSlot, int nComp, double* aOut)
   {
      const size_t nBase = nKey * static_cast<size_t> (nStride) + static_cast<size_t> (nSlot) * static_cast<size_t> (nComp);
      for (int nI = 0; nI < nComp; nI++)
      {
         double dV = 0.0;
         const size_t nIx = nBase + static_cast<size_t> (nI);
         if (nIx < channel.aValue.size ())
            dV = channel.aValue[nIx];
         aOut[nI] = dV;
      }
   }

   void Channel_Cubic (const DEP::GLTF_CHANNEL& channel, size_t n0, size_t n1, double dU, double dDt, int nComp, double* aOut)
   {
      double aV0[4] = {};
      double aB0[4] = {};
      double aV1[4] = {};
      double aA1[4] = {};
      Channel_Read (channel, n0, nComp * 3, 1, nComp, aV0);
      Channel_Read (channel, n0, nComp * 3, 2, nComp, aB0);
      Channel_Read (channel, n1, nComp * 3, 1, nComp, aV1);
      Channel_Read (channel, n1, nComp * 3, 0, nComp, aA1);

      const double dT2 = dU * dU;
      const double dT3 = dT2 * dU;
      const double dC0 =  2.0 * dT3 - 3.0 * dT2 + 1.0;
      const double dC1 =      dT3 - 2.0 * dT2 + dU;
      const double dC2 = -2.0 * dT3 + 3.0 * dT2;
      const double dC3 =      dT3 -       dT2;

      for (int nI = 0; nI < nComp; nI++)
         aOut[nI] = dC0 * aV0[nI] + dC1 * dDt * aB0[nI] + dC2 * aV1[nI] + dC3 * dDt * aA1[nI];
   }

   void Channel_Sample (const DEP::GLTF_CHANNEL& channel, double dTime, int nComp, double* aOut)
   {
      size_t n0 = 0;
      size_t n1 = 0;
      double dU = 0.0;
      double dDt = 0.0;
      Channel_Span (channel.aTime, dTime, n0, n1, dU, dDt);

      const int nStride = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? nComp * 3 : nComp;
      const int nSlot   = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? 1 : 0;

      if (n0 == n1  ||  channel.eInterp == DEP::GLTF_CHANNEL::kSTEP)
         Channel_Read (channel, n0, nStride, nSlot, nComp, aOut);
      else if (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC)
         Channel_Cubic (channel, n0, n1, dU, dDt, nComp, aOut);
      else
      {
         double aA[4] = {};
         double aB[4] = {};
         Channel_Read (channel, n0, nStride, nSlot, nComp, aA);
         Channel_Read (channel, n1, nStride, nSlot, nComp, aB);
         if (nComp == 4)
         {
            DQUAT4 dq4A = { aA[0], aA[1], aA[2], aA[3] };
            DQUAT4 dq4B = { aB[0], aB[1], aB[2], aB[3] };
            DQUAT4 dq4R = dq4A.Interpolate (dq4B, dU);
            aOut[0] = dq4R.dX;
            aOut[1] = dq4R.dY;
            aOut[2] = dq4R.dZ;
            aOut[3] = dq4R.dW;
         }
         else
         {
            for (int nI = 0; nI < nComp; nI++)
               aOut[nI] = aA[nI] + (aB[nI] - aA[nI]) * dU;
         }
      }

      if (nComp == 4)
      {
         DQUAT4 dq4R = DQUAT4 { aOut[0], aOut[1], aOut[2], aOut[3] }.Unit ();
         aOut[0] = dq4R.dX;
         aOut[1] = dq4R.dY;
         aOut[2] = dq4R.dZ;
         aOut[3] = dq4R.dW;
      }
   }

   void Animation_Apply (const DEP::GLTF_ANIMATION& anim, double dTime, std::vector<DEP::GLTF_NODE>& aNode)
   {
      for (const DEP::GLTF_CHANNEL& channel : anim.aChannel)
      {
         if (channel.nNode < 0  ||  channel.nNode >= static_cast<int> (aNode.size ()))
            continue;

         DEP::GLTF_NODE& node = aNode[static_cast<size_t> (channel.nNode)];
         if (channel.ePath == DEP::GLTF_CHANNEL::kROTATION)
         {
            double aV[4] = {};
            Channel_Sample (channel, dTime, 4, aV);
            node.dq4Rotation = { aV[0], aV[1], aV[2], aV[3] };
         }
         else
         {
            double aV[4] = {};
            Channel_Sample (channel, dTime, 3, aV);
            if (channel.ePath == DEP::GLTF_CHANNEL::kSCALE)
               node.dd3Scale = { aV[0], aV[1], aV[2] };
            else
               node.dp3Translation = { aV[0], aV[1], aV[2] };
         }
         Node_Compose (node);
      }
   }

   int Humanoid_Node (const DEP::GLTF_MODEL& model, const std::string& sName)
   {
      int nNode = -1;
      for (const DEP::GLTF_HUMANOID& bone : model.aHumanoid)
      {
         if (bone.sName == sName)
         {
            nNode = bone.nNode;
            break;
         }
      }
      return nNode;
   }

   std::string Humanoid_Name (const DEP::GLTF_MODEL& model, int nNode)
   {
      std::string sName;
      for (const DEP::GLTF_HUMANOID& bone : model.aHumanoid)
      {
         if (bone.nNode == nNode)
         {
            sName = bone.sName;
            break;
         }
      }
      return sName;
   }

   DQUAT4 Quat_Local (const DEP::GLTF_NODE& node)
   {
      return node.dq4Rotation.Unit ();
   }

   void Rest_World (const DEP::GLTF_MODEL& model, std::vector<DEP::GLTF_NODE>& aNode, std::vector<DMATRIX44>& aGlobal, std::vector<int>& aParent)
   {
      aNode = model.aNode;
      for (DEP::GLTF_NODE& node : aNode)
         Node_Compose (node);
      Node_Parents (aNode, aParent);
      Node_Globals (aNode, aGlobal);
   }

   // VRMC_vrm_animation pose compatibility: NormalizedLocalRotation =
   // W * L^-1 * A.local * W^-1, then dest local = L * W^-1 * N * W.
   DQUAT4 Retarget_Rotation (const DQUAT4& dq4A, const DQUAT4& dq4Lsrc, const DQUAT4& dq4Wsrc, const DQUAT4& dq4Ldst, const DQUAT4& dq4Wdst)
   {
      DQUAT4 dq4N = dq4Wsrc * dq4Lsrc.Conjugate () * dq4A * dq4Wsrc.Conjugate ();
      DQUAT4 dq4B = dq4Ldst * dq4Wdst.Conjugate () * dq4N * dq4Wdst;
      return dq4B.Unit ();
   }

   DPOINT3 Retarget_HipsT (const DPOINT3& dp3Local, const DMATRIX44& matParentSrc, const DMATRIX44& matParentDstInv, double dScale)
   {
      DPOINT3 dp3World = ((matParentSrc * dp3Local).Vector () * dScale).Point ();
      return matParentDstInv * dp3World;
   }

   void Channel_RetargetRotation (DEP::GLTF_CHANNEL& channel, const DQUAT4& dq4Lsrc, const DQUAT4& dq4Wsrc, const DQUAT4& dq4Ldst, const DQUAT4& dq4Wdst)
   {
      const int nComp   = 4;
      const int nStride = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? nComp * 3 : nComp;
      const int nSlot   = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? 3 : 1;
      for (size_t nKey = 0; nKey < channel.aTime.size (); nKey++)
      {
         for (int nI = 0; nI < nSlot; nI++)
         {
            const size_t nBase = nKey * static_cast<size_t> (nStride) + static_cast<size_t> (nI) * static_cast<size_t> (nComp);
            if (nBase + 3 < channel.aValue.size ())
            {
               DQUAT4 dq4A = { channel.aValue[nBase], channel.aValue[nBase + 1], channel.aValue[nBase + 2], channel.aValue[nBase + 3] };
               DQUAT4 dq4B = Retarget_Rotation (dq4A, dq4Lsrc, dq4Wsrc, dq4Ldst, dq4Wdst);
               channel.aValue[nBase]     = static_cast<float> (dq4B.dX);
               channel.aValue[nBase + 1] = static_cast<float> (dq4B.dY);
               channel.aValue[nBase + 2] = static_cast<float> (dq4B.dZ);
               channel.aValue[nBase + 3] = static_cast<float> (dq4B.dW);
            }
         }
      }
   }

   void Channel_RetargetHipsT (DEP::GLTF_CHANNEL& channel, const DMATRIX44& matParentSrc, const DMATRIX44& matParentDstInv, double dScale)
   {
      const int nComp   = 3;
      const int nStride = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? nComp * 3 : nComp;
      const int nSlot   = (channel.eInterp == DEP::GLTF_CHANNEL::kCUBIC) ? 3 : 1;
      for (size_t nKey = 0; nKey < channel.aTime.size (); nKey++)
      {
         for (int nI = 0; nI < nSlot; nI++)
         {
            const size_t nBase = nKey * static_cast<size_t> (nStride) + static_cast<size_t> (nI) * static_cast<size_t> (nComp);
            if (nBase + 2 < channel.aValue.size ())
            {
               DPOINT3 dp3A = { channel.aValue[nBase], channel.aValue[nBase + 1], channel.aValue[nBase + 2] };
               DPOINT3 dp3B = Retarget_HipsT (dp3A, matParentSrc, matParentDstInv, dScale);
               channel.aValue[nBase]     = static_cast<float> (dp3B.dX);
               channel.aValue[nBase + 1] = static_cast<float> (dp3B.dY);
               channel.aValue[nBase + 2] = static_cast<float> (dp3B.dZ);
            }
         }
      }
   }

   void Mesh_PoseWorlds (const GLTF_RENDER_MODEL& render, const std::vector<DMATRIX44>& aGlobal, std::vector<FMATRIX44>& aMeshWorld)
   {
      aMeshWorld.resize (render.aMesh.size ());
      for (size_t nI = 0; nI < render.aMesh.size (); nI++)
      {
         const MESH_DATA& draw = render.aMesh[nI];
         DMATRIX44 mWorld;
         if (draw.nSkin >= 0
          ||  draw.nNode < 0
          ||  draw.nNode >= static_cast<int> (aGlobal.size ()))
         {
            mWorld = draw.mWorld.Double ();
         }
         else
            mWorld = render.mConvert * aGlobal[static_cast<size_t> (draw.nNode)];

         aMeshWorld[nI] = mWorld.Float ();
      }
   }

   // Same retarget OpenNexus uses for Mixamo clips on a VRM (loadMixamoAnimation.js).
   // qNorm = qSrcParentWorld * qAnimLocal * inv(qSrcWorld)
   // VRM 0 then negates X and Z. Raw bone local is
   // inv(qDstParentWorld) * qNorm * qDstParentWorld * qDstRestLocal.
   void Bake_MixamoVrmRotations (const DEP::GLTF_ANIMATION& animSrc,
      const std::vector<DEP::GLTF_NODE>& aNodeDst, const std::vector<DMATRIX44>& aGlobalSrc,
      const std::vector<DMATRIX44>& aGlobalDst, const std::vector<int>& aParentSrc,
      const std::vector<int>& aParentDst, const std::vector<std::pair<int, int>>& aBone,
      bool bLegacyVrm, DEP::GLTF_ANIMATION& animOut)
   {
      if (aBone.empty ())
         return;

      const int nSrc = static_cast<int> (aGlobalSrc.size ());
      const int nDst = static_cast<int> (aGlobalDst.size ());
      std::vector<DQUAT4> aQSrc (static_cast<size_t> (nSrc), DQUAT4::Identity ());
      std::vector<DQUAT4> aQDst (static_cast<size_t> (nDst), DQUAT4::Identity ());
      for (int nI = 0; nI < nSrc; nI++)
         aQSrc[static_cast<size_t> (nI)] = Mat4_Rotation (aGlobalSrc[static_cast<size_t> (nI)]);
      for (int nI = 0; nI < nDst; nI++)
         aQDst[static_cast<size_t> (nI)] = Mat4_Rotation (aGlobalDst[static_cast<size_t> (nI)]);

      for (const std::pair<int, int>& bone : aBone)
      {
         const DEP::GLTF_CHANNEL* pSrc = nullptr;
         for (const DEP::GLTF_CHANNEL& channel : animSrc.aChannel)
         {
            if (channel.ePath == DEP::GLTF_CHANNEL::kROTATION && channel.nNode == bone.first)
            {
               pSrc = &channel;
               break;
            }
         }
         if (!pSrc || bone.second < 0 || bone.second >= nDst || bone.second >= static_cast<int> (aNodeDst.size ()))
            continue;

         const int nSrcParent = (bone.first >= 0 && bone.first < static_cast<int> (aParentSrc.size ()))
            ? aParentSrc[static_cast<size_t> (bone.first)] : -1;
         const int nDstParent = (bone.second >= 0 && bone.second < static_cast<int> (aParentDst.size ()))
            ? aParentDst[static_cast<size_t> (bone.second)] : -1;
         const DQUAT4 dq4SrcParent = (nSrcParent >= 0 && nSrcParent < nSrc) ? aQSrc[static_cast<size_t> (nSrcParent)] : DQUAT4::Identity ();
         const DQUAT4 dq4SrcWorld  = (bone.first >= 0 && bone.first < nSrc) ? aQSrc[static_cast<size_t> (bone.first)] : DQUAT4::Identity ();
         const DQUAT4 dq4DstParent = (nDstParent >= 0 && nDstParent < nDst) ? aQDst[static_cast<size_t> (nDstParent)] : DQUAT4::Identity ();
         const DEP::GLTF_NODE& nodeDst = aNodeDst[static_cast<size_t> (bone.second)];
         const DQUAT4 dq4DstRest = nodeDst.dq4Rotation;

         const bool bCubic = (pSrc->eInterp == DEP::GLTF_CHANNEL::kCUBIC);
         const int nStride = bCubic ? 12 : 4;
         const int nValueOff = bCubic ? 4 : 0;

         DEP::GLTF_CHANNEL channel;
         channel.nNode   = bone.second;
         channel.ePath   = DEP::GLTF_CHANNEL::kROTATION;
         channel.eInterp = DEP::GLTF_CHANNEL::kLINEAR;
         channel.aTime   = pSrc->aTime;
         channel.aValue.reserve (pSrc->aTime.size () * 4);

         for (size_t nKey = 0; nKey < pSrc->aTime.size (); nKey++)
         {
            const size_t nBase = nKey * static_cast<size_t> (nStride) + static_cast<size_t> (nValueOff);
            DQUAT4 dq4Anim = DQUAT4::Identity ();
            if (nBase + 3 < pSrc->aValue.size ())
               dq4Anim = { pSrc->aValue[nBase], pSrc->aValue[nBase + 1], pSrc->aValue[nBase + 2], pSrc->aValue[nBase + 3] };

            DQUAT4 dq4Norm = (dq4SrcParent * dq4Anim * dq4SrcWorld.Conjugate ()).Unit ();
            if (bLegacyVrm)
            {
               dq4Norm.dX = -dq4Norm.dX;
               dq4Norm.dZ = -dq4Norm.dZ;
               dq4Norm = dq4Norm.Unit ();
            }
            DQUAT4 dq4Raw = (dq4DstParent.Conjugate () * dq4Norm * dq4DstParent * dq4DstRest).Unit ();
            if (!channel.aValue.empty ())
            {
               const size_t nPrev = channel.aValue.size () - 4;
               const double dDot = channel.aValue[nPrev] * dq4Raw.dX
                  + channel.aValue[nPrev + 1] * dq4Raw.dY
                  + channel.aValue[nPrev + 2] * dq4Raw.dZ
                  + channel.aValue[nPrev + 3] * dq4Raw.dW;
               if (dDot < 0.0)
               {
                  dq4Raw.dX = -dq4Raw.dX;
                  dq4Raw.dY = -dq4Raw.dY;
                  dq4Raw.dZ = -dq4Raw.dZ;
                  dq4Raw.dW = -dq4Raw.dW;
               }
            }
            channel.aValue.push_back (static_cast<float> (dq4Raw.dX));
            channel.aValue.push_back (static_cast<float> (dq4Raw.dY));
            channel.aValue.push_back (static_cast<float> (dq4Raw.dZ));
            channel.aValue.push_back (static_cast<float> (dq4Raw.dW));
         }

         if (!channel.aTime.empty ())
            animOut.aChannel.push_back (std::move (channel));
      }
   }

}

int SNEEZE::Gltf_Render_ApplyLipSync (GLTF_RENDER_MODEL& render, const float* pWeight, int nWeight)
{
   int nDraw = 0;
   if (!pWeight || nWeight <= 0)
      return 0;

   for (DEP::GLTF_MESH& mesh : render.model.aMesh)
   {
      for (DEP::GLTF_PRIMITIVE& prim : mesh.aPrimitive)
      {
         if (prim.aViseme.empty () || prim.aPositionRest.size () != prim.aPosition.size ())
            continue;
         const size_t nFloat = prim.aPosition.size ();
         float* pLive = prim.aPosition.data ();
         const float* pRest = prim.aPositionRest.data ();
         std::memcpy (pLive, pRest, nFloat * sizeof (float));
         for (const DEP::GLTF_PRIMITIVE::GLTF_VISEME& vis : prim.aViseme)
         {
            if (vis.nSlot < 0 || vis.nSlot >= nWeight || vis.aDelta.size () != nFloat)
               continue;
            const float fScale = pWeight[vis.nSlot] * vis.fBind;
            if (fScale == 0.0f)
               continue;
            for (size_t nI = 0; nI < nFloat; nI++)
               pLive[nI] += fScale * vis.aDelta[nI];
         }
         for (MESH_DATA& draw : render.aMesh)
         {
            if (draw.pfPosition == pLive)
            {
               draw.uPositionGen++;
               nDraw++;
            }
         }
      }
   }

   return nDraw;
}

void SNEEZE::Gltf_Tile_Normals (GLTF_RENDER_MODEL& Model)
{
   const double dCenter = Model.dp3Center.Vector ().Length ();

   if (dCenter > 1.0e5)
   {
      std::vector<float*> aDone;

      for (MESH_DATA& mesh : Model.aMesh)
      {
         bool bSeen = mesh.eTopology != DEP::GLTF_PRIMITIVE::kTRIANGLES  ||  mesh.pfPosition == nullptr  ||  mesh.pfNormal == nullptr  ||  mesh.uCount_Vertex < 3;

         if (!bSeen)
         {
            for (float* pSeen : aDone)
            {
               if (pSeen == mesh.pfNormal)
                  bSeen = true;
            }
         }

         if (!bSeen)
         {
            float*          pNormal   = const_cast<float*> (mesh.pfNormal);
            const DMATRIX33 dm33Local = mesh.mWorld.Cartesian ().Double ().Transpose ();

            aDone.push_back (pNormal);

            for (uint32_t nV = 0; nV < mesh.uCount_Vertex; nV++)
            {
               const float*   pP        = mesh.pfPosition + static_cast<size_t> (nV) * 3;
               const DVECTOR3 dv3World  = (mesh.mWorld * FPOINT3 { pP[0], pP[1], pP[2] }).Double ().Vector ();
               const DVECTOR3 dv3Radial = (dv3World.Length () > 0.0) ? dv3World.Unit () : DVECTOR3 { 0.0, 0.0, 1.0 };
               const DVECTOR3 dv3Normal = (dm33Local * dv3Radial).Unit ();

               pNormal[static_cast<size_t> (nV) * 3 + 0] = static_cast<float> (dv3Normal.dX);
               pNormal[static_cast<size_t> (nV) * 3 + 1] = static_cast<float> (dv3Normal.dY);
               pNormal[static_cast<size_t> (nV) * 3 + 2] = static_cast<float> (dv3Normal.dZ);
            }
         }
      }
   }
}

bool SNEEZE::Gltf_Render_Model_Build (DEP::GLTF_MODEL model, const DMATRIX44& matPlacement, GLTF_RENDER_MODEL& out, const DEP::GLTF_EXTERNAL_MAP* pExternal)
{
   out = GLTF_RENDER_MODEL ();
   out.model = std::move (model);

   size_t nTexture = out.model.aTexture.size ();
   out.aTexturePixel.resize (nTexture);
   out.aTextureWidth.assign (nTexture, 0);
   out.aTextureHeight.assign (nTexture, 0);

   std::vector<char> abNeed (nTexture, 0);
   for (const DEP::GLTF_MATERIAL& mat : out.model.aMaterial)
   {
      if (mat.nBaseColorTexture >= 0  &&  mat.nBaseColorTexture < static_cast<int> (nTexture))
         abNeed[static_cast<size_t> (mat.nBaseColorTexture)] = 1;
      if (mat.nEmissiveTexture >= 0  &&  mat.nEmissiveTexture < static_cast<int> (nTexture))
         abNeed[static_cast<size_t> (mat.nEmissiveTexture)] = 1;
      if (mat.nMetallicRoughnessTexture >= 0  &&  mat.nMetallicRoughnessTexture < static_cast<int> (nTexture))
         abNeed[static_cast<size_t> (mat.nMetallicRoughnessTexture)] = 1;
      if (mat.nNormalTexture >= 0  &&  mat.nNormalTexture < static_cast<int> (nTexture))
         abNeed[static_cast<size_t> (mat.nNormalTexture)] = 1;
      if (mat.nOcclusionTexture >= 0  &&  mat.nOcclusionTexture < static_cast<int> (nTexture))
         abNeed[static_cast<size_t> (mat.nOcclusionTexture)] = 1;
   }
   for (size_t i = 0; i < nTexture; i++)
   {
      if (abNeed[i])
      {
      IMAGE::Decode (out.model.aTexture[i].aEncoded, out.aTextureWidth[i], out.aTextureHeight[i], out.aTexturePixel[i]);
         Texture_DownscaleMax (out.aTextureWidth[i], out.aTextureHeight[i], out.aTexturePixel[i], 1024);
      }
   }

   Alpha_PromoteFromTexture (out);

   // physicallyBased.mat is compiled with flipUV false (gltfio). Unlit keeps
   // Filament's default flip, so only unlit primitives need the CPU V-flip.
   TexCoord_FlipV_Unlit (out.model);

   // Concatenate same-material primitives within each mesh before emit so
   // kit-style glTFs become one ANARI surface per material. Must run on the
   // CPU model (not the flattened draw list) so two nodes that instance the
   // same rigid mesh still share vertex pointers. Skinned same-material
   // primitives on different meshes are concatenated after emit.
   Model_MergeSameMaterial (out.model);

   // glTF is right-handed Y-up; Sneeze's world is right-handed Z-up. Convert every
   // imported model here at the import edge (Rx +90 deg: glTF (x,y,z) -> (x,-z,y)) so
   // a model's own +Y-up becomes world +Z-up. The fabric author's node rotation then
   // aims the (artist-arbitrary) facing from that aligned starting point.
   DMATRIX44 matConvert =
   { {
      1.0,  0.0, 0.0, 0.0,
      0.0,  0.0, 1.0, 0.0,
      0.0, -1.0, 0.0, 0.0,
      0.0,  0.0, 0.0, 1.0,
   } };
   DMATRIX44 matRoot = matPlacement * matConvert;
   out.mConvert = matRoot;

   Constraint_Apply (out.model);
   Rest_FromTrs (out.model.aNode, out.aRest);

   std::vector<DMATRIX44> aGlobal;
   Node_Globals (out.model.aNode, aGlobal);

   out.aBonePalette.resize (out.model.aSkin.size ());
   for (size_t nSkin = 0; nSkin < out.model.aSkin.size (); nSkin++)
   {
      std::vector<DMATRIX44> aPalette;
      Skin_Palette (out.model.aSkin[nSkin], aGlobal, aPalette);
      Palette_Pack (aPalette, out.aBonePalette[nSkin]);
   }

   bool bFail = false;
   std::unordered_map<int, int> mapPack;

   for (int nRoot : out.model.aRoot)
      Node_Walk (out, nRoot, matRoot, matRoot, mapPack, bFail, pExternal);

   // The packaged bytes were only needed to build the children.
   std::vector<std::vector<uint8_t>> ().swap (out.model.aFileBytes);

   Mesh_MergeSkinnedDraws (out);
   Bounds_Compute (out);

   return !bFail  &&  (!out.aMesh.empty ()  ||  !out.aExternal.empty ());
}

bool SNEEZE::Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, uint32_t nClip, double dTime, std::vector<std::vector<float>>& aPalette)
{
   bool bResult = false;

   const DEP::GLTF_MODEL& model = render.model;
   if (nClip < model.aAnimation.size ())
      bResult = Gltf_Render_Model_Pose (render, model.aAnimation[nClip], dTime, aPalette);

   return bResult;
}

bool SNEEZE::Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, const DEP::GLTF_ANIMATION& anim, double dTime, std::vector<std::vector<float>>& aPalette)
{
   std::vector<DEP::GLTF_NODE> aNode;
   return Gltf_Render_Model_Pose (render, anim, dTime, aNode, aPalette);
}

bool SNEEZE::Gltf_Render_Model_Pose (const GLTF_RENDER_MODEL& render, const DEP::GLTF_ANIMATION& anim, double dTime, std::vector<DEP::GLTF_NODE>& aNode, std::vector<std::vector<float>>& aPalette, std::vector<FMATRIX44>* pMeshWorld)
{
   bool bResult = false;

   const DEP::GLTF_MODEL& model = render.model;
   if (!model.aSkin.empty ()  ||  !anim.aChannel.empty ())
   {
      Pose_Reset (model, render.aRest, aNode);

      const std::vector<DMATRIX44>* pRest = &render.aRest;
      std::vector<DMATRIX44> aRestLocal;
      if (pRest->size () != aNode.size ())
      {
         Rest_FromTrs (aNode, aRestLocal);
         pRest = &aRestLocal;
      }

      Animation_Apply (anim, dTime, aNode);
      Constraint_ApplyNodes (aNode, model.aConstraint, *pRest);

      std::vector<DMATRIX44> aGlobal;
      Node_Globals (aNode, aGlobal);

      if (!model.aSkin.empty ())
      {
         aPalette.resize (model.aSkin.size ());
         for (size_t nSkin = 0; nSkin < model.aSkin.size (); nSkin++)
         {
            std::vector<DMATRIX44> aPacked;
            Skin_Palette (model.aSkin[nSkin], aGlobal, aPacked);
            Palette_Pack (aPacked, aPalette[nSkin]);
         }
      }

      if (pMeshWorld)
         Mesh_PoseWorlds (render, aGlobal, *pMeshWorld);

      bResult = true;
   }

   return bResult;
}

bool SNEEZE::Gltf_Render_ApplyHumanoidRotations (const GLTF_RENDER_MODEL& render, std::vector<DEP::GLTF_NODE>& aNode, std::vector<std::vector<float>>& aPalette, std::vector<ECLIPS3::FMATRIX44>* pMeshWorld, const GLTF_HUMANOID_ROT* pRot, int nRot)
{
   if (!pRot  ||  nRot <= 0  ||  aNode.empty ())
      return false;

   const DEP::GLTF_MODEL& model = render.model;
   bool bAny = false;
   for (int nI = 0; nI < nRot; nI++)
   {
      if (!pRot[nI].sName  ||  !pRot[nI].sName[0])
         continue;
      const int nNode = Humanoid_Node (model, pRot[nI].sName);
      if (nNode < 0  ||  nNode >= static_cast<int> (aNode.size ()))
         continue;
      DEP::GLTF_NODE& node = aNode[static_cast<size_t> (nNode)];
      node.dq4Rotation = { pRot[nI].qx, pRot[nI].qy, pRot[nI].qz, pRot[nI].qw };
      Node_Compose (node);
      bAny = true;
   }
   if (!bAny)
      return false;

   std::vector<DMATRIX44> aGlobal;
   Node_Globals (aNode, aGlobal);
   if (!model.aSkin.empty ())
   {
      aPalette.resize (model.aSkin.size ());
      for (size_t nSkin = 0; nSkin < model.aSkin.size (); nSkin++)
      {
         std::vector<DMATRIX44> aPacked;
         Skin_Palette (model.aSkin[nSkin], aGlobal, aPacked);
         Palette_Pack (aPacked, aPalette[nSkin]);
      }
   }
   if (pMeshWorld)
      Mesh_PoseWorlds (render, aGlobal, *pMeshWorld);
   return true;
}

bool SNEEZE::Gltf_Vrma_Retarget (const DEP::GLTF_MODEL& modelSrc, const DEP::GLTF_MODEL& modelDst, DEP::GLTF_ANIMATION& animOut)
{
   bool bResult = false;

   animOut = DEP::GLTF_ANIMATION ();

   if (!modelSrc.aAnimation.empty ()  &&  !modelSrc.aHumanoid.empty ()  &&  !modelDst.aHumanoid.empty ())
   {
      const DEP::GLTF_ANIMATION& animSrc = modelSrc.aAnimation[0];
      std::vector<DEP::GLTF_NODE> aNodeSrc;
      std::vector<DEP::GLTF_NODE> aNodeDst;
      std::vector<DMATRIX44> aGlobalSrc;
      std::vector<DMATRIX44> aGlobalDst;
      std::vector<int>       aParentSrc;
      std::vector<int>       aParentDst;
      Rest_World (modelSrc, aNodeSrc, aGlobalSrc, aParentSrc);
      Rest_World (modelDst, aNodeDst, aGlobalDst, aParentDst);

      const int nHipsSrc = Humanoid_Node (modelSrc, "hips");
      const int nHipsDst = Humanoid_Node (modelDst, "hips");
      double dScale = 1.0;
      if (nHipsSrc >= 0  &&  nHipsSrc < static_cast<int> (aGlobalSrc.size ())
       &&  nHipsDst >= 0  &&  nHipsDst < static_cast<int> (aGlobalDst.size ()))
      {
         const double dYsrc = aGlobalSrc[static_cast<size_t> (nHipsSrc)].adElement[13];
         const double dYdst = aGlobalDst[static_cast<size_t> (nHipsDst)].adElement[13];
         if (std::fabs (dYsrc) > 1.0e-3)
            dScale = dYdst / dYsrc;
      }

      DMATRIX44 matHipsParentSrc    = DMATRIX44::Identity ();
      DMATRIX44 matHipsParentDstInv = DMATRIX44::Identity ();
      if (nHipsSrc >= 0  &&  nHipsSrc < static_cast<int> (aParentSrc.size ()))
      {
         const int nParent = aParentSrc[static_cast<size_t> (nHipsSrc)];
         if (nParent >= 0  &&  nParent < static_cast<int> (aGlobalSrc.size ()))
            matHipsParentSrc = aGlobalSrc[static_cast<size_t> (nParent)];
      }
      if (nHipsDst >= 0  &&  nHipsDst < static_cast<int> (aParentDst.size ()))
      {
         const int nParent = aParentDst[static_cast<size_t> (nHipsDst)];
         if (nParent >= 0  &&  nParent < static_cast<int> (aGlobalDst.size ()))
            matHipsParentDstInv = aGlobalDst[static_cast<size_t> (nParent)].Inverse ();
      }

      animOut.sName     = animSrc.sName;
      animOut.dDuration = animSrc.dDuration;

      const int nNodeSrc = static_cast<int> (aNodeSrc.size ());
      const int nNodeDst = static_cast<int> (aNodeDst.size ());
      std::vector<std::pair<int, int>> aBone;
      std::vector<uint8_t> abBoneSeen (static_cast<size_t> (nNodeDst), 0);

      for (const DEP::GLTF_CHANNEL& channelSrc : animSrc.aChannel)
      {
         if (channelSrc.nNode < 0  ||  channelSrc.nNode >= nNodeSrc)
            continue;
         if (channelSrc.ePath == DEP::GLTF_CHANNEL::kSCALE)
            continue;

         const std::string sBone = Humanoid_Name (modelSrc, channelSrc.nNode);
         if (sBone.empty ()  ||  sBone == "leftEye"  ||  sBone == "rightEye")
            continue;

         const int nDst = Humanoid_Node (modelDst, sBone);
         if (nDst < 0  ||  nDst >= nNodeDst)
            continue;

         if (channelSrc.ePath == DEP::GLTF_CHANNEL::kROTATION)
         {
            if (!abBoneSeen[static_cast<size_t> (nDst)])
            {
               abBoneSeen[static_cast<size_t> (nDst)] = 1;
               aBone.push_back ({ channelSrc.nNode, nDst });
            }
            continue;
         }

         if (sBone != "hips")
            continue;

         DEP::GLTF_CHANNEL channel = channelSrc;
         channel.nNode = nDst;

         if (channel.ePath == DEP::GLTF_CHANNEL::kROTATION)
         {
            const DQUAT4 dq4Lsrc = Quat_Local (aNodeSrc[static_cast<size_t> (channelSrc.nNode)]);
            const DQUAT4 dq4Wsrc = Mat4_Rotation (aGlobalSrc[static_cast<size_t> (channelSrc.nNode)]);
            const DQUAT4 dq4Ldst = Quat_Local (aNodeDst[static_cast<size_t> (nDst)]);
            const DQUAT4 dq4Wdst = Mat4_Rotation (aGlobalDst[static_cast<size_t> (nDst)]);
            Channel_RetargetRotation (channel, dq4Lsrc, dq4Wsrc, dq4Ldst, dq4Wdst);
         }
         else
            Channel_RetargetHipsT (channel, matHipsParentSrc, matHipsParentDstInv, dScale);
         animOut.aChannel.push_back (std::move (channel));
      }

      Bake_MixamoVrmRotations (animSrc, aNodeDst, aGlobalSrc, aGlobalDst, aParentSrc, aParentDst, aBone, modelDst.bLegacyVrm, animOut);

      bResult = !animOut.aChannel.empty ();
      if (!bResult)
         animOut = DEP::GLTF_ANIMATION ();
   }

   return bResult;
}

bool SNEEZE::Gltf_Render_Model_Acquire (const std::string& sKey, GLTF_RENDER_MODEL*& pOut)
{
   bool bResult = false;

   pOut = nullptr;

   if (!sKey.empty ())
   {
      std::lock_guard<std::mutex> guard (s_mutexCache);
      auto it = s_mapCache.find (sKey);
      if (it != s_mapCache.end ())
      {
         it->second->nRef++;
         pOut = it->second->pModel;
         bResult = true;
      }
   }

   return bResult;
}

void SNEEZE::Gltf_Render_Model_Publish (GLTF_RENDER_MODEL* pModel, const std::string& sKey, GLTF_RENDER_MODEL*& pOut)
{
   pOut = pModel;

   if (pModel  &&  !sKey.empty ())
   {
      std::lock_guard<std::mutex> guard (s_mutexCache);
      auto it = s_mapCache.find (sKey);
      if (it != s_mapCache.end ())
      {
         it->second->nRef++;
         pOut = it->second->pModel;
         delete pModel;
      }
      else
      {
         MODEL_CACHE_ENTRY* pEntry = new MODEL_CACHE_ENTRY ();
         pEntry->pModel = pModel;
         pEntry->nRef   = 1;
         pEntry->sKey   = sKey;
         s_mapCache[sKey] = pEntry;
         s_mapCacheByPtr[pModel] = pEntry;
      }
   }
}

void SNEEZE::Gltf_Render_Model_Release (GLTF_RENDER_MODEL* pModel)
{
   if (pModel)
   {
      bool bCached = false;

      {
         std::lock_guard<std::mutex> guard (s_mutexCache);
         auto it = s_mapCacheByPtr.find (pModel);
         if (it != s_mapCacheByPtr.end ())
         {
            MODEL_CACHE_ENTRY* pEntry = it->second;
            bCached = true;
            pEntry->nRef--;
            if (pEntry->nRef <= 0)
            {
               s_mapCache.erase (pEntry->sKey);
               s_mapCacheByPtr.erase (it);
               delete pEntry->pModel;
               delete pEntry;
            }
         }
      }

      if (!bCached)
         delete pModel;
   }
}

void SNEEZE::Gltf_Render_Model_ClearCache ()
{
   std::lock_guard<std::mutex> guard (s_mutexCache);
   for (auto& pair : s_mapCache)
   {
      delete pair.second->pModel;
      delete pair.second;
   }
   s_mapCache.clear ();
   s_mapCacheByPtr.clear ();
}
