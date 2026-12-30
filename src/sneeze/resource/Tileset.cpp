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
#include "scene/UrlResolve.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <unordered_map>

using namespace SNEEZE;
using namespace ECLIPS3;
using json = nlohmann::json;

static uint32_t Read_U32_Le (const uint8_t* pData)
{
   return (uint32_t) pData[0] | ((uint32_t) pData[1] << 8) | ((uint32_t) pData[2] << 16) | ((uint32_t) pData[3] << 24);
}

static double Mat4_MaxScale (const DMATRIX44& m)
{
   double d0 = std::sqrt (m.adElement[0] * m.adElement[0] + m.adElement[1] * m.adElement[1] + m.adElement[2] * m.adElement[2]);
   double d1 = std::sqrt (m.adElement[4] * m.adElement[4] + m.adElement[5] * m.adElement[5] + m.adElement[6] * m.adElement[6]);
   double d2 = std::sqrt (m.adElement[8] * m.adElement[8] + m.adElement[9] * m.adElement[9] + m.adElement[10] * m.adElement[10]);
   double dMax = d0;

   if (d1 > dMax)
      dMax = d1;
   if (d2 > dMax)
      dMax = d2;

   return dMax;
}

static bool Json_Doubles (const json& jValue, size_t nCount, double* adOut)
{
   bool bOk = jValue.is_array ()  &&  jValue.size () >= nCount;

   for (size_t i = 0; bOk  &&  i < nCount; i++)
   {
      bOk = jValue[i].is_number ();
      if (bOk)
         adOut[i] = jValue[i].get<double> ();
   }

   return bOk;
}

// A region is WGS84 [west, south, east, north, min height, max height],
// radians and metres. It becomes an ECEF sphere. East is wrapped when the
// region crosses the antimeridian.
static bool Region_Sphere (const double adRegion[6], DPOINT3& dp3Center, double& dRadius)
{
   const double dA  = 6378137.0;
   const double dF  = 1.0 / 298.257223563;
   const double dE2 = dF * (2.0 - dF);
   double       dWest = adRegion[0];
   double       dEast = adRegion[2];
   bool         bOk   = std::isfinite (dWest)  &&  std::isfinite (dEast)  &&  std::isfinite (adRegion[1])  &&  std::isfinite (adRegion[3]);

   if (bOk  &&  dEast < dWest)
      dEast += TWO_PI;

   DVECTOR3 dv3Sum  = { 0.0, 0.0, 0.0, };
   int      nSample = 0;

   for (int nH = 0; bOk  &&  nH < 2; nH++)
   {
      double dHeight = (nH == 0) ? adRegion[4] : adRegion[5];

      for (int nLat = 0; nLat < 5; nLat++)
      {
         double dLat = adRegion[1] + (adRegion[3] - adRegion[1]) * (static_cast<double> (nLat) / 4.0);
         double dSin = std::sin (dLat);
         double dCos = std::cos (dLat);
         double dN   = dA / std::sqrt (1.0 - dE2 * dSin * dSin);

         for (int nLon = 0; nLon < 5; nLon++)
         {
            double  dLon    = dWest + (dEast - dWest) * (static_cast<double> (nLon) / 4.0);
            DPOINT3 dp3Ecef = { (dN + dHeight) * dCos * std::cos (dLon), (dN + dHeight) * dCos * std::sin (dLon), (dN * (1.0 - dE2) + dHeight) * dSin };

            dv3Sum += dp3Ecef.Vector ();
            nSample++;
         }
      }
   }

   if (bOk  &&  nSample > 0)
   {
      dp3Center = (dv3Sum / static_cast<double> (nSample)).Point ();
      dRadius   = 0.0;

      for (int nH = 0; nH < 2; nH++)
      {
         double dHeight = (nH == 0) ? adRegion[4] : adRegion[5];

         for (int nLat = 0; nLat < 5; nLat++)
         {
            double dLat = adRegion[1] + (adRegion[3] - adRegion[1]) * (static_cast<double> (nLat) / 4.0);
            double dSin = std::sin (dLat);
            double dCos = std::cos (dLat);
            double dN   = dA / std::sqrt (1.0 - dE2 * dSin * dSin);

            for (int nLon = 0; nLon < 5; nLon++)
            {
               double  dLon    = dWest + (dEast - dWest) * (static_cast<double> (nLon) / 4.0);
               DPOINT3 dp3Ecef = { (dN + dHeight) * dCos * std::cos (dLon), (dN + dHeight) * dCos * std::sin (dLon), (dN * (1.0 - dE2) + dHeight) * dSin };
               double  dDist   = dp3Ecef.Distance (dp3Center);

               if (dDist > dRadius)
                  dRadius = dDist;
            }
         }
      }
   }

   return bOk  &&  nSample > 0;
}

static void Content_Add (const json& jContent, const std::string& sBase, std::vector<std::string>& aContent)
{
   if (jContent.is_object ())
   {
      std::string sUri;

      if (jContent.contains ("uri")  &&  jContent["uri"].is_string ())
         sUri = jContent["uri"].get<std::string> ();
      else if (jContent.contains ("url")  &&  jContent["url"].is_string ())
         sUri = jContent["url"].get<std::string> ();

      if (!sUri.empty ())
      {
         std::string sUrl = UrlResolve::Resolve_Tile (sBase, sUri);

         if (!UrlResolve::IsLocal_From_Remote (sBase, sUrl))
            aContent.push_back (sUrl);
      }
   }
}

