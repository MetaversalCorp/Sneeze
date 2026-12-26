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

#include <Sneeze.h>
#include "gltf/Gltf.h"
#include "context/viewport/Viewport.h"
#include "scene/UrlResolve.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace ECLIPS3;

#ifndef SNEEZE_TEST_DATA_DIR
#define SNEEZE_TEST_DATA_DIR "tests/data"
#endif

static int nPassed = 0;
static int nFailed = 0;

static void Check (bool bCondition, const char* szName)
{
   if (bCondition)
   {
      std::printf ("  PASS: %s\n", szName);
      nPassed++;
   }
   else
   {
      std::printf ("  FAIL: %s\n", szName);
      nFailed++;
   }
}

static bool ReadFile (const std::string& sPath, std::vector<uint8_t>& aBytes)
{
   bool bResult = false;

   std::ifstream file (sPath, std::ios::binary | std::ios::ate);
   if (file.is_open ())
   {
      std::streamsize nSize = file.tellg ();
      file.seekg (0, std::ios::beg);

      aBytes.resize (static_cast<size_t> (nSize));
      if (nSize > 0  &&  file.read (reinterpret_cast<char*> (aBytes.data ()), nSize))
         bResult = true;
   }

   return bResult;
}

// ---------------------------------------------------------------------------
// Test 1: Reject empty input
// ---------------------------------------------------------------------------
static void TestEmptyInput ()
{
   std::printf ("\n[Test 1] Reject empty input\n");

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;

   bool bOk = SNEEZE::DEP::GLTF::Load (nullptr, 0, model, sError);
   Check (!bOk, "Empty data rejected");
   Check (!sError.empty (), "Error string populated");
}

// ---------------------------------------------------------------------------
// Test 2: Reject garbage bytes
// ---------------------------------------------------------------------------
static void TestGarbageInput ()
{
   std::printf ("\n[Test 2] Reject garbage bytes\n");

   std::vector<uint8_t> aGarbage = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11, 0x22, 0x33, };

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;

   bool bOk = SNEEZE::DEP::GLTF::Load (aGarbage.data (), aGarbage.size (), model, sError);
   Check (!bOk, "Garbage data rejected");
}

// ---------------------------------------------------------------------------
// Test 3: Load a real GLB and validate the mapped model
// ---------------------------------------------------------------------------
static void TestLoadGlb ()
{
   std::printf ("\n[Test 3] Load a real GLB\n");

   std::string sPath = std::string (SNEEZE_TEST_DATA_DIR) + "/../glb/model.glb";

   std::vector<uint8_t> aBytes;
   bool bRead = ReadFile (sPath, aBytes);
   Check (bRead, "Sample GLB read from disk");
   if (!bRead)
   {
      std::printf ("    (expected at %s)\n", sPath.c_str ());
      return;
   }

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;

   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "GLB parsed and mapped");
   if (!bOk)
   {
      std::printf ("    error: %s\n", sError.c_str ());
      return;
   }

   std::printf ("    meshes=%zu materials=%zu textures=%zu nodes=%zu roots=%zu\n",
      model.aMesh.size (), model.aMaterial.size (), model.aTexture.size (),
      model.aNode.size (), model.aRoot.size ());

   Check (!model.aMesh.empty (), "Model has at least one mesh");
   Check (!model.aNode.empty (), "Model has at least one node");
   Check (!model.aRoot.empty (), "Default scene has at least one root node");

   size_t nPrimitives = 0;
   size_t nPositions  = 0;
   size_t nIndices    = 0;
   bool   bPosTriples = true;
   bool   bUvPairs    = true;
   bool   bNormalsMatchPositions = true;

   for (const SNEEZE::DEP::GLTF_MESH& mesh : model.aMesh)
   {
      for (const SNEEZE::DEP::GLTF_PRIMITIVE& prim : mesh.aPrimitive)
      {
         nPrimitives++;
         nPositions += prim.aPosition.size () / 3;
         nIndices   += prim.aIndex.size ();

         if (prim.aPosition.size () % 3 != 0)
            bPosTriples = false;
         if (prim.aTexCoord.size () % 2 != 0)
            bUvPairs = false;
         if (!prim.aNormal.empty ()  &&  prim.aNormal.size () != prim.aPosition.size ())
            bNormalsMatchPositions = false;
      }
   }

   std::printf ("    primitives=%zu vertices=%zu indices=%zu\n", nPrimitives, nPositions, nIndices);

   Check (nPrimitives > 0, "Model has at least one primitive");
   Check (nPositions > 0, "Primitives carry vertex positions");
   Check (bPosTriples, "Position stream is a multiple of 3");
   Check (bUvPairs, "TexCoord stream is a multiple of 2");
   Check (bNormalsMatchPositions, "Normal stream length matches position stream");

   bool bMaterialRefsValid = true;
   bool bTextureRefsValid  = true;
   for (const SNEEZE::DEP::GLTF_MESH& mesh : model.aMesh)
      for (const SNEEZE::DEP::GLTF_PRIMITIVE& prim : mesh.aPrimitive)
         if (prim.nMaterial >= static_cast<int> (model.aMaterial.size ()))
            bMaterialRefsValid = false;

   for (const SNEEZE::DEP::GLTF_MATERIAL& material : model.aMaterial)
   {
      if (material.nBaseColorTexture >= static_cast<int> (model.aTexture.size ()))
         bTextureRefsValid = false;
      if (material.nEmissiveTexture >= static_cast<int> (model.aTexture.size ()))
         bTextureRefsValid = false;
   }

   Check (bMaterialRefsValid, "Primitive material indices in range");
   Check (bTextureRefsValid, "Material texture indices in range");

   bool bMeshRefsValid  = true;
   bool bChildRefsValid = true;
   for (const SNEEZE::DEP::GLTF_NODE& node : model.aNode)
   {
      if (node.nMesh >= static_cast<int> (model.aMesh.size ()))
         bMeshRefsValid = false;
      for (int nChild : node.aChild)
         if (nChild < 0  ||  nChild >= static_cast<int> (model.aNode.size ()))
            bChildRefsValid = false;
   }

   Check (bMeshRefsValid, "Node mesh indices in range");
   Check (bChildRefsValid, "Node child indices in range");

   bool bSkinRefsValid = true;
   for (const SNEEZE::DEP::GLTF_NODE& node : model.aNode)
      if (node.nSkin >= static_cast<int> (model.aSkin.size ()))
         bSkinRefsValid = false;
   for (const SNEEZE::DEP::GLTF_SKIN& skin : model.aSkin)
   {
      if (skin.aInverseBind.size () != skin.aJoint.size ())
         bSkinRefsValid = false;
      for (int nJoint : skin.aJoint)
         if (nJoint < 0  ||  nJoint >= static_cast<int> (model.aNode.size ()))
            bSkinRefsValid = false;
   }
   Check (bSkinRefsValid, "Skin joint indices and IBM counts in range");
}

// ---------------------------------------------------------------------------
// Test 4: Flatten + decode into a renderer-ready draw list
// ---------------------------------------------------------------------------
static void TestBuildRenderModel ()
{
   std::printf ("\n[Test 4] Build render model (flatten + decode)\n");

   std::string sPath = std::string (SNEEZE_TEST_DATA_DIR) + "/../glb/model.glb";

   std::vector<uint8_t> aBytes;
   if (!ReadFile (sPath, aBytes))
   {
      Check (false, "Sample GLB read from disk");
      return;
   }

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   if (!SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError))
   {
      Check (false, "GLB parsed and mapped");
      return;
   }

   size_t nTextures = model.aTexture.size ();

   DMATRIX44 matIdentity =
   { {
      1.0, 0.0, 0.0, 0.0,
      0.0, 1.0, 0.0, 0.0,
      0.0, 0.0, 1.0, 0.0,
      0.0, 0.0, 0.0, 1.0,
   } };

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);

   Check (bBuilt, "Render model built");
   Check (!render.aMesh.empty (), "Render model has drawable meshes");

   std::printf ("    draws=%zu textures=%zu\n", render.aMesh.size (), render.aTexturePixel.size ());

   bool bPositionsPresent = true;
   bool bTransformsFinite = true;
   bool bIndicesAligned   = true;
   for (const SNEEZE::MESH_DATA& mesh : render.aMesh)
   {
      if (!mesh.pfPosition  ||  mesh.uCount_Vertex == 0)
         bPositionsPresent = false;
      for (int n = 0; n < 16; n++)
         if (!std::isfinite (mesh.mWorld.afElement[n]))
            bTransformsFinite = false;
      if (mesh.puIndex  &&  mesh.uCount_Index % 3 != 0)
         bIndicesAligned = false;
   }

   Check (bPositionsPresent, "Every draw carries positions");
   Check (bTransformsFinite, "Every draw transform is finite");
   Check (bIndicesAligned, "Index counts are triangle-aligned");

   bool bAnyTextureDecoded = false;
   for (size_t i = 0; i < render.aTextureWidth.size (); i++)
      if (render.aTextureWidth[i] > 0  &&  render.aTextureHeight[i] > 0)
         bAnyTextureDecoded = true;

   bool bAnyTextured = false;
   for (const SNEEZE::MESH_DATA& mesh : render.aMesh)
      if (mesh.pbTexturePixels  &&  mesh.dimTexture.nW > 0  &&  mesh.dimTexture.nH > 0)
         bAnyTextured = true;

   if (nTextures > 0)
   {
      Check (bAnyTextureDecoded, "At least one base-color texture decoded to RGBA8");
      Check (bAnyTextured, "At least one draw references a decoded texture");
   }

   bool bUvValuesInRange = true;
   size_t nUvMeshCount   = 0;
   for (const SNEEZE::MESH_DATA& mesh : render.aMesh)
   {
      if (mesh.pfTexCoord)
      {
         nUvMeshCount++;
         uint32_t nCheck = std::min (mesh.uCount_Vertex, static_cast<uint32_t> (8));
         for (uint32_t v = 0; v < nCheck; v++)
         {
            float fV = mesh.pfTexCoord[v * 2 + 1];
            if (fV < 0.0f  ||  fV > 1.0f)
               bUvValuesInRange = false;
         }
      }
   }
   if (nUvMeshCount > 0)
   {
      Check (true, "UV-carrying draws have pfTexCoord");
      Check (bUvValuesInRange, "Flipped V values are in [0, 1]");
   }
}

// ---------------------------------------------------------------------------
// Test 5: KHR_draco_mesh_compression REQUIRED GLB (doughnut1Mb.glb)
// ---------------------------------------------------------------------------
static void TestDracoGlb ()
{
   std::printf ("\n[Test 5] Load Draco-required GLB if present\n");

   const char* szPath = std::getenv ("SNEEZE_DRACO_GLB");
   if (!szPath)
   {
      std::printf ("    skipped (set SNEEZE_DRACO_GLB to a .glb path)\n");
      return;
   }

   std::string sPath = szPath;
   std::vector<uint8_t> aBytes;
   if (!ReadFile (sPath, aBytes))
   {
      std::printf ("    skipped (not at %s)\n", sPath.c_str ());
      return;
   }

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "Draco GLB parsed and mapped");
   if (!bOk)
   {
      std::printf ("    error: %s\n", sError.c_str ());
      return;
   }

   uint32_t nVertex = 0;
   uint32_t nIndex  = 0;
   bool     bPos    = true;
   for (const SNEEZE::DEP::GLTF_MESH& mesh : model.aMesh)
   {
      for (const SNEEZE::DEP::GLTF_PRIMITIVE& prim : mesh.aPrimitive)
      {
         if (prim.aPosition.empty ())
            bPos = false;
         nVertex += static_cast<uint32_t> (prim.aPosition.size () / 3);
         nIndex  += static_cast<uint32_t> (prim.aIndex.size ());
      }
   }

   std::printf ("    meshes=%zu vertices=%u triangles=%u\n",
      model.aMesh.size (), nVertex, nIndex / 3);

   Check (model.aMesh.size () == 10, "Draco doughnut has 10 meshes");
   Check (bPos, "Every Draco primitive has positions");
   Check (nIndex / 3 >= 900000, "Decoded triangle count is about 1M");
}

static SNEEZE::DEP::GLTF_PRIMITIVE Prim_Triangle (int nMaterial, float fX)
{
   SNEEZE::DEP::GLTF_PRIMITIVE prim;
   prim.nMaterial = nMaterial;
   prim.aPosition = { fX, 0.0f, 0.0f,  fX + 1.0f, 0.0f, 0.0f,  fX, 1.0f, 0.0f };
   prim.aNormal   = { 0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f };
   prim.aIndex    = { 0, 1, 2 };
   prim.bBound    = true;
   prim.aBoundMin[0] = fX;
   prim.aBoundMin[1] = 0.0f;
   prim.aBoundMin[2] = 0.0f;
   prim.aBoundMax[0] = fX + 1.0f;
   prim.aBoundMax[1] = 1.0f;
   prim.aBoundMax[2] = 0.0f;
   return prim;
}

static void TestMergeSameMaterial ()
{
   std::printf ("\n[Test 6] Merge same-material primitives within a mesh\n");

   DMATRIX44 matIdentity = DMATRIX44::Identity ();

   {
      SNEEZE::DEP::GLTF_MODEL model;
      SNEEZE::DEP::GLTF_MESH mesh;
      mesh.aPrimitive.push_back (Prim_Triangle (0, 0.0f));
      mesh.aPrimitive.push_back (Prim_Triangle (0, 2.0f));
      model.aMesh.push_back (std::move (mesh));
      model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

      SNEEZE::DEP::GLTF_NODE node;
      node.transform = matIdentity;
      node.nMesh     = 0;
      model.aNode.push_back (node);
      model.aRoot.push_back (0);

      SNEEZE::GLTF_RENDER_MODEL render;
      bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);
      Check (bBuilt, "Same-material pair built");
      Check (render.aMesh.size () == 1, "Same-material primitives become one draw");
      if (render.aMesh.size () == 1)
      {
         Check (render.aMesh[0].uCount_Vertex == 6, "Merged draw has 6 vertices");
         Check (render.aMesh[0].uCount_Index == 6, "Merged draw has 6 indices");
         Check (render.aMesh[0].puIndex != nullptr
             && render.aMesh[0].puIndex[3] == 3
             && render.aMesh[0].puIndex[4] == 4
             && render.aMesh[0].puIndex[5] == 5, "Second primitive indices are offset by 3");
         Check (render.aMesh[0].pfPosition != nullptr
             && render.aMesh[0].pfPosition[9] == 2.0f, "Second primitive positions are concatenated");
         Check (render.aMesh[0].bBound
             && render.aMesh[0].aBoundMin[0] == 0.0f
             && render.aMesh[0].aBoundMax[0] == 3.0f, "Merged AABB unions both primitives");
      }
   }

   {
      SNEEZE::DEP::GLTF_MODEL model;
      SNEEZE::DEP::GLTF_MESH mesh;
      mesh.aPrimitive.push_back (Prim_Triangle (0, 0.0f));
      mesh.aPrimitive.push_back (Prim_Triangle (1, 2.0f));
      model.aMesh.push_back (std::move (mesh));
      model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());
      model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

      SNEEZE::DEP::GLTF_NODE node;
      node.transform = matIdentity;
      node.nMesh     = 0;
      model.aNode.push_back (node);
      model.aRoot.push_back (0);

      SNEEZE::GLTF_RENDER_MODEL render;
      SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);
      Check (render.aMesh.size () == 2, "Different materials stay two draws");
   }

   {
      SNEEZE::DEP::GLTF_MODEL model;
      SNEEZE::DEP::GLTF_MESH meshA;
      SNEEZE::DEP::GLTF_MESH meshB;
      meshA.aPrimitive.push_back (Prim_Triangle (0, 0.0f));
      meshB.aPrimitive.push_back (Prim_Triangle (0, 2.0f));
      model.aMesh.push_back (std::move (meshA));
      model.aMesh.push_back (std::move (meshB));
      model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

      SNEEZE::DEP::GLTF_NODE nodeA;
      nodeA.transform = matIdentity;
      nodeA.nMesh     = 0;
      SNEEZE::DEP::GLTF_NODE nodeB;
      nodeB.transform = matIdentity;
      nodeB.nMesh     = 1;
      model.aNode.push_back (nodeA);
      model.aNode.push_back (nodeB);
      model.aRoot.push_back (0);
      model.aRoot.push_back (1);

      SNEEZE::GLTF_RENDER_MODEL render;
      SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);
      Check (render.aMesh.size () == 2, "Same material on different meshes stays two draws");
   }
}

