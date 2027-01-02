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

#include "Panel.h"

#include <algorithm>

using namespace SNEEZE;

namespace
{
   const char* const s_aszKind[] = { "line", "note", "button", "buttons", "switch", "slider", "number", "choice", "text", "field", "keys", "usage", "person", "swatch", "menu", };

   // The HUD puts names in its markup, and gives : = and / a meaning there.
   bool Is_Name (const std::string& sName)
   {
      return !sName.empty ()  &&  sName.size () <= PANEL::NAME_LENGTH  &&  std::all_of (sName.begin (), sName.end (), [] (char c)
      {
         return (c >= 'a'  &&  c <= 'z')  ||  (c >= 'A'  &&  c <= 'Z')  ||  (c >= '0'  &&  c <= '9')  ||  c == '.'  ||  c == '-'  ||  c == '_';
      });
   }

   bool Is_Color (const nlohmann::json& jColor)
   {
      bool bResult = jColor.is_string ();

      if (bResult)
      {
         const std::string& sColor = jColor.get_ref<const std::string&> ();

         bResult = (sColor.size () == 6  ||  sColor.size () == 8)  &&  sColor.find_first_not_of ("0123456789abcdefABCDEF") == std::string::npos;
      }

      return bResult;
   }

   std::string String (const nlohmann::json& jFrom, const char* szKey)
   {
      return (jFrom.contains (szKey)  &&  jFrom[szKey].is_string ()) ? jFrom[szKey].get<std::string> () : std::string ();
   }

   bool Is_Value (const std::string& sKind, const nlohmann::json& jValue)
   {
      bool bResult = false;

      if (sKind == "switch")
         bResult = jValue.is_boolean ();
      else if (sKind == "slider"  ||  sKind == "number")
         bResult = jValue.is_number ();
      else if (sKind == "text")
         bResult = jValue.is_string ();
      else if (sKind == "choice")
         bResult = jValue.is_string ()  &&  Is_Name (jValue.get<std::string> ());
      else if (sKind == "swatch")
         bResult = Is_Color (jValue);

      return bResult;
   }

   // A list of a control's own, each entry through fnRead. An error is the
   // first thing wrong with any of them.
   template <typename READ>
   void List_Read (const nlohmann::json& jFrom, const char* szKey, nlohmann::json& jTo, std::string& sError, READ fnRead)
   {
      jTo[szKey] = nlohmann::json::array ();

      if (jFrom.contains (szKey))
      {
         if (!jFrom[szKey].is_array ()  ||  jFrom[szKey].size () > PANEL::LIST_MAX)
            sError = std::string (szKey) + " is not an array of at most " + std::to_string (PANEL::LIST_MAX);
         else
         {
            for (const nlohmann::json& jOne : jFrom[szKey])
            {
               if (sError.empty ())
                  jTo[szKey].push_back (fnRead (jOne));
            }
         }
      }
   }
}

PANEL::PANEL (const std::string& sPrefix, const std::string& sOwner) :
   m_sPrefix  (sPrefix),
   m_sOwner   (sOwner),
   m_jContent ({ { "Control", nlohmann::json::array () }, { "Window", nlohmann::json::object () }, { "Value", nlohmann::json::object () } })
{
}

const nlohmann::json& PANEL::Content () const { return m_jContent; }
const std::string&    PANEL::Owner   () const { return m_sOwner;   }