static int Parse_Tile (const json& jTile, const std::string& sBase, bool bAdditiveParent, TILESET& Tileset)
{
   int nTile = -1;

   if (jTile.is_object ())
   {
      TILE Tile;

      Tile.bAdditive = bAdditiveParent;
      if (jTile.contains ("refine")  &&  jTile["refine"].is_string ())
         Tile.bAdditive = (jTile["refine"].get<std::string> () == "ADD");

      if (jTile.contains ("geometricError")  &&  jTile["geometricError"].is_number ())
         Tile.dGeometricError = jTile["geometricError"].get<double> ();

      if (jTile.contains ("transform"))
      {
         double adM[16];
         if (Json_Doubles (jTile["transform"], 16, adM))
         {
            for (int i = 0; i < 16; i++)
               Tile.mTransform.adElement[i] = adM[i];
         }
      }

      if (jTile.contains ("boundingVolume")  &&  jTile["boundingVolume"].is_object ())
      {
         const json& jVolume = jTile["boundingVolume"];
         double      adBox[12];
         double      adSphere[4];
         double      adRegion[6];

         if (Json_Doubles (jVolume.contains ("box") ? jVolume["box"] : json (), 12, adBox))
         {
            Tile.bBox      = true;
            Tile.dp3Center = { adBox[0], adBox[1], adBox[2] };
            for (int i = 0; i < 9; i++)
               Tile.dm33Axis.adElement[i] = adBox[3 + i];
         }
         else if (Json_Doubles (jVolume.contains ("sphere") ? jVolume["sphere"] : json (), 4, adSphere))
         {
            Tile.dp3Center = { adSphere[0], adSphere[1], adSphere[2] };
            Tile.dRadius   = adSphere[3];
         }
         else if (Json_Doubles (jVolume.contains ("region") ? jVolume["region"] : json (), 6, adRegion))
         {
            DPOINT3 dp3Center = { 0.0, 0.0, 0.0 };
            double  dRadius   = 0.0;

            if (Region_Sphere (adRegion, dp3Center, dRadius))
            {
               Tile.bAbsolute = true;
               Tile.dp3Center = dp3Center;
               Tile.dRadius   = dRadius;
            }
         }
      }

      if (jTile.contains ("contents")  &&  jTile["contents"].is_array ()  &&  !jTile["contents"].empty ())
      {
         for (const json& jItem : jTile["contents"])
            Content_Add (jItem, sBase, Tile.aContent);
      }
      else if (jTile.contains ("content"))
         Content_Add (jTile["content"], sBase, Tile.aContent);

      if (jTile.contains ("implicitTiling")  &&  jTile["implicitTiling"].is_object ())
         Tileset.bImplicit = true;

      nTile = static_cast<int> (Tileset.aTile.size ());
      Tileset.aTile.push_back (std::move (Tile));

      if (jTile.contains ("children")  &&  jTile["children"].is_array ())
      {
         bool bChildAdditive = Tileset.aTile[static_cast<size_t> (nTile)].bAdditive;

         for (const json& jChild : jTile["children"])
         {
            int nChild = Parse_Tile (jChild, sBase, bChildAdditive, Tileset);

            if (nChild >= 0)
               Tileset.aTile[static_cast<size_t> (nTile)].aChild.push_back (nChild);
         }
      }
   }

   return nTile;
}

void SNEEZE::Tileset_Volume (const TILE& Tile, const DMATRIX44& mToWorld, DPOINT3& dp3Center, double& dRadius)
{
   if (Tile.bBox)
   {
      DVECTOR3 dv3Sum = { 0.0, 0.0, 0.0, };
      DPOINT3  adp3Corner[8];
      int      nCorner = 0;

      for (int nX = 0; nX < 2; nX++)
      {
         for (int nY = 0; nY < 2; nY++)
         {
            for (int nZ = 0; nZ < 2; nZ++)
            {
               DVECTOR3 dv3Side = { (nX == 0) ? -1.0 : 1.0, (nY == 0) ? -1.0 : 1.0, (nZ == 0) ? -1.0 : 1.0 };

               adp3Corner[nCorner] = mToWorld * (Tile.dp3Center + Tile.dm33Axis * dv3Side);
               dv3Sum += adp3Corner[nCorner].Vector ();
               nCorner++;
            }
         }
      }

      dp3Center = (dv3Sum / 8.0).Point ();
      dRadius   = 0.0;
      for (int i = 0; i < 8; i++)
      {
         double dDist = adp3Corner[i].Distance (dp3Center);
         if (dDist > dRadius)
            dRadius = dDist;
      }
   }
   else
   {
      dp3Center = mToWorld * Tile.dp3Center;
      dRadius = Tile.dRadius * Mat4_MaxScale (mToWorld);
      if (dRadius < 0.0)
         dRadius = 0.0;
   }
}

namespace
{
   struct SELECT
   {
      const DPOINT3*                                               pdp3Eye;
      double                                                       dPixelPerRad;
      const DMATRIX44*                                             pmNode;
      const TILESET_FRUSTUM*                                       pFrustum;
      DPOINT3                                                      dp3Body;        // tileset origin, the body's centre
      DVECTOR3                                                     dv3FromBody;    // from the centre to the eye
      double                                                       dFromBody;      // its length
      double                                                       dOccluder;      // radius of a sphere wholly inside the body, or 0 when the test is off
      double                                                       dAltitude;      // height above the body surface, or < 0 when unknown
      double                                                       dSseMax;        // the caller's cutoff: refine while the screen-space error exceeds it
      bool                                                         bKeepReplaced;  // keep a replaced parent loaded while its children are admitted
      FN_TILESET_CONTENT                                           fnContent;
      FN_TILESET_HELD                                              fnHeld;
      FN_TILESET_HELD                                              fnShown;
      void*                                                        pUser;
      std::vector<TILESET_DRAW>*                                   paDraw;
      std::unordered_map<const TILESET*, std::vector<int8_t>>      mapHeld;    // Tree_Held per tile this frame: -1 unknown, 0, 1
   };

   // Screen-space distance. The gap to the volume is 0 once the eye is inside
   // it, which would refine to the leaves from any height. Above a body the
   // altitude is used when it is greater, so the coarser tile stays until the
   // eye is nearer the ground. At the ground the altitude is 0. The altitude is
   // measured to the body's ellipsoid, not the terrain, so it never counts for
   // more than the tile's own radius: a small tile holding the eye is within
   // that radius of the ground whatever the ellipsoid says.
   static double Sse_Distance (double dGap, double dAltitude, double dRadius)
   {
      double dDist = dGap;

      if (dAltitude >= 0.0  &&  dAltitude > dDist)
         dDist = std::max (dGap, std::min (dAltitude, dRadius));
      if (dDist < 1.0e-7)
         dDist = 1.0e-7;

      return dDist;
   }

   static bool Visit (SELECT& Sel, const TILESET& Tileset, int nTile, const DMATRIX44& mParent, int nDepth);

   static bool Sphere_Outside (const TILESET_FRUSTUM* pFrustum, const DPOINT3& dp3Center, double dRadius)
   {
      bool bOutside = false;

      for (int i = 0; pFrustum != nullptr  &&  i < pFrustum->nPlane  &&  i < 6; i++)
      {
         const double* adPlane = pFrustum->adPlane[i];

         if (adPlane[0] * dp3Center.dX + adPlane[1] * dp3Center.dY + adPlane[2] * dp3Center.dZ + adPlane[3] < -dRadius)
            bOutside = true;
      }

      return bOutside;
   }

