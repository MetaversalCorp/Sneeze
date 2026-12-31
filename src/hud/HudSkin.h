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

#ifndef SNEEZE_HUD_HUDSKIN_H
#define SNEEZE_HUD_HUDSKIN_H

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace SNEEZE
{
   // The skins that are built in, as JSON.
   extern const char* const HUD_SKIN_DEFAULT;
   extern const char* const HUD_SKIN_DAYLIGHT;

   // How the HUD looks and where its items go, read from JSON. A skin gives only
   // what it changes: the rest comes from the default skin. A skin can come from
   // anywhere, so nothing in it reaches RmlUi unchecked, and what it leaves out
   // or gets wrong falls back or is ignored, with a warning.
   class HUD::SKIN
   {
   public:
      enum eEDGE
      {
         kEDGE_TOP = 0,
         kEDGE_BOTTOM,
         kEDGE_LEFT,
         kEDGE_RIGHT,
      };

      // Where an item goes: an edge of the HUD's rectangle and a percentage along
      // it, from the left or the top. Items at one place line up by nOrder.
      struct PLACE
      {
         eEDGE eEdge  = kEDGE_TOP;
         float fAlong = 0.0f;
         int   nOrder = 0;
      };

      SKIN ();

      // False when it is not a skin, and then this one stays as it was.
      bool Load (const std::string& sJson);

      const std::string&              Name    () const;
      const std::vector<std::string>& Warning () const;

      // The skin as RmlUi styles.
      const std::string& Style () const;

      // An icon's character, as RML.
      std::string Icon (const std::string& sName) const;

      PLACE Place  (const std::string& sItem, bool bNarrow) const;
      float Margin () const;
      float Gap    () const;

      // The side of a square button.
      float Button () const;

   private:
      nlohmann::json           m_jSkin;
      std::string              m_sName;
      std::string              m_sStyle;
      std::vector<std::string> m_asWarning;

      nlohmann::json Resolve     (const nlohmann::json& jValue) const;
      float          Number      (const nlohmann::json& jBlock, const char* szKey, float fDefault) const;
      std::string    Property    (const std::string& sKey, const nlohmann::json& jValue, const std::string& sWhere);
      std::string    Rule        (const std::string& sSelector, const nlohmann::json& jBlock, const std::string& sWhere);
      void           Style_Build ();
   };
}

#endif // SNEEZE_HUD_HUDSKIN_H