static void TestMergeSkinnedMeshes ()
{
   std::printf ("\n[Test 16] Merge skinned same-material primitives across meshes\n");

   SNEEZE::DEP::GLTF_MODEL model;
   SNEEZE::DEP::GLTF_MESH meshA;
   SNEEZE::DEP::GLTF_MESH meshB;
   SNEEZE::DEP::GLTF_PRIMITIVE primA = Prim_Triangle (0, 0.0f);
   SNEEZE::DEP::GLTF_PRIMITIVE primB = Prim_Triangle (0, 2.0f);
   primA.aJoint  = { 0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0 };
   primA.aWeight = { 1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f };
   primB.aJoint  = { 0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0 };
   primB.aWeight = { 1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f };
   meshA.aPrimitive.push_back (std::move (primA));
   meshB.aPrimitive.push_back (std::move (primB));
   model.aMesh.push_back (std::move (meshA));
   model.aMesh.push_back (std::move (meshB));
   model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

   SNEEZE::DEP::GLTF_NODE nodeA;
   nodeA.transform = DMATRIX44::Identity ();
   nodeA.nMesh     = 0;
   nodeA.nSkin     = 0;
   SNEEZE::DEP::GLTF_NODE nodeB;
   nodeB.transform = DMATRIX44::Identity ();
   nodeB.nMesh     = 1;
   nodeB.nSkin     = 0;
   SNEEZE::DEP::GLTF_NODE nodeJoint;
   nodeJoint.transform = DMATRIX44::Identity ();

   model.aNode.push_back (nodeA);
   model.aNode.push_back (nodeB);
   model.aNode.push_back (nodeJoint);
   model.aRoot.push_back (0);
   model.aRoot.push_back (1);
   model.aRoot.push_back (2);

   SNEEZE::DEP::GLTF_SKIN skin;
   skin.aJoint.push_back (2);
   skin.aInverseBind.push_back (DMATRIX44::Identity ());
   model.aSkin.push_back (std::move (skin));

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt, "Skinned pair built");
   Check (render.aMesh.size () == 1, "Skinned same-material meshes become one draw");
   if (render.aMesh.size () == 1)
   {
      Check (render.aMesh[0].uCount_Vertex == 6, "Merged skinned draw has 6 vertices");
      Check (render.aMesh[0].uCount_Index == 6, "Merged skinned draw has 6 indices");
      Check (render.aMesh[0].nSkin == 0, "Merged draw stays skin 0");
      Check (render.aMesh[0].puJoint != nullptr  &&  render.aMesh[0].pfWeight != nullptr, "Merged draw keeps joints and weights");
      Check (render.aMerged.size () == 1, "Concatenated streams live on the render model");
   }
}

static void TestSkinBindPose ()
{
   std::printf ("\n[Test 7] GPU-skin a rigged triangle: rest verts + bind palette\n");

   SNEEZE::DEP::GLTF_MODEL model;
   SNEEZE::DEP::GLTF_MESH mesh;
   SNEEZE::DEP::GLTF_PRIMITIVE prim = Prim_Triangle (0, 1.0f);
   prim.aJoint  = { 0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0 };
   prim.aWeight = { 1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f };
   mesh.aPrimitive.push_back (std::move (prim));
   model.aMesh.push_back (std::move (mesh));
   model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

   SNEEZE::DEP::GLTF_NODE nodeMesh;
   nodeMesh.transform = DMATRIX44::Translation ({ 100.0, 0.0, 0.0 });
   nodeMesh.nMesh     = 0;
   nodeMesh.nSkin     = 0;
   SNEEZE::DEP::GLTF_NODE nodeJoint;
   nodeJoint.transform = DMATRIX44::Translation ({ 0.0, 2.0, 0.0 });

   model.aNode.push_back (nodeMesh);
   model.aNode.push_back (nodeJoint);
   model.aRoot.push_back (0);
   model.aRoot.push_back (1);

   SNEEZE::DEP::GLTF_SKIN skin;
   skin.aJoint.push_back (1);
   skin.aInverseBind.push_back (DMATRIX44::Identity ());
   model.aSkin.push_back (std::move (skin));

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt, "Skinned triangle built");
   Check (render.aMesh.size () == 1, "Skinned model emits one draw");
   Check (render.aBonePalette.size () == 1  &&  render.aBonePalette[0].size () == 16, "One bind-pose bone matrix was packed");

   if (render.aMesh.size () == 1)
   {
      const SNEEZE::MESH_DATA& Mesh_Data = render.aMesh[0];
      Check (Mesh_Data.nSkin == 0, "Draw is tagged with skin 0");
      Check (Mesh_Data.puJoint != nullptr  &&  Mesh_Data.pfWeight != nullptr, "Joints and weights stay on the rest-pose mesh");
      Check (Mesh_Data.uCount_Bone == 1  &&  Mesh_Data.pfBoneMatrix != nullptr, "Draw borrows the packed palette");
      if (Mesh_Data.pfBoneMatrix)
         Check (std::fabs (Mesh_Data.pfBoneMatrix[13] - 2.0f) < 1.0e-5f, "Joint +2Y lives in the palette, not the vertices");
      if (Mesh_Data.pfPosition)
      {
         const float* pfP = Mesh_Data.pfPosition;
         Check (std::fabs (pfP[0] - 1.0f) < 1.0e-5f
             && std::fabs (pfP[1] - 0.0f) < 1.0e-5f
             && std::fabs (pfP[2] - 0.0f) < 1.0e-5f, "Vertex 0 stays at rest in glTF space");
         Check (std::fabs (pfP[3] - 2.0f) < 1.0e-5f
             && std::fabs (pfP[4] - 0.0f) < 1.0e-5f, "Vertex 1 stays at rest in glTF space");
         Check (std::fabs (pfP[6] - 1.0f) < 1.0e-5f
             && std::fabs (pfP[7] - 1.0f) < 1.0e-5f, "Vertex 2 stays at rest in glTF space");
      }
      Check (std::fabs (Mesh_Data.mWorld.afElement[12]) < 1.0e-5f, "Mesh-node translation is not baked into mWorld");
   }
}

static void WriteU32LE (std::vector<uint8_t>& aOut, uint32_t n)
{
   aOut.push_back (static_cast<uint8_t> (n));
   aOut.push_back (static_cast<uint8_t> (n >> 8));
   aOut.push_back (static_cast<uint8_t> (n >> 16));
   aOut.push_back (static_cast<uint8_t> (n >> 24));
}

static void WriteF32LE (std::vector<uint8_t>& aOut, float f)
{
   uint32_t n = 0;
   std::memcpy (&n, &f, sizeof (n));
   WriteU32LE (aOut, n);
}

static void PackGlb (const std::string& sJson, const uint8_t* pBin, size_t nBin, std::vector<uint8_t>& aOut)
{
   std::string sChunk = sJson;
   while ((sChunk.size () % 4) != 0)
      sChunk.push_back (' ');

   const uint32_t nJson = static_cast<uint32_t> (sChunk.size ());
   const uint32_t nBinPad = static_cast<uint32_t> ((4 - (nBin % 4)) % 4);
   const uint32_t nBinChunk = static_cast<uint32_t> (nBin) + nBinPad;
   const uint32_t nTotal = 12 + 8 + nJson + 8 + nBinChunk;

   aOut.clear ();
   aOut.push_back ('g');
   aOut.push_back ('l');
   aOut.push_back ('T');
   aOut.push_back ('F');
   WriteU32LE (aOut, 2);
   WriteU32LE (aOut, nTotal);
   WriteU32LE (aOut, nJson);
   WriteU32LE (aOut, 0x4E4F534A);
   aOut.insert (aOut.end (), sChunk.begin (), sChunk.end ());
   WriteU32LE (aOut, nBinChunk);
   WriteU32LE (aOut, 0x004E4942);
   if (pBin  &&  nBin > 0)
      aOut.insert (aOut.end (), pBin, pBin + nBin);
   for (uint32_t n = 0; n < nBinPad; n++)
      aOut.push_back (0);
}

static void TestVrm10Required ()
{
   std::printf ("\n[Test 8] Load a VRM 1.0 GLB with required VRMC extensions\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,0,0,1]},"
      "\"extensions\":{\"VRMC_materials_mtoon\":{\"specVersion\":\"1.0\",\"shadeColorFactor\":[0.25,0.5,0.75]}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36,\"byteOffset\":0}],"
      "\"buffers\":[{\"byteLength\":36}],"
      "\"extensionsUsed\":[\"VRMC_vrm\",\"VRMC_materials_mtoon\"],"
      "\"extensionsRequired\":[\"VRMC_vrm\",\"VRMC_materials_mtoon\"],"
      "\"extensions\":{\"VRMC_vrm\":{\"specVersion\":\"1.0\"}}"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "VRM 1.0 GLB with required VRMC extensions parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aMesh.size () == 1  &&  !model.aMesh[0].aPrimitive.empty (), "VRM mesh was mapped");
   if (!model.aMesh.empty ()  &&  !model.aMesh[0].aPrimitive.empty ())
      Check (model.aMesh[0].aPrimitive[0].aPosition.size () == 9, "VRM triangle positions were read");
   Check (model.aMaterial.size () == 1  &&  !model.aMaterial[0].bUnlit, "MToon is a lit dielectric, not Halogen unlit");
   if (!model.aMaterial.empty ())
   {
      Check (model.aMaterial[0].dMetallic == 0.0f, "MToon material is a dielectric");
      Check (std::fabs (model.aMaterial[0].shadeColor[0] - 0.25f) < 1.0e-5f
          && std::fabs (model.aMaterial[0].shadeColor[1] - 0.50f) < 1.0e-5f
          && std::fabs (model.aMaterial[0].shadeColor[2] - 0.75f) < 1.0e-5f, "MToon shadeColorFactor was mapped");
   }

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  render.aMesh.size () == 1, "VRM render model built");
   if (render.aMesh.size () == 1)
      Check (!render.aMesh[0].bUnlit, "MToon draws as lit physicallyBased");
}

static void TestVrmNodeConstraint ()
{
   std::printf ("\n[Test 9] Apply VRMC_node_constraint at bind\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0,1,2]}],"
      "\"nodes\":["
      "{\"mesh\":0,\"translation\":[0,0,0]},"
      "{\"translation\":[0,1,0],\"extensions\":{\"VRMC_node_constraint\":{\"specVersion\":\"1.0\","
      "\"constraint\":{\"aim\":{\"source\":0,\"aimAxis\":\"PositiveY\",\"weight\":1.0}}}}},"
      "{\"translation\":[1,0,0],\"extensions\":{\"VRMC_node_constraint\":{\"specVersion\":\"1.0\","
      "\"constraint\":{\"rotation\":{\"source\":0,\"weight\":1.0}}}}}"
      "],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36,\"byteOffset\":0}],"
      "\"buffers\":[{\"byteLength\":36}],"
      "\"extensionsUsed\":[\"VRMC_node_constraint\"],"
      "\"extensionsRequired\":[\"VRMC_node_constraint\"]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "VRM constraint GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aConstraint.size () == 2, "Two node constraints were mapped");
   if (model.aConstraint.size () >= 2)
   {
      Check (model.aConstraint[0].eKind == SNEEZE::DEP::GLTF_CONSTRAINT::kAIM
          && model.aConstraint[0].nNode == 1
          && model.aConstraint[0].nSource == 0
          && model.aConstraint[0].nAxis == 2, "Aim constraint: dest 1, source 0, +Y");
      Check (model.aConstraint[1].eKind == SNEEZE::DEP::GLTF_CONSTRAINT::kROTATION
          && model.aConstraint[1].nNode == 2
          && model.aConstraint[1].nSource == 0, "Rotation constraint: dest 2, source 0");
   }

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt, "Constraint model built");
   Check (render.model.aNode.size () == 3, "Three nodes survive the build");
   if (render.model.aNode.size () >= 3)
   {
      const DMATRIX44& matAim = render.model.aNode[1].transform;
      Check (std::fabs (matAim.adElement[13] - 1.0) < 1.0e-5, "Aim dest keeps its translation");
      Check (std::fabs (matAim.adElement[4])        < 1.0e-4
          && std::fabs (matAim.adElement[5]  + 1.0) < 1.0e-4
          && std::fabs (matAim.adElement[6])        < 1.0e-4, "Aim +Y points at the source");

      const DMATRIX44& matRot = render.model.aNode[2].transform;
      Check (std::fabs (matRot.adElement[12] - 1.0) < 1.0e-5, "Rotation dest keeps its translation");
      Check (std::fabs (matRot.adElement[0]  - 1.0) < 1.0e-4
          && std::fabs (matRot.adElement[5]  - 1.0) < 1.0e-4
          && std::fabs (matRot.adElement[10] - 1.0) < 1.0e-4, "Rotation constraint is a no-op at bind");
   }
}

static void TestMaterialAlphaMode ()
{
   std::printf ("\n[Test 10] Map glTF and VRM alpha modes\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":["
      "{\"alphaMode\":\"MASK\",\"alphaCutoff\":0.4},"
      "{\"alphaMode\":\"BLEND\"},"
      "{\"alphaMode\":\"OPAQUE\",\"extensions\":{\"VRMC_materials_mtoon\":{\"specVersion\":\"1.0\",\"transparentWithZWrite\":true}}},"
      "{\"alphaMode\":\"OPAQUE\"}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0},\"material\":0},"
      "{\"attributes\":{\"POSITION\":0},\"material\":1},"
      "{\"attributes\":{\"POSITION\":0},\"material\":2},"
      "{\"attributes\":{\"POSITION\":0},\"material\":3}"
      "]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36,\"byteOffset\":0}],"
      "\"buffers\":[{\"byteLength\":36}],"
      "\"extensions\":{\"VRM\":{\"materialProperties\":[{},{},{},"
      "{\"floatProperties\":{\"_BlendMode\":1,\"_Cutoff\":0.3}}]}},"
      "\"extensionsUsed\":[\"VRMC_materials_mtoon\",\"VRM\"]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "Alpha-mode GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aMaterial.size () == 4, "Four materials were mapped");
   if (model.aMaterial.size () == 4)
   {
      Check (model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK
          && std::fabs (model.aMaterial[0].dAlphaCutoff - 0.4f) < 1.0e-5f, "glTF MASK plus cutoff");
      Check (model.aMaterial[1].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND, "glTF BLEND");
      Check (model.aMaterial[2].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND, "MToon transparentWithZWrite becomes BLEND");
      Check (model.aMaterial[3].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK
          && std::fabs (model.aMaterial[3].dAlphaCutoff - 0.3f) < 1.0e-5f, "VRM 0 _BlendMode Cutout becomes MASK");
   }
}

static void TestOpaqueTextureAlphaPromotes ()
{
   std::printf ("\n[Test 11] OPAQUE albedo with cutout alpha becomes MASK\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0xF4, 0x22, 0x7F,
      0x8A, 0x00, 0x00, 0x00, 0x0E, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0x60, 0x00, 0x82, 0xFF,
      0x40, 0x04, 0x00, 0x05, 0x04, 0x01, 0xFF, 0x7F, 0x05, 0x6D, 0x50, 0x00, 0x00, 0x00, 0x00, 0x49,
      0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":1,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{\"alphaMode\":\"OPAQUE\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":71}"
      "],"
      "\"buffers\":[{\"byteLength\":107}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "OPAQUE cutout GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMaterial.empty ()  &&  model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kOPAQUE, "Loader keeps authored OPAQUE");
   Check (!model.aTexture.empty ()  &&  !model.aTexture[0].aEncoded.empty (), "PNG bytes were mapped");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "Cutout render model built");
   if (!render.model.aMaterial.empty ())
      Check (render.model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK, "Decoded cutout alpha promotes OPAQUE to MASK");
   if (!render.aMesh.empty ())
      Check (render.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK, "Draw list carries MASK");
}