   // True when the whole bounding sphere is hidden by the occluder, a sphere
   // about the tileset origin that lies wholly inside the body. Two tests, both
   // of which the sphere must pass: it is entirely behind the plane through
   // the points where the eye's lines of sight touch the occluder, and it is
   // entirely inside the cone of those lines. The plane alone would also hide
   // anything sideways of the occluder that stands above it (a mountain just
   // past the limb). A sphere that crosses either boundary is kept.
   static bool Past_Horizon (const SELECT& Sel, const DPOINT3& dp3Center, double dRadius)
   {
      bool bPast = false;

      if (Sel.dOccluder > 0.0)
      {
         DVECTOR3 dv3Center = dp3Center - Sel.dp3Body;
         double   dSide     = dv3Center.Dot (Sel.dv3FromBody);

         if (dSide + dRadius * Sel.dFromBody < Sel.dOccluder * Sel.dOccluder)
         {
            DVECTOR3 dv3Line = dv3Center - Sel.dv3FromBody;
            double   dL      = dv3Line.Length ();

            if (dL > dRadius)
            {
               // Angle between the line to the tile and the line to the centre,
               // plus the tile's own angular radius, against the cone's half angle.
               double dCosPhi = -dv3Line.Dot (Sel.dv3FromBody) / (dL * Sel.dFromBody);
               double dPhi    = std::acos (std::max (-1.0, std::min (1.0, dCosPhi)));
               double dBeta   = std::asin (std::min (1.0, dRadius / dL));
               double dAlpha  = std::asin (std::min (1.0, Sel.dOccluder / Sel.dFromBody));

               bPast = dPhi + dBeta < dAlpha;
            }
         }
      }

      return bPast;
   }

   // True when this tile, or anything under it, is already a loaded model.
   static bool Tree_Held (SELECT& Sel, const TILESET& Tileset, int nTile)
   {
      bool bHeld = false;

      if (Sel.fnHeld != nullptr  &&  nTile >= 0  &&  nTile < static_cast<int> (Tileset.aTile.size ()))
      {
         std::vector<int8_t>& aHeld = Sel.mapHeld[&Tileset];

         if (aHeld.empty ())
            aHeld.assign (Tileset.aTile.size (), -1);

         if (aHeld[static_cast<size_t> (nTile)] >= 0)
            bHeld = aHeld[static_cast<size_t> (nTile)] != 0;
         else
         {
            const TILE& Tile = Tileset.aTile[static_cast<size_t> (nTile)];

            for (const std::string& sUrl : Tile.aContent)
            {
               if (!bHeld  &&  Sel.fnHeld (sUrl, Sel.pUser))
                  bHeld = true;
            }

            for (int nChild : Tile.aChild)
            {
               if (!bHeld  &&  Tree_Held (Sel, Tileset, nChild))
                  bHeld = true;
            }

            aHeld[static_cast<size_t> (nTile)] = bHeld ? 1 : 0;
         }
      }

      return bHeld;
   }

   static eTILESET_CONTENT Content_Ask (SELECT& Sel, const std::string& sUrl, double dPriority, const TILESET** ppNested)
   {
      eTILESET_CONTENT eKind = kTILESET_CONTENT_PENDING;

      *ppNested = nullptr;
      if (Sel.fnContent)
         eKind = Sel.fnContent (sUrl, dPriority, ppNested, Sel.pUser);
      if (eKind != kTILESET_CONTENT_TILESET)
         *ppNested = nullptr;

      return eKind;
   }

   // Asks for a tile's content without drawing it, so it stays loaded.
   static void Keep_Loaded (SELECT& Sel, const TILE& Tile, double dPriority)
   {
      for (const std::string& sUrl : Tile.aContent)
      {
         const TILESET* pNested = nullptr;

         Content_Ask (Sel, sUrl, dPriority, &pNested);
      }
   }

   // nAt is where this tile's own draws are inserted. The end draws them
   // after everything already chosen; an earlier slot draws them behind.
   static bool Draw (SELECT& Sel, const TILESET& Tileset, int nTile, const DMATRIX44& mLocal, double dPriority, size_t nAt, int nDepth)
   {
      bool        bReady = true;
      const TILE& Tile   = Tileset.aTile[static_cast<size_t> (nTile)];

      if (Tile.aContent.empty ())
         bReady = false;

      for (const std::string& sUrl : Tile.aContent)
      {
         const TILESET*   pNested = nullptr;
         eTILESET_CONTENT eKind   = Content_Ask (Sel, sUrl, dPriority, &pNested);

         if (eKind == kTILESET_CONTENT_MODEL)
         {
            TILESET_DRAW Draw;

            Draw.mWorld      = mLocal;
            Draw.sUrl        = sUrl;
            Draw.bContentZUp = Tileset.bContentZUp;
            Sel.paDraw->insert (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nAt), Draw);
            nAt++;
         }
         else if (eKind == kTILESET_CONTENT_TILESET  &&  pNested != nullptr)
         {
            if (!Visit (Sel, *pNested, pNested->nRoot, mLocal, nDepth + 1))
               bReady = false;
         }
         else if (eKind == kTILESET_CONTENT_PENDING)
            bReady = false;
      }

