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

#include "resource/Tileset.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace ECLIPS3;

static int g_nTests  = 0;
static int g_nPassed = 0;

static void Check (bool bOk, const char* szName)
{
   g_nTests++;
   if (bOk)
   {
      g_nPassed++;
      std::printf ("  PASS: %s\n", szName);
   }
   else
      std::printf ("  FAIL: %s\n", szName);
}

static bool Near (double dA, double dB, double dTol)
{
   return std::fabs (dA - dB) <= dTol;
}

static SNEEZE::eTILESET_PARSE Load (const char* szJson, const char* szBase, SNEEZE::TILESET& Tileset, std::string& sError)
{
   return SNEEZE::Tileset_Load (reinterpret_cast<const uint8_t*> (szJson), std::strlen (szJson), szBase, Tileset, sError);
}

struct READY
{
   std::vector<std::string> aModel;
   std::vector<std::string> aHeld;
   const SNEEZE::TILESET*   pNested = nullptr;
   std::string              sNested;
   const SNEEZE::TILESET_FRUSTUM* pFrustum = nullptr;
   std::vector<std::string> aAsked;
   std::vector<double>      aPriority;
};

static SNEEZE::eTILESET_CONTENT Query_Ready (const std::string& sUrl, double dPriority, const SNEEZE::TILESET** ppTileset, void* pUser)
{
   READY*                   pReady = static_cast<READY*> (pUser);
   SNEEZE::eTILESET_CONTENT eKind  = SNEEZE::kTILESET_CONTENT_PENDING;

   pReady->aAsked.push_back (sUrl);
   pReady->aPriority.push_back (dPriority);
   *ppTileset = nullptr;
   if (pReady->pNested != nullptr  &&  sUrl == pReady->sNested)
   {
      *ppTileset = pReady->pNested;
      eKind = SNEEZE::kTILESET_CONTENT_TILESET;
   }
   else
   {
      for (const std::string& sModel : pReady->aModel)
      {
         if (sModel == sUrl)
            eKind = SNEEZE::kTILESET_CONTENT_MODEL;
      }
   }

   return eKind;
}

static bool Query_Held (const std::string& sUrl, void* pUser)
{
   bool bHeld = false;

   for (const std::string& sHeld : static_cast<READY*> (pUser)->aHeld)
   {
      if (sHeld == sUrl)
         bHeld = true;
   }

   return bHeld;
}

static bool Has_Draw (const std::vector<SNEEZE::TILESET_DRAW>& aDraw, const std::string& sUrl)
{
   bool bHas = false;

   for (const SNEEZE::TILESET_DRAW& Draw : aDraw)
   {
      if (Draw.sUrl == sUrl)
         bHas = true;
   }

   return bHas;
}

static bool Has_Text (const std::vector<std::string>& aText, const std::string& sUrl)
{
   bool bHas = false;

   for (const std::string& sText : aText)
   {
      if (sText == sUrl)
         bHas = true;
   }

   return bHas;
}

static void Select (const SNEEZE::TILESET& Tileset, const DPOINT3& dp3Eye, READY& Ready, std::vector<SNEEZE::TILESET_DRAW>& aDraw, double dOccluder = 0.0, double dAltitude = -1.0)
{
   DMATRIX44 mNode = DMATRIX44::Identity ();

   aDraw.clear ();
   Ready.aAsked.clear ();
   Ready.aPriority.clear ();
   SNEEZE::Tileset_Select (Tileset, mNode, &dp3Eye, TILESET_SSE_MAX, TILESET_SSE_MAX, dOccluder, dAltitude, Ready.pFrustum, Query_Ready, Query_Held, nullptr, &Ready, aDraw, nullptr, true);
}