static void TestEmissiveTexture ()
{
   std::printf ("\n[Test 17] Emissive map sampled; unsampled factor does not wash white\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[6]  = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8,
      0x0F, 0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0xC3, 0x4B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv), reinterpret_cast<const uint8_t*> (aUv) + sizeof (aUv));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":2,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{\"emissiveFactor\":[1,1,1],\"emissiveTexture\":{\"index\":0}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[1.0,1.0],\"min\":[0.0,0.0]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":130}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "Emissive-map GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMaterial.empty ()
       &&  model.aMaterial[0].nEmissiveTexture == 0
       &&  std::fabs (model.aMaterial[0].emissive[0] - 1.0f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].emissive[1] - 1.0f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].emissive[2] - 1.0f) < 1.0e-5f, "Loader maps emissiveTexture and white factor");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "Emissive render model built");
   if (!render.aMesh.empty ())
   {
      const SNEEZE::MESH_DATA& mesh = render.aMesh[0];
      Check (mesh.pbEmissivePixels != nullptr
          &&  mesh.dimEmissive.nW == 1
          &&  mesh.dimEmissive.nH == 1, "Decoded emissive map is bound");
      Check (std::fabs (mesh.rgbEmissive.fR - 0.35f) < 1.0e-5f
          &&  std::fabs (mesh.rgbEmissive.fG - 0.35f) < 1.0e-5f
          &&  std::fabs (mesh.rgbEmissive.fB - 0.35f) < 1.0e-5f, "Textured emissive factor is capped");
      Check (mesh.pbEmissivePixels[0] == 0
          &&  mesh.pbEmissivePixels[1] == 0
          &&  mesh.pbEmissivePixels[2] == 0, "Emissive texels stay black, not washed white");
   }

   {
      SNEEZE::DEP::GLTF_MODEL missing;
      SNEEZE::DEP::GLTF_MATERIAL mat;
      mat.emissive[0] = 1.0f;
      mat.emissive[1] = 1.0f;
      mat.emissive[2] = 1.0f;
      mat.nEmissiveTexture = 0;
      missing.aMaterial.push_back (mat);
      missing.aTexture.push_back (SNEEZE::DEP::GLTF_TEXTURE ());

      SNEEZE::DEP::GLTF_PRIMITIVE prim = Prim_Triangle (0, 0.0f);
      prim.aTexCoord = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
      SNEEZE::DEP::GLTF_MESH mesh;
      mesh.aPrimitive.push_back (std::move (prim));
      missing.aMesh.push_back (std::move (mesh));

      SNEEZE::DEP::GLTF_NODE node;
      node.transform = DMATRIX44::Identity ();
      node.nMesh     = 0;
      missing.aNode.push_back (node);
      missing.aRoot.push_back (0);

      SNEEZE::GLTF_RENDER_MODEL out;
      SNEEZE::Gltf_Render_Model_Build (std::move (missing), DMATRIX44::Identity (), out);
      Check (!out.aMesh.empty ()
          &&  out.aMesh[0].pbEmissivePixels == nullptr
          &&  out.aMesh[0].rgbEmissive.fR == 0.0f
          &&  out.aMesh[0].rgbEmissive.fG == 0.0f
          &&  out.aMesh[0].rgbEmissive.fB == 0.0f, "Undecodable emissive map does not apply the raw factor");
   }

   {
      SNEEZE::DEP::GLTF_MODEL factor;
      SNEEZE::DEP::GLTF_MATERIAL mat;
      mat.emissive[0] = 1.0f;
      mat.emissive[1] = 0.5f;
      mat.emissive[2] = 0.0f;
      factor.aMaterial.push_back (mat);

      SNEEZE::DEP::GLTF_MESH mesh;
      mesh.aPrimitive.push_back (Prim_Triangle (0, 0.0f));
      factor.aMesh.push_back (std::move (mesh));

      SNEEZE::DEP::GLTF_NODE node;
      node.transform = DMATRIX44::Identity ();
      node.nMesh     = 0;
      factor.aNode.push_back (node);
      factor.aRoot.push_back (0);

      SNEEZE::GLTF_RENDER_MODEL out;
      SNEEZE::Gltf_Render_Model_Build (std::move (factor), DMATRIX44::Identity (), out);
      Check (!out.aMesh.empty ()
          &&  out.aMesh[0].pbEmissivePixels == nullptr
          &&  std::fabs (out.aMesh[0].rgbEmissive.fR - 0.35f) < 1.0e-5f
          &&  std::fabs (out.aMesh[0].rgbEmissive.fG - 0.35f) < 1.0e-5f
          &&  std::fabs (out.aMesh[0].rgbEmissive.fB)        < 1.0e-5f, "Untextured emissive factor is capped");
   }
}

static void TestTextureWrap ()
{
   std::printf ("\n[Test 18] glTF sampler wrapS/wrapT maps onto MESH_DATA\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[6]  = { 0.0f, 0.0f,  2.0f, 0.0f,  0.0f, 2.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8,
      0x0F, 0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0xC3, 0x4B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv), reinterpret_cast<const uint8_t*> (aUv) + sizeof (aUv));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":2,\"mimeType\":\"image/png\"}],"
      "\"samplers\":[{\"wrapS\":33071,\"wrapT\":33648}],"
      "\"textures\":[{\"source\":0},{\"source\":0,\"sampler\":0}],"
      "\"materials\":["
      "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}},"
      "{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":1}}}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0},"
      "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":1}"
      "]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[2.0,2.0],\"min\":[0.0,0.0]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":130}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "Wrap-mode GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aTexture.size () == 2, "Two textures were mapped");
   if (model.aTexture.size () == 2)
   {
      Check (model.aTexture[0].eWrapS == SNEEZE::DEP::GLTF_TEXTURE::kREPEAT
          &&  model.aTexture[0].eWrapT == SNEEZE::DEP::GLTF_TEXTURE::kREPEAT, "Omitted sampler defaults to REPEAT");
      Check (model.aTexture[1].eWrapS == SNEEZE::DEP::GLTF_TEXTURE::kCLAMP
          &&  model.aTexture[1].eWrapT == SNEEZE::DEP::GLTF_TEXTURE::kMIRROR, "Sampler wrapS ClampToEdge and wrapT MirroredRepeat");
   }

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  render.aMesh.size () == 2, "Two draws were emitted");
   if (render.aMesh.size () == 2)
   {
      Check (render.aMesh[0].eTextureWrapS == SNEEZE::DEP::GLTF_TEXTURE::kREPEAT
          &&  render.aMesh[0].eTextureWrapT == SNEEZE::DEP::GLTF_TEXTURE::kREPEAT, "Default-repeat wrap reaches MESH_DATA");
      Check (render.aMesh[1].eTextureWrapS == SNEEZE::DEP::GLTF_TEXTURE::kCLAMP
          &&  render.aMesh[1].eTextureWrapT == SNEEZE::DEP::GLTF_TEXTURE::kMIRROR, "Authored wrap reaches MESH_DATA");
   }
}

static void TestPbrMaps ()
{
   std::printf ("\n[Test 24] ORM / normal / occlusion maps keep metallicFactor\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[6]  = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8,
      0x0F, 0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0xC3, 0x4B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv), reinterpret_cast<const uint8_t*> (aUv) + sizeof (aUv));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":2,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{"
      "\"pbrMetallicRoughness\":{\"metallicFactor\":1.0,\"roughnessFactor\":0.4,\"metallicRoughnessTexture\":{\"index\":0}},"
      "\"normalTexture\":{\"index\":0,\"scale\":2.0},"
      "\"occlusionTexture\":{\"index\":0,\"strength\":0.5}"
      "}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[1.0,1.0],\"min\":[0.0,0.0]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":130}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "PBR-map GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMaterial.empty ()
       &&  model.aMaterial[0].nMetallicRoughnessTexture == 0
       &&  model.aMaterial[0].nNormalTexture == 0
       &&  model.aMaterial[0].nOcclusionTexture == 0
       &&  std::fabs (model.aMaterial[0].dMetallic - 1.0f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].dRoughness - 0.4f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].dNormalScale - 2.0f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].dOcclusionStrength - 0.5f) < 1.0e-5f, "ORM/normal/AO slots keep metallicFactor");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "PBR-map render model built");
   if (!render.aMesh.empty ())
   {
      const SNEEZE::MESH_DATA& mesh = render.aMesh[0];
      Check (mesh.mapMetallicRoughness.pbPixels != nullptr, "ORM map is bound");
      Check (mesh.mapNormal.pbPixels != nullptr, "Normal map is bound");
      Check (mesh.mapOcclusion.pbPixels != nullptr, "Occlusion map is bound");
      Check (std::fabs (mesh.fMetallic - 1.0f) < 1.0e-5f, "Draw keeps metallicFactor when ORM map is present");
      Check (std::fabs (mesh.fNormalScale - 2.0f) < 1.0e-5f, "normalScale reaches MESH_DATA");
      Check (std::fabs (mesh.fOcclusionStrength - 0.5f) < 1.0e-5f, "occlusionStrength reaches MESH_DATA");
   }
}

static void TestTexCoord1 ()
{
   std::printf ("\n[Test 25] TEXCOORD_1 and texCoord index\n");

   const float aPos[9]  = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv0[6]  = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   const float aUv1[6]  = { 0.5f, 0.5f,  0.25f, 0.75f,  0.75f, 0.25f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8,
      0x0F, 0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0xC3, 0x4B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv0), reinterpret_cast<const uint8_t*> (aUv0) + sizeof (aUv0));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv1), reinterpret_cast<const uint8_t*> (aUv1) + sizeof (aUv1));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":3,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,\"texCoord\":1}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"TEXCOORD_1\":2},\"material\":0}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[1.0,1.0],\"min\":[0.0,0.0]},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[0.75,0.75],\"min\":[0.25,0.25]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":84,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":154}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "TEXCOORD_1 GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMesh.empty ()  &&  !model.aMesh[0].aPrimitive.empty ()
       &&  model.aMesh[0].aPrimitive[0].aTexCoord1.size () == 6, "TEXCOORD_1 is loaded");
   Check (!model.aMaterial.empty ()  &&  model.aMaterial[0].uvBaseColor.nTexCoord == 1, "baseColor texCoord is 1");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "TEXCOORD_1 render model built");
   if (!render.aMesh.empty ())
   {
      Check (render.aMesh[0].pfTexCoord1 != nullptr, "TEXCOORD_1 reaches MESH_DATA");
      Check (render.aMesh[0].nTextureTexCoord == 1, "Albedo samples UV1");
   }
}

static void TestTextureTransform ()
{
   std::printf ("\n[Test 26] KHR_texture_transform offset/scale\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[6]  = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8,
      0x0F, 0x00, 0x01, 0x04, 0x01, 0x00, 0x5F, 0xE5, 0xC3, 0x4B, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv), reinterpret_cast<const uint8_t*> (aUv) + sizeof (aUv));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"extensionsUsed\":[\"KHR_texture_transform\"],"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":2,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0,"
      "\"extensions\":{\"KHR_texture_transform\":{\"offset\":[0.2,0.3],\"scale\":[2.0,0.5]}}}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[1.0,1.0],\"min\":[0.0,0.0]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":130}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "KHR_texture_transform GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMaterial.empty ()
       &&  std::fabs (model.aMaterial[0].uvBaseColor.dOffset[0] - 0.2f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].uvBaseColor.dOffset[1] - 0.3f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].uvBaseColor.dScale[0] - 2.0f) < 1.0e-5f
       &&  std::fabs (model.aMaterial[0].uvBaseColor.dScale[1] - 0.5f) < 1.0e-5f, "KHR offset/scale reach the CPU model");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "Transform render model built");
   if (!render.aMesh.empty ())
   {
      Check (std::fabs (render.aMesh[0].aTextureUvMatrix[2] - 0.2f) < 1.0e-5f
          &&  std::fabs (render.aMesh[0].aTextureUvMatrix[5] - 0.3f) < 1.0e-5f
          &&  std::fabs (render.aMesh[0].aTextureUvMatrix[0] - 2.0f) < 1.0e-5f
          &&  std::fabs (render.aMesh[0].aTextureUvMatrix[4] - 0.5f) < 1.0e-5f, "Filament UV matrix matches offset/scale");
   }
}

static void TestDoubleSided ()
{
   std::printf ("\n[Test 19] glTF doubleSided maps onto MESH_DATA\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":["
      "{\"doubleSided\":true},"
      "{}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0},\"material\":0},"
      "{\"attributes\":{\"POSITION\":0},\"material\":1}"
      "]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36,\"byteOffset\":0}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "doubleSided GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aMaterial.size () == 2, "Two materials were mapped");
   if (model.aMaterial.size () == 2)
   {
      Check (model.aMaterial[0].bDoubleSided, "Authored doubleSided true");
      Check (!model.aMaterial[1].bDoubleSided, "Omitted doubleSided defaults false");
   }

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  render.aMesh.size () == 2, "Two draws were emitted");
   if (render.aMesh.size () == 2)
   {
      Check (render.aMesh[0].bDoubleSided, "doubleSided true reaches MESH_DATA");
      Check (!render.aMesh[1].bDoubleSided, "doubleSided false reaches MESH_DATA");
   }
}

static void TestBlendTextureAlphaPromotes ()
{
   std::printf ("\n[Test 20] BLEND albedo with cutout alpha becomes MASK\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0xF4, 0x22, 0x7F,
      0x8A, 0x00, 0x00, 0x00, 0x0E, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0x60, 0x00, 0x82, 0xFF,
      0x40, 0x04, 0x00, 0x05, 0x04, 0x01, 0xFF, 0x7F, 0x05, 0x6D, 0x50, 0x00, 0x00, 0x00, 0x00, 0x49,
      0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":1,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":[{\"alphaMode\":\"BLEND\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":71}"
      "],"
      "\"buffers\":[{\"byteLength\":107}]"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "BLEND cutout GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (!model.aMaterial.empty ()  &&  model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND, "Loader keeps authored BLEND");

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  !render.aMesh.empty (), "Cutout render model built");
   if (!render.model.aMaterial.empty ())
      Check (render.model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK, "Decoded cutout alpha promotes BLEND to MASK");
   if (!render.aMesh.empty ())
      Check (render.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kMASK, "Draw list carries MASK");
}

static void TestBlendFullyTransparentSkipped ()
{
   std::printf ("\n[Test 21] Fully transparent BLEND overlay is not emitted\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[6]  = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   static const uint8_t aPng[] =
   {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
      0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0xF8, 0xFF, 0xFF, 0x3F,
      0x03, 0x00, 0x08, 0xFC, 0x02, 0xFE, 0x78, 0xC4, 0xB2, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
      0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
   };

   std::vector<uint8_t> aBin (reinterpret_cast<const uint8_t*> (aPos), reinterpret_cast<const uint8_t*> (aPos) + sizeof (aPos));
   aBin.insert (aBin.end (), reinterpret_cast<const uint8_t*> (aUv), reinterpret_cast<const uint8_t*> (aUv) + sizeof (aUv));
   aBin.insert (aBin.end (), aPng, aPng + sizeof (aPng));

   const char* szOverlay =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"images\":[{\"bufferView\":2,\"mimeType\":\"image/png\"}],"
      "\"textures\":[{\"source\":0}],"
      "\"materials\":["
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.4,0.3,0.2,1.0]}},"
      "{\"alphaMode\":\"BLEND\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0},\"material\":0},"
      "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":1}"
      "]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\",\"max\":[1.0,1.0],\"min\":[0.0,0.0]}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":70}"
      "],"
      "\"buffers\":[{\"byteLength\":130}]"
      "}";

   std::vector<uint8_t> aOverlay;
   PackGlb (szOverlay, aBin.data (), aBin.size (), aOverlay);

   SNEEZE::DEP::GLTF_MODEL modelOverlay;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aOverlay.data (), aOverlay.size (), modelOverlay, sError);
   Check (bOk, "Overlay GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (modelOverlay.aMaterial.size () == 2
       &&  modelOverlay.aMaterial[1].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND, "Loader keeps the BLEND overlay");

   SNEEZE::GLTF_RENDER_MODEL renderOverlay;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (modelOverlay), DMATRIX44::Identity (), renderOverlay);
   Check (bBuilt  &&  renderOverlay.aMesh.size () == 1, "Fully transparent overlay is not emitted");
   if (renderOverlay.aMesh.size () == 1)
   {
      Check (renderOverlay.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kOPAQUE, "Remaining draw is the opaque hull");
      Check (std::fabs (renderOverlay.aMesh[0].rgbaBaseColor.fR - 0.4f) < 1.0e-5f
          &&  std::fabs (renderOverlay.aMesh[0].rgbaBaseColor.fG - 0.3f) < 1.0e-5f
          &&  std::fabs (renderOverlay.aMesh[0].rgbaBaseColor.fB - 0.2f) < 1.0e-5f, "Opaque hull keeps its albedo factor");
   }

   const char* szFactor =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":[{\"alphaMode\":\"BLEND\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,0]}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   std::vector<uint8_t> aFactor;
   PackGlb (szFactor, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aFactor);
   SNEEZE::DEP::GLTF_MODEL modelFactor;
   bool bFactor = SNEEZE::DEP::GLTF::Load (aFactor.data (), aFactor.size (), modelFactor, sError);
   Check (bFactor, "Factor-alpha-0 GLB parsed");
   SNEEZE::GLTF_RENDER_MODEL renderFactor;
   bool bBuiltFactor = SNEEZE::Gltf_Render_Model_Build (std::move (modelFactor), DMATRIX44::Identity (), renderFactor);
   Check (!bBuiltFactor  &&  renderFactor.aMesh.empty (), "BLEND with factor alpha 0 emits no draws");

   const char* szGlass =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":[{\"alphaMode\":\"BLEND\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0,0,0,0.65]}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   std::vector<uint8_t> aGlass;
   PackGlb (szGlass, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aGlass);
   SNEEZE::DEP::GLTF_MODEL modelGlass;
   bool bGlass = SNEEZE::DEP::GLTF::Load (aGlass.data (), aGlass.size (), modelGlass, sError);
   Check (bGlass, "Glass GLB parsed");
   SNEEZE::GLTF_RENDER_MODEL renderGlass;
   bool bBuiltGlass = SNEEZE::Gltf_Render_Model_Build (std::move (modelGlass), DMATRIX44::Identity (), renderGlass);
   Check (bBuiltGlass  &&  renderGlass.aMesh.size () == 1
       &&  renderGlass.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND, "Soft-alpha BLEND glass is still emitted");
}

