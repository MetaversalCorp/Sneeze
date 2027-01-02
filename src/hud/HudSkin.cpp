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
#include "HudSkin.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace SNEEZE;

static constexpr int   VERSION       = 1;
static constexpr int   RESOLVE_DEPTH = 4;         // a named value may name another
static constexpr float LENGTH_MAX    = 4096.0f;

namespace
{
   enum eKIND
   {
      kKIND_COLOR = 0,
      kKIND_LENGTH,     // dp: one number, or up to four as in top, right, bottom, left
      kKIND_NUMBER,
      kKIND_FONT,
   };

   struct PROPERTY
   {
      const char* szKey;
      const char* szStyle;
      eKIND       eKind;
   };

   const PROPERTY s_aProperty[] =
   {
      { "rgbBack",   "background-color", kKIND_COLOR,  },
      { "rgbText",   "color",            kKIND_COLOR,  },
      { "rgbBorder", "border-color",     kKIND_COLOR,  },
      { "nBorder",   "border-width",     kKIND_LENGTH, },
      { "nRadius",   "border-radius",    kKIND_LENGTH, },
      { "nPadding",  "padding",          kKIND_LENGTH, },
      { "nWidth",    "width",            kKIND_LENGTH, },
      { "nHeight",   "height",           kKIND_LENGTH, },
      { "nText",     "font-size",        kKIND_LENGTH, },
      { "nSpacing",  "letter-spacing",   kKIND_LENGTH, },
      { "nWeight",   "font-weight",      kKIND_NUMBER, },
      { "fOpacity",  "opacity",          kKIND_NUMBER, },
      { "sFont",     "font-family",      kKIND_FONT,   },
   };

   struct ELEMENT
   {
      const char* szName;
      const char* szSelector;
      const char* szSelector_On;   // null: the selector with .on
   };

   // Every kind of element there is. A later one wins over an earlier one.
   const ELEMENT s_aElement[] =
   {
      { "Hud",         "body",                        nullptr,             },
      { "Glyph",       ".icon",                       nullptr,             },
      { "Panel",       ".panel",                      nullptr,             },
      { "Window",      ".window",                     nullptr,             },
      { "Banner",      ".banner",                     nullptr,             },
      { "Taskbar",     ".taskbar",                    nullptr,             },
      { "Nub",         ".nub",                        nullptr,             },
      { "Knob",        ".knob",                       nullptr,             },
      { "Chain",       ".chain",                      nullptr,             },
      { "Crumb",       ".crumb",                      nullptr,             },
      { "Button",      ".button",                     nullptr,             },
      { "Pill",        ".pill",                       nullptr,             },
      { "Live",        ".button.live",                nullptr,             },
      { "Alert",       ".button.alert",               nullptr,             },
      { "Idle",        ".button.idle",                nullptr,             },
      { "Help",        ".button.help",                nullptr,             },
      { "Title",       ".title",                      nullptr,             },
      { "Owner",       ".owner",                      nullptr,             },
      { "Heading",     ".heading",                    nullptr,             },
      { "Note",        ".note",                       nullptr,             },
      { "Tab",         ".tab",                        nullptr,             },
      { "Tile",        ".tile",                       nullptr,             },
      { "Entry",       ".entry",                      nullptr,             },
      { "Card",        ".card",                       nullptr,             },
      { "Row",         ".row",                        nullptr,             },
      { "Action",      ".action",                     nullptr,             },
      { "Option",      ".option",                     nullptr,             },
      { "Switch",      ".switch",                     nullptr,             },
      { "SwitchPip",   ".pip",                        ".switch.on .pip",   },
      { "SliderTrack", "input slidertrack",           nullptr,             },
      { "SliderFill",  "input sliderprogress",        nullptr,             },
      { "SliderThumb", "input sliderbar",             nullptr,             },
      { "Field",       "input.text",                  nullptr,             },
      { "Selection",   "input.text selection",        nullptr,             },
      { "App",         ".app",                        nullptr,             },
      { "Overlay",     ".overlay",                    nullptr,             },
      { "Swatch",      ".swatch",                     nullptr,             },
      { "Key",         ".key",                        nullptr,             },
      { "Badge",       ".badge",                      nullptr,             },
      { "Dot",         ".dot",                        nullptr,             },
      { "Line",        ".line",                       nullptr,             },
      { "Scroll",      "scrollbarvertical sliderbar", nullptr,             },
      { "Outline",     ".corner",                     nullptr,             },
   };

   struct STATE
   {
      const char* szName;
      const char* szSuffix;
   };

   const STATE s_aState[] =
   {
      { "Hover",    ":hover",    },
      { "Press",    ":active",   },
      { "Focus",    ":focus",    },
      { "On",       ".on",       },
      { "Disabled", ".disabled", },
      { "Pending",  ".pending",  },
   };

   const char* const s_aszEdge[] = { "top", "bottom", "left", "right", };

   bool IsComment (const std::string& sKey)
   {
      return sKey.compare (0, 2, "//") == 0;
   }