static void Test_Parse ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   const char*     szBase = "https://cdn.example/tiles/set/tileset.json";
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\",\"gltfUpAxis\":\"Z\"},"
      "\"geometricError\":500,"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,1]},"
      "\"geometricError\":10,"
      "\"refine\":\"ADD\","
      "\"content\":{\"uri\":\"../a.glb\"},"
      "\"contents\":[{\"uri\":\"b.glb\"},{\"url\":\"https://other.example/c.glb\"}],"
      "\"implicitTiling\":{\"subdivisionScheme\":\"QUADTREE\",\"subtreeLevels\":1,\"availableLevels\":2},"
      "\"children\":[{"
      "\"boundingVolume\":{\"box\":[1,2,3, 4,0,0, 0,5,0, 0,0,6]},"
      "\"geometricError\":0,"
      "\"content\":{\"uri\":\"d.glb\"}"
      "}]"
      "}"
      "}";

   std::printf ("\n--- Parse ---\n");
   Check (Load (szJson, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "tileset JSON parses");
   Check (Tileset.nRoot == 0, "root is the first tile");
   Check (Tileset.bContentZUp, "gltfUpAxis Z");
   Check (Tileset.bImplicit, "implicit tiling is recorded");
   Check (Tileset.aTile.size () == 2, "root and one child");

   if (Tileset.nRoot >= 0  &&  Tileset.aTile.size () == 2)
   {
      const SNEEZE::TILE& Root  = Tileset.aTile[static_cast<size_t> (Tileset.nRoot)];
      const SNEEZE::TILE& Child = Tileset.aTile[static_cast<size_t> (Root.aChild[0])];

      Check (Root.bAdditive, "root refine ADD");
      Check (Child.bAdditive, "child inherits ADD");
      Check (Root.aContent.size () == 2, "contents array wins over content");
      Check (!Root.aContent.empty ()  &&  Root.aContent[0] == "https://cdn.example/tiles/set/b.glb", "relative content URI");
      Check (Root.aContent.size () > 1  &&  Root.aContent[1] == "https://other.example/c.glb", "absolute content URI");
      Check (Child.bBox, "child box volume");
      Check (Near (Child.dp3Center.dX, 1.0, 1.0e-9)  &&  Near (Child.dm33Axis.adElement[0], 4.0, 1.0e-9)  &&  Near (Child.dm33Axis.adElement[4], 5.0, 1.0e-9)  &&  Near (Child.dm33Axis.adElement[8], 6.0, 1.0e-9), "box centre and half-axes");
      Check (Child.aContent.size () == 1  &&  Child.aContent[0] == "https://cdn.example/tiles/set/d.glb", "child content URI");
   }

   Check (Load ("{\"asset\":{\"version\":\"2.0\"},\"scenes\":[]}", szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_NOT, "glTF JSON is not a tileset");
   Check (Tileset.nRoot < 0, "a non-tileset leaves the tree empty");
}

static void Test_Volume ()
{
   SNEEZE::TILE Tile;
   DMATRIX44    mWorld = DMATRIX44::Identity ();
   DPOINT3      dp3Center = { 0.0, 0.0, 0.0 };
   double       dRadius   = 0.0;

   std::printf ("\n--- Volume ---\n");
   Tile.bBox = true;
   Tile.dm33Axis.adElement[0] = 2.0;
   Tile.dm33Axis.adElement[4] = 3.0;
   Tile.dm33Axis.adElement[8] = 4.0;
   SNEEZE::Tileset_Volume (Tile, mWorld, dp3Center, dRadius);
   Check (Near (dp3Center.dX, 0.0, 1.0e-9)  &&  Near (dRadius, std::sqrt (4.0 + 9.0 + 16.0), 1.0e-6), "box bounding sphere");

   mWorld = DMATRIX44::Translation ({ 10.0, 0.0, 0.0 });
   SNEEZE::Tileset_Volume (Tile, mWorld, dp3Center, dRadius);
   Check (Near (dp3Center.dX, 10.0, 1.0e-6)  &&  Near (dRadius, std::sqrt (29.0), 1.0e-6), "box follows the tile transform");

   SNEEZE::TILESET Tileset;
   std::string     sError;
   const char*     szJson =
      "{\"asset\":{\"version\":\"1.0\"},\"root\":{\"boundingVolume\":{\"region\":[0,0,0,0,0,0]},\"geometricError\":0}}";

   Check (Load (szJson, "https://cdn.example/t.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "region tileset parses");
   if (Tileset.nRoot >= 0)
   {
      DMATRIX44 mNode = DMATRIX44::Identity ();
      SNEEZE::Tileset_Volume (Tileset.aTile[0], mNode, dp3Center, dRadius);
      Check (Tileset.aTile[0].bAbsolute, "region is absolute ECEF");
      Check (Near (dp3Center.dX, 6378137.0, 1.0)  &&  Near (dp3Center.dY, 0.0, 1.0)  &&  Near (dp3Center.dZ, 0.0, 1.0), "region at lon 0 lat 0 sits on the equator");
   }
}

static void Test_Select ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   READY           Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*     szBase = "https://cdn.example/tiles/tileset.json";
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":10,"
      "\"refine\":\"REPLACE\","
      "\"transform\":[2,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1],"
      "\"content\":{\"uri\":\"root.glb\"},"
      "\"children\":[{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":0,"
      "\"content\":{\"uri\":\"child.glb\"}"
      "}]"
      "}"
      "}";
   DPOINT3 dp3Near = { 0.0, 0.0, 15.0, };
   DPOINT3 dp3Far  = { 0.0, 0.0, 30.0, };
   const std::string sRoot  = "https://cdn.example/tiles/root.glb";
   const std::string sChild = "https://cdn.example/tiles/child.glb";

   std::printf ("\n--- Select ---\n");
   Check (Load (szJson, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "replace tileset parses");
   Ready.aModel.push_back (sRoot);
   Ready.aModel.push_back (sChild);

   // Scale 2 makes the error 20. With pixels-per-radian equal to the SSE
   // maximum, the tile refines while the eye is closer than 20 m.
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (Has_Draw (aDraw, sChild)  &&  !Has_Draw (aDraw, sRoot), "near eye draws the child");
   Check (Has_Text (Ready.aAsked, sRoot), "a replaced parent stays loaded underneath its children");

   Select (Tileset, dp3Far, Ready, aDraw);
   Check (Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sChild), "far eye keeps the parent");
   Check (!Has_Text (Ready.aAsked, sChild), "child is not asked for while the parent is the selection");

   // Between the exit and the enter, a child that is already loaded stays.
   // Past the exit the parent is the selection. If it is not loaded yet the
   // child is still not drawn: backing away must drop the fine set at once.
   DPOINT3 dp3Mid = { 0.0, 0.0, 30.0, };
   DPOINT3 dp3Out = { 0.0, 0.0, 50.0, };
   Ready.aHeld.push_back (sChild);
   Select (Tileset, dp3Mid, Ready, aDraw);
   Check (Has_Draw (aDraw, sChild)  &&  !Has_Draw (aDraw, sRoot), "loaded child stays across the threshold");

   Select (Tileset, dp3Out, Ready, aDraw);
   Check (Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sChild), "past the exit the parent returns");

   Ready.aModel.clear ();
   Ready.aModel.push_back (sChild);
   Select (Tileset, dp3Out, Ready, aDraw);
   Check (aDraw.empty (), "past the exit a missing parent does not keep the fine tiles");
   Check (Has_Text (Ready.aAsked, sRoot), "the coarser tile is still requested");
   Check (!Has_Text (Ready.aAsked, sChild), "the fine tile is not fetched once the error is under the exit");
   Ready.aHeld.clear ();
   Ready.aModel.push_back (sRoot);

   Ready.aModel.clear ();
   Ready.aModel.push_back (sRoot);
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sChild), "pending child keeps the parent");
}