// What clicking does: telling the module, by its sId, or opening one of these
// windows, or the one and then the other.
std::string PANEL::Act (const nlohmann::json& jFrom, WORK& Work) const
{
   std::string sAct = String (jFrom, "sAct");
   std::string sId  = String (jFrom, "sId");
   std::string sOpen;
   std::string sResult;

   if (sAct.compare (0, 5, "open:") == 0)
   {
      size_t      nSlash = sAct.find ('/');
      std::string sName  = sAct.substr (5, nSlash == std::string::npos ? nSlash : nSlash - 5);
      std::string sPage  = (nSlash == std::string::npos) ? std::string () : sAct.substr (nSlash + 1);

      if (Is_Name (sName)  &&  sPage.size () <= 2  &&  sPage.find_first_not_of ("0123456789") == std::string::npos)
         sOpen = "open:" + m_sPrefix + sName + (sPage.empty () ? std::string () : "/" + sPage);
      else
         Work.sError = "an sAct is not open:<window> or open:<window>/<page>";
   }
   else if (!sAct.empty ())
      Work.sError = "an sAct can only open a window";

   if (!Work.sError.empty ())
   {
      // It has been said what is wrong.
   }
   else if (Is_Name (sId))
   {
      sResult = "host:" + m_sPrefix + sId + (sOpen.empty () ? std::string () : "+" + sOpen);

      if (Work.mapKind.emplace (m_sPrefix + sId, "button").first->second != "button")
         Work.sError = "two controls of different kinds are both " + sId;
   }
   else if (!sOpen.empty ())
      sResult = sOpen;
   else
      Work.sError = "a button needs an sId or an sAct";

   return sResult;
}

nlohmann::json PANEL::Control (const nlohmann::json& jFrom, int nDepth, WORK& Work) const
{
   nlohmann::json jResult = nlohmann::json::object ();
   std::string    sKind   = jFrom.is_object () ? String (jFrom, "sKind") : std::string ();
   std::string    sId     = jFrom.is_object () ? String (jFrom, "sId")   : std::string ();
   bool           bValue  = (sKind == "switch"  ||  sKind == "slider"  ||  sKind == "number"  ||  sKind == "choice"  ||  sKind == "text"  ||  sKind == "swatch");

   if (std::find (std::begin (s_aszKind), std::end (s_aszKind), sKind) == std::end (s_aszKind))
      Work.sError = "a control has no sKind, or one that is not known";
   else if (++Work.nControl > CONTROL_MAX)
      Work.sError = "it has more than " + std::to_string (CONTROL_MAX) + " controls";
   else if ((bValue  ||  sKind == "menu")  &&  !Is_Name (sId))
      Work.sError = "a " + sKind + " needs an sId of letters, digits, '.', '-', and '_'";
   else
   {
      jResult["sKind"] = sKind;

      for (const char* szKey : { "sLabel", "sNote", "sIcon", "sText", "sUnit", "sLess", "sMore", "sPlaceholder", "sPending" })
      {
         if (jFrom.contains (szKey)  &&  jFrom[szKey].is_string ())
            jResult[szKey] = jFrom[szKey];
      }

      for (const char* szKey : { "fMin", "fMax", "fStep", "fShow", "fShare", "nDecimal" })
      {
         if (jFrom.contains (szKey)  &&  jFrom[szKey].is_number ())
            jResult[szKey] = jFrom[szKey];
      }

      for (const char* szKey : { "bLog", "bDisabled", "bConfirm" })
      {
         if (jFrom.contains (szKey)  &&  jFrom[szKey].is_boolean ())
            jResult[szKey] = jFrom[szKey];
      }

      if (jFrom.contains ("rgbColor")  &&  Is_Color (jFrom["rgbColor"]))
         jResult["rgbColor"] = jFrom["rgbColor"];

      if (!sId.empty ()  &&  Is_Name (sId))
         jResult["sId"] = m_sPrefix + sId;

      if (sKind == "button")
         jResult["sAct"] = Act (jFrom, Work);
      else if (sKind == "slider")
      {
         List_Read (jFrom, "Stop", jResult, Work.sError, [&Work] (const nlohmann::json& jOne)
         {
            bool bGood = jOne.is_object ()  &&  jOne.contains ("fValue")  &&  jOne["fValue"].is_number ();

            if (!bGood)
               Work.sError = "a stop has no fValue";

            return bGood ? nlohmann::json ({ { "fValue", jOne["fValue"] }, { "sLabel", String (jOne, "sLabel") } }) : nlohmann::json ();
         });

         if (jResult["Stop"].empty ())
         {
            jResult.erase ("Stop");

            if (!jResult.contains ("fMin")  ||  !jResult.contains ("fMax")  ||  !jResult.contains ("fStep")  ||  jResult["fMin"].get<double> () >= jResult["fMax"].get<double> ()  ||  jResult["fStep"].get<double> () <= 0.0)
               Work.sError = Work.sError.empty () ? "a slider needs an fMin under its fMax, and an fStep, or else Stop" : Work.sError;
         }
      }
      else if (sKind == "choice")
      {
         List_Read (jFrom, "Option", jResult, Work.sError, [&Work] (const nlohmann::json& jOne)
         {
            bool bGood = jOne.is_object ()  &&  Is_Name (String (jOne, "sId"));

            if (!bGood)
               Work.sError = "an option has no sId";

            return bGood ? nlohmann::json ({ { "sId", jOne["sId"] }, { "sLabel", String (jOne, "sLabel") } }) : nlohmann::json ();
         });

         if (jResult.value ("bConfirm", false))
            Work.setConfirm.insert (m_sPrefix + sId);
      }
      else if (sKind == "swatch")
      {
         List_Read (jFrom, "Color", jResult, Work.sError, [&Work] (const nlohmann::json& jOne)
         {
            if (!Is_Color (jOne))
               Work.sError = "a color is not RRGGBB";

            return jOne;
         });
      }
      else if (sKind == "keys")
      {
         List_Read (jFrom, "Key", jResult, Work.sError, [&Work] (const nlohmann::json& jOne)
         {
            if (!jOne.is_string ())
               Work.sError = "a key is not a string";

            return jOne;
         });
      }
      else if (sKind == "person"  ||  sKind == "buttons")
      {
         List_Read (jFrom, "Button", jResult, Work.sError, [this, &Work] (const nlohmann::json& jOne)
         {
            nlohmann::json jButton = nlohmann::json::object ();

            if (!jOne.is_object ())
               Work.sError = "one of a control's buttons is not an object";
            else
               jButton = { { "sIcon", String (jOne, "sIcon") }, { "sLabel", String (jOne, "sLabel") }, { "sAct", Act (jOne, Work) }, { "bDisabled", jOne.contains ("bDisabled")  &&  jOne["bDisabled"] == true } };

            return jButton;
         });
      }
      else if (sKind == "menu")
      {
         if (nDepth >= DEPTH_MAX)
            Work.sError = "menus are more than " + std::to_string (DEPTH_MAX) + " deep";
         else
            jResult["Control"] = Control_List (jFrom, nDepth + 1, Work);
      }

      if (bValue)
      {
         // A slider and a number can be two ways to set one thing.
         std::string sHolds = (sKind == "number") ? std::string ("slider") : sKind;
         auto        Known  = Work.mapKind.emplace (m_sPrefix + sId, sHolds);

         if (Known.first->second != sHolds)
            Work.sError = "two controls of different kinds are both " + sId;
         else if (jFrom.contains ("Value")  &&  !Is_Value (sKind, jFrom["Value"]))
            Work.sError = "the Value of " + sId + " is not one that a " + sKind + " has";
         else if (jFrom.contains ("Value"))
            Work.jValue[m_sPrefix + sId] = jFrom["Value"];
      }
   }

   return jResult;
}

