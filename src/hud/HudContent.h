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

#include <deque>
#include <map>
#include <set>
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
   // kept here and never in the markup. The HUD itself follows three more:
   // "grip", a handle that sizes or zooms the HUD; "hold", an act done when the
   // button is held down; and "spot", a place in a row whose icons can be moved.
   // Two more are for side menus: "hover", an act done when the pointer rests on
   // it, and "beside", the id of the element it is to be put next to.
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

      static constexpr float ADJUST_TRACK = 220.0f;    // the zoom slider's length while the HUD is being sized, pixels at 1x

      CONTENT (HUD* pHud, ENGINE* pEngine);

      static const std::vector<REGION>& Region ();

      const SKIN& Skin () const;

      // What the host supplies, in place of what had that name: see
      // HUD::Content.
      void Give (const std::string& sName, const nlohmann::json& jContent);

      // What the user has done that is the host's to act on, oldest first.
      bool Event_Take (HUD::EVENT& Event);

      // What the user has chosen for the HUD, as the engine has it now. True
      // when it is not what it was.
      bool Config (const ENGINE::HUD_CHOICE& Hud);

      // Whether the HUD is off, when only what the host opened in it is shown.
      // True when it is not what it was.
      bool Alone (bool bAlone);

      // The size of the HUD's rectangle, dp, and the display's own scale.
      void Room (float fRoomX, float fRoomY, float fScale);

      // Changes whenever Document would give something else.
      const std::string& Key () const;

      // The document, with every region empty.
      std::string Document () const;
      std::string Markup   (const std::string& sRegion) const;

      void        Act        (const std::string& sAct);
      void        Slide      (const std::string& sId, float fValue);
      std::string Value_Text (const std::string& sId) const;

      // What a field holds. Type is what the user has changed it to, and Enter
      // is the key. What is typed in a control also counts as soon as the user
      // does anything else here.
      std::string Field_Text (const std::string& sField) const;
      void        Type       (const std::string& sField, const std::string& sText);
      void        Enter      (const std::string& sField);

      // The field that should have the focus now, once, or empty for none. False,
      // and sField left alone, when it is to stay where it is.
      bool        Focus_Take (std::string& sField, bool& bAll);

      // The field that has the focus, however it came by it.
      void        Focused    (const std::string& sField);

      // Closes whatever a click elsewhere closes. Windows stay.
      void Dismiss ();

      // Closes everything, windows and the main menu too, and forgets what was
      // typed.
      void Close_All ();

      // Whether there is something for Escape to close.
      bool IsOpen () const;

      // Whether anything is open at all.
      bool IsInUse () const;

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
      ENGINE*               m_pEngine;
      std::deque<EVENT>     m_aEvent;
      nlohmann::json        m_jConfig;         // the user's choices for the HUD, by control id
      SKIN                  m_Skin;
      nlohmann::json        m_jSample;
      nlohmann::json        m_jContent;        // what the HUD shows: the host's, and the samples when they are on
      nlohmann::json        m_jWindow;
      nlohmann::json        m_jValue;          // each control's value, by its id
      std::string           m_sKey;
      int                   m_nSkin;
      float                 m_fRoomX;
      float                 m_fRoomY;
      float                 m_fScale;
      bool                  m_bAlone;
      bool                  m_bSample;
      bool                  m_bAdjust;         // the HUD is being sized
      bool                  m_bMenu;
      bool                  m_bFull;
      ePOPUP                m_ePopup;
      int                   m_nMore;           // the thing found whose side menu is open, or -1
      int                   m_nTime;           // which of the host's clocks the quick menu shows
      int                   m_nTask;           // the one whose menu is open, or -1
      std::set<std::string> m_setMenu;         // the menus inside menus that are open
      bool                  m_bCopresence;     // a fabric has the space in the quick menu
      bool                  m_bNub;            // the nub is open
      bool                  m_bAddress;        // the drawer shows the history
      bool                  m_bDetails;        // the drawer shows a fabric's details
      std::string           m_sDetails;        // the URL of the overlay they are of, or empty for the primary's
      bool                  m_bAdd;            // the drawer shows the directory
      bool                  m_bEdit;           // the drawer's icons can be removed and moved
      int                   m_nPick;           // the overlay being asked about, or -1
      std::string           m_sFind;           // the URL of the one that could be added, or empty
      std::string           m_sWindow_Told;    // as the host knows it
      bool                  m_bQuick_Told;
      bool                  m_bSearch_Told;
      std::string           m_sWindow;         // the window open, or empty
      int                   m_nPage;           // -1: the tiles or the list
      double                m_dBanner_End;     // HUD time, or negative when there is none
      bool                  m_bFocus;          // the focus is to change
      std::string           m_sFocus;          // the field to give it to, or empty for none
      bool                  m_bFocus_All;      // and select what it holds

      std::map<std::string, std::string> m_mapText;   // by field

      static std::string    Escape         (const std::string& sText);
      static std::string    Text           (const nlohmann::json& jBlock, const char* szKey);
      static bool           Flag           (const nlohmann::json& jBlock, const char* szKey);
      static std::string    Color          (const nlohmann::json& jBlock);
      static std::string    Dp             (float fValue);
      static std::string    Initial        (const std::string& sName);
      static std::string    Digits         (const std::string& sText);

      std::string           Icon           (const std::string& sName, const std::string& sClass = "") const;
      std::string           Mark           (const nlohmann::json& jBlock, const char* szName = "sName") const;
      std::string           Chip           (const nlohmann::json& jBlock) const;
      std::string           Logo           (const nlohmann::json& jBlock) const;
      std::string           Who            (const nlohmann::json& jBlock, const char* szNote, bool bList) const;
      std::string           Px             (float fValue) const;
      std::string           Button         (const std::string& sIcon, const std::string& sAct, const std::string& sClass = "") const;
      std::string           Action         (const std::string& sLabel, const std::string& sIcon, const std::string& sAct, const std::string& sClass = "") const;
      std::string           Popup          (const std::string& sItem, float fWidth, const std::string& sBody, const std::string& sClass = "panel") const;

      bool                  IsNarrow       () const;
      bool                  IsShown        (const std::string& sItem) const;
      bool                  IsOn           (const std::string& sId) const;
      std::string           Choice         (const std::string& sId) const;
      eDIALOG               Dialog         () const;
      void                  Window_Size    (float& fWidth, float& fHeight) const;
      const nlohmann::json* Control_Find   (const std::string& sId, const std::string& sKind = "") const;
      std::string           Number_Text    (const nlohmann::json& jControl) const;
      void                  Typed_Take     ();
      std::string           Primary_Url    () const;
      const nlohmann::json* Item           (const char* szList, int nIndex) const;
      void                  Key_Update     ();
      void                  Sample_Update  ();
      void                  Drawer_Open    (bool bHistory);
      void                  Find           (const std::string& sUrl);
      void                  Skin_Choose    (int nSkin);
      void                  Close          ();
      void                  Value_Set      (const std::string& sId, const nlohmann::json& jValue);
      void                  Config_Set     (const ENGINE::HUD_CHOICE& Hud);
      void                  Event          (const std::string& sId, const nlohmann::json& jValue = nlohmann::json ());
      double                Slider_Value   (const nlohmann::json& jControl, double dPosition) const;
      double                Slider_Place   (const nlohmann::json& jControl, double dValue) const;
      void                  Focus          (const std::string& sField, bool bAll);
      float                 Search_Room    () const;
      void                  Search_Give    (const nlohmann::json& jSearch);
      void                  Copresence_Give (const nlohmann::json& jPanel);
      void                  Value_Default  (const nlohmann::json& jList);

      std::string           Search         () const;
      std::string           Search_Placeholder () const;
      std::string           Search_Found   () const;
      std::string           Search_Item    (int nIndex) const;
      std::string           Search_More    () const;
      std::string           History        (const std::string& sQuery) const;
      std::string           Overlays       () const;
      std::string           Details        () const;
      std::string           Directory      () const;
      std::string           Found          () const;
      std::string           Quick          () const;
      std::string           Times          () const;
      std::string           Knob           () const;
      std::string           Drawer         () const;
      std::string           Notices        () const;
      std::string           Notice         (const nlohmann::json& jNotice, const std::string& sAct_Close) const;
      std::string           Menu           () const;
      std::string           Main           () const;
      std::string           Taskbar        () const;
      std::string           Window         () const;
      std::string           Page           () const;
      std::string           Page_Index     () const;
      std::string           Page_List      () const;
      std::string           Control        (const nlohmann::json& jControl) const;
      std::string           Control_List   (const nlohmann::json& jList) const;
      std::string           Row            (const nlohmann::json& jControl) const;
      std::string           Row_List       (const nlohmann::json& jList) const;
      std::string           Slider         (const nlohmann::json& jControl) const;
      std::string           Option_List    (const nlohmann::json& jControl) const;
      std::string           Adjust         () const;
   };
}

#endif // SNEEZE_HUD_HUDCONTENT_H
