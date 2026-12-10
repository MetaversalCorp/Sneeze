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

// JSON keys for the SOM node schema (RMCOBJECT) as authored in a fabric's node
// tree, grouped by sub-object. Keys that share a spelling across different
// sub-objects (fBrightness in the light vs celestial property blocks) are kept
// as separate constants so each context can change independently. The
// structural "aChildren" key is not here -- it is not a wire field, so it lives
// with the branch walker that recurses the tree.
#define NODE_KEY_HEAD                   "Head"
#define NODE_KEY_HEAD_SELF              "Self"
#define NODE_KEY_HEAD_EVENT             "Event"
#define NODE_KEY_NAME                   "Name"
#define NODE_KEY_TYPE                   "Type"
#define NODE_KEY_TYPE_TYPE              "bType"
#define NODE_KEY_TYPE_SUBTYPE           "bSubtype"
#define NODE_KEY_TYPE_FICTION           "bFiction"
#define NODE_KEY_OWNER                  "Owner"
#define NODE_KEY_RESOURCE               "Resource"
#define NODE_KEY_RESOURCE_HANDLE        "qwResource"
#define NODE_KEY_RESOURCE_NAME          "sName"
#define NODE_KEY_RESOURCE_REFERENCE     "sReference"
#define NODE_KEY_RESOURCE_SUPPLEMENTARY "aSupplementary"
#define NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY   "sKey"
#define NODE_KEY_RESOURCE_SUPPLEMENTARY_VALUE "sValue"
#define NODE_KEY_TRANSFORM              "Transform"
#define NODE_KEY_TRANSFORM_POSITION     "Position"
#define NODE_KEY_TRANSFORM_ROTATION     "Rotation"
#define NODE_KEY_TRANSFORM_SCALE        "Scale"
#define NODE_KEY_ORBIT                  "Orbit"
#define NODE_KEY_ORBIT_PERIOD           "dtxPeriod"
#define NODE_KEY_ORBIT_ORIGIN           "dtxOrigin"
#define NODE_KEY_ORBIT_A                "dA"
#define NODE_KEY_ORBIT_B                "dB"
#define NODE_KEY_ORBIT_PRECESSION       "Precession"
#define NODE_KEY_ORBIT_AXIS             "Axis"
#define NODE_KEY_TILT                   "Tilt"
#define NODE_KEY_TILT_PRECESSION        "Precession"
#define NODE_KEY_SPIN                   "Spin"
#define NODE_KEY_SPIN_PERIOD            "dtxPeriod"
#define NODE_KEY_SPIN_ORIGIN            "dtxOrigin"
#define NODE_KEY_RING                   "Ring"
#define NODE_KEY_RING_INNER             "dInner"
#define NODE_KEY_RING_OUTER             "dOuter"
#define NODE_KEY_BOUND                  "Bound"
#define NODE_KEY_PROPERTIES             "Properties"
#define NODE_KEY_PANEL_WIDTH            "nWidth"
#define NODE_KEY_PANEL_HEIGHT           "nHeight"
#define NODE_KEY_PANEL_SCALE            "bScale"
#define NODE_KEY_PANEL_BILLBOARD        "bBillboard"
#define NODE_KEY_PANEL_DENSITY          "bDensity"
#define NODE_KEY_PANEL_FILTER           "bFilter"
#define NODE_KEY_LIGHT_BRIGHTNESS       "fBrightness"
#define NODE_KEY_LIGHT_ANGLE_OPENING    "fAngleOpening"
#define NODE_KEY_LIGHT_ANGLE_FALLOFF    "fAngleFalloff"
#define NODE_KEY_CELESTIAL_MASS         "fMass"
#define NODE_KEY_CELESTIAL_GRAVITY      "fGravity"
#define NODE_KEY_CELESTIAL_BRIGHTNESS   "fBrightness"
#define NODE_KEY_CELESTIAL_REFLECTIVITY "fReflectivity"
#define NODE_KEY_CELESTIAL_TEMPERATURE  "fTemperature"
#define NODE_KEY_PROPERTIES_COLOR       "fColor"

namespace SNEEZE
{
   static_assert (sizeof (PANEL_PROPERTIES) == sizeof (RMAP::MAP::MAP_OBJECT_PROPERTIES), "panel properties must match the map-object properties region");

