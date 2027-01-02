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

static constexpr float NARROW_ROOM    = 640.0f;    // dp: a HUD under this takes the skin's narrow layout
static constexpr float SEARCH_MIN     = 140.0f;    // the search field beside its button; with less room than this it goes in the panel
static constexpr float SEARCH_MAX     = 300.0f;
static constexpr float SEARCH_ENDS    = 78.0f;     // the search bar's two buttons, padding, and border
static constexpr float MORE_WIDTH     = 260.0f;    // the side menu of a thing found
static constexpr float KNOB_HALF      = 90.0f;     // kept clear for the knob, on each side of the middle
static constexpr float KNOB_ROOM      = 40.0f;     // kept clear for it at the end of the open drawer
static constexpr float DRAWER_WIDTH   = 580.0f;
static constexpr float QUICK_ARROW    = 28.0f;
static constexpr float QUICK_WIDTH    = 74.0f;     // the mute button, the arrow, padding, and border
static constexpr float QUICK_OPEN     = 232.0f;
static constexpr float QUICK_WIDE     = 300.0f;    // with something of a fabric's in it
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
static constexpr float NUMBER_WIDTH   = 110.0f;    // the field of a number
static constexpr size_t OPTION_BESIDE = 4;         // more options than this go under their label
static constexpr int   TAB_MAX        = 5;         // more pages than this become tiles
static constexpr int   TASK_MIN       = 3;         // fewer icons than this and the taskbar is a nub
static constexpr int   TASK_MORE      = -2;        // m_nTask when the icons that did not fit are open
static constexpr double BANNER_TIME   = 6.0;       // seconds
static constexpr int   HISTORY_MAX    = 30;        // rows shown at once; typing finds the rest

namespace
{
   const char* const s_aszSkin[] = { HUD_SKIN_DEFAULT, HUD_SKIN_DAYLIGHT, };

   constexpr int SKIN_COUNT = 2;

   // The buttons under the close button.
   const char* const MAIN = R"json(
   [
      { "sIcon": "help",     "sAct": "open:help",    "sClass": "help" },
      { "sIcon": "settings", "sAct": "open:settings" },
      { "sIcon": "friends",  "sAct": "open:friends", "bSample": true  },
      { "sIcon": "browser",  "sAct": "open:browser"  },
      { "sIcon": "feedback", "sAct": "none",         "bSample": true  }
   ]
   )json";

   // What comes from the samples, and is empty without them.
   const char* const s_aszSample[] = { "Notice", "Banner", "Taskbar", };

   // By edge. What is on one opens away from it, and closes toward it.
   const char* const s_aszEdge[]  = { "top",  "bottom", "left",     "right",    };
   const char* const s_aszOpen[]  = { "down", "up",     "next",     "previous", };
   const char* const s_aszClose[] = { "up",   "down",   "previous", "next",     };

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
      ".pill { display: flex; flex-direction: row; align-items: center; }\n"
      ".over { position: absolute; }\n"
      ".knob { column-gap: 6dp; position: relative; }\n"
      ".pull { position: absolute; display: flex; align-items: center; z-index: 1; }\n"
      ".pull.top { flex-direction: column; }\n"
      ".pull.bottom { flex-direction: column-reverse; }\n"
      ".pull.left { flex-direction: row; }\n"
      ".pull.right { flex-direction: row-reverse; }\n"
      ".pull .knob { box-sizing: border-box; justify-content: center; width: 56dp; padding: 0; }\n"
      ".drawer { flex-shrink: 0; }\n"
      ".knob.top, .drawer.top { border-top-width: 0; border-top-left-radius: 0; border-top-right-radius: 0; }\n"
      ".knob.bottom, .drawer.bottom { border-bottom-width: 0; border-bottom-left-radius: 0; border-bottom-right-radius: 0; }\n"
      ".knob.left, .drawer.left { border-left-width: 0; border-top-left-radius: 0; border-bottom-left-radius: 0; }\n"
      ".knob.right, .drawer.right { border-right-width: 0; border-top-right-radius: 0; border-bottom-right-radius: 0; }\n"
      ".tab { column-gap: 10dp; }\n"
      ".action { column-gap: 6dp; }\n"
      ".row, .entry { display: flex; flex-direction: row; align-items: center; column-gap: 10dp; }\n"
      ".tile { display: flex; flex-direction: column; row-gap: 6dp; }\n"
      ".tiles { display: flex; flex-direction: row; flex-wrap: wrap; gap: 10dp; }\n"
      ".pop { position: absolute; overflow-x: hidden; overflow-y: auto; }\n"
      ".scroll { overflow-x: hidden; overflow-y: auto; }\n"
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
      ".dot { flex-shrink: 0; }\n"
      ".switch.on .pip { left: 21dp; }\n"
      ".options { display: flex; flex-direction: row; flex-wrap: wrap; gap: 6dp; }\n"
      ".disc { display: flex; flex-shrink: 0; align-items: center; justify-content: center; width: 36dp; height: 36dp; border-radius: 18dp; color: #ffffff; font-weight: 600; }\n"
      ".chip { display: flex; flex-shrink: 0; align-items: center; justify-content: center; width: 32dp; height: 32dp; border-radius: 8dp; color: #ffffff; }\n"
      ".spot { display: flex; flex-direction: column; align-items: center; row-gap: 4dp; width: 84dp; position: relative; }\n"
      ".swatch { flex-shrink: 0; }\n"
      ".shield { position: absolute; right: 2dp; bottom: 2dp; }\n"
      ".meter { height: 6dp; margin-top: 8dp; border-radius: 3dp; overflow: hidden; }\n"
      ".meter div { height: 6dp; }\n"
      ".corner { position: absolute; }\n"
      "img { display: block; flex-shrink: 0; }\n"
      ".chip img, .disc img { width: 32dp; height: 32dp; }\n"
      ".overlay img { width: 40dp; height: 40dp; }\n"
      ".knob img { width: 20dp; height: 20dp; }\n"
      ".row .chip { overflow: hidden; }\n"
      ".knob img.logo { width: auto; height: 20dp; }\n"
      ".card img.logo { width: auto; height: 28dp; margin-bottom: 2dp; }\n"
      ".letter { font-weight: 600; }\n"
      ".overlay .letter { font-size: 22dp; }\n"
      "input.text { display: block; width: 100%; height: 36dp; line-height: 18dp; cursor: text; tab-index: auto; }\n"
      ".field { position: relative; }\n"
      ".within { position: relative; }\n"
      ".within input.text { padding-right: 38dp; }\n"
      ".erase { position: absolute; right: 6dp; top: 6dp; }\n"
      ".erase .button.plain { width: 24dp; height: 24dp; border-radius: 7dp; }\n"
      ".chain .field input.text { background-color: transparent; border-width: 0; padding: 9dp 10dp; }\n"
      ".digits { display: flex; flex-direction: row; justify-content: flex-end; }\n"
      ".digit { width: 0.66em; text-align: center; }\n"
      ".crumbs { display: flex; flex-direction: row; flex-wrap: wrap; align-items: center; }\n"
      ".placeholder { position: absolute; left: 12dp; right: 12dp; top: 0; height: 36dp; line-height: 36dp; pointer-events: none; }\n"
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

   // RmlUi has no placeholders, so an empty field's is an element over it.
   std::string Field_Tag (const std::string& sField, const std::string& sPlaceholder)
   {
      return Tag ("field", "<input type=\"text\" class=\"text\" field=\"" + sField + "\"/><div class=\"note placeholder cut\" id=\"placeholder-" + sField + "\">" + sPlaceholder + "</div>");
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

   // Of any kind, when sKind is empty.
   const nlohmann::json* Control_Seek (const nlohmann::json& jList, const std::string& sId, const std::string& sKind)
   {
      const nlohmann::json* pResult = nullptr;

      for (const nlohmann::json& jControl : jList)
      {
         if (jControl.value ("sId", std::string ()) == sId  &&  (sKind.empty ()  ||  jControl.value ("sKind", std::string ()) == sKind))
            pResult = &jControl;
         else if (!pResult  &&  jControl.contains ("Control"))
            pResult = Control_Seek (jControl["Control"], sId, sKind);
      }

      return pResult;
   }

   // What clicking a button does.
   std::string Act_Of (const nlohmann::json& jButton)
   {
      std::string sAct = jButton.value ("sAct", std::string ());

      return (sAct.empty ()  ||  jButton.value ("bDisabled", false)) ? std::string ("none") : sAct;
   }

   // How a type of result is headed, and the icon of one that gives none.
   struct FOUND
   {
      const char* szType;
      const char* szHeading;
      const char* szIcon;
   };

   const FOUND s_aFound[] =
   {
      { "place",      "Places",      "map"    },
      { "suggestion", "Suggestions", "search" },
      { "live",       "Right now",   "clock"  },
      { "answer",     "Answer",      "info"   },
      { "people",     "People",      "person" },
      { "general",    "More",        "globe"  },
   };

   const FOUND& Found_Find (const std::string& sType)
   {
      const FOUND* pResult = &s_aFound[5];

      for (const FOUND& Found : s_aFound)
      {
         if (sType == Found.szType)
            pResult = &Found;
      }

      return *pResult;
   }
}

HUD::CONTENT::CONTENT (HUD* pHud, ENGINE* pEngine) :
   m_pHud        (pHud),
   m_pEngine     (pEngine),
   m_jSample     (nlohmann::json::parse (HUD_SAMPLE, nullptr, false)),
   m_jWindow     (nlohmann::json::parse (HUD_SAMPLE_WINDOW, nullptr, false)),
   m_jContent    (nlohmann::json::object ()),
   m_jValue      (nlohmann::json::object ()),
   m_nSkin       (0),
   m_fRoomX      (0.0f),
   m_fRoomY      (0.0f),
   m_fScale      (1.0f),
   m_bAlone      (false),
   m_bSample     (false),
   m_bAdjust     (false),
   m_bMenu       (false),
   m_bFull       (false),
   m_ePopup      (kPOPUP_NONE),
   m_nMore       (-1),
   m_nTime       (0),
   m_nTask       (-1),
   m_bCopresence (false),
   m_bNub        (false),
   m_bAddress    (false),
   m_bDetails    (false),
   m_bAdd        (false),
   m_bEdit       (false),
   m_nPick       (-1),
   m_bQuick_Told (false),
   m_bSearch_Told (false),
   m_nPage       (-1),
   m_dBanner_End (-1.0),
   m_bFocus      (false),
   m_bFocus_All  (false)
{
   for (const nlohmann::json& jWindow : m_jWindow)
   {
      for (const nlohmann::json& jPage : jWindow["Page"])
         Value_Default (jPage["Control"]);
   }

   for (const nlohmann::json& jTask : m_jSample["Taskbar"])
      Value_Default (jTask["Control"]);

   m_jContent["Primary"] = nlohmann::json::object ();

   for (const char* szList : { "History", "Overlay", "Directory", "Time", "Fabric", "Result", "Pending", "Copresence" })
      m_jContent[szList] = nlohmann::json::array ();

   Sample_Update ();
   Key_Update ();
}

