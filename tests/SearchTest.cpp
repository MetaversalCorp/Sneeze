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

// The search box's query: who is asked, which answers count, and what is shown.
// The containers have no module, so the answers here are the test's own.

#include <Sneeze.h>

#include "context/scene/Search.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

using namespace SNEEZE;

static int nPassed = 0;
static int nFailed = 0;

static void Check (bool bCondition, const char* szName)
{
   std::printf ("  %s: %s\n", bCondition ? "PASS" : "FAIL", szName);

   if (bCondition)
      nPassed++;
   else
      nFailed++;
}

class SEARCH_TEST_HOST : public SNEEZE::IENGINE
{
public:
   std::string m_sAppDataPath;
   std::string m_sRenderer;

   SEARCH_TEST_HOST ()
   {
      m_sAppDataPath = (std::filesystem::temp_directory_path () / "SneezeSearchTest").string ();
   }

   std::string const& sAppDataPath () const& override { return m_sAppDataPath; }
   std::string const& sRenderer ()    const& override { return m_sRenderer; }

   void Log (eLOGLEVEL, const std::string&, const std::string&) override {}
};

class SEARCH_TEST_CONTEXT_HOST : public ICONTEXT
{
};

static SEARCH::PROVIDER Provider (CONTAINER* pContainer, uint64_t twFabricIx, int nDepth, bool bPick)
{
   SEARCH::PROVIDER Result;

   Result.twFabricIx = twFabricIx;
   Result.pContainer = pContainer;
   Result.sName      = "Fabric " + std::to_string (twFabricIx);
   Result.nDepth     = nDepth;
   Result.bPick      = bPick;

   return Result;
}

// What typing waits before it is sent, and a little more.
static void Typing_Wait ()
{
   std::this_thread::sleep_for (std::chrono::milliseconds (200));
}

static void TestQuery (CONTAINER* pContainer)
{
   std::printf ("\n[Test 1] Asking and answering\n");

   SEARCH                        Search;
   std::vector<SEARCH::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true), Provider (pContainer, 2, 1, true), Provider (pContainer, 3, 2, false) };
   nlohmann::json                jContent;
   std::string                   sError;

   Check (Search.Update (aProvider, jContent)  &&  jContent["Fabric"].size () == 3, "The fabrics are shown from the start");
   Check (!Search.Update (aProvider, jContent), "Nothing is new when nothing has changed");

   Search.Ask ("sat", false);
   Search.Update (aProvider, jContent);
   Check (!Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Saturn" } ] })", sError)  &&  sError.empty (), "What is typed waits a moment");

   Typing_Wait ();
   Search.Update (aProvider, jContent);
   Check (jContent["bAsking"] == true  &&  jContent["sQuery"] == "sat", "And is then asked");

   Check ( Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Saturn" } ] })", sError), "One that was asked can answer");
   Check ( Search.Result (2, 1, R"({ "sType": "suggestion", "Item": [ { "sTitle": "Saturday" } ] })", sError), "So can another");
   Check ( Search.Result (2, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Satellite Beach" } ] })", sError), "With more than one group");
   Check (!Search.Result (3, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Nobody asked" } ] })", sError)  &&  sError.empty (), "One that is not picked cannot");

   Check (Search.Update (aProvider, jContent)  &&  jContent["Group"].size () == 3, "All of it is shown");
   Check (jContent["Group"][0]["sFabric"] == "2"  &&  jContent["Group"][1]["sFabric"] == "1"  &&  jContent["Group"][2]["sType"] == "suggestion", "Places first, from the innermost outward, and then suggestions");

   Check (Search.Done (1, 1)  &&  Search.Done (2, 1), "Both finish");
   Check (!Search.Done (1, 1), "Once");
   Check (!Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Late" } ] })", sError), "And add nothing after that");

   Search.Update (aProvider, jContent);
   Check (jContent["bAsking"] == false  &&  jContent["Group"].size () == 3, "Nothing more is coming");

   Search.Ask ("sat", true);
   Search.Update (aProvider, jContent);
   Check (jContent["bEnter"] == true  &&  jContent["bAsking"] == true  &&  jContent["Group"].size () == 3, "Enter asks at once, and what was found stays meanwhile");
   Check (!Search.Result (1, 1, R"({ "sType": "answer", "Item": [ { "sTitle": "Old" } ] })", sError), "The query before it is over");
   Check ( Search.Result (1, 2, R"({ "sType": "place", "Item": [ { "sTitle": "Saturn" } ] })", sError), "The new one is answered");
   Check ( Search.Result (1, 2, R"({ "sType": "answer", "Item": [ { "sTitle": "Saturn has rings" } ] })", sError), "With an answer");

   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 2  &&  jContent["Group"][0]["sType"] == "answer", "Which replaces the old, and comes first");

   Search.Ask ("sat", false);
   Check (!Search.Update (aProvider, jContent), "The same text again is not asked again");

   aProvider[2].bPick = true;
   Search.Update (aProvider, jContent);
   Check (Search.Result (3, 3, R"({ "sType": "place", "Item": [ { "sTitle": "Now asked" } ] })", sError), "Picking another asks again");

   Search.Ask ("", false);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].empty ()  &&  jContent["bAsking"] == false, "An empty box shows nothing");
}