   // ComposeFromId - turn a human "<class>-<index>" id (e.g. "P-5039") into a
   // composed OBJECTIX. Class letters: R root, C celestial, T terrestrial,
   // P physical, N panel, L light. A "?" index (e.g. "P-?") means "assign me the next
   // free index in this container" -- it composes the OBJECTIX_IDENTITY sentinel,
   // which Node_Create resolves to an allocated index.
   static bool ComposeFromId (const std::string& sId, uint16_t& wClass, uint64_t& twObjectIx)
   {
      bool bResult = false;
      size_t   nDash    = sId.find ('-');

      if (nDash != std::string::npos)
      {
         char        cClass = sId[0];
         const char* pIndex = sId.c_str () + nDash + 1;

         bResult = true;

         twObjectIx = (*pIndex == '?') ? OBJECTIX_IDENTITY : strtoull (pIndex, nullptr, 10);

         if      (cClass == 'R') wClass = RMAP::MAP::MAP_OBJECT_CLASS_ROOT;
         else if (cClass == 'C') wClass = RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL;
         else if (cClass == 'T') wClass = RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL;
         else if (cClass == 'P') wClass = RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL;
         else if (cClass == 'N') wClass = RMAP::MAP::MAP_OBJECT_CLASS_PANEL;
         else if (cClass == 'L') wClass = RMAP::MAP::MAP_OBJECT_CLASS_LIGHT;
         else wClass = RMAP::MAP::MAP_OBJECT_CLASS_PHYSICAL;
      }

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

   void MOCelestial_FromJson (const nlohmann::json& j, uint16_t& wClass, uint64_t& twObjectIx, RMAP::MAP::MAP_OBJECT_POD& Map_Object_Pod, std::vector<RESOURCE_SUPPLEMENT>& aSupplementary)
   {
      Map_Object_Pod = {};
      aSupplementary.clear ();
      wClass         = 0;
      twObjectIx     = OBJECTIX_ERROR;

      // Sensible decode defaults for omitted transform fields: identity orientation and unit scale 
      // (a zero quaternion / zero scale would be degenerate). Present fields below overwrite these.
      Map_Object_Pod.Transform.d4Rotation[3] = 1.0;
      Map_Object_Pod.Transform.d3Scale[0]    = 1.0;
      Map_Object_Pod.Transform.d3Scale[1]    = 1.0;
      Map_Object_Pod.Transform.d3Scale[2]    = 1.0;

      auto Vec = [] (const nlohmann::json& a, double* pd, int n)
      {
         if (a.is_array ())
         {
            for (int i = 0; i < n  &&  i < static_cast<int> (a.size ()); i++)
               pd[i] = a[i].get<double> ();
         }
      };

      auto Str = [] (const nlohmann::json& v, char* pDst, size_t nMax)
      {
         if (v.is_string ())
         {
            std::string s = v.get<std::string> ();
            size_t nLen = s.size () < nMax - 1 ? s.size () : nMax - 1;
            memcpy (pDst, s.data (), nLen);
         }
      };

      if (j.contains (NODE_KEY_HEAD))
      {
         const auto& h = j[NODE_KEY_HEAD];

         // Self accepts the human "class:index" id (preferred) or a raw composed
         // integer. Parent is never read (parentage comes from the node tree), so
         // it is ignored when absent.
         if (h.contains (NODE_KEY_HEAD_SELF))
         {
            if (h[NODE_KEY_HEAD_SELF].is_string ())
               ComposeFromId (h[NODE_KEY_HEAD_SELF].get<std::string> (), wClass, twObjectIx);
            else
            {
               RMAP::CORE::MEM::OBJECTIX ObjectIx;
               
               ObjectIx.qwComposed = h[NODE_KEY_HEAD_SELF].get<uint64_t> ();

               wClass      = ObjectIx.Class ();
               twObjectIx  = ObjectIx.ObjectIx ();
            }
         }
      }

      if (j.contains (NODE_KEY_NAME)  &&  j[NODE_KEY_NAME].is_string ())
         Name_Set (Map_Object_Pod.Name, j[NODE_KEY_NAME].get<std::string> ());

      if (j.contains (NODE_KEY_TYPE))
      {
         const auto& t = j[NODE_KEY_TYPE];
         Map_Object_Pod.Type.bType    = static_cast<uint8_t> (t.value (NODE_KEY_TYPE_TYPE,    0));
         Map_Object_Pod.Type.bSubtype = static_cast<uint8_t> (t.value (NODE_KEY_TYPE_SUBTYPE, 0));
         Map_Object_Pod.Type.bFiction = static_cast<uint8_t> (t.value (NODE_KEY_TYPE_FICTION, 0));
      }

      Map_Object_Pod.Owner.twOwner = j.value (NODE_KEY_OWNER, static_cast<uint64_t> (0));

      if (j.contains (NODE_KEY_RESOURCE))
      {
         const auto& r = j[NODE_KEY_RESOURCE];
         Map_Object_Pod.Resource.qwResource = r.value (NODE_KEY_RESOURCE_HANDLE, static_cast<uint64_t> (0));
         if (r.contains (NODE_KEY_RESOURCE_NAME))      Str (r[NODE_KEY_RESOURCE_NAME],      Map_Object_Pod.Resource.sName,      sizeof (Map_Object_Pod.Resource.sName));
         if (r.contains (NODE_KEY_RESOURCE_REFERENCE)) Str (r[NODE_KEY_RESOURCE_REFERENCE], Map_Object_Pod.Resource.sReference, sizeof (Map_Object_Pod.Resource.sReference));

         if (r.contains (NODE_KEY_RESOURCE_SUPPLEMENTARY)  &&  r[NODE_KEY_RESOURCE_SUPPLEMENTARY].is_array ())
         {
            for (const auto& jItem : r[NODE_KEY_RESOURCE_SUPPLEMENTARY])
            {
               if (jItem.is_object ())
               {
                  RESOURCE_SUPPLEMENT Supplement;

                  if (jItem.contains (NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY)  &&  jItem[NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY].is_string ())
                  {
                     Supplement.sKey = jItem[NODE_KEY_RESOURCE_SUPPLEMENTARY_KEY].get<std::string> ();
                     if (jItem.contains (NODE_KEY_RESOURCE_REFERENCE)  &&  jItem[NODE_KEY_RESOURCE_REFERENCE].is_string ())
                        Supplement.sReference = jItem[NODE_KEY_RESOURCE_REFERENCE].get<std::string> ();
                     else if (jItem.contains (NODE_KEY_RESOURCE_SUPPLEMENTARY_VALUE)  &&  jItem[NODE_KEY_RESOURCE_SUPPLEMENTARY_VALUE].is_string ())
                        Supplement.sReference = jItem[NODE_KEY_RESOURCE_SUPPLEMENTARY_VALUE].get<std::string> ();
                     if (!Supplement.sKey.empty ()  &&  !Supplement.sReference.empty ())
                        aSupplementary.push_back (std::move (Supplement));
                  }
                  else
                  {
                     for (auto it = jItem.begin (); it != jItem.end (); ++it)
                     {
                        if (it.value ().is_string ())
                        {
                           Supplement.sKey       = it.key ();
                           Supplement.sReference = it.value ().get<std::string> ();
                           if (!Supplement.sKey.empty ()  &&  !Supplement.sReference.empty ())
                              aSupplementary.push_back (Supplement);
                        }
                     }
                  }
               }
            }
         }
      }

      // Several keys share one map-object field, which Map reads by the object's
      // type. Precession (rad/tick) shares Position: Orbit.Precession is an
      // orbiting system's element rates, Tilt.Precession a body's axial
      // precession; neither object uses its Position (an orbit takes its
      // position from the ellipse, a body sits at its parent's origin). Spin (a
      // surface) and Ring (a ring) share Orbit, Orbit.Axis (a system's node axis)
      // shares fBrightness and fReflectivity, and fTemperature (a star, kelvin)
      // shares fColor. Keys are read as given, whatever the type; where two share
      // a field, the later one below wins.
      if (j.contains (NODE_KEY_TRANSFORM))
      {
         const auto& tr = j[NODE_KEY_TRANSFORM];
         if (tr.contains (NODE_KEY_TRANSFORM_POSITION)) Vec (tr[NODE_KEY_TRANSFORM_POSITION], Map_Object_Pod.Transform.d3Position, 3);
         if (tr.contains (NODE_KEY_TRANSFORM_ROTATION)) Vec (tr[NODE_KEY_TRANSFORM_ROTATION], Map_Object_Pod.Transform.d4Rotation, 4);
         if (tr.contains (NODE_KEY_TRANSFORM_SCALE))    Vec (tr[NODE_KEY_TRANSFORM_SCALE],    Map_Object_Pod.Transform.d3Scale,    3);
      }

      if (j.contains (NODE_KEY_ORBIT))
      {
         const auto& o = j[NODE_KEY_ORBIT];
         Map_Object_Pod.Orbit.Celestial.dtxPeriod = o.value (NODE_KEY_ORBIT_PERIOD, static_cast<int64_t> (0));
         Map_Object_Pod.Orbit.Celestial.dtxOrigin = o.value (NODE_KEY_ORBIT_ORIGIN, static_cast<int64_t> (0));
         Map_Object_Pod.Orbit.Celestial.dA       = o.value (NODE_KEY_ORBIT_A, 0.0);
         Map_Object_Pod.Orbit.Celestial.dB       = o.value (NODE_KEY_ORBIT_B, 0.0);
         if (o.contains (NODE_KEY_ORBIT_PRECESSION)) Vec (o[NODE_KEY_ORBIT_PRECESSION], Map_Object_Pod.Transform.d3Position, 3);
      }

      if (j.contains (NODE_KEY_TILT)  &&  j[NODE_KEY_TILT].contains (NODE_KEY_TILT_PRECESSION))
         Vec (j[NODE_KEY_TILT][NODE_KEY_TILT_PRECESSION], Map_Object_Pod.Transform.d3Position, 3);

      if (j.contains (NODE_KEY_SPIN))
      {
         const auto& s = j[NODE_KEY_SPIN];
         Map_Object_Pod.Orbit.Celestial.dtxPeriod = s.value (NODE_KEY_SPIN_PERIOD, static_cast<int64_t> (0));
         Map_Object_Pod.Orbit.Celestial.dtxOrigin = s.value (NODE_KEY_SPIN_ORIGIN, static_cast<int64_t> (0));
      }

      if (j.contains (NODE_KEY_RING))
      {
         const auto& r = j[NODE_KEY_RING];
         Map_Object_Pod.Orbit.Celestial.dA = r.value (NODE_KEY_RING_OUTER, 0.0);
         Map_Object_Pod.Orbit.Celestial.dB = r.value (NODE_KEY_RING_INNER, 0.0);
      }

      if (j.contains (NODE_KEY_BOUND))
         Vec (j[NODE_KEY_BOUND], Map_Object_Pod.Bound.d3Max, 3);

      if (j.contains (NODE_KEY_PROPERTIES))
      {
         const auto& p = j[NODE_KEY_PROPERTIES];

         // The 32-byte Properties region is class-tagged. A panel writes
         // PANEL_PROPERTIES over the whole region; light and celestial keep
         // their own members (fColor sits at the same offset in both).

         if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
         {
            auto IntField = [] (const nlohmann::json& jObj, const char* szKey) -> int
            {
               int nValue = 0;
               if (jObj.contains (szKey)  &&  jObj[szKey].is_number ())
                  nValue = static_cast<int> (jObj[szKey].get<double> ());
               return nValue;
            };

            int nWidth     = IntField (p, NODE_KEY_PANEL_WIDTH);
            int nHeight    = IntField (p, NODE_KEY_PANEL_HEIGHT);
            int nScale     = IntField (p, NODE_KEY_PANEL_SCALE);
            int nBillboard = IntField (p, NODE_KEY_PANEL_BILLBOARD);
            int nDensity   = IntField (p, NODE_KEY_PANEL_DENSITY);
            int nFilter    = IntField (p, NODE_KEY_PANEL_FILTER);

            if (nWidth < 0) nWidth = 0;
            if (nHeight < 0) nHeight = 0;
            if (nWidth > PANEL_TEX_MAX) nWidth = PANEL_TEX_MAX;
            if (nHeight > PANEL_TEX_MAX) nHeight = PANEL_TEX_MAX;
            if (nScale != PANEL_PROPERTIES::kNODE) nScale = PANEL_PROPERTIES::kFOV;
            if (nBillboard != PANEL_PROPERTIES::kCAMERA  &&  nBillboard != PANEL_PROPERTIES::kOFF)
               nBillboard = PANEL_PROPERTIES::kWORLD;
            if (nDensity < 0) nDensity = 0;
            if (nDensity > PANEL_DENSITY_MAX) nDensity = PANEL_DENSITY_MAX;
            if (nFilter != PANEL_PROPERTIES::kNEAREST  &&  nFilter != PANEL_PROPERTIES::kLINEAR)
               nFilter = PANEL_PROPERTIES::kMIPMAP;

            PANEL_PROPERTIES Panel = {};
            Panel.nWidth     = static_cast<uint16_t> (nWidth);
            Panel.nHeight    = static_cast<uint16_t> (nHeight);
            Panel.bScale     = static_cast<uint8_t> (nScale);
            Panel.bBillboard = static_cast<uint8_t> (nBillboard);
            Panel.bDensity   = static_cast<uint8_t> (nDensity);
            Panel.bFilter    = static_cast<uint8_t> (nFilter);
            memcpy (&Map_Object_Pod.Properties, &Panel, sizeof (Panel));
         }
         else
         {
            if (wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
            {
               Map_Object_Pod.Properties.Light.fBrightness   = p.value (NODE_KEY_LIGHT_BRIGHTNESS,    0.0f);
               Map_Object_Pod.Properties.Light.fOpeningAngle = p.value (NODE_KEY_LIGHT_ANGLE_OPENING, 0.0f);
               Map_Object_Pod.Properties.Light.fFalloffAngle = p.value (NODE_KEY_LIGHT_ANGLE_FALLOFF, 0.0f);
            }
            else
            {
               Map_Object_Pod.Properties.Celestial.fMass         = p.value (NODE_KEY_CELESTIAL_MASS,         0.0f);
               Map_Object_Pod.Properties.Celestial.fGravity      = p.value (NODE_KEY_CELESTIAL_GRAVITY,      0.0f);
               Map_Object_Pod.Properties.Celestial.fBrightness   = p.value (NODE_KEY_CELESTIAL_BRIGHTNESS,   0.0f);
               Map_Object_Pod.Properties.Celestial.fReflectivity = p.value (NODE_KEY_CELESTIAL_REFLECTIVITY, 0.0f);
            }

            // fColor is authored as an ordinary 0xRRGGBB colour -- a decimal integer
            // (e.g. 3368601) or a hex string ("0x336699" or "#336699"). Its 24 bits
            // are stored verbatim into the float field, because the engine reads
            // fColor's bits (not its numeric value) as the colour. Absent leaves it 0,
            // which the light path treats as "default white". fColor sits at the same
            // offset in both members, so either alias writes the right bytes.
            uint32_t nColor = 0;

            if (p.contains (NODE_KEY_PROPERTIES_COLOR))
            {
               const auto& c = p[NODE_KEY_PROPERTIES_COLOR];

               if (c.is_string ())
               {
                  std::string sColor  = c.get<std::string> ();
                  size_t      nOffset = 0;

                  if (!sColor.empty ()  &&  sColor[0] == '#')
                     nOffset = 1;
                  else if (sColor.size () >= 2  &&  sColor[0] == '0'  &&  (sColor[1] == 'x'  ||  sColor[1] == 'X'))
                     nOffset = 2;

                  nColor = static_cast<uint32_t> (strtoul (sColor.c_str () + nOffset, nullptr, 16));
               }
               else if (c.is_number ())
               {
                  nColor = static_cast<uint32_t> (c.get<double> ());
               }
            }

            if (p.contains (NODE_KEY_CELESTIAL_TEMPERATURE)  &&  p[NODE_KEY_CELESTIAL_TEMPERATURE].is_number ())
               nColor = static_cast<uint32_t> (p[NODE_KEY_CELESTIAL_TEMPERATURE].get<double> ());

            memcpy (&Map_Object_Pod.Properties.Celestial.fColor, &nColor, sizeof (float));
         }
      }

      // After Properties, which always writes fBrightness and fReflectivity.
      if (j.contains (NODE_KEY_ORBIT)  &&  j[NODE_KEY_ORBIT].contains (NODE_KEY_ORBIT_AXIS))
      {
         double d2Axis[2] = {};

         Vec (j[NODE_KEY_ORBIT][NODE_KEY_ORBIT_AXIS], d2Axis, 2);
         Map_Object_Pod.Properties.Celestial.fBrightness   = static_cast<float> (d2Axis[0]);
         Map_Object_Pod.Properties.Celestial.fReflectivity = static_cast<float> (d2Axis[1]);
      }
   }
}
