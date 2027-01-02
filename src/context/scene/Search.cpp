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

#include "Search.h"
#include "Container.h"

#include <sneeze_abi.h>

#include <algorithm>
#include <map>

using namespace SNEEZE;

static constexpr std::chrono::milliseconds TYPING_WAIT { 150 };     // from the last key to sending what was typed
static constexpr std::chrono::milliseconds STALE_TIME  { 1000 };    // the last query's answers stay no longer than this
static constexpr std::chrono::seconds      ANSWER_TIME { 15 };      // one that has not finished by now is not waited for

namespace
{
   // Where each type goes, for what was typed and for Enter.
   const std::map<std::string, std::pair<int, int>> s_mapType =
   {
      { "live",       { 3, 0 } },
      { "answer",     { 4, 1 } },
      { "people",     { 1, 2 } },
      { "place",      { 0, 3 } },
      { "general",    { 5, 4 } },
      { "suggestion", { 2, 5 } },
   };

   std::string Trim (const std::string& sText)
   {
      size_t nStart = sText.find_first_not_of (" \t\r\n");
      size_t nEnd   = sText.find_last_not_of  (" \t\r\n");

      return (nStart == std::string::npos) ? std::string () : sText.substr (nStart, nEnd - nStart + 1);
   }

   // The strings of a block that are known, and no others.
   nlohmann::json String_Copy (const nlohmann::json& jFrom, std::initializer_list<const char*> aszKey)
   {
      nlohmann::json jResult = nlohmann::json::object ();

      for (const char* szKey : aszKey)
      {
         if (jFrom.contains (szKey)  &&  jFrom[szKey].is_string ())
            jResult[szKey] = jFrom[szKey];
      }

      return jResult;
   }

   bool Item_Read (const nlohmann::json& jFrom, nlohmann::json& jItem, std::string& sError)
   {
      if (!jFrom.is_object ()  ||  !jFrom.contains ("sTitle")  ||  !jFrom["sTitle"].is_string ()  ||  jFrom["sTitle"].get_ref<const std::string&> ().empty ())
         sError = "an item has no sTitle";
      else
      {
         jItem           = String_Copy (jFrom, { "sTitle", "sNote", "sText", "sIcon", "sData" });
         jItem["Action"] = nlohmann::json::array ();

         if (jFrom.contains ("Location")  &&  jFrom["Location"].is_object ())
            jItem["Location"] = jFrom["Location"];

         if (jFrom.contains ("Action")  &&  jFrom["Action"].is_array ())
         {
            for (const nlohmann::json& jOne : jFrom["Action"])
            {
               nlohmann::json jAction = jOne.is_object () ? String_Copy (jOne, { "sId", "sLabel", "sIcon" }) : nlohmann::json::object ();

               if (jAction.contains ("sId")  &&  jAction.contains ("sLabel"))
                  jItem["Action"].push_back (jAction);
               else
                  sError = "an action needs an sId and an sLabel";
            }
         }
      }

      return sError.empty ();
   }
}

// ---------------------------------------------------------------------------
// Answers
// ---------------------------------------------------------------------------

// Who was sent a query and has not finished with it, or null.
SEARCH::ASKED* SEARCH::Asked_Find (uint64_t twFabricIx, uint64_t twQueryIx)
{
   ASKED* pResult = nullptr;

   for (ASKED& Asked : m_aAsked)
   {
      if (Asked.twFabricIx == twFabricIx  &&  twQueryIx == m_twQueryIx  &&  !Asked.bDone)
         pResult = &Asked;
   }

   return pResult;
}