      return bReady;
   }

   // A tile that cannot be drawn leaves nothing in aDraw, so the ancestor
   // drawn in its place is never on screen together with part of it.
   static bool Refine (SELECT& Sel, const TILESET& Tileset, int nTile, const DMATRIX44& mLocal, double dSse, double dDist, size_t& nMark, int nDepth)
   {
      bool        bResult = true;
      const TILE& Tile    = Tileset.aTile[static_cast<size_t> (nTile)];
      bool        bFine   = false;
      double      dCut    = Sel.dSseMax;
      bool        bRefine;

      for (int nChild : Tile.aChild)
      {
         if (!bFine  &&  Tree_Held (Sel, Tileset, nChild))
            bFine = true;
      }

      if (bFine)
         dCut = Sel.dSseMax * TILESET_SSE_HYSTERESIS;

      // A tile that has nothing of its own still steps into its children,
      // otherwise an empty root would hide every GLB under it.
      bRefine = !Tile.aChild.empty ()  &&  (dSse > dCut  ||  Tile.aContent.empty ());

      // A replacing tile still on its way to the screen is not stepped past.
      // Its parent lingers under it meanwhile, one level coarser. Its
      // children are still visited, so they load in the meantime.
      bool bWait = false;

      if (bRefine  &&  !Tile.bAdditive  &&  Sel.fnShown != nullptr)
      {
         for (const std::string& sUrl : Tile.aContent)
         {
            if (!bWait  &&  !Sel.fnShown (sUrl, Sel.pUser))
               bWait = true;
         }
      }

      if (bRefine  &&  Tile.bAdditive)
      {
         bool bSelf = true;
         bool bChildren = true;

         if (!Tile.aContent.empty ())
            bSelf = Draw (Sel, Tileset, nTile, mLocal, dDist, Sel.paDraw->size (), nDepth);

         for (int nChild : Tile.aChild)
         {
            if (!Visit (Sel, Tileset, nChild, mLocal, nDepth + 1))
               bChildren = false;
         }

         bResult = Tile.aContent.empty () ? bChildren : bSelf;
      }
      else if (bRefine)
      {
         bool bChildren = true;

         // The children are visited so they load, nearest first. They are
         // drawn only once every one of them can be; until then this tile
         // stays up on its own, so the level on screen never has a hole.
         for (int nChild : Tile.aChild)
         {
            if (!Visit (Sel, Tileset, nChild, mLocal, nDepth + 1))
               bChildren = false;
         }

         if (!bChildren  ||  bWait)
         {
            Sel.paDraw->erase (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nMark), Sel.paDraw->end ());

            if (!Tile.aContent.empty ())
               bResult = Draw (Sel, Tileset, nTile, mLocal, dDist, Sel.paDraw->size (), nDepth);
            else
               bResult = false;
         }
         else
         {
            // The children are drawn, but this tile stays loaded underneath
            // them. When a turn or a step brings in a child that has not
            // arrived, the fallback is this tile, one level coarser, instead
            // of an ancestor whose coarse surface can float above the eye.
            if (Sel.bKeepReplaced)
               Keep_Loaded (Sel, Tile, dDist);
         }
      }
      else if (Tile.aContent.empty ())
         bResult = Tile.aChild.empty ();
      else
      {
         bResult = Draw (Sel, Tileset, nTile, mLocal, dDist, Sel.paDraw->size (), nDepth);

         // The fine children are not drawn while this tile is the selection,
         // even when its content has not arrived yet. Keeping them up until
         // the coarser model reloaded left the street-level set on screen
         // for the whole trip back out.
      }

      return bResult;
   }

   // A tile outside the view, or wholly past the horizon, counts as drawn,
   // so its parent may still refine to the children that are in view. A
   // child just outside the view still has its own content asked for, behind
   // everything in view and without being drawn, so a turn finds it loaded.
   // A tile past the horizon asks for nothing.
   static bool Visit (SELECT& Sel, const TILESET& Tileset, int nTile, const DMATRIX44& mParent, int nDepth)
   {
      bool   bResult = true;
      size_t nMark   = Sel.paDraw->size ();

      if (nDepth <= 64  &&  nTile >= 0  &&  nTile < static_cast<int> (Tileset.aTile.size ()))
      {
         const TILE& Tile    = Tileset.aTile[static_cast<size_t> (nTile)];
         DMATRIX44   mLocal  = mParent * Tile.mTransform;
         DMATRIX44   mVolume = Tile.bAbsolute ? *Sel.pmNode : mLocal;
         DPOINT3     dp3Center = { 0.0, 0.0, 0.0 };
         double      dRadius   = 0.0;
         double      dError;
         double      dDist     = 0.0;
         double      dSse      = 0.0;

         Tileset_Volume (Tile, mVolume, dp3Center, dRadius);
         if (Sel.pdp3Eye != nullptr)
            dDist = std::max (0.0, Sel.pdp3Eye->Distance (dp3Center) - dRadius);

         dError = Tile.dGeometricError;
         if (!Tileset.bError_Metres)
            dError *= Mat4_MaxScale (mVolume);
         if (dError > 0.0  &&  Sel.pdp3Eye != nullptr)
            dSse = dError * Sel.dPixelPerRad / Sse_Distance (dDist, Sel.dAltitude, dRadius);

         if (!Past_Horizon (Sel, dp3Center, dRadius))
         {
            if (!Sphere_Outside (Sel.pFrustum, dp3Center, dRadius))
               bResult = Refine (Sel, Tileset, nTile, mLocal, dSse, dDist, nMark, nDepth);
            else if (nDepth > 0)
               Keep_Loaded (Sel, Tile, TILESET_SIBLING_PRIORITY + dDist);
         }
      }

      if (!bResult)
         Sel.paDraw->erase (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nMark), Sel.paDraw->end ());

      return bResult;
   }
}

// Rx(+90): glTF (x, y, z) -> Sneeze (x, -z, y), or its inverse.
static DMATRIX44 Mat4_YUp (bool bInverse)
{
   DMATRIX44 m = {};

   m.adElement[0]  = 1.0;
   m.adElement[6]  = bInverse ? -1.0 : 1.0;
   m.adElement[9]  = bInverse ? 1.0 : -1.0;
   m.adElement[15] = 1.0;

   return m;
}

// glTF-style translation, rotation (x, y, z, w) and scale, read as numbers.
static DMATRIX44 Json_TRS (const double aT[3], const double aR[4], const double aS[3])
{
   return DMATRIX44::Compose ({ aT[0], aT[1], aT[2] }, { aR[0], aR[1], aR[2], aR[3] }, { aS[0], aS[1], aS[2] });
}

static bool Json_Number_Array (const json& jValue, int nCount, double* adOut)
{
   bool bOk = jValue.is_array ()  &&  static_cast<int> (jValue.size ()) >= nCount;

   for (int nI = 0; bOk  &&  nI < nCount; nI++)
      bOk = jValue[nI].is_number ();

   if (bOk)
   {
      for (int nI = 0; nI < nCount; nI++)
         adOut[nI] = jValue[nI].get<double> ();
   }

   return bOk;
}

static bool Extension_Named (const json& jDoc, const char* szList, const char* szName)
{
   bool bFound = false;

   if (jDoc.contains (szList)  &&  jDoc[szList].is_array ())
   {
      for (const json& jItem : jDoc[szList])
      {
         if (jItem.is_string ()  &&  jItem.get<std::string> () == szName)
            bFound = true;
      }
   }

   return bFound;
}

