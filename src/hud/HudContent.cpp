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

#include "Hud.h"
#include "HudContent.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace SNEEZE;

static constexpr float ZOOM_STEP      = 0.1f;
static constexpr float EXTENT_STEP    = 0.1f;
static constexpr float NARROW_ROOM    = 640.0f;    // dp: a HUD under this takes the skin's narrow layout
static constexpr float SEARCH_MIN     = 140.0f;    // the search field beside its button; with less room than this it goes in the panel
static constexpr float SEARCH_MAX     = 300.0f;
static constexpr float SEARCH_ENDS    = 78.0f;     // the search bar's two buttons, padding, and border
static constexpr float KNOB_HALF      = 90.0f;     // kept clear for the knob, on each side of the middle
static constexpr float WINDOW_WIDTH   = 760.0f;
static constexpr float WINDOW_HEIGHT  = 520.0f;
static constexpr float WINDOW_BAR     = 60.0f;     // the title's row
static constexpr float WINDOW_NAV     = 190.0f;
static constexpr float WINDOW_PADDING = 16.0f;
static constexpr float TILE_WIDTH     = 150.0f;    // at least
static constexpr float TILE_GAP       = 10.0f;
static constexpr float TASK_SIZE      = 46.0f;     // a taskbar icon and the gap after it
static constexpr float TASK_EDGE      = 14.0f;     // the taskbar's own padding and border, both ends
static constexpr float NUB_LENGTH     = 60.0f;
static constexpr float NUB_WIDTH      = 28.0f;
static constexpr int   TAB_MAX        = 5;         // more pages than this become tiles
static constexpr int   TASK_MIN       = 3;         // fewer icons than this and the taskbar is a nub
static constexpr int   TASK_MORE      = -2;        // m_nTask when the icons that did not fit are open
static constexpr double BANNER_TIME   = 6.0;       // seconds

namespace
{
   const char* const s_aszSkin[] = { HUD_SKIN_DEFAULT, HUD_SKIN_DAYLIGHT, };

   constexpr int SKIN_COUNT = 2;

   const char* const s_aszItem[] = { "search", "quick", "knob", "notices", "profile", "menu", "main", "taskbar", "full", };

   // What no skin can change: how things are laid out inside, and the marks
   // that say whose a thing is.
   const char* const STRUCTURE =
      "body { display: block; width: 100%; height: 100%; font-weight: 400; }\n"
      "div { display: block; box-sizing: border-box; }\n"
      "span { box-sizing: border-box; }\n"
      "input { box-sizing: border-box; }\n"
      "[act] { cursor: pointer; }\n"
      ".off { display: none; }\n"
      ".fill { position: absolute; left: 0; top: 0; right: 0; bottom: 0; pointer-events: none; }\n"
      ".strip { position: absolute; display: flex; pointer-events: none; }\n"
      ".strip.top, .strip.bottom { flex-direction: row; }\n"
      ".strip.left, .strip.right { flex-direction: column; }\n"
      ".strip.top { align-items: flex-start; }\n"
      ".strip.left { align-items: flex-start; }\n"
      ".strip.bottom, .strip.right { align-items: flex-end; }\n"
      ".item { position: relative; display: flex; flex-shrink: 0; pointer-events: auto; }\n"
      ".item.off { display: none; }\n"
      ".flow { display: flex; flex-direction: row; align-items: center; column-gap: 8dp; }\n"
      ".stack { display: flex; flex-direction: column; row-gap: 8dp; }\n"
      ".grow { flex: 1 1 0; min-width: 0; }\n"
      ".still { flex-shrink: 0; }\n"
      ".cut { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }\n"
      ".gap { height: 8dp; }\n"
      ".icon { display: block; flex-shrink: 0; font-family: \"Material Symbols Outlined\"; font-weight: 400; line-height: 1; white-space: nowrap; }\n"
      ".icon.small { font-size: 16dp; }\n"
      ".button, .app, .overlay { display: flex; flex-shrink: 0; align-items: center; justify-content: center; position: relative; }\n"
      ".button.plain { background-color: transparent; border-width: 0; width: 32dp; height: 32dp; }\n"
      ".chain, .crumb, .knob, .tab, .action, .option { display: flex; flex-direction: row; flex-shrink: 0; align-items: center; white-space: nowrap; }\n"
      ".knob { column-gap: 6dp; }\n"
      ".tab { column-gap: 10dp; }\n"
      ".action { column-gap: 6dp; }\n"
      ".row, .entry { display: flex; flex-direction: row; align-items: center; column-gap: 10dp; }\n"
      ".tile { display: flex; flex-direction: column; row-gap: 6dp; }\n"
      ".tiles { display: flex; flex-direction: row; flex-wrap: wrap; gap: 10dp; }\n"
      ".pop { position: absolute; overflow-x: hidden; overflow-y: auto; }\n"
      ".badge { position: absolute; right: -4dp; top: -4dp; width: 12dp; height: 12dp; }\n"
      ".cross { position: absolute; right: -6dp; top: -6dp; width: 20dp; height: 20dp; display: flex; align-items: center; justify-content: center; border-radius: 10dp; }\n"
      ".cross.badge { width: 20dp; height: 20dp; }\n"
      ".line { height: 1dp; margin: 6dp 0; }\n"
      ".taskbar { display: flex; flex-direction: column; align-items: center; row-gap: 6dp; }\n"
      ".taskbar.across { flex-direction: row; column-gap: 6dp; }\n"
      ".slot { position: relative; flex-shrink: 0; }\n"
      ".nub { display: flex; align-items: center; justify-content: center; position: relative; }\n"
      ".window { display: flex; flex-direction: column; pointer-events: auto; overflow: hidden; }\n"
      ".bar { display: flex; flex-direction: row; align-items: center; column-gap: 10dp; flex-shrink: 0; padding: 0 12dp 0 18dp; }\n"
      ".halves { display: flex; flex-direction: row; }\n"
      ".nav { display: flex; flex-direction: column; row-gap: 4dp; flex-shrink: 0; padding: 0 0 14dp 12dp; }\n"
      ".page { overflow-x: hidden; overflow-y: auto; padding: 0 16dp 16dp 16dp; flex: 1 1 0; }\n"
      ".switch { position: relative; flex-shrink: 0; }\n"
      ".pip { position: absolute; left: 3dp; top: 3dp; }\n"
      ".switch.on .pip { left: 21dp; }\n"
      ".options { display: flex; flex-direction: row; flex-wrap: wrap; gap: 6dp; }\n"
      ".disc { display: flex; flex-shrink: 0; align-items: center; justify-content: center; width: 36dp; height: 36dp; border-radius: 18dp; color: #ffffff; font-weight: 600; }\n"
      ".chip { display: flex; flex-shrink: 0; align-items: center; justify-content: center; width: 32dp; height: 32dp; border-radius: 8dp; color: #ffffff; }\n"
      ".spot { display: flex; flex-direction: column; align-items: center; row-gap: 4dp; width: 84dp; position: relative; }\n"
      ".swatch { flex-shrink: 0; }\n"
      ".shield { position: absolute; right: 2dp; bottom: 2dp; }\n"
      ".meter { height: 6dp; margin-top: 8dp; border-radius: 3dp; overflow: hidden; }\n"
      ".meter div { height: 6dp; }\n"
      ".corner { position: absolute; width: 28dp; height: 28dp; }\n"
      "input.text { display: block; width: 100%; height: 36dp; line-height: 18dp; cursor: text; tab-index: auto; }\n"
      ".field { position: relative; }\n"
      ".chain .field input.text { background-color: transparent; border-width: 0; padding: 9dp 10dp; }\n"
      ".crumbs { display: flex; flex-direction: row; flex-wrap: wrap; align-items: center; }\n"
      ".hint { position: absolute; left: 12dp; right: 12dp; top: 0; height: 36dp; line-height: 36dp; pointer-events: none; }\n"
      "input.range { display: block; width: 100%; height: 20dp; margin-top: 4dp; cursor: pointer; }\n"
      "input slidertrack { display: block; height: 4dp; margin-top: 8dp; }\n"
      "input sliderprogress { display: block; height: 4dp; }\n"
      "input sliderbar { display: block; width: 16dp; height: 16dp; margin-top: 2dp; }\n"
      "input sliderarrowdec, input sliderarrowinc { display: block; width: 0; height: 0; }\n"
      "scrollbarvertical { width: 10dp; }\n"
      "scrollbarvertical slidertrack { display: block; width: 10dp; }\n"
      "scrollbarvertical sliderbar { display: block; width: 6dp; min-height: 24dp; margin-left: 2dp; }\n"
      "scrollbarvertical sliderarrowdec, scrollbarvertical sliderarrowinc { display: block; width: 0; height: 0; }\n"
      "scrollbarhorizontal { width: 0; height: 0; }\n";

   std::string Tag (const std::string& sClass, const std::string& sBody, const std::string& sAttribute = "")
   {
      return "<div class=\"" + sClass + "\"" + (sAttribute.empty () ? "" : " " + sAttribute) + ">" + sBody + "</div>";
   }

   std::string Act_Text (const std::string& sAct)
   {
      return "act=\"" + sAct + "\"";
   }