static void Test_Replace_Partial ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   READY           Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":10,"
      "\"refine\":\"REPLACE\","
      "\"content\":{\"uri\":\"root.glb\"},"
      "\"children\":["
      "{\"boundingVolume\":{\"sphere\":[0,0,0,0]},\"geometricError\":0,\"content\":{\"uri\":\"a.glb\"}},"
      "{\"boundingVolume\":{\"sphere\":[0,0,0,0]},\"geometricError\":0,\"content\":{\"uri\":\"b.glb\"}}"
      "]"
      "},"
      "\"geometricError\":100"
      "}";
   DPOINT3 dp3Near = { 0.0, 0.0, 5.0, };
   const std::string sRoot = "https://cdn.example/tiles/root.glb";
   const std::string sA    = "https://cdn.example/tiles/a.glb";
   const std::string sB    = "https://cdn.example/tiles/b.glb";

   std::printf ("\n--- Replace with part of the children ready ---\n");
   Check (Load (szJson, "https://cdn.example/tiles/tileset.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "two-child tileset parses");

   Ready.aModel.push_back (sRoot);
   Ready.aModel.push_back (sA);
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sA)  &&  !Has_Draw (aDraw, sB), "a parent with one child still loading is drawn alone");
   Check (Has_Text (Ready.aAsked, sA)  &&  Has_Text (Ready.aAsked, sB), "the children are still fetched while the parent is shown");

   Ready.aModel.push_back (sB);
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (!Has_Draw (aDraw, sRoot)  &&  Has_Draw (aDraw, sA)  &&  Has_Draw (aDraw, sB), "once every child is ready they replace the parent");

   Ready.aModel.clear ();
   Ready.aModel.push_back (sA);
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (aDraw.empty (), "with the parent not loaded either, no part of the tile is drawn");
}