const std::vector<HUD::CONTENT::REGION>& HUD::CONTENT::Region ()
{
   static const std::vector<REGION> s_aRegion =
   {
      { "window",    nullptr,  },
      { "page",      "window", },
      { "index",     "page",   },
      { "search",    nullptr,  },
      { "found",     "search", },
      { "aside",     "search", },
      { "quick",     nullptr,  },
      { "copresence", "quick", },
      { "times",     "quick",  },
      { "knob",      nullptr,  },
      { "erase",     "knob",   },
      { "details",   "knob",   },
      { "history",   "knob",   },
      { "overlays",  "knob",   },
      { "directory", "overlays", },
      { "notices",   nullptr,  },
      { "profile",   nullptr,  },
      { "menu",      nullptr,  },
      { "main",      nullptr,  },
      { "taskbar",   nullptr,  },
      { "full",      nullptr,  },
      { "adjust",    nullptr,  },
   };

   return s_aRegion;
}

const HUD::SKIN&   HUD::CONTENT::Skin () const { return m_Skin; }
const std::string& HUD::CONTENT::Key  () const { return m_sKey; }

bool HUD::CONTENT::Alone (bool bAlone)
{
   bool bResult = (bAlone != m_bAlone);

   m_bAlone = bAlone;

   return bResult;
}

void HUD::CONTENT::Room (float fRoomX, float fRoomY, float fScale)
{
   m_fRoomX = fRoomX;
   m_fRoomY = fRoomY;
   m_fScale = fScale;

   Key_Update ();
}

void HUD::CONTENT::Key_Update ()
{
   m_sKey = std::to_string (m_nSkin) + (IsNarrow () ? "n" : "w");
}

void HUD::CONTENT::Sample_Update ()
{
   nlohmann::json jMain = nlohmann::json::parse (MAIN);

   m_jContent["Main"] = nlohmann::json::array ();

   for (const nlohmann::json& jButton : jMain)
   {
      if (m_bSample  ||  !Flag (jButton, "bSample"))
         m_jContent["Main"].push_back (jButton);
   }

   for (const char* szList : s_aszSample)
      m_jContent[szList] = m_bSample ? m_jSample[szList] : nlohmann::json::array ();

   m_dBanner_End = -1.0;
   m_nTask       = -1;
}

// ---------------------------------------------------------------------------
// The host's content
// ---------------------------------------------------------------------------

void HUD::CONTENT::Give (const std::string& sName, const nlohmann::json& jContent)
{
   if (jContent.is_object ())
   {
      if (sName.compare (0, 7, "window.") == 0)
         m_jWindow[sName.substr (7)] = jContent;
      else if (sName == "value")
         m_jValue.update (jContent);
      else if (sName == "drawer")
      {
         bool bSame = (Field_Text ("address") == Primary_Url ());

         m_jContent.update (jContent);

         // A list the host has changed is not the one being asked about.
         if (jContent.contains ("Overlay"))
            m_nPick = -1;

         if (bSame)
            m_mapText["address"] = Primary_Url ();
      }
      else if (sName == "search")
         Search_Give (jContent);
      else if (sName == "copresence")
         Copresence_Give (jContent);
   }
   else if (sName == "time"  &&  jContent.is_array ())
   {
      m_jContent["Time"] = jContent;

      if (m_nTime >= static_cast<int> (jContent.size ()))
         m_nTime = 0;
   }
}

// The fabrics that answer searches here, and what they have found: every group's
// items in one list, each with whose it is and what type. What is on its way is in
// another, each with the item it comes before, so that it moves no item's index.
void HUD::CONTENT::Search_Give (const nlohmann::json& jSearch)
{
   nlohmann::json jResult  = nlohmann::json::array ();
   nlohmann::json jPending = nlohmann::json::array ();

   m_jContent["Fabric"]  = jSearch.value ("Fabric", nlohmann::json::array ());
   m_jContent["sQuery"]  = jSearch.value ("sQuery", std::string ());
   m_jContent["bEnter"]  = jSearch.value ("bEnter", false);
   m_jContent["bAsking"] = jSearch.value ("bAsking", false);

   for (const nlohmann::json& jGroup : jSearch.value ("Group", nlohmann::json::array ()))
   {
      for (nlohmann::json jItem : jGroup["Item"])
      {
         jItem["sFabric"] = jGroup["sFabric"];
         jItem["sType"]   = jGroup["sType"];

         jResult.push_back (std::move (jItem));
      }

      if (Flag (jGroup, "bPending"))
         jPending.push_back ({ { "sFabric", jGroup["sFabric"] }, { "sType", jGroup["sType"] }, { "nBefore", jResult.size () } });
   }

   m_jContent["Pending"] = std::move (jPending);

   if (jResult != m_jContent["Result"])
   {
      m_jContent["Result"] = std::move (jResult);
      m_nMore              = -1;
   }

   if (m_jContent["Fabric"].empty ()  &&  m_ePopup == kPOPUP_SEARCH)
      Dismiss ();
}

// The fabric that has the space in the quick menu, or none when it is empty. What
// the one before it had goes, its windows too.
void HUD::CONTENT::Copresence_Give (const nlohmann::json& jPanel)
{
   auto Is_Guest = [] (const std::string& sName) { return sName.compare (0, 6, "guest.") == 0; };
   auto Forget   = [&Is_Guest] (nlohmann::json& jFrom)
   {
      for (auto it = jFrom.begin (); it != jFrom.end ();)
      {
         if (Is_Guest (it.key ()))
            it = jFrom.erase (it);
         else
            ++it;
      }
   };

   Forget (m_jWindow);
   Forget (m_jValue);

   m_bCopresence            = jPanel.contains ("Control");
   m_jContent["Copresence"] = nlohmann::json::array ();

   if (m_bCopresence)
   {
      m_jContent["Copresence"] = jPanel["Control"];
      m_jContent["sOwner"]     = jPanel.value ("sOwner",  std::string ());
      m_jContent["sStatus"]    = jPanel.value ("sStatus", std::string ());
      m_jWindow.update (jPanel["Window"]);
      m_jValue.update  (jPanel["Value"]);
   }

   if (Is_Guest (m_sWindow)  &&  !m_jWindow.contains (m_sWindow))
      Close ();
}

// The value each control starts with, for those that give one.
void HUD::CONTENT::Value_Default (const nlohmann::json& jList)
{
   for (const nlohmann::json& jControl : jList)
   {
      if (jControl.contains ("sId")  &&  jControl.contains ("Value"))
         m_jValue[Text (jControl, "sId")] = jControl["Value"];

      if (jControl.contains ("Control"))
         Value_Default (jControl["Control"]);
   }
}

bool HUD::CONTENT::Event_Take (HUD::EVENT& Event)
{
   bool bQuick  = (m_ePopup == kPOPUP_QUICK);
   bool bSearch = (m_ePopup == kPOPUP_SEARCH);

   if (m_sWindow != m_sWindow_Told)
   {
      this->Event ("window", m_sWindow);

      // A fabric hears of its own, however they come to open and close.
      if (m_sWindow_Told.compare (0, 6, "guest.") == 0)
         this->Event (m_sWindow_Told, false);

      if (m_sWindow.compare (0, 6, "guest.") == 0)
         this->Event (m_sWindow, true);
   }

   if (bQuick != m_bQuick_Told)
      this->Event ("quick", bQuick);

   if (bSearch != m_bSearch_Told)
      this->Event ("search.open", bSearch);

   m_sWindow_Told = m_sWindow;
   m_bQuick_Told  = bQuick;
   m_bSearch_Told = bSearch;

   bool bResult = !m_aEvent.empty ();

   if (bResult)
   {
      Event = std::move (m_aEvent.front ());
      m_aEvent.pop_front ();
   }

   return bResult;
}

void HUD::CONTENT::Event (const std::string& sId, const nlohmann::json& jValue)
{
   m_aEvent.push_back ({ sId, jValue });
}

bool HUD::CONTENT::Config (const ENGINE::HUD_CHOICE& Hud)
{
   auto Show = [] (bool bAlways) { return bAlways ? "always" : "menu"; };

   nlohmann::json jConfig =
   {
      { "hud.zoom",         Hud.fZoom                          },
      { "hud.width",        Hud.fExtentX                       },
      { "hud.height",       Hud.fExtentY                       },
      { "hud.taskbar",      Hud.bColumn ? "column" : "nub"     },
      { "hud.dialog",       Hud.sDialog                        },
      { "hud.show.search",  Show (Hud.bShow_Search)            },
      { "hud.show.quick",   Show (Hud.bShow_Quick)             },
      { "hud.show.knob",    Show (Hud.bShow_Drawer)            },
      { "hud.show.taskbar", Show (Hud.bShow_Taskbar)           },
      { "hud.show.notices", Hud.bShow_Notices                  },
      { "hud.sample",       Hud.bSample                        },
   };

   bool bResult = (jConfig != m_jConfig);

   if (bResult)
   {
      m_jValue.update (jConfig);
      m_jConfig = std::move (jConfig);

      if (Hud.bSample != m_bSample)
      {
         m_bSample = Hud.bSample;
         Sample_Update ();
      }
   }

   return bResult;
}