   bool IsHex (const std::string& sText)
   {
      return !sText.empty ()  &&  sText.find_first_not_of ("0123456789abcdefABCDEF") == std::string::npos;
   }

   std::string Number_Text (float fValue)
   {
      char szText[32];
      std::snprintf (szText, sizeof (szText), "%.4g", fValue);

      return szText;
   }

   bool Color_Text (const nlohmann::json& jValue, std::string& sText)
   {
      bool bResult = false;

      if (jValue.is_string ())
      {
         std::string sHex = jValue.get<std::string> ();

         if (!sHex.empty ()  &&  sHex[0] == '#')
            sHex.erase (0, 1);

         bResult = IsHex (sHex)  &&  (sHex.size () == 6  ||  sHex.size () == 8);
         sText   = "#" + sHex;
      }

      return bResult;
   }

   bool Font_Text (const nlohmann::json& jValue, std::string& sText)
   {
      bool bResult = false;

      if (jValue.is_string ())
      {
         std::string sFont = jValue.get<std::string> ();

         bResult = !sFont.empty ()  &&  sFont.find_first_not_of ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_") == std::string::npos;
         sText   = "\"" + sFont + "\"";
      }

      return bResult;
   }
}

HUD::SKIN::SKIN () :
   m_jSkin (nlohmann::json::object ())
{
   Load (HUD_SKIN_DEFAULT);
}

bool HUD::SKIN::Load (const std::string& sJson)
{
   nlohmann::json jSkin   = nlohmann::json::parse (sJson, nullptr, false);
   bool           bResult = false;

   if (jSkin.is_object ()  &&  jSkin.contains ("sKind")  &&  jSkin["sKind"] == "hud-skin"  &&  jSkin.contains ("nVersion")  &&  jSkin["nVersion"] == VERSION)
   {
      m_jSkin = nlohmann::json::parse (HUD_SKIN_DEFAULT);
      m_jSkin.merge_patch (jSkin);

      m_sName = (jSkin.contains ("sName")  &&  jSkin["sName"].is_string ()) ? jSkin["sName"].get<std::string> () : "Unnamed";

      Style_Build ();

      bResult = true;
   }

   return bResult;
}

const std::string&              HUD::SKIN::Name    () const { return m_sName;     }
const std::vector<std::string>& HUD::SKIN::Warning () const { return m_asWarning; }
const std::string&              HUD::SKIN::Style   () const { return m_sStyle;    }

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

// A value written "$name" is the one of that name in the skin's Value block.
nlohmann::json HUD::SKIN::Resolve (const nlohmann::json& jValue) const
{
   nlohmann::json jResult = jValue;

   for (int n = 0; n < RESOLVE_DEPTH  &&  jResult.is_string ()  &&  jResult.get<std::string> ().compare (0, 1, "$") == 0; n++)
   {
      std::string    sName = jResult.get<std::string> ().substr (1);
      nlohmann::json jNext;

      if (m_jSkin.contains ("Value")  &&  m_jSkin["Value"].is_object ()  &&  m_jSkin["Value"].contains (sName))
         jNext = m_jSkin["Value"][sName];

      jResult = jNext;
   }

   return jResult;
}

float HUD::SKIN::Number (const nlohmann::json& jBlock, const char* szKey, float fDefault) const
{
   float fResult = fDefault;

   if (jBlock.is_object ()  &&  jBlock.contains (szKey))
   {
      nlohmann::json jValue = Resolve (jBlock[szKey]);

      if (jValue.is_number ())
         fResult = std::clamp (jValue.get<float> (), 0.0f, LENGTH_MAX);
   }

   return fResult;
}

std::string HUD::SKIN::Property (const std::string& sKey, const nlohmann::json& jValue, const std::string& sWhere)
{
   std::string     sResult;
   const PROPERTY* pProperty = nullptr;

   for (const PROPERTY& Property : s_aProperty)
   {
      if (sKey == Property.szKey)
         pProperty = &Property;
   }

   if (pProperty)
   {
      nlohmann::json jResolved = Resolve (jValue);
      std::string    sText;
      bool           bValid    = false;

      if (pProperty->eKind == kKIND_COLOR)
         bValid = Color_Text (jResolved, sText);
      else if (pProperty->eKind == kKIND_FONT)
         bValid = Font_Text (jResolved, sText);
      else if (pProperty->eKind == kKIND_NUMBER)
      {
         bValid = jResolved.is_number ();

         if (bValid)
            sText = Number_Text (std::clamp (jResolved.get<float> (), 0.0f, 1000.0f));
      }
      else
      {
         nlohmann::json jList = jResolved.is_array () ? jResolved : nlohmann::json::array ({ jResolved });

         bValid = !jList.empty ()  &&  jList.size () <= 4;

         for (const nlohmann::json& jItem : jList)
         {
            nlohmann::json jLength = Resolve (jItem);

            if (jLength.is_number ())
               sText += (sText.empty () ? "" : " ") + Number_Text (std::clamp (jLength.get<float> (), 0.0f, LENGTH_MAX)) + "dp";
            else
               bValid = false;
         }
      }

      if (bValid)
         sResult = std::string (pProperty->szStyle) + ": " + sText + "; ";
      else
         m_asWarning.push_back (sWhere + "." + sKey + " has a value that cannot be used");
   }
   else
      m_asWarning.push_back (sWhere + "." + sKey + " is not a property");

   return sResult;
}