static void Test_Cull_And_Priority ()
{
   SNEEZE::TILESET         Tileset;
   SNEEZE::TILESET_FRUSTUM Frustum;
   std::string             sError;
   READY                   Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*             szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,20]},"
      "\"geometricError\":100,"
      "\"refine\":\"REPLACE\","
      "\"content\":{\"uri\":\"root.glb\"},"
      "\"children\":["
      "{\"boundingVolume\":{\"sphere\":[-10,0,0,1]},\"geometricError\":0,\"content\":{\"uri\":\"left.glb\"}},"
      "{\"boundingVolume\":{\"sphere\":[10,0,0,1]},\"geometricError\":0,\"content\":{\"uri\":\"right.glb\"}}"
      "]"
      "}"
      "}";
   DPOINT3 dp3Eye = { 12.0, 0.0, 0.0, };
   const std::string sRoot  = "https://cdn.example/tiles/root.glb";
   const std::string sLeft  = "https://cdn.example/tiles/left.glb";
   const std::string sRight = "https://cdn.example/tiles/right.glb";

   std::printf ("\n--- Cull and priority ---\n");
   Check (Load (szJson, "https://cdn.example/tiles/tileset.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "two-sided tileset parses");

   Select (Tileset, dp3Eye, Ready, aDraw);
   double dLeft  = -1.0;
   double dRight = -1.0;
   for (size_t i = 0; i < Ready.aAsked.size (); i++)
   {
      if (Ready.aAsked[i] == sLeft)
         dLeft = Ready.aPriority[i];
      else if (Ready.aAsked[i] == sRight)
         dRight = Ready.aPriority[i];
   }
   Check (Near (dRight, 1.0, 1.0e-9)  &&  Near (dLeft, 21.0, 1.0e-9), "priority is the distance to each tile's volume");

   // Only x >= 0 is in view.
   Frustum.nPlane = 1;
   Frustum.adPlane[0][0] = 1.0;
   Frustum.adPlane[0][1] = 0.0;
   Frustum.adPlane[0][2] = 0.0;
   Frustum.adPlane[0][3] = 0.0;
   Ready.pFrustum = &Frustum;
   Ready.aModel.push_back (sRoot);
   Ready.aModel.push_back (sRight);
   Select (Tileset, dp3Eye, Ready, aDraw);
   Check (Has_Draw (aDraw, sRight)  &&  !Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sLeft), "a child out of view does not hold back the refinement");
   double dSibling = -1.0;
   for (size_t i = 0; i < Ready.aAsked.size (); i++)
   {
      if (Ready.aAsked[i] == sLeft)
         dSibling = Ready.aPriority[i];
   }
   Check (dSibling >= TILESET_SIBLING_PRIORITY, "a sibling out of view is still fetched, after everything in view");

   Frustum.adPlane[0][0] = -1.0;
   Frustum.adPlane[0][3] = -30.0;
   Select (Tileset, dp3Eye, Ready, aDraw);
   Check (aDraw.empty ()  &&  Ready.aAsked.empty (), "a tileset out of view asks for nothing");
}