void HUD::CONTENT::Config_Set (const ENGINE::HUD_CHOICE& Hud)
{
   ENGINE::CONFIG Config;

   m_pEngine->GetConfig (Config);
   Config.Hud = Hud;
   m_pEngine->SetConfig (Config);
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

// The first character of a name, which can take more than one byte.
std::string HUD::CONTENT::Initial (const std::string& sName)
{
   size_t nLength = sName.empty () ? 0 : 1;

   while (nLength < sName.size ()  &&  (static_cast<unsigned char> (sName[nLength]) & 0xC0) == 0x80)
      nLength++;

   return Escape (sName.substr (0, nLength));
}

// What does not zoom with the HUD is in pixels.
std::string HUD::CONTENT::Px (float fValue) const
{
   char szText[32];
   std::snprintf (szText, sizeof (szText), "%.1fpx", fValue * m_fScale);

   return szText;
}

// What stands for a fabric: the icon it gave, which the host has saved, else the
// one named from the skin, else the first letter of its name.
std::string HUD::CONTENT::Mark (const nlohmann::json& jBlock, const char* szName) const
{
   std::string sImage  = Text (jBlock, "sImage");
   std::string sIcon   = Text (jBlock, "sIcon");
   std::string sResult;

   if (!sImage.empty ())
      sResult = "<img src=\"file:" + sImage + "\"/>";
   else if (!sIcon.empty ())
      sResult = Icon (sIcon);
   else
      sResult = Tag ("letter", (jBlock.is_object ()  &&  jBlock.contains (szName)  &&  jBlock[szName].is_string ()) ? Initial (jBlock[szName].get<std::string> ()) : std::string ());

   return sResult;
}

std::string HUD::CONTENT::Chip (const nlohmann::json& jBlock) const
{
   return Tag ("chip", Mark (jBlock), Text (jBlock, "sImage").empty () ? Color (jBlock) : std::string ());
}

std::string HUD::CONTENT::Logo (const nlohmann::json& jBlock) const
{
   std::string sImage = Text (jBlock, "sImage_Logo");

   return sImage.empty () ? sImage : "<img class=\"logo\" src=\"file:" + sImage + "\"/>";
}

// A fabric, over a line about it. Its logo has the name in it, and so takes the
// place of the icon and the name. In a list each has an icon, or the first letter
// of its name, so that they line up.
std::string HUD::CONTENT::Who (const nlohmann::json& jBlock, const char* szNote, bool bList) const
{
   std::string sLogo = bList ? std::string () : Logo (jBlock);
   bool        bChip = bList  ||  (sLogo.empty ()  &&  !Text (jBlock, "sImage").empty ());

   return (bChip ? Chip (jBlock) : std::string ()) + Tag ("grow", (sLogo.empty () ? Tag ("cut", Text (jBlock, "sName")) : sLogo) + Tag ("note cut", Text (jBlock, szNote)));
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

std::string HUD::CONTENT::Primary_Url () const
{
   return m_jContent["Primary"].value ("sUrl", std::string ());
}

// An entry of one of the lists, or null.
const nlohmann::json* HUD::CONTENT::Item (const char* szList, int nIndex) const
{
   const nlohmann::json& jList = m_jContent[szList];

   return (nIndex >= 0  &&  nIndex < static_cast<int> (jList.size ())) ? &jList[static_cast<size_t> (nIndex)] : nullptr;
}

// The user decides what waits for the main menu. The menu button never does,
// and what is open stays. All of it is there while the HUD is being sized, and
// none but the open drawer while the HUD is off. There is no search where no
// fabric answers one.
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

   if ((sItem == "full"  &&  !m_bSample)  ||  (sItem == "search"  &&  m_jContent["Fabric"].empty ()))
      bResult = false;
   else if (m_bAdjust)
      bResult = true;
   else if (m_bAlone)
      bResult = (sItem == "knob"  &&  m_ePopup == kPOPUP_DRAWER);
   else if (sItem == "knob"  &&  m_ePopup == kPOPUP_DRAWER)
      bResult = true;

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

// In a window, the quick menu, or the taskbar.
const nlohmann::json* HUD::CONTENT::Control_Find (const std::string& sId, const std::string& sKind) const
{
   const nlohmann::json* pResult = Control_Seek (m_jContent["Copresence"], sId, sKind);

   for (const nlohmann::json& jWindow : m_jWindow)
   {
      for (const nlohmann::json& jPage : jWindow["Page"])
         pResult = pResult ? pResult : Control_Seek (jPage["Control"], sId, sKind);
   }

   for (const nlohmann::json& jTask : m_jContent["Taskbar"])
      pResult = pResult ? pResult : Control_Seek (jTask["Control"], sId, sKind);

   return pResult;
}

// As it is typed: no unit, and no zeros at the end.
std::string HUD::CONTENT::Number_Text (const nlohmann::json& jControl) const
{
   std::string sId = jControl.value ("sId", std::string ());
   std::string sResult;

   if (m_jValue.contains (sId)  &&  m_jValue[sId].is_number ())
   {
      char szText[64];
      std::snprintf (szText, sizeof (szText), "%.*f", std::clamp (jControl.value ("nDecimal", 0), 0, 6), m_jValue[sId].get<double> () * jControl.value ("fShow", 1.0));

      sResult = szText;

      if (sResult.find ('.') != std::string::npos)
      {
         sResult.erase (sResult.find_last_not_of ('0') + 1);

         if (sResult.back () == '.')
            sResult.pop_back ();
      }
   }

   return sResult;
}

std::string HUD::CONTENT::Value_Text (const std::string& sId) const
{
   std::string sResult;

   if (m_jValue.contains (sId)  &&  m_jValue[sId].is_number ())
   {
      const nlohmann::json* pControl = Control_Find (sId);
      double                dValue   = m_jValue[sId].get<double> ();

      if (pControl  &&  pControl->contains ("Stop"))
      {
         for (const nlohmann::json& jStop : (*pControl)["Stop"])
         {
            if (jStop.value ("fValue", 0.0) == dValue)
               sResult = Text (jStop, "sLabel");
         }
      }

      if (sResult.empty ())
      {
         char szText[64];
         std::snprintf (szText, sizeof (szText), "%.*f", pControl ? std::clamp (pControl->value ("nDecimal", 0), 0, 6) : 0, dValue * (pControl ? pControl->value ("fShow", 1.0) : 1.0));

         sResult = szText + (pControl ? Text (*pControl, "sUnit") : std::string ());
      }
   }

   return sResult;
}

// A slider's own position is its value, unless it has stops, when it is the
// number of the stop, or is logarithmic, when it is the value's log10.
double HUD::CONTENT::Slider_Value (const nlohmann::json& jControl, double dPosition) const
{
   double dResult = dPosition;

   if (jControl.contains ("Stop")  &&  !jControl["Stop"].empty ())
      dResult = jControl["Stop"][static_cast<size_t> (std::clamp (std::lround (dPosition), 0L, static_cast<long> (jControl["Stop"].size ()) - 1))].value ("fValue", 0.0);
   else if (Flag (jControl, "bLog"))
      dResult = std::pow (10.0, dPosition);

   return dResult;
}

// A value between two stops is shown at the nearer one.
double HUD::CONTENT::Slider_Place (const nlohmann::json& jControl, double dValue) const
{
   double dResult = dValue;

   if (jControl.contains ("Stop"))
   {
      double dNear = -1.0;

      for (size_t n = 0; n < jControl["Stop"].size (); n++)
      {
         double dAway = std::abs (jControl["Stop"][n].value ("fValue", 0.0) - dValue);

         if (dNear < 0.0  ||  dAway < dNear)
         {
            dNear   = dAway;
            dResult = static_cast<double> (n);
         }
      }
   }
   else if (Flag (jControl, "bLog"))
      dResult = std::log10 (std::max (dValue, 1.0e-6));

   return dResult;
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

   if (sId.compare (0, 4, "hud.") == 0)
   {
      ENGINE::CONFIG Config;
      m_pEngine->GetConfig (Config);

      ENGINE::HUD_CHOICE Hud = Config.Hud;

      Hud.bColumn       = (Choice ("hud.taskbar")      == "column");
      Hud.sDialog       =  Choice ("hud.dialog");
      Hud.bShow_Search  = (Choice ("hud.show.search")  != "menu");
      Hud.bShow_Quick   = (Choice ("hud.show.quick")   != "menu");
      Hud.bShow_Drawer  = (Choice ("hud.show.knob")    != "menu");
      Hud.bShow_Taskbar = (Choice ("hud.show.taskbar") != "menu");
      Hud.bShow_Notices = IsOn ("hud.show.notices");
      Hud.bSample       = IsOn ("hud.sample");

      Config_Set (Hud);
   }
   else
      Event (sId, jValue);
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
   m_nMore    = -1;
   m_nPick    = -1;
   m_bNub     = false;
   m_bAddress = false;
   m_bDetails = false;
   m_bAdd     = false;
   m_bEdit    = false;
   m_sFind.clear ();
   m_sDetails.clear ();
   m_setMenu.clear ();
}

// As it starts: nothing open, and nothing typed. What the user has set stays.
void HUD::CONTENT::Close_All ()
{
   Dismiss ();
   Close ();
   Type ("search", std::string ());

   m_bAdjust = false;
   m_bMenu   = false;
   m_bFocus  = false;
   m_mapText.clear ();
}

bool HUD::CONTENT::IsOpen () const
{
   return m_ePopup != kPOPUP_NONE  ||  m_bNub  ||  m_bAdjust;
}

bool HUD::CONTENT::IsInUse () const
{
   return IsOpen ()  ||  !m_sWindow.empty ();
}

// On the overlays, or with the URL ready to be typed over and the history out.
void HUD::CONTENT::Drawer_Open (bool bHistory)
{
   Dismiss ();

   m_ePopup             = kPOPUP_DRAWER;
   m_bAddress           = bHistory;
   m_mapText["address"] = Primary_Url ();

   Focus (bHistory ? "address" : "", bHistory);
}

// The host is asked what is at a URL the user might add.
void HUD::CONTENT::Find (const std::string& sUrl)
{
   m_sFind = sUrl;
   m_jContent.erase ("Found");

   if (!sUrl.empty ())
      Event ("overlay.find", sUrl);
}

void HUD::CONTENT::Slide (const std::string& sId, float fValue)
{
   const nlohmann::json* pControl = Control_Find (sId, "slider");

   if (pControl)
      Value_Set (sId, Slider_Value (*pControl, fValue));
}

// Until it is typed in, a field that is a setting holds its value.
std::string HUD::CONTENT::Field_Text (const std::string& sField) const
{
   auto                  it      = m_mapText.find (sField);
   const nlohmann::json* pNumber = (it == m_mapText.end ()) ? Control_Find (sField, "number") : nullptr;

   return (it != m_mapText.end ()) ? it->second : (pNumber ? Number_Text (*pNumber) : Choice (sField));
}

// The list under a field follows it.
void HUD::CONTENT::Type (const std::string& sField, const std::string& sText)
{
   if (sText != Field_Text (sField))
   {
      m_mapText[sField] = sText;

      if (sField == "search")
         Event ("search.ask", { { "sText", sText }, { "bEnter", false } });
      else if (sField == "add")
         m_sFind.clear ();
   }
}

void HUD::CONTENT::Enter (const std::string& sField)
{
   std::string sText = Field_Text (sField);

   sText.erase (0, sText.find_first_not_of (" \t"));
   sText.erase (sText.find_last_not_of (" \t") + 1);

   if (sField == "search")
      Event ("search.ask", { { "sText", sText }, { "bEnter", true } });
   else if (sField == "address")
   {
      if (!sText.empty ())
      {
         Event ("go", sText);
         Dismiss ();
      }
   }
   else if (sField == "add")
   {
      // Words narrow the list, and only a URL is looked up.
      if (sText.find ("://") != std::string::npos)
         Find (sText);
   }
   else if (const nlohmann::json* pNumber = Control_Find (sField, "number"))
   {
      char*  szEnd   = nullptr;
      double dShow   = pNumber->value ("fShow", 1.0);
      double dStep   = pNumber->value ("fStep", 0.0);
      double dNumber = std::strtod (sText.c_str (), &szEnd) / (dShow == 0.0 ? 1.0 : dShow);

      // What is not a number leaves it as it was.
      if (!sText.empty ()  &&  *szEnd == '\0'  &&  std::isfinite (dNumber)  &&  sText != Number_Text (*pNumber))
      {
         if (dStep > 0.0)
            dNumber = std::round (dNumber / dStep) * dStep;

         dNumber = std::max (dNumber, pNumber->value ("fMin", dNumber));
         dNumber = std::min (dNumber, pNumber->value ("fMax", dNumber));

         Value_Set (sField, dNumber);
      }

      m_mapText.erase (sField);
   }
   else if (Control_Find (sField))
   {
      m_mapText.erase (sField);
      Value_Set (sField, sText);
   }
}

void HUD::CONTENT::Typed_Take ()
{
   std::vector<std::string> asField;

   for (const auto& Typed : m_mapText)
   {
      if (Control_Find (Typed.first))
         asField.push_back (Typed.first);
   }

   for (const std::string& sField : asField)
      Enter (sField);
}

void HUD::CONTENT::Focus (const std::string& sField, bool bAll)
{
   m_bFocus     = true;
   m_sFocus     = sField;
   m_bFocus_All = bAll;
}

// The history is out for as long as the URL is being typed in, and a URL that has
// just been gone to is ready to be typed over.
void HUD::CONTENT::Focused (const std::string& sField)
{
   if (sField == "address"  &&  !m_bAddress  &&  !m_bFocus)
   {
      m_bAddress = true;
      m_bAdd     = false;
      m_bEdit    = false;

      Focus ("address", true);
   }
}

bool HUD::CONTENT::Focus_Take (std::string& sField, bool& bAll)
{
   bool bResult = m_bFocus;

   if (bResult)
   {
      sField   = m_sFocus;
      bAll     = m_bFocus_All;
      m_bFocus = false;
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
      m_jContent["Notice"].insert (m_jContent["Notice"].begin (), m_jContent["Banner"]);
   }
}

void HUD::CONTENT::Act (const std::string& sAct)
{
   Typed_Take ();

   size_t      nColon    = sAct.find (':');
   std::string sVerb     = sAct.substr (0, nColon);
   std::string sArgument = (nColon == std::string::npos) ? std::string () : sAct.substr (nColon + 1);
   size_t      nEqual    = sArgument.find ('=');
   std::string sId       = sArgument.substr (0, nEqual);
   std::string sValue    = (nEqual == std::string::npos) ? std::string () : sArgument.substr (nEqual + 1);
   int         nIndex    = std::atoi (sArgument.c_str ());

   const nlohmann::json* pHistory   = Item ("History",   nIndex);
   const nlohmann::json* pOverlay   = Item ("Overlay",   nIndex);
   const nlohmann::json* pDirectory = Item ("Directory", nIndex);
   const nlohmann::json* pResult    = Item ("Result",    nIndex);

   auto Url = [] (const nlohmann::json* pItem) { return pItem->value ("sUrl", std::string ()); };

   auto Popup_Toggle = [this] (ePOPUP ePopup)
   {
      bool bOpen = (m_ePopup != ePopup);

      Dismiss ();

      if (bOpen)
         m_ePopup = ePopup;
   };

   if (sVerb == "adjust-done")
      m_bAdjust = false;
   else if (sVerb == "adjust-reset")
   {
      ENGINE::HUD_CHOICE Hud;

      m_pHud->Zoom   (Hud.fZoom);
      m_pHud->Extent (Hud.fExtentX, Hud.fExtentY);
   }
   else if (m_bAdjust)
   {
      // Everything is out to be seen, and none of it to be used.
   }
   else if (sVerb == "adjust")
   {
      Dismiss ();
      Close ();
      m_bAdjust = true;
   }
   else if (sVerb == "menu")
   {
      m_bMenu = !m_bMenu;
      Dismiss ();

      if (!m_bMenu)
         Close ();
   }
   else if (sVerb == "full")
      m_bFull = !m_bFull;
   else if (sVerb == "quick")
      Popup_Toggle (kPOPUP_QUICK);
   else if (sVerb == "notices")
      Popup_Toggle (kPOPUP_NOTICES);
   else if (sVerb == "drawer")
   {
      if (m_ePopup == kPOPUP_DRAWER)
         Dismiss ();
      else
         Drawer_Open (false);
   }
   else if (sVerb == "address-open")
      Drawer_Open (true);
   else if (sVerb == "search")
   {
      Popup_Toggle (kPOPUP_SEARCH);

      if (m_ePopup == kPOPUP_SEARCH)
      {
         // What was typed here may have been for where the user was before.
         Event ("search.ask", { { "sText", Field_Text ("search") }, { "bEnter", false } });
         Focus ("search", true);
      }
   }
   else if (sVerb == "provider")
   {
      Event ("search.pick", { { "sFabric", sArgument } });
      Focus ("search", false);
   }
   else if (sVerb == "ask")
   {
      Enter ("search");
      Focus ("search", false);
   }
   else if (sVerb == "empty")
   {
      if (Field_Text (sArgument).empty ()  &&  sArgument == "address")
         Drawer_Open (false);
      else if (Field_Text (sArgument).empty ())
         Act (sArgument);
      else
      {
         Type (sArgument, std::string ());
         Focus (sArgument, false);
      }
   }
   else if (sVerb == "result"  &&  pResult)
   {
      if (pResult->value ("sType", std::string ()) == "suggestion")
      {
         Type ("search", pResult->value ("sTitle", std::string ()));
         Enter ("search");
      }
      else
         m_nMore = nIndex;

      Focus ("search", false);
   }
   else if (sVerb == "more")
   {
      m_nMore = pResult ? nIndex : -1;
      Focus ("search", false);
   }
   else if (sVerb == "choose"  &&  pResult)
   {
      size_t                nAction = std::strtoul (sArgument.c_str () + sArgument.find ('/') + 1, nullptr, 10);
      const nlohmann::json& jAction = (*pResult)["Action"];

      if (nAction < jAction.size ())
         Event ("search.act", { { "sFabric", (*pResult)["sFabric"] }, { "sId", jAction[nAction]["sId"] }, { "sData", pResult->value ("sData", std::string ()) } });

      m_nMore = -1;
      Focus ("search", false);
   }
   else if (sVerb == "time")
      m_nTime = nIndex;
   else if (sVerb == "toggle")
      Value_Set (sId, !IsOn (sId));
   else if (sVerb == "set")
   {
      const nlohmann::json* pChoice = Control_Find (sId, "choice");

      // One that waits for its fabric shows nothing new until the fabric says so.
      if (pChoice  &&  Flag (*pChoice, "bConfirm"))
         Event (sId, sValue);
      else
         Value_Set (sId, sValue);
   }
   else if (sVerb == "skin")
      Skin_Choose (nIndex);
   else if (sVerb == "reset")
   {
      ENGINE::HUD_CHOICE Hud;
      Hud.bSample = m_bSample;

      Config_Set (Hud);
      Config (Hud);
      Skin_Choose (0);
   }
   else if (sVerb == "host")
   {
      // A fabric's button can open a window too.
      size_t nPlus = sArgument.find ('+');

      Event (sArgument.substr (0, nPlus));

      if (nPlus != std::string::npos)
         Act (sArgument.substr (nPlus + 1));
   }
   else if (sVerb == "enter")
      Enter (sArgument);
   else if (sVerb == "banner"  &&  m_bSample)
      m_dBanner_End = m_pHud->Elapsed () + BANNER_TIME;
   else if (sVerb == "banner-close")
      m_dBanner_End = -1.0;
   else if (sVerb == "dismiss"  &&  nIndex >= 0  &&  nIndex < static_cast<int> (m_jContent["Notice"].size ()))
   {
      m_jContent["Notice"].erase (static_cast<size_t> (nIndex));

      if (m_jContent["Notice"].empty ())
         Dismiss ();
   }
   else if (sVerb == "clear")
   {
      m_jContent["Notice"].clear ();
      Dismiss ();
   }
   else if (sVerb == "open"  &&  sArgument == "details")
   {
      // They are about what is in the drawer, so that is where they are.
      if (m_ePopup != kPOPUP_DRAWER)
         Drawer_Open (false);

      m_bDetails           = true;
      m_bAddress           = false;
      m_bAdd               = false;
      m_mapText["address"] = Primary_Url ();
   }
   else if (sVerb == "details")
   {
      if (m_bDetails  &&  m_sDetails.empty ())
         m_bDetails = false;
      else
      {
         m_sDetails.clear ();
         Event ("details");
      }
   }
   else if (sVerb == "details-close")
      m_bDetails = false;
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

         if (nIndex >= 0  &&  nIndex < static_cast<int> (m_jContent["Taskbar"].size ()))
            m_jContent["Taskbar"][static_cast<size_t> (nIndex)]["bAttention"] = false;
      }
   }
   else if (sVerb == "submenu")
   {
      if (m_setMenu.erase (sArgument) == 0)
         m_setMenu.insert (sArgument);
   }
   else if (sVerb == "go"  &&  pHistory)
   {
      Event ("go", Url (pHistory));
      Dismiss ();
   }
   else if (sVerb == "forget"  &&  pHistory)
   {
      Event ("forget", Url (pHistory));
      m_jContent["History"].erase (static_cast<size_t> (nIndex));
   }
   else if (sVerb == "add")
   {
      m_bAdd  = !m_bAdd;
      m_bEdit = false;
      m_nPick = -1;
      m_sFind.clear ();
      m_mapText.erase ("add");

      if (m_bAdd)
         Event ("overlay.list");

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
   else if (sVerb == "find"  &&  pDirectory)
      Find (m_sFind == Url (pDirectory) ? std::string () : Url (pDirectory));
   else if (sVerb == "adopt"  &&  !m_sFind.empty ())
   {
      Event ("overlay.add", { { "sUrl", m_sFind }, { "bGlobal", sArgument == "everywhere" } });
      m_bAdd = false;
      m_sFind.clear ();
   }
   else if (sVerb == "overlay"  &&  pOverlay)
   {
      if (m_bEdit)
      {
         m_sDetails = Url (pOverlay);
         Event ("details", m_sDetails);
      }
      else if (Flag (*pOverlay, "bChanged"))
         m_nPick = (m_nPick == nIndex) ? -1 : nIndex;
      else
         Event ("overlay.toggle", Url (pOverlay));
   }
   else if (sVerb == "remove"  &&  pOverlay)
      Event ("overlay.remove", Url (pOverlay));
   else if (sVerb == "scope"  &&  pOverlay)
      Event ("overlay.global", { { "sUrl", Url (pOverlay) }, { "bGlobal", !Flag (*pOverlay, "bGlobal") } });
   else if (sVerb == "trust"  &&  pOverlay)
      Event ("overlay.trust", Url (pOverlay));
   else if (sVerb == "shift"  &&  Item ("Overlay", std::atoi (sId.c_str ()))  &&  Item ("Overlay", std::atoi (sValue.c_str ())))
   {
      nlohmann::json& jList  = m_jContent["Overlay"];
      nlohmann::json  jMoved = jList[std::strtoul (sId.c_str (), nullptr, 10)];

      jList.erase (std::strtoul (sId.c_str (), nullptr, 10));
      jList.insert (jList.begin () + std::atoi (sValue.c_str ()), jMoved);
   }
   else if (sVerb == "shifted")
   {
      nlohmann::json jOrder = nlohmann::json::array ();

      for (const nlohmann::json& jOne : m_jContent["Overlay"])
         jOrder.push_back (jOne.value ("sUrl", std::string ()));

      Event ("overlay.order", jOrder);
   }
}

// ---------------------------------------------------------------------------
// Document
// ---------------------------------------------------------------------------

std::string HUD::CONTENT::Document () const
{
   bool        bNarrow = IsNarrow ();
   float       fMargin = m_Skin.Margin ();
   float       fInset  = fMargin + m_Skin.Button () + m_Skin.Gap ();
   std::string sGap    = Dp (m_Skin.Gap ());
   std::string sBody;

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

   sBody += "<div id=\"adjust\" class=\"fill off\"></div>";

   return std::string ("<rml><head><style>\n") + STRUCTURE + m_Skin.Style () + "</style></head><body>" + sBody + "</body></rml>";
}

std::string HUD::CONTENT::Markup (const std::string& sRegion) const
{
   std::string sResult;

        if (sRegion == "adjust")  sResult = Adjust ();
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
   else if (sRegion == "aside")
   {
      if (m_ePopup == kPOPUP_SEARCH)
         sResult = Search_More ();
   }
   else if (sRegion == "copresence")
   {
      if (m_ePopup == kPOPUP_QUICK  &&  m_bCopresence)
      {
         std::string sStatus = Text (m_jContent, "sStatus");

         sResult = Tag ("flow", Tag ("still", "Co-presence:") + Tag ("grow", Tag ("cut", Text (m_jContent, "sOwner"))) + Tag (sStatus == "open" ? "dot on" : sStatus == "opening" ? "dot pending" : "dot", ""), Style ("padding: 4dp 10dp 8dp 10dp;")) +
            Row_List (m_jContent["Copresence"]);
      }
   }
   else if (sRegion == "times")
   {
      if (m_ePopup == kPOPUP_QUICK)
         sResult = Times ();
   }
   else if (sRegion == "history"  ||  sRegion == "overlays"  ||  sRegion == "erase")
   {
      // The address of where the user is already is not a search.
      bool bSame = (Field_Text ("address") == Primary_Url ());

      if (m_ePopup != kPOPUP_DRAWER  ||  m_bDetails)
      {
         // None of them.
      }
      else if (sRegion == "erase")
         sResult = (m_bAddress  ||  !bSame) ? Button ("close", "empty:address", "plain") : std::string ();
      else if (sRegion == "overlays")
         sResult = (m_bAddress  ||  !bSame) ? std::string () : Overlays ();
      else if (m_bAddress  ||  !bSame)
      {
         sResult = History (bSame ? std::string () : Field_Text ("address"));

         if (sResult.empty ())
            sResult = Tag ("note", bSame ? "Nowhere yet" : "Nowhere you have been. Enter goes there.", Style ("padding: 12dp 10dp 4dp 10dp;"));
      }
   }
   else if (sRegion == "details")
   {
      if (m_ePopup == kPOPUP_DRAWER  &&  m_bDetails)
         sResult = Details ();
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

// The HUD's edges, with a handle at each side and corner, and its zoom in the
// middle. None of it changes size with the zoom, so what is being dragged stays
// under the pointer. The track's middle has to be the HUD's: see Grip_Move.
std::string HUD::CONTENT::Adjust () const
{
   std::string sResult;

   if (m_bAdjust)
   {
      auto Value = [this] (const char* szId) { return (m_jValue.contains (szId)  &&  m_jValue[szId].is_number ()) ? m_jValue[szId].get<float> () : 1.0f; };

      const char* const aszX[] = { "left", "", "right", };
      const char* const aszY[] = { "top",  "", "bottom", };

      float fZoom = Value ("hud.zoom");
      float fAt   = std::clamp (std::log (fZoom / ZOOM_MIN) / std::log (ZOOM_MAX / ZOOM_MIN), 0.0f, 1.0f);

      sResult = Tag ("corner", "", Style ("left: 0; top: 0; right: 0; bottom: 0; border-width: " + Px (2.0f) + ";"));

      for (int nX = 0; nX < 3; nX++)
      {
         for (int nY = 0; nY < 3; nY++)
         {
            if (nX != 1  ||  nY != 1)
            {
               std::string sX    = aszX[nX];
               std::string sY    = aszY[nY];
               std::string sSpot = (sX.empty () ? "left: 50%; margin-left: " + Px (-9.0f) : sX + ": 0") + "; " + (sY.empty () ? "top: 50%; margin-top: " + Px (-9.0f) : sY + ": 0") + "; ";
               std::string sTurn = sX.empty () ? "ns-resize" : sY.empty () ? "ew-resize" : (nX == nY) ? "nwse-resize" : "nesw-resize";

               sResult += Tag ("corner", "", "grip=\"" + sX + (sX.empty ()  ||  sY.empty () ? "" : "-") + sY + "\" " +
                  Style (sSpot + "width: " + Px (18.0f) + "; height: " + Px (18.0f) + "; border-width: " + Px (4.0f) + "; border-radius: " + Px (4.0f) + "; background-color: #FFFFFF; pointer-events: auto; cursor: " + sTurn + ";"));
            }
         }
      }

      std::string sText   = "font-size: " + Px (14.0f) + "; line-height: " + Px (20.0f) + "; white-space: nowrap; ";
      std::string sButton = Style (sText + "height: " + Px (32.0f) + "; padding: 0 " + Px (14.0f) + "; border-radius: " + Px (16.0f) + "; flex: 1 1 0; justify-content: center;");

      std::string sTrack = Tag ("",
         Tag ("line", "", Style ("position: absolute; left: 0; right: 0; top: " + Px (10.0f) + "; height: " + Px (4.0f) + "; margin: 0;")) +
         Tag ("pip", "", Style ("left: " + std::to_string (fAt * 100.0f) + "%; top: " + Px (3.0f) + "; margin-left: " + Px (-9.0f) + "; width: " + Px (18.0f) + "; height: " + Px (18.0f) + "; border-radius: " + Px (9.0f) + ";")),
         "grip=\"zoom\" " + Style ("position: relative; width: " + Px (ADJUST_TRACK) + "; height: " + Px (24.0f) + "; cursor: pointer;"));

      std::string sBox = Tag ("window",
         Tag ("", Tag ("", "Zoom", Style (sText + "flex: 1 1 0;")) + Tag ("", std::to_string (std::lround (fZoom * 100.0f)) + "%", Style (sText)), Style ("display: flex; flex-direction: row;")) +
         sTrack +
         Tag ("", Tag ("action", Tag ("", "Reset"), Act_Text ("adjust-reset") + " " + sButton) + Tag ("action on", Tag ("", "Done"), Act_Text ("adjust-done") + " " + sButton), Style ("display: flex; flex-direction: row; column-gap: " + Px (8.0f) + "; margin-top: " + Px (10.0f) + ";")),
         Style ("padding: " + Px (14.0f) + "; border-radius: " + Px (14.0f) + ";"));

      sResult += Tag ("fill", sBox, Style ("display: flex; align-items: center; justify-content: center;"));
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
      fResult = std::min (0.5f * m_fRoomX - KNOB_HALF - m_Skin.Margin () - QUICK_WIDTH - 2.0f * m_Skin.Gap () - SEARCH_ENDS, SEARCH_MAX);

   return (fResult < SEARCH_MIN) ? 0.0f : fResult;
}

// A button until it is clicked, and then a field with what it finds below.
std::string HUD::CONTENT::Search () const
{
   bool        bOpen  = (m_ePopup == kPOPUP_SEARCH);
   float       fField = Search_Room ();
   std::string sField = Field_Tag ("search", Search_Placeholder ());
   std::string sEmpty = Button ("close", "empty:search", "plain");
   std::string sResult;

   if (bOpen  &&  fField > 0.0f)
      sResult = Tag ("chain", Button ("search", "ask", "plain") + Tag ("", sField, Style ("width: " + Dp (fField) + ";")) + sEmpty);
   else
      sResult = Button ("search", "search", bOpen ? "on" : "");

   if (bOpen)
      sResult += Popup ("search", 400.0f, (fField > 0.0f ? std::string () : Tag ("flow", Tag ("grow", sField) + sEmpty) + Tag ("gap", "")) + "<div id=\"found\"></div>") + "<div id=\"aside\"></div>";

   return sResult;
}

// The innermost fabric being asked that says what to type.
std::string HUD::CONTENT::Search_Placeholder () const
{
   std::string sResult = "Search";

   for (const nlohmann::json& jFabric : m_jContent["Fabric"])
   {
      if (Flag (jFabric, "bPick")  &&  !Text (jFabric, "sPlaceholder").empty ())
         sResult = Text (jFabric, "sPlaceholder");
   }

   return sResult;
}

// The fabrics the user is inside that answer, outermost first, for choosing who
// is asked, and then what they have found.
std::string HUD::CONTENT::Search_Found () const
{
   const nlohmann::json& jResult  = m_jContent["Result"];
   const nlohmann::json& jPending = m_jContent["Pending"];
   std::string           sChain;
   std::string           sList;
   std::string           sLast;
   std::string           sNote;
   int                   nPick    = 0;

   // The heading of a group, unless what is above it is the same one's.
   auto Heading = [&] (const nlohmann::json& jOne)
   {
      std::string sGroup = Text (jOne, "sType") + " " + Text (jOne, "sFabric");

      if (sGroup != sLast)
      {
         std::string sFrom;

         for (const nlohmann::json& jFabric : m_jContent["Fabric"])
         {
            if (nPick > 1  &&  jFabric["sFabric"] == jOne["sFabric"])
               sFrom = Tag ("note still", Text (jFabric, "sName"));
         }

         sList += Tag ("flow", Tag ("heading grow", Found_Find (Text (jOne, "sType")).szHeading) + sFrom, Style ("padding: 12dp 10dp 4dp 10dp;"));
      }

      sLast = sGroup;
   };

   for (const nlohmann::json& jFabric : m_jContent["Fabric"])
   {
      bool bPick = Flag (jFabric, "bPick");

      nPick  += bPick;
      sChain += (sChain.empty () ? std::string () : Icon ("next", "small")) + Tag (bPick ? "crumb on" : "crumb", Tag ("", Text (jFabric, "sName")), Flag (jFabric, "bFixed") ? std::string () : Act_Text ("provider:" + Text (jFabric, "sFabric")));
   }

   for (size_t n = 0; n <= jResult.size (); n++)
   {
      for (const nlohmann::json& jOne : jPending)
      {
         if (jOne["nBefore"] == n)
         {
            Heading (jOne);
            sList += Tag ("note", "Asking...", Style ("padding: 4dp 10dp 8dp 10dp;"));
         }
      }

      if (n < jResult.size ())
      {
         Heading (jResult[n]);
         sList += Search_Item (static_cast<int> (n));
      }
   }

   // For a fabric that does not say what it is waiting for.
   if (Flag (m_jContent, "bAsking"))
      sNote = (Flag (m_jContent, "bEnter")  &&  jPending.empty ()) ? "Still asking..." : "";
   else if (sList.empty ()  &&  !Text (m_jContent, "sQuery").empty ())
      sNote = "Nothing found";

   return Tag ("crumbs", sChain) + sList + (sNote.empty () ? sNote : Tag ("note", sNote, Style ("padding: 10dp 10dp 4dp 10dp;")));
}

// One thing found. An answer is read where it is. Anything else is a row, whose
// side menu opens when it is clicked, or when the pointer rests on its dots.
std::string HUD::CONTENT::Search_Item (int nIndex) const
{
   const nlohmann::json& jItem  = m_jContent["Result"][static_cast<size_t> (nIndex)];
   std::string           sIndex = std::to_string (nIndex);
   std::string           sType  = Text (jItem, "sType");
   std::string           sIcon  = Text (jItem, "sIcon");
   std::string           sTitle = Text (jItem, "sTitle");
   std::string           sNote  = Text (jItem, "sNote");
   std::string           sText  = Text (jItem, "sText");
   std::string           sResult;

   if (m_Skin.Icon (sIcon).empty ())
      sIcon = Found_Find (sType).szIcon;

   if (sType == "answer"  ||  sType == "live")
   {
      std::string sAction;

      for (size_t n = 0; n < jItem["Action"].size (); n++)
         sAction += Action (Text (jItem["Action"][n], "sLabel"), Text (jItem["Action"][n], "sIcon"), "choose:" + sIndex + "/" + std::to_string (n));

      sResult = Tag ("card", Tag ("flow", Icon (sIcon) + Tag ("grow", sTitle, Style ("font-weight: 600;"))) + (sText.empty () ? sText : Tag ("gap", "") + Tag ("", sText)) + (sNote.empty () ? sNote : Tag ("gap", "") + Tag ("note", sNote)) + (sAction.empty () ? sAction : Tag ("gap", "") + Tag ("options", sAction)), Style ("margin: 4dp 0 8dp 0;"));
   }
   else
   {
      bool        bMore = (sType != "suggestion");
      std::string sDots = bMore ? Tag ("button plain", Icon ("more"), Act_Text ("more:" + sIndex) + " hover=\"more:" + sIndex + "\"") : std::string ();
      std::string sMark = bMore ? Tag ("chip", Icon (sIcon), Color (jItem)) : Icon (sIcon);

      sResult = Tag (m_nMore == nIndex ? "row on" : "row", sMark + Tag ("grow", Tag ("cut", sTitle) + (sNote.empty () ? sNote : Tag ("note cut", sNote))) + sDots, "id=\"row-" + sIndex + "\" hover=\"more:-1\" " + Act_Text ("result:" + sIndex));
   }

   return sResult;
}

// The side menu of a thing found: what is known of it, and what can be done. The
// HUD puts it beside the row it belongs to.
std::string HUD::CONTENT::Search_More () const
{
   const nlohmann::json* pItem = Item ("Result", m_nMore);
   std::string           sResult;

   if (pItem)
   {
      std::string sIndex = std::to_string (m_nMore);
      std::string sText  = Text (*pItem, "sText");
      std::string sNote  = Text (*pItem, "sNote");
      std::string sAction;

      for (size_t n = 0; n < (*pItem)["Action"].size (); n++)
      {
         const nlohmann::json& jAction = (*pItem)["Action"][n];
         std::string           sIcon   = Text (jAction, "sIcon");

         sAction += Tag ("row", (m_Skin.Icon (sIcon).empty () ? std::string () : Icon (sIcon)) + Tag ("grow", Text (jAction, "sLabel")), Act_Text ("choose:" + sIndex + "/" + std::to_string (n)));
      }

      std::string sAbout = Tag ("flow", Tag ("grow", Text (*pItem, "sTitle"), Style ("font-weight: 600;")) + (IsNarrow () ? Button ("close", "more:-1", "plain") : std::string ())) +
         (sNote.empty () ? sNote : Tag ("note", sNote)) + (sText.empty () ? sText : Tag ("gap", "") + Tag ("", sText));

      sResult = Tag ("pop panel", Tag ("", sAbout, Style ("padding: 4dp 10dp 6dp 10dp;")) + (sAction.empty () ? sAction : Tag ("line", "") + sAction), "beside=\"row-" + sIndex + "\" " + Style ("width: " + Dp (std::min (MORE_WIDTH, m_fRoomX - 2.0f * m_Skin.Margin ())) + "; max-height: " + Dp (std::max (m_fRoomY - 2.0f * m_Skin.Margin (), 80.0f)) + ";"));
   }

   return sResult;
}

// Where the user has been.
std::string HUD::CONTENT::History (const std::string& sQuery) const
{
   const nlohmann::json& jHistory = m_jContent["History"];
   std::string           sResult;
   int                   nShown   = 0;

   for (size_t n = 0; n < jHistory.size ()  &&  nShown < HISTORY_MAX; n++)
   {
      std::string sName = Text (jHistory[n], "sName");
      std::string sUrl  = Text (jHistory[n], "sUrl");

      if (Match (sQuery, sName + " " + sUrl))
      {
         nShown++;
         sResult += Tag ("row", Who (jHistory[n], "sUrl", true) + Button ("close", "forget:" + std::to_string (n), "plain"), Act_Text ("go:" + std::to_string (n)));
      }
   }

   return sResult.empty () ? sResult : Tag ("heading", "History", Style ("padding: 12dp 10dp 4dp 10dp;")) + sResult;
}

// ---------------------------------------------------------------------------
// Quick menu
// ---------------------------------------------------------------------------

// The mute button and the arrow, in one outline. All of it but the mute button
// opens it, so that one is over the outline and not in it, where the pointer on
// it would light both. Open, the outline grows from where it is, away from the
// edges, and those two stay under the pointer. The sound buttons are there when
// the host has said whether it is muted, which one with no sound never does. While
// no fabric here brings people together the microphone is off, and its button
// does nothing.
std::string HUD::CONTENT::Quick () const
{
   auto Toggle = [this] (const char* szIcon, const char* szId, bool bOn) { return Button (szIcon, std::string ("toggle:") + szId, bOn ? "plain live" : "plain alert"); };

   bool        bSound  = m_jValue.contains ("sound.mute");
   bool        bMuted  = IsOn ("sound.mute");
   bool        bDeaf   = IsOn ("sound.deaf");
   float       fHeight = m_Skin.Button ();
   std::string sArrow  = Style ("width: " + Dp (QUICK_ARROW) + ";");
   std::string sMute   = !bSound ? std::string () : m_bCopresence ? Toggle (bMuted ? "mic-off" : "mic", "sound.mute", !bMuted) : Tag ("button plain idle", Icon ("mic-off"));
   std::string sResult;

   if (m_ePopup != kPOPUP_QUICK)
   {
      auto Part = [] (const std::string& sIcon, float fWidth) { return Tag ("still", sIcon, Style ("display: flex; justify-content: center; width: " + Dp (fWidth) + ";")); };

      sResult = Tag ("pill", Part (bSound ? std::string () : Icon ("clock"), 32.0f) + Part (Icon ("down"), QUICK_ARROW), Act_Text ("quick") + " " + Style ("width: " + Dp (QUICK_WIDTH) + "; height: " + Dp (fHeight) + "; padding: 0 6dp;")) +
         Tag ("over", sMute, Style ("left: 7dp; top: " + Dp (0.5f * fHeight - 16.0f) + ";"));
   }
   else
   {
      SKIN::PLACE Place   = m_Skin.Place ("quick", IsNarrow ());
      bool        bAcross = (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM);
      bool        bRight  = bAcross ? (Place.fAlong > 66.0f) : (Place.eEdge == SKIN::kEDGE_RIGHT);
      bool        bBottom = bAcross ? (Place.eEdge == SKIN::kEDGE_BOTTOM) : (Place.fAlong > 66.0f);
      std::string sFirst  = (bSound ? sMute : Button ("clock", "quick", "plain")) + Tag ("button plain", Icon ("up"), Act_Text ("quick") + " " + sArrow);
      std::string sRest   = Tag ("flow", (bSound ? Toggle (bDeaf ? "speaker-off" : "speaker", "sound.deaf", !bDeaf) : std::string ()) + Toggle ("compass", "compass", IsOn ("compass")), Style ("column-gap: 4dp;"));
      std::string sSpace  = Tag ("grow", "");
      std::string sRow    = Tag ("flow", bRight ? sRest + sSpace + sFirst : sFirst + sSpace + sRest, Style ("column-gap: 0; height: " + Dp (fHeight - 2.0f) + ";"));
      std::string sBody;

      size_t nTime = (m_nTime < static_cast<int> (m_jContent["Time"].size ())) ? m_jContent["Time"][m_nTime]["Item"].size () : 0;

      // What the fabric put here scrolls, so that the buttons and the times stay.
      if (m_bCopresence)
      {
         float fRest = fHeight + 40.0f + 24.0f * static_cast<float> (nTime) + (m_jContent["Time"].size () > 1 ? 36.0f : 0.0f);

         sBody += Tag ("line", "", Style ("margin: 0 0 6dp 0;")) +
            "<div id=\"copresence\" class=\"scroll\" style=\"margin-bottom: 6dp; max-height: " + Dp (std::max (m_fRoomY - 2.0f * m_Skin.Margin () - fRest, 80.0f)) + ";\"></div>";
      }

      std::string sClock;

      for (size_t n = 0; n < m_jContent["Time"].size (); n++)
         sClock += Tag (static_cast<int> (n) == m_nTime ? "option on grow" : "option grow", Tag ("", Text (m_jContent["Time"][n], "sLabel")), Act_Text ("time:" + std::to_string (n)) + " " + Style ("justify-content: center;"));

      if (!sClock.empty ())
         sBody += Tag ("line", "", Style ("margin: 0 0 6dp 0;"));

      if (m_jContent["Time"].size () > 1)
         sBody += Tag ("flow", sClock, Style ("column-gap: 6dp; padding: 0 6dp 4dp 6dp;"));

      sBody += "<div id=\"times\"></div>";

      sResult = Tag ("", "", Style ("width: " + Dp (QUICK_WIDTH) + "; height: " + Dp (fHeight) + ";")) +
         Tag ("pop panel", bBottom ? sBody + sRow : sRow + sBody, Style (std::string (bRight ? "right: 0; " : "left: 0; ") + (bBottom ? "bottom: 0; " : "top: 0; ") + "padding: 0 6dp; width: " + Dp (std::min (m_bCopresence ? QUICK_WIDE : QUICK_OPEN, m_fRoomX - 2.0f * m_Skin.Margin ())) + "; max-height: " + Dp (std::max (m_fRoomY - 2.0f * m_Skin.Margin (), 80.0f)) + ";"));
   }

   return sResult;
}

// The times are apart from the buttons, which would otherwise be replaced under
// the pointer each time a digit changes, and lose the click.
std::string HUD::CONTENT::Times () const
{
   const nlohmann::json& jClock = m_jContent["Time"];
   std::string           sResult;

   if (m_nTime >= 0  &&  m_nTime < static_cast<int> (jClock.size ()))
   {
      for (const nlohmann::json& jTime : jClock[m_nTime]["Item"])
         sResult += Tag ("flow", Tag ("grow", Digits (jTime.value ("sText", std::string ()))) + Tag ("still", Text (jTime, "sZone"), Style ("width: 40dp;")), Style ("column-gap: 12dp; padding: 3dp 6dp;"));
   }

   return sResult.empty () ? sResult : sResult + Tag ("gap", "");
}

// Each digit in a space of the same width, so that nothing moves as they change.
// RmlUi cannot ask a font for digits like that.
std::string HUD::CONTENT::Digits (const std::string& sText)
{
   std::string sResult;

   for (char c : sText)
   {
      if (c >= '0'  &&  c <= '9')
         sResult += Tag ("digit", std::string (1, c));
      else if (c == ' ')
         sResult += Tag ("digit", "");
      else
         sResult += Tag ("", Escape (std::string (1, c)));
   }

   return Tag ("digits", sResult);
}

// ---------------------------------------------------------------------------
// Drawer
// ---------------------------------------------------------------------------

// The knob is on the very edge of the HUD. Open, the drawer comes from that edge
// the way a window shade does, with the knob, only an arrow now, at the end of it.
// The one it was is still there, unseen, so that nothing beside it moves.
std::string HUD::CONTENT::Knob () const
{
   const nlohmann::json& jPrimary = m_jContent["Primary"];
   SKIN::PLACE           Place    = m_Skin.Place ("knob", IsNarrow ());
   bool                  bOpen    = (m_ePopup == kPOPUP_DRAWER);
   bool                  bAcross  = (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM);
   bool                  bFar     = (Place.eEdge == SKIN::kEDGE_BOTTOM  ||  Place.eEdge == SKIN::kEDGE_RIGHT);
   float                 fMargin  = m_Skin.Margin ();
   std::string           sEdge    = s_aszEdge[Place.eEdge];
   std::string           sShift   = (bAcross ? "top: " : "left: ") + Dp (bFar ? fMargin : -fMargin) + "; ";
   std::string           sWho     = Logo (jPrimary);
   std::string           sResult;

   if (sWho.empty ()  &&  (IsNarrow ()  ||  !Text (jPrimary, "sImage").empty ()))
      sWho = Mark (jPrimary);

   if (Logo (jPrimary).empty ()  &&  !IsNarrow ())
      sWho += Tag ("cut", Text (jPrimary, "sName"), Style ("max-width: 140dp;"));

   sResult = Tag ("knob " + sEdge, sWho + Icon (s_aszOpen[Place.eEdge], "small"), bOpen ? Style (sShift + "visibility: hidden;") : Act_Text ("drawer") + " " + Style (sShift));

   if (bOpen)
   {
      float       fWidth  = std::min (DRAWER_WIDTH, m_fRoomX - 2.0f * fMargin - (bAcross ? 0.0f : KNOB_ROOM));
      float       fHeight = m_fRoomY - fMargin - (bAcross ? KNOB_ROOM : fMargin);
      std::string sStyle  = sEdge + ": " + Dp (-fMargin) + "; ";

      if (!bAcross)
         sStyle += (Place.fAlong > 66.0f) ? "bottom: 0; " : "top: 0; ";
      else if (Place.fAlong < 34.0f)
         sStyle += "left: 0; width: " + Dp (fWidth) + "; ";
      else if (Place.fAlong > 66.0f)
         sStyle += "right: 0; width: " + Dp (fWidth) + "; ";
      else
         sStyle += "left: 50%; margin-left: " + Dp (-0.5f * fWidth) + "; width: " + Dp (fWidth) + "; ";

      sResult += Tag ("pull " + sEdge,
         Tag ("panel drawer scroll " + sEdge, Drawer (), Style ("width: " + Dp (fWidth) + "; max-height: " + Dp (std::max (fHeight, 80.0f)) + ";")) +
         Tag ("knob " + sEdge, Icon (s_aszClose[Place.eEdge], "small"), Act_Text ("drawer")), Style (sStyle));
   }

   return sResult;
}

// Where the user is. Under it are its details, or the URL and either where else
// the user has been or what else can be loaded here.
std::string HUD::CONTENT::Drawer () const
{
   const nlohmann::json& jPrimary = m_jContent["Primary"];
   std::string           sDetails = (m_bDetails  &&  m_sDetails.empty ()) ? "plain on" : "plain";
   std::string           sResult  = Tag ("card", Tag ("flow", Who (jPrimary, "sCompany", false) + Button (Flag (jPrimary, "bVerified") ? "verified" : "info", "details", sDetails) + Button ("reload", "host:reload", "plain")));

   if (m_bDetails)
      sResult += "<div id=\"details\"></div>";
   else
   {
      sResult += Tag ("within", Field_Tag ("address", "Paste or type a URL") + "<div id=\"erase\" class=\"erase\"></div>", Style ("margin-top: 10dp;")) +
         "<div id=\"history\"></div><div id=\"overlays\"></div>";
   }

   return sResult;
}

// An overlay's say whose they are, since the card above is the primary's.
std::string HUD::CONTENT::Details () const
{
   std::string sResult;

   if (m_jWindow.contains ("details"))
   {
      const nlohmann::json& jWindow = m_jWindow["details"];

      if (!m_sDetails.empty ())
         sResult = Tag ("flow", Button ("back", "details-close", "plain") + Tag ("title grow cut", Text (jWindow, "sTitle")), Style ("padding-top: 8dp;"));

      for (const nlohmann::json& jPage : jWindow["Page"])
         sResult += Tag ("gap", "") + Control_List (jPage["Control"]);
   }

   return sResult;
}

std::string HUD::CONTENT::Overlays () const
{
   const nlohmann::json& jPrimary = m_jContent["Primary"];
   const nlohmann::json& jOverlay = m_jContent["Overlay"];
   const nlohmann::json* pPick    = Item ("Overlay", m_nPick);
   std::string           sName    = Text (jPrimary, "sName");
   std::string           sHeading = m_bAdd ? std::string ("Add an overlay") : Flag (jPrimary, "bSet") ? "Overlays in " + sName : std::string ("Overlays everywhere");
   std::string           sResult;

   sResult += Tag ("flow", Tag ("heading grow", sHeading) + (m_bEdit ? Action ("Done", "", "edit", "on") : std::string ()), Style ("padding: 12dp 4dp 10dp 4dp;"));

   if (m_bAdd)
      sResult += Field_Tag ("add", "Search, or paste a URL") + Tag ("gap", "") + "<div id=\"directory\"></div>" + Tag ("flow", Action ("Cancel", "", "add"), Style ("padding-top: 8dp;"));
   else
   {
      std::string sSpot;
      std::string sNote;

      for (size_t n = 0; n < jOverlay.size (); n++)
      {
         std::string sIndex  = std::to_string (n);
         bool        bOn     = Flag (jOverlay[n], "bOn");
         bool        bGlobal = Flag (jOverlay[n], "bGlobal");
         std::string sMark   = Mark (jOverlay[n]);
         std::string sBelow  = Tag ("note cut", Text (jOverlay[n], "sName"), Style ("max-width: 84dp;"));

         if (Flag (jOverlay[n], "bChanged"))
            sMark += Tag ("shield", Icon ("warning", "small"));

         if (m_bEdit)
         {
            sMark  += Tag ("badge cross", Icon ("close", "small"), Act_Text ("remove:" + sIndex));
            sBelow += (bGlobal  &&  !Flag (jPrimary, "bSet")) ? Tag ("note", "Everywhere") : Tag ("option", Tag ("cut", bGlobal ? std::string ("Everywhere") : "Only here"), Act_Text ("scope:" + sIndex) + " " + Style ("padding: 5dp 7dp; font-size: 11dp;"));
         }

         sSpot += Tag ("spot", Tag (bOn ? "overlay on" : "overlay", sMark, Act_Text ("overlay:" + sIndex) + (m_bEdit ? " spot=\"" + sIndex + "\"" : std::string (" hold=\"edit\"")) + (bOn  &&  Text (jOverlay[n], "sImage").empty () ? " " + Color (jOverlay[n]) : std::string ())) + sBelow);

         if (!Text (jOverlay[n], "sNote").empty ())
            sNote += Tag ("note", Text (jOverlay[n], "sNote"), Style ("padding: 8dp 4dp 0 4dp;"));
      }

      sResult += Tag ("tiles", sSpot + Tag ("spot", Tag ("overlay", Icon ("add"), Act_Text ("add")))) + sNote;

      if (pPick)
      {
         std::string sIndex = std::to_string (m_nPick);
         std::string sOwner = Text (*pPick, "sCompany_New");
         std::string sWas   = Text (*pPick, "sCompany");
         std::string sWhat  = (sWas == sOwner) ? " is not the one you approved. It gives the same company, " + sWas + ", but it is signed or identified differently." : " has changed hands. You approved " + sWas + ", and it is now from " + sOwner + ".";

         sResult += Tag ("card", Tag ("flow", Icon ("warning") + Tag ("grow", Text (*pPick, "sName") + sWhat)) + Tag ("gap", "") +
            Tag ("flow", Action ("Leave it off", "", "pick:" + sIndex, "on") + Action (sWas == sOwner ? std::string ("Trust it") : "Trust " + sOwner, "", "trust:" + sIndex)), Style ("margin-top: 12dp;"));
      }
      else if (!jOverlay.empty ()  &&  !m_bEdit)
         sResult += Tag ("note", "Hold one down to change, move, or remove them.", Style ("padding: 10dp 4dp 0 4dp;"));
   }

   return sResult;
}

// What can be added, and what is known of the one that might be.
std::string HUD::CONTENT::Directory () const
{
   const nlohmann::json& jDirectory = m_jContent["Directory"];
   std::string           sQuery     = Field_Text ("add");
   std::string           sList;
   bool                  bListed    = false;

   for (size_t n = 0; n < jDirectory.size (); n++)
   {
      bool bFind = !m_sFind.empty ()  &&  jDirectory[n].value ("sUrl", std::string ()) == m_sFind;

      if (bFind  ||  Match (sQuery, Text (jDirectory[n], "sName") + " " + Text (jDirectory[n], "sCompany")))
      {
         sList += Tag (bFind ? "row on" : "row", Chip (jDirectory[n]) + Tag ("grow", Tag ("cut", Text (jDirectory[n], "sName")) + Tag ("note cut", Text (jDirectory[n], "sCompany"))), Act_Text ("find:" + std::to_string (n)));

         if (bFind)
         {
            bListed = true;
            sList  += Found ();
         }
      }
   }

   if (sList.empty ()  &&  m_sFind.empty ())
   {
      std::string sNote = Text (m_jContent, "sDirectory");

      if (sQuery.find ("://") != std::string::npos)
         sNote = "Enter looks it up.";
      else if (sNote.empty ())
         sNote = "Nothing found";

      sList = Tag ("note", sNote, Style ("padding: 2dp 10dp 6dp 10dp;"));
   }

   return ((m_sFind.empty ()  ||  bListed) ? std::string () : Found ()) + sList;
}

// The one that might be added, once the host has looked at it. Where it goes is
// preset to what it suggests, and is the user's to say.
std::string HUD::CONTENT::Found () const
{
   const nlohmann::json jFound = m_jContent.value ("Found", nlohmann::json::object ());
   std::string          sResult;

   if (jFound.value ("sUrl", std::string ()) != m_sFind)
      sResult = Tag ("note", "Looking...");
   else if (!Text (jFound, "sError").empty ())
      sResult = Tag ("", Text (jFound, "sError"));
   else
   {
      const nlohmann::json& jPrimary = m_jContent["Primary"];
      bool                  bSet     = Flag (jPrimary, "bSet");
      bool                  bGlobal  = Flag (jFound, "bGlobal")  ||  !bSet;

      sResult = Tag ("flow", Chip (jFound) + Tag ("grow", Tag ("cut", Text (jFound, "sName")) + Tag ("note cut", Text (jFound, "sCompany")))) + Tag ("gap", "") +
         Tag ("", Text (jFound, "sNote")) + Tag ("gap", "") +
         Tag ("options", (bSet ? Action ("Only in " + Text (jPrimary, "sName"), "", "adopt:here", bGlobal ? "" : "on") : std::string ()) + Action ("Everywhere", "", "adopt:everywhere", bGlobal ? "on" : ""));
   }

   return Tag ("card", sResult, Style ("margin: 4dp 0 8dp 0;"));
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
   const nlohmann::json& jNotice = m_jContent["Notice"];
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
      sResult += Popup ("notices", 380.0f, Notice (m_jContent["Banner"], "banner-close"), "banner");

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

   for (const nlohmann::json& jButton : m_jContent["Main"])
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
   const nlohmann::json& jTask   = m_jContent["Taskbar"];
   SKIN::PLACE           Place   = m_Skin.Place ("taskbar", IsNarrow ());
   SKIN::PLACE           Main    = m_Skin.Place ("main",    IsNarrow ());
   bool                  bAcross = (Place.eEdge == SKIN::kEDGE_TOP  ||  Place.eEdge == SKIN::kEDGE_BOTTOM);
   int                   nCount  = static_cast<int> (jTask.size ());
   float                 fLength = (bAcross ? m_fRoomX : m_fRoomY) - 2.0f * (m_Skin.Margin () + m_Skin.Button () + m_Skin.Gap ());

   // The main menu's buttons, when they are out on the same edge, take room from
   // it: from both ends of a taskbar that is centered.
   if (m_bMenu  &&  Main.eEdge == Place.eEdge)
      fLength -= (Place.fAlong > 34.0f  &&  Place.fAlong < 66.0f ? 2.0f : 1.0f) * static_cast<float> (m_jContent["Main"].size ()) * (m_Skin.Button () + m_Skin.Gap ());

   bool        bNub    = (Choice ("hud.taskbar") == "nub");
   int         nFit    = static_cast<int> (std::max (fLength - TASK_EDGE, 0.0f) / TASK_SIZE) - (bNub ? 1 : 0);
   std::string sResult;

   if (nCount == 0  ||  fLength < NUB_LENGTH)
   {
      // Nothing is in it, or not even the nub fits beside the main menu and it
      // waits until that closes.
   }
   else if ((bNub  &&  !m_bNub)  ||  (nFit < TASK_MIN  &&  nFit < nCount  &&  !m_bNub))
   {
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
            (bOpen ? Popup ("taskbar", 260.0f, Tag ("title", Text (jOne, "sName"), Style ("padding: 2dp 10dp 8dp 10dp;")) + Row_List (jOne["Control"])) : std::string ()));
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

            sPopup = Popup ("taskbar", 260.0f, Tag ("title", Text (jOne, "sName"), Style ("padding: 2dp 10dp 8dp 10dp;")) + Row_List (jOne["Control"]));
         }

         sSlot += Tag ("slot", Button ("more", "task:" + std::to_string (TASK_MORE), "plain") + sPopup);
      }

      if (m_bNub)
         sSlot += Button (s_aszClose[Place.eEdge], "nub", "plain");

      sResult = Tag (bAcross ? "taskbar across" : "taskbar", sSlot);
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
         sFoot = Tag ("tab", Icon (Text (jWindow["Foot"], "sIcon")) + Tag ("", Text (jWindow["Foot"], "sLabel")), Act_Text (Act_Of (jWindow["Foot"])));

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

         sResult = Control_List (jPage[nPage]["Control"]);
      }
      else
         sResult = Page_Index ();
   }

   return sResult;
}