static bool Document_Json (const uint8_t* pData, size_t nLen, json& jDoc)
{
   bool           bOk   = false;
   const uint8_t* pByte = pData;
   size_t         nByte = nLen;

   jDoc = json ();

   if (pByte != nullptr  &&  nByte >= 3  &&  pByte[0] == 0xEF  &&  pByte[1] == 0xBB  &&  pByte[2] == 0xBF)
   {
      pByte += 3;
      nByte -= 3;
   }

   if (pByte != nullptr  &&  nByte >= 12
    &&  pByte[0] == 'g'  &&  pByte[1] == 'l'  &&  pByte[2] == 'T'  &&  pByte[3] == 'F')
   {
      const uint32_t nVersion = Read_U32_Le (pByte + 4);
      const uint8_t* pJson    = nullptr;
      uint64_t       nJson    = 0;

      if (nVersion == 2  &&  nByte >= 20  &&  Read_U32_Le (pByte + 16) == 0x4E4F534A)
      {
         nJson = Read_U32_Le (pByte + 12);
         pJson = pByte + 20;
      }
      else if (nVersion == 3  &&  nByte >= 32  &&  Read_U32_Le (pByte + 16) == 0x4E4F534A  &&  Read_U32_Le (pByte + 20) == 0)
      {
         nJson = static_cast<uint64_t> (Read_U32_Le (pByte + 24)) | (static_cast<uint64_t> (Read_U32_Le (pByte + 28)) << 32);
         pJson = pByte + 32;
      }

      if (pJson != nullptr  &&  nJson <= nByte  &&  static_cast<uint64_t> (pJson - pByte) + nJson <= nByte)
      {
         static const char szMark[] = "3DTILES_tileset";
         const uint8_t*    pEnd     = pJson + static_cast<size_t> (nJson);

         // A content GLB without the extension is not a tileset; skip parsing it.
         if (std::search (pJson, pEnd, szMark, szMark + sizeof (szMark) - 1) != pEnd)
         {
            jDoc = json::parse (pJson, pEnd, nullptr, false);
            bOk  = !jDoc.is_discarded ()  &&  jDoc.is_object ();
         }
      }
   }
   else if (pByte != nullptr  &&  nByte > 0)
   {
      jDoc = json::parse (pByte, pByte + nByte, nullptr, false);
      bOk  = !jDoc.is_discarded ()  &&  jDoc.is_object ();
   }

   return bOk;
}

// A box or a sphere, reduced to one sphere in the node's local space.
static bool Volume_20 (const json& jShapes, const json& jVolume, DPOINT3& dp3Center, double& dRadius, std::string& sError)
{
   bool bOk = false;

   dp3Center = { 0.0, 0.0, 0.0 };
   dRadius   = 0.0;

   if (!jVolume.is_object ()  ||  !jVolume.contains ("shape")  ||  !jVolume["shape"].is_number ()  ||  !jShapes.is_array ())
      sError = "3D Tiles 2.0 tile has no bounding volume";
   else
   {
      const int nShape = jVolume["shape"].get<int> ();

      if (nShape < 0  ||  nShape >= static_cast<int> (jShapes.size ())  ||  !jShapes[nShape].is_object ()
       ||  !jShapes[nShape].contains ("type")  ||  !jShapes[nShape]["type"].is_string ())
         sError = "3D Tiles 2.0 bounding volume shape is out of range";
      else
      {
         const json&       jShape = jShapes[nShape];
         const std::string sType  = jShape["type"].get<std::string> ();
         double            aT[3]  = { 0.0, 0.0, 0.0 };
         double            aR[4]  = { 0.0, 0.0, 0.0, 1.0 };
         double            aS[3]  = { 1.0, 1.0, 1.0 };
         bool              bRead  = true;

         if (jVolume.contains ("translation"))
            bRead = Json_Number_Array (jVolume["translation"], 3, aT);
         if (bRead  &&  jVolume.contains ("rotation"))
            bRead = Json_Number_Array (jVolume["rotation"], 4, aR);
         if (bRead  &&  jVolume.contains ("scale"))
            bRead = Json_Number_Array (jVolume["scale"], 3, aS);

         if (!bRead)
            sError = "3D Tiles 2.0 bounding volume transform is not numeric";
         else if (sType == "sphere")
         {
            const json&     jBody  = jShape.contains ("sphere")  &&  jShape["sphere"].is_object () ? jShape["sphere"] : jShape;
            const DMATRIX44 m      = Json_TRS (aT, aR, aS);
            const double    dScale = Mat4_MaxScale (m);

            dRadius   = jBody.contains ("radius")  &&  jBody["radius"].is_number () ? jBody["radius"].get<double> () : 0.5;
            dp3Center = m * DPOINT3 { 0.0, 0.0, 0.0 };
            dRadius  *= dScale;
            bOk = dRadius >= 0.0;
            if (!bOk)
               sError = "3D Tiles 2.0 sphere radius is negative";
         }
         else if (sType == "box")
         {
            const json&     jBody = jShape.contains ("box")  &&  jShape["box"].is_object () ? jShape["box"] : jShape;
            double          aSize[3] = { 1.0, 1.0, 1.0 };
            DPOINT3         dp3Min   = { 1.0e300, 1.0e300, 1.0e300 };
            DPOINT3         dp3Max   = { -1.0e300, -1.0e300, -1.0e300 };
            const DMATRIX44 m        = Json_TRS (aT, aR, aS);

            if (jBody.contains ("size")  &&  !Json_Number_Array (jBody["size"], 3, aSize))
               sError = "3D Tiles 2.0 box size is not numeric";
            else
            {
               for (int nCorner = 0; nCorner < 8; nCorner++)
               {
                  DPOINT3 dp3Corner = m * DPOINT3 { ((nCorner & 1) ? 0.5 : -0.5) * aSize[0], ((nCorner & 2) ? 0.5 : -0.5) * aSize[1], ((nCorner & 4) ? 0.5 : -0.5) * aSize[2] };

                  dp3Min = { std::min (dp3Min.dX, dp3Corner.dX), std::min (dp3Min.dY, dp3Corner.dY), std::min (dp3Min.dZ, dp3Corner.dZ) };
                  dp3Max = { std::max (dp3Max.dX, dp3Corner.dX), std::max (dp3Max.dY, dp3Corner.dY), std::max (dp3Max.dZ, dp3Corner.dZ) };
               }

               dp3Center = ((dp3Min.Vector () + dp3Max.Vector ()) * 0.5).Point ();
               dRadius   = 0.5 * (dp3Max - dp3Min).Length ();
               bOk       = true;
            }
         }
         else
            sError = "3D Tiles 2.0 bounding volume must be a box or a sphere";
      }
   }

   return bOk;
}

static bool Node_Matrix (const json& jNode, DMATRIX44& mOut, std::string& sError)
{
   bool bOk = true;

   mOut = DMATRIX44::Identity ();

   if (jNode.contains ("matrix"))
   {
      double adM[16];

      bOk = Json_Number_Array (jNode["matrix"], 16, adM);
      if (bOk)
      {
         for (int nI = 0; nI < 16; nI++)
            mOut.adElement[nI] = adM[nI];
      }
      else
         sError = "3D Tiles 2.0 node matrix is not 16 numbers";
   }
   else
   {
      double aT[3] = { 0.0, 0.0, 0.0 };
      double aR[4] = { 0.0, 0.0, 0.0, 1.0 };
      double aS[3] = { 1.0, 1.0, 1.0 };

      if (jNode.contains ("translation"))
         bOk = Json_Number_Array (jNode["translation"], 3, aT);
      if (bOk  &&  jNode.contains ("rotation"))
         bOk = Json_Number_Array (jNode["rotation"], 4, aR);
      if (bOk  &&  jNode.contains ("scale"))
         bOk = Json_Number_Array (jNode["scale"], 3, aS);

      if (bOk)
         mOut = Json_TRS (aT, aR, aS);
      else
         sError = "3D Tiles 2.0 node transform is not numeric";
   }

   return bOk;
}

