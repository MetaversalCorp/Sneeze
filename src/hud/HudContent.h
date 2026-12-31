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

#ifndef SNEEZE_HUD_HUDCONTENT_H
#define SNEEZE_HUD_HUDCONTENT_H

#include "HudSkin.h"

#include <nlohmann/json.hpp>

#include <map>
#include <string>
#include <vector>

namespace SNEEZE
{
   // The made-up content, as JSON.
   extern const char* const HUD_SAMPLE;
   extern const char* const HUD_SAMPLE_WINDOW;

   // What the HUD shows, and what is open, chosen, and switched on. It writes the
   // RML and never touches RmlUi: the HUD asks for each region's markup and puts
   // it in the document when it differs from what is there.
   //
   // An element that does something when clicked has an "act" attribute, a verb
   // and usually an argument ("open:settings"). A slider has "slide", the name of
   // its value. A text field has "field", its name, and what is typed in it is
   // kept here and never in the markup.
   //
   // One thread at a time.
   class HUD::CONTENT
   {
   public:
      struct REGION
      {
         const char* szId;
         const char* szParent;    // the region whose markup holds it, or null
      };

      explicit CONTENT (HUD* pHud);

      static const std::vector<REGION>& Region ();

      const SKIN& Skin () const;

      // The size of the HUD's rectangle, dp.
      void Room (float fRoomX, float fRoomY);

      // Changes whenever Document would give something else.
      const std::string& Key () const;

      // The document, with every region empty.
      std::string Document () const;
      std::string Markup   (const std::string& sRegion) const;

      void        Act        (const std::string& sAct);
      void        Slide      (const std::string& sId, float fValue);
      std::string Value_Text (const std::string& sId) const;

      // What a field holds. Type is what the user has changed it to, and Enter
      // is the key.
      std::string Field_Text (const std::string& sField) const;
      void        Type       (const std::string& sField, const std::string& sText);
      void        Enter      (const std::string& sField);

      // The field that should have the focus now, once. False, and sField left
      // alone, when it is to stay where it is.
      bool        Focus_Take (std::string& sField, bool& bAll);

      // Closes whatever a click elsewhere closes. Windows stay.
      void Dismiss ();

      // Closes everything, windows and the main menu too, and forgets what was
      // typed.
      void Close_All ();

      // Whether there is something for Dismiss to close.
      bool IsOpen () const;

      // Seconds until something changes by itself, or a negative number. Tick
      // makes what is due happen.
      double Delay () const;
      void   Tick  ();

   private:
      enum ePOPUP
      {
         kPOPUP_NONE = 0,
         kPOPUP_SEARCH,
         kPOPUP_QUICK,
         kPOPUP_NOTICES,
         kPOPUP_DRAWER,
         kPOPUP_TASK,
      };

      enum eDIALOG
      {
         kDIALOG_TABS = 0,
         kDIALOG_TILES,
         kDIALOG_LIST,
      };

      HUD*                  m_pHud;
      SKIN                  m_Skin;
      nlohmann::json        m_jSample;
      nlohmann::json        m_jWindow;
      nlohmann::json        m_jValue;          // each control's value, by its id
      std::string           m_sKey;
      int                   m_nSkin;
      float                 m_fRoomX;
      float                 m_fRoomY;
      bool                  m_bMenu;
      bool                  m_bMuted;
      bool                  m_bDeaf;
      bool                  m_bFull;
      ePOPUP                m_ePopup;
      int                   m_nTarget;         // the innermost fabric asked
      int                   m_nResult;         // the one whose card is open, or -1
      int                   m_nTask;           // the one whose menu is open, or -1
      std::string           m_sSubmenu;
      bool                  m_bNub;            // the nub is open
      bool                  m_bAddress;        // the drawer shows the URL box and the history
      bool                  m_bAdd;            // the drawer shows the directory
      bool                  m_bEdit;           // the drawer's icons can be removed
      int                   m_nPick;           // the overlay being asked about, or -1
      std::string           m_sWindow;         // the window open, or empty
      int                   m_nPage;           // -1: the tiles or the list
      double                m_dBanner_End;     // HUD time, or negative when there is none
      bool                  m_bAsked;          // the fabrics have been asked for what the search field holds
      std::string           m_sFocus;          // the field to give the focus, or empty
      bool                  m_bFocus_All;      // and select what it holds

      std::map<std::string, std::string> m_mapText;   // by field

      static std::string    Escape         (const std::string& sText);
      static std::string    Text           (const nlohmann::json& jBlock, const char* szKey);
      static bool           Flag           (const nlohmann::json& jBlock, const char* szKey);
      static std::string    Color          (const nlohmann::json& jBlock);
      static std::string    Dp             (float fValue);

      std::string           Icon           (const std::string& sName, const std::string& sClass = "") const;
      std::string           Button         (const std::string& sIcon, const std::string& sAct, const std::string& sClass = "") const;
      std::string           Action         (const std::string& sLabel, const std::string& sIcon, const std::string& sAct, const std::string& sClass = "") const;
      std::string           Popup          (const std::string& sItem, float fWidth, const std::string& sBody, const std::string& sClass = "panel") const;

      bool                  IsNarrow       () const;
      bool                  IsShown        (const std::string& sItem) const;
      bool                  IsOn           (const std::string& sId) const;
      std::string           Choice         (const std::string& sId) const;
      eDIALOG               Dialog         () const;
      void                  Window_Size    (float& fWidth, float& fHeight) const;
      const nlohmann::json* Control_Find   (const std::string& sId) const;
      void                  Key_Update     ();
      void                  Skin_Choose    (int nSkin);
      void                  Close          ();
      void                  Value_Set      (const std::string& sId, const nlohmann::json& jValue);
      void                  Focus          (const std::string& sField, bool bAll);
      float                 Search_Room    () const;

      std::string           Search         () const;
      std::string           Search_Found   () const;
      std::string           Search_Result  () const;
      std::string           History        (const std::string& sQuery, bool bForget) const;
      std::string           Directory      () const;
      std::string           Quick          () const;
      std::string           Knob           () const;
      std::string           Drawer         () const;
      std::string           Notices        () const;
      std::string           Notice         (const nlohmann::json& jNotice, const std::string& sAct_Close) const;
      std::string           Menu           () const;
      std::string           Main           () const;
      std::string           Taskbar        () const;
      std::string           Task_Menu      (const nlohmann::json& jMenu) const;
      std::string           Window         () const;
      std::string           Page           () const;
      std::string           Page_Index     () const;
      std::string           Page_List      () const;
      std::string           Control        (const nlohmann::json& jControl) const;
      std::string           Outline        () const;
   };
}

#endif // SNEEZE_HUD_HUDCONTENT_H
