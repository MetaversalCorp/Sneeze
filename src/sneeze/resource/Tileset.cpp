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
using json = nlohmann::json;

static uint32_t Read_U32_Le (const uint8_t* pData)
{
   return (uint32_t) pData[0] | ((uint32_t) pData[1] << 8) | ((uint32_t) pData[2] << 16) | ((uint32_t) pData[3] << 24);
}

static MAT4 Mat4_Multiply (const MAT4& a, const MAT4& b)
{
   MAT4 c = {};

   for (int j = 0; j < 4; j++)
   {
      for (int i = 0; i < 4; i++)
      {
         double dSum = 0.0;
         for (int k = 0; k < 4; k++)
            dSum += a.d[k * 4 + i] * b.d[j * 4 + k];
         c.d[j * 4 + i] = dSum;
      }
   }

   return c;
}

static void Mat4_Point (const MAT4& m, const double adIn[3], double adOut[3])
{
   adOut[0] = m.d[0] * adIn[0] + m.d[4] * adIn[1] + m.d[8]  * adIn[2] + m.d[12];
   adOut[1] = m.d[1] * adIn[0] + m.d[5] * adIn[1] + m.d[9]  * adIn[2] + m.d[13];
   adOut[2] = m.d[2] * adIn[0] + m.d[6] * adIn[1] + m.d[10] * adIn[2] + m.d[14];
}

static double Mat4_MaxScale (const MAT4& m)
{
   double d0 = std::sqrt (m.d[0] * m.d[0] + m.d[1] * m.d[1] + m.d[2] * m.d[2]);
   double d1 = std::sqrt (m.d[4] * m.d[4] + m.d[5] * m.d[5] + m.d[6] * m.d[6]);
   double d2 = std::sqrt (m.d[8] * m.d[8] + m.d[9] * m.d[9] + m.d[10] * m.d[10]);
   double dMax = d0;

   if (d1 > dMax)
      dMax = d1;
   if (d2 > dMax)
      dMax = d2;

   return dMax;
}

