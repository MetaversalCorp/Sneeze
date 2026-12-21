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

#include "RmcObject.h"

#include <cmath>

// JSON keys of a node in a fabric's node tree (SneezeDoc
// spec/msf-node-tree.md section 3). Keys that share a spelling across
// different contexts (fBrightness on a light and on a celestial node) are kept
// as separate constants so each can change independently. The structural
// "aChild" key is not here -- it is not a wire field, so it lives with the
// branch walker that recurses the tree.
#define NODE_KEY_TYPE                         "sType"
#define NODE_KEY_SUBTYPE                      "sSubtype"
#define NODE_KEY_OBJECTIX                     "twObjectIx"
#define NODE_KEY_NAME                         "wsName"
#define NODE_KEY_FICTION                      "bFiction"
#define NODE_KEY_ATTACHMENT                   "sAttachment"
#define NODE_KEY_RESOURCE                     "Resource"
#define NODE_KEY_RESOURCE_HANDLE              "qwResource"
#define NODE_KEY_RESOURCE_NAME                "sName"
#define NODE_KEY_RESOURCE_REFERENCE           "sReference"
#define NODE_KEY_RESOURCE_SUPPLEMENTARY       "aSupplementary"
#define NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY   "sKey"
#define NODE_KEY_POSITION                     "dp3Position"
#define NODE_KEY_ROTATION                     "dq4Rotation"
#define NODE_KEY_SCALE                        "dd3Scale"
#define NODE_KEY_BOUND                        "dd3Bound"
#define NODE_KEY_ORBIT                        "Orbit"
#define NODE_KEY_ORBIT_A                      "dA"
#define NODE_KEY_ORBIT_B                      "dB"
#define NODE_KEY_ORBIT_PERIOD                 "dttxPeriod"
#define NODE_KEY_ORBIT_ORIGIN                 "dttxOrigin"
#define NODE_KEY_ORBIT_PRECESSION             "d3Precession"
#define NODE_KEY_ORBIT_AXIS                   "dv3Axis"
#define NODE_KEY_SPIN                         "Spin"
#define NODE_KEY_SPIN_PERIOD                  "dttxPeriod"
#define NODE_KEY_SPIN_ORIGIN                  "dttxOrigin"
#define NODE_KEY_PRECESSION                   "dv3Precession"
#define NODE_KEY_RING                         "Ring"
#define NODE_KEY_CUT                          "Cut"
#define NODE_KEY_CUT_RING                     "aRing"
#define NODE_KEY_CUT_RING_INNER               "aRing_Inner"
#define NODE_KEY_CUT_MIN                      "dMin"
#define NODE_KEY_CUT_MAX                      "dMax"
#define NODE_KEY_RING_INNER                   "dInner"
#define NODE_KEY_RING_OUTER                   "dOuter"
#define NODE_KEY_CELESTIAL_MASS               "fMass"
#define NODE_KEY_CELESTIAL_GRAVITY            "fGravity"
#define NODE_KEY_CELESTIAL_BRIGHTNESS         "fBrightness"
#define NODE_KEY_CELESTIAL_REFLECTIVITY       "fReflectivity"
#define NODE_KEY_CELESTIAL_TEMPERATURE        "fTemperature"
#define NODE_KEY_COLOR                        "rgbColor"
#define NODE_KEY_LIGHT_BRIGHTNESS             "fBrightness"
#define NODE_KEY_LIGHT_ANGLE_OPENING          "fAngleOpening"
#define NODE_KEY_LIGHT_ANGLE_FALLOFF          "fAngleFalloff"
#define NODE_KEY_PANEL_WIDTH                  "nWidth"
#define NODE_KEY_PANEL_HEIGHT                 "nHeight"
#define NODE_KEY_PANEL_DENSITY                "bDensity"
#define NODE_KEY_PANEL_SCALE                  "sScale"
#define NODE_KEY_PANEL_BILLBOARD              "sBillboard"
#define NODE_KEY_PANEL_FILTER                 "sFilter"