static void TestAnimationClip ()
{
   std::printf ("\n[Test 12] Load a glTF animation clip (node TRS)\n");

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"translation\":[0,0,0]}],"
      "\"animations\":[{\"name\":\"slide\",\"samplers\":[{\"input\":0,\"output\":1,\"interpolation\":\"LINEAR\"}],"
      "\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"translation\"}}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\",\"max\":[1.0],\"min\":[0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":2,\"type\":\"VEC3\"}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":8},"
      "{\"buffer\":0,\"byteOffset\":8,\"byteLength\":24}"
      "],"
      "\"buffers\":[{\"byteLength\":32}]"
      "}";

   std::vector<uint8_t> aBin;
   WriteF32LE (aBin, 0.0f);
   WriteF32LE (aBin, 1.0f);
   WriteF32LE (aBin, 0.0f);
   WriteF32LE (aBin, 0.0f);
   WriteF32LE (aBin, 0.0f);
   WriteF32LE (aBin, 2.0f);
   WriteF32LE (aBin, 0.0f);
   WriteF32LE (aBin, 0.0f);

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, aBin.data (), aBin.size (), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "GLB with a translation clip parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aAnimation.size () == 1, "One animation was mapped");
   Check (!model.aNode.empty (), "Rest node was mapped");
   if (!model.aNode.empty ())
   {
      Check (std::fabs (model.aNode[0].dp3Translation.dX) < 1.0e-5
          &&  std::fabs (model.aNode[0].dp3Translation.dY) < 1.0e-5
          &&  std::fabs (model.aNode[0].dp3Translation.dZ) < 1.0e-5, "Node rest translation is authored TRS");
   }
   if (model.aAnimation.size () == 1)
   {
      const SNEEZE::DEP::GLTF_ANIMATION& anim = model.aAnimation[0];
      Check (anim.sName == "slide", "Clip name was mapped");
      Check (std::fabs (anim.dDuration - 1.0) < 1.0e-5, "Clip duration is the last input time");
      Check (anim.aChannel.size () == 1, "One translation channel was mapped");
      if (anim.aChannel.size () == 1)
      {
         const SNEEZE::DEP::GLTF_CHANNEL& channel = anim.aChannel[0];
         Check (channel.nNode == 0  &&  channel.ePath == SNEEZE::DEP::GLTF_CHANNEL::kTRANSLATION, "Channel targets node 0 translation");
         Check (channel.eInterp == SNEEZE::DEP::GLTF_CHANNEL::kLINEAR, "Channel interpolation is LINEAR");
         Check (channel.aTime.size () == 2  &&  std::fabs (channel.aTime[0]) < 1.0e-5f  &&  std::fabs (channel.aTime[1] - 1.0f) < 1.0e-5f, "Sampler times are 0 and 1");
         Check (channel.aValue.size () == 6, "Two VEC3 keys were mapped");
         if (channel.aValue.size () == 6)
         {
            Check (std::fabs (channel.aValue[0]) < 1.0e-5f
                &&  std::fabs (channel.aValue[1]) < 1.0e-5f
                &&  std::fabs (channel.aValue[2]) < 1.0e-5f, "First key is (0,0,0)");
            Check (std::fabs (channel.aValue[3] - 2.0f) < 1.0e-5f
                &&  std::fabs (channel.aValue[4]) < 1.0e-5f
                &&  std::fabs (channel.aValue[5]) < 1.0e-5f, "Second key is (2,0,0)");
         }
      }
   }
}

static void TestAnimationPose ()
{
   std::printf ("\n[Test 13] Sample a clip into a live bone palette\n");

   SNEEZE::DEP::GLTF_MODEL model;
   SNEEZE::DEP::GLTF_MESH mesh;
   SNEEZE::DEP::GLTF_PRIMITIVE prim = Prim_Triangle (0, 1.0f);
   prim.aJoint  = { 0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0 };
   prim.aWeight = { 1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f };
   mesh.aPrimitive.push_back (std::move (prim));
   model.aMesh.push_back (std::move (mesh));
   model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

   SNEEZE::DEP::GLTF_NODE nodeMesh;
   nodeMesh.dp3Translation.dX = 100.0;
   nodeMesh.transform       = DMATRIX44::Translation ({ 100.0, 0.0, 0.0 });
   nodeMesh.nMesh           = 0;
   nodeMesh.nSkin           = 0;
   SNEEZE::DEP::GLTF_NODE nodeJoint;
   nodeJoint.dp3Translation.dY = 2.0;
   nodeJoint.transform       = DMATRIX44::Translation ({ 0.0, 2.0, 0.0 });

   model.aNode.push_back (nodeMesh);
   model.aNode.push_back (nodeJoint);
   model.aRoot.push_back (0);
   model.aRoot.push_back (1);

   SNEEZE::DEP::GLTF_SKIN skin;
   skin.aJoint.push_back (1);
   skin.aInverseBind.push_back (DMATRIX44::Identity ());
   model.aSkin.push_back (std::move (skin));

   SNEEZE::DEP::GLTF_CHANNEL channel;
   channel.nNode   = 1;
   channel.ePath   = SNEEZE::DEP::GLTF_CHANNEL::kTRANSLATION;
   channel.eInterp = SNEEZE::DEP::GLTF_CHANNEL::kLINEAR;
   channel.aTime   = { 0.0f, 1.0f };
   channel.aValue  = { 0.0f, 2.0f, 0.0f,  0.0f, 5.0f, 0.0f };
   SNEEZE::DEP::GLTF_ANIMATION anim;
   anim.sName     = "lift";
   anim.dDuration = 1.0;
   anim.aChannel.push_back (std::move (channel));
   model.aAnimation.push_back (std::move (anim));

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt, "Skinned triangle with a clip built");
   Check (render.aBonePalette.size () == 1  &&  render.aBonePalette[0].size () == 16, "Bind palette was packed");
   if (!render.aBonePalette.empty ()  &&  render.aBonePalette[0].size () >= 14)
      Check (std::fabs (render.aBonePalette[0][13] - 2.0f) < 1.0e-5f, "Bind palette keeps the joint at +2Y");

   std::vector<std::vector<float>> aPalette;
   bool bT0 = SNEEZE::Gltf_Render_Model_Pose (render, 0, 0.0, aPalette);
   Check (bT0  &&  aPalette.size () == 1  &&  aPalette[0].size () == 16, "Pose at t=0 packed one palette");
   if (!aPalette.empty ()  &&  aPalette[0].size () >= 14)
      Check (std::fabs (aPalette[0][13] - 2.0f) < 1.0e-5f, "t=0 samples the first translation key");

   bool bT1 = SNEEZE::Gltf_Render_Model_Pose (render, 0, 1.0, aPalette);
   Check (bT1, "Pose at t=1 packed a palette");
   if (!aPalette.empty ()  &&  aPalette[0].size () >= 14)
      Check (std::fabs (aPalette[0][13] - 5.0f) < 1.0e-5f, "t=1 samples the last translation key");

   if (!render.aBonePalette.empty ()  &&  render.aBonePalette[0].size () >= 14)
      Check (std::fabs (render.aBonePalette[0][13] - 2.0f) < 1.0e-5f, "Shared bind palette was not mutated");
}

static void TestHumanoidMap ()
{
   std::printf ("\n[Test 14] Map VRMC_vrm humanoid bones from GLB JSON\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"translation\":[0,1,0]}],"
      "\"meshes\":[],"
      "\"accessors\":[],"
      "\"buffers\":[{\"byteLength\":36}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}],"
      "\"extensionsUsed\":[\"VRMC_vrm\"],"
      "\"extensionsRequired\":[\"VRMC_vrm\"],"
      "\"extensions\":{\"VRMC_vrm\":{\"specVersion\":\"1.0\","
      "\"humanoid\":{\"humanBones\":{\"hips\":{\"node\":0},\"spine\":{\"node\":0}}}}}"
      "}";

   std::vector<uint8_t> aBytes;
   PackGlb (szJson, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aBytes);

   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aBytes.data (), aBytes.size (), model, sError);
   Check (bOk, "VRM humanoid GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (model.aHumanoid.size () == 2, "Two humanoid bones were mapped");
   bool bHips = false;
   bool bSpine = false;
   for (const SNEEZE::DEP::GLTF_HUMANOID& bone : model.aHumanoid)
   {
      if (bone.sName == "hips"  &&  bone.nNode == 0)
         bHips = true;
      if (bone.sName == "spine"  &&  bone.nNode == 0)
         bSpine = true;
   }
   Check (bHips, "hips maps to node 0");
   Check (bSpine, "spine maps to node 0");

   const char* szVrma =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"translation\":[0,1,0]}],"
      "\"extensionsUsed\":[\"VRMC_vrm_animation\"],"
      "\"extensionsRequired\":[\"VRMC_vrm_animation\"],"
      "\"extensions\":{\"VRMC_vrm_animation\":{\"specVersion\":\"1.0\","
      "\"humanoid\":{\"humanBones\":{\"hips\":{\"node\":0}}}}}"
      "}";
   std::vector<uint8_t> aVrma;
   PackGlb (szVrma, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aVrma);
   SNEEZE::DEP::GLTF_MODEL modelVrma;
   bool bVrma = SNEEZE::DEP::GLTF::Load (aVrma.data (), aVrma.size (), modelVrma, sError);
   Check (bVrma, "VRMA GLB parsed");
   Check (modelVrma.aHumanoid.size () == 1  &&  modelVrma.aHumanoid[0].sName == "hips"  &&  modelVrma.aHumanoid[0].nNode == 0,
      "VRMC_vrm_animation hips maps to node 0");

   const char* szVrm0 =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"translation\":[0,1,0]}],"
      "\"extensionsUsed\":[\"VRM\"],"
      "\"extensions\":{\"VRM\":{\"humanoid\":{\"humanBones\":["
      "{\"bone\":\"hips\",\"node\":0,\"useDefaultValues\":true},"
      "{\"bone\":\"spine\",\"node\":0,\"useDefaultValues\":true}"
      "]}}}"
      "}";
   std::vector<uint8_t> aVrm0;
   PackGlb (szVrm0, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aVrm0);
   SNEEZE::DEP::GLTF_MODEL modelVrm0;
   bool bVrm0 = SNEEZE::DEP::GLTF::Load (aVrm0.data (), aVrm0.size (), modelVrm0, sError);
   Check (bVrm0, "VRM 0 GLB parsed");
   if (!bVrm0)
      std::printf ("    error: %s\n", sError.c_str ());
   bool bVrm0Hips = false;
   bool bVrm0Spine = false;
   for (const SNEEZE::DEP::GLTF_HUMANOID& bone : modelVrm0.aHumanoid)
   {
      if (bone.sName == "hips"  &&  bone.nNode == 0)
         bVrm0Hips = true;
      if (bone.sName == "spine"  &&  bone.nNode == 0)
         bVrm0Spine = true;
   }
   Check (modelVrm0.aHumanoid.size () == 2  &&  bVrm0Hips  &&  bVrm0Spine,
      "VRM 0 humanBones hips and spine map to node 0");
}

static void TestVrmaRetarget ()
{
   std::printf ("\n[Test 15] Retarget a VRMA hips clip onto a destination humanoid\n");

   SNEEZE::DEP::GLTF_MODEL modelSrc;
   SNEEZE::DEP::GLTF_NODE nodeSrc;
   nodeSrc.dp3Translation.dY = 1.0;
   modelSrc.aNode.push_back (nodeSrc);
   modelSrc.aRoot.push_back (0);
   SNEEZE::DEP::GLTF_HUMANOID hipsSrc;
   hipsSrc.sName = "hips";
   hipsSrc.nNode = 0;
   modelSrc.aHumanoid.push_back (hipsSrc);

   SNEEZE::DEP::GLTF_CHANNEL channelR;
   channelR.nNode   = 0;
   channelR.ePath   = SNEEZE::DEP::GLTF_CHANNEL::kROTATION;
   channelR.eInterp = SNEEZE::DEP::GLTF_CHANNEL::kLINEAR;
   channelR.aTime   = { 0.0f, 1.0f };
   channelR.aValue  = { 0.0f, 0.0f, 0.0f, 1.0f,  0.0f, 0.70710678f, 0.0f, 0.70710678f };
   SNEEZE::DEP::GLTF_CHANNEL channelT;
   channelT.nNode   = 0;
   channelT.ePath   = SNEEZE::DEP::GLTF_CHANNEL::kTRANSLATION;
   channelT.eInterp = SNEEZE::DEP::GLTF_CHANNEL::kLINEAR;
   channelT.aTime   = { 0.0f, 1.0f };
   channelT.aValue  = { 0.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.5f };
   SNEEZE::DEP::GLTF_ANIMATION animSrc;
   animSrc.sName     = "idle";
   animSrc.dDuration = 1.0;
   animSrc.aChannel.push_back (std::move (channelR));
   animSrc.aChannel.push_back (std::move (channelT));
   modelSrc.aAnimation.push_back (std::move (animSrc));

   SNEEZE::DEP::GLTF_MODEL modelDst;
   SNEEZE::DEP::GLTF_NODE nodeDummy;
   SNEEZE::DEP::GLTF_NODE nodeHips;
   nodeHips.dp3Translation.dY = 2.0;
   modelDst.aNode.push_back (nodeDummy);
   modelDst.aNode.push_back (nodeHips);
   SNEEZE::DEP::GLTF_HUMANOID hipsDst;
   hipsDst.sName = "hips";
   hipsDst.nNode = 1;
   modelDst.aHumanoid.push_back (hipsDst);

   SNEEZE::DEP::GLTF_ANIMATION animOut;
   bool bOk = SNEEZE::Gltf_Vrma_Retarget (modelSrc, modelDst, animOut);
   Check (bOk, "VRMA retarget produced a clip");
   Check (animOut.aChannel.size () == 2, "Rotation and hips translation were remapped");
   Check (std::fabs (animOut.dDuration - 1.0) < 1.0e-5, "Clip duration is preserved");

   const SNEEZE::DEP::GLTF_CHANNEL* pRot = nullptr;
   const SNEEZE::DEP::GLTF_CHANNEL* pTrs = nullptr;
   for (const SNEEZE::DEP::GLTF_CHANNEL& channel : animOut.aChannel)
   {
      if (channel.ePath == SNEEZE::DEP::GLTF_CHANNEL::kROTATION)
         pRot = &channel;
      if (channel.ePath == SNEEZE::DEP::GLTF_CHANNEL::kTRANSLATION)
         pTrs = &channel;
   }
   Check (pRot  &&  pRot->nNode == 1, "Rotation targets dest hips node 1");
   Check (pTrs  &&  pTrs->nNode == 1, "Translation targets dest hips node 1");
   if (pRot  &&  pRot->aValue.size () >= 8)
   {
      Check (std::fabs (pRot->aValue[0]) < 1.0e-5f
          &&  std::fabs (pRot->aValue[1]) < 1.0e-5f
          &&  std::fabs (pRot->aValue[2]) < 1.0e-5f
          &&  std::fabs (pRot->aValue[3] - 1.0f) < 1.0e-5f, "Identity rest keeps the first rotation key");
      Check (std::fabs (pRot->aValue[4]) < 1.0e-4f
          &&  std::fabs (pRot->aValue[5] - 0.70710678f) < 1.0e-4f
          &&  std::fabs (pRot->aValue[6]) < 1.0e-4f
          &&  std::fabs (pRot->aValue[7] - 0.70710678f) < 1.0e-4f, "Identity rest keeps the Y rotation key");
   }
   if (pTrs  &&  pTrs->aValue.size () >= 6)
   {
      Check (std::fabs (pTrs->aValue[0]) < 1.0e-4f
          &&  std::fabs (pTrs->aValue[1] - 2.0f) < 1.0e-4f
          &&  std::fabs (pTrs->aValue[2]) < 1.0e-4f, "Hips translation at t=0 scales by dest/src height");
      Check (std::fabs (pTrs->aValue[3]) < 1.0e-4f
          &&  std::fabs (pTrs->aValue[4] - 2.0f) < 1.0e-4f
          &&  std::fabs (pTrs->aValue[5] - 1.0f) < 1.0e-4f, "Hips Z motion scales by dest/src height");
   }
}

static void TestTransmissionSkip ()
{
   std::printf ("\n[Test 27] KHR_materials_transmission skip and BLEND fallback\n");

   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const char* szClear =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"extensionsUsed\":[\"KHR_materials_transmission\"],"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":["
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.2,0.3,0.4,1.0]}},"
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,1],\"metallicFactor\":0,\"roughnessFactor\":0},"
      "\"extensions\":{\"KHR_materials_transmission\":{\"transmissionFactor\":1.0}}}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0},\"material\":0},"
      "{\"attributes\":{\"POSITION\":0},\"material\":1}"
      "]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   std::vector<uint8_t> aClear;
   PackGlb (szClear, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aClear);

   SNEEZE::DEP::GLTF_MODEL modelClear;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aClear.data (), aClear.size (), modelClear, sError);
   Check (bOk, "Clear-crystal GLB parsed");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (modelClear.aMaterial.size () == 2, "Two materials were mapped");
   if (modelClear.aMaterial.size () == 2)
   {
      Check (std::fabs (modelClear.aMaterial[0].dTransmission) < 1.0e-5f, "Opaque hull has no transmission");
      Check (std::fabs (modelClear.aMaterial[1].dTransmission - 1.0f) < 1.0e-5f, "Crystal stores transmissionFactor 1");
   }

   SNEEZE::GLTF_RENDER_MODEL renderClear;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (modelClear), DMATRIX44::Identity (), renderClear);
   Check (bBuilt  &&  renderClear.aMesh.size () == 1, "Clear transmission primitive is not emitted");
   if (renderClear.aMesh.size () == 1)
   {
      Check (std::fabs (renderClear.aMesh[0].rgbaBaseColor.fR - 0.2f) < 1.0e-5f
          &&  std::fabs (renderClear.aMesh[0].rgbaBaseColor.fG - 0.3f) < 1.0e-5f
          &&  std::fabs (renderClear.aMesh[0].rgbaBaseColor.fB - 0.4f) < 1.0e-5f, "Remaining draw is the opaque hull");
   }

   const char* szPartial =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"extensionsUsed\":[\"KHR_materials_transmission\"],"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[1,1,1,1]},"
      "\"extensions\":{\"KHR_materials_transmission\":{\"transmissionFactor\":0.25}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
      "\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   std::vector<uint8_t> aPartial;
   PackGlb (szPartial, reinterpret_cast<const uint8_t*> (aPos), sizeof (aPos), aPartial);
   SNEEZE::DEP::GLTF_MODEL modelPartial;
   bool bPartial = SNEEZE::DEP::GLTF::Load (aPartial.data (), aPartial.size (), modelPartial, sError);
   Check (bPartial, "Partial-transmission GLB parsed");
   if (bPartial  &&  !modelPartial.aMaterial.empty ())
      Check (std::fabs (modelPartial.aMaterial[0].dTransmission - 0.25f) < 1.0e-5f, "Loader keeps transmissionFactor 0.25");

   SNEEZE::GLTF_RENDER_MODEL renderPartial;
   bool bBuiltPartial = SNEEZE::Gltf_Render_Model_Build (std::move (modelPartial), DMATRIX44::Identity (), renderPartial);
   Check (bBuiltPartial  &&  renderPartial.aMesh.size () == 1
       &&  renderPartial.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND
       &&  std::fabs (renderPartial.aMesh[0].rgbaBaseColor.fA - 0.75f) < 1.0e-5f, "Partial transmission emits as BLEND with scaled alpha");
}