static bool Content_20 (const json& jDoc, const json& jNode, const std::string& sBase, std::string& sUrl, std::string& sError)
{
   bool bOk = true;

   sUrl.clear ();

   if (jNode.contains ("externalAsset"))
   {
      if (!jNode["externalAsset"].is_number ()  ||  !jDoc.contains ("externalAssets")  ||  !jDoc["externalAssets"].is_array ())
      {
         sError = "3D Tiles 2.0 external asset is out of range";
         bOk    = false;
      }
      else
      {
         const int nAsset = jNode["externalAsset"].get<int> ();

         if (nAsset < 0  ||  nAsset >= static_cast<int> (jDoc["externalAssets"].size ())  ||  !jDoc["externalAssets"][nAsset].is_object ()
          ||  !jDoc["externalAssets"][nAsset].contains ("file")  ||  !jDoc["externalAssets"][nAsset]["file"].is_number ()
          ||  !jDoc.contains ("files")  ||  !jDoc["files"].is_array ())
         {
            sError = "3D Tiles 2.0 external asset is out of range";
            bOk    = false;
         }
         else
         {
            const int nFile = jDoc["externalAssets"][nAsset]["file"].get<int> ();

            if (nFile < 0  ||  nFile >= static_cast<int> (jDoc["files"].size ())  ||  !jDoc["files"][nFile].is_object ())
            {
               sError = "3D Tiles 2.0 external asset file is out of range";
               bOk    = false;
            }
            else if (!jDoc["files"][nFile].contains ("uri")  ||  !jDoc["files"][nFile]["uri"].is_string ())
            {
               sError = "3D Tiles 2.0 content packaged in the tileset is not loaded";
               bOk    = false;
            }
            else
            {
               sUrl = UrlResolve::Resolve (sBase, jDoc["files"][nFile]["uri"].get<std::string> ());

               if (UrlResolve::IsLocal_From_Remote (sBase, sUrl))
                  sUrl.clear ();
            }
         }
      }
   }

   return bOk;
}

static bool Inherit_20 (TILESET& Tileset, std::vector<int8_t>& aSet, int nNode, bool bParent, bool bHaveParent, int nDepth, std::string& sError)
{
   bool bOk = nNode >= 0  &&  nNode < static_cast<int> (Tileset.aTile.size ());

   if (!bOk)
      sError = "3D Tiles 2.0 child is out of range";
   else if (nDepth > 64)
   {
      sError = "3D Tiles 2.0 tree is too deep";
      bOk    = false;
   }
   else if (aSet[static_cast<size_t> (nNode)] == 2)
      bOk = true;
   else
   {
      TILE& Tile = Tileset.aTile[static_cast<size_t> (nNode)];

      if (aSet[static_cast<size_t> (nNode)] == 0)
      {
         if (!bHaveParent)
         {
            sError = "3D Tiles 2.0 root tile has no refine";
            bOk    = false;
         }
         else
            Tile.bAdditive = bParent;
      }

      aSet[static_cast<size_t> (nNode)] = 2;

      for (size_t nChild = 0; bOk  &&  nChild < Tile.aChild.size (); nChild++)
         bOk = Inherit_20 (Tileset, aSet, Tile.aChild[nChild], Tile.bAdditive, true, nDepth + 1, sError);
   }

   return bOk;
}