bool SEARCH::Result (uint64_t twFabricIx, uint64_t twQueryIx, const std::string& sJson, std::string& sError)
{
   nlohmann::json jGroup = nlohmann::json::parse (sJson, nullptr, false);
   GROUP          Group;
   bool           bPending = false;
   bool           bResult  = false;

   Group.twFabricIx = twFabricIx;
   Group.jItem      = nlohmann::json::array ();

   if (!jGroup.is_object ())
      sError = "it is not a JSON object";
   else if (!jGroup.contains ("sType")  ||  !jGroup["sType"].is_string ()  ||  s_mapType.count (jGroup["sType"].get<std::string> ()) == 0)
      sError = "its sType is not place, suggestion, answer, live, general, or people";
   else if (!jGroup.contains ("Item")  ||  !jGroup["Item"].is_array ())
      sError = "it has no Item";
   else if (jGroup["Item"].size () > ITEM_MAX)
      sError = "it has more than " + std::to_string (ITEM_MAX) + " items";
   else
   {
      Group.sType = jGroup["sType"].get<std::string> ();
      bPending    = jGroup.contains ("bPending")  &&  jGroup["bPending"] == true;

      for (const nlohmann::json& jFrom : jGroup["Item"])
      {
         nlohmann::json jItem;

         if (sError.empty ()  &&  Item_Read (jFrom, jItem, sError))
            Group.jItem.push_back (std::move (jItem));
      }
   }

   if (sError.empty ())
   {
      std::lock_guard<std::mutex> guard (m_mxSearch);

      ASKED* pAsked = Asked_Find (twFabricIx, twQueryIx);

      if (pAsked  &&  pAsked->nGroup >= GROUP_MAX  &&  !Group.jItem.empty ())
         sError = "a query can have " + std::to_string (GROUP_MAX) + " groups";
      else if (pAsked)
      {
         if (bPending)
            pAsked->asPending.insert (Group.sType);
         else
            pAsked->asPending.erase (Group.sType);

         // What is on its way shows after Enter, and takes the old results' place.
         if (m_bStale  &&  (!Group.jItem.empty ()  ||  (bPending  &&  m_bEnter)))
         {
            m_aGroup.clear ();
            m_bStale = false;
         }

         if (!Group.jItem.empty ())
         {
            Group.nDepth = pAsked->nDepth;
            pAsked->nGroup++;

            m_aGroup.push_back (std::move (Group));
         }

         m_bChanged = true;
         bResult    = true;
      }
   }

   return bResult;
}