static void TestRigidAnimationPose ()
{
   std::printf ("\n[Test 28] Sample a rigid node clip into per-draw worlds\n");

   SNEEZE::DEP::GLTF_MODEL model;
   SNEEZE::DEP::GLTF_MESH mesh;
   mesh.aPrimitive.push_back (Prim_Triangle (0, 0.0f));
   model.aMesh.push_back (std::move (mesh));
   model.aMaterial.push_back (SNEEZE::DEP::GLTF_MATERIAL ());

   SNEEZE::DEP::GLTF_NODE node;
   node.nMesh = 0;
   model.aNode.push_back (node);
   model.aRoot.push_back (0);

   SNEEZE::DEP::GLTF_CHANNEL channel;
   channel.nNode   = 0;
   channel.ePath   = SNEEZE::DEP::GLTF_CHANNEL::kTRANSLATION;
   channel.eInterp = SNEEZE::DEP::GLTF_CHANNEL::kLINEAR;
   channel.aTime   = { 0.0f, 1.0f };
   channel.aValue  = { 0.0f, 0.0f, 0.0f,  0.0f, 2.0f, 0.0f };
   SNEEZE::DEP::GLTF_ANIMATION anim;
   anim.sName     = "hand";
   anim.dDuration = 1.0;
   anim.aChannel.push_back (std::move (channel));
   model.aAnimation.push_back (std::move (anim));

   SNEEZE::GLTF_RENDER_MODEL render;
   bool bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), render);
   Check (bBuilt  &&  render.aMesh.size () == 1, "Rigid triangle with a clip built");
   if (!render.aMesh.empty ())
      Check (render.aMesh[0].nSkin < 0  &&  render.aMesh[0].nNode == 0, "Draw records its glTF node and is rigid");

   std::vector<std::vector<float>> aPalette;
   std::vector<SNEEZE::DEP::GLTF_NODE> aPose;
   std::vector<FMATRIX44> aMeshWorld;
   bool bT0 = false;
   if (!render.model.aAnimation.empty ())
      bT0 = SNEEZE::Gltf_Render_Model_Pose (render, render.model.aAnimation[0], 0.0, aPose, aPalette, &aMeshWorld);
   Check (bT0  &&  aMeshWorld.size () == 1, "Pose at t=0 packed one rigid world");
   if (!aMeshWorld.empty ())
   {
      Check (std::fabs (aMeshWorld[0].afElement[12]) < 1.0e-5f
          &&  std::fabs (aMeshWorld[0].afElement[13]) < 1.0e-5f
          &&  std::fabs (aMeshWorld[0].afElement[14]) < 1.0e-5f, "t=0 keeps the rest translation");
   }

   bool bT1 = false;
   if (!render.model.aAnimation.empty ())
      bT1 = SNEEZE::Gltf_Render_Model_Pose (render, render.model.aAnimation[0], 1.0, aPose, aPalette, &aMeshWorld);
   Check (bT1  &&  aMeshWorld.size () == 1, "Pose at t=1 packed a rigid world");
   if (!aMeshWorld.empty ())
   {
      Check (std::fabs (aMeshWorld[0].afElement[12]) < 1.0e-5f
          &&  std::fabs (aMeshWorld[0].afElement[13]) < 1.0e-5f
          &&  std::fabs (aMeshWorld[0].afElement[14] - 2.0f) < 1.0e-5f, "t=1 maps glTF +Y translation to world +Z");
   }

   if (!render.aMesh.empty ())
      Check (std::fabs (render.aMesh[0].mWorld.afElement[14]) < 1.0e-5f, "Shared rest mWorld was not mutated");
}

// ---------------------------------------------------------------------------

static void Bin_Append (std::vector<uint8_t>& aBin, const void* pData, size_t nLen)
{
   const uint8_t* pByte = static_cast<const uint8_t*> (pData);
   aBin.insert (aBin.end (), pByte, pByte + nLen);
}

static void Bin_Float (std::vector<uint8_t>& aBin, float fValue)
{
   Bin_Append (aBin, &fValue, sizeof (fValue));
}

static void Bin_U32 (std::vector<uint8_t>& aBin, uint32_t nValue)
{
   Bin_Append (aBin, &nValue, sizeof (nValue));
}

static std::vector<uint8_t> Glb_Pack (const std::string& sJson, const std::vector<uint8_t>& aBin)
{
   std::string sJsonPad = sJson;
   while ((sJsonPad.size () % 4) != 0)
      sJsonPad.push_back (' ');

   std::vector<uint8_t> aBinPad = aBin;
   while ((aBinPad.size () % 4) != 0)
      aBinPad.push_back (0);

   const uint32_t nJson = static_cast<uint32_t> (sJsonPad.size ());
   const uint32_t nBin  = static_cast<uint32_t> (aBinPad.size ());
   const uint32_t nTotal = 12u + 8u + nJson + 8u + nBin;
   std::vector<uint8_t> aOut;
   aOut.reserve (nTotal);

   auto PushU32 = [&aOut] (uint32_t nValue)
   {
      aOut.push_back (static_cast<uint8_t> (nValue));
      aOut.push_back (static_cast<uint8_t> (nValue >> 8));
      aOut.push_back (static_cast<uint8_t> (nValue >> 16));
      aOut.push_back (static_cast<uint8_t> (nValue >> 24));
   };

   aOut.push_back ('g');
   aOut.push_back ('l');
   aOut.push_back ('T');
   aOut.push_back ('F');
   PushU32 (2);
   PushU32 (nTotal);
   PushU32 (nJson);
   PushU32 (0x4E4F534A);
   aOut.insert (aOut.end (), sJsonPad.begin (), sJsonPad.end ());
   PushU32 (nBin);
   PushU32 (0x004E4942);
   aOut.insert (aOut.end (), aBinPad.begin (), aBinPad.end ());
   return aOut;
}

static bool Index_Is (const std::vector<uint32_t>& aIndex, const std::vector<uint32_t>& aExpect)
{
   bool bSame = aIndex.size () == aExpect.size ();
   for (size_t nI = 0; bSame  &&  nI < aIndex.size (); nI++)
      bSame = aIndex[nI] == aExpect[nI];
   return bSame;
}

// Test 29: glTF LINES, LINE_STRIP and LINE_LOOP become a 1px line list
static void TestLinePrimitives ()
{
   std::printf ("\n[Test 29] glTF line primitives\n");

   std::vector<uint8_t> aBin;
   const float aLinePos[] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f };
   const float aLineColor[] = { 1.0f, 0.0f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f, 0.5f,  1.0f, 1.0f, 1.0f, 1.0f };
   const float aStripPos[] = { 2.0f, 0.0f, 0.0f,  3.0f, 0.0f, 0.0f,  3.0f, 1.0f, 0.0f };
   const float aLoopPos[] = { 4.0f, 0.0f, 0.0f,  5.0f, 0.0f, 0.0f,  5.0f, 1.0f, 0.0f };
   for (float fValue : aLinePos)
      Bin_Float (aBin, fValue);
   for (float fValue : aLineColor)
      Bin_Float (aBin, fValue);
   for (float fValue : aStripPos)
      Bin_Float (aBin, fValue);
   for (float fValue : aLoopPos)
      Bin_Float (aBin, fValue);
   Bin_U32 (aBin, 0);
   Bin_U32 (aBin, 1);
   Bin_U32 (aBin, 2);

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,"
      "\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"materials\":["
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.25,0.5,0.75,0.5]},\"alphaMode\":\"BLEND\"},"
      "{},"
      "{}"
      "],"
      "\"meshes\":[{\"primitives\":["
      "{\"attributes\":{\"POSITION\":0,\"COLOR_0\":1},\"material\":0,\"mode\":1},"
      "{\"attributes\":{\"POSITION\":2},\"material\":1,\"mode\":3},"
      "{\"attributes\":{\"POSITION\":3},\"indices\":4,\"material\":2,\"mode\":2}"
      "]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC4\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
      "{\"bufferView\":4,\"componentType\":5125,\"count\":3,\"type\":\"SCALAR\"}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":64},"
      "{\"buffer\":0,\"byteOffset\":112,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":148,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":184,\"byteLength\":12}"
      "],"
      "\"buffers\":[{\"byteLength\":196}]"
      "}";

   std::vector<uint8_t> aGlb = Glb_Pack (szJson, aBin);
   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;
   bool bOk = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);
   Check (bOk, "Line GLB parsed");
   if (!bOk)
   {
      std::printf ("    error: %s\n", sError.c_str ());
      return;
   }

   Check (model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 3, "Three line primitives loaded");
   if (model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 3)
   {
      const SNEEZE::DEP::GLTF_PRIMITIVE& rList  = model.aMesh[0].aPrimitive[0];
      const SNEEZE::DEP::GLTF_PRIMITIVE& rStrip = model.aMesh[0].aPrimitive[1];
      const SNEEZE::DEP::GLTF_PRIMITIVE& rLoop  = model.aMesh[0].aPrimitive[2];

      Check (rList.eTopology == SNEEZE::DEP::GLTF_PRIMITIVE::kLINES
          && rStrip.eTopology == SNEEZE::DEP::GLTF_PRIMITIVE::kLINES
          && rLoop.eTopology == SNEEZE::DEP::GLTF_PRIMITIVE::kLINES, "All three modes are a line list");
      Check (Index_Is (rList.aIndex, { 0, 1, 2, 3 }), "LINES keeps its pairs");
      Check (Index_Is (rStrip.aIndex, { 0, 1, 1, 2 }), "LINE_STRIP expands to pairs");
      Check (Index_Is (rLoop.aIndex, { 0, 1, 1, 2, 2, 0 }), "LINE_LOOP closes back to the first vertex");
      Check (rList.aColor.size () == 16
          && rList.aColor[0] == 1.0f
          && rList.aColor[2] == 0.0f
          && rList.aColor[11] == 0.5f, "COLOR_0 is rgba");
      Check (rStrip.aColor.empty ()  &&  rLoop.aColor.empty (), "Primitives without COLOR_0 stay uncolored");
      Check (!model.aMaterial.empty ()
          && model.aMaterial[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND
          && model.aMaterial[0].baseColor[0] == 0.25f
          && model.aMaterial[0].baseColor[3] == 0.5f, "Line material keeps base color and BLEND");
   }

   SNEEZE::GLTF_RENDER_MODEL render;
   DMATRIX44 matIdentity = DMATRIX44::Identity ();
   bool      bBuilt = SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);
   Check (bBuilt  &&  render.aMesh.size () == 3, "Build emits one draw per line primitive");
   if (bBuilt  &&  render.aMesh.size () == 3)
   {
      Check (render.aMesh[0].eTopology == SNEEZE::DEP::GLTF_PRIMITIVE::kLINES
          && render.aMesh[0].bUnlit
          && render.aMesh[0].eAlpha == SNEEZE::DEP::GLTF_MATERIAL::kBLEND
          && render.aMesh[0].rgbaBaseColor.fR == 0.25f
          && render.aMesh[0].rgbaBaseColor.fA == 0.5f
          && render.aMesh[0].pfColor != nullptr
          && render.aMesh[0].uCount_Index == 4, "First draw is an unlit blended colored line list");
      Check (render.aMesh[1].bUnlit  &&  render.aMesh[1].uCount_Index == 4, "Strip draw is unlit");
      Check (render.aMesh[2].bUnlit  &&  render.aMesh[2].uCount_Index == 6, "Loop draw is unlit");
   }
}