std::string HUD::CONTENT::Control_List (const nlohmann::json& jList) const
{
   std::string sResult;

   for (const nlohmann::json& jControl : jList)
   {
      if (m_bSample  ||  !Flag (jControl, "bSample"))
         sResult += Control (jControl);
   }

   return Tag ("stack", sResult);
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
      sResult += Tag ("gap", "") + Tag ("flow", Action (Text (jWindow["Foot"], "sLabel"), Text (jWindow["Foot"], "sIcon"), Act_Of (jWindow["Foot"])));

   return sResult;
}

// A slider with its label and its readout.
std::string HUD::CONTENT::Slider (const nlohmann::json& jControl) const
{
   auto Number_Text = [&] (const char* szKey) { return jControl.contains (szKey) ? jControl[szKey].dump () : std::string ("0"); };

   std::string sId    = Text (jControl, "sId");
   double      dValue = Slider_Place (jControl, (m_jValue.contains (sId)  &&  m_jValue[sId].is_number ()) ? m_jValue[sId].get<double> () : 0.0);
   bool        bStop  = jControl.contains ("Stop");
   std::string sMin   = bStop ? "0" : Number_Text ("fMin");
   std::string sMax   = bStop ? std::to_string (jControl["Stop"].size () - 1) : Number_Text ("fMax");
   std::string sStep  = bStop ? "1" : Number_Text ("fStep");
   std::string sEnds;

   if (jControl.contains ("sLess"))
      sEnds = Tag ("flow", Tag ("note grow", Text (jControl, "sLess")) + Tag ("note still", Text (jControl, "sMore")));

   return Tag ("flow", Tag ("grow", Text (jControl, "sLabel")) + "<div class=\"still\" id=\"value-" + sId + "\">" + Value_Text (sId) + "</div>") +
      "<input type=\"range\" class=\"range\" slide=\"" + sId + "\" min=\"" + sMin + "\" max=\"" + sMax + "\" step=\"" + sStep + "\" value=\"" + std::to_string (dValue) + "\"/>" + sEnds;
}

