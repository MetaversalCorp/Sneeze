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

// ============================================================================
// SCHEDULED FOR DELETION ON OR AFTER MARCH 31, 2027.
// The older-format conversion goes away as one piece: this file
// (SNEEZE::Msf_Convert), its declarations in include/Msf.h, the Msf_Convert
// call in SCENE's OnMsfReady (Scene.cpp), this file's lines in
// src/CMakeLists.txt and msvc/Sneeze.vcxproj(.filters), the "Older fabrics"
// paragraph in Scene.md and the "Older formats" section in MsfFile.md, and the
// apps' --convert-msf (MSF_CONVERT in src/cli/MsfConvert.*, and its option in
// MsfCli.cpp).
// ============================================================================
//
// Brings a fabric document up to the current format: older node trees are
// rewritten in the current node format (SneezeDoc spec/msf-node-tree.md,
// Appendix A), and the document's own older keys are renamed.

#include "scene/RmcObject.h"

#include <cmath>

#define CONVERT_INDEX_MASK  0x0000FFFFFFFFFFFFull

namespace SNEEZE
{
namespace
{
   using ORDERED_JSON = nlohmann::ordered_json;

   // A node's class and older type number. wClass 0 is "no node" (the parent of a top node).
   struct KIND
   {
      uint16_t wClass;
      uint8_t  bType;
   };

   // ------------------------------------------------------------------------
   // JSON helpers
   // ------------------------------------------------------------------------

   const ORDERED_JSON* Member (const ORDERED_JSON& j, const char* sKey)
   {
      const ORDERED_JSON* pResult = nullptr;

      if (j.is_object ())
      {
         auto it = j.find (sKey);

         if (it != j.end ())
            pResult = &*it;
      }

      return pResult;
   }

   // The member when it is an object, else an empty object.
   const ORDERED_JSON& Group (const ORDERED_JSON& j, const char* sKey)
   {
      static const ORDERED_JSON s_jEmpty = ORDERED_JSON::object ();
      const ORDERED_JSON*       pGroup   = Member (j, sKey);

      return (pGroup  &&  pGroup->is_object ()) ? *pGroup : s_jEmpty;
   }

   double Number_Of (const ORDERED_JSON* pValue)
   {
      return (pValue  &&  pValue->is_number ()) ? pValue->get<double> () : 0.0;
   }

   int64_t Integer_Of (const ORDERED_JSON* pValue)
   {
      int64_t nResult = 0;

      if (pValue  &&  pValue->is_number_integer ())
         nResult = pValue->get<int64_t> ();
      else if (pValue  &&  pValue->is_number ())
         nResult = static_cast<int64_t> (pValue->get<double> ());

      return nResult;
   }

   double Number (const ORDERED_JSON& j, const char* sKey)
   {
      return Number_Of (Member (j, sKey));
   }

   int64_t Integer (const ORDERED_JSON& j, const char* sKey)
   {
      return Integer_Of (Member (j, sKey));
   }

   std::string Text (const ORDERED_JSON& j, const char* sKey)
   {
      const ORDERED_JSON* pValue = Member (j, sKey);

      return (pValue  &&  pValue->is_string ()) ? pValue->get<std::string> () : std::string ();
   }

   double Element (const ORDERED_JSON& j, size_t nIx)
   {
      return (j.is_array ()  &&  nIx < j.size ()  &&  j[nIx].is_number ()) ? j[nIx].get<double> () : 0.0;
   }

   // True for a number that is 0, or an array of them. Anything that is not a number counts as 0.
   bool IsZero (const ORDERED_JSON& j)
   {
      bool bResult = true;

      if (j.is_array ())
      {
         for (auto it = j.begin (); it != j.end ()  &&  bResult; ++it)
            bResult = IsZero (*it);
      }
      else
         bResult = !j.is_number ()  ||  j.get<double> () == 0.0;

      return bResult;
   }

   // [0, 0, 0, 1], or the all-zero quaternion Map also reads as no rotation.
   bool IsIdentity (const ORDERED_JSON& j)
   {
      double dW = Element (j, 3);

      return j.is_array ()  &&  j.size () == 4  &&  Element (j, 0) == 0.0  &&  Element (j, 1) == 0.0  &&  Element (j, 2) == 0.0  &&  (dW == 1.0  ||  dW == 0.0);
   }

   bool IsUnit (const ORDERED_JSON& j)
   {
      return j.is_array ()  &&  j.size () == 3  &&  Element (j, 0) == 1.0  &&  Element (j, 1) == 1.0  &&  Element (j, 2) == 1.0;
   }

   void Copy (const ORDERED_JSON* pValue, ORDERED_JSON& jTo, const char* sKey_To)
   {
      if (pValue)
         jTo[sKey_To] = *pValue;
   }

   void Copy_Nonzero (const ORDERED_JSON* pValue, ORDERED_JSON& jTo, const char* sKey_To)
   {
      if (pValue  &&  pValue->is_number ()  &&  !IsZero (*pValue))
         jTo[sKey_To] = *pValue;
   }

   void Copy_Nonzero (const ORDERED_JSON& jFrom, const char* sKey, ORDERED_JSON& jTo, const char* sKey_To)
   {
      Copy_Nonzero (Member (jFrom, sKey), jTo, sKey_To);
   }