nlohmann::json PANEL::Control_List (const nlohmann::json& jFrom, int nDepth, WORK& Work) const
{
   nlohmann::json jResult = nlohmann::json::array ();

   if (jFrom.contains ("Control")  &&  !jFrom["Control"].is_array ())
      Work.sError = "Control is not an array";
   else if (jFrom.contains ("Control"))
   {
      for (const nlohmann::json& jOne : jFrom["Control"])
      {
         if (Work.sError.empty ())
            jResult.push_back (Control (jOne, nDepth, Work));
      }
   }

   return jResult;
}

nlohmann::json PANEL::Window (const nlohmann::json& jFrom, WORK& Work) const
{
   nlohmann::json jResult = nlohmann::json::object ();

   if (!jFrom.is_object ()  ||  String (jFrom, "sTitle").empty ())
      Work.sError = "a window has no sTitle";
   else if (!jFrom.contains ("Page")  ||  !jFrom["Page"].is_array ()  ||  jFrom["Page"].empty ()  ||  jFrom["Page"].size () > PAGE_MAX)
      Work.sError = "a window needs Page, an array of 1 to " + std::to_string (PAGE_MAX);
   else
   {
      jResult = { { "sTitle", jFrom["sTitle"] }, { "sOwner", m_sOwner }, { "Page", nlohmann::json::array () } };

      for (const nlohmann::json& jOne : jFrom["Page"])
      {
         if (!jOne.is_object ())
            Work.sError = "a page is not an object";
         else if (Work.sError.empty ())
         {
            nlohmann::json jPage = { { "Control", Control_List (jOne, 0, Work) } };

            for (const char* szKey : { "sIcon", "sTitle", "sNote", "sGroup" })
               jPage[szKey] = String (jOne, szKey);

            jResult["Page"].push_back (std::move (jPage));
         }
      }

      if (Work.sError.empty ()  &&  jFrom.contains ("Foot")  &&  jFrom["Foot"].is_object ())
         jResult["Foot"] = { { "sLabel", String (jFrom["Foot"], "sLabel") }, { "sIcon", String (jFrom["Foot"], "sIcon") }, { "sAct", Act (jFrom["Foot"], Work) } };
   }

   return jResult;
}