// A glTF 2.1 document carrying 3DTILES_tileset. NOT when it is not one.
static eTILESET_PARSE Tileset_Load_20 (const json& jDoc, const std::string& sBaseUrl, TILESET& Tileset, std::string& sError)
{
   eTILESET_PARSE eResult = kTILESET_PARSE_NOT;

   if (Extension_Named (jDoc, "extensionsUsed", "3DTILES_tileset")  ||  Extension_Named (jDoc, "extensionsRequired", "3DTILES_tileset"))
   {
      bool bOk = true;

      eResult = kTILESET_PARSE_ERROR;
      Tileset = TILESET ();
      Tileset.bError_Metres = true;

      if (jDoc.contains ("extensionsRequired")  &&  jDoc["extensionsRequired"].is_array ())
      {
         for (const json& jItem : jDoc["extensionsRequired"])
         {
            if (bOk  &&  jItem.is_string ()  &&  jItem.get<std::string> () != "3DTILES_tileset")
            {
               sError = "3D Tiles 2.0 requires " + jItem.get<std::string> () + ", which is not loaded";
               bOk    = false;
            }
         }
      }

      if (bOk  &&  jDoc.contains ("extensions")  &&  jDoc["extensions"].is_object ()  &&  jDoc["extensions"].contains ("EXT_geospatial_crs"))
      {
         sError = "a geocentric 3D Tiles 2.0 tileset is not placed";
         bOk    = false;
      }

      if (bOk  &&  jDoc.contains ("extensions")  &&  jDoc["extensions"].is_object ()
       &&  jDoc["extensions"].contains ("3DTILES_tileset")  &&  jDoc["extensions"]["3DTILES_tileset"].is_object ()
       &&  jDoc["extensions"]["3DTILES_tileset"].contains ("geometricError"))
      {
         const json& jError = jDoc["extensions"]["3DTILES_tileset"]["geometricError"];

         if (!jError.is_number ()  ||  jError.get<double> () < 0.0)
         {
            sError = "3D Tiles 2.0 tileset geometricError is not a positive length";
            bOk    = false;
         }
         else
            Tileset.dGeometricError = jError.get<double> ();
      }

      int nRoot = -1;

      if (bOk)
      {
         if (!jDoc.contains ("scene")  ||  !jDoc["scene"].is_number ()  ||  !jDoc.contains ("scenes")  ||  !jDoc["scenes"].is_array ())
         {
            sError = "3D Tiles 2.0 document has no scene";
            bOk    = false;
         }
         else
         {
            const int nScene = jDoc["scene"].get<int> ();

            if (nScene < 0  ||  nScene >= static_cast<int> (jDoc["scenes"].size ())  ||  !jDoc["scenes"][nScene].is_object ()
             ||  !jDoc["scenes"][nScene].contains ("nodes")  ||  !jDoc["scenes"][nScene]["nodes"].is_array ()
             ||  jDoc["scenes"][nScene]["nodes"].size () != 1  ||  !jDoc["scenes"][nScene]["nodes"][0].is_number ())
            {
               sError = "3D Tiles 2.0 scene must have one root node";
               bOk    = false;
            }
            else
               nRoot = jDoc["scenes"][nScene]["nodes"][0].get<int> ();
         }
      }

      const json  jEmpty = json::array ();
      const json  jNull;
      const json& aNode  = (bOk  &&  jDoc.contains ("nodes")  &&  jDoc["nodes"].is_array ()) ? jDoc["nodes"] : jEmpty;
      std::vector<int8_t> aRefine;

      if (bOk  &&  (nRoot < 0  ||  nRoot >= static_cast<int> (aNode.size ())))
      {
         sError = "3D Tiles 2.0 scene must have one root node";
         bOk    = false;
      }

      for (size_t nI = 0; bOk  &&  nI < aNode.size (); nI++)
      {
         TILE  Tile;
         json  jExt = json::object ();

         if (!aNode[nI].is_object ())
         {
            sError = "3D Tiles 2.0 node is not an object";
            bOk    = false;
         }
         else if (aNode[nI].contains ("mesh"))
         {
            sError = "3D Tiles 2.0 tile must not embed a mesh";
            bOk    = false;
         }
         else if (!aNode[nI].contains ("extensions")  ||  !aNode[nI]["extensions"].is_object ()
               ||  !aNode[nI]["extensions"].contains ("3DTILES_tileset")  ||  !aNode[nI]["extensions"]["3DTILES_tileset"].is_object ())
         {
            sError = "3D Tiles 2.0 node has no 3DTILES_tileset extension";
            bOk    = false;
         }
         else if (aNode[nI]["extensions"].contains ("EXT_georeference"))
         {
            sError = "a geocentric 3D Tiles 2.0 tileset is not placed";
            bOk    = false;
         }
         else
         {
            std::string sUrl;
            int8_t      nSet = 0;

            jExt = aNode[nI]["extensions"]["3DTILES_tileset"];

            if (!jExt.contains ("geometricError")  ||  !jExt["geometricError"].is_number ()  ||  jExt["geometricError"].get<double> () < 0.0)
            {
               sError = "3D Tiles 2.0 tile has no geometricError";
               bOk    = false;
            }
            else
               Tile.dGeometricError = jExt["geometricError"].get<double> ();

            if (bOk  &&  jExt.contains ("refine"))
            {
               if (!jExt["refine"].is_string ())
               {
                  sError = "3D Tiles 2.0 refine is not ADD or REPLACE";
                  bOk    = false;
               }
               else
               {
                  const std::string sRefine = jExt["refine"].get<std::string> ();

                  if (sRefine != "ADD"  &&  sRefine != "REPLACE")
                  {
                     sError = "3D Tiles 2.0 refine is not ADD or REPLACE";
                     bOk    = false;
                  }
                  else
                  {
                     Tile.bAdditive = (sRefine == "ADD");
                     nSet = 1;
                  }
               }
            }

            if (bOk  &&  aNode[nI]["extensions"].contains ("3DTILES_implicit_tiling"))
               Tileset.bImplicit = true;

            if (bOk  &&  !Node_Matrix (aNode[nI], Tile.mTransform, sError))
               bOk = false;

            if (bOk  &&  !Volume_20 (jDoc.contains ("shapes") ? jDoc["shapes"] : jEmpty, aNode[nI].contains ("boundingVolume") ? aNode[nI]["boundingVolume"] : jNull, Tile.dp3Center, Tile.dRadius, sError))
               bOk = false;

            // The document is glTF Y-up: conjugate each tile into Sneeze's Z-up.
            if (bOk)
            {
               Tile.dp3Center  = Mat4_YUp (false) * Tile.dp3Center;
               Tile.mTransform = (Mat4_YUp (false) * Tile.mTransform) * Mat4_YUp (true);
            }

            if (bOk  &&  !Content_20 (jDoc, aNode[nI], sBaseUrl, sUrl, sError))
               bOk = false;

            if (bOk  &&  !sUrl.empty ())
               Tile.aContent.push_back (sUrl);

            if (bOk  &&  aNode[nI].contains ("children")  &&  aNode[nI]["children"].is_array ())
            {
               for (const json& jChild : aNode[nI]["children"])
               {
                  if (!jChild.is_number ())
                  {
                     sError = "3D Tiles 2.0 child is out of range";
                     bOk    = false;
                  }
                  else
                     Tile.aChild.push_back (jChild.get<int> ());
               }
            }

            if (bOk)
            {
               Tileset.aTile.push_back (std::move (Tile));
               aRefine.push_back (nSet);
            }
         }
      }

      if (bOk)
         bOk = Inherit_20 (Tileset, aRefine, nRoot, false, false, 0, sError);

      if (bOk)
      {
         Tileset.nRoot = nRoot;
         eResult = kTILESET_PARSE_OK;
      }
      else
         Tileset = TILESET ();
   }

   return eResult;
}

eTILESET_PARSE SNEEZE::Tileset_Load (const uint8_t* pData, size_t nLen, const std::string& sBaseUrl, TILESET& Tileset, std::string& sError)
{
   eTILESET_PARSE eResult = kTILESET_PARSE_NOT;

   Tileset = TILESET ();
   sError.clear ();

   if (pData != nullptr  &&  nLen > 0)
   {
      json jDoc;

      try
      {
         if (Document_Json (pData, nLen, jDoc))
         {
            eResult = Tileset_Load_20 (jDoc, sBaseUrl, Tileset, sError);

            if (eResult == kTILESET_PARSE_NOT  &&  jDoc.contains ("root")  &&  jDoc["root"].is_object ()  &&  jDoc["root"].contains ("boundingVolume")  &&  jDoc["root"]["boundingVolume"].is_object ())
            {
               eResult = kTILESET_PARSE_ERROR;

               if (jDoc.contains ("asset")  &&  jDoc["asset"].is_object ())
               {
                  const json& jAsset = jDoc["asset"];

                  if (jAsset.contains ("gltfUpAxis")  &&  jAsset["gltfUpAxis"].is_string ())
                     Tileset.bContentZUp = (jAsset["gltfUpAxis"].get<std::string> () == "Z");
               }

               int nRoot = Parse_Tile (jDoc["root"], sBaseUrl, false, Tileset);

               if (nRoot >= 0)
               {
                  Tileset.nRoot = nRoot;
                  eResult = kTILESET_PARSE_OK;
               }
               else
               {
                  sError = "tileset root could not be read";
                  Tileset = TILESET ();
               }
            }
         }
      }
      catch (const std::exception& Ex)
      {
         sError = Ex.what ();
         Tileset = TILESET ();
         eResult = kTILESET_PARSE_ERROR;
      }
      catch (...)
      {
         sError = "tileset parse failed";
         Tileset = TILESET ();
         eResult = kTILESET_PARSE_ERROR;
      }
   }

   return eResult;
}