   void Copy_Text (const ORDERED_JSON& jFrom, const char* sKey, ORDERED_JSON& jTo, const char* sKey_To)
   {
      std::string sValue = Text (jFrom, sKey);

      if (!sValue.empty ())
         jTo[sKey_To] = sValue;
   }

   void Put (ORDERED_JSON& jTo, const char* sKey, const ORDERED_JSON& jValue)
   {
      if (!jValue.is_null ())
         jTo[sKey] = jValue;
   }

   // fColor as the older reader reads it: an integer, "0xRRGGBB" or "#RRGGBB".
   uint32_t Color_Value (const ORDERED_JSON& jColor)
   {
      uint32_t nResult = 0;

      if (jColor.is_string ())
      {
         std::string sColor  = jColor.get<std::string> ();
         size_t      nOffset = 0;

         if (!sColor.empty ()  &&  sColor[0] == '#')
            nOffset = 1;
         else if (sColor.size () >= 2  &&  sColor[0] == '0'  &&  (sColor[1] == 'x'  ||  sColor[1] == 'X'))
            nOffset = 2;

         nResult = static_cast<uint32_t> (strtoul (sColor.c_str () + nOffset, nullptr, 16));
      }
      else if (jColor.is_number ())
         nResult = static_cast<uint32_t> (jColor.get<double> ());

      return nResult;
   }

   std::string Color_Text (uint32_t nColor)
   {
      char szColor[8];

      snprintf (szColor, sizeof (szColor), "%06X", nColor & 0xFFFFFF);

      return szColor;
   }

   // ------------------------------------------------------------------------
   // Types and placement (spec sections 4.1 to 4.3)
   // ------------------------------------------------------------------------

   bool IsCelestial (const KIND& Kind, uint8_t bType)
   {
      return Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  Kind.bType == bType;
   }

   // Older celestial type numbers (Gezundheit's Map, before the phase2 renumber).
   // This converter only sees older node trees, so 13 is a moon and 17 is a surface.
   uint8_t Celestial_Type_Current (uint8_t bType)
   {
      uint8_t bResult = bType;

      if (bType == 125)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM;
      else if (bType == 135)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM;
      else if (bType == 13)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON;
      else if (bType == 14)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS;
      else if (bType == 15)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE;
      else if (bType == 16)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_TRANSPORT;
      else if (bType == 17)
         bResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE;

      return bResult;
   }