#define NODE_TYPE_PANEL                       "panel"
#define NODE_TYPE_LIGHT_POINT                 "point-light"
#define NODE_TYPE_LIGHT_SPOT                  "spot-light"
#define NODE_SUBTYPE_ATTACHMENT               255
#define NODE_AXIS_TOLERANCE                   1e-6

#define NODE_COUNT(a)                         (sizeof (a) / sizeof ((a)[0]))

namespace SNEEZE
{
   static_assert (sizeof (PANEL_PROPERTIES) == sizeof (RMAP::MAP::MAP_OBJECT_PROPERTIES), "panel properties must match the map-object properties region");

   // sType names by Map type number (spec section 4.1); number 0 has no name.
   static const char* s_asType_Celestial[] =
   {
      "",
      "universe", "supercluster", "galaxy-cluster", "galaxy", "galaxy-sector", "nebula", "star-cluster", "black-hole", "star-system", "star",
      "planet-system", "planet", "moon-system", "moon", "debris-system", "debris", "satellite-system", "satellite", "transport", "surface",
   };

   static const char* s_asType_Terrestrial[] =
   {
      "",
      "mantle", "water", "land", "country", "territory", "state", "county", "city", "community", "sector", "parcel",
   };

   // sSubtype names by Map subtype number (spec section 4.4).
   static const char* s_asSubtype_Surface[] = { "spherical", "cylindrical", "cartesian", };
   static const char* s_asSubtype_Debris[]  = { "", "ring", "comet", "asteroid", };
   static const char* s_asSubtype_Water[]   = { "", "ocean", "sea", };

   // Panel choices by PANEL_PROPERTIES value (spec section 5.7).
   static const char* s_asPanel_Scale[]     = { "fov", "node", };
   static const char* s_asPanel_Billboard[] = { "world", "camera", "off", };
   static const char* s_asPanel_Filter[]    = { "mipmap", "nearest", "linear", };

   static const char* Name_At (const char* const* asName, size_t nName, size_t nIx)
   {
      return (nIx < nName) ? asName[nIx] : "";
   }

   static bool Name_Find (const char* const* asName, size_t nName, const std::string& sName, uint8_t& bIx)
   {
      bool bResult = false;

      for (size_t n = 0; n < nName  &&  !bResult; n++)
      {
         if (*asName[n]  &&  sName == asName[n])
         {
            bIx     = static_cast<uint8_t> (n);
            bResult = true;
         }
      }

      return bResult;
   }

   static bool IsCelestial (uint16_t wClass, uint8_t bType, uint8_t bType_Match)
   {
      return wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  bType == bType_Match;
   }