std::string HUD::CONTENT::Option_List (const nlohmann::json& jControl) const
{
   std::string sId = Text (jControl, "sId");
   std::string sResult;

   for (const nlohmann::json& jOption : jControl["Option"])
      sResult += Tag (Choice (sId) == Text (jOption, "sId") ? "option on" : Text (jControl, "sPending") == Text (jOption, "sId") ? "option pending" : "option", Tag ("", Text (jOption, "sLabel")), Act_Text ("set:" + sId + "=" + Text (jOption, "sId")));

   return sResult;
}

std::string HUD::CONTENT::Row_List (const nlohmann::json& jList) const
{
   std::string sResult;

   for (const nlohmann::json& jControl : jList)
   {
      if (m_bSample  ||  !Flag (jControl, "bSample"))
         sResult += Row (jControl);
   }

   return sResult;
}

// A control as a menu has it, a row with no card around it. One that has no such
// form is as it is in a window.
std::string HUD::CONTENT::Row (const nlohmann::json& jControl) const
{
   std::string sKind  = Text (jControl, "sKind");
   std::string sId    = Text (jControl, "sId");
   std::string sIcon  = Text (jControl, "sIcon");
   std::string sLabel = Text (jControl, "sLabel");
   bool        bOff   = Flag (jControl, "bDisabled");
   std::string sClass = bOff ? "row disabled" : "row";
   std::string sLine  = (sIcon.empty () ? std::string () : Icon (sIcon)) + Tag ("grow", sLabel);
   std::string sResult;

   if (sKind == "button")
      sResult = Tag (sClass, sLine, Act_Text (Escape (Act_Of (jControl))));
   else if (sKind == "switch")
      sResult = Tag (sClass, sLine + Tag (IsOn (sId) ? "switch on" : "switch", Tag ("pip", "")), Act_Text (bOff ? "none" : "toggle:" + sId));
   else if (sKind == "slider")
      sResult = Tag ("", Slider (jControl), Style ("padding: 6dp 10dp;"));
   else if (sKind == "choice")
      sResult = Tag ("", (sLabel.empty () ? std::string () : Tag ("heading", sLabel, Style ("padding-bottom: 6dp;"))) + Tag ("options", Option_List (jControl)), Style ("padding: 4dp 10dp 8dp 10dp;"));
   else if (sKind == "note")
      sResult = Tag ("note", sLabel, Style ("padding: 4dp 10dp;"));
   else if (sKind == "menu")
   {
      bool bOpen = (m_setMenu.count (sId) > 0);

      sResult = Tag (sClass, sLine + Icon (bOpen ? "up" : "down"), Act_Text (bOff ? "none" : "submenu:" + sId));

      if (bOpen)
         sResult += Tag ("", Row_List (jControl["Control"]), Style ("padding-left: " + Dp (sIcon.empty () ? 12.0f : 32.0f) + ";"));
   }
   else
      sResult = Control (jControl);

   return sResult;
}

