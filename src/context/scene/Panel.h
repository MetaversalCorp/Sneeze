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

#ifndef SNEEZE_SCENE_PANEL_H
#define SNEEZE_SCENE_PANEL_H

#include <nlohmann/json.hpp>

#include <map>
#include <set>
#include <string>

namespace SNEEZE
{
   // ------------------------------------------------------------------------
   // PANEL - controls and windows that a fabric's module has laid out, made safe
   // for the HUD to draw. Hud.md has the form they take ("Controls").
   //
   // Only what is known is copied, and only when it is of the right type. Every
   // control and window is renamed with the fabric's own prefix, so a module can
   // neither read nor set the browser's controls, nor another fabric's, and what
   // its buttons do is limited to telling it, and to opening its own windows.
   //
   // One thread at a time.
   // ------------------------------------------------------------------------

   class PANEL
   {
   public:
      static constexpr size_t CONTROL_MAX = 400;     // in the panel and its windows together
      static constexpr size_t WINDOW_MAX  = 16;
      static constexpr size_t PAGE_MAX    = 32;      // in one window
      static constexpr size_t LIST_MAX    = 64;      // the options, stops, colors, keys, or buttons of one control
      static constexpr size_t NAME_LENGTH    = 64;      // bytes of an sId
      static constexpr int    DEPTH_MAX   = 3;       // menus inside menus

      // sPrefix goes before every name. sOwner is whose the windows say they are.
      PANEL (const std::string& sPrefix, const std::string& sOwner);

      // { Control, Window }, in place of what there was. What the user had set
      // stays, for each control that is still there and gives no Value. False when
      // it is malformed, and then nothing has changed and sError says how.
      bool Layout (const nlohmann::json& jFrom, std::string& sError);

      // { <sId>: <value> }. Names that are no control's are passed over.
      bool Value  (const nlohmann::json& jFrom, std::string& sError);

      // What the user did to a control, by the name the HUD has for it. False when
      // it is not one of these. sId is then the module's own name for it.
      bool Event  (const std::string& sName, const nlohmann::json& jValue, std::string& sId);

      // { Control, Window, Value }, as the HUD takes them.
      const nlohmann::json& Content () const;
      const std::string&    Owner   () const;

   private:
      struct WORK
      {
         nlohmann::json                     jValue = nlohmann::json::object ();
         std::map<std::string, std::string> mapKind;
         std::set<std::string>              setConfirm;
         size_t                             nControl = 0;
         std::string                        sError;
      };

      nlohmann::json Control_List (const nlohmann::json& jFrom, int nDepth, WORK& Work) const;
      nlohmann::json Control      (const nlohmann::json& jFrom, int nDepth, WORK& Work) const;
      nlohmann::json Window       (const nlohmann::json& jFrom, WORK& Work) const;
      std::string    Act          (const nlohmann::json& jFrom, WORK& Work) const;

      std::string                        m_sPrefix;
      std::string                        m_sOwner;
      nlohmann::json                     m_jContent;
      std::map<std::string, std::string> m_mapKind;      // each control's sKind, by its full name
      std::set<std::string>              m_setConfirm;   // those whose value only the module changes
   };
}

#endif // SNEEZE_SCENE_PANEL_H