static double Vec_Distance (const double adA[3], const double adB[3])
{
   double dX = adA[0] - adB[0];
   double dY = adA[1] - adB[1];
   double dZ = adA[2] - adB[2];

   return std::sqrt (dX * dX + dY * dY + dZ * dZ);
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
static bool Region_Sphere (const double adRegion[6], double adCenter[3], double& dRadius)
{
   const double dA  = 6378137.0;
   const double dF  = 1.0 / 298.257223563;
   const double dE2 = dF * (2.0 - dF);
   double       dWest = adRegion[0];
   double       dEast = adRegion[2];
   bool         bOk   = std::isfinite (dWest)  &&  std::isfinite (dEast)  &&  std::isfinite (adRegion[1])  &&  std::isfinite (adRegion[3]);

   if (bOk  &&  dEast < dWest)
      dEast += TWO_PI;

   double adSum[3] = { 0.0, 0.0, 0.0, };
   int    nSample  = 0;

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
            double dLon = dWest + (dEast - dWest) * (static_cast<double> (nLon) / 4.0);
            double adEcef[3];

            adEcef[0] = (dN + dHeight) * dCos * std::cos (dLon);
            adEcef[1] = (dN + dHeight) * dCos * std::sin (dLon);
            adEcef[2] = (dN * (1.0 - dE2) + dHeight) * dSin;
            adSum[0] += adEcef[0];
            adSum[1] += adEcef[1];
            adSum[2] += adEcef[2];
            nSample++;
         }
      }
   }

   if (bOk  &&  nSample > 0)
   {
      adCenter[0] = adSum[0] / static_cast<double> (nSample);
      adCenter[1] = adSum[1] / static_cast<double> (nSample);
      adCenter[2] = adSum[2] / static_cast<double> (nSample);
      dRadius = 0.0;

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
               double dLon = dWest + (dEast - dWest) * (static_cast<double> (nLon) / 4.0);
               double adEcef[3];
               double dDist;

               adEcef[0] = (dN + dHeight) * dCos * std::cos (dLon);
               adEcef[1] = (dN + dHeight) * dCos * std::sin (dLon);
               adEcef[2] = (dN * (1.0 - dE2) + dHeight) * dSin;
               dDist = Vec_Distance (adEcef, adCenter);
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
         aContent.push_back (UrlResolve::Resolve (sBase, sUri));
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
               Tile.mTransform.d[i] = adM[i];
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
            Tile.bBox = true;
            Tile.adCenter[0] = adBox[0];
            Tile.adCenter[1] = adBox[1];
            Tile.adCenter[2] = adBox[2];
            for (int i = 0; i < 9; i++)
               Tile.adAxis[i] = adBox[3 + i];
         }
         else if (Json_Doubles (jVolume.contains ("sphere") ? jVolume["sphere"] : json (), 4, adSphere))
         {
            Tile.adCenter[0] = adSphere[0];
            Tile.adCenter[1] = adSphere[1];
            Tile.adCenter[2] = adSphere[2];
            Tile.dRadius = adSphere[3];
         }
         else if (Json_Doubles (jVolume.contains ("region") ? jVolume["region"] : json (), 6, adRegion))
         {
            double adCenter[3];
            double dRadius = 0.0;

            if (Region_Sphere (adRegion, adCenter, dRadius))
            {
               Tile.bAbsolute = true;
               Tile.adCenter[0] = adCenter[0];
               Tile.adCenter[1] = adCenter[1];
               Tile.adCenter[2] = adCenter[2];
               Tile.dRadius = dRadius;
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

void SNEEZE::Tileset_Volume (const TILE& Tile, const MAT4& mToWorld, double adCenter[3], double& dRadius)
{
   if (Tile.bBox)
   {
      double adSum[3] = { 0.0, 0.0, 0.0, };
      double adCorner[8][3];
      int    nCorner = 0;

      for (int nX = 0; nX < 2; nX++)
      {
         for (int nY = 0; nY < 2; nY++)
         {
            for (int nZ = 0; nZ < 2; nZ++)
            {
               double dX = (nX == 0) ? -1.0 : 1.0;
               double dY = (nY == 0) ? -1.0 : 1.0;
               double dZ = (nZ == 0) ? -1.0 : 1.0;
               double adLocal[3];

               adLocal[0] = Tile.adCenter[0] + dX * Tile.adAxis[0] + dY * Tile.adAxis[3] + dZ * Tile.adAxis[6];
               adLocal[1] = Tile.adCenter[1] + dX * Tile.adAxis[1] + dY * Tile.adAxis[4] + dZ * Tile.adAxis[7];
               adLocal[2] = Tile.adCenter[2] + dX * Tile.adAxis[2] + dY * Tile.adAxis[5] + dZ * Tile.adAxis[8];
               Mat4_Point (mToWorld, adLocal, adCorner[nCorner]);
               adSum[0] += adCorner[nCorner][0];
               adSum[1] += adCorner[nCorner][1];
               adSum[2] += adCorner[nCorner][2];
               nCorner++;
            }
         }
      }

      adCenter[0] = adSum[0] / 8.0;
      adCenter[1] = adSum[1] / 8.0;
      adCenter[2] = adSum[2] / 8.0;
      dRadius = 0.0;
      for (int i = 0; i < 8; i++)
      {
         double dDist = Vec_Distance (adCorner[i], adCenter);
         if (dDist > dRadius)
            dRadius = dDist;
      }
   }
   else
   {
      Mat4_Point (mToWorld, Tile.adCenter, adCenter);
      dRadius = Tile.dRadius * Mat4_MaxScale (mToWorld);
      if (dRadius < 0.0)
         dRadius = 0.0;
   }
}

namespace
{
   struct SELECT
   {
      const double*                                                adEye;
      double                                                       dPixelPerRad;
      const MAT4*                                                  pmNode;
      const TILESET_FRUSTUM*                                       pFrustum;
      FN_TILESET_CONTENT                                           fnContent;
      FN_TILESET_HELD                                              fnHeld;
      void*                                                        pUser;
      std::vector<TILESET_DRAW>*                                   paDraw;
      std::unordered_map<const TILESET*, std::vector<int8_t>>      mapHeld;    // Tree_Held per tile this frame: -1 unknown, 0, 1
   };

   static bool Visit (SELECT& Sel, const TILESET& Tileset, int nTile, const MAT4& mParent, int nDepth);

   static bool Sphere_Outside (const TILESET_FRUSTUM* pFrustum, const double adCenter[3], double dRadius)
   {
      bool bOutside = false;

      for (int i = 0; pFrustum != nullptr  &&  i < pFrustum->nPlane  &&  i < 6; i++)
      {
         const double* adPlane = pFrustum->adPlane[i];

         if (adPlane[0] * adCenter[0] + adPlane[1] * adCenter[1] + adPlane[2] * adCenter[2] + adPlane[3] < -dRadius)
            bOutside = true;
      }

      return bOutside;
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

   static bool Draw (SELECT& Sel, const TILESET& Tileset, int nTile, const MAT4& mLocal, double dPriority, int nDepth)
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
            Sel.paDraw->push_back (Draw);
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
   // that draws in its place is never on screen together with part of it.
   static bool Refine (SELECT& Sel, const TILESET& Tileset, int nTile, const MAT4& mLocal, double dSse, double dDist, size_t nMark, int nDepth)
   {
      bool        bResult = true;
      const TILE& Tile    = Tileset.aTile[static_cast<size_t> (nTile)];
      bool        bFine   = false;
      double      dCut    = TILESET_SSE_MAX;
      bool        bRefine;

      for (int nChild : Tile.aChild)
      {
         if (!bFine  &&  Tree_Held (Sel, Tileset, nChild))
            bFine = true;
      }

      if (bFine)
         dCut = TILESET_SSE_MAX * TILESET_SSE_HYSTERESIS;

      // A tile that has nothing of its own still steps into its children,
      // otherwise an empty root would hide every GLB under it.
      bRefine = !Tile.aChild.empty ()  &&  (dSse > dCut  ||  Tile.aContent.empty ());

      if (bRefine  &&  Tile.bAdditive)
      {
         bool bSelf = true;
         bool bChildren = true;

         if (!Tile.aContent.empty ())
            bSelf = Draw (Sel, Tileset, nTile, mLocal, dDist, nDepth);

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

         // Ask for this tile's own model only if a child is not ready.
         // Asking for it while the children are drawn would keep it loaded
         // for nothing.
         for (int nChild : Tile.aChild)
         {
            if (!Visit (Sel, Tileset, nChild, mLocal, nDepth + 1))
               bChildren = false;
         }

         // REPLACE: the children are drawn only when all of them can be,
         // otherwise this tile is drawn alone.
         if (!bChildren)
         {
            Sel.paDraw->erase (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nMark), Sel.paDraw->end ());

            if (!Tile.aContent.empty ())
               bResult = Draw (Sel, Tileset, nTile, mLocal, dDist, nDepth);
            else
               bResult = false;
         }
      }
      else if (Tile.aContent.empty ())
         bResult = Tile.aChild.empty ();
      else
      {
         bResult = Draw (Sel, Tileset, nTile, mLocal, dDist, nDepth);

         // The coarser model is let go while the finer one is drawn. Keep
         // drawing the finer one until the coarser one is back, instead of
         // a blank frame while it reloads.
         if (!bResult  &&  bFine)
         {
            bool bChildren = true;

            Sel.paDraw->erase (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nMark), Sel.paDraw->end ());

            for (int nChild : Tile.aChild)
            {
               if (!Visit (Sel, Tileset, nChild, mLocal, nDepth + 1))
                  bChildren = false;
            }

            bResult = bChildren;
         }
      }

      return bResult;
   }

   // A tile outside the view counts as drawn: it asks for nothing, and its
   // parent may still refine to the children that are in view.
   static bool Visit (SELECT& Sel, const TILESET& Tileset, int nTile, const MAT4& mParent, int nDepth)
   {
      bool   bResult = true;
      size_t nMark   = Sel.paDraw->size ();

      if (nDepth <= 64  &&  nTile >= 0  &&  nTile < static_cast<int> (Tileset.aTile.size ()))
      {
         const TILE& Tile    = Tileset.aTile[static_cast<size_t> (nTile)];
         MAT4        mLocal  = Mat4_Multiply (mParent, Tile.mTransform);
         MAT4        mVolume = Tile.bAbsolute ? *Sel.pmNode : mLocal;
         double      adCenter[3];
         double      dRadius = 0.0;
         double      dError;
         double      dDist   = 0.0;
         double      dSse    = 0.0;

         Tileset_Volume (Tile, mVolume, adCenter, dRadius);
         if (Sel.adEye != nullptr)
            dDist = std::max (0.0, Vec_Distance (Sel.adEye, adCenter) - dRadius);

         dError = Tile.dGeometricError * Mat4_MaxScale (mVolume);
         if (dError > 0.0  &&  Sel.adEye != nullptr)
            dSse = dError * Sel.dPixelPerRad / std::max (dDist, 1.0e-7);

         if (!Sphere_Outside (Sel.pFrustum, adCenter, dRadius))
            bResult = Refine (Sel, Tileset, nTile, mLocal, dSse, dDist, nMark, nDepth);
      }

      if (!bResult)
         Sel.paDraw->erase (Sel.paDraw->begin () + static_cast<std::ptrdiff_t> (nMark), Sel.paDraw->end ());

      return bResult;
   }
}

eTILESET_PARSE SNEEZE::Tileset_Load (const uint8_t* pData, size_t nLen, const std::string& sBaseUrl, TILESET& Tileset, std::string& sError)
{
   eTILESET_PARSE eResult = kTILESET_PARSE_NOT;

   Tileset = TILESET ();
   sError.clear ();

   if (pData != nullptr  &&  nLen > 0)
   {
      const uint8_t* pByte = pData;
      size_t         nByte = nLen;

      if (nByte >= 3  &&  pByte[0] == 0xEF  &&  pByte[1] == 0xBB  &&  pByte[2] == 0xBF)
      {
         pByte += 3;
         nByte -= 3;
      }

      json jDoc = json::parse (pByte, pByte + nByte, nullptr, false);

      if (!jDoc.is_discarded ()  &&  jDoc.is_object ()  &&  jDoc.contains ("root")  &&  jDoc["root"].is_object ()  &&  jDoc["root"].contains ("boundingVolume")  &&  jDoc["root"]["boundingVolume"].is_object ())
      {
         eResult = kTILESET_PARSE_ERROR;

         try
         {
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
         catch (const std::exception& Ex)
         {
            sError = Ex.what ();
            Tileset = TILESET ();
         }
         catch (...)
         {
            sError = "tileset parse failed";
            Tileset = TILESET ();
         }
      }
   }

   return eResult;
}

void SNEEZE::Tileset_Select (const TILESET& Tileset, const MAT4& mNode, const double adEye[3], double dPixelPerRad, const TILESET_FRUSTUM* pFrustum, FN_TILESET_CONTENT fnContent, FN_TILESET_HELD fnHeld, void* pUser, std::vector<TILESET_DRAW>& aDraw, double* pdReach)
{
   if (pdReach)
      *pdReach = 0.0;

   if (Tileset.nRoot >= 0  &&  Tileset.nRoot < static_cast<int> (Tileset.aTile.size ()))
   {
      const TILE& Root = Tileset.aTile[static_cast<size_t> (Tileset.nRoot)];
      MAT4        mRoot = Mat4_Multiply (mNode, Root.mTransform);
      MAT4        mVolume = Root.bAbsolute ? mNode : mRoot;
      double      adCenter[3];
      double      dRadius = 0.0;
      SELECT      Sel;

      Tileset_Volume (Root, mVolume, adCenter, dRadius);
      if (pdReach)
         *pdReach = std::sqrt (adCenter[0] * adCenter[0] + adCenter[1] * adCenter[1] + adCenter[2] * adCenter[2]) + dRadius;

      Sel.adEye        = adEye;
      Sel.dPixelPerRad = dPixelPerRad;
      Sel.pmNode       = &mNode;
      Sel.pFrustum     = pFrustum;
      Sel.fnContent    = fnContent;
      Sel.fnHeld       = fnHeld;
      Sel.pUser        = pUser;
      Sel.paDraw       = &aDraw;
      Visit (Sel, Tileset, Tileset.nRoot, mNode, 0);
   }
}

bool SNEEZE::Tileset_B3dm (const uint8_t* pData, size_t nLen, const uint8_t*& pGlb, size_t& nGlb, MAT4& mPlacement)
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

   mPlacement = TILE ().mTransform;
   mPlacement.d[12] = adRtc[0];
   mPlacement.d[13] = adRtc[1];
   mPlacement.d[14] = adRtc[2];

   return bOk;
}