std::string HUD::SKIN::Rule (const std::string& sSelector, const nlohmann::json& jBlock, const std::string& sWhere)
{
   std::string sBody;

   for (auto it = jBlock.begin (); it != jBlock.end (); ++it)
   {
      bool bState = std::any_of (std::begin (s_aState), std::end (s_aState), [&] (const STATE& State) { return it.key () == State.szName; });

      if (!bState  &&  !IsComment (it.key ()))
         sBody += Property (it.key (), it.value (), sWhere);
   }

   return sBody.empty () ? sBody : sSelector + " { " + sBody + "}\n";
}

void HUD::SKIN::Style_Build ()
{
   nlohmann::json jElement = (m_jSkin.contains ("Element")  &&  m_jSkin["Element"].is_object ()) ? m_jSkin["Element"] : nlohmann::json::object ();

   m_sStyle.clear ();
   m_asWarning.clear ();

   for (const ELEMENT& Element : s_aElement)
   {
      auto it = jElement.find (Element.szName);

      if (it != jElement.end ()  &&  it->is_object ())
      {
         m_sStyle += Rule (Element.szSelector, *it, Element.szName);

         for (const STATE& State : s_aState)
         {
            auto itState = it->find (State.szName);

            if (itState != it->end ()  &&  itState->is_object ())
            {
               bool        bOn       = (std::string (State.szName) == "On");
               std::string sSelector = (bOn  &&  Element.szSelector_On) ? std::string (Element.szSelector_On) : std::string (Element.szSelector) + State.szSuffix;

               m_sStyle += Rule (sSelector, *itState, std::string (Element.szName) + "." + State.szName);
            }
         }
      }
   }

   for (auto it = jElement.begin (); it != jElement.end (); ++it)
   {
      bool bKnown = std::any_of (std::begin (s_aElement), std::end (s_aElement), [&] (const ELEMENT& Element) { return it.key () == Element.szName; });

      if (!bKnown  &&  !IsComment (it.key ()))
         m_asWarning.push_back (it.key () + " is not an element");
   }
}

// ---------------------------------------------------------------------------
// Icons and layout
// ---------------------------------------------------------------------------

std::string HUD::SKIN::Icon (const std::string& sName) const
{
   std::string sResult;

   if (m_jSkin.contains ("Icon")  &&  m_jSkin["Icon"].is_object ()  &&  m_jSkin["Icon"].contains (sName)  &&  m_jSkin["Icon"][sName].is_string ())
   {
      std::string sHex = m_jSkin["Icon"][sName].get<std::string> ();

      if (IsHex (sHex)  &&  sHex.size () <= 5)
         sResult = "&#x" + sHex + ";";
   }

   return sResult;
}

HUD::SKIN::PLACE HUD::SKIN::Place (const std::string& sItem, bool bNarrow) const
{
   PLACE Result;

   if (m_jSkin.contains ("Layout")  &&  m_jSkin["Layout"].is_object ())
   {
      const nlohmann::json& jLayout = m_jSkin["Layout"];

      // A narrow layout, too, gives only what it changes.
      for (const char* szLayout : { "Wide", "Narrow" })
      {
         if ((bNarrow  ||  std::string (szLayout) == "Wide")  &&  jLayout.contains (szLayout)  &&  jLayout[szLayout].is_object ()  &&  jLayout[szLayout].contains (sItem)  &&  jLayout[szLayout][sItem].is_object ())
         {
            const nlohmann::json& jPlace = jLayout[szLayout][sItem];

            for (int n = 0; n < 4; n++)
            {
               if (jPlace.contains ("sEdge")  &&  jPlace["sEdge"] == s_aszEdge[n])
                  Result.eEdge = static_cast<eEDGE> (n);
            }

            Result.fAlong = std::min (Number (jPlace, "fAlong", Result.fAlong), 100.0f);
            Result.nOrder = static_cast<int> (Number (jPlace, "nOrder", static_cast<float> (Result.nOrder)));
         }
      }
   }

   return Result;
}

float HUD::SKIN::Margin () const { return Number (m_jSkin.value ("Layout", nlohmann::json::object ()), "nMargin", 16.0f); }
float HUD::SKIN::Gap    () const { return Number (m_jSkin.value ("Layout", nlohmann::json::object ()), "nGap",    8.0f);  }

float HUD::SKIN::Button () const
{
   nlohmann::json jElement = m_jSkin.value ("Element", nlohmann::json::object ());

   return Number (jElement.is_object () ? jElement.value ("Button", nlohmann::json::object ()) : jElement, "nHeight", 44.0f);
}