static void TestPending (CONTAINER* pContainer)
{
   std::printf ("\n[Test 2] What is on its way\n");

   SEARCH                        Search;
   std::vector<SEARCH::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true), Provider (pContainer, 2, 1, true) };
   nlohmann::json                jContent;
   std::string                   sError;

   Search.Ask ("5+5", false);
   Typing_Wait ();
   Search.Update (aProvider, jContent);
   Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "Five" } ] })", sError);
   Check (Search.Result (1, 1, R"({ "sType": "general", "bPending": true, "Item": [] })", sError), "A module can say that a type is on its way");
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 1, "Which does not show while typing");

   Search.Ask ("5+5", true);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 1  &&  jContent["Group"][0]["bPending"] == false, "Nor does it last into the next query");

   Search.Result (1, 2, R"({ "sType": "general", "bPending": true, "Item": [] })", sError);
   Search.Result (1, 2, R"({ "sType": "answer", "bPending": true, "Item": [] })", sError);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 2  &&  jContent["Group"][0]["sType"] == "answer"  &&  jContent["Group"][0]["bPending"] == true  &&  jContent["Group"][1]["sType"] == "general", "After Enter it does, in its place, and instead of the old results");

   Search.Result (1, 2, R"({ "sType": "general", "Item": [ { "sTitle": "Ten" } ] })", sError);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 2  &&  jContent["Group"][0]["bPending"] == true  &&  jContent["Group"][1]["bPending"] == false, "Results take its place");

   Search.Result (1, 2, R"({ "sType": "answer", "Item": [] })", sError);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 1  &&  jContent["bAsking"] == true, "No results remove it");

   Search.Result (1, 2, R"({ "sType": "place", "bPending": true, "Item": [ { "sTitle": "One so far" } ] })", sError);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 3  &&  jContent["Group"][0]["Item"].size () == 1  &&  jContent["Group"][1]["bPending"] == true  &&  jContent["Group"][1]["sType"] == "place", "Some results can come with more on their way");

   Search.Result (2, 2, R"({ "sType": "place", "bPending": true, "Item": [] })", sError);
   Search.Done   (1, 2);
   Search.Update (aProvider, jContent);
   Check (jContent["Group"].size () == 3  &&  jContent["Group"][0]["sFabric"] == "2"  &&  jContent["Group"][0]["bPending"] == true  &&  jContent["Group"][1]["bPending"] == false, "Finishing removes a fabric's own, and no other's");
}

static void TestMalformed (CONTAINER* pContainer)
{
   std::printf ("\n[Test 3] What a module sends is checked\n");

   SEARCH                        Search;
   std::vector<SEARCH::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true) };
   nlohmann::json                jContent;
   std::string                   sError;

   Search.Ask ("x", true);
   Search.Update (aProvider, jContent);

   for (const char* szJson : { "", "[", "[]", "{}", R"({ "sType": "place" })", R"({ "sType": "place", "Item": {} })", R"({ "sType": "other", "Item": [ { "sTitle": "A" } ] })", R"({ "sType": 1, "Item": [ { "sTitle": "A" } ] })", R"({ "sType": "place", "Item": [ { "sNote": "A" } ] })", R"({ "sType": "place", "Item": [ 1 ] })", R"({ "sType": "place", "Item": [ { "sTitle": "A", "Action": [ { "sId": "a" } ] } ] })" })
   {
      sError.clear ();
      Check (!Search.Result (1, 1, szJson, sError)  &&  !sError.empty (), szJson);
   }

   std::string sMany = R"({ "sType": "place", "Item": [ )";

   for (size_t n = 0; n <= SEARCH::ITEM_MAX; n++)
      sMany += std::string (n ? "," : "") + R"({ "sTitle": "A" })";

   sError.clear ();
   Check (!Search.Result (1, 1, sMany + "] }", sError)  &&  !sError.empty (), "Too many items");

   sError.clear ();
   Check (Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "A", "sText": 5, "sOther": "B", "Location": "C" } ] })", sError), "What is not known is left out");
   Search.Update (aProvider, jContent);

   const nlohmann::json& jItem = jContent["Group"][0]["Item"][0];
   Check (jItem.size () == 2  &&  jItem["sTitle"] == "A"  &&  jItem["Action"].empty (), "And only that");

   for (size_t n = 1; n < SEARCH::GROUP_MAX; n++)
      Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "A" } ] })", sError);

   Check (sError.empty ()  &&  !Search.Result (1, 1, R"({ "sType": "place", "Item": [ { "sTitle": "A" } ] })", sError)  &&  !sError.empty (), "Too many groups");
}

int RunSearchTests (int nArgc, char** aArgv)
{
   (void) nArgc; (void) aArgv;

   nPassed = 0;
   nFailed = 0;

   std::printf ("=== Search Test Suite ===\n");

   SEARCH_TEST_HOST         Host;
   SEARCH_TEST_CONTEXT_HOST Host_Context;
   ENGINE*                  pEngine  = new ENGINE (&Host);
   bool                     bEngine  = pEngine->Initialize ();
   CONTEXT*                 pContext = bEngine ? pEngine->Context_Open (&Host_Context) : nullptr;

   Check (pContext != nullptr, "Context opened");

   if (pContext)
   {
      CONTAINER::CID CID;
      CID.sContainer   = "search";
      CID.sPersonaHash = "persona_hash_test";

      CONTAINER* pContainer = new CONTAINER (pContext, &CID);

      TestQuery     (pContainer);
      TestPending   (pContainer);
      TestMalformed (pContainer);

      delete pContainer;
      pEngine->Context_Close (pContext);
   }

   delete pEngine;

   std::error_code ec;
   std::filesystem::remove_all (Host.m_sAppDataPath, ec);

   std::printf ("\n  --- Results: %d passed, %d failed ---\n", nPassed, nFailed);

   return (nFailed > 0) ? 1 : 0;
}