   // Map's system: an orbit whose Transform.Position holds its element rates and whose node axis is fBrightness, fReflectivity.
   bool IsSystem (const KIND& Kind)
   {
      return IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM)
          ||  IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM)
          ||  IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM)
          ||  IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM);
   }

   bool IsDebris (const KIND& Kind)
   {
      return IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)  ||  IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM);
   }

   std::string Type_Label (const KIND& Kind)
   {
      std::string sResult = Node_Type_Name (Kind.wClass, Kind.bType);

      if (sResult.empty ())
         sResult = "physical object";

      return sResult;
   }

   bool IsPlaced (const KIND& Parent, const KIND& Kind)
   {
      bool bResult       = true;
      bool bIn_Celestial = Parent.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL;
      bool bIn_Surface   = IsCelestial (Parent, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE);
      bool bIn_Terrain   = Parent.wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL;
      bool bIn_Parcel    = bIn_Terrain  &&  Parent.bType == RMAP::MAP::MAP_OBJECT_TERRESTRIAL::PARCEL;
      bool bAbove        = Parent.bType < Kind.bType  ||  (Parent.bType == Kind.bType  &&  Node_IsNestable (Kind.wClass, Kind.bType));

      if (Parent.wClass == 0)
         bResult = true;
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         bResult = bIn_Celestial  &&  !bIn_Surface  &&  bAbove;
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         bResult = bIn_Surface  ||  (bIn_Terrain  &&  !bIn_Parcel  &&  bAbove);
      else
         bResult = bIn_Parcel  ||  Parent.wClass == RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL;

      return bResult;
   }

   // Head.Self: "C-96" (class letter, index; "?" for a browser-assigned index) or a composed integer (class in the top 16 bits).
   bool Self_Parse (const ORDERED_JSON& jNode, uint16_t& wClass, uint64_t& twObjectIx)
   {
      bool                bResult = false;
      const ORDERED_JSON* pSelf   = Member (Group (jNode, "Head"), "Self");

      if (pSelf  &&  pSelf->is_string ())
      {
         std::string sSelf = pSelf->get<std::string> ();
         size_t      nDash = sSelf.find ('-');

         if (nDash != std::string::npos  &&  nDash > 0)
         {
            char cClass = sSelf[0];

            if      (cClass == 'R') wClass = RMAP::MAP::MAP_OBJECT_CLASS_ROOT;
            else if (cClass == 'C') wClass = RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL;
            else if (cClass == 'T') wClass = RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL;
            else if (cClass == 'N') wClass = RMAP::MAP::MAP_OBJECT_CLASS_PANEL;
            else if (cClass == 'L') wClass = RMAP::MAP::MAP_OBJECT_CLASS_LIGHT;
            else                    wClass = RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL;

            twObjectIx = (sSelf[nDash + 1] == '?') ? CONVERT_INDEX_MASK : strtoull (sSelf.c_str () + nDash + 1, nullptr, 10);
            bResult    = true;
         }
      }
      else if (pSelf  &&  pSelf->is_number_integer ())
      {
         uint64_t qwComposed = pSelf->get<uint64_t> ();

         wClass     = static_cast<uint16_t> (qwComposed >> 48);
         twObjectIx = qwComposed & CONVERT_INDEX_MASK;
         bResult    = true;
      }

      return bResult;
   }

   // A child is a physical object, panel or light.
   bool IsHolding_Physical (const ORDERED_JSON& jNode)
   {
      const ORDERED_JSON* pChildren = Member (jNode, "aChildren");
      bool                bResult   = false;

      if (pChildren  &&  pChildren->is_array ())
      {
         for (auto it = pChildren->begin (); it != pChildren->end ()  &&  !bResult; ++it)
         {
            uint16_t wClass     = 0;
            uint64_t twObjectIx = 0;

            bResult = Self_Parse (*it, wClass, twObjectIx)  &&  (wClass == RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL  ||  wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL  ||  wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT);
         }
      }

      return bResult;
   }

   // ------------------------------------------------------------------------
   // CONVERTER
   // ------------------------------------------------------------------------

   void Note_Add (std::vector<MSF_CONVERT_NOTE>& aNote, const std::string& sText, const std::string& sLabel)
   {
      bool bFound = false;

      for (auto it = aNote.begin (); it != aNote.end ()  &&  !bFound; ++it)
      {
         if (it->sText == sText)
         {
            it->nCount++;
            bFound = true;
         }
      }

      if (!bFound)
         aNote.push_back ({ sText, 1, sLabel });
   }

   class CONVERTER
   {
   public:
      explicit CONVERTER (std::vector<MSF_CONVERT_NOTE>& aNote);

      size_t Tree (const ORDERED_JSON& jBranch, ORDERED_JSON& jOut);

   private:
      std::vector<MSF_CONVERT_NOTE>& m_aNote;
      size_t                         m_nNode;

      void        Note (const std::string& sText, const std::string& sLabel);
      void        Keys_Check (const ORDERED_JSON& jGroup, const char* sGroup, std::initializer_list<const char*> asKey, const std::string& sLabel);
      bool        Node (const ORDERED_JSON& jNode, const KIND& Parent, uint32_t nDepth_Parent, ORDERED_JSON& jOut);
      std::string Subtype (const KIND& Kind, uint8_t bSubtype, uint32_t nDepth, bool bRing, const std::string& sLabel);
      void        Resource (const ORDERED_JSON& jResource, bool bAttachment, const std::string& sLabel, std::string& sAttachment, ORDERED_JSON& jResource_Out);
      void        Properties (const KIND& Kind, const ORDERED_JSON& jProperty, bool bAxis, const std::string& sLabel, ORDERED_JSON& jOut);
      void        Choice (const ORDERED_JSON& jProperty, const char* sKey, const char* sKey_To, std::initializer_list<const char*> asName, const std::string& sLabel, ORDERED_JSON& jOut);
   };

   CONVERTER::CONVERTER (std::vector<MSF_CONVERT_NOTE>& aNote) :
      m_aNote (aNote),
      m_nNode (0)
   {
   }

   size_t CONVERTER::Tree (const ORDERED_JSON& jBranch, ORDERED_JSON& jOut)
   {
      KIND Parent = {};

      if (!Node (jBranch, Parent, 0, jOut))
         jOut = nullptr;

      return m_nNode;
   }

   void CONVERTER::Note (const std::string& sText, const std::string& sLabel)
   {
      Note_Add (m_aNote, sText, sLabel);
   }

   void CONVERTER::Keys_Check (const ORDERED_JSON& jGroup, const char* sGroup, std::initializer_list<const char*> asKey, const std::string& sLabel)
   {
      for (auto it = jGroup.begin (); it != jGroup.end (); ++it)
      {
         bool bKnown = false;

         for (const char* sKey : asKey)
            bKnown = bKnown  ||  it.key () == sKey;

         if (!bKnown)
            Note ("unknown key " + std::string (sGroup) + (*sGroup ? "." : "") + it.key () + " dropped", sLabel);
      }
   }

   std::string CONVERTER::Subtype (const KIND& Kind, uint8_t bSubtype, uint32_t nDepth, bool bRing, const std::string& sLabel)
   {
      std::string sResult;
      std::string sType   = Type_Label (Kind);
      std::string sOld    = std::to_string (bSubtype);
      bool        bDebris = IsDebris (Kind);
      bool        bWater  = Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  Kind.bType == RMAP::MAP::MAP_OBJECT_TERRESTRIAL::WATER;

      if (bSubtype == 255)
         sResult = "";
      else if (IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE))
      {
         if (bSubtype != 0)
            sResult = Node_Subtype_Name (Kind.wClass, Kind.bType, bSubtype);
         if (bSubtype != 0  &&  sResult.empty ())
            Note ("surface subtype " + sOld + " dropped (spherical)", sLabel);
      }
      else if (bDebris  &&  bRing)
      {
         sResult = "ring";
         if (bSubtype != 1)
            Note (sType + " with ring radii written as a ring (its subtype was " + sOld + ")", sLabel);
      }
      else if (bDebris)
      {
         sResult = Node_Subtype_Name (Kind.wClass, Kind.bType, bSubtype);
         if (bSubtype == 0)
            Note (sType + " with no subtype: add ring, comet or asteroid by hand", sLabel);
         else if (sResult.empty ())
            Note (sType + " subtype " + sOld + " dropped", sLabel);
      }
      else if (bWater)
      {
         sResult = Node_Subtype_Name (Kind.wClass, Kind.bType, bSubtype);
         if (bSubtype != 0  &&  sResult.empty ())
            Note ("water subtype " + sOld + " dropped", sLabel);
      }
      else if (Node_IsNestable (Kind.wClass, Kind.bType))
      {
         if (bSubtype != 0  &&  bSubtype != nDepth)
            Note (sType + " subtype " + sOld + " is not its nesting depth " + std::to_string (nDepth) + "; dropped (the depth comes from the tree)", sLabel);
      }
      else if (bSubtype != 0)
         Note ("subtype " + sOld + " on a " + sType + " dropped", sLabel);

      return sResult;
   }

   void CONVERTER::Resource (const ORDERED_JSON& jResource, bool bAttachment, const std::string& sLabel, std::string& sAttachment, ORDERED_JSON& jResource_Out)
   {
      jResource_Out = ORDERED_JSON::object ();

      if (bAttachment)
      {
         sAttachment = Text (jResource, "sReference");

         if (sAttachment.empty ())
            Note ("attachment point (subtype 255) with no Resource.sReference", sLabel);
         if (Number (jResource, "qwResource") != 0.0  ||  !Text (jResource, "sName").empty ()  ||  Member (jResource, "aSupplementary"))
            Note ("Resource of an attachment point dropped (its sReference became sAttachment)", sLabel);
      }
      else
      {
         const ORDERED_JSON* pSupplementary = Member (jResource, "aSupplementary");

         Copy_Nonzero (jResource, "qwResource", jResource_Out, "qwResource");
         Copy_Text    (jResource, "sName",      jResource_Out, "sName");
         Copy_Text    (jResource, "sReference", jResource_Out, "sReference");

         if (pSupplementary  &&  pSupplementary->is_array ())
         {
            ORDERED_JSON jSupplementary = ORDERED_JSON::array ();

            for (const ORDERED_JSON& jItem : *pSupplementary)
            {
               std::string sKey = Text (jItem, "sKey");

               if (!sKey.empty ())
               {
                  std::string sReference = Text (jItem, "sReference");

                  if (sReference.empty ())
                     sReference = Text (jItem, "sValue");
                  if (!sReference.empty ())
                     jSupplementary.push_back (ORDERED_JSON { { "sKey", sKey }, { "sReference", sReference } });
               }
               else if (jItem.is_object ())
               {
                  for (auto it = jItem.begin (); it != jItem.end (); ++it)
                  {
                     if (it.value ().is_string ()  &&  !it.key ().empty ()  &&  !it.value ().get<std::string> ().empty ())
                        jSupplementary.push_back (ORDERED_JSON { { "sKey", it.key () }, { "sReference", it.value () } });
                  }
               }
            }

            if (!jSupplementary.empty ())
               jResource_Out["aSupplementary"] = jSupplementary;
         }
      }
   }

   // An older number property to a name: 0 is the default (left out), n is asName[n].
   void CONVERTER::Choice (const ORDERED_JSON& jProperty, const char* sKey, const char* sKey_To, std::initializer_list<const char*> asName, const std::string& sLabel, ORDERED_JSON& jOut)
   {
      int64_t nValue = Integer (jProperty, sKey);

      if (nValue > 0  &&  nValue < static_cast<int64_t> (asName.size ()))
         jOut[sKey_To] = asName.begin ()[nValue];
      else if (nValue != 0)
         Note ("panel " + std::string (sKey) + " " + std::to_string (nValue) + " dropped (default " + asName.begin ()[0] + ")", sLabel);
   }

   // Properties become keys of the node. Order: fMass, fGravity, fReflectivity, fBrightness, fTemperature, rgbColor, panel keys, light keys, then any other key as it is.
   // bAxis: fBrightness and fReflectivity hold an orbit's node axis, not properties.
   void CONVERTER::Properties (const KIND& Kind, const ORDERED_JSON& jProperty, bool bAxis, const std::string& sLabel, ORDERED_JSON& jOut)
   {
      bool                     bStar  = IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR);
      bool                     bSpot  = Type_Label (Kind) == "spot-light";
      std::string              sType  = Type_Label (Kind);
      const ORDERED_JSON*      pColor = Member (jProperty, "fColor");
      std::vector<std::string> asKey_Done;

      if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
      {
         asKey_Done = { "nWidth", "nHeight", "bDensity", "bScale", "bBillboard", "bFilter", "fColor" };
      }
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         asKey_Done = { "fBrightness", "fColor", "fAngleOpening", "fAngleFalloff" };
         Copy_Nonzero (jProperty, "fBrightness", jOut, "fBrightness");
      }
      else
      {
         asKey_Done = { "fMass", "fGravity", "fReflectivity", "fBrightness", "fTemperature", "fColor" };
         Copy_Nonzero (jProperty, "fMass",    jOut, "fMass");
         Copy_Nonzero (jProperty, "fGravity", jOut, "fGravity");

         if (!bAxis)
         {
            Copy_Nonzero (jProperty, "fReflectivity", jOut, "fReflectivity");
            Copy_Nonzero (jProperty, "fBrightness",   jOut, "fBrightness");
         }

         if (Member (jProperty, "fTemperature"))
         {
            if (bStar)
               Copy_Nonzero (jProperty, "fTemperature", jOut, "fTemperature");
            else
               Note ("fTemperature on a " + sType + " dropped (stars only)", sLabel);
         }
      }

      if (pColor)
      {
         uint32_t nColor = Color_Value (*pColor);

         if (pColor->is_number_float ()  &&  pColor->get<double> () != 0.0  &&  pColor->get<double> () < 1.0)
            Note ("fColor written as a float's bits dropped (rewrite it as 0xRRGGBB)", sLabel);
         else if (nColor > 0xFFFFFF)
            Note ("fColor above 0xFFFFFF dropped", sLabel);
         else if (nColor != 0  &&  bStar)
            Note ("fColor on a star dropped (a star's colour comes from fTemperature)", sLabel);
         else if (nColor != 0)
            jOut["rgbColor"] = Color_Text (nColor);
      }

      if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
      {
         Copy_Nonzero (jProperty, "nWidth",   jOut, "nWidth");
         Copy_Nonzero (jProperty, "nHeight",  jOut, "nHeight");
         Copy_Nonzero (jProperty, "bDensity", jOut, "bDensity");
         Choice (jProperty, "bScale",     "sScale",     { "fov", "node" },                 sLabel, jOut);
         Choice (jProperty, "bBillboard", "sBillboard", { "world", "camera", "off" },      sLabel, jOut);
         Choice (jProperty, "bFilter",    "sFilter",    { "mipmap", "nearest", "linear" }, sLabel, jOut);
      }
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         if (bSpot)
         {
            Copy_Nonzero (jProperty, "fAngleOpening", jOut, "fAngleOpening");
            Copy_Nonzero (jProperty, "fAngleFalloff", jOut, "fAngleFalloff");
         }
         else if (Number (jProperty, "fAngleOpening") != 0.0  ||  Number (jProperty, "fAngleFalloff") != 0.0)
            Note ("cone angles on a point light dropped", sLabel);
      }

      for (auto it = jProperty.begin (); it != jProperty.end (); ++it)
      {
         if (std::find (asKey_Done.begin (), asKey_Done.end (), it.key ()) == asKey_Done.end ()  &&  !jOut.contains (it.key ()))
            jOut[it.key ()] = it.value ();
      }
   }

   // Reads a node the way the older fabric reader packs it and writes it in the current format.
   // Orbit, spin and ring follow the map service's rules: a period with both semi-axes is an
   // orbit; a period with neither is a spin, which keeps its position; both semi-axes with no
   // period is a ring. Otherwise a body's shared field is its precession, anything else's its
   // position.
   bool CONVERTER::Node (const ORDERED_JSON& jNode, const KIND& Parent, uint32_t nDepth_Parent, ORDERED_JSON& jOut)
   {
      bool                bResult    = false;
      uint64_t            twObjectIx = 0;
      KIND                Kind       = {};
      const ORDERED_JSON& jType      = Group (jNode, "Type");
      uint8_t             bSubtype   = static_cast<uint8_t> (Integer (jType, "bSubtype"));
      std::string         sName      = Text (jNode, "Name");
      std::string         sLabel     = sName.empty () ? "(unnamed)" : sName;

      Kind.bType = static_cast<uint8_t> (Integer (jType, "bType"));

      if (Self_Parse (jNode, Kind.wClass, twObjectIx)  &&  Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         Kind.bType = Celestial_Type_Current (Kind.bType);

      if (Self_Parse (jNode, Kind.wClass, twObjectIx)  &&  Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  Kind.bType == 0)
      {
         Kind.bType = IsHolding_Physical (jNode) ? RMAP::MAP::MAP_OBJECT_TERRESTRIAL::PARCEL : RMAP::MAP::MAP_OBJECT_TERRESTRIAL::SECTOR;
         Note ("terrestrial node with no type written as a " + Type_Label (Kind) + " (guessed from its children; check it)", sLabel);
      }

      if (!Self_Parse (jNode, Kind.wClass, twObjectIx))
         Note ("node with an unreadable Head.Self skipped, with its children", sLabel);
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_ROOT)
         Note ("root-class (R) node skipped, with its children", sLabel);
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  (Kind.bType < 1  ||  Kind.bType > RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE))
         Note ("celestial node with type " + std::to_string (Kind.bType) + " skipped, with its children", sLabel);
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  (Kind.bType < 1  ||  Kind.bType > RMAP::MAP::MAP_OBJECT_TERRESTRIAL::PARCEL))
         Note ("terrestrial node with type " + std::to_string (Kind.bType) + " skipped, with its children", sLabel);
      else if (Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT  &&  (Kind.bType < 1  ||  Kind.bType > RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT__DEPRECATED))
         Note ("light with type " + std::to_string (Kind.bType) + " skipped, with its children", sLabel);
      else if (Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL  &&  Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_PANEL  &&  Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
         Note ("node of class " + std::to_string (Kind.wClass) + " skipped, with its children", sLabel);
      else
      {
         const ORDERED_JSON& jResource   = Group (jNode, "Resource");
         const ORDERED_JSON& jTransform  = Group (jNode, "Transform");
         const ORDERED_JSON& jOrbit      = Group (jNode, "Orbit");
         const ORDERED_JSON& jTilt       = Group (jNode, "Tilt");
         const ORDERED_JSON& jSpin       = Group (jNode, "Spin");
         const ORDERED_JSON& jRing       = Group (jNode, "Ring");
         const ORDERED_JSON& jProperty   = Group (jNode, "Properties");
         const ORDERED_JSON* pChildren   = Member (jNode, "aChildren");
         const ORDERED_JSON* pRotation   = Member (jTransform, "Rotation");
         const ORDERED_JSON* pScale      = Member (jTransform, "Scale");
         const ORDERED_JSON* pBound      = Member (jNode, "Bound");
         const ORDERED_JSON* pPeriod     = Member (jOrbit, "dtxPeriod");
         const ORDERED_JSON* pOrigin     = Member (jOrbit, "dtxOrigin");
         const ORDERED_JSON* pA          = Member (jOrbit, "dA");
         const ORDERED_JSON* pB          = Member (jOrbit, "dB");
         std::string         sType       = Type_Label (Kind);
         uint32_t            nDepth      = (Kind.wClass == Parent.wClass  &&  Kind.bType == Parent.bType) ? nDepth_Parent + 1 : 0;
         bool                bAttachment = bSubtype == 255;
         bool                bCelestial  = Kind.wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL;
         bool                bBody       = Node_IsBody (Kind.wClass, Kind.bType);
         bool                bSystem     = IsSystem (Kind);
         bool                bOrbit;
         bool                bSpin;
         bool                bRing;
         int64_t             nPeriod;
         double              dA;
         double              dB;
         std::string         sSubtype;
         std::string         sAttachment;
         ORDERED_JSON        jResource_Out;
         ORDERED_JSON        jPosition;
         ORDERED_JSON        jPrecession_Body;
         ORDERED_JSON        jPrecession_Orbit;
         ORDERED_JSON        jAxis;
         ORDERED_JSON        jOrbit_Out;
         ORDERED_JSON        jSpin_Out;
         ORDERED_JSON        jRing_Out;
         ORDERED_JSON        jBound;

         // The older reader packs Spin over the orbit's period and origin, and Ring over its semi-axes.
         if (Member (jNode, "Spin"))
         {
            pPeriod = Member (jSpin, "dtxPeriod");
            pOrigin = Member (jSpin, "dtxOrigin");
         }
         if (Member (jNode, "Ring"))
         {
            pA = Member (jRing, "dOuter");
            pB = Member (jRing, "dInner");
         }

         // tmPeriod / tmOrigin are the same tick counts as dtxPeriod / dtxOrigin.
         if (!pPeriod)
            pPeriod = Member (jOrbit, "tmPeriod");
         if (!pOrigin)
            pOrigin = Member (jOrbit, "tmOrigin");

         nPeriod = Integer_Of (pPeriod);
         dA      = Number_Of (pA);
         dB      = Number_Of (pB);
         bOrbit  = bCelestial  &&  nPeriod != 0  &&  dA > 0.0  &&  dB > 0.0;
         bSpin   = bCelestial  &&  nPeriod != 0  &&  dA == 0.0  &&  dB == 0.0;
         bRing   = bCelestial  &&  nPeriod == 0  &&  dA > 0.0  &&  dB > 0.0;

         // A surface's older orbit is its spin: a period, and dA holding the retired phase, with no dB.
         if (!bOrbit  &&  !bSpin  &&  !bRing  &&  IsCelestial (Kind, RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE)  &&  nPeriod != 0  &&  dB == 0.0)
            bSpin = true;

         sSubtype = Subtype (Kind, bSubtype, nDepth, bRing, sLabel);

         if (!IsPlaced (Parent, Kind))
            Note (sType + " inside a " + Type_Label (Parent) + ": not allowed by section 4.2 (kept)", sLabel);

         Keys_Check (jNode,                 "",          { "Head", "Name", "Type", "Owner", "Resource", "Transform", "Orbit", "Tilt", "Spin", "Ring", "Bound", "Properties", "aChildren" }, sLabel);
         Keys_Check (Group (jNode, "Head"), "Head",      { "Self", "Event", "Parent" }, sLabel);
         Keys_Check (jType,                 "Type",      { "bType", "bSubtype", "bFiction" }, sLabel);
         Keys_Check (jResource,             "Resource",  { "qwResource", "sName", "sReference", "aSupplementary" }, sLabel);
         Keys_Check (jTransform,            "Transform", { "Position", "Rotation", "Scale" }, sLabel);
         Keys_Check (jOrbit,                "Orbit",     { "dA", "dB", "dtxPeriod", "dtxOrigin", "Precession", "Axis", "tmPeriod", "tmOrigin" }, sLabel);
         Keys_Check (jTilt,                 "Tilt",      { "Precession" }, sLabel);
         Keys_Check (jSpin,                 "Spin",      { "dtxPeriod", "dtxOrigin" }, sLabel);
         Keys_Check (jRing,                 "Ring",      { "dInner", "dOuter" }, sLabel);

         if (!bOrbit  &&  !bSpin  &&  !bRing  &&  (nPeriod != 0  ||  dA != 0.0  ||  dB != 0.0))
         {
            if (bCelestial)
               Note ("orbit data that is neither an orbit, a spin nor a ring dropped", sLabel);
            else
               Note ("Orbit, Spin or Ring on a " + sType + " dropped", sLabel);
         }

         Resource (jResource, bAttachment, sLabel, sAttachment, jResource_Out);

         // The older reader reads Tilt.Precession, else Orbit.Precession, else Transform.Position into one field.
         {
            const ORDERED_JSON* pShared        = Member (jTilt, "Precession");
            bool                bPrecessionKey = false;

            if (!pShared)
               pShared = Member (jOrbit, "Precession");
            bPrecessionKey = pShared != nullptr;
            if (!pShared)
               pShared = Member (jTransform, "Position");

            if (pShared  &&  pShared->is_array ()  &&  !IsZero (*pShared))
            {
               if (bOrbit)
                  jPrecession_Orbit = *pShared;
               else if (bRing)
                  Note ("position on a ring dropped (a ring sits at its body's centre)", sLabel);
               else if (bBody  &&  !bSpin)
                  jPrecession_Body = *pShared;
               else
               {
                  jPosition = *pShared;
                  if (bPrecessionKey)
                     Note ("precession on a " + sType + " written as its position, as the older reader packs it", sLabel);
               }
            }
         }

         // An orbit's node axis: Orbit.Axis, else Properties.fBrightness / fReflectivity.
         {
            const ORDERED_JSON* pAxis  = Member (jOrbit, "Axis");
            double              dAxisX = pAxis ? Element (*pAxis, 0) : Number (jProperty, "fBrightness");
            double              dAxisY = pAxis ? Element (*pAxis, 1) : Number (jProperty, "fReflectivity");
            double              dSq    = dAxisX * dAxisX + dAxisY * dAxisY;

            if (!bOrbit  &&  pAxis)
               Note ("Orbit.Axis on a node with no orbit dropped", sLabel);
            else if (!bOrbit  &&  bSystem  &&  dSq > 0.0)
               Note ("orbit axis on a system with no orbit dropped", sLabel);
            else if (bOrbit  &&  dSq > 0.0)
            {
               if (dSq > 1.0)
                  Note ("orbit axis longer than 1 (its z written as 0)", sLabel);

               jAxis = ORDERED_JSON::array ({ dAxisX, dAxisY, std::sqrt ((std::max) (0.0, 1.0 - dSq)) });
            }
         }

         if (bOrbit)
         {
            jOrbit_Out = ORDERED_JSON::object ();
            Copy         (pA,      jOrbit_Out, "dA");
            Copy         (pB,      jOrbit_Out, "dB");
            Copy         (pPeriod, jOrbit_Out, "dtxPeriod");
            Copy_Nonzero (pOrigin, jOrbit_Out, "dtxOrigin");
            Put          (jOrbit_Out, "d3Precession", jPrecession_Orbit);
            Put          (jOrbit_Out, "dv3Axis",      jAxis);
         }
         else if (bSpin)
         {
            jSpin_Out = ORDERED_JSON::object ();
            Copy         (pPeriod, jSpin_Out, "dtxPeriod");
            Copy_Nonzero (pOrigin, jSpin_Out, "dtxOrigin");
         }
         else if (bRing)
         {
            jRing_Out = ORDERED_JSON::object ();
            Copy (pB, jRing_Out, "dInner");
            Copy (pA, jRing_Out, "dOuter");
         }

         if (pBound  &&  pBound->is_object ())
            pBound = Member (*pBound, "Max");
         if (pBound  &&  pBound->is_array ()  &&  !IsZero (*pBound))
            jBound = *pBound;

         jOut = ORDERED_JSON::object ();

         if (Kind.wClass != RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL)
            jOut["sType"] = sType;
         if (!sSubtype.empty ())
            jOut["sSubtype"] = sSubtype;
         if (twObjectIx != CONVERT_INDEX_MASK)
            jOut["twObjectIx"] = twObjectIx;
         if (!sName.empty ())
            jOut["wsName"] = sName;
         if (Integer (jType, "bFiction") != 0)
            jOut["bFiction"] = 1;
         if (!sAttachment.empty ())
            jOut["sAttachment"] = sAttachment;
         if (!jResource_Out.empty ())
            jOut["Resource"] = jResource_Out;

         Put (jOut, "dp3Position", jPosition);
         if (pRotation  &&  pRotation->is_array ()  &&  !IsIdentity (*pRotation))
            jOut["dq4Rotation"] = *pRotation;
         if (pScale  &&  pScale->is_array ()  &&  !IsUnit (*pScale))
            jOut["dd3Scale"] = *pScale;
         Put (jOut, "dd3Bound",      jBound);
         Put (jOut, "Orbit",         jOrbit_Out);
         Put (jOut, "Spin",          jSpin_Out);
         Put (jOut, "dv3Precession", jPrecession_Body);
         Put (jOut, "Ring",          jRing_Out);

         Properties (Kind, jProperty, bSystem  ||  bOrbit, sLabel, jOut);

         if (pChildren  &&  pChildren->is_array ()  &&  !pChildren->empty ())
         {
            if (bAttachment)
               Note ("children of an attachment point dropped", sLabel);
            else
            {
               ORDERED_JSON jChild = ORDERED_JSON::array ();

               for (const ORDERED_JSON& jNode_Child : *pChildren)
               {
                  ORDERED_JSON jOut_Child;

                  if (Node (jNode_Child, Kind, nDepth, jOut_Child))
                     jChild.push_back (std::move (jOut_Child));
               }

               if (!jChild.empty ())
                  jOut["aChild"] = std::move (jChild);
            }
         }

         m_nNode++;
         bResult = true;
      }

      return bResult;
   }

   // ------------------------------------------------------------------------
   // The document
   // ------------------------------------------------------------------------

   // An older key and its current name. bColor: the value is a colour, written as "RRGGBB".
   struct RENAME
   {
      const char* sKey;
      const char* sKey_To;
      bool        bColor;
   };

   // Copies jIn into jOut; every object with a Head.Self is an older node tree and is rewritten.
   void Tree_Walk (const ORDERED_JSON& jIn, ORDERED_JSON& jOut, MSF_CONVERT_REPORT& Report)
   {
      if (Member (Group (jIn, "Head"), "Self"))
      {
         CONVERTER Converter (Report.aNote);

         Report.nTree++;
         Report.nNode += Converter.Tree (jIn, jOut);
      }
      else if (jIn.is_object ())
      {
         jOut = ORDERED_JSON::object ();

         for (auto it = jIn.begin (); it != jIn.end (); ++it)
            Tree_Walk (it.value (), jOut[it.key ()], Report);
      }
      else if (jIn.is_array ())
      {
         jOut = ORDERED_JSON::array ();

         for (const ORDERED_JSON& jItem : jIn)
         {
            jOut.push_back (nullptr);
            Tree_Walk (jItem, jOut.back (), Report);
         }
      }
      else
         jOut = jIn;
   }

   // Renames the older keys of jGroup in place, keeping their order. A key whose current name is also present is dropped.
   void Group_Rename (ORDERED_JSON& jGroup, std::initializer_list<RENAME> aRename, const std::string& sLabel, MSF_CONVERT_REPORT& Report)
   {
      if (jGroup.is_object ())
      {
         ORDERED_JSON jOut = ORDERED_JSON::object ();

         for (auto it = jGroup.begin (); it != jGroup.end (); ++it)
         {
            const RENAME* pRename = nullptr;

            for (const RENAME& Rename : aRename)
            {
               if (it.key () == Rename.sKey)
                  pRename = &Rename;
            }

            if (!pRename)
               jOut[it.key ()] = it.value ();
            else if (jGroup.contains (pRename->sKey_To))
               Note_Add (Report.aNote, sLabel + "." + pRename->sKey + " dropped (" + pRename->sKey_To + " is also given)", sLabel);
            else if (!pRename->bColor)
            {
               jOut[pRename->sKey_To] = it.value ();
               Report.nKey++;
            }
            else
            {
               const ORDERED_JSON& jColor = it.value ();
               uint32_t            nColor = Color_Value (jColor);

               if (!jColor.is_string ()  &&  !jColor.is_number ())
                  Note_Add (Report.aNote, sLabel + "." + pRename->sKey + " that is not a colour dropped", sLabel);
               else if (jColor.is_number_float ()  &&  jColor.get<double> () != 0.0  &&  jColor.get<double> () < 1.0)
                  Note_Add (Report.aNote, sLabel + "." + pRename->sKey + " written as a float's bits dropped (rewrite it as RRGGBB)", sLabel);
               else if (nColor > 0xFFFFFF)
                  Note_Add (Report.aNote, sLabel + "." + pRename->sKey + " above 0xFFFFFF dropped", sLabel);
               else
               {
                  jOut[pRename->sKey_To] = Color_Text (nColor);
                  Report.nKey++;
               }
            }
         }

         jGroup = std::move (jOut);
      }
   }
}

   bool Msf_Convert (const nlohmann::ordered_json& jPayload, nlohmann::ordered_json& jOut, MSF_CONVERT_REPORT& Report)
   {
      size_t nTree = Report.nTree;
      size_t nKey  = Report.nKey;
      size_t nNote = Report.aNote.size ();

      Tree_Walk (jPayload, jOut, Report);

      if (jOut.is_object ())
      {
         auto itServices = jOut.find ("Services");
         auto itPrimary  = jOut.find ("Primary");

         if (itServices != jOut.end ()  &&  itServices->is_array ())
         {
            if (!itServices->empty ())
               Note_Add (Report.aNote, "Services list of " + std::to_string (itServices->size ()) + " entries dropped (Services is an object keyed by service name)", "Services");

            *itServices = ORDERED_JSON::object ();
            Report.nKey++;
         }

         if (itPrimary != jOut.end ()  &&  itPrimary->is_object ())
         {
            auto itCamera      = itPrimary->find ("Camera");
            auto itAmbient     = itPrimary->find ("Ambient");
            auto itDirectional = itPrimary->find ("Directional");

            if (itCamera != itPrimary->end ())
               Group_Rename (*itCamera, { { "Position", "dp3Position", false }, { "Rotation", "dq4Rotation", false } }, "Primary.Camera", Report);
            if (itAmbient != itPrimary->end ())
               Group_Rename (*itAmbient, { { "fColor", "rgbColor", true } }, "Primary.Ambient", Report);
            if (itDirectional != itPrimary->end ())
               Group_Rename (*itDirectional, { { "Rotation", "dq4Rotation", false }, { "fColor", "rgbColor", true } }, "Primary.Directional", Report);
         }
      }

      return Report.nTree != nTree  ||  Report.nKey != nKey  ||  Report.aNote.size () != nNote;
   }
}