// A one-mesh glTF JSON with a single primitive over bufferView 0's positions
// (count vertices), written as a glTF that names its buffer by URI.
static std::string Gltf_Json (const char* szPrimitive, const char* szExtraAccessor, const char* szExtraView, size_t nPositionCount, size_t nBinBytes)
{
   std::string sJson =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{" + std::string (szPrimitive) + "}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":" + std::to_string (nPositionCount) + ",\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,1]}" + szExtraAccessor + "],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" + std::to_string (nPositionCount * 12) + "}" + szExtraView + "],"
      "\"buffers\":[{\"uri\":\"parts/tri.bin\",\"byteLength\":" + std::to_string (nBinBytes) + "}]}";

   return sJson;
}

// Test 30: external buffers, strips, fans, flat normals and morph targets
static void TestGltfCore ()
{
   std::printf ("\n[Test 30] glTF external buffers, strips, fans, flat normals, morph targets\n");

   std::vector<uint8_t> aBin;
   const float          aTri[] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   for (float fValue : aTri)
      Bin_Float (aBin, fValue);

   std::string                        sJson = Gltf_Json ("\"primitives\":[{\"attributes\":{\"POSITION\":0}}]", "", "", 3, aBin.size ());
   const std::vector<uint8_t>         aJson (sJson.begin (), sJson.end ());
   SNEEZE::DEP::GLTF_MODEL            model;
   std::string                        sError;
   std::vector<SNEEZE::DEP::GLTF_EXTERNAL> aExternal;

   Check (!SNEEZE::DEP::GLTF::Load (aJson.data (), aJson.size (), model, sError)  &&  sError.find ("external") != std::string::npos, "A glTF with an external buffer fails when none is supplied");
   Check (SNEEZE::DEP::GLTF::External_List (aJson.data (), aJson.size (), aExternal, sError)  &&  aExternal.size () == 1  &&  aExternal[0].sUri == "parts/tri.bin"  &&  aExternal[0].bBuffer, "External_List names the buffer");

   SNEEZE::DEP::GLTF_EXTERNAL_MAP mapExternal;
   mapExternal["parts/tri.bin"] = &aBin;
   bool bOk = SNEEZE::DEP::GLTF::Load (aJson.data (), aJson.size (), model, sError, &mapExternal);
   Check (bOk, "A glTF with an external buffer loads when it is supplied");
   if (bOk  &&  model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 1)
   {
      const SNEEZE::DEP::GLTF_PRIMITIVE& prim = model.aMesh[0].aPrimitive[0];

      Check (prim.aPosition.size () == 9  &&  prim.aPosition[3] == 1.0f  &&  prim.aPosition[7] == 1.0f, "External buffer positions are read");
      Check (prim.aNormal.size () == 9  &&  prim.aNormal[2] == 1.0f  &&  prim.aNormal[5] == 1.0f  &&  prim.aNormal[8] == 1.0f, "A primitive with no normals gets flat ones");
      Check (Index_Is (prim.aIndex, { 0, 1, 2 }), "Flat normals leave one index per vertex");
   }

   std::vector<uint8_t> aShort (aBin.begin (), aBin.begin () + 12);
   mapExternal["parts/tri.bin"] = &aShort;
   Check (!SNEEZE::DEP::GLTF::Load (aJson.data (), aJson.size (), model, sError, &mapExternal), "A buffer shorter than it declares is rejected");

   // A strip and a fan over four vertices.
   std::vector<uint8_t> aQuad;
   const float          aStrip[] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f,  1.0f, 1.0f, 0.0f };
   const float          aFan[]   = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  1.0f, 1.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   for (float fValue : aStrip)
      Bin_Float (aQuad, fValue);
   for (int nMode = 5; nMode <= 6; nMode++)
   {
      if (nMode == 6)
      {
         aQuad.clear ();
         for (float fValue : aFan)
            Bin_Float (aQuad, fValue);
      }

      std::string                sQuad = Gltf_Json (nMode == 5 ? "\"primitives\":[{\"attributes\":{\"POSITION\":0},\"mode\":5}]" : "\"primitives\":[{\"attributes\":{\"POSITION\":0},\"mode\":6}]", "", "", 4, aQuad.size ());
      const std::vector<uint8_t> aQuadJson (sQuad.begin (), sQuad.end ());

      mapExternal["parts/tri.bin"] = &aQuad;
      bOk = SNEEZE::DEP::GLTF::Load (aQuadJson.data (), aQuadJson.size (), model, sError, &mapExternal);
      Check (bOk  &&  model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 1  &&  model.aMesh[0].aPrimitive[0].aPosition.size () == 18, nMode == 5 ? "A triangle strip becomes two triangles" : "A triangle fan becomes two triangles");
      if (bOk  &&  model.aMesh[0].aPrimitive[0].aPosition.size () == 18)
      {
         const std::vector<float>& aP = model.aMesh[0].aPrimitive[0].aPosition;

         if (nMode == 5)
            Check (aP[9] == 0.0f  &&  aP[10] == 1.0f  &&  aP[12] == 1.0f  &&  aP[13] == 0.0f  &&  aP[15] == 1.0f  &&  aP[16] == 1.0f, "The strip's second triangle is (2, 1, 3), the winding kept");
         else
            Check (aP[9] == 0.0f  &&  aP[10] == 0.0f  &&  aP[12] == 1.0f  &&  aP[13] == 1.0f  &&  aP[15] == 0.0f  &&  aP[16] == 1.0f, "The fan's second triangle is (0, 2, 3)");
      }
   }

   // A morph target at weight 0.5 moves every vertex up by half its delta.
   std::vector<uint8_t> aMorph (aBin);
   for (int nVertex = 0; nVertex < 3; nVertex++)
   {
      Bin_Float (aMorph, 0.0f);
      Bin_Float (aMorph, 0.0f);
      Bin_Float (aMorph, 1.0f);
   }

   std::string sMorph = Gltf_Json ("\"primitives\":[{\"attributes\":{\"POSITION\":0},\"targets\":[{\"POSITION\":1}]}],\"weights\":[0.5]",
                                   ",{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}", ",{\"buffer\":0,\"byteOffset\":36,\"byteLength\":36}", 3, aMorph.size ());
   const std::vector<uint8_t> aMorphJson (sMorph.begin (), sMorph.end ());

   mapExternal["parts/tri.bin"] = &aMorph;
   bOk = SNEEZE::DEP::GLTF::Load (aMorphJson.data (), aMorphJson.size (), model, sError, &mapExternal);
   Check (bOk  &&  model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 1  &&  model.aMesh[0].aPrimitive[0].aPosition.size () == 9, "A morph target glTF loads");
   if (bOk  &&  model.aMesh[0].aPrimitive[0].aPosition.size () == 9)
   {
      const std::vector<float>& aP = model.aMesh[0].aPrimitive[0].aPosition;

      Check (aP[2] == 0.0f  &&  aP[5] == 0.0f  &&  aP[8] == 0.0f, "Morph weights are not baked into the stored primitive");
      Check (model.aMesh[0].aWeight.size () == 1  &&  model.aMesh[0].aWeight[0] == 0.5f
          && model.aMesh[0].aPrimitive[0].aMorph.size () == 1
          && model.aMesh[0].aPrimitive[0].aMorph[0].aPosition.size () == 9
          && model.aMesh[0].aPrimitive[0].aMorph[0].aPosition[2] == 1.0f, "The target and the mesh's default weight are kept");

      SNEEZE::DEP::GLTF_PRIMITIVE baked;
      SNEEZE::DEP::GLTF::Morph_Bake (model.aMesh[0].aPrimitive[0], model.aMesh[0].aWeight, baked);
      Check (baked.aPosition.size () == 9  &&  baked.aPosition[2] == 0.5f  &&  baked.aPosition[5] == 0.5f  &&  baked.aPosition[8] == 0.5f  &&  baked.aPosition[3] == 1.0f, "Baking the default weight moves each vertex by half its delta");
   }
}

// Test 31: scenes, cameras, and a node's morph weights (including texcoord and color)
static void TestSceneCameraMorph ()
{
   std::printf ("\n[Test 31] scenes, cameras and node morph weights\n");

   const char* szScene =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":1,"
      "\"scenes\":[{\"name\":\"A\",\"nodes\":[0]},{\"name\":\"B\",\"nodes\":[1,2]}],"
      "\"nodes\":[{\"camera\":0},{\"camera\":1},{}],"
      "\"cameras\":["
      "{\"name\":\"persp\",\"type\":\"perspective\",\"perspective\":{\"yfov\":0.5,\"znear\":0.1,\"aspectRatio\":1.5}},"
      "{\"name\":\"ortho\",\"type\":\"orthographic\",\"orthographic\":{\"xmag\":2,\"ymag\":1,\"zfar\":10,\"znear\":0.2}}"
      "]"
      "}";
   const std::vector<uint8_t> aScene (szScene, szScene + std::strlen (szScene));
   SNEEZE::DEP::GLTF_MODEL model;
   std::string sError;

   bool bOk = SNEEZE::DEP::GLTF::Load (aScene.data (), aScene.size (), model, sError);
   Check (bOk  &&  model.aScene.size () == 2  &&  model.nScene == 1  &&  model.aRoot.size () == 2  &&  model.aRoot[0] == 1  &&  model.aRoot[1] == 2, "The default scene is the one the asset names");
   Check (bOk  &&  model.aScene[0].sName == "A"  &&  model.aScene[0].aRoot.size () == 1  &&  model.aScene[0].aRoot[0] == 0, "The other scene is kept");
   Check (bOk  &&  model.aCamera.size () == 2
       && model.aNode[0].nCamera == 0  &&  model.aNode[1].nCamera == 1  &&  model.aNode[2].nCamera < 0, "Nodes point at their cameras");
   auto Close = [] (double dA, double dB) { return std::fabs (dA - dB) < 1.0e-5; };
   Check (bOk  &&  model.aCamera[0].bPerspective  &&  Close (model.aCamera[0].dYFov, 0.5)  &&  Close (model.aCamera[0].dAspect, 1.5)  &&  Close (model.aCamera[0].dZNear, 0.1)  &&  !model.aCamera[0].bZFar, "A perspective camera with no far plane is infinite");
   Check (bOk  &&  !model.aCamera[1].bPerspective  &&  Close (model.aCamera[1].dXMag, 2.0)  &&  Close (model.aCamera[1].dYMag, 1.0)  &&  Close (model.aCamera[1].dZFar, 10.0)  &&  Close (model.aCamera[1].dZNear, 0.2), "An orthographic camera is read");

   bOk = SNEEZE::DEP::GLTF::Load (aScene.data (), aScene.size (), model, sError, nullptr, 0);
   Check (bOk  &&  model.nScene == 0  &&  model.aRoot.size () == 1  &&  model.aRoot[0] == 0, "An explicit scene index selects that scene");
   Check (!SNEEZE::DEP::GLTF::Load (aScene.data (), aScene.size (), model, sError, nullptr, 3)  &&  model.aNode.empty (), "A scene index past the asset fails and leaves the model empty");

   std::vector<uint8_t> aBin;
   const float aPos[]   = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
   const float aUv[]    = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   const float aColor[] = { 1.0f, 0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 1.0f };
   const float aDPos[]  = { 0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f };
   const float aDUv[]   = { 0.0f, 0.5f,  0.0f, 0.5f,  0.0f, 0.5f };
   const float aDColor[] = { 0.0f, 0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f, 0.0f,  0.0f, 0.0f, 1.0f, 0.0f };
   for (float fValue : aPos)    Bin_Float (aBin, fValue);
   for (float fValue : aUv)     Bin_Float (aBin, fValue);
   for (float fValue : aColor)  Bin_Float (aBin, fValue);
   for (float fValue : aDPos)   Bin_Float (aBin, fValue);
   for (float fValue : aDUv)    Bin_Float (aBin, fValue);
   for (float fValue : aDColor) Bin_Float (aBin, fValue);

   const char* szMorph =
      "{"
      "\"asset\":{\"version\":\"2.0\"},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0,\"weights\":[1]}],"
      "\"meshes\":[{\"weights\":[0.5],\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"COLOR_0\":2},\"targets\":[{\"POSITION\":3,\"TEXCOORD_0\":4,\"COLOR_0\":5}]}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
      "{\"bufferView\":4,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
      "{\"bufferView\":5,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":108,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":144,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":168,\"byteLength\":48}"
      "],"
      "\"buffers\":[{\"byteLength\":216}]"
      "}";
   std::vector<uint8_t> aGlb = Glb_Pack (szMorph, aBin);
   bOk = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);
   Check (bOk  &&  model.aNode.size () == 1  &&  model.aNode[0].aWeight.size () == 1  &&  model.aNode[0].aWeight[0] == 1.0f, "A node's morph weights are kept");

   SNEEZE::GLTF_RENDER_MODEL render;
   DMATRIX44 matIdentity = DMATRIX44::Identity ();
   bool      bBuilt = bOk  &&  SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);
   Check (bBuilt  &&  render.aMesh.size () == 1  &&  render.aMesh[0].uCount_Vertex == 3, "The morphed node builds one draw");
   if (bBuilt  &&  render.aMesh.size () == 1  &&  render.aMesh[0].pfPosition  &&  render.aMesh[0].pfTexCoord  &&  render.aMesh[0].pfColor)
   {
      Check (render.aMesh[0].pfPosition[2] == 1.0f  &&  render.aMesh[0].pfPosition[5] == 1.0f, "The node's weight overrides the mesh weight");
      Check (render.aMesh[0].pfTexCoord[1] == 0.5f  &&  render.aMesh[0].pfTexCoord[3] == 0.5f, "TEXCOORD_0 deltas are applied");
      Check (render.aMesh[0].pfColor[2] == 1.0f  &&  render.aMesh[0].pfColor[3] == 1.0f, "COLOR_0 deltas are applied and the alpha is kept");
      Check (render.aMesh[0].pfNormal != nullptr  &&  render.aMesh[0].pfNormal[2] == 1.0f, "Flat normals are generated from the morphed positions");
   }
   else
      Check (false, "The draw carries position, texcoord, color and a flat normal");

   std::string sExternal (szMorph);
   sExternal.replace (sExternal.find ("{\"byteLength\":216}"), std::strlen ("{\"byteLength\":216}"), "{\"uri\":\"morph.bin\",\"byteLength\":216}");
   const std::vector<uint8_t> aExternalJson (sExternal.begin (), sExternal.end ());
   std::vector<SNEEZE::DEP::GLTF_EXTERNAL> aExternal;
   Check (SNEEZE::DEP::GLTF::External_List (aExternalJson.data (), aExternalJson.size (), aExternal, sError)  &&  aExternal.size () == 1  &&  aExternal[0].sUri == "morph.bin", "External_List reads a glTF whose nodes carry weights");

   std::string sRest (szMorph);
   sRest.replace (sRest.find ("\"weights\":[1]"), std::strlen ("\"weights\":[1]"), "\"weights\":[0]");
   sRest.replace (sRest.find ("\"weights\":[0.5]"), std::strlen ("\"weights\":[0.5]"), "\"weights\":[0]");
   std::vector<uint8_t> aRest = Glb_Pack (sRest.c_str (), aBin);
   bOk = SNEEZE::DEP::GLTF::Load (aRest.data (), aRest.size (), model, sError);
   Check (bOk  &&  model.aMesh.size () == 1  &&  model.aMesh[0].aPrimitive.size () == 1  &&  model.aMesh[0].aPrimitive[0].aMorph.empty ()  &&  !model.aMesh[0].aPrimitive[0].bFlatNormal  &&  !model.aMesh[0].aPrimitive[0].aNormal.empty (), "Targets at rest everywhere are dropped and flat normals made at load");
}

static const char* s_szTriangleAccessor =
   "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]}";

static void Triangle_Bin (std::vector<uint8_t>& aBin)
{
   const float aPos[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };

   for (float fValue : aPos)
      Bin_Float (aBin, fValue);
}

