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

// OGC 3D Tiles, and the level-of-detail test Cesium uses for it. A tileset is
// a tree of tiles. Each tile has a bounding volume, a geometric error in
// metres, an optional content URL (a GLB, a glTF, or another tileset), and
// children.
//
// 1.0 and 1.1 are a tileset JSON document. That space is right-handed Z-up,
// the same as Sneeze. glTF content is Y-up and is converted by the glTF
// loader; the tile transform is applied outside that conversion, as Cesium
// does (tileTransform * yUpToZUp * glTF). asset.gltfUpAxis "Z" means the
// content is already Z-up, so that conversion is cancelled. The tile
// transform scales the geometric error.
//
// 2.0 (draft) is a glTF 2.1 document with the 3DTILES_tileset extension,
// .tileset.gltf or .tileset.glb. Tiles are the node tree. A local tileset is
// glTF Y-up; every tile transform is conjugated by Rx(+90) and every tile
// volume centre rotated by it, so the tree arrives in Z-up.
// Geometric error is metres and is not scaled. The tileset's own geometric
// error, on the document extension, hides the whole tree while its screen-space
// error is at or under TILESET_SSE_MAX. A geocentric tileset
// (EXT_geospatial_crs) is refused. Implicit tiling is not walked.
//
// Selection is Cesium's base traversal. A tile refines when
// geometricError * pixelsPerRadian / distance exceeds the cutoff the caller
// passes: TILESET_SSE_MAX (32, twice Cesium's maximumScreenSpaceError of 16,
// so one level coarser and about a quarter of the tiles), raised while memory
// is short (below). distance is the metres from the eye to
// the bounding volume, and at least the eye's altitude above the body when
// that altitude is given. Inside a volume the gap is 0, which would refine
// to the leaves from any height; the altitude holds the coarser tile until
// the eye is near the ground. At the ground the altitude is 0, so the leaves
// are selected. The distance is floored at 1e-7. A negative altitude leaves
// the volume distance alone. REPLACE draws
// the children once every one of them can be drawn, and only this tile until
// then, so the level on screen stays until the next one has arrived. A child
// just outside the view still loads (3DTilesRendererJS's loadSiblings),
// behind everything in view, so a turn does not uncover a missing tile. A
// replaced tile stays loaded under its children, so a child that has not
// arrived falls back one level, not to a continent-sized ancestor whose
// coarse surface can sit above the eye and show only its edges. A loaded
// finer level stays until the error falls under the cutoff times
// TILESET_SSE_HYSTERESIS. Once it has, the fine children are not drawn;
// this tile is shown when its content is loaded and is requested until
// then. ADD draws this tile as well as the children. A tile with children
// but no content refines anyway, so an empty ancestor does not hide the GLBs
// under it. A tile whose bounding sphere is outside the view frustum, or
// wholly hidden by the occluder the caller passes (a sphere inside the body,
// about the tileset origin), is skipped and asks for nothing. The horizon test
// is off while the eye is inside that sphere, and when no occluder is given.
//
// The compositor keeps at most TILESET_LOAD_MAX content files loading at
// once per tileset node (Cesium's maximumSimultaneousTileLoads), nearest
// first. Tiles in view take those slots before a sibling just outside the
// view, and a sibling load counts against the same cap, so only the nearest
// siblings start. A load the selection stops asking for runs on for
// TILESET_HOLD_KEEP_SEC, so a turn does not throw away a file half fetched.
// Loaded tiles the selection no longer draws are kept, up to
// TILESET_HOLD_SPARE per node, least recently asked let go first, so looking
// or stepping back does not reload them. Once the replacement tiles are
// drawn and the renderer has admitted them, a parent kept underneath is no
// longer asked for and joins that spare set. Spare holds are also released,
// oldest first, while the tile models this viewport holds exceed
// TILESET_MEMORY_MAX_MB.
//
// The tiles the selection asks for in a frame (drawn, loading in view, and
// parents kept under their children; replaced tiles lingering aside) are
// kept under TILESET_MEMORY_SELECT_MB, so the rest of TILESET_MEMORY_MAX_MB
// holds spares and siblings and the cap never releases a tile the view
// still needs. While they exceed it the compositor raises the cutoff by
// TILESET_SSE_RAISE a frame, up to TILESET_SSE_CEILING, and the view settles
// a level coarser; under half of it the cutoff eases back by
// TILESET_SSE_EASE toward TILESET_SSE_MAX (Cesium's memory-adjusted
// screen-space error).

