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

#ifndef SNEEZE_SCENE_RMCOBJECT_H
#define SNEEZE_SCENE_RMCOBJECT_H

#include "Scene.h"

// Helpers that produce an RMCOBJECT -- the flat wire form of a SOM node (any
// class: root, celestial, terrestrial, physical, panel, light). RMCOBJECT and
// nlohmann::json are supplied by the umbrella <Sneeze.h> (force-included ahead
// of every translation unit via the precompiled header).

namespace SNEEZE
{
   // Zero-clears an RMCOBJECT and seeds an identity transform (unit scale,
   // identity quaternion). A plain zero-fill leaves a degenerate transform, and
   // under universal TRS a zero-scale ancestor collapses every descendant to the
   // origin, so synthetic nodes start from identity just like the JSON decoder.
   void MO_Init (RMAP::MAP::MAP_OBJECT* pMap_Object, bool bZeroMemory);

   // Copies UTF-8 text into a node's fixed 48-unit UTF-16 name. Code points
   // outside the BMP and malformed bytes become U+FFFD; the name is cut to 47
   // units and always NUL-terminated.
   void Name_Set (RMAP::MAP::MAP_OBJECT_NAME& Name, const std::string& sName);

   // One extra resource next to Resource.sReference (e.g. sKey "vrma").
   // Not a wire field -- the POD cannot grow an unbounded string table.
   struct RESOURCE_SUPPLEMENT
   {
      std::string sKey;
      std::string sReference;
   };

   // Panel controls, laid over the 32-byte MAP_OBJECT_PROPERTIES region.
   // Map's union names celestial / light / terrestrial members; a panel node
   // uses these bytes instead. Zero is the engine default for every field.
   // Automatic texture size (nWidth or nHeight 0) is aspect-correct at
   // PANEL_TEX_REF_H on the unset axis, capped at PANEL_TEX_MAX.
   static constexpr int PANEL_TEX_REF_H   = 512;
   static constexpr int PANEL_TEX_MAX     = 4096;
   static constexpr int PANEL_DENSITY_MAX = 4;

   struct PANEL_PROPERTIES
   {
      enum eBILLBOARD : uint8_t
      {
         kWORLD  = 0,   // upright along the current up, turned to the eye
         kCAMERA = 1,   // face the eye, roll to the camera's screen up
         kOFF    = 2,   // honor the node's world rotation
      };

      enum eFILTER : uint8_t
      {
         kMIPMAP  = 0,   // linear across a mip chain; stable when drawn smaller than the raster
         kNEAREST = 1,   // no filtering; texel-exact up close, aliases when small
         kLINEAR  = 2,   // linear on one level; sharp at about 1:1, shimmers when small
      };

      uint16_t nWidth;        // raster width in CSS pixels; 0 = automatic
      uint16_t nHeight;       // raster height in CSS pixels; 0 = automatic
      uint8_t  bReserved;     // unused; holds the fields below at their byte offsets
      uint8_t  bBillboard;    // eBILLBOARD
      uint8_t  bDensity;      // 0 or 1 = 1x; 2..PANEL_DENSITY_MAX supersamples and sets the dp ratio
      uint8_t  bFilter;       // eFILTER
      uint8_t  abReserved[24];
   };

   static_assert (sizeof (PANEL_PROPERTIES) == 32, "panel properties must fill the 32-byte map-object properties region");

   // Node types by name (SneezeDoc spec/msf-node-tree.md section 4).
   // Node_Type_Name gives the sType of a class and Map type number: "" for a
   // physical object or a number with no name. Node_Type is the reverse: false
   // for a name not listed, which is a physical object.
   const char* Node_Type_Name    (uint16_t wClass, uint8_t bType);
   bool        Node_Type         (const std::string& sType, uint16_t& wClass, uint8_t& bType);

   // The subtype of a celestial surface or a terrestrial mantle (section 4.4):
   // the kind of coordinates its subsurfaces follow, a hint they need not
   // keep. A cylindrical or geodetic mantle's bound is its body's semi-axes.
   enum eSUBTYPE_COORD : uint8_t
   {
      kSUBTYPE_COORD_NUL         = 0,   // no shape declared
      kSUBTYPE_COORD_CARTESIAN   = 1,
      kSUBTYPE_COORD_CYLINDRICAL = 2,
      kSUBTYPE_COORD_GEODETIC    = 3,   // an ellipsoid
   };

   // A type's subtypes by name (section 4.4): "" for a number with no name.
   const char* Node_Subtype_Name (uint16_t wClass, uint8_t bType, uint8_t bSubtype);
   bool        Node_Subtype      (uint16_t wClass, uint8_t bType, const std::string& sSubtype, uint8_t& bSubtype);

   // A body sits at its system's centre; its Transform.Position is its tilt's
   // angular velocity.
   bool        Node_IsBody       (uint16_t wClass, uint8_t bType);

   // May sit inside a node of the same type, whose subtype is then its nesting
   // depth (section 4.3).
   bool        Node_IsNestable   (uint16_t wClass, uint8_t bType);

   // Fills a wire RMCOBJECT from one node object of a fabric's JSON node tree
   // (section 3). The "aChild" array is the caller's responsibility -- it is
   // not part of the flat wire object. wClass_Parent and Type_Parent are the
   // parent's (wClass 0 for a top node), for the nesting depth. Omitted
   // transform fields decode to identity. Optional Resource.aSupplementary
   // pairs are written to aSupplementary (cleared first); they never enter the
   // POD.
   void MOCelestial_FromJson (const nlohmann::json& j, uint16_t wClass_Parent, const RMAP::MAP::MAP_OBJECT_TYPE& Type_Parent, uint16_t& wClass, uint64_t& twObjectIx, RMAP::MAP::MAP_OBJECT_POD& Map_Object_Pod, std::vector<RESOURCE_SUPPLEMENT>& aSupplementary);

   // Reads an optional Cut block. True when the outer ring has at least three
   // points and dMax is above dMin. A missing or invalid block leaves Cut.bCut false.
   bool Cut_FromJson (const nlohmann::json& j, NODE_CUT& Cut);
}

#endif // SNEEZE_SCENE_RMCOBJECT_H