static void TestGltf21Attributes ()
{
   std::printf ("\n[Test 32] glTF 2.1 non-sequential TEXCOORD and COLOR sets\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);
   const float aUv0[6] = { 0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f };
   const float aUv3[6] = { 0.5f, 0.5f,  0.25f, 0.75f,  0.75f, 0.25f };
   for (float fValue : aUv0) Bin_Float (aBin, fValue);
   for (float fValue : aUv3) Bin_Float (aBin, fValue);
   for (int nI = 0; nI < 12; nI++) Bin_Float (aBin, (nI % 4 == 3) ? 1.0f : 0.5f);

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1,\"TEXCOORD_3\":2,\"COLOR_1\":3}}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"}"
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
      "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":24},"
      "{\"buffer\":0,\"byteOffset\":84,\"byteLength\":48}"
      "],"
      "\"buffers\":[{\"byteLength\":132}]"
      "}";

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   std::vector<uint8_t>    aGlb = Glb_Pack (szJson, aBin);
   bool                    bOk  = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);

   Check (bOk, "A 2.1 file with TEXCOORD_3 and COLOR_1 parses");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   if (bOk  &&  !model.aMesh.empty ()  &&  !model.aMesh[0].aPrimitive.empty ())
   {
      const SNEEZE::DEP::GLTF_PRIMITIVE& prim = model.aMesh[0].aPrimitive[0];

      Check (prim.aTexCoord.size () == 6  &&  prim.aTexCoord[2] == 1.0f, "TEXCOORD_0 fills the first slot");
      Check (prim.aTexCoord1.size () == 6  &&  prim.aTexCoord1[0] == 0.5f, "TEXCOORD_3 fills the second slot");
      Check (prim.aColor.size () == 12  &&  prim.aColor[0] == 0.5f, "COLOR_1 is read when COLOR_0 is absent");
   }
   else
      Check (false, "The primitive was mapped");
}

static void TestGltf21NodeVisibility ()
{
   std::printf ("\n[Test 33] KHR_node_visibility\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);

   std::string sJson =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"extensionsUsed\":[\"KHR_node_visibility\"],"
      "\"extensionsRequired\":[\"KHR_node_visibility\"],"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],"
      "\"nodes\":[{\"mesh\":0},{\"mesh\":0,\"children\":[2],\"extensions\":{\"KHR_node_visibility\":{\"visible\":false}}},{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[";
   sJson += s_szTriangleAccessor;
   sJson += "],\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   std::vector<uint8_t>    aGlb = Glb_Pack (sJson, aBin);
   bool                    bOk  = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);

   Check (bOk, "A file requiring KHR_node_visibility loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   Check (bOk  &&  model.aNode.size () == 3  &&  model.aNode[0].bVisible  &&  !model.aNode[1].bVisible  &&  model.aNode[2].bVisible, "Only the node marked hidden is hidden");

   SNEEZE::GLTF_RENDER_MODEL render;
   DMATRIX44                 matIdentity = DMATRIX44::Identity ();
   bool                      bBuilt      = bOk  &&  SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);

   Check (bBuilt  &&  !render.aMesh.empty ()  &&  render.aMesh[0].uCount_Vertex == 3, "The hidden node and its child draw nothing");
}

static void TestGltf21Accessors ()
{
   std::printf ("\n[Test 34] glTF 2.1 accessor types\n");

   std::vector<uint8_t> aBin;
   const double aPos[9] = { 0.0, 0.0, 0.0,  1.0, 0.0, 0.0,  0.0, 1.0, 0.0 };
   Bin_Append (aBin, aPos, sizeof (aPos));

   const char* szDouble =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5130,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":72}],"
      "\"buffers\":[{\"byteLength\":72}]"
      "}";

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   std::vector<uint8_t>    aGlb = Glb_Pack (szDouble, aBin);
   bool                    bOk  = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);

   Check (bOk, "A DOUBLE position accessor loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (bOk  &&  !model.aMesh.empty ()  &&  !model.aMesh[0].aPrimitive.empty ()
       &&  model.aMesh[0].aPrimitive[0].aPosition.size () == 9  &&  model.aMesh[0].aPrimitive[0].aPosition[3] == 1.0f, "DOUBLE positions narrow to float");

   std::vector<uint8_t> aBinF;
   Triangle_Bin (aBinF);
   Bin_Append (aBinF, aPos, 8);

   const char* szHalf =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"max\":[1.0,1.0,0.0],\"min\":[0.0,0.0,0.0]},"
      "{\"bufferView\":1,\"componentType\":5131,\"count\":4,\"type\":\"SCALAR\"},"
      "{\"bufferView\":1,\"componentType\":5134,\"count\":1,\"type\":\"SCALAR\"}"
      "],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":8}],"
      "\"buffers\":[{\"byteLength\":44}]"
      "}";

   SNEEZE::DEP::GLTF_MODEL modelHalf;
   std::vector<uint8_t>    aGlbHalf = Glb_Pack (szHalf, aBinF);
   bOk = SNEEZE::DEP::GLTF::Load (aGlbHalf.data (), aGlbHalf.size (), modelHalf, sError);
   Check (bOk, "Unused HALF_FLOAT and INT64 accessors do not stop the file loading");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
}

static void TestGltf21Ignored ()
{
   std::printf ("\n[Test 35] glTF 2.1 uids, thumbnails, promoted extensions, multiple scenes\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);

   std::string sJson =
      "{"
      "\"asset\":{\"version\":\"2.1\",\"uid\":\"urn:uuid:00000000-0000-0000-0000-000000000001\"},"
      "\"thumbnails\":[{\"uri\":\"thumb.png\"}],"
      "\"extensionsUsed\":[\"EXT_texture_webp\",\"KHR_materials_emissive_strength\",\"KHR_mesh_quantization\"],"
      "\"extensionsRequired\":[\"EXT_texture_webp\",\"KHR_materials_emissive_strength\",\"KHR_mesh_quantization\"],"
      "\"scene\":1,\"scenes\":[{\"nodes\":[0],\"uid\":\"a\"},{\"nodes\":[1],\"uid\":\"b\"}],"
      "\"nodes\":[{\"mesh\":0,\"uid\":\"n0\"},{\"mesh\":0,\"uid\":\"n1\"}],"
      "\"materials\":[{\"emissiveFactor\":[1.0,1.0,1.0],\"extensions\":{\"KHR_materials_emissive_strength\":{\"emissiveStrength\":4.0}}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
      "\"accessors\":[";
   sJson += s_szTriangleAccessor;
   sJson += "],\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   std::vector<uint8_t>    aGlb = Glb_Pack (sJson, aBin);
   bool                    bOk  = SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);

   Check (bOk, "uids, thumbnails and the promoted extensions load");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (bOk  &&  model.aRoot.size () == 1  &&  model.aRoot[0] == 1, "The default scene is the one drawn");
}

static void WriteU64LE (std::vector<uint8_t>& aOut, uint64_t n)
{
   for (int nI = 0; nI < 8; nI++)
      aOut.push_back (static_cast<uint8_t> ((n >> (8 * nI)) & 0xFF));
}

static std::vector<uint8_t> Glb_V3 (const std::string& sJson, const std::vector<uint8_t>& aBin, bool bBinFirst)
{
   auto U32 = [] (std::vector<uint8_t>& aOut, uint32_t n)
   {
      aOut.push_back (static_cast<uint8_t> (n));
      aOut.push_back (static_cast<uint8_t> (n >> 8));
      aOut.push_back (static_cast<uint8_t> (n >> 16));
      aOut.push_back (static_cast<uint8_t> (n >> 24));
   };
   auto Chunk = [&] (std::vector<uint8_t>& aOut, uint32_t nType, const uint8_t* p, size_t n, bool bPad)
   {
      U32 (aOut, nType);
      U32 (aOut, 0);
      WriteU64LE (aOut, static_cast<uint64_t> (n));
      if (p != nullptr && n > 0)
         aOut.insert (aOut.end (), p, p + n);
      if (bPad)
      {
         while ((aOut.size () % 8) != 0)
            aOut.push_back (0);
      }
   };

   std::vector<uint8_t> aOut;
   const uint32_t       nJson = 0x4E4F534Au;
   const uint32_t       nBin  = 0x004E4942u;

   aOut.insert (aOut.end (), { 'g', 'l', 'T', 'F' });
   U32 (aOut, 3);
   WriteU64LE (aOut, 0);

   if (bBinFirst)
      Chunk (aOut, nBin, aBin.data (), aBin.size (), true);

   Chunk (aOut, nJson, reinterpret_cast<const uint8_t*> (sJson.data ()), sJson.size (), !aBin.empty () && !bBinFirst);

   if (!bBinFirst && !aBin.empty ())
      Chunk (aOut, nBin, aBin.data (), aBin.size (), false);

   const uint64_t nTotal = aOut.size ();
   for (int nI = 0; nI < 8; nI++)
      aOut[static_cast<size_t> (8 + nI)] = static_cast<uint8_t> ((nTotal >> (8 * nI)) & 0xFF);

   return aOut;
}

