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

#ifndef SNEEZE_TILESET_H
#define SNEEZE_TILESET_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Types.h"

// OGC 3D Tiles (1.0 / 1.1) tileset JSON, and the level-of-detail test Cesium
// uses for it. A tileset is a tree of tiles. Each tile has a bounding volume,
// a geometric error in metres, an optional content URL (a GLB, or another
// tileset JSON), and children. 3D Tiles space is right-handed Z-up, the same
// as Sneeze. glTF content is Y-up and is converted by the glTF loader; the
// tile transform is applied outside that conversion, as Cesium does
// (tileTransform * yUpToZUp * glTF). asset.gltfUpAxis "Z" means the content
// is already Z-up, so that conversion is cancelled.
//
// Selection is Cesium's base traversal. A tile refines when
// geometricError * pixelsPerRadian / distance exceeds TILESET_SSE_MAX (16,
// Cesium's maximumScreenSpaceError). distance is the metres from the eye to
// the bounding volume, floored at 1e-7 when the eye is inside. REPLACE draws
// the children once they can be drawn, and this tile until then. A loaded
// finer level stays until the error falls under TILESET_SSE_MAX times
// TILESET_SSE_HYSTERESIS, and stays on screen until the coarser model is
// back. ADD draws this tile as well as the children. A tile with children
// but no content
// refines anyway, so an empty ancestor does not hide the GLBs under it.
// The compositor starts at most TILESET_LOAD_MAX new content files per
// tileset node per frame (Cesium's maximumSimultaneousTileLoads).

#define TILESET_SSE_MAX         16.0
#define TILESET_SSE_HYSTERESIS  0.5
#define TILESET_LOAD_MAX        20

namespace SNEEZE
{
   // One tile. mTransform is the tile's own matrix (column-major, Z-up),
   // relative to its parent. The bounding volume is in the tile's local frame
   // before that matrix, except a region, which is already an ECEF sphere
   // (bAbsolute) and is placed only by the caller's node matrix.
   struct TILE
   {
      MAT4                     mTransform       = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0, } };
      double                   adCenter[3]      = { 0.0, 0.0, 0.0, };
      double                   adAxis[9]        = { 0.0, 0.0, 0.0,  0.0, 0.0, 0.0,  0.0, 0.0, 0.0, }; // box half-axes, local
      double                   dRadius          = 0.0;     // sphere radius, local; 0 when bBox
      double                   dGeometricError  = 0.0;     // metres, local
      bool                     bBox             = false;
      bool                     bAbsolute        = false;   // region: ECEF sphere, not transformed by the tile chain
      bool                     bAdditive        = false;   // refine ADD; otherwise REPLACE
      std::vector<std::string> aContent;                   // resolved URLs
      std::vector<int>         aChild;                     // indices into TILESET::aTile
   };

   struct TILESET
   {
      std::vector<TILE> aTile;
      int               nRoot        = -1;
      bool              bContentZUp  = false;   // asset.gltfUpAxis "Z"
      bool              bImplicit    = false;   // a tile carries implicitTiling, which is not walked
   };

   enum eTILESET_PARSE
   {
      kTILESET_PARSE_NOT   = 0,                 // not a tileset; the caller should try another reader
      kTILESET_PARSE_OK    = 1,
      kTILESET_PARSE_ERROR = 2,                 // a tileset, but it could not be read
   };

   // What a content URL has become. PENDING is not ready yet. OTHER is ready
   // and is neither a model nor a tileset (a texture, or a failed file).
   enum eTILESET_CONTENT
   {
      kTILESET_CONTENT_PENDING = 0,
      kTILESET_CONTENT_MODEL   = 1,
      kTILESET_CONTENT_TILESET = 2,
      kTILESET_CONTENT_OTHER   = 3,
   };

   // Reads a tileset JSON document. Content URIs are resolved against sBaseUrl.
   // On anything but OK, Tileset is left empty.
   eTILESET_PARSE Tileset_Load (const uint8_t* pData, size_t nLen, const std::string& sBaseUrl, TILESET& Tileset, std::string& sError);

   // World-space bounding sphere of a tile volume after mToWorld. For a region
   // tile the caller passes the node matrix only; for a box or sphere, the
   // accumulated tile transform.
   void Tileset_Volume (const TILE& Tile, const MAT4& mToWorld, double adCenter[3], double& dRadius);

   // One model to draw. mWorld is the accumulated tile transform in the same
   // space as the mNode passed to Tileset_Select. bContentZUp cancels the
   // glTF loader's Y-up conversion for that model.
   struct TILESET_DRAW
   {
      MAT4        mWorld;
      std::string sUrl;
      bool        bContentZUp = false;
   };

   // fnContent is asked for every content URL the traversal wants, and may
   // start a load. ppTileset receives the nested tileset when the result is
   // TILESET. fnRelease drops a URL that was only a fallback and is no longer
   // drawn; it may be null. adEye is the eye in the same space as mNode.
   // Appends to aDraw. When pdReach is not null, writes the root volume's
   // distance from the origin (centre length plus radius), for the far plane.
   typedef eTILESET_CONTENT (*FN_TILESET_CONTENT) (const std::string& sUrl, const TILESET** ppTileset, void* pUser);
   typedef void             (*FN_TILESET_RELEASE) (const std::string& sUrl, void* pUser);
   typedef bool             (*FN_TILESET_HELD)    (const std::string& sUrl, void* pUser);

   // fnHeld reports a content URL that is already a loaded model. It may be
   // null. It does not start a load; it only keeps a loaded finer level from
   // being dropped at the threshold.
   void Tileset_Select (const TILESET& Tileset, const MAT4& mNode, const double adEye[3], double dPixelPerRad, FN_TILESET_CONTENT fnContent, FN_TILESET_RELEASE fnRelease, FN_TILESET_HELD fnHeld, void* pUser, std::vector<TILESET_DRAW>& aDraw, double* pdReach);

   // Splits a b3dm payload (3D Tiles batched model: header, feature table,
   // batch table, then a GLB). pGlb points into pData. mPlacement is the
   // translation by RTC_CENTER (identity without one). RTC_CENTER is in the
   // tile's Z-up space, applied after the glTF's Y-up to Z-up conversion, so
   // it is passed to the glTF loader as the placement unchanged. Returns
   // false unless the magic is b3dm and the header fits.
   bool Tileset_B3dm (const uint8_t* pData, size_t nLen, const uint8_t*& pGlb, size_t& nGlb, MAT4& mPlacement);
}

#endif // SNEEZE_TILESET_H