   static bool IsDebris (uint16_t wClass, uint8_t bType)
   {
      return IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)  ||  IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM);
   }

   static bool IsWater (uint16_t wClass, uint8_t bType)
   {
      return wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  bType == RMAP::MAP::MAP_OBJECT_TERRESTRIAL::WATER;
   }

   const char* Node_Type_Name (uint16_t wClass, uint8_t bType)
   {
      const char* sResult = "";

      if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         sResult = Name_At (s_asType_Celestial, NODE_COUNT (s_asType_Celestial), bType);
      else if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         sResult = Name_At (s_asType_Terrestrial, NODE_COUNT (s_asType_Terrestrial), bType);
      else if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
         sResult = NODE_TYPE_PANEL;
      else if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         if (bType == RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_POINT  ||  bType == RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_POINT__DEPRECATED)
            sResult = NODE_TYPE_LIGHT_POINT;
         else if (bType == RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT  ||  bType == RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT__DEPRECATED)
            sResult = NODE_TYPE_LIGHT_SPOT;
      }

      return sResult;
   }

   bool Node_Type (const std::string& sType, uint16_t& wClass, uint8_t& bType)
   {
      bool bResult = true;

      bType = 0;

      if (Name_Find (s_asType_Celestial, NODE_COUNT (s_asType_Celestial), sType, bType))
         wClass = RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL;
      else if (Name_Find (s_asType_Terrestrial, NODE_COUNT (s_asType_Terrestrial), sType, bType))
         wClass = RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL;
      else if (sType == NODE_TYPE_PANEL)
         wClass = RMAP::MAP::MAP_OBJECT_CLASS_PANEL;
      else if (sType == NODE_TYPE_LIGHT_POINT)
      {
         wClass = RMAP::MAP::MAP_OBJECT_CLASS_LIGHT;
         bType  = RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_POINT;
      }
      else if (sType == NODE_TYPE_LIGHT_SPOT)
      {
         wClass = RMAP::MAP::MAP_OBJECT_CLASS_LIGHT;
         bType  = RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT;
      }
      else
      {
         wClass  = RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL;
         bResult = false;
      }

      return bResult;
   }

   const char* Node_Subtype_Name (uint16_t wClass, uint8_t bType, uint8_t bSubtype)
   {
      const char* sResult = "";

      if (IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE))
         sResult = Name_At (s_asSubtype_Surface, NODE_COUNT (s_asSubtype_Surface), bSubtype);
      else if (IsDebris (wClass, bType))
         sResult = Name_At (s_asSubtype_Debris, NODE_COUNT (s_asSubtype_Debris), bSubtype);
      else if (IsWater (wClass, bType))
         sResult = Name_At (s_asSubtype_Water, NODE_COUNT (s_asSubtype_Water), bSubtype);

      return sResult;
   }

   bool Node_Subtype (uint16_t wClass, uint8_t bType, const std::string& sSubtype, uint8_t& bSubtype)
   {
      bool bResult = false;

      if (IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE))
         bResult = Name_Find (s_asSubtype_Surface, NODE_COUNT (s_asSubtype_Surface), sSubtype, bSubtype);
      else if (IsDebris (wClass, bType))
         bResult = Name_Find (s_asSubtype_Debris, NODE_COUNT (s_asSubtype_Debris), sSubtype, bSubtype);
      else if (IsWater (wClass, bType))
         bResult = Name_Find (s_asSubtype_Water, NODE_COUNT (s_asSubtype_Water), sSubtype, bSubtype);

      return bResult;
   }

   bool Node_IsBody (uint16_t wClass, uint8_t bType)
   {
      return IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR)
          ||  IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET)
          ||  IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON)
          ||  IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
          ||  IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE);
   }

   bool Node_IsNestable (uint16_t wClass, uint8_t bType)
   {
      bool bResult = false;

      if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
      {
         bResult = bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SUPERCLUSTER
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXYCLUSTER
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARCLUSTER
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SECTOR
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM
               ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM;
      }
      else if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         bResult = bType >= RMAP::MAP::MAP_OBJECT_TERRESTRIAL::TERRITORY  &&  bType <= RMAP::MAP::MAP_OBJECT_TERRESTRIAL::SECTOR;

      return bResult;
   }

   void MO_Init (RMAP::MAP::MAP_OBJECT* pMap_Object, bool bZeroMemory)
   {
      if (bZeroMemory)
         memset (&pMap_Object->m_POD, 0, sizeof (RMAP::MAP::MAP_OBJECT_POD));

      pMap_Object->m_POD.Transform.d4Rotation[3] = 1.0;
      pMap_Object->m_POD.Transform.d3Scale[0]    = 1.0;
      pMap_Object->m_POD.Transform.d3Scale[1]    = 1.0;
      pMap_Object->m_POD.Transform.d3Scale[2]    = 1.0;
   }

   // Decodes one UTF-8 code point at nIx and advances past it. A malformed or
   // overlong sequence decodes to U+FFFD and advances one byte.
   static uint32_t Utf8_Decode (const std::string& sText, size_t& nIx)
   {
      uint8_t  bLead  = static_cast<uint8_t> (sText[nIx]);
      uint32_t nCode  = 0xFFFD;
      size_t   nExtra = 0;
      uint32_t nMin   = 0;
      bool     bValid = true;

      if (bLead < 0x80)
         nCode = bLead;
      else if ((bLead & 0xE0) == 0xC0)
      {
         nCode  = bLead & 0x1F;
         nExtra = 1;
         nMin   = 0x80;
      }
      else if ((bLead & 0xF0) == 0xE0)
      {
         nCode  = bLead & 0x0F;
         nExtra = 2;
         nMin   = 0x800;
      }
      else if ((bLead & 0xF8) == 0xF0)
      {
         nCode  = bLead & 0x07;
         nExtra = 3;
         nMin   = 0x10000;
      }
      else
         bValid = false;

      for (size_t n = 1; bValid  &&  n <= nExtra; n++)
      {
         if (nIx + n < sText.size ()  &&  (static_cast<uint8_t> (sText[nIx + n]) & 0xC0) == 0x80)
            nCode = (nCode << 6) | (static_cast<uint8_t> (sText[nIx + n]) & 0x3F);
         else
            bValid = false;
      }

      if (bValid  &&  (nCode < nMin  ||  nCode > 0x10FFFF  ||  (nCode >= 0xD800  &&  nCode <= 0xDFFF)))
         bValid = false;

      if (bValid)
         nIx += 1 + nExtra;
      else
      {
         nCode = 0xFFFD;
         nIx  += 1;
      }

      return nCode;
   }

   void Name_Set (RMAP::MAP::MAP_OBJECT_NAME& Name, const std::string& sName)
   {
      const size_t nMax  = sizeof (Name.wsName) / sizeof (Name.wsName[0]) - 1;
      size_t       nUnit = 0;
      size_t       nIx   = 0;

      memset (Name.wsName, 0, sizeof (Name.wsName));

      while (nIx < sName.size ()  &&  nUnit < nMax)
      {
         uint32_t nCode = Utf8_Decode (sName, nIx);

         Name.wsName[nUnit++] = static_cast<uint16_t> (nCode > 0xFFFF ? 0xFFFD : nCode);
      }
   }

   // ---------------------------------------------------------------------------
   // Reading one node. A value of the wrong JSON type or length is ignored and
   // the default applies (spec section 7).
   // ---------------------------------------------------------------------------

   static const nlohmann::json* Member (const nlohmann::json& j, const char* sKey)
   {
      const nlohmann::json* pResult = nullptr;

      if (j.is_object ())
      {
         auto it = j.find (sKey);

         if (it != j.end ())
            pResult = &*it;
      }

      return pResult;
   }

   // The member when it is an object, else null.
   static const nlohmann::json* Group (const nlohmann::json& j, const char* sKey)
   {
      const nlohmann::json* pResult = Member (j, sKey);

      return (pResult  &&  pResult->is_object ()) ? pResult : nullptr;
   }

   static std::string Text (const nlohmann::json& j, const char* sKey)
   {
      const nlohmann::json* pValue = Member (j, sKey);

      return (pValue  &&  pValue->is_string ()) ? pValue->get<std::string> () : std::string ();
   }

   static void Text_Copy (const std::string& sText, char* pDst, size_t nMax)
   {
      size_t nLen = (sText.size () < nMax - 1) ? sText.size () : nMax - 1;

      memcpy (pDst, sText.data (), nLen);
      pDst[nLen] = 0;
   }

   static void Float_Read (const nlohmann::json& j, const char* sKey, float& fValue)
   {
      const nlohmann::json* pValue = Member (j, sKey);

      if (pValue  &&  pValue->is_number ())
         fValue = pValue->get<float> ();
   }

   static void Double_Read (const nlohmann::json& j, const char* sKey, double& dValue)
   {
      const nlohmann::json* pValue = Member (j, sKey);

      if (pValue  &&  pValue->is_number ())
         dValue = pValue->get<double> ();
   }

   static void Integer_Read (const nlohmann::json& j, const char* sKey, int64_t& nValue)
   {
      const nlohmann::json* pValue = Member (j, sKey);

      if (pValue  &&  pValue->is_number_integer ())
         nValue = pValue->get<int64_t> ();
      else if (pValue  &&  pValue->is_number ())
         nValue = static_cast<int64_t> (pValue->get<double> ());
   }

   // An array of exactly nCount numbers.
   static bool Array_Read (const nlohmann::json& j, const char* sKey, double* pd, size_t nCount)
   {
      const nlohmann::json* pValue  = Member (j, sKey);
      bool                  bResult = pValue  &&  pValue->is_array ()  &&  pValue->size () == nCount;

      for (size_t n = 0; bResult  &&  n < nCount; n++)
         bResult = (*pValue)[n].is_number ();

      for (size_t n = 0; bResult  &&  n < nCount; n++)
         pd[n] = (*pValue)[n].get<double> ();

      return bResult;
   }

   // A colour "RRGGBB" ("#RRGGBB" and "0xRRGGBB" are accepted), or a whole number.
   static bool Color_Read (const nlohmann::json& j, const char* sKey, uint32_t& nColor)
   {
      const nlohmann::json* pValue  = Member (j, sKey);
      bool                  bResult = false;

      if (pValue  &&  pValue->is_string ())
      {
         std::string sColor  = pValue->get<std::string> ();
         size_t      nOffset = 0;

         if (!sColor.empty ()  &&  sColor[0] == '#')
            nOffset = 1;
         else if (sColor.size () >= 2  &&  sColor[0] == '0'  &&  (sColor[1] == 'x'  ||  sColor[1] == 'X'))
            nOffset = 2;

         nColor  = static_cast<uint32_t> (strtoul (sColor.c_str () + nOffset, nullptr, 16));
         bResult = true;
      }
      else if (pValue  &&  pValue->is_number ())
      {
         nColor  = static_cast<uint32_t> (pValue->get<double> ());
         bResult = true;
      }

      return bResult;
   }

   static int Panel_Choice (const nlohmann::json& j, const char* sKey, const char* const* asName, size_t nName)
   {
      uint8_t bResult = 0;

      Name_Find (asName, nName, Text (j, sKey), bResult);

      return bResult;
   }

   static void Panel_Read (const nlohmann::json& j, RMAP::MAP::MAP_OBJECT_POD& Map_Object_Pod)
   {
      int64_t          nWidth   = 0;
      int64_t          nHeight  = 0;
      int64_t          nDensity = 0;
      PANEL_PROPERTIES Panel    = {};

      Integer_Read (j, NODE_KEY_PANEL_WIDTH,   nWidth);
      Integer_Read (j, NODE_KEY_PANEL_HEIGHT,  nHeight);
      Integer_Read (j, NODE_KEY_PANEL_DENSITY, nDensity);

      Panel.nWidth     = static_cast<uint16_t> ((std::min) ((std::max) (nWidth,   int64_t (0)), int64_t (PANEL_TEX_MAX)));
      Panel.nHeight    = static_cast<uint16_t> ((std::min) ((std::max) (nHeight,  int64_t (0)), int64_t (PANEL_TEX_MAX)));
      Panel.bDensity   = static_cast<uint8_t>  ((std::min) ((std::max) (nDensity, int64_t (0)), int64_t (PANEL_DENSITY_MAX)));
      Panel.bScale     = static_cast<uint8_t>  (Panel_Choice (j, NODE_KEY_PANEL_SCALE,     s_asPanel_Scale,     NODE_COUNT (s_asPanel_Scale)));
      Panel.bBillboard = static_cast<uint8_t>  (Panel_Choice (j, NODE_KEY_PANEL_BILLBOARD, s_asPanel_Billboard, NODE_COUNT (s_asPanel_Billboard)));
      Panel.bFilter    = static_cast<uint8_t>  (Panel_Choice (j, NODE_KEY_PANEL_FILTER,    s_asPanel_Filter,    NODE_COUNT (s_asPanel_Filter)));

      memcpy (&Map_Object_Pod.Properties, &Panel, sizeof (Panel));
   }

   static void Resource_Read (const nlohmann::json& jResource, RMAP::MAP::MAP_OBJECT_POD& Map_Object_Pod, std::vector<RESOURCE_SUPPLEMENT>& aSupplementary)
   {
      const nlohmann::json* pHandle        = Member (jResource, NODE_KEY_RESOURCE_HANDLE);
      const nlohmann::json* pSupplementary = Member (jResource, NODE_KEY_RESOURCE_SUPPLEMENTARY);

      if (pHandle  &&  pHandle->is_number_unsigned ())
         Map_Object_Pod.Resource.qwResource = pHandle->get<uint64_t> ();

      Text_Copy (Text (jResource, NODE_KEY_RESOURCE_NAME),      Map_Object_Pod.Resource.sName,      sizeof (Map_Object_Pod.Resource.sName));
      Text_Copy (Text (jResource, NODE_KEY_RESOURCE_REFERENCE), Map_Object_Pod.Resource.sReference, sizeof (Map_Object_Pod.Resource.sReference));

      if (pSupplementary  &&  pSupplementary->is_array ())
      {
         for (const nlohmann::json& jItem : *pSupplementary)
         {
            RESOURCE_SUPPLEMENT Supplement;

            Supplement.sKey       = Text (jItem, NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY);
            Supplement.sReference = Text (jItem, NODE_KEY_RESOURCE_REFERENCE);

            if (!Supplement.sKey.empty ()  &&  !Supplement.sReference.empty ())
               aSupplementary.push_back (std::move (Supplement));
         }
      }
   }

   void MOCelestial_FromJson (const nlohmann::json& j, uint16_t wClass_Parent, const RMAP::MAP::MAP_OBJECT_TYPE& Type_Parent, uint16_t& wClass, uint64_t& twObjectIx, RMAP::MAP::MAP_OBJECT_POD& Map_Object_Pod, std::vector<RESOURCE_SUPPLEMENT>& aSupplementary)
   {
      const nlohmann::json* pResource   = Group (j, NODE_KEY_RESOURCE);
      const nlohmann::json* pOrbit      = Group (j, NODE_KEY_ORBIT);
      const nlohmann::json* pSpin       = Group (j, NODE_KEY_SPIN);
      const nlohmann::json* pRing       = Group (j, NODE_KEY_RING);
      const nlohmann::json* pObjectIx   = Member (j, NODE_KEY_OBJECTIX);
      const nlohmann::json* pName       = Member (j, NODE_KEY_NAME);
      std::string           sSubtype    = Text (j, NODE_KEY_SUBTYPE);
      std::string           sAttachment = Text (j, NODE_KEY_ATTACHMENT);
      uint8_t               bType       = 0;
      uint8_t               bSubtype    = 0;
      int64_t               nFiction    = 0;
      bool                  bSurface;
      bool                  bOrbit;
      bool                  bSpin;

      Map_Object_Pod = {};
      aSupplementary.clear ();

      // Sensible decode defaults for omitted transform fields: identity orientation and unit scale
      // (a zero quaternion / zero scale would be degenerate). Present fields below overwrite these.
      Map_Object_Pod.Transform.d4Rotation[3] = 1.0;
      Map_Object_Pod.Transform.d3Scale[0]    = 1.0;
      Map_Object_Pod.Transform.d3Scale[1]    = 1.0;
      Map_Object_Pod.Transform.d3Scale[2]    = 1.0;

      Node_Type (Text (j, NODE_KEY_TYPE), wClass, bType);

      bSurface = IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE);
      bOrbit   = pOrbit  &&  !(pSpin  &&  bSurface);
      bSpin    = pSpin  &&  !bOrbit;

      twObjectIx = (pObjectIx  &&  pObjectIx->is_number_unsigned ()) ? pObjectIx->get<uint64_t> () : OBJECTIX_IDENTITY;

      // An attachment point's subtype is 255 and its fabric's URL its
      // Resource.sReference. Nested nodes of one type take their depth.
      if (!sAttachment.empty ())
         bSubtype = NODE_SUBTYPE_ATTACHMENT;
      else if (!sSubtype.empty ())
         Node_Subtype (wClass, bType, sSubtype, bSubtype);
      else if (Node_IsNestable (wClass, bType)  &&  !IsDebris (wClass, bType)  &&  wClass == wClass_Parent  &&  bType == Type_Parent.bType)
         bSubtype = static_cast<uint8_t> (Type_Parent.bSubtype + 1);

      Integer_Read (j, NODE_KEY_FICTION, nFiction);

      Map_Object_Pod.Type.bType    = bType;
      Map_Object_Pod.Type.bSubtype = bSubtype;
      Map_Object_Pod.Type.bFiction = static_cast<uint8_t> (nFiction != 0 ? 1 : 0);

      if (pName  &&  pName->is_string ())
         Name_Set (Map_Object_Pod.Name, pName->get<std::string> ());

      if (pResource)
         Resource_Read (*pResource, Map_Object_Pod, aSupplementary);
      if (!sAttachment.empty ())
         Text_Copy (sAttachment, Map_Object_Pod.Resource.sReference, sizeof (Map_Object_Pod.Resource.sReference));

      // Map reads Transform.Position by type: a body's tilt rate, an orbiting
      // system's element rates, else a position.
      if (Node_IsBody (wClass, bType))
         Array_Read (j, NODE_KEY_PRECESSION, Map_Object_Pod.Transform.d3Position, 3);
      else if (bOrbit)
         Array_Read (*pOrbit, NODE_KEY_ORBIT_PRECESSION, Map_Object_Pod.Transform.d3Position, 3);
      else
         Array_Read (j, NODE_KEY_POSITION, Map_Object_Pod.Transform.d3Position, 3);

      Array_Read (j, NODE_KEY_ROTATION, Map_Object_Pod.Transform.d4Rotation, 4);
      Array_Read (j, NODE_KEY_SCALE,    Map_Object_Pod.Transform.d3Scale,    3);
      Array_Read (j, NODE_KEY_BOUND,    Map_Object_Pod.Bound.d3Max,          3);

      // Orbit, Spin and Ring share Map's Orbit fields, read by type.
      if (bOrbit)
      {
         Integer_Read (*pOrbit, NODE_KEY_ORBIT_PERIOD, Map_Object_Pod.Orbit.Celestial.dttxPeriod);
         Integer_Read (*pOrbit, NODE_KEY_ORBIT_ORIGIN, Map_Object_Pod.Orbit.Celestial.dttxOrigin);
         Double_Read  (*pOrbit, NODE_KEY_ORBIT_A,      Map_Object_Pod.Orbit.Celestial.dA);
         Double_Read  (*pOrbit, NODE_KEY_ORBIT_B,      Map_Object_Pod.Orbit.Celestial.dB);
      }
      else if (bSpin)
      {
         Integer_Read (*pSpin, NODE_KEY_SPIN_PERIOD, Map_Object_Pod.Orbit.Celestial.dttxPeriod);
         Integer_Read (*pSpin, NODE_KEY_SPIN_ORIGIN, Map_Object_Pod.Orbit.Celestial.dttxOrigin);
      }

      if (pRing)
      {
         Double_Read (*pRing, NODE_KEY_RING_OUTER, Map_Object_Pod.Orbit.Celestial.dA);
         Double_Read (*pRing, NODE_KEY_RING_INNER, Map_Object_Pod.Orbit.Celestial.dB);
      }

      // The 32-byte Properties region is class-tagged. A panel writes
      // PANEL_PROPERTIES over the whole region; light and celestial keep their
      // own members. fColor sits at the same offset in both and holds the
      // colour's (or a star's temperature's) bits, not its numeric value.
      if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
         Panel_Read (j, Map_Object_Pod);
      else
      {
         uint32_t nColor = 0;

         if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
         {
            Float_Read (j, NODE_KEY_LIGHT_BRIGHTNESS,    Map_Object_Pod.Properties.Light.fBrightness);
            Float_Read (j, NODE_KEY_LIGHT_ANGLE_OPENING, Map_Object_Pod.Properties.Light.fOpeningAngle);
            Float_Read (j, NODE_KEY_LIGHT_ANGLE_FALLOFF, Map_Object_Pod.Properties.Light.fFalloffAngle);
         }
         else
         {
            Float_Read (j, NODE_KEY_CELESTIAL_MASS,         Map_Object_Pod.Properties.Celestial.fMass);
            Float_Read (j, NODE_KEY_CELESTIAL_GRAVITY,      Map_Object_Pod.Properties.Celestial.fGravity);
            Float_Read (j, NODE_KEY_CELESTIAL_BRIGHTNESS,   Map_Object_Pod.Properties.Celestial.fBrightness);
            Float_Read (j, NODE_KEY_CELESTIAL_REFLECTIVITY, Map_Object_Pod.Properties.Celestial.fReflectivity);
         }

         if (IsCelestial (wClass, bType, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR))
         {
            double dTemperature = 0.0;

            Double_Read (j, NODE_KEY_CELESTIAL_TEMPERATURE, dTemperature);
            nColor = static_cast<uint32_t> (dTemperature);
         }
         else
            Color_Read (j, NODE_KEY_COLOR, nColor);

         memcpy (&Map_Object_Pod.Properties.Celestial.fColor, &nColor, sizeof (float));
      }

      // An orbit's node axis shares fBrightness and fReflectivity (x, y; z is
      // implied). Only a unit vector with z of 0 or more is taken.
      if (bOrbit)
      {
         double dv3Axis[3] = {};

         if (Array_Read (*pOrbit, NODE_KEY_ORBIT_AXIS, dv3Axis, 3)  &&  dv3Axis[2] >= 0.0  &&  std::fabs (dv3Axis[0] * dv3Axis[0] + dv3Axis[1] * dv3Axis[1] + dv3Axis[2] * dv3Axis[2] - 1.0) <= NODE_AXIS_TOLERANCE)
         {
            Map_Object_Pod.Properties.Celestial.fBrightness   = static_cast<float> (dv3Axis[0]);
            Map_Object_Pod.Properties.Celestial.fReflectivity = static_cast<float> (dv3Axis[1]);
         }
      }
   }

   static bool Ring_Read (const nlohmann::json& jRing, std::vector<double>& adRing)
   {
      bool bResult = false;

      adRing.clear ();

      if (jRing.is_array ()  &&  jRing.size () >= 3)
      {
         bResult = true;

         for (const nlohmann::json& jPoint : jRing)
         {
            if (!jPoint.is_array ()  ||  jPoint.size () != 2  ||  !jPoint[0].is_number ()  ||  !jPoint[1].is_number ())
               bResult = false;
            else
            {
               adRing.push_back (jPoint[0].get<double> ());
               adRing.push_back (jPoint[1].get<double> ());
            }
         }

         if (!bResult)
            adRing.clear ();
      }

      return bResult;
   }

   bool Cut_FromJson (const nlohmann::json& j, NODE_CUT& Cut)
   {
      const nlohmann::json* pCut    = Member (j, NODE_KEY_CUT);
      const nlohmann::json* pRing   = nullptr;
      const nlohmann::json* pInner  = nullptr;
      const nlohmann::json* pMin    = nullptr;
      const nlohmann::json* pMax    = nullptr;
      bool                  bResult = false;

      Cut = {};

      if (pCut  &&  pCut->is_object ())
      {
         pRing  = Member (*pCut, NODE_KEY_CUT_RING);
         pInner = Member (*pCut, NODE_KEY_CUT_RING_INNER);
         pMin   = Member (*pCut, NODE_KEY_CUT_MIN);
         pMax   = Member (*pCut, NODE_KEY_CUT_MAX);

         if (pRing  &&  Ring_Read (*pRing, Cut.adRing)  &&  pMin  &&  pMin->is_number ()  &&  pMax  &&  pMax->is_number ())
         {
            Cut.dMin = pMin->get<double> ();
            Cut.dMax = pMax->get<double> ();

            if (Cut.dMax > Cut.dMin)
            {
               Cut.bCut = true;
               bResult  = true;

               if (pInner  &&  pInner->is_array ())
               {
                  for (const nlohmann::json& jInner : *pInner)
                  {
                     std::vector<double> adInner;

                     if (Ring_Read (jInner, adInner))
                        Cut.aadRing_Inner.push_back (std::move (adInner));
                  }
               }
            }
            else
               Cut = {};
         }
      }

      return bResult;
   }
}