void SNEEZE::Tileset_Select (const TILESET& Tileset, const DMATRIX44& mNode, const DPOINT3* pdp3Eye, double dPixelPerRad, double dSseMax, double dOccluder, double dAltitude, const TILESET_FRUSTUM* pFrustum, FN_TILESET_CONTENT fnContent, FN_TILESET_HELD fnHeld, FN_TILESET_HELD fnShown, void* pUser, std::vector<TILESET_DRAW>& aDraw, double* pdReach, bool bKeepReplaced)
{
   if (pdReach)
      *pdReach = 0.0;

   if (Tileset.nRoot >= 0  &&  Tileset.nRoot < static_cast<int> (Tileset.aTile.size ()))
   {
      const TILE& Root = Tileset.aTile[static_cast<size_t> (Tileset.nRoot)];
      DMATRIX44   mRoot = mNode * Root.mTransform;
      DMATRIX44   mVolume = Root.bAbsolute ? mNode : mRoot;
      DPOINT3     dp3Center = { 0.0, 0.0, 0.0 };
      double      dRadius   = 0.0;
      SELECT      Sel;

      Tileset_Volume (Root, mVolume, dp3Center, dRadius);
      if (pdReach)
         *pdReach = dp3Center.Vector ().Length () + dRadius;

      Sel.pdp3Eye      = pdp3Eye;
      Sel.dPixelPerRad = dPixelPerRad;
      Sel.pmNode       = &mNode;
      Sel.pFrustum     = pFrustum;
      Sel.dp3Body      = { mNode.adElement[12], mNode.adElement[13], mNode.adElement[14] };
      Sel.dv3FromBody  = { 0.0, 0.0, 0.0 };
      Sel.dFromBody    = 0.0;
      Sel.dOccluder    = 0.0;
      Sel.dAltitude    = dAltitude;
      Sel.dSseMax      = dSseMax;
      Sel.bKeepReplaced = bKeepReplaced;
      Sel.fnContent    = nullptr;
      Sel.fnHeld       = fnHeld;
      Sel.fnShown      = fnShown;
      Sel.pUser        = pUser;
      if (pdp3Eye != nullptr)
      {
         Sel.dv3FromBody = *pdp3Eye - Sel.dp3Body;
         Sel.dFromBody   = Sel.dv3FromBody.Length ();

         double dOffset = dp3Center.Distance (Sel.dp3Body);

         // Only a tileset whose root wraps the body is culled against its
         // horizon. With no occluder (the caller knows no body), or with the
         // eye inside it, there is no horizon either.
         if (dOccluder > 0.0  &&  dRadius >= 0.9 * dOccluder  &&  dOffset <= 0.1 * dOccluder  &&  Sel.dFromBody > dOccluder)
            Sel.dOccluder = dOccluder;
      }

      // A 2.0 tileset error is the decision to consider the tree at all.
      bool bHide = false;

      if (Tileset.bError_Metres  &&  Tileset.dGeometricError >= 0.0  &&  pdp3Eye != nullptr)
      {
         const double dDist = std::max (0.0, pdp3Eye->Distance (dp3Center) - dRadius);
         const double dSse  = Tileset.dGeometricError * dPixelPerRad / Sse_Distance (dDist, dAltitude, dRadius);

         bHide = dSse <= Sel.dSseMax;
      }

      if (!bHide)
      {
         Sel.fnContent    = fnContent;
         Sel.fnHeld       = fnHeld;
         Sel.pUser        = pUser;
         Sel.paDraw       = &aDraw;
         Visit (Sel, Tileset, Tileset.nRoot, mNode, 0);
      }
   }
}

bool SNEEZE::Tileset_B3dm (const uint8_t* pData, size_t nLen, const uint8_t*& pGlb, size_t& nGlb, DMATRIX44& mPlacement)
{
   bool   bOk = false;
   double adRtc[3] = { 0.0, 0.0, 0.0, };

   pGlb = nullptr;
   nGlb = 0;

   if (pData != nullptr  &&  nLen >= 28  &&  pData[0] == 'b'  &&  pData[1] == '3'  &&  pData[2] == 'd'  &&  pData[3] == 'm')
   {
      uint32_t nFtJson = Read_U32_Le (pData + 12);
      uint32_t nFtBin  = Read_U32_Le (pData + 16);
      uint32_t nBtJson = Read_U32_Le (pData + 20);
      uint32_t nBtBin  = Read_U32_Le (pData + 24);
      uint64_t nOff    = 28ull + static_cast<uint64_t> (nFtJson) + nFtBin + nBtJson + nBtBin;

      if (nOff <= nLen)
      {
         bOk = true;
         pGlb = pData + static_cast<size_t> (nOff);
         nGlb = nLen - static_cast<size_t> (nOff);

         if (nFtJson > 0  &&  28ull + nFtJson <= nLen)
         {
            json jFt = json::parse (pData + 28, pData + 28 + nFtJson, nullptr, false);

            if (!jFt.is_discarded ()  &&  jFt.is_object ()  &&  jFt.contains ("RTC_CENTER"))
            {
               const json& jRtc = jFt["RTC_CENTER"];

               if (jRtc.is_array ()  &&  jRtc.size () >= 3  &&  jRtc[0].is_number ()  &&  jRtc[1].is_number ()  &&  jRtc[2].is_number ())
               {
                  adRtc[0] = jRtc[0].get<double> ();
                  adRtc[1] = jRtc[1].get<double> ();
                  adRtc[2] = jRtc[2].get<double> ();
               }
               else if (jRtc.is_object ()  &&  jRtc.contains ("byteOffset")  &&  jRtc["byteOffset"].is_number ()  &&  nFtBin >= 12)
               {
                  size_t nByte = static_cast<size_t> (jRtc["byteOffset"].get<double> ());
                  size_t nBin  = 28 + static_cast<size_t> (nFtJson);

                  if (nByte + 12 <= nFtBin  &&  nBin + nByte + 12 <= nLen)
                  {
                     float afRtc[3];

                     std::memcpy (afRtc, pData + nBin + nByte, sizeof (afRtc));
                     adRtc[0] = afRtc[0];
                     adRtc[1] = afRtc[1];
                     adRtc[2] = afRtc[2];
                  }
               }
            }
         }
      }
   }

   mPlacement = DMATRIX44::Translation ({ adRtc[0], adRtc[1], adRtc[2] });

   return bOk;
}