   std::string Style (const std::string& sStyle)
   {
      return "style=\"" + sStyle + "\"";
   }

   // RmlUi has no hints, so an empty field's is an element over it.
   std::string Field_Tag (const std::string& sField, const std::string& sHint)
   {
      return Tag ("field", "<input type=\"text\" class=\"text\" field=\"" + sField + "\"/><div class=\"note hint cut\" id=\"hint-" + sField + "\">" + sHint + "</div>");
   }

   std::string Lower (const std::string& sText)
   {
      std::string sResult = sText;

      for (char& c : sResult)
      {
         if (c >= 'A'  &&  c <= 'Z')
            c += 'a' - 'A';
      }

      return sResult;
   }

   // Each word of the query is somewhere in the text. An empty query matches.
   bool Match (const std::string& sQuery, const std::string& sText)
   {
      std::string sLower  = Lower (sText);
      std::string sWord;
      bool        bResult = true;

      for (char c : Lower (sQuery) + " ")
      {
         if (c != ' ')
            sWord += c;
         else
         {
            bResult = bResult  &&  sLower.find (sWord) != std::string::npos;
            sWord.clear ();
         }
      }

      return bResult;
   }

   // "RP1, UCLA, and Boelter Hall"
   std::string List (const std::vector<std::string>& asName)
   {
      std::string sResult;

      for (size_t n = 0; n < asName.size (); n++)
      {
         if (n > 0)
            sResult += (asName.size () > 2) ? ", " : " ";

         if (n > 0  &&  n + 1 == asName.size ())
            sResult += "and ";

         sResult += asName[n];
      }

      return sResult;
   }
}

HUD::CONTENT::CONTENT (HUD* pHud) :
   m_pHud        (pHud),
   m_jSample     (nlohmann::json::parse (HUD_SAMPLE, nullptr, false)),
   m_jWindow     (nlohmann::json::parse (HUD_SAMPLE_WINDOW, nullptr, false)),
   m_jValue      (nlohmann::json::object ()),
   m_nSkin       (0),
   m_fRoomX      (0.0f),
   m_fRoomY      (0.0f),
   m_bMenu       (false),
   m_bMuted      (true),
   m_bDeaf       (false),
   m_bFull       (false),
   m_ePopup      (kPOPUP_NONE),
   m_nTarget     (0),
   m_nResult     (-1),
   m_nTask       (-1),
   m_bNub        (false),
   m_bAddress    (false),
   m_bAdd        (false),
   m_bEdit       (false),
   m_nPick       (-1),
   m_nPage       (-1),
   m_dBanner_End (-1.0),
   m_bAsked      (false),
   m_bFocus_All  (false)
{
   for (const nlohmann::json& jWindow : m_jWindow)
   {
      for (const nlohmann::json& jPage : jWindow["Page"])
      {
         for (const nlohmann::json& jControl : jPage["Control"])
         {
            if (jControl.contains ("sId")  &&  jControl.contains ("Value"))
               m_jValue[Text (jControl, "sId")] = jControl["Value"];
         }
      }
   }

   m_jValue["chat.status"]    = "online";
   m_jValue["chat.names"]     = true;
   m_jValue["waze.traffic"]   = true;
   m_jValue["plane.airliner"] = true;
   m_jValue["sound.preset"]   = "normal";

   Key_Update ();
}

const std::vector<HUD::CONTENT::REGION>& HUD::CONTENT::Region ()
{
   static const std::vector<REGION> s_aRegion =
   {
      { "outline",   nullptr,  },
      { "window",    nullptr,  },
      { "page",      "window", },
      { "index",     "page",   },
      { "search",    nullptr,  },
      { "found",     "search", },
      { "quick",     nullptr,  },
      { "knob",      nullptr,  },
      { "history",   "knob",   },
      { "directory", "knob",   },
      { "notices",   nullptr,  },
      { "profile",   nullptr,  },
      { "menu",      nullptr,  },
      { "main",      nullptr,  },
      { "taskbar",   nullptr,  },
      { "full",      nullptr,  },
   };

   return s_aRegion;
}

const HUD::SKIN&   HUD::CONTENT::Skin () const { return m_Skin; }
const std::string& HUD::CONTENT::Key  () const { return m_sKey; }

void HUD::CONTENT::Room (float fRoomX, float fRoomY)
{
   m_fRoomX = fRoomX;
   m_fRoomY = fRoomY;

   Key_Update ();
}

void HUD::CONTENT::Key_Update ()
{
   m_sKey = std::to_string (m_nSkin) + (IsNarrow () ? "n" : "w");
}

// ---------------------------------------------------------------------------
// Pieces
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Escape (const std::string& sText)
{
   std::string sResult;

   for (char c : sText)
   {
           if (c == '&') sResult += "&amp;";
      else if (c == '<') sResult += "&lt;";
      else if (c == '>') sResult += "&gt;";
      else if (c == '"') sResult += "&quot;";
      else               sResult += c;
   }

   return sResult;
}

// A string of a block, ready to be put in RML, or empty.
std::string HUD::CONTENT::Text (const nlohmann::json& jBlock, const char* szKey)
{
   return (jBlock.is_object ()  &&  jBlock.contains (szKey)  &&  jBlock[szKey].is_string ()) ? Escape (jBlock[szKey].get<std::string> ()) : std::string ();
}

bool HUD::CONTENT::Flag (const nlohmann::json& jBlock, const char* szKey)
{
   return jBlock.is_object ()  &&  jBlock.contains (szKey)  &&  jBlock[szKey].is_boolean ()  &&  jBlock[szKey].get<bool> ();
}

std::string HUD::CONTENT::Color (const nlohmann::json& jBlock)
{
   std::string sColor = Text (jBlock, "rgbColor");

   return Style ("background-color: #" + (sColor.empty () ? std::string ("5A6472") : sColor) + ";");
}

std::string HUD::CONTENT::Dp (float fValue)
{
   char szText[32];
   std::snprintf (szText, sizeof (szText), "%.1fdp", fValue);

   return szText;
}

std::string HUD::CONTENT::Icon (const std::string& sName, const std::string& sClass) const
{
   return Tag (sClass.empty () ? "icon" : "icon " + sClass, m_Skin.Icon (sName));
}

std::string HUD::CONTENT::Button (const std::string& sIcon, const std::string& sAct, const std::string& sClass) const
{
   return Tag (sClass.empty () ? "button" : "button " + sClass, Icon (sIcon), Act_Text (sAct));
}

std::string HUD::CONTENT::Action (const std::string& sLabel, const std::string& sIcon, const std::string& sAct, const std::string& sClass) const
{
   return Tag (sClass.empty () ? "action" : "action " + sClass, (sIcon.empty () ? "" : Icon (sIcon, "small")) + Tag ("", sLabel), Act_Text (sAct));
}