#define TILESET_SSE_MAX         32.0
#define TILESET_SSE_CEILING     256.0
#define TILESET_SSE_RAISE       1.05
#define TILESET_SSE_EASE        0.98
#define TILESET_MEMORY_SELECT_MB 384
// Added to an out-of-view sibling's priority so it loads after every tile in view.
#define TILESET_SIBLING_PRIORITY 1.0e15
#define TILESET_SSE_HYSTERESIS  0.5
#define TILESET_LOAD_MAX        20
#define TILESET_HOLD_KEEP_SEC   5
#define TILESET_HOLD_SPARE      2048
#define TILESET_MEMORY_MAX_MB   512
// Frames a replaced tile stays drawn while the renderer admits the tiles that
// replace it (a few new meshes a frame). It is lowered towards the tileset
// origin by a fraction of its own radius, between TILESET_LINGER_DROP_MIN_M
// and TILESET_LINGER_DROP_MAX_M, so the new tile covers it without the two
// surfaces fighting. While a tile the selection draws is not yet on screen
// (another fabric's upload can hold the renderer's queue for seconds), it
// stays up to TILESET_LINGER_STREAM_FRAMES instead, so the ground does not
// open while its replacement waits. A replaced tile that never reached the
// screen does not linger.
#define TILESET_LINGER_FRAMES      32
#define TILESET_LINGER_STREAM_FRAMES 1800
// Frames a newly selected tile holds back refinement past it while the
// renderer has not shown it (see fnShown), in case some draw of it never is.
#define TILESET_SHOW_WAIT_FRAMES   240
// Tiles a new or moved cut is clipped into per frame, counting only tiles it
// touches. The rest keep their current draw until their turn, so a cut does
// not stall a frame re-clipping and re-uploading every tile at once.
#define TILESET_CUT_PER_FRAME      4
#define TILESET_LINGER_DROP_FRAC   0.001
#define TILESET_LINGER_DROP_MIN_M  0.15
#define TILESET_LINGER_DROP_MAX_M  1.5
// The horizon occluder is this fraction of the body's smallest semi-axis, so
// terrain below the ellipsoid still lies outside it.
#define TILESET_OCCLUDER_MARGIN    0.99