bool SEARCH::Done (uint64_t twFabricIx, uint64_t twQueryIx)
{
   std::lock_guard<std::mutex> guard (m_mxSearch);

   ASKED* pAsked = Asked_Find (twFabricIx, twQueryIx);

   if (pAsked)
   {
      pAsked->bDone = true;
      m_bChanged    = true;
   }

   return pAsked != nullptr;
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

void SEARCH::Ask (const std::string& sText, bool bEnter)
{
   std::lock_guard<std::mutex> guard (m_mxSearch);

   std::string sTrim = Trim (sText);

   // Cut between characters, not inside one.
   if (sTrim.size () > QUERY_MAX)
   {
      size_t nLength = QUERY_MAX;

      while (nLength > 0  &&  (static_cast<unsigned char> (sTrim[nLength]) & 0xC0) == 0x80)
         nLength--;

      sTrim.resize (nLength);
   }

   if (sTrim != m_sText  ||  (bEnter  &&  !m_bEnter))
   {
      m_sText    = sTrim;
      m_bEnter   = bEnter;
      m_bOpen    = m_bOpen  ||  !sTrim.empty ();
      m_bDue     = true;
      m_tpDue    = std::chrono::steady_clock::now () + ((bEnter  ||  sTrim.empty ()) ? std::chrono::milliseconds (0) : TYPING_WAIT);
      m_bChanged = true;
   }
}

void SEARCH::Open (bool bOpen)
{
   std::lock_guard<std::mutex> guard (m_mxSearch);

   m_bOpen = bOpen;
}

// Caller holds m_mxSearch.
bool SEARCH::IsAsking () const
{
   return m_bDue  ||  std::any_of (m_aAsked.begin (), m_aAsked.end (), [] (const ASKED& Asked) { return !Asked.bDone; });
}

// Caller holds m_mxSearch. A fabric that has gone is not told.
void SEARCH::Cancel (const std::vector<PROVIDER>& aProvider)
{
   for (const PROVIDER& Provider : aProvider)
   {
      if (Asked_Find (Provider.twFabricIx, m_twQueryIx))
         Provider.pContainer->Search_Notify (Provider.twFabricIx, kSNEEZE_ABI_METHOD_SEARCH_CANCEL, m_twQueryIx, 0, std::string (), std::string ());
   }

   m_aAsked.clear ();
}

// Caller holds m_mxSearch.
void SEARCH::Send (const std::vector<PROVIDER>& aProvider)
{
   Cancel (aProvider);

   m_twQueryIx++;
   m_bDue     = false;
   m_bStale   = true;
   m_bChanged = true;
   m_tpSent   = std::chrono::steady_clock::now ();

   if (m_sText.empty ())
      m_aGroup.clear ();
   else
   {
      for (const PROVIDER& Provider : aProvider)
      {
         if (Provider.bPick)
         {
            ASKED Asked;

            Asked.twFabricIx = Provider.twFabricIx;
            Asked.nDepth     = Provider.nDepth;

            m_aAsked.push_back (Asked);

            Provider.pContainer->Search_Notify (Provider.twFabricIx, kSNEEZE_ABI_METHOD_SEARCH_QUERY, m_twQueryIx, m_bEnter ? kSNEEZE_ABI_SEARCH_STAGE_ENTER : kSNEEZE_ABI_SEARCH_STAGE_TYPING, m_sText, std::string ());
         }
      }
   }
}

bool SEARCH::Update (const std::vector<PROVIDER>& aProvider, nlohmann::json& jContent)
{
   std::lock_guard<std::mutex> guard (m_mxSearch);

   auto                  tpNow   = std::chrono::steady_clock::now ();
   nlohmann::json        jFabric = nlohmann::json::array ();
   std::vector<uint64_t> atwPick;
   std::vector<uint64_t> atwAsked;

   for (const PROVIDER& Provider : aProvider)
   {
      jFabric.push_back ({ { "sFabric", std::to_string (Provider.twFabricIx) }, { "sName", Provider.sName }, { "sPlaceholder", Provider.sPlaceholder }, { "bPick", Provider.bPick }, { "bFixed", Provider.bFixed } });

      if (Provider.bPick)
         atwPick.push_back (Provider.twFabricIx);
   }

   for (const ASKED& Asked : m_aAsked)
      atwAsked.push_back (Asked.twFabricIx);

   if (jFabric != m_jFabric)
   {
      m_jFabric  = std::move (jFabric);
      m_bChanged = true;
   }

   if (m_bDue ? (tpNow >= m_tpDue) : (m_bOpen  &&  !m_sText.empty ()  &&  atwPick != atwAsked))
      Send (aProvider);

   if (!m_bDue  &&  tpNow - m_tpSent >= ANSWER_TIME)
   {
      for (ASKED& Asked : m_aAsked)
      {
         m_bChanged  = m_bChanged  ||  !Asked.bDone;
         Asked.bDone = true;
      }
   }

   if (m_bStale  &&  !m_bDue  &&  (!IsAsking ()  ||  tpNow - m_tpSent >= STALE_TIME))
   {
      m_aGroup.clear ();
      m_bStale   = false;
      m_bChanged = true;
   }

   bool bResult = m_bChanged;

   if (bResult)
   {
      bool               bEnter = m_bEnter;
      std::vector<GROUP> aGroup = m_aGroup;

      // Typing pauses too often to say each time what is on its way.
      for (const ASKED& Asked : m_aAsked)
      {
         for (const std::string& sType : Asked.asPending)
         {
            if (bEnter  &&  !m_bDue  &&  !Asked.bDone)
               aGroup.push_back ({ Asked.twFabricIx, Asked.nDepth, true, sType, nlohmann::json::array () });
         }
      }

      // By type, and then from the innermost fabric outward, each fabric's together.
      std::stable_sort (aGroup.begin (), aGroup.end (), [bEnter] (const GROUP& A, const GROUP& B)
      {
         int nRankA = bEnter ? s_mapType.at (A.sType).second : s_mapType.at (A.sType).first;
         int nRankB = bEnter ? s_mapType.at (B.sType).second : s_mapType.at (B.sType).first;

         return (nRankA != nRankB) ? (nRankA < nRankB) : (A.nDepth != B.nDepth) ? (A.nDepth > B.nDepth) : (A.twFabricIx < B.twFabricIx);
      });

      nlohmann::json jGroup = nlohmann::json::array ();

      for (const GROUP& Group : aGroup)
         jGroup.push_back ({ { "sFabric", std::to_string (Group.twFabricIx) }, { "sType", Group.sType }, { "bPending", Group.bPending }, { "Item", Group.jItem } });

      jContent =
      {
         { "sQuery",  m_sText     },
         { "bEnter",  m_bEnter    },
         { "bAsking", IsAsking () },
         { "Fabric",  m_jFabric   },
         { "Group",   jGroup      },
      };

      m_bChanged = false;
   }

   return bResult;
}