// A panel that opens away from the edge its item is on. It goes in the item's
// own markup, or in a slot of it.
std::string HUD::CONTENT::Popup (const std::string& sItem, float fWidth, const std::string& sBody, const std::string& sClass) const
{
   SKIN::PLACE Place   = m_Skin.Place (sItem, IsNarrow ());
   float       fMargin = m_Skin.Margin ();
   float       fGap    = m_Skin.Gap ();
   float       fReach  = m_fRoomY - 2.0f * fMargin;
   std::string sStyle;

   fWidth = std::min (fWidth, m_fRoomX - 2.0f * fMargin);

   if (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM)
   {
      fReach -= m_Skin.Button () + fGap;

      sStyle = (Place.eEdge == SKIN::kEDGE_TOP) ? "top: 100%; margin-top: " + Dp (fGap) + "; " : "bottom: 100%; margin-bottom: " + Dp (fGap) + "; ";

      if (Place.fAlong < 34.0f)
         sStyle += "left: 0; ";
      else if (Place.fAlong > 66.0f)
         sStyle += "right: 0; ";
      else
         sStyle += "left: 50%; margin-left: " + Dp (-0.5f * fWidth) + "; ";
   }
   else
   {
      fWidth = std::min (fWidth, m_fRoomX - 2.0f * fMargin - m_Skin.Button () - fGap);

      sStyle  = (Place.eEdge == SKIN::kEDGE_LEFT) ? "left: 100%; margin-left: " + Dp (fGap) + "; " : "right: 100%; margin-right: " + Dp (fGap) + "; ";
      sStyle += (Place.fAlong > 66.0f) ? "bottom: 0; " : "top: 0; ";
   }

   return Tag ("pop " + sClass, sBody, Style (sStyle + "width: " + Dp (fWidth) + "; max-height: " + Dp (std::max (fReach, 80.0f)) + ";"));
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

bool HUD::CONTENT::IsNarrow () const
{
   return m_fRoomX < NARROW_ROOM;
}

bool HUD::CONTENT::IsOn (const std::string& sId) const
{
   return m_jValue.contains (sId)  &&  m_jValue[sId].is_boolean ()  &&  m_jValue[sId].get<bool> ();
}

std::string HUD::CONTENT::Choice (const std::string& sId) const
{
   return (m_jValue.contains (sId)  &&  m_jValue[sId].is_string ()) ? m_jValue[sId].get<std::string> () : std::string ();
}

// The user decides what waits for the main menu. The menu button never does,
// and what is open stays.
bool HUD::CONTENT::IsShown (const std::string& sItem) const
{
   bool bResult = true;

   if (sItem == "profile"  ||  sItem == "main"  ||  sItem == "full")
      bResult = m_bMenu;
   else if (sItem == "notices")
      bResult = !m_bMenu  &&  IsOn ("hud.show.notices");
   else if (sItem != "menu")
      bResult = m_bMenu  ||  Choice ("hud.show." + sItem) != "menu";

   // A narrow HUD's window reaches the sides, where these would cover it.
   if (IsNarrow ()  &&  !m_sWindow.empty ()  &&  (sItem == "main"  ||  sItem == "taskbar"))
      bResult = false;

   return bResult;
}

void HUD::CONTENT::Window_Size (float& fWidth, float& fHeight) const
{
   float fSide = m_Skin.Margin () + m_Skin.Button () + m_Skin.Gap ();

   fWidth  = std::min (WINDOW_WIDTH,  m_fRoomX - 2.0f * (IsNarrow () ? m_Skin.Margin () : fSide));
   fHeight = std::min (WINDOW_HEIGHT, m_fRoomY - 2.0f * fSide);

   fWidth  = std::max (fWidth,  160.0f);
   fHeight = std::max (fHeight, 160.0f);
}

// How the open window arranges its pages: what fits, unless the user has chosen.
HUD::CONTENT::eDIALOG HUD::CONTENT::Dialog () const
{
   std::string sChoice = Choice ("hud.dialog");
   eDIALOG     eResult = kDIALOG_TABS;

   if (sChoice == "tiles")
      eResult = kDIALOG_TILES;
   else if (sChoice == "list")
      eResult = kDIALOG_LIST;
   else if (sChoice != "tabs"  &&  IsNarrow ())
      eResult = kDIALOG_LIST;
   else if (sChoice != "tabs"  &&  m_jWindow.contains (m_sWindow)  &&  m_jWindow[m_sWindow]["Page"].size () > TAB_MAX)
      eResult = kDIALOG_TILES;

   return eResult;
}

const nlohmann::json* HUD::CONTENT::Control_Find (const std::string& sId) const
{
   const nlohmann::json* pResult = nullptr;

   for (const nlohmann::json& jWindow : m_jWindow)
   {
      for (const nlohmann::json& jPage : jWindow["Page"])
      {
         for (const nlohmann::json& jControl : jPage["Control"])
         {
            if (Text (jControl, "sId") == sId)
               pResult = &jControl;
         }
      }
   }

   return pResult;
}

std::string HUD::CONTENT::Value_Text (const std::string& sId) const
{
   std::string sResult;

        if (sId == "hud.zoom")   sResult = std::to_string (std::lround (m_pHud->Zoom ()    * 100.0f)) + "%";
   else if (sId == "hud.width")  sResult = std::to_string (std::lround (m_pHud->ExtentX () * 100.0f)) + "%";
   else if (sId == "hud.height") sResult = std::to_string (std::lround (m_pHud->ExtentY () * 100.0f)) + "%";
   else if (m_jValue.contains (sId)  &&  m_jValue[sId].is_number ())
   {
      const nlohmann::json* pControl = Control_Find (sId);

      sResult = std::to_string (std::lround (m_jValue[sId].get<double> ())) + (pControl ? Text (*pControl, "sUnit") : std::string ());
   }

   return sResult;
}

void HUD::CONTENT::Skin_Choose (int nSkin)
{
   if (nSkin >= 0  &&  nSkin < SKIN_COUNT  &&  m_Skin.Load (s_aszSkin[nSkin]))
   {
      m_nSkin = nSkin;
      Key_Update ();
   }
}

void HUD::CONTENT::Value_Set (const std::string& sId, const nlohmann::json& jValue)
{
   m_jValue[sId] = jValue;

   if (sId == "hud.taskbar")
      m_bNub = false;
   else if (sId == "hud.dialog"  &&  m_nPage < 0)
      m_nPage = 0;
}

void HUD::CONTENT::Close ()
{
   m_sWindow.clear ();
   m_nPage = -1;
}

void HUD::CONTENT::Dismiss ()
{
   m_ePopup   = kPOPUP_NONE;
   m_nTask    = -1;
   m_nResult  = -1;
   m_nPick    = -1;
   m_bNub     = false;
   m_bAddress = false;
   m_bAdd     = false;
   m_bEdit    = false;
   m_sSubmenu.clear ();
}

// As it starts: nothing open, and nothing typed. What the user has set stays.
void HUD::CONTENT::Close_All ()
{
   Dismiss ();
   Close ();

   m_bMenu   = false;
   m_bAsked  = false;
   m_nTarget = 0;
   m_mapText.clear ();
   m_sFocus.clear ();
}

bool HUD::CONTENT::IsOpen () const
{
   return m_ePopup != kPOPUP_NONE  ||  m_bNub;
}

void HUD::CONTENT::Slide (const std::string& sId, float fValue)
{
   m_jValue[sId] = fValue;
}

std::string HUD::CONTENT::Field_Text (const std::string& sField) const
{
   auto it = m_mapText.find (sField);

   return (it == m_mapText.end ()) ? std::string () : it->second;
}

// The list under a field follows it. Only Enter sends anything to a fabric.
void HUD::CONTENT::Type (const std::string& sField, const std::string& sText)
{
   if (sText != Field_Text (sField))
   {
      m_mapText[sField] = sText;

      if (sField == "search")
      {
         m_bAsked  = false;
         m_nResult = -1;
      }
      else if (sField == "add")
         m_nPick = -1;
   }
}

void HUD::CONTENT::Enter (const std::string& sField)
{
   if (sField == "search")
      m_bAsked = !Field_Text (sField).empty ();
}

void HUD::CONTENT::Focus (const std::string& sField, bool bAll)
{
   m_sFocus     = sField;
   m_bFocus_All = bAll;
}

bool HUD::CONTENT::Focus_Take (std::string& sField, bool& bAll)
{
   bool bResult = !m_sFocus.empty ();

   if (bResult)
   {
      sField = m_sFocus;
      bAll   = m_bFocus_All;
      m_sFocus.clear ();
   }

   return bResult;
}

double HUD::CONTENT::Delay () const
{
   return (m_dBanner_End < 0.0) ? -1.0 : std::max (m_dBanner_End - m_pHud->Elapsed (), 0.0);
}

// A banner's time is up: it joins the others in the list.
void HUD::CONTENT::Tick ()
{
   if (m_dBanner_End >= 0.0  &&  m_pHud->Elapsed () >= m_dBanner_End)
   {
      m_dBanner_End = -1.0;
      m_jSample["Notice"].insert (m_jSample["Notice"].begin (), m_jSample["Banner"]);
   }
}

void HUD::CONTENT::Act (const std::string& sAct)
{
   size_t      nColon    = sAct.find (':');
   std::string sVerb     = sAct.substr (0, nColon);
   std::string sArgument = (nColon == std::string::npos) ? std::string () : sAct.substr (nColon + 1);
   size_t      nEqual    = sArgument.find ('=');
   std::string sId       = sArgument.substr (0, nEqual);
   std::string sValue    = (nEqual == std::string::npos) ? std::string () : sArgument.substr (nEqual + 1);
   int         nIndex    = std::atoi (sArgument.c_str ());

   auto Popup_Toggle = [this] (ePOPUP ePopup)
   {
      bool bOpen = (m_ePopup != ePopup);

      Dismiss ();

      if (bOpen)
         m_ePopup = ePopup;
   };

   if (sVerb == "menu")
   {
      m_bMenu = !m_bMenu;
      Dismiss ();

      if (!m_bMenu)
         Close ();
   }
   else if (sVerb == "mute")
      m_bMuted = !m_bMuted;
   else if (sVerb == "deaf")
      m_bDeaf = !m_bDeaf;
   else if (sVerb == "full")
      m_bFull = !m_bFull;
   else if (sVerb == "quick")
      Popup_Toggle (kPOPUP_QUICK);
   else if (sVerb == "notices")
      Popup_Toggle (kPOPUP_NOTICES);
   else if (sVerb == "drawer")
      Popup_Toggle (kPOPUP_DRAWER);
   else if (sVerb == "search")
   {
      Popup_Toggle (kPOPUP_SEARCH);

      if (m_ePopup == kPOPUP_SEARCH)
         Focus ("search", true);
   }
   else if (sVerb == "target")
   {
      m_nTarget = nIndex;
      m_nResult = -1;
      Focus ("search", false);
   }
   else if (sVerb == "ask")
   {
      Enter ("search");
      Focus ("search", false);
   }
   else if (sVerb == "empty")
   {
      if (Field_Text (sArgument).empty ())
         Act (sArgument);
      else
      {
         Type (sArgument, std::string ());
         Focus (sArgument, false);
      }
   }
   else if (sVerb == "result")
      m_nResult = (m_nResult == nIndex) ? -1 : nIndex;
   else if (sVerb == "toggle")
      Value_Set (sId, !IsOn (sId));
   else if (sVerb == "set")
      Value_Set (sId, sValue);
   else if (sVerb == "step")
   {
      float fStep = (sValue == "less") ? -1.0f : 1.0f;

           if (sId == "hud.zoom")   m_pHud->Zoom   (m_pHud->Zoom () + fStep * ZOOM_STEP);
      else if (sId == "hud.width")  m_pHud->Extent (m_pHud->ExtentX () + fStep * EXTENT_STEP, m_pHud->ExtentY ());
      else if (sId == "hud.height") m_pHud->Extent (m_pHud->ExtentX (), m_pHud->ExtentY () + fStep * EXTENT_STEP);
   }
   else if (sVerb == "skin")
      Skin_Choose (nIndex);
   else if (sVerb == "reset")
   {
      m_pHud->Zoom   (1.0f);
      m_pHud->Extent (EXTENT_MAX, EXTENT_MAX);
      Skin_Choose (0);

      for (auto it = m_jValue.begin (); it != m_jValue.end (); ++it)
      {
         const nlohmann::json* pControl = (it.key ().compare (0, 4, "hud.") == 0) ? Control_Find (it.key ()) : nullptr;

         if (pControl  &&  pControl->contains ("Value"))
            it.value () = (*pControl)["Value"];
      }
   }
   else if (sVerb == "banner")
      m_dBanner_End = m_pHud->Elapsed () + BANNER_TIME;
   else if (sVerb == "banner-close")
      m_dBanner_End = -1.0;
   else if (sVerb == "dismiss"  &&  nIndex >= 0  &&  nIndex < static_cast<int> (m_jSample["Notice"].size ()))
   {
      m_jSample["Notice"].erase (static_cast<size_t> (nIndex));

      if (m_jSample["Notice"].empty ())
         Dismiss ();
   }
   else if (sVerb == "clear")
   {
      m_jSample["Notice"].clear ();
      Dismiss ();
   }
   else if (sVerb == "open")
   {
      size_t nSlash = sArgument.find ('/');

      Dismiss ();

      m_sWindow = sArgument.substr (0, nSlash);
      m_nPage   = (nSlash == std::string::npos) ? -1 : std::atoi (sArgument.c_str () + nSlash + 1);
      m_mapText.erase ("settings");
   }
   else if (sVerb == "close")
      Close ();
   else if (sVerb == "page")
      m_nPage = nIndex;
   else if (sVerb == "back")
      m_nPage = -1;
   else if (sVerb == "nub")
   {
      bool bOpen = !m_bNub;

      Dismiss ();
      m_bNub  = bOpen;
      m_bMenu = m_bMenu  &&  !bOpen;
   }
   else if (sVerb == "task")
   {
      bool bNub  = m_bNub;
      bool bOpen = !(m_ePopup == kPOPUP_TASK  &&  m_nTask == nIndex);

      Dismiss ();
      m_bNub = bNub;

      if (bOpen)
      {
         m_ePopup = kPOPUP_TASK;
         m_nTask  = nIndex;

         if (nIndex >= 0  &&  nIndex < static_cast<int> (m_jSample["Taskbar"].size ()))
            m_jSample["Taskbar"][static_cast<size_t> (nIndex)]["bAttention"] = false;
      }
   }
   else if (sVerb == "submenu")
      m_sSubmenu = (m_sSubmenu == sArgument) ? std::string () : sArgument;
   else if (sVerb == "address")
   {
      m_bAddress = !m_bAddress;
      m_bAdd     = false;
      m_bEdit    = false;

      if (m_bAddress)
      {
         m_mapText["address"] = m_jSample["Primary"].value ("sUrl", std::string ());
         Focus ("address", true);
      }
   }
   else if (sVerb == "forget"  &&  nIndex >= 0  &&  nIndex < static_cast<int> (m_jSample["History"].size ()))
      m_jSample["History"].erase (static_cast<size_t> (nIndex));
   else if (sVerb == "add")
   {
      m_bAdd  = !m_bAdd;
      m_bEdit = false;
      m_nPick = -1;
      m_mapText.erase ("add");

      if (m_bAdd)
         Focus ("add", false);
   }
   else if (sVerb == "edit")
   {
      m_bEdit = !m_bEdit;
      m_bAdd  = false;
      m_nPick = -1;
   }
   else if (sVerb == "pick")
      m_nPick = (m_nPick == nIndex) ? -1 : nIndex;
   else if ((sVerb == "overlay"  ||  sVerb == "remove"  ||  sVerb == "adopt"  ||  sVerb == "trust")  &&  nIndex >= 0  &&  nIndex < static_cast<int> (m_jSample["Overlay"].size ()))
   {
      nlohmann::json& jOverlay = m_jSample["Overlay"][static_cast<size_t> (nIndex)];

      if (sVerb == "remove")
      {
         jOverlay["bAdded"] = false;
         jOverlay["bOn"]    = false;
      }
      else if (sVerb == "adopt")
      {
         jOverlay["bAdded"]  = true;
         jOverlay["bGlobal"] = (sValue == "everywhere");
         m_bAdd              = false;
         m_nPick             = -1;
      }
      else if (sVerb == "trust")
      {
         jOverlay["bChanged"] = false;
         jOverlay["bOn"]      = true;
         m_nPick              = -1;
      }
      else if (Flag (jOverlay, "bChanged"))
         m_nPick = nIndex;
      else
         jOverlay["bOn"] = !Flag (jOverlay, "bOn");
   }
}

// ---------------------------------------------------------------------------
// Document
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Document () const
{
   static const char* const s_aszEdge[] = { "top", "bottom", "left", "right", };

   bool        bNarrow = IsNarrow ();
   float       fMargin = m_Skin.Margin ();
   float       fInset  = fMargin + m_Skin.Button () + m_Skin.Gap ();
   std::string sGap    = Dp (m_Skin.Gap ());
   std::string sBody;

   sBody += "<div id=\"outline\" class=\"fill off\"></div>";
   sBody += "<div class=\"fill\" style=\"display: flex; align-items: center; justify-content: center;\"><div id=\"window\" class=\"off\"></div></div>";

   // One strip for each place that has items. The top's come last, so what
   // opens from them covers the rest.
   for (int nEdge : { SKIN::kEDGE_BOTTOM, SKIN::kEDGE_LEFT, SKIN::kEDGE_RIGHT, SKIN::kEDGE_TOP })
   {
      std::map<float, std::multimap<int, std::string>> mapStrip;

      for (const char* szItem : s_aszItem)
      {
         SKIN::PLACE Place = m_Skin.Place (szItem, bNarrow);

         if (Place.eEdge == nEdge)
            mapStrip[Place.fAlong].emplace (Place.nOrder, szItem);
      }

      bool        bAcross = (nEdge == SKIN::kEDGE_TOP  ||  nEdge == SKIN::kEDGE_BOTTOM);
      std::string sStyle  = bAcross ? "left: " + Dp (fMargin) + "; right: " + Dp (fMargin) + "; column-gap: " + sGap + "; "
                                    : "top: "  + Dp (fInset)  + "; bottom: " + Dp (fInset) + "; row-gap: " + sGap + "; ";

      sStyle += std::string (s_aszEdge[nEdge]) + ": " + Dp (fMargin) + ";";

      for (const auto& Strip : mapStrip)
      {
         std::string sItem;

         for (const auto& Item : Strip.second)
            sItem += "<div id=\"" + Item.second + "\" class=\"item off\"></div>";

         if (Strip.first > 0.0f)
            sItem = Tag ("", "", Style ("flex: " + std::to_string (Strip.first) + " 0 0;")) + sItem;

         if (Strip.first < 100.0f)
            sItem += Tag ("", "", Style ("flex: " + std::to_string (100.0f - Strip.first) + " 0 0;"));

         sBody += Tag (std::string ("strip ") + s_aszEdge[nEdge], sItem, Style (sStyle));
      }
   }

   return std::string ("<rml><head><style>\n") + STRUCTURE + m_Skin.Style () + "</style></head><body>" + sBody + "</body></rml>";
}

std::string HUD::CONTENT::Markup (const std::string& sRegion) const
{
   std::string sResult;

        if (sRegion == "outline") sResult = Outline ();
   else if (sRegion == "window")  sResult = Window ();
   else if (sRegion == "page")    sResult = Page ();
   else if (sRegion == "index")
   {
      if (m_jWindow.contains (m_sWindow))
         sResult = Page_List ();
   }
   else if (sRegion == "found")
   {
      if (m_ePopup == kPOPUP_SEARCH)
         sResult = Search_Found ();
   }
   else if (sRegion == "history")
   {
      // The address of where the user is already is not a search.
      if (m_bAddress)
         sResult = History (Field_Text ("address") == m_jSample["Primary"].value ("sUrl", std::string ()) ? std::string () : Field_Text ("address"), true);
   }
   else if (sRegion == "directory")
   {
      if (m_bAdd)
         sResult = Directory ();
   }
   else if (sRegion == "notices") sResult = Notices ();
   else if (IsShown (sRegion))
   {
           if (sRegion == "search")  sResult = Search ();
      else if (sRegion == "quick")   sResult = Quick ();
      else if (sRegion == "knob")    sResult = Knob ();
      else if (sRegion == "profile") sResult = Button ("badge", "open:profile", m_sWindow == "profile" ? "on" : "");
      else if (sRegion == "menu")    sResult = Menu ();
      else if (sRegion == "main")    sResult = Main ();
      else if (sRegion == "taskbar") sResult = Taskbar ();
      else if (sRegion == "full")    sResult = Button (m_bFull ? "full-exit" : "full", "full");
   }

   return sResult;
}

// The corners of the HUD's rectangle, while its size is being set.
std::string HUD::CONTENT::Outline () const
{
   std::string sResult;

   if (m_sWindow == "browser"  &&  (m_nPage == 0  ||  (m_nPage < 0  &&  Dialog () == kDIALOG_TABS)))
   {
      for (const char* szX : { "left", "right" })
      {
         for (const char* szY : { "top", "bottom" })
         {
            std::string sX = szX;
            std::string sY = szY;

            sResult += Tag ("corner", "", Style (sX + ": 0; " + sY + ": 0; border-" + sX + "-width: 3dp; border-" + sY + "-width: 3dp;"));
         }
      }
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// Search
// ---------------------------------------------------------------------------

// How wide the field can be where the button is, or 0 when it has to go in the
// panel. The quick menu is beside it and the knob is in the middle of the edge.
float HUD::CONTENT::Search_Room () const
{
   SKIN::PLACE Place   = m_Skin.Place ("search", IsNarrow ());
   float       fResult = 0.0f;

   if (!IsNarrow ()  &&  (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM))
      fResult = std::min (0.5f * m_fRoomX - KNOB_HALF - m_Skin.Margin () - 2.0f * m_Skin.Button () - 4.0f - 2.0f * m_Skin.Gap () - SEARCH_ENDS, SEARCH_MAX);

   return (fResult < SEARCH_MIN) ? 0.0f : fResult;
}

// A button until it is clicked, and then a field with what it finds below.
std::string HUD::CONTENT::Search () const
{
   bool        bOpen  = (m_ePopup == kPOPUP_SEARCH);
   float       fField = Search_Room ();
   std::string sField = Field_Tag ("search", "Search");
   std::string sEmpty = Button ("close", "empty:search", "plain");
   std::string sResult;

   if (bOpen  &&  fField > 0.0f)
      sResult = Tag ("chain", Button ("search", "ask", "plain") + Tag ("", sField, Style ("width: " + Dp (fField) + ";")) + sEmpty);
   else
      sResult = Button ("search", "search", bOpen ? "on" : "");

   if (bOpen)
      sResult += Popup ("search", 400.0f, (fField > 0.0f ? std::string () : Tag ("flow", Tag ("grow", sField) + sEmpty) + Tag ("gap", "")) + "<div id=\"found\"></div>");

   return sResult;
}

// The chain of fabrics the user is within, for choosing which are asked: the one
// clicked and every one outside it.
std::string HUD::CONTENT::Search_Found () const
{
   const nlohmann::json&    jFabric = m_jSample["Fabric"];
   std::vector<std::string> asName;
   std::string              sChain;

   for (int n = 0; n < static_cast<int> (jFabric.size ()); n++)
   {
      std::string sName = Text (jFabric[static_cast<size_t> (n)], "sName");

      if (n > 0)
         sChain += Icon ("next", "small");

      if (n <= m_nTarget)
         asName.push_back (sName);

      sChain += Tag (n <= m_nTarget ? "crumb on" : "crumb", Tag ("", sName), Act_Text ("target:" + std::to_string (n)));
   }

   std::string sHistory = m_bAsked ? std::string () : History (Field_Text ("search"), false);

   return Tag ("crumbs", sChain) + Tag ("note", (m_bAsked ? "Asked " : "Enter asks ") + List (asName), Style ("padding: 8dp 10dp 0 10dp;")) +
      (m_bAsked ? Search_Result () : sHistory);
}

// Where the user has been.
std::string HUD::CONTENT::History (const std::string& sQuery, bool bForget) const
{
   const nlohmann::json& jHistory = m_jSample["History"];
   std::string           sResult;

   for (size_t n = 0; n < jHistory.size (); n++)
   {
      std::string sName = Text (jHistory[n], "sName");
      std::string sUrl  = Text (jHistory[n], "sUrl");

      if (Match (sQuery, sName + " " + sUrl))
         sResult += Tag ("row", Tag ("chip", Icon (Text (jHistory[n], "sIcon")), Color (jHistory[n])) + Tag ("grow", Tag ("cut", sName) + Tag ("note cut", sUrl)) + (bForget ? Button ("close", "forget:" + std::to_string (n), "plain") : std::string ()), Act_Text ("none"));
   }

   return sResult.empty () ? sResult : Tag ("heading", "History", Style ("padding: 12dp 10dp 4dp 10dp;")) + sResult;
}

std::string HUD::CONTENT::Search_Result () const
{
   const nlohmann::json& jFabric = m_jSample["Fabric"];
   const nlohmann::json& jResult = m_jSample["Result"];
   std::string           sQuery  = Field_Text ("search");
   std::string           sResult;

   for (int nFabric = 0; nFabric <= m_nTarget  &&  nFabric < static_cast<int> (jFabric.size ()); nFabric++)
   {
      const nlohmann::json& jOne   = jFabric[static_cast<size_t> (nFabric)];
      bool                  bFound = false;

      sResult += Tag ("heading", Text (jOne, "sName"), Style ("padding: 12dp 10dp 4dp 10dp;"));

      for (size_t n = 0; n < jResult.size (); n++)
      {
         if (jResult[n].value ("nFabric", -1) == nFabric  &&  Match (sQuery, Text (jResult[n], "sTitle") + " " + Text (jResult[n], "sNote") + " " + Text (jResult[n], "sText")))
         {
            bFound = true;

            bool        bCard = (m_nResult == static_cast<int> (n));
            std::string sRow  = Tag ("chip", Icon (Text (jResult[n], "sIcon")), Color (jOne)) + Tag ("grow", Tag ("cut", Text (jResult[n], "sTitle")) + Tag ("note cut", Text (jResult[n], "sNote")));

            sResult += Tag (bCard ? "row on" : "row", sRow, Act_Text ("result:" + std::to_string (n)));

            if (bCard)
            {
               std::string sAction;

               for (const nlohmann::json& jAction : jResult[n]["Action"])
                  sAction += Action (Text (jAction, "sLabel"), Text (jAction, "sIcon"), "none", sAction.empty () ? "on" : "");

               sResult += Tag ("card", Tag ("", Text (jResult[n], "sText")) + (sAction.empty () ? "" : Tag ("gap", "") + Tag ("flow", sAction)), Style ("margin: 4dp 0 8dp 0;"));
            }
         }
      }

      if (!bFound)
         sResult += Tag ("note", "Nothing found", Style ("padding: 2dp 10dp 6dp 10dp;"));
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// Quick menu
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Quick () const
{
   bool        bOpen   = (m_ePopup == kPOPUP_QUICK);
   std::string sResult = Tag ("flow", Button (m_bMuted ? "mic-off" : "mic", "mute", m_bMuted ? "alert" : "") + Button (bOpen ? "up" : "down", "quick", bOpen ? "on" : ""), Style ("column-gap: 4dp;"));

   if (bOpen)
   {
      std::string sTime;
      std::string sPreset;

      for (const nlohmann::json& jTime : m_jSample["Time"])
         sTime += Tag ("flow", Tag ("note grow", Text (jTime, "sLabel")) + Tag ("still", Text (jTime, "sText")), Style ("padding: 3dp 10dp;"));

      for (const nlohmann::json& jPreset : m_jSample["Preset"])
         sPreset += Tag (Choice ("sound.preset") == Text (jPreset, "sId") ? "option on" : "option", Tag ("", Text (jPreset, "sLabel")), Act_Text ("set:sound.preset=" + Text (jPreset, "sId")));

      auto Switch = [&] (const char* szIcon, const char* szLabel, bool bOn, const std::string& sAct)
      {
         return Tag ("row", Icon (szIcon) + Tag ("grow", szLabel) + Tag (bOn ? "switch on" : "switch", Tag ("pip", "")), Act_Text (sAct));
      };

      sResult += Popup ("quick", 300.0f,
         Switch (m_bMuted ? "mic-off"     : "mic",     "Microphone", !m_bMuted,         "mute") +
         Switch (m_bDeaf  ? "speaker-off" : "speaker", "Sound",      !m_bDeaf,          "deaf") +
         Switch ("compass",                            "Compass",    IsOn ("compass"),  "toggle:compass") +
         Tag ("line", "") +
         Tag ("flow", Tag ("heading grow", "Sound preset") + Button ("edit", "open:sound", "plain"), Style ("padding: 0 0 4dp 10dp;")) +
         Tag ("options", sPreset, Style ("padding: 0 10dp;")) +
         Tag ("line", "", Style ("margin-top: 12dp;")) +
         sTime);
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// Drawer
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Knob () const
{
   bool                  bOpen    = (m_ePopup == kPOPUP_DRAWER);
   const nlohmann::json& jPrimary = m_jSample["Primary"];
   std::string           sLabel   = IsNarrow () ? std::string () : Tag ("", Text (jPrimary, "sName"));
   std::string           sResult  = Tag (bOpen ? "knob on" : "knob", Icon (Text (jPrimary, "sIcon"), "small") + sLabel + Icon (bOpen ? "up" : "down", "small"), Act_Text ("drawer"));

   if (bOpen)
      sResult += Popup ("knob", 580.0f, Drawer ());

   return sResult;
}

std::string HUD::CONTENT::Drawer () const
{
   const nlohmann::json& jPrimary = m_jSample["Primary"];
   const nlohmann::json& jOverlay = m_jSample["Overlay"];
   std::string           sName    = Text (jPrimary, "sName");
   std::string           sResult;

   if (m_bAddress)
      sResult = Tag ("flow", Tag ("grow", Field_Tag ("address", "Paste or type a URL")) + Button ("close", "empty:address", "plain")) + "<div id=\"history\"></div>";
   else
   {
      std::string sWho = Tag ("cut", sName) + Tag ("note cut", Text (jPrimary, "sCompany"));

      sResult += Tag ("card", Tag ("flow", Tag ("chip", Icon (Text (jPrimary, "sIcon")), Color (jPrimary)) + Tag ("grow", sWho, Act_Text ("address")) + Button ("verified", "open:details", "plain") + Button ("edit", "address", "plain") + Button ("reload", "none", "plain")));
      sResult += Tag ("flow", Tag ("heading grow", m_bAdd ? std::string ("Add an overlay") : "Overlays in " + sName) + Action (m_bEdit ? "Done" : "Edit", "", "edit", m_bEdit ? "on" : ""), Style ("padding: 12dp 4dp 10dp 4dp;"));

      if (m_bAdd)
         sResult += Field_Tag ("add", "Search, or paste a URL") + Tag ("gap", "") + "<div id=\"directory\"></div>" + Tag ("flow", Action ("Cancel", "", "add"), Style ("padding-top: 8dp;"));
      else
      {
         std::string sSpot;

         for (size_t n = 0; n < jOverlay.size (); n++)
         {
            std::string sIndex = std::to_string (n);
            bool        bOn    = Flag (jOverlay[n], "bOn");

            if (Flag (jOverlay[n], "bAdded"))
            {
               std::string sIcon = Icon (Text (jOverlay[n], "sIcon"));

               if (Flag (jOverlay[n], "bChanged"))
                  sIcon += Tag ("shield", Icon ("warning", "small"));

               if (m_bEdit)
                  sIcon += Tag ("badge cross", Icon ("close", "small"), Act_Text ("remove:" + sIndex));

               sSpot += Tag ("spot", Tag (bOn ? "overlay on" : "overlay", sIcon, Act_Text (m_bEdit ? "none" : "overlay:" + sIndex) + (bOn ? " " + Color (jOverlay[n]) : std::string ())) +
                  (m_bEdit ? Tag ("", Text (jOverlay[n], "sName")) + Tag ("note", Flag (jOverlay[n], "bGlobal") ? std::string ("Everywhere") : "Only " + sName) : std::string ()));
            }
         }

         sResult += Tag ("tiles", sSpot + Tag ("spot", Tag ("overlay", Icon ("add"), Act_Text ("add"))));

         if (m_nPick >= 0  &&  m_nPick < static_cast<int> (jOverlay.size ()))
         {
            const nlohmann::json& jPick = jOverlay[static_cast<size_t> (m_nPick)];

            sResult += Tag ("card", Tag ("flow", Icon ("warning") + Tag ("grow", Text (jPick, "sName") + " has a new owner, Castle Holdings. You approved " + Text (jPick, "sCompany") + ".")) + Tag ("gap", "") + Tag ("flow", Action ("Leave it off", "", "pick:" + std::to_string (m_nPick), "on") + Action ("Trust Castle Holdings", "", "trust:" + std::to_string (m_nPick))), Style ("margin-top: 12dp;"));
         }
      }
   }

   return sResult;
}

// What can be added.
std::string HUD::CONTENT::Directory () const
{
   const nlohmann::json& jOverlay = m_jSample["Overlay"];
   std::string           sName    = Text (m_jSample["Primary"], "sName");
   std::string           sQuery   = Field_Text ("add");
   std::string           sResult;

   for (size_t n = 0; n < jOverlay.size (); n++)
   {
      std::string sIndex = std::to_string (n);

      if (!Flag (jOverlay[n], "bAdded")  &&  Match (sQuery, Text (jOverlay[n], "sName") + " " + Text (jOverlay[n], "sCompany")))
      {
         bool bPick = (m_nPick == static_cast<int> (n));

         sResult += Tag (bPick ? "row on" : "row", Tag ("chip", Icon (Text (jOverlay[n], "sIcon")), Color (jOverlay[n])) + Tag ("grow", Tag ("cut", Text (jOverlay[n], "sName")) + Tag ("note cut", Text (jOverlay[n], "sCompany"))), Act_Text ("pick:" + sIndex));

         if (bPick)
         {
            bool bGlobal = Flag (jOverlay[n], "bGlobal");

            sResult += Tag ("card", Tag ("", "It is signed by " + Text (jOverlay[n], "sCompany") + ". Add it if you trust them.") + Tag ("gap", "") + Tag ("flow", Action ("Only in " + sName, "", "adopt:" + sIndex + "=here", bGlobal ? "" : "on") + Action ("Everywhere", "", "adopt:" + sIndex + "=everywhere", bGlobal ? "on" : "")), Style ("margin: 4dp 0 8dp 0;"));
         }
      }
   }

   return sResult.empty () ? Tag ("note", "Nothing found", Style ("padding: 2dp 10dp 6dp 10dp;")) : sResult;
}

// ---------------------------------------------------------------------------
// Notifications
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Notice (const nlohmann::json& jNotice, const std::string& sAct_Close) const
{
   std::string sButton;

   for (const nlohmann::json& jButton : jNotice["Button"])
      sButton += Action (Escape (jButton.get<std::string> ()), "", sAct_Close);

   return Tag ("flow", Icon (Text (jNotice, "sIcon")) + Tag ("grow", Tag ("cut", Text (jNotice, "sTitle"), Style ("font-weight: 600;")) + Tag ("", Text (jNotice, "sText"))) + Tag ("note still", Text (jNotice, "sTime")) + Button ("close", sAct_Close, "plain")) +
      (sButton.empty () ? sButton : Tag ("flow", sButton, Style ("padding: 8dp 0 0 30dp;")));
}

std::string HUD::CONTENT::Notices () const
{
   const nlohmann::json& jNotice = m_jSample["Notice"];
   std::string           sResult;

   if (IsShown ("notices")  &&  !jNotice.empty ())
   {
      std::vector<std::string> asIcon;
      size_t                   nMax = IsNarrow () ? 1 : 3;
      std::string              sIcon;

      for (const nlohmann::json& jOne : jNotice)
      {
         std::string sOne = Text (jOne, "sIcon");

         if (std::find (asIcon.begin (), asIcon.end (), sOne) == asIcon.end ())
            asIcon.push_back (sOne);
      }

      for (size_t n = 0; n < asIcon.size ()  &&  n < nMax; n++)
         sIcon += Icon (asIcon[n]);

      if (asIcon.size () > nMax)
         sIcon += Icon ("more");

      sResult = Tag ("chain", Tag ("flow", sIcon, Style ("padding: 0 6dp;")), Act_Text ("notices"));

      if (m_ePopup == kPOPUP_NOTICES)
      {
         std::string sBody = Tag ("flow", Tag ("title grow", "Notifications") + Action ("Clear all", "", "clear"), Style ("padding: 0 2dp 8dp 4dp;"));
         std::string sLast;

         for (size_t n = 0; n < jNotice.size (); n++)
         {
            std::string sSender = Text (jNotice[n], "sSender");

            if (sSender != sLast)
               sBody += Tag ("heading", sSender, Style ("padding: 6dp 4dp;"));

            sBody += Tag ("card", Notice (jNotice[n], "dismiss:" + std::to_string (n)), Style ("margin-bottom: 6dp;"));
            sLast  = sSender;
         }

         sResult += Popup ("notices", 380.0f, sBody);
      }
   }

   if (m_dBanner_End >= 0.0  &&  m_ePopup != kPOPUP_NOTICES)
      sResult += Popup ("notices", 380.0f, Notice (m_jSample["Banner"], "banner-close"), "banner");

   return sResult;
}

// ---------------------------------------------------------------------------
// Main menu
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Menu () const
{
   return Button (m_bMenu ? "close" : "menu", "menu");
}

std::string HUD::CONTENT::Main () const
{
   std::string sResult;

   for (const nlohmann::json& jButton : m_jSample["Main"])
   {
      std::string sAct = Text (jButton, "sAct");

      sResult += Button (Text (jButton, "sIcon"), sAct, sAct == "open:" + m_sWindow ? std::string ("on") : Text (jButton, "sClass"));
   }

   return Tag ("stack", sResult, Style ("row-gap: " + Dp (m_Skin.Gap ()) + ";"));
}

// ---------------------------------------------------------------------------
// Taskbar
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Taskbar () const
{
   const nlohmann::json& jTask   = m_jSample["Taskbar"];
   SKIN::PLACE           Place   = m_Skin.Place ("taskbar", IsNarrow ());
   SKIN::PLACE           Main    = m_Skin.Place ("main",    IsNarrow ());
   bool                  bAcross = (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM);
   int                   nCount  = static_cast<int> (jTask.size ());
   float                 fLength = (bAcross ? m_fRoomX : m_fRoomY) - 2.0f * (m_Skin.Margin () + m_Skin.Button () + m_Skin.Gap ());

   // The main menu's buttons, when they are out on the same edge, take room from
   // it: from both ends of a taskbar that is centered.
   if (m_bMenu  &&  Main.eEdge == Place.eEdge)
      fLength -= (Place.fAlong > 34.0f  &&  Place.fAlong < 66.0f ? 2.0f : 1.0f) * static_cast<float> (m_jSample["Main"].size ()) * (m_Skin.Button () + m_Skin.Gap ());

   bool        bNub    = (Choice ("hud.taskbar") == "nub");
   int         nFit    = static_cast<int> (std::max (fLength - TASK_EDGE, 0.0f) / TASK_SIZE) - (bNub ? 1 : 0);
   std::string sResult;

   if (fLength < NUB_LENGTH)
   {
      // Not even the nub fits beside the main menu, so it waits until that closes.
   }
   else if ((bNub  &&  !m_bNub)  ||  (nFit < TASK_MIN  &&  nFit < nCount  &&  !m_bNub))
   {
      static const char* const s_aszOpen[] = { "down", "up", "next", "previous", };

      bool bAttention = std::any_of (jTask.begin (), jTask.end (), [] (const nlohmann::json& jOne) { return Flag (jOne, "bAttention"); });

      sResult = Tag ("nub", Icon (s_aszOpen[Place.eEdge], "small") + (bAttention ? Tag ("badge", "") : std::string ()), Style ("width: " + Dp (bAcross ? NUB_LENGTH : NUB_WIDTH) + "; height: " + Dp (bAcross ? NUB_WIDTH : NUB_LENGTH) + ";") + " " + Act_Text ("nub"));
   }
   else
   {
      int         nShow = (nCount <= nFit) ? nCount : std::max (nFit - 1, 1);
      std::string sSlot;

      for (int n = 0; n < nShow; n++)
      {
         const nlohmann::json& jOne  = jTask[static_cast<size_t> (n)];
         bool                  bOpen = (m_ePopup == kPOPUP_TASK  &&  m_nTask == n);

         sSlot += Tag ("slot", Tag ("app", Icon (Text (jOne, "sIcon")) + (Flag (jOne, "bAttention") ? Tag ("badge", "") : std::string ()), Color (jOne) + " " + Act_Text ("task:" + std::to_string (n))) +
            (bOpen ? Popup ("taskbar", 260.0f, Tag ("title", Text (jOne, "sName"), Style ("padding: 2dp 10dp 8dp 10dp;")) + Task_Menu (jOne["Menu"])) : std::string ()));
      }

      if (nShow < nCount)
      {
         std::string sPopup;

         if (m_ePopup == kPOPUP_TASK  &&  m_nTask == TASK_MORE)
         {
            for (int n = nShow; n < nCount; n++)
            {
               const nlohmann::json& jOne = jTask[static_cast<size_t> (n)];

               sPopup += Tag ("row", Tag ("chip", Icon (Text (jOne, "sIcon")), Color (jOne)) + Tag ("grow", Text (jOne, "sName")), Act_Text ("task:" + std::to_string (n)));
            }

            sPopup = Popup ("taskbar", 260.0f, sPopup);
         }
         else if (m_ePopup == kPOPUP_TASK  &&  m_nTask >= nShow  &&  m_nTask < nCount)
         {
            const nlohmann::json& jOne = jTask[static_cast<size_t> (m_nTask)];

            sPopup = Popup ("taskbar", 260.0f, Tag ("title", Text (jOne, "sName"), Style ("padding: 2dp 10dp 8dp 10dp;")) + Task_Menu (jOne["Menu"]));
         }

         sSlot += Tag ("slot", Button ("more", "task:" + std::to_string (TASK_MORE), "plain") + sPopup);
      }

      if (m_bNub)
      {
         static const char* const s_aszClose[] = { "up", "down", "previous", "next", };

         sSlot += Button (s_aszClose[Place.eEdge], "nub", "plain");
      }

      sResult = Tag (bAcross ? "taskbar across" : "taskbar", sSlot);
   }

   return sResult;
}

std::string HUD::CONTENT::Task_Menu (const nlohmann::json& jMenu) const
{
   std::string sResult;

   for (const nlohmann::json& jItem : jMenu)
   {
      std::string sKind  = Text (jItem, "sKind");
      std::string sId    = Text (jItem, "sId");
      std::string sIcon  = Text (jItem, "sIcon");
      std::string sLabel = Tag ("grow", Text (jItem, "sLabel"));
      std::string sClass = Flag (jItem, "bDisabled") ? "row disabled" : "row";

      if (!sIcon.empty ())
         sLabel = Icon (sIcon) + sLabel;

      if (sKind == "line")
         sResult += Tag ("line", "");
      else if (sKind == "toggle")
         sResult += Tag (sClass, sLabel + Tag (IsOn (sId) ? "switch on" : "switch", Tag ("pip", "")), Act_Text ("toggle:" + sId));
      else if (sKind == "one")
      {
         std::string sSet = Text (jItem, "sSet");

         sResult += Tag (sClass, sLabel + (Choice (sSet) == sId ? Icon ("check") : std::string ()), Act_Text ("set:" + sSet + "=" + sId));
      }
      else if (sKind == "menu")
      {
         bool bOpen = (m_sSubmenu == sId);

         sResult += Tag (sClass, sLabel + Icon (bOpen ? "up" : "down"), Act_Text ("submenu:" + sId));

         if (bOpen)
            sResult += Tag ("", Task_Menu (jItem["Item"]), Style ("padding-left: 32dp;"));
      }
      else
         sResult += Tag (sClass, sLabel, Act_Text (Flag (jItem, "bDisabled")  ||  Text (jItem, "sAct").empty () ? std::string ("none") : Text (jItem, "sAct")));
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// Windows
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Window () const
{
   std::string sResult;

   if (m_jWindow.contains (m_sWindow))
   {
      const nlohmann::json& jWindow = m_jWindow[m_sWindow];
      const nlohmann::json& jPage   = jWindow["Page"];
      std::string           sOwner  = Text (jWindow, "sOwner");
      std::string           sTitle  = Text (jWindow, "sTitle");
      std::string           sBack;
      std::string           sNav;
      bool                  bTabs   = (Dialog () == kDIALOG_TABS);
      float                 fWidth  = 0.0f;
      float                 fHeight = 0.0f;

      Window_Size (fWidth, fHeight);

      float       fBody = fHeight - WINDOW_BAR - 2.0f;
      std::string sFoot;

      if (jWindow.contains ("Foot"))
         sFoot = Tag ("tab", Icon (Text (jWindow["Foot"], "sIcon")) + Tag ("", Text (jWindow["Foot"], "sLabel")), Act_Text ("none"));

      if (jPage.size () > 1  &&  bTabs)
      {
         for (size_t n = 0; n < jPage.size (); n++)
            sNav += Tag (static_cast<int> (n) == std::max (m_nPage, 0) ? "tab on" : "tab", Icon (Text (jPage[n], "sIcon")) + Tag ("grow cut", Text (jPage[n], "sTitle")), Act_Text ("page:" + std::to_string (n)));

         sNav = Tag ("nav", sNav + Tag ("", "", Style ("flex: 1 1 0;")) + sFoot, Style ("width: " + Dp (std::min (WINDOW_NAV, fWidth * 0.4f)) + "; height: " + Dp (fBody) + ";"));
      }
      else if (jPage.size () > 1  &&  m_nPage >= 0  &&  m_nPage < static_cast<int> (jPage.size ()))
      {
         sBack  = Button ("back", "back", "plain");
         sTitle = Text (jPage[static_cast<size_t> (m_nPage)], "sTitle");
      }

      sResult = Tag ("window",
         Tag ("bar", sBack + Tag ("title cut", sTitle) + (sOwner.empty () ? std::string () : Tag ("owner still", "from " + sOwner)) + Tag ("grow", "") + Button ("close", "close", "plain"), Style ("height: " + Dp (WINDOW_BAR) + ";")) +
         Tag ("halves", sNav + "<div id=\"page\" class=\"page\" style=\"height: " + Dp (fBody) + ";\"></div>"),
         Style ("width: " + Dp (fWidth) + "; height: " + Dp (fHeight) + ";"));
   }

   return sResult;
}

std::string HUD::CONTENT::Page () const
{
   std::string sResult;

   if (m_jWindow.contains (m_sWindow))
   {
      const nlohmann::json& jPage = m_jWindow[m_sWindow]["Page"];
      bool                  bOpen = (jPage.size () == 1  ||  m_nPage >= 0  ||  Dialog () == kDIALOG_TABS);

      if (bOpen)
      {
         size_t nPage = static_cast<size_t> (std::clamp (m_nPage, 0, static_cast<int> (jPage.size ()) - 1));

         for (const nlohmann::json& jControl : jPage[nPage]["Control"])
            sResult += Control (jControl);

         sResult = Tag ("stack", sResult);
      }
      else
         sResult = Page_Index ();
   }

   return sResult;
}

std::string HUD::CONTENT::Page_Index () const
{
   return Field_Tag ("settings", "Search these settings") + Tag ("gap", "", Style ("height: 12dp;")) + "<div id=\"index\"></div>";
}

// The pages as tiles or as a list, for choosing one: those the search finds, by
// what they are called or by what is in them.
std::string HUD::CONTENT::Page_List () const
{
   const nlohmann::json& jWindow = m_jWindow[m_sWindow];
   const nlohmann::json& jPage   = jWindow["Page"];
   bool                  bTiles  = (Dialog () == kDIALOG_TILES);
   float                 fWidth  = 0.0f;
   float                 fHeight = 0.0f;
   std::string           sGroup;
   std::string           sResult;

   Window_Size (fWidth, fHeight);

   // The page's scroll bar and the window's border take 12.
   float fInside = fWidth - 2.0f * WINDOW_PADDING - 12.0f;
   int   nAcross = std::max (static_cast<int> ((fInside + TILE_GAP) / (TILE_WIDTH + TILE_GAP)), 1);
   float fTile   = std::floor ((fInside - TILE_GAP * static_cast<float> (nAcross - 1)) / static_cast<float> (nAcross)) - 0.5f;

   for (size_t n = 0; n < jPage.size (); n++)
   {
      std::string sTitle = Text (jPage[n], "sTitle");
      std::string sNote  = Text (jPage[n], "sNote");
      std::string sAct   = Act_Text ("page:" + std::to_string (n));
      std::string sInside;

      for (const nlohmann::json& jControl : jPage[n]["Control"])
         sInside += " " + Text (jControl, "sLabel");

      bool bFound = Match (Field_Text ("settings"), sTitle + " " + sNote + sInside);

      if (!bFound)
      {
         // Not this one.
      }
      else if (bTiles)
         sResult += Tag ("tile", Icon (Text (jPage[n], "sIcon")) + Tag ("", sTitle, Style ("font-weight: 600;")) + Tag ("note", sNote), Style ("width: " + Dp (fTile) + "; height: 112dp;") + " " + sAct);
      else
      {
         std::string sNext = Text (jPage[n], "sGroup");

         if (sNext != sGroup)
            sResult += Tag ("heading", sNext, Style ("padding: 10dp 12dp 4dp 12dp;"));

         sResult += Tag ("entry", Icon (Text (jPage[n], "sIcon")) + Tag ("grow", Tag ("cut", sTitle) + Tag ("note cut", sNote)) + Icon ("next"), sAct);
         sGroup   = sNext;
      }
   }

   if (sResult.empty ())
      sResult = Tag ("note", "Nothing found", Style ("padding: 2dp 4dp;"));
   else if (bTiles)
      sResult = Tag ("tiles", sResult);

   if (jWindow.contains ("Foot"))
      sResult += Tag ("gap", "") + Tag ("flow", Action (Text (jWindow["Foot"], "sLabel"), Text (jWindow["Foot"], "sIcon"), "none"));

   return sResult;
}

std::string HUD::CONTENT::Control (const nlohmann::json& jControl) const
{
   std::string sKind  = Text (jControl, "sKind");
   std::string sId    = Text (jControl, "sId");
   std::string sLabel = Text (jControl, "sLabel");
   std::string sNote  = Text (jControl, "sNote");
   std::string sIcon  = Text (jControl, "sIcon");
   std::string sResult;

   if (sKind == "slider")
   {
      auto Number_Text = [&] (const char* szKey) { return jControl.contains (szKey) ? jControl[szKey].dump () : std::string ("0"); };

      double      dValue = (m_jValue.contains (sId)  &&  m_jValue[sId].is_number ()) ? m_jValue[sId].get<double> () : 0.0;
      std::string sEnds;

      if (jControl.contains ("sLess"))
         sEnds = Tag ("flow", Tag ("note grow", Text (jControl, "sLess")) + Tag ("note still", Text (jControl, "sMore")));

      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + "<div class=\"still\" id=\"value-" + sId + "\">" + Value_Text (sId) + "</div>") +
         "<input type=\"range\" class=\"range\" slide=\"" + sId + "\" min=\"" + Number_Text ("fMin") + "\" max=\"" + Number_Text ("fMax") + "\" step=\"" + Number_Text ("fStep") + "\" value=\"" + std::to_string (std::lround (dValue)) + "\"/>" + sEnds);
   }
   else if (sKind == "switch")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + Tag (IsOn (sId) ? "switch on" : "switch", Tag ("pip", ""))), Act_Text ("toggle:" + sId));
   else if (sKind == "choice")
   {
      std::string sOption;

      for (const nlohmann::json& jOption : jControl["Option"])
         sOption += Tag (Choice (sId) == Text (jOption, "sId") ? "option on" : "option", Tag ("", Text (jOption, "sLabel")), Act_Text ("set:" + sId + "=" + Text (jOption, "sId")));

      // Beside its label while there is room, and under it when there is not.
      sResult = IsNarrow () ? Tag ("card", Tag ("", sLabel) + Tag ("gap", "") + Tag ("options", sOption))
                            : Tag ("card", Tag ("flow", Tag ("grow", sLabel) + Tag ("options still", sOption)));
   }
   else if (sKind == "step")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + Tag ("still", Value_Text (sId)) + Tag ("option", Tag ("", "-"), Act_Text ("step:" + sId + "=less")) + Tag ("option", Tag ("", "+"), Act_Text ("step:" + sId + "=more"))));
   else if (sKind == "field")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", Tag ("note", sLabel) + Tag ("", Text (jControl, "sText").empty () ? std::string ("Not set") : Text (jControl, "sText"))) + (Flag (jControl, "bEdit") ? Button ("edit", "none", "plain") : std::string ())));
   else if (sKind == "button")
      sResult = Tag ("flow", Action (sLabel, sIcon, Text (jControl, "sAct").empty () ? std::string ("none") : Text (jControl, "sAct")));
   else if (sKind == "note")
      sResult = Tag ("note", sLabel, Style ("padding: 2dp 4dp;"));
   else if (sKind == "person")
   {
      std::string sButton;

      for (const nlohmann::json& jButton : jControl["Button"])
         sButton += Button (Escape (jButton.get<std::string> ()), "none", "plain");

      sResult = Tag ("card", Tag ("flow", Tag ("disc", sIcon.empty () ? Tag ("", sLabel.substr (0, 1)) : Icon (sIcon), Color (jControl)) + Tag ("grow", Tag ("cut", sLabel) + Tag ("note cut", sNote)) + sButton));
   }
   else if (sKind == "swatch")
   {
      std::string sColor;

      for (const nlohmann::json& jColor : jControl["Color"])
      {
         std::string sOne = Escape (jColor.get<std::string> ());

         sColor += Tag (Choice (sId) == sOne ? "swatch on" : "swatch", "", Style ("background-color: #" + sOne + ";") + " " + Act_Text ("set:" + sId + "=" + sOne));
      }

      sResult = Tag ("card", Tag ("", sLabel) + Tag ("gap", "") + Tag ("options", sColor));
   }
   else if (sKind == "usage")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + Tag ("note still", sNote)) + Tag ("meter line", Tag ("option on", "", Style ("display: block; padding: 0; height: 6dp; width: " + std::to_string (jControl.value ("fShare", 0)) + "%;")), Style ("height: 6dp;")));
   else if (sKind == "keys")
   {
      std::string sKey;

      for (const nlohmann::json& jKey : jControl["Key"])
         sKey += Tag ("key still", Escape (jKey.get<std::string> ()));

      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + sKey));
   }
   else if (sKind == "sound")
   {
      // How far away voices stay clear, around the listener's head.
      float       fReach = 60.0f + 0.9f * jControl.value ("fShare", 50.0f);
      std::string sHead  = Tag ("disc", Icon ("person"), Style ("background-color: #7C828A;"));
      std::string sRound = "display: flex; align-items: center; justify-content: center; ";

      sResult = Tag ("card", Tag ("", Tag ("", Tag ("", sHead, Style (sRound + "width: " + Dp (fReach) + "; height: " + Dp (fReach) + "; border-radius: " + Dp (0.5f * fReach) + "; background-color: #FF8FA0C0;")),
         Style (sRound + "width: 160dp; height: 160dp; border-radius: 80dp; background-color: #FFFFFFD0;")), Style (sRound)));
   }
   else if (sKind == "skins")
   {
      for (int n = 0; n < SKIN_COUNT; n++)
      {
         SKIN Skin;
         Skin.Load (s_aszSkin[n]);

         sResult += Tag ("card", Tag ("flow", Icon ("palette") + Tag ("grow", Escape (Skin.Name ())) + (n == m_nSkin ? Icon ("check") : std::string ())), Act_Text ("skin:" + std::to_string (n)));
      }
   }

   return sResult;
}