namespace SNEEZE
{
   // One tile. mTransform is the tile's own matrix (column-major, Z-up),
   // relative to its parent. The bounding volume is in the tile's local frame
   // before that matrix, except a region, which is already an ECEF sphere
   // (bAbsolute) and is placed only by the caller's node matrix.
   struct TILE
   {
      ECLIPS3::DMATRIX44       mTransform       = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0, } };
      ECLIPS3::DPOINT3         dp3Center        = { 0.0, 0.0, 0.0, };
      ECLIPS3::DMATRIX33       dm33Axis         = { { 0.0, 0.0, 0.0,  0.0, 0.0, 0.0,  0.0, 0.0, 0.0, } }; // box half-axes as columns, local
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
      int               nRoot            = -1;
      bool              bContentZUp      = false;   // asset.gltfUpAxis "Z"
      bool              bImplicit        = false;   // a tile uses implicit tiling, which is not walked
      bool              bError_Metres    = false;   // 2.0: geometric error is not scaled by the tile transform
      double            dGeometricError  = -1.0;    // 2.0 tileset error, metres; < 0 when the document has none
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

   // Reads a 1.0 or 1.1 tileset JSON document, or a 2.0 tileset glTF (JSON or
   // GLB). Content URIs are resolved against sBaseUrl. On anything but OK,
   // Tileset is left empty. NOT means the bytes are some other document.
   eTILESET_PARSE Tileset_Load (const uint8_t* pData, size_t nLen, const std::string& sBaseUrl, TILESET& Tileset, std::string& sError);

   // World-space bounding sphere of a tile volume after mToWorld. For a region
   // tile the caller passes the node matrix only; for a box or sphere, the
   // accumulated tile transform.
   void Tileset_Volume (const TILE& Tile, const ECLIPS3::DMATRIX44& mToWorld, ECLIPS3::DPOINT3& dp3Center, double& dRadius);

   // One model to draw. mWorld is the accumulated tile transform in the same
   // space as the mNode passed to Tileset_Select. bContentZUp cancels the
   // glTF loader's Y-up conversion for that model.
   struct TILESET_DRAW
   {
      ECLIPS3::DMATRIX44 mWorld;
      std::string        sUrl;
      bool               bContentZUp = false;
   };

   // View frustum planes in the same space as mNode: a point p is inside a
   // plane when adPlane[0..2] . p + adPlane[3] >= 0, with a unit normal.
   struct TILESET_FRUSTUM
   {
      double adPlane[6][4];
      int    nPlane = 0;
   };

   // fnContent is asked for every content URL the traversal wants, and may
   // start a load. dPriority is the eye's distance in metres to the tile's
   // bounding volume (0 inside); a lower value is wanted sooner. ppTileset
   // receives the nested tileset when the result is TILESET. pdp3Eye is the
   // eye in the same space as mNode. Appends to aDraw. When pdReach is not
   // null, writes the root volume's distance from the origin (centre length
   // plus radius), for the far plane.
   typedef eTILESET_CONTENT (*FN_TILESET_CONTENT) (const std::string& sUrl, double dPriority, const TILESET** ppTileset, void* pUser);
   typedef bool             (*FN_TILESET_HELD)    (const std::string& sUrl, void* pUser);

   // fnHeld reports a content URL that is already a loaded model. It may be
   // null. It does not start a load; it only keeps a loaded finer level from
   // being dropped at the threshold. dSseMax is the screen-space error a tile
   // refines past (TILESET_SSE_MAX, or more while memory is short).
   // pFrustum may be null (nothing culled). dOccluder is the radius, in the same metres as mNode, of a sphere about
   // the tileset origin that lies wholly inside the body the tileset covers (0
   // when unknown: no horizon test). It must not exceed the body's smallest
   // semi-axis, or tiles the eye can see would be skipped. dAltitude is the
   // eye's height above that body's surface, in the same metres (negative when
   // unknown). It floors the screen-space distance, and is 0 on the ground.
   // bKeepReplaced asks for a replaced parent while its children are drawn, so
   // a child that has not arrived can fall back to it. Pass false once those
   // children have been admitted.
   // fnShown reports false for a content URL that was drawn and is not yet on
   // screen. A replacing tile so reported is not refined past until it is, so
   // what stands in for the level still on its way is the level just above it,
   // never an older and much coarser one. It may be null.
   void Tileset_Select (const TILESET& Tileset, const ECLIPS3::DMATRIX44& mNode, const ECLIPS3::DPOINT3* pdp3Eye, double dPixelPerRad, double dSseMax, double dOccluder, double dAltitude, const TILESET_FRUSTUM* pFrustum, FN_TILESET_CONTENT fnContent, FN_TILESET_HELD fnHeld, FN_TILESET_HELD fnShown, void* pUser, std::vector<TILESET_DRAW>& aDraw, double* pdReach, bool bKeepReplaced);

   // Splits a b3dm payload (3D Tiles batched model: header, feature table,
   // batch table, then a GLB). pGlb points into pData. mPlacement is the
   // translation by RTC_CENTER (identity without one). RTC_CENTER is in the
   // tile's Z-up space, applied after the glTF's Y-up to Z-up conversion, so
   // it is passed to the glTF loader as the placement unchanged. Returns
   // false unless the magic is b3dm and the header fits.
   bool Tileset_B3dm (const uint8_t* pData, size_t nLen, const uint8_t*& pGlb, size_t& nGlb, ECLIPS3::DMATRIX44& mPlacement);
}

#endif // SNEEZE_TILESET_H