static void Test_Horizon ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   READY           Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,7000000]},"
      "\"geometricError\":10000000,"
      "\"refine\":\"REPLACE\","
      "\"content\":{\"uri\":\"globe.glb\"},"
      "\"children\":["
      "{\"boundingVolume\":{\"sphere\":[0,0,6371000,1000]},\"geometricError\":0,\"content\":{\"uri\":\"near.glb\"}},"
      "{\"boundingVolume\":{\"sphere\":[0,0,-6371000,1000]},\"geometricError\":0,\"content\":{\"uri\":\"far.glb\"}}"
      "]"
      "}"
      "}";
   DPOINT3 dp3Eye = { 0.0, 0.0, 7000000.0, };
   const std::string sNear = "https://cdn.example/tiles/near.glb";
   const std::string sFar  = "https://cdn.example/tiles/far.glb";
   const std::string sGlobe = "https://cdn.example/tiles/globe.glb";

   std::printf ("\n--- Horizon ---\n");
   Check (Load (szJson, "https://cdn.example/tiles/tileset.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "globe tileset parses");

   Ready.aModel.push_back (sNear);
   Ready.aModel.push_back (sGlobe);
   Select (Tileset, dp3Eye, Ready, aDraw, 6371000.0);
   Check (Has_Draw (aDraw, sNear)  &&  !Has_Draw (aDraw, sFar)  &&  !Has_Draw (aDraw, sGlobe), "a far-side tile is not drawn and does not keep the coarse shell up");
   Check (!Has_Text (Ready.aAsked, sFar), "a far-side tile is not fetched");

   Select (Tileset, dp3Eye, Ready, aDraw, 0.0);
   Check (Has_Text (Ready.aAsked, sFar), "with no occluder nothing is culled by the horizon");

   // A body of another size: the occluder is the caller's, not Earth's.
   {
      SNEEZE::TILESET Moon;
      const char*     szMoon =
         "{"
         "\"asset\":{\"version\":\"1.1\"},"
         "\"root\":{"
         "\"boundingVolume\":{\"sphere\":[0,0,0,1900000]},"
         "\"geometricError\":10000000,"
         "\"refine\":\"REPLACE\","
         "\"content\":{\"uri\":\"globe.glb\"},"
         "\"children\":["
         "{\"boundingVolume\":{\"sphere\":[0,0,1737000,1000]},\"geometricError\":0,\"content\":{\"uri\":\"near.glb\"}},"
         "{\"boundingVolume\":{\"sphere\":[0,0,-1737000,1000]},\"geometricError\":0,\"content\":{\"uri\":\"far.glb\"}}"
         "]"
         "}"
         "}";
      DPOINT3 dp3EyeMoon = { 0.0, 0.0, 1900000.0, };

      Check (Load (szMoon, "https://cdn.example/tiles/tileset.json", Moon, sError) == SNEEZE::kTILESET_PARSE_OK, "moon tileset parses");
      Select (Moon, dp3EyeMoon, Ready, aDraw, 1737000.0);
      Check (Has_Draw (aDraw, sNear)  &&  !Has_Draw (aDraw, sFar), "a smaller body culls against its own radius");
   }

   // Looking up at a tile that stands higher than the eye (a mountain from the
   // valley floor) is never past the horizon.
   {
      SNEEZE::TILESET Hill;
      const char*     szHill =
         "{"
         "\"asset\":{\"version\":\"1.1\"},"
         "\"root\":{"
         "\"boundingVolume\":{\"sphere\":[0,0,0,7000000]},"
         "\"geometricError\":10000000,"
         "\"refine\":\"REPLACE\","
         "\"content\":{\"uri\":\"globe.glb\"},"
         "\"children\":["
         "{\"boundingVolume\":{\"sphere\":[0,0,6376000,200]},\"geometricError\":0,\"content\":{\"uri\":\"near.glb\"}},"
         "{\"boundingVolume\":{\"sphere\":[0,0,-6371000,1000]},\"geometricError\":0,\"content\":{\"uri\":\"far.glb\"}}"
         "]"
         "}"
         "}";
      DPOINT3 dp3EyeValley = { 0.0, 0.0, 6371100.0, };

      Check (Load (szHill, "https://cdn.example/tiles/tileset.json", Hill, sError) == SNEEZE::kTILESET_PARSE_OK, "hill tileset parses");
      Select (Hill, dp3EyeValley, Ready, aDraw, 6300000.0);
      Check (Has_Draw (aDraw, sNear)  &&  !Has_Draw (aDraw, sFar), "a tile above the eye is not culled by the horizon");
   }
}

static void Test_Add_And_Nested ()
{
   SNEEZE::TILESET Tileset;
   SNEEZE::TILESET Nested;
   std::string     sError;
   READY           Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*     szAdd =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":1000,"
      "\"refine\":\"ADD\","
      "\"content\":{\"uri\":\"root.glb\"},"
      "\"children\":[{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":1000,"
      "\"content\":{\"uri\":\"a.glb\"},"
      "\"children\":[{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,0]},"
      "\"geometricError\":0,"
      "\"content\":{\"uri\":\"b.glb\"}"
      "}]"
      "}]"
      "}"
      "}";
   const char* szOuter =
      "{\"asset\":{\"version\":\"1.1\"},\"root\":{\"boundingVolume\":{\"sphere\":[0,0,0,1]},\"geometricError\":0,\"content\":{\"uri\":\"child/tileset.json\"}}}";
   const char* szInner =
      "{\"asset\":{\"version\":\"1.1\"},\"root\":{\"boundingVolume\":{\"sphere\":[0,0,0,1]},\"geometricError\":0,\"content\":{\"uri\":\"leaf.glb\"}}}";
   DPOINT3 dp3Eye = { 0.0, 0.0, 1.0, };

   std::printf ("\n--- Add and nested ---\n");
   Check (Load (szAdd, "https://cdn.example/t.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "additive tileset parses");
   Ready.aModel.push_back ("https://cdn.example/root.glb");
   Ready.aModel.push_back ("https://cdn.example/a.glb");
   Ready.aModel.push_back ("https://cdn.example/b.glb");
   Select (Tileset, dp3Eye, Ready, aDraw);
   Check (Has_Draw (aDraw, "https://cdn.example/root.glb")  &&  Has_Draw (aDraw, "https://cdn.example/a.glb")  &&  Has_Draw (aDraw, "https://cdn.example/b.glb"), "ADD draws every level, and refine is inherited");

   Check (Load (szInner, "https://cdn.example/tiles/child/tileset.json", Nested, sError) == SNEEZE::kTILESET_PARSE_OK, "nested tileset parses");
   Check (Load (szOuter, "https://cdn.example/tiles/tileset.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "outer tileset parses");
   Ready.aModel.clear ();
   Ready.aModel.push_back ("https://cdn.example/tiles/child/leaf.glb");
   Ready.pNested = &Nested;
   Ready.sNested = "https://cdn.example/tiles/child/tileset.json";
   Select (Tileset, dp3Eye, Ready, aDraw);
   Check (Has_Draw (aDraw, "https://cdn.example/tiles/child/leaf.glb"), "external tileset is walked to its GLB");
}

static void Test_B3dm ()
{
   std::vector<uint8_t> aData;
   const char*          szJson = "{\"RTC_CENTER\":[1,2,3]}";
   const char*          szGlb  = "glTFtest";
   const uint8_t*       pGlb   = nullptr;
   size_t               nGlb   = 0;
   DMATRIX44            mPlacement;
   auto                 fnU32 = [] (std::vector<uint8_t>& aByte, uint32_t nValue)
   {
      aByte.push_back (static_cast<uint8_t> (nValue));
      aByte.push_back (static_cast<uint8_t> (nValue >> 8));
      aByte.push_back (static_cast<uint8_t> (nValue >> 16));
      aByte.push_back (static_cast<uint8_t> (nValue >> 24));
   };

   std::printf ("\n--- b3dm ---\n");
   aData.push_back ('b');
   aData.push_back ('3');
   aData.push_back ('d');
   aData.push_back ('m');
   fnU32 (aData, 1);
   fnU32 (aData, 0);
   fnU32 (aData, static_cast<uint32_t> (std::strlen (szJson)));
   fnU32 (aData, 0);
   fnU32 (aData, 0);
   fnU32 (aData, 0);
   aData.insert (aData.end (), szJson, szJson + std::strlen (szJson));
   aData.insert (aData.end (), szGlb, szGlb + std::strlen (szGlb));
   aData[8]  = static_cast<uint8_t> (aData.size ());
   aData[9]  = static_cast<uint8_t> (aData.size () >> 8);
   aData[10] = static_cast<uint8_t> (aData.size () >> 16);
   aData[11] = static_cast<uint8_t> (aData.size () >> 24);

   Check (SNEEZE::Tileset_B3dm (aData.data (), aData.size (), pGlb, nGlb, mPlacement), "b3dm header unwraps");
   Check (nGlb == std::strlen (szGlb)  &&  pGlb != nullptr  &&  std::memcmp (pGlb, szGlb, nGlb) == 0, "b3dm payload is the GLB");

   // RTC_CENTER is already Z-up tile space: it is the placement unchanged,
   // never rotated as if it were glTF Y-up.
   bool bRotation = true;
   const DMATRIX44 mIdent = DMATRIX44::Identity ();
   for (int i = 0; i < 12; i++)
      bRotation = bRotation  &&  Near (mPlacement.adElement[i], mIdent.adElement[i], 1.0e-12);
   Check (Near (mPlacement.adElement[12], 1.0, 1.0e-6)  &&  Near (mPlacement.adElement[13], 2.0, 1.0e-6)  &&  Near (mPlacement.adElement[14], 3.0, 1.0e-6), "RTC_CENTER JSON array is a Z-up translation");
   Check (bRotation  &&  Near (mPlacement.adElement[15], 1.0, 1.0e-12), "RTC_CENTER placement has no rotation");

   aData.clear ();
   szJson = "{\"RTC_CENTER\":{\"byteOffset\":0}}";
   float afRtc[3] = { 4.0f, 5.0f, 6.0f, };
   aData.push_back ('b');
   aData.push_back ('3');
   aData.push_back ('d');
   aData.push_back ('m');
   fnU32 (aData, 1);
   fnU32 (aData, 0);
   fnU32 (aData, static_cast<uint32_t> (std::strlen (szJson)));
   fnU32 (aData, 12);
   fnU32 (aData, 0);
   fnU32 (aData, 0);
   aData.insert (aData.end (), szJson, szJson + std::strlen (szJson));
   aData.insert (aData.end (), reinterpret_cast<uint8_t*> (afRtc), reinterpret_cast<uint8_t*> (afRtc) + sizeof (afRtc));
   Check (SNEEZE::Tileset_B3dm (aData.data (), aData.size (), pGlb, nGlb, mPlacement), "b3dm binary feature table unwraps");
   Check (Near (mPlacement.adElement[12], 4.0, 1.0e-5)  &&  Near (mPlacement.adElement[13], 5.0, 1.0e-5)  &&  Near (mPlacement.adElement[14], 6.0, 1.0e-5), "RTC_CENTER byteOffset is a Z-up translation");

   const uint8_t aGlb[4] = { 'g', 'l', 'T', 'F' };
   Check (!SNEEZE::Tileset_B3dm (aGlb, 4, pGlb, nGlb, mPlacement), "a GLB is not a b3dm");
}

static std::vector<uint8_t> Glb_Json (const std::string& sJson)
{
   std::string sPad = sJson;

   while ((sPad.size () % 4) != 0)
      sPad.push_back (' ');

   const uint32_t nJson = static_cast<uint32_t> (sPad.size ());
   const uint32_t nTotal = 12u + 8u + nJson;
   std::vector<uint8_t> aOut;

   auto Push = [&aOut] (uint32_t nValue)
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
   Push (2);
   Push (nTotal);
   Push (nJson);
   Push (0x4E4F534A);
   aOut.insert (aOut.end (), sPad.begin (), sPad.end ());

   return aOut;
}

static void Test_20 ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   const char*     szBase = "https://cdn.example/city/root.tileset.gltf";
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"2.1\"},"
      "\"extensionsUsed\":[\"3DTILES_tileset\"],"
      "\"extensionsRequired\":[\"3DTILES_tileset\"],"
      "\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":240}},"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"shapes\":["
      "{\"type\":\"sphere\",\"sphere\":{\"radius\":1}},"
      "{\"type\":\"box\",\"box\":{\"size\":[2,2,2]}}"
      "],"
      "\"files\":[{\"uri\":\"a.glb\",\"mimeType\":\"model/gltf-binary\"}],"
      "\"externalAssets\":[{\"file\":0}],"
      "\"nodes\":["
      "{"
      "\"translation\":[0,2,0],"
      "\"boundingVolume\":{\"shape\":1},"
      "\"externalAsset\":0,"
      "\"children\":[1],"
      "\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":70,\"refine\":\"ADD\"}}"
      "},"
      "{"
      "\"translation\":[0,3,0],"
      "\"boundingVolume\":{\"shape\":0},"
      "\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":0}}"
      "}"
      "]"
      "}";

   std::printf ("\n--- 3D Tiles 2.0 ---\n");
   Check (Load (szJson, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "2.0 tileset glTF parses");
   if (!sError.empty ()  &&  Tileset.nRoot < 0)
      std::printf ("    error: %s\n", sError.c_str ());
   Check (Tileset.bError_Metres  &&  Near (Tileset.dGeometricError, 240.0, 1.0e-9), "tileset geometric error is metres");
   Check (Tileset.aTile.size () == 2  &&  Tileset.nRoot == 0, "two tiles, scene root first");
   Check (Tileset.aTile.size () == 2  &&  Tileset.aTile[0].bAdditive  &&  Tileset.aTile[1].bAdditive, "refine ADD is inherited");
   Check (Tileset.aTile.size () == 2  &&  Tileset.aTile[0].aContent.size () == 1  &&  Tileset.aTile[0].aContent[0] == "https://cdn.example/city/a.glb", "content uri resolves against the tileset");
   Check (Tileset.aTile.size () == 2  &&  Near (Tileset.aTile[0].mTransform.adElement[12], 0.0, 1.0e-9)  &&  Near (Tileset.aTile[0].mTransform.adElement[13], 0.0, 1.0e-9)  &&  Near (Tileset.aTile[0].mTransform.adElement[14], 2.0, 1.0e-9), "root Y-up translation becomes Z-up");
   Check (Tileset.aTile.size () == 2  &&  Near (Tileset.aTile[1].mTransform.adElement[12], 0.0, 1.0e-9)  &&  Near (Tileset.aTile[1].mTransform.adElement[13], 0.0, 1.0e-9)  &&  Near (Tileset.aTile[1].mTransform.adElement[14], 3.0, 1.0e-9), "child Y-up translation becomes Z-up");
   Check (Tileset.aTile.size () == 2  &&  Near (Tileset.aTile[0].dRadius, std::sqrt (3.0), 1.0e-6), "a box volume is its bounding sphere");

   std::vector<uint8_t> aGlb = Glb_Json (szJson);
   Check (SNEEZE::Tileset_Load (aGlb.data (), aGlb.size (), szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK  &&  Tileset.aTile.size () == 2, "2.0 tileset GLB parses");

   {
      std::string sPad = szJson;

      while ((sPad.size () % 8) != 0)
         sPad.push_back (' ');

      std::vector<uint8_t> aV3;
      auto Push32 = [&aV3] (uint32_t nValue)
      {
         for (int nShift = 0; nShift < 32; nShift += 8)
            aV3.push_back (static_cast<uint8_t> (nValue >> nShift));
      };
      const uint32_t nTotal = 16u + 16u + static_cast<uint32_t> (sPad.size ());

      aV3.push_back ('g'); aV3.push_back ('l'); aV3.push_back ('T'); aV3.push_back ('F');
      Push32 (3);
      Push32 (nTotal); Push32 (0);
      Push32 (0x4E4F534A); Push32 (0);
      Push32 (static_cast<uint32_t> (sPad.size ())); Push32 (0);
      aV3.insert (aV3.end (), sPad.begin (), sPad.end ());
      Check (SNEEZE::Tileset_Load (aV3.data (), aV3.size (), szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK  &&  Tileset.aTile.size () == 2, "2.0 tileset GLB version 3 parses");
   }

   {
      std::string sDeep = "{\"asset\":{\"version\":\"2.1\"},\"extensionsUsed\":[\"3DTILES_tileset\"],\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"shapes\":[{\"type\":\"sphere\",\"sphere\":{\"radius\":1}}],\"nodes\":[";

      for (int nI = 0; nI < 100; nI++)
      {
         sDeep += std::string (nI > 0 ? "," : "") + "{\"boundingVolume\":{\"shape\":0},\"children\":[" + std::to_string (nI + 1) + "],\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":0,\"refine\":\"ADD\"}}}";
      }

      sDeep += ",{\"boundingVolume\":{\"shape\":0},\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":0,\"refine\":\"ADD\"}}}]}";
      Check (Load (sDeep.c_str (), szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_ERROR, "a tree deeper than 64 levels fails");
   }

   const char* szPlain = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{}]}";
   Check (Load (szPlain, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_NOT, "a glTF without the extension is not a tileset");

   const char* szRefine =
      "{\"asset\":{\"version\":\"2.1\"},\"extensionsUsed\":[\"3DTILES_tileset\"],\"extensionsRequired\":[\"3DTILES_tileset\"],"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"shapes\":[{\"type\":\"sphere\",\"sphere\":{\"radius\":1}}],"
      "\"nodes\":[{\"boundingVolume\":{\"shape\":0},\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":0}}}]}";
   Check (Load (szRefine, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_ERROR  &&  Tileset.aTile.empty (), "a root without refine fails");

   const char* szExtra =
      "{\"asset\":{\"version\":\"2.1\"},\"extensionsUsed\":[\"3DTILES_tileset\"],\"extensionsRequired\":[\"3DTILES_tileset\",\"EXT_other\"],"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"shapes\":[{\"type\":\"sphere\",\"sphere\":{\"radius\":1}}],"
      "\"nodes\":[{\"boundingVolume\":{\"shape\":0},\"extensions\":{\"3DTILES_tileset\":{\"geometricError\":0,\"refine\":\"REPLACE\"}}}]}";
   Check (Load (szExtra, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_ERROR, "an unknown required extension fails");

   Check (Load (szJson, szBase, Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "2.0 tileset reloads");
   READY Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   DPOINT3 dp3Far  = { 0.0, 0.0, 100.0 };
   DPOINT3 dp3Near = { 0.0, 0.0, 2.0 };
   const std::string sContent = "https://cdn.example/city/a.glb";

   Ready.aModel.push_back (sContent);
   Tileset.dGeometricError = 1.0;
   Select (Tileset, dp3Far, Ready, aDraw);
   Check (aDraw.empty ()  &&  Ready.aAsked.empty (), "a small tileset error hides the tree");

   Tileset.dGeometricError = 100000.0;
   Select (Tileset, dp3Near, Ready, aDraw);
   Check (Has_Draw (aDraw, sContent), "a large tileset error draws the root content");
}

static void Test_Altitude ()
{
   SNEEZE::TILESET Tileset;
   std::string     sError;
   READY           Ready;
   std::vector<SNEEZE::TILESET_DRAW> aDraw;
   const char*     szJson =
      "{"
      "\"asset\":{\"version\":\"1.1\"},"
      "\"root\":{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,100]},"
      "\"geometricError\":100,"
      "\"refine\":\"REPLACE\","
      "\"content\":{\"uri\":\"root.glb\"},"
      "\"children\":[{"
      "\"boundingVolume\":{\"sphere\":[0,0,0,1]},"
      "\"geometricError\":0,"
      "\"content\":{\"uri\":\"child.glb\"}"
      "}]"
      "}"
      "}";
   DPOINT3 dp3Inside = { 0.0, 0.0, 0.0, };
   DPOINT3 dp3Gap    = { 0.0, 0.0, 150.0, };
   const std::string sRoot  = "https://cdn.example/tiles/root.glb";
   const std::string sChild = "https://cdn.example/tiles/child.glb";

   std::printf ("\n--- Altitude ---\n");
   Check (Load (szJson, "https://cdn.example/tiles/tileset.json", Tileset, sError) == SNEEZE::kTILESET_PARSE_OK, "altitude tileset parses");
   Ready.aModel.push_back (sRoot);
   Ready.aModel.push_back (sChild);

   // Inside the volume the gap is 0, so with no altitude the child is drawn.
   // The same eye 1 km up keeps the parent. On the ground (altitude 0) the
   // child is drawn again. Pixels per radian is TILESET_SSE_MAX, so an error
   // of 100 refines while the distance is under 100 m.
   Select (Tileset, dp3Inside, Ready, aDraw);
   Check (Has_Draw (aDraw, sChild)  &&  !Has_Draw (aDraw, sRoot), "inside the volume with no altitude draws the child");

   Select (Tileset, dp3Inside, Ready, aDraw, 0.0, 1000.0);
   Check (Has_Draw (aDraw, sRoot)  &&  !Has_Draw (aDraw, sChild), "altitude holds the parent while the eye is inside the volume");
   Check (!Has_Text (Ready.aAsked, sChild), "the child is not fetched while altitude holds the parent");

   Select (Tileset, dp3Inside, Ready, aDraw, 0.0, 0.0);
   Check (Has_Draw (aDraw, sChild)  &&  !Has_Draw (aDraw, sRoot), "on the ground the child is drawn");

   // Gap to the volume is 50 m and the altitude is 10 m, so the gap decides
   // and the error of 100 refines.
   Select (Tileset, dp3Gap, Ready, aDraw, 0.0, 10.0);
   Check (Has_Draw (aDraw, sChild)  &&  !Has_Draw (aDraw, sRoot), "a smaller altitude does not coarsen a tile the volume distance refines");
}

int RunTilesetTests (int /*nArgc*/, char** /*aArgv*/)
{
   std::printf ("\n========================================\n");
   std::printf ("Tileset Tests\n");
   std::printf ("========================================\n");

   Test_Parse ();
   Test_Volume ();
   Test_Select ();
   Test_Altitude ();
    Test_Replace_Partial ();
    Test_Cull_And_Priority ();
   Test_Horizon ();
   Test_Add_And_Nested ();
   Test_B3dm ();
   Test_20 ();

   std::printf ("\n========================================\n");
   std::printf ("Tileset Tests: %d/%d passed\n", g_nPassed, g_nTests);
   std::printf ("========================================\n");

   return (g_nPassed == g_nTests) ? 0 : 1;
}