bool PANEL::Layout (const nlohmann::json& jFrom, std::string& sError)
{
   nlohmann::json jControl;
   nlohmann::json jWindow = nlohmann::json::object ();
   WORK           Work;

   if (!jFrom.is_object ())
      Work.sError = "it is not a JSON object";
   else
   {
      jControl = Control_List (jFrom, 0, Work);

      if (jFrom.contains ("Window")  &&  (!jFrom["Window"].is_object ()  ||  jFrom["Window"].size () > WINDOW_MAX))
         Work.sError = "Window is not an object of at most " + std::to_string (WINDOW_MAX);
      else if (jFrom.contains ("Window"))
      {
         for (const auto& One : jFrom["Window"].items ())
         {
            if (Work.sError.empty ()  &&  !Is_Name (One.key ()))
               Work.sError = "a window's name is not letters, digits, '.', '-', and '_'";
            else if (Work.sError.empty ())
            {
               jWindow[m_sPrefix + One.key ()] = Window (One.value (), Work);

               if (Work.mapKind.emplace (m_sPrefix + One.key (), "window").first->second != "window")
                  Work.sError = "a window and a control are both " + One.key ();
            }
         }
      }
   }

   if (Work.sError.empty ())
   {
      for (const auto& Old : m_jContent["Value"].items ())
      {
         auto it = Work.mapKind.find (Old.key ());

         if (it != Work.mapKind.end ()  &&  !Work.jValue.contains (Old.key ())  &&  Is_Value (it->second, Old.value ()))
            Work.jValue[Old.key ()] = Old.value ();
      }

      m_jContent   = { { "Control", std::move (jControl) }, { "Window", std::move (jWindow) }, { "Value", std::move (Work.jValue) } };
      m_mapKind    = std::move (Work.mapKind);
      m_setConfirm = std::move (Work.setConfirm);
   }

   sError = Work.sError;

   return sError.empty ();
}

bool PANEL::Value (const nlohmann::json& jFrom, std::string& sError)
{
   nlohmann::json jValue = nlohmann::json::object ();

   sError.clear ();

   if (!jFrom.is_object ())
      sError = "it is not a JSON object";
   else
   {
      for (const auto& One : jFrom.items ())
      {
         auto it = m_mapKind.find (m_sPrefix + One.key ());

         if (it != m_mapKind.end ()  &&  it->second != "button"  &&  it->second != "window")
         {
            if (Is_Value (it->second, One.value ()))
               jValue[it->first] = One.value ();
            else
               sError = One.key () + " is given a value that a " + it->second + " does not have";
         }
      }
   }

   if (sError.empty ())
      m_jContent["Value"].update (jValue);

   return sError.empty ();
}

bool PANEL::Event (const std::string& sName, const nlohmann::json& jValue, std::string& sId)
{
   auto it      = m_mapKind.find (sName);
   bool bResult = (it != m_mapKind.end ()  &&  (it->second == "button"  ||  (it->second == "window"  &&  jValue.is_boolean ())  ||  Is_Value (it->second, jValue)));

   if (bResult)
   {
      sId = sName.substr (m_sPrefix.size ());

      if (it->second != "button"  &&  it->second != "window"  &&  m_setConfirm.count (sName) == 0)
         m_jContent["Value"][sName] = jValue;
   }

   return bResult;
}