static void TestGltf21Container ()
{
   std::printf ("\n[Test 36] GLB version 3 and minVersion\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);

   const char* szJson =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
      "\"buffers\":[{\"byteLength\":36}]"
      "}";

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   std::vector<uint8_t>    aV2  = Glb_Pack (szJson, aBin);
   std::vector<uint8_t>    aV3  = Glb_V3 (szJson, aBin, false);
   bool                    bOk  = SNEEZE::DEP::GLTF::Load (aV3.data (), aV3.size (), model, sError);

   Check (bOk, "A GLB version 3 file loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (bOk && !model.aMesh.empty () && !model.aMesh[0].aPrimitive.empty () && model.aMesh[0].aPrimitive[0].aPosition.size () == 9 && model.aMesh[0].aPrimitive[0].aPosition[3] == 1.0f, "Version 3 positions match the version 2 layout");

   std::vector<uint8_t> aBinFirst = Glb_V3 (szJson, aBin, true);
   bOk = SNEEZE::DEP::GLTF::Load (aBinFirst.data (), aBinFirst.size (), model, sError);
   Check (bOk && !model.aMesh.empty () && model.aMesh[0].aPrimitive[0].aPosition[3] == 1.0f, "A version 3 file whose JSON chunk is not first loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   std::vector<uint8_t> aShort (aV3.begin (), aV3.begin () + 24);
   bOk = SNEEZE::DEP::GLTF::Load (aShort.data (), aShort.size (), model, sError);
   Check (!bOk && model.aMesh.empty (), "A truncated version 3 GLB fails with no model");

   std::vector<uint8_t> aLie = aV3;
   aLie[8] = 0xFF;
   aLie[9] = 0xFF;
   bOk = SNEEZE::DEP::GLTF::Load (aLie.data (), aLie.size (), model, sError);
   Check (!bOk && model.aMesh.empty (), "A version 3 length past the buffer fails");

   std::vector<uint8_t> aCustom = aV3;
   if (aCustom.size () > 20)
   {
      aCustom[16] = 1;
      aCustom[17] = 0;
      aCustom[18] = 0;
      aCustom[19] = 0;
   }
   bOk = SNEEZE::DEP::GLTF::Load (aCustom.data (), aCustom.size (), model, sError);
   Check (!bOk, "A version 3 chunk of unknown type fails");

   std::vector<uint8_t> aV2Swap = aV2;
   if (aV2Swap.size () > 20)
   {
      aV2Swap[16] = 0x42;
      aV2Swap[17] = 0x49;
      aV2Swap[18] = 0x4E;
      aV2Swap[19] = 0x00;
   }
   bOk = SNEEZE::DEP::GLTF::Load (aV2Swap.data (), aV2Swap.size (), model, sError);
   Check (!bOk, "A version 2 GLB whose first chunk is not JSON fails");

   const char* szMin =
      "{\"asset\":{\"version\":\"2.1\",\"minVersion\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";
   std::vector<uint8_t> aMin = Glb_Pack (szMin, aBin);
   bOk = SNEEZE::DEP::GLTF::Load (aMin.data (), aMin.size (), model, sError);
   Check (bOk, "minVersion 2.1 loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   std::string sHigh (szMin);
   sHigh.replace (sHigh.find ("2.1\"}"), std::strlen ("2.1\"}"), "2.2\"}");
   std::vector<uint8_t> aHigh = Glb_Pack (sHigh, aBin);
   bOk = SNEEZE::DEP::GLTF::Load (aHigh.data (), aHigh.size (), model, sError);
   Check (!bOk && model.aMesh.empty (), "minVersion 2.2 fails");

   bOk = SNEEZE::DEP::GLTF::Load (aV2.data (), aV2.size (), model, sError);
   Check (bOk, "A version 2 GLB still loads");
}

static void TestGltf21External ()
{
   std::printf ("\n[Test 37] external assets and packaging\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);

   const char* szChild =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";
   std::vector<uint8_t> aChild = Glb_Pack (szChild, aBin);

   std::string sParent =
      "{\"asset\":{\"version\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],"
      "\"nodes\":[{\"externalAsset\":0},{\"externalAsset\":0,\"translation\":[1,0,0]}],"
      "\"files\":[{\"bufferView\":0,\"mimeType\":\"model/gltf-binary\"}],"
      "\"externalAssets\":[{\"file\":0}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":";
   sParent += std::to_string (aChild.size ());
   sParent += "}],\"buffers\":[{\"byteLength\":";
   sParent += std::to_string (aChild.size ());
   sParent += "}]}";

   std::vector<uint8_t> aParent = Glb_Pack (sParent, aChild);
   const uint8_t*       pSlice  = nullptr;
   size_t               nSlice  = 0;
   std::string          sError;
   bool                 bSlice  = SNEEZE::DEP::GLTF::File_Slice (aParent.data (), aParent.size (), 0, nullptr, pSlice, nSlice, sError);

   Check (bSlice && pSlice != nullptr && nSlice == aChild.size () && pSlice >= aParent.data () && pSlice + nSlice <= aParent.data () + aParent.size (), "A packaged file is a pointer into the parent");
   Check (bSlice && std::memcmp (pSlice, aChild.data (), aChild.size ()) == 0, "The packaged bytes are the child");

   SNEEZE::DEP::GLTF_MODEL model;
   bool                    bOk = SNEEZE::DEP::GLTF::Load (aParent.data (), aParent.size (), model, sError);

   Check (bOk, "A parent of a packaged child loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (bOk && model.aExternalAsset.size () == 1 && model.aNode.size () == 2 && model.aNode[0].nExternalAsset == 0 && model.aNode[1].nExternalAsset == 0, "Both nodes name the one external asset");

   SNEEZE::GLTF_RENDER_MODEL render;
   DMATRIX44                 matIdentity = DMATRIX44::Identity ();
   bool                      bBuilt = bOk && SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);

   Check (bBuilt && render.aPackaged.size () == 1 && render.aMesh.size () == 2, "Two instances share one built child");
   if (render.aMesh.size () == 2)
   {
      Check (render.aMesh[0].pfPosition == render.aMesh[1].pfPosition && render.aMesh[0].pfPosition != nullptr, "The two instances use one vertex buffer");
      Check (render.aMesh[0].mWorld.afElement[12] == 0.0f && render.aMesh[1].mWorld.afElement[12] == 1.0f, "The second instance is translated on X");
   }

   const char* szMiss =
      "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"uri\":\"missing.bin\",\"byteLength\":4}]}";
   std::vector<uint8_t> aMiss (szMiss, szMiss + std::strlen (szMiss));
   std::string sMissParent =
      "{\"asset\":{\"version\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"externalAsset\":0}],"
      "\"files\":[{\"bufferView\":0,\"mimeType\":\"model/gltf+json\"}],"
      "\"externalAssets\":[{\"file\":0}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":";
   sMissParent += std::to_string (aMiss.size ());
   sMissParent += "}],\"buffers\":[{\"byteLength\":";
   sMissParent += std::to_string (aMiss.size ());
   sMissParent += "}]}";
   std::vector<uint8_t> aMissParent = Glb_Pack (sMissParent, aMiss);
   bOk = SNEEZE::DEP::GLTF::Load (aMissParent.data (), aMissParent.size (), model, sError);
   Check (!bOk && model.aMesh.empty () && sError.find ("not in the package") != std::string::npos, "An inner URI that misses the package fails the parent");

   std::string sMany = "{\"asset\":{\"version\":\"2.1\"},\"files\":[{\"uri\":\"child.glb\",\"mimeType\":\"model/gltf-binary\"}],\"externalAssets\":[";
   for (int nI = 0; nI < 257; nI++)
   {
      if (nI > 0)
         sMany += ',';
      sMany += "{\"file\":0}";
   }
   sMany += "]}";
   std::vector<uint8_t> aMany (sMany.begin (), sMany.end ());
   bOk = SNEEZE::DEP::GLTF::Load (aMany.data (), aMany.size (), model, sError);
   Check (!bOk, "More than 256 external assets fails the load");
}

static void TestGltf21Volumes ()
{
   std::printf ("\n[Test 38] shapes and bounding volumes\n");

   auto LoadVolume = [] (const std::string& sShapes, const std::string& sVolume, SNEEZE::DEP::GLTF_MODEL& model, std::string& sError) -> bool
   {
      std::vector<uint8_t> aBin;
      Triangle_Bin (aBin);
      std::string sJson =
         "{\"asset\":{\"version\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
         "\"nodes\":[{\"mesh\":0,\"boundingVolume\":";
      sJson += sVolume;
      sJson += "}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],";
      sJson += sShapes;
      sJson += ",\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
               "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";
      std::vector<uint8_t> aGlb = Glb_Pack (sJson, aBin);
      return SNEEZE::DEP::GLTF::Load (aGlb.data (), aGlb.size (), model, sError);
   };

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   bool                    bOk = LoadVolume ("\"shapes\":[{\"type\":\"sphere\",\"sphere\":{\"radius\":2}}]", "{\"shape\":0,\"translation\":[4,0,0]}", model, sError);

   Check (bOk && model.aNode.size () == 1 && model.aNode[0].bVolume && std::fabs (model.aNode[0].dp3VolumeCenter.dX - 4.0) < 1.0e-6 && std::fabs (model.aNode[0].dVolumeRadius - 2.0) < 1.0e-6, "A translated sphere keeps its radius");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   bOk = LoadVolume ("\"shapes\":[{\"type\":\"box\",\"box\":{\"size\":[2,2,2]}}]", "{\"shape\":0}", model, sError);
   Check (bOk && model.aNode[0].bVolume && std::fabs (model.aNode[0].dVolumeRadius - std::sqrt (3.0)) < 1.0e-6, "A box's corners fit in its sphere");

   bOk = LoadVolume ("\"shapes\":[{\"type\":\"capsule\",\"capsule\":{\"height\":2,\"radiusTop\":1,\"radiusBottom\":1}}]", "{\"shape\":0}", model, sError);
   Check (bOk && model.aNode[0].bVolume && std::fabs (model.aNode[0].dVolumeRadius - 2.0) < 1.0e-6, "A capsule's end spheres fit in its sphere");

   bOk = LoadVolume ("\"shapes\":[{\"type\":\"cylinder\",\"cylinder\":{\"height\":2,\"radiusTop\":1,\"radiusBottom\":1}}]", "{\"shape\":0}", model, sError);
   Check (bOk && model.aNode[0].bVolume && model.aNode[0].dVolumeRadius + 1.0e-6 >= std::sqrt (2.0), "A cylinder's rim is inside its sphere");

   bOk = LoadVolume ("\"shapes\":[{\"type\":\"plane\",\"plane\":{\"sizeX\":2,\"sizeZ\":2}}]", "{\"shape\":0}", model, sError);
   Check (bOk && !model.aNode[0].bVolume, "A plane is not a culling volume");

   bOk = LoadVolume ("\"shapes\":[{\"type\":\"pyramid\"}]", "{\"shape\":0}", model, sError);
   Check (bOk && !model.aNode[0].bVolume, "An unknown shape leaves the guess alone");
}

static void TestGltf21Review ()
{
   std::printf ("\n[Test 40] placement, aliased uri files, lenient version 2\n");

   std::vector<uint8_t> aBin;
   Triangle_Bin (aBin);

   const char* szChild =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36}]}";
   std::vector<uint8_t> aChild = Glb_Pack (szChild, aBin);

   std::string sParent =
      "{\"asset\":{\"version\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1]}],"
      "\"nodes\":[{\"externalAsset\":0},{\"externalAsset\":0,\"translation\":[1,0,0]}],"
      "\"files\":[{\"bufferView\":0,\"mimeType\":\"model/gltf-binary\"}],"
      "\"externalAssets\":[{\"file\":0}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":";
   sParent += std::to_string (aChild.size ());
   sParent += "}],\"buffers\":[{\"byteLength\":";
   sParent += std::to_string (aChild.size ());
   sParent += "}]}";

   std::vector<uint8_t>    aParent = Glb_Pack (sParent, aChild);
   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   bool                    bOk = SNEEZE::DEP::GLTF::Load (aParent.data (), aParent.size (), model, sError);

   DMATRIX44 matPlace = DMATRIX44::Translation ({ 10.0, 0.0, 0.0 });

   SNEEZE::GLTF_RENDER_MODEL render;
   bool                      bBuilt = bOk  &&  SNEEZE::Gltf_Render_Model_Build (std::move (model), matPlace, render);

   Check (bBuilt  &&  render.aMesh.size () == 2, "A placed parent builds both packaged instances");
   if (render.aMesh.size () == 2)
   {
      Check (std::fabs (render.aMesh[0].mWorld.afElement[12] - 10.0f) < 1e-4f, "The first instance sits at the placement");
      Check (std::fabs (render.aMesh[1].mWorld.afElement[12] - 11.0f) < 1e-4f, "The second instance sits one metre past the placement");
   }

   const char* szAliasChild =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
      "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],\"buffers\":[{\"uri\":\"child.bin\",\"byteLength\":36}]}";
   std::vector<uint8_t> aAlias (szAliasChild, szAliasChild + std::strlen (szAliasChild));

   std::string sAlias =
      "{\"asset\":{\"version\":\"2.1\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"externalAsset\":0}],"
      "\"files\":[{\"bufferView\":0,\"mimeType\":\"model/gltf+json\",\"aliases\":[{\"alias\":\"child.bin\",\"file\":1}]},"
      "{\"uri\":\"https://example.invalid/real.bin\",\"mimeType\":\"application/octet-stream\"}],"
      "\"externalAssets\":[{\"file\":0}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":";
   sAlias += std::to_string (aAlias.size ());
   sAlias += "}],\"buffers\":[{\"byteLength\":";
   sAlias += std::to_string (aAlias.size ());
   sAlias += "}]}";
   std::vector<uint8_t> aAliasParent = Glb_Pack (sAlias, aAlias);

   std::vector<SNEEZE::DEP::GLTF_EXTERNAL> aNeed;
   bool bList = SNEEZE::DEP::GLTF::External_List (aAliasParent.data (), aAliasParent.size (), aNeed, sError);

   Check (bList  &&  aNeed.size () == 1  &&  aNeed[0].sUri == "https://example.invalid/real.bin"  &&  aNeed[0].bBuffer, "An alias to a uri file is listed as a buffer to fetch");

   SNEEZE::DEP::GLTF_EXTERNAL_MAP mapFile;
   mapFile["https://example.invalid/real.bin"] = &aBin;

   SNEEZE::DEP::GLTF_MODEL modelAlias;
   bOk = SNEEZE::DEP::GLTF::Load (aAliasParent.data (), aAliasParent.size (), modelAlias, sError, &mapFile);
   Check (bOk, "The parent of an aliased child loads with the fetched file");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   SNEEZE::GLTF_RENDER_MODEL renderAlias;
   bBuilt = bOk  &&  SNEEZE::Gltf_Render_Model_Build (std::move (modelAlias), DMATRIX44::Identity (), renderAlias, &mapFile);
   Check (bBuilt  &&  renderAlias.aMesh.size () == 1, "The packaged child builds from the aliased file");

   SNEEZE::DEP::GLTF_MODEL modelNone;
   bOk = SNEEZE::DEP::GLTF::Load (aAliasParent.data (), aAliasParent.size (), modelNone, sError, &mapFile);
   SNEEZE::GLTF_RENDER_MODEL renderNone;
   bBuilt = bOk  &&  SNEEZE::Gltf_Render_Model_Build (std::move (modelNone), DMATRIX44::Identity (), renderNone, nullptr);
   Check (!bBuilt, "Without the fetched file the packaged child does not build");

   std::vector<uint8_t> aLoose = Glb_Pack (szChild, aBin);
   {
      const size_t nBinHeader = 20u + (static_cast<size_t> (aLoose[12]) | (static_cast<size_t> (aLoose[13]) << 8) | (static_cast<size_t> (aLoose[14]) << 16) | (static_cast<size_t> (aLoose[15]) << 24));

      aLoose[nBinHeader] = static_cast<uint8_t> (aLoose[nBinHeader] + 1);
      aLoose.push_back (0);
      aLoose[8] = static_cast<uint8_t> (aLoose[8] + 1);
   }

   SNEEZE::DEP::GLTF_MODEL modelLoose;
   bOk = SNEEZE::DEP::GLTF::Load (aLoose.data (), aLoose.size (), modelLoose, sError);
   Check (bOk  &&  !modelLoose.aMesh.empty (), "A version 2 GLB with an unpadded BIN chunk still loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
}

#ifdef _WIN32
#pragma comment(lib, "winhttp.lib")

static bool Http_Get (const wchar_t* szHost, const wchar_t* szPath, std::vector<uint8_t>& aOut)
{
   bool       bOk      = false;
   HINTERNET  hSession = WinHttpOpen (L"SneezeTest/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);

   aOut.clear ();

   if (hSession != nullptr)
   {
      HINTERNET hConnect = WinHttpConnect (hSession, szHost, INTERNET_DEFAULT_HTTPS_PORT, 0);

      if (hConnect != nullptr)
      {
         HINTERNET hRequest = WinHttpOpenRequest (hConnect, L"GET", szPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);

         if (hRequest != nullptr
          &&  WinHttpSendRequest (hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
          &&  WinHttpReceiveResponse (hRequest, nullptr))
         {
            DWORD nStatus = 0;
            DWORD nSize   = sizeof (nStatus);

            WinHttpQueryHeaders (hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &nStatus, &nSize, WINHTTP_NO_HEADER_INDEX);

            if (nStatus == 200)
            {
               bOk = true;

               for (;;)
               {
                  DWORD nAvail = 0;

                  if (!WinHttpQueryDataAvailable (hRequest, &nAvail))
                  {
                     bOk = false;
                     break;
                  }

                  if (nAvail == 0)
                     break;

                  const size_t nAt = aOut.size ();
                  DWORD        nRead = 0;

                  aOut.resize (nAt + nAvail);

                  if (!WinHttpReadData (hRequest, aOut.data () + nAt, nAvail, &nRead))
                  {
                     bOk = false;
                     break;
                  }

                  aOut.resize (nAt + nRead);
               }
            }
         }

         if (hRequest != nullptr)
            WinHttpCloseHandle (hRequest);

         WinHttpCloseHandle (hConnect);
      }

      WinHttpCloseHandle (hSession);
   }

   return bOk  &&  !aOut.empty ();
}

static bool Http_Get_Retry (const wchar_t* szHost, const wchar_t* szPath, std::vector<uint8_t>& aOut)
{
   bool bOk = false;

   for (int nTry = 0; !bOk  &&  nTry < 5; nTry++)
   {
      if (nTry > 0)
         Sleep (2000);

      bOk = Http_Get (szHost, szPath, aOut);
   }

   return bOk;
}

static void TestGltf21RemoteExternal ()
{
   std::printf ("\n[Test 39] URI external asset over the network\n");

   const wchar_t* szHost = L"raw.githubusercontent.com";
   const wchar_t* szParent = L"/yinchy/fabrics/main/deploys/external-asset/parent-v2.gltf";
   const wchar_t* szFabric = L"/yinchy/fabrics/main/deploys/external-asset/external-asset.json";
   const char*    szParentUrl = "https://raw.githubusercontent.com/yinchy/fabrics/main/deploys/external-asset/parent-v2.gltf";
   const char*    szChildUrl  = "https://raw.githubusercontent.com/yinchy/fabrics/main/deploys/external-asset/child-v2.glb";

   std::vector<uint8_t> aFabric;
   std::vector<uint8_t> aParent;
   std::vector<uint8_t> aChild;
   bool                 bFabric = Http_Get_Retry (szHost, szFabric, aFabric);
   bool                 bParent = Http_Get_Retry (szHost, szParent, aParent);

   Check (bFabric, "The fabric JSON was fetched");
   Check (bParent, "The parent glTF was fetched");

   if (bFabric)
   {
      const std::string sFabric (reinterpret_cast<const char*> (aFabric.data ()), aFabric.size ());
      Check (sFabric.find ("parent-v2.gltf") != std::string::npos, "The fabric names parent-v2.gltf");
   }

   SNEEZE::DEP::GLTF_MODEL model;
   std::string             sError;
   bool                    bOk = bParent  &&  SNEEZE::DEP::GLTF::Load (aParent.data (), aParent.size (), model, sError);

   Check (bOk, "The fetched parent loads");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (bOk  &&  model.aFile.size () == 1  &&  model.aFile[0].sUri == "child-v2.glb", "The parent names child-v2.glb by URI");
   Check (bOk  &&  model.aNode.size () == 2  &&  model.aNode[0].nExternalAsset == 0  &&  model.aNode[1].nExternalAsset == 0, "Both nodes instance that asset");

   const std::string sResolved = SNEEZE::UrlResolve::Resolve (szParentUrl, "child-v2.glb");
   Check (sResolved == szChildUrl, "The child URI resolves against the parent URL");

   bool bChild = Http_Get_Retry (szHost, L"/yinchy/fabrics/main/deploys/external-asset/child-v2.glb", aChild);
   Check (bChild, "The child GLB was fetched");

   SNEEZE::DEP::GLTF_MODEL child;
   bOk = bChild  &&  SNEEZE::DEP::GLTF::Load (aChild.data (), aChild.size (), child, sError);
   Check (bOk  &&  !child.aMesh.empty ()  &&  !child.aMesh[0].aPrimitive.empty ()  &&  child.aMesh[0].aPrimitive[0].aPosition.size () == 72, "The fetched child is the cube");
   if (!bOk)
      std::printf ("    error: %s\n", sError.c_str ());

   SNEEZE::GLTF_RENDER_MODEL render;
   DMATRIX44                 matIdentity = DMATRIX44::Identity ();
   bool                      bBuilt = bParent  &&  SNEEZE::Gltf_Render_Model_Build (std::move (model), matIdentity, render);

   Check (bBuilt  &&  render.aExternal.size () == 2  &&  render.aExternal[0].sUrl == "child-v2.glb"  &&  render.aPackaged.empty (), "The build records two URI instances and fetches neither itself");
}
#endif

int RunGltfTests (int /*nArgc*/, char** /*aArgv*/)
{
   std::printf ("=== glTF Loader Test Suite ===\n");

   TestEmptyInput ();
   TestGarbageInput ();
   TestLoadGlb ();
   TestBuildRenderModel ();
   TestDracoGlb ();
   TestMergeSameMaterial ();
   TestMergeSkinnedMeshes ();
   TestSkinBindPose ();
   TestVrm10Required ();
   TestVrmNodeConstraint ();
   TestMaterialAlphaMode ();
   TestOpaqueTextureAlphaPromotes ();
   TestEmissiveTexture ();
   TestTextureWrap ();
   TestPbrMaps ();
   TestTexCoord1 ();
   TestTextureTransform ();
   TestDoubleSided ();
   TestBlendTextureAlphaPromotes ();
   TestBlendFullyTransparentSkipped ();
   TestAnimationClip ();
   TestAnimationPose ();
   TestHumanoidMap ();
   TestVrmaRetarget ();
   TestTransmissionSkip ();
   TestRigidAnimationPose ();
   TestLinePrimitives ();
   TestGltfCore ();
   TestSceneCameraMorph ();
   TestGltf21Attributes ();
   TestGltf21NodeVisibility ();
   TestGltf21Accessors ();
   TestGltf21Ignored ();
   TestGltf21Container ();
   TestGltf21External ();
   TestGltf21Volumes ();
   TestGltf21Review ();
#ifdef _WIN32
   if (std::getenv ("SNEEZE_GLTF_REMOTE") != nullptr)
      TestGltf21RemoteExternal ();
#endif

   std::printf ("\n=== Results: %d passed, %d failed ===\n", nPassed, nFailed);

   return (nFailed > 0) ? 1 : 0;
}