std::string HUD::CONTENT::Control (const nlohmann::json& jControl) const
{
   std::string sKind  = Text (jControl, "sKind");
   std::string sId    = Text (jControl, "sId");
   std::string sLabel = Text (jControl, "sLabel");
   std::string sNote  = Text (jControl, "sNote");
   std::string sIcon  = Text (jControl, "sIcon");
   std::string sUnit  = Text (jControl, "sUnit");
   bool        bOff   = Flag (jControl, "bDisabled");
   std::string sResult;

   // A readout has a space before its unit.
   sUnit.erase (0, sUnit.find_first_not_of (' '));

   if (sKind == "slider")
      sResult = Tag ("card", Slider (jControl));
   else if (sKind == "switch")
      sResult = Tag (bOff ? "card disabled" : "card", Tag ("flow", Tag ("grow", sLabel) + Tag (IsOn (sId) ? "switch on" : "switch", Tag ("pip", ""))), Act_Text (bOff ? "none" : "toggle:" + sId));
   else if (sKind == "choice")
   {
      // Beside its label while there is room, and under it when there is not.
      if (sLabel.empty ())
         sResult = Tag ("card", Tag ("options", Option_List (jControl)));
      else if (IsNarrow ()  ||  jControl["Option"].size () > OPTION_BESIDE)
         sResult = Tag ("card", Tag ("", sLabel) + Tag ("gap", "") + Tag ("options", Option_List (jControl)));
      else
         sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel) + Tag ("options still", Option_List (jControl))));
   }
   else if (sKind == "line")
      sResult = Tag ("line", "");
   else if (sKind == "menu")
   {
      for (const nlohmann::json& jOne : jControl["Control"])
         sResult += Control (jOne);

      sResult = Tag ("heading", sLabel, Style ("padding: 6dp 4dp 0 4dp;")) + Tag ("stack", sResult);
   }
   else if (sKind == "text")
      sResult = Tag ("card", Tag ("", sLabel) + Tag ("gap", "") + Field_Tag (sId, Text (jControl, "sPlaceholder")));
   else if (sKind == "number")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", sLabel + (sUnit.empty () ? sUnit : " (" + sUnit + ")")) + Tag ("still", Field_Tag (sId, Text (jControl, "sPlaceholder")), Style ("width: " + Dp (NUMBER_WIDTH) + ";"))), Style ("padding-top: 4dp; padding-bottom: 4dp;"));
   else if (sKind == "buttons")
   {
      std::string sButton;

      for (const nlohmann::json& jButton : jControl["Button"])
         sButton += Action (Text (jButton, "sLabel"), Text (jButton, "sIcon"), Escape (Act_Of (jButton)), Flag (jButton, "bDisabled") ? "disabled" : "");

      sResult = Tag ("options", sButton);
   }
   else if (sKind == "field")
      sResult = Tag ("card", Tag ("flow", Tag ("grow", Tag ("note", sLabel) + Tag ("", Text (jControl, "sText").empty () ? std::string ("Not set") : Text (jControl, "sText"))) + (Flag (jControl, "bEdit") ? Button ("edit", "none", "plain") : std::string ())));
   else if (sKind == "button")
      sResult = Tag ("flow", Action (sLabel, sIcon, Escape (Act_Of (jControl)), bOff ? "disabled" : ""));
   else if (sKind == "note")
      sResult = Tag ("note", sLabel, Style ("padding: 2dp 4dp;"));
   else if (sKind == "person")
   {
      std::string sButton;

      for (const nlohmann::json& jButton : jControl["Button"])
         sButton += Button (Text (jButton, "sIcon"), Escape (Act_Of (jButton)), "plain");

      sResult = Tag ("card", Tag ("flow", Tag ("disc", Mark (jControl, "sLabel"), Text (jControl, "sImage").empty () ? Color (jControl) : std::string ()) + Tag ("grow", Tag ("cut", sLabel) + Tag ("note cut", sNote)) + sButton));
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
