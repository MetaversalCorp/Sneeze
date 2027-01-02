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

// The fabrics that bring people together: what of a layout is let through, and
// which fabric has the browser's attention. The containers have no module, so
// nothing hears the notifications.

#include <Sneeze.h>

#include "context/scene/Copresence.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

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

class COPRESENCE_TEST_HOST : public SNEEZE::IENGINE
{
public:
   std::string m_sAppDataPath;
   std::string m_sRenderer;

   COPRESENCE_TEST_HOST ()
   {
      m_sAppDataPath = (std::filesystem::temp_directory_path () / "SneezeCopresenceTest").string ();
   }

   std::string const& sAppDataPath () const& override { return m_sAppDataPath; }
   std::string const& sRenderer ()    const& override { return m_sRenderer; }

   void Log (eLOGLEVEL, const std::string&, const std::string&) override {}
};

class COPRESENCE_TEST_CONTEXT_HOST : public ICONTEXT
{
};

static nlohmann::json Parse (const char* szJson)
{
   return nlohmann::json::parse (szJson);
}

static void TestLayout ()
{
   std::printf ("\n[Test 1] A layout\n");

   PANEL       Panel ("guest.7.", "Seven");
   std::string sError;

   bool bGood = Panel.Layout (Parse (R"({
      "Control":
      [
         { "sKind": "choice", "sId": "preset", "sLabel": "Preset", "Value": "normal", "Option": [ { "sId": "normal", "sLabel": "Normal" }, { "sId": "crowds", "sLabel": "Crowds" } ] },
         { "sKind": "button", "sLabel": "More", "sAct": "open:sound/1" },
         { "sKind": "button", "sLabel": "Wave", "sId": "wave", "onclick": "x" },
         { "sKind": "menu", "sId": "rest", "sLabel": "The rest", "Control": [ { "sKind": "switch", "sId": "quiet", "sLabel": "Quiet", "Value": true } ] }
      ],
      "Window":
      {
         "sound": { "sTitle": "Sound", "sOwner": "Somebody else", "Page": [ { "sTitle": "One", "Control": [ { "sKind": "slider", "sId": "pivot", "fMin": 1, "fMax": 50, "fStep": 1, "Value": 5 } ] } ] }
      }
   })"), sError);

   const nlohmann::json& jContent = Panel.Content ();

   Check (bGood  &&  sError.empty (), "Is taken");
   Check (bGood  &&  jContent["Control"].size () == 4  &&  jContent["Control"][0]["sId"] == "guest.7.preset", "Its controls are named for the fabric");
   Check (bGood  &&  jContent["Control"][1]["sAct"] == "open:guest.7.sound/1", "A button opens its own window");
   Check (bGood  &&  jContent["Control"][2]["sAct"] == "host:guest.7.wave", "Or tells the module");
   Check (bGood  &&  !jContent["Control"][2].contains ("onclick"), "What is not known is left out");
   Check (bGood  &&  jContent["Control"][3]["Control"][0]["sId"] == "guest.7.quiet", "A menu has controls of its own");
   Check (bGood  &&  jContent["Window"].contains ("guest.7.sound")  &&  jContent["Window"]["guest.7.sound"]["sOwner"] == "Seven", "A window says whose it is");
   Check (bGood  &&  jContent["Value"]["guest.7.preset"] == "normal"  &&  jContent["Value"]["guest.7.quiet"] == true  &&  jContent["Value"]["guest.7.pivot"] == 5, "Values are the ones it starts with");
}

static void TestMalformed ()
{
   std::printf ("\n[Test 2] What a module sends is checked\n");

   PANEL       Panel ("guest.7.", "Seven");
   std::string sError;
   auto        Refused = [&Panel, &sError] (const std::string& sJson) { return !Panel.Layout (nlohmann::json::parse (sJson, nullptr, false), sError)  &&  !sError.empty (); };

   Check ( Panel.Layout (Parse (R"({ "Control": [ { "sKind": "note", "sLabel": "Here" } ] })"), sError), "A good one first");

   Check (Refused ("not JSON"), "Not JSON");
   Check (Refused ("[]"), "Not an object");
   Check (Refused (R"({ "Control": {} })"), "Controls that are not an array");
   Check (Refused (R"({ "Control": [ { "sKind": "script" } ] })"), "A kind that is not known");
   Check (Refused (R"({ "Control": [ { "sKind": "skins" } ] })"), "The browser's own kind");
   Check (Refused (R"({ "Control": [ { "sKind": "button", "sAct": "host:sound.mute" } ] })"), "An act that is the browser's");
   Check (Refused (R"({ "Control": [ { "sKind": "button", "sAct": "open:a\" x=\"" } ] })"), "A window's name with markup in it");
   Check (Refused (R"({ "Control": [ { "sKind": "button", "sLabel": "Nothing" } ] })"), "A button that does nothing");
   Check (Refused (R"({ "Control": [ { "sKind": "switch", "sId": "a=b" } ] })"), "A name with a sign in it");
   Check (Refused (R"({ "Control": [ { "sKind": "switch", "sId": "a", "Value": 3 } ] })"), "A switch set to a number");
   Check (Refused (R"({ "Control": [ { "sKind": "slider", "sId": "a", "fMin": 5, "fMax": 1, "fStep": 1 } ] })"), "A slider that ends before it starts");
   Check (Refused (R"({ "Control": [ { "sKind": "switch", "sId": "a" }, { "sKind": "text", "sId": "a" } ] })"), "Two kinds with one name");
   Check (Refused (R"({ "Window": { "a": { "sTitle": "A" } } })"), "A window with no pages");

   std::string sMany = R"({ "sKind": "line" })";

   for (int nControl = 0; nControl < 500; nControl++)
      sMany += R"(, { "sKind": "line" })";

   Check (Refused (R"({ "Control": [ )" + sMany + " ] }"), "Too many controls");

   std::string sDeep = R"({ "sKind": "line" })";

   for (int nMenu = 0; nMenu < 6; nMenu++)
      sDeep = R"({ "sKind": "menu", "sId": "m", "Control": [ )" + sDeep + " ] }";

   Check (Refused (R"({ "Control": [ )" + sDeep + " ] }"), "Menus too deep");
   Check (Panel.Content ()["Control"].size () == 1, "And the good one is still there");
}

static COPRESENCE::PROVIDER Provider (CONTAINER* pContainer, uint64_t twFabricIx, int nDepth, bool bInside)
{
   COPRESENCE::PROVIDER Result;

   Result.twFabricIx = twFabricIx;
   Result.pContainer = pContainer;
   Result.nDepth     = nDepth;
   Result.bInside    = bInside;

   return Result;
}

static const char* const s_szLayout = R"({ "Control": [ { "sKind": "switch", "sId": "a", "Value": false }, { "sKind": "button", "sId": "go" } ] })";

static void TestValue (CONTAINER* pContainer)
{
   std::printf ("\n[Test 3] What the controls are set to\n");

   COPRESENCE                        Copresence;
   std::vector<COPRESENCE::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true) };
   nlohmann::json                    jContent;
   std::string                       sError;

   Check (!Copresence.Value (1, R"({ "a": true })", sError)  &&  !sError.empty (), "Not before registering");
   Check ( Copresence.Register (1, "One", s_szLayout, sError), "Registered");
   Check ( Copresence.Value (1, R"({ "a": true, "gone": 5 })", sError), "A value is set, and one it does not have is passed over");
   Check ( Copresence.Update (aProvider, jContent)  &&  jContent["Value"]["guest.1.a"] == true  &&  jContent["Value"].size () == 1, "And shown");
   Check (!Copresence.Value (1, R"({ "a": "yes" })", sError)  &&  !sError.empty (), "One of the wrong kind is refused");
   Check (!Copresence.Update (aProvider, jContent), "Nothing is new when nothing has changed");

   Copresence.Event (aProvider, "guest.1.a", false);
   Check (!Copresence.Update (aProvider, jContent), "What the user does is not news to the HUD");

   Copresence.Value (1, "{}", sError);
   Copresence.Update (aProvider, jContent);
   Check (jContent["Value"]["guest.1.a"] == false, "But it is kept");

   Copresence.Value (1, R"({ "a": true })", sError);
   Copresence.Register (1, "One", R"({ "Control": [ { "sKind": "switch", "sId": "a" }, { "sKind": "switch", "sId": "b", "Value": true } ] })", sError);
   Copresence.Update (aProvider, jContent);
   Check (jContent["Control"].size () == 2  &&  jContent["Value"]["guest.1.a"] == true  &&  jContent["Value"]["guest.1.b"] == true, "And lasts into a new layout");
}

static void TestFocus (CONTAINER* pContainer)
{
   std::printf ("\n[Test 4] Which fabric has the focus\n");

   COPRESENCE                        Copresence;
   std::vector<COPRESENCE::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true), Provider (pContainer, 2, 2, true), Provider (pContainer, 3, 1, true), Provider (pContainer, 4, 1, true) };
   nlohmann::json                    jContent;
   std::string                       sError;
   auto                              Has = [&] (const std::string& sFabric) { return Copresence.Update (aProvider, jContent)  &&  jContent["Control"][0]["sId"] == "guest." + sFabric + ".a"; };

   Check (Copresence.Update (aProvider, jContent)  &&  jContent.empty ()  &&  !Copresence.IsActive (), "None, until one registers");

   Copresence.Register (2, "Two", s_szLayout, sError);
   Check (Has ("2")  &&  Copresence.IsActive (), "The only one");

   Copresence.Register (4, "Four", s_szLayout, sError);
   Check (Has ("4"), "One farther out takes it");

   Copresence.Register (3, "Three", s_szLayout, sError);
   Check (Has ("3"), "The earlier of two as far out");

   aProvider[2].bInside = false;
   Check (Has ("4"), "Leaving it gives it up");

   aProvider[2].bInside = true;
   Check (Has ("3"), "And coming back takes it again");

   Copresence.Unregister (3);
   Check (!Copresence.IsActive ()  &&  Has ("4"), "Unregistering gives it up at once");

   aProvider.erase (aProvider.begin () + 3);
   Check (Has ("2"), "A fabric that has closed has none");

   Copresence.Unregister (2);
   Check (Copresence.Update (aProvider, jContent)  &&  jContent.empty ()  &&  !Copresence.IsActive (), "With nobody left, nobody has it");
}

static void TestButtons ()
{
   std::printf ("\n[Test 5] Buttons, and two ways to set one thing\n");

   PANEL       Panel ("guest.7.", "Seven");
   std::string sError;

   bool bGood = Panel.Layout (Parse (R"({
      "Control":
      [
         { "sKind": "buttons", "Button": [ { "sId": "save", "sLabel": "Save", "sAct": "open:list" }, { "sId": "undo", "sLabel": "Undo", "bDisabled": true } ] },
         { "sKind": "slider", "sId": "pivot", "fMin": 0, "fMax": 60000, "fStep": 500, "Value": 5000 },
         { "sKind": "number", "sId": "pivot", "fMin": 0, "fMax": 60000, "fStep": 1 }
      ]
   })"), sError);

   const nlohmann::json& jContent = Panel.Content ();
   std::string           sId;

   Check (bGood  &&  jContent["Control"][0]["Button"][0]["sAct"] == "host:guest.7.save+open:guest.7.list", "One button tells the module and opens a window");
   Check (bGood  &&  jContent["Control"][0]["Button"][1]["bDisabled"] == true, "One can be disabled");
   Check (bGood  &&  jContent["Value"]["guest.7.pivot"] == 5000, "A slider and a number share a value");
   Check (Panel.Event ("guest.7.pivot", 5250, sId)  &&  sId == "pivot"  &&  jContent["Value"]["guest.7.pivot"] == 5250, "And either sets it");
   Check (Panel.Event ("guest.7.save", nullptr, sId)  &&  sId == "save", "The module hears the button by its name");

   const char* szWindow = R"({ "Control": [ { "sKind": "switch", "sId": "b" } ], "Window": { "a": { "sTitle": "A", "Page": [ { "Control": [] } ] } } })";

   Check (Panel.Layout (Parse (szWindow), sError)  &&  Panel.Event ("guest.7.a", true, sId)  &&  sId == "a"  &&  Panel.Event ("guest.7.a", false, sId)  &&  !jContent["Value"].contains ("guest.7.a"), "The module hears a window open and close");
   Check (!Panel.Event ("guest.7.a", 1, sId)  &&  Panel.Value (Parse (R"({ "a": 5 })"), sError), "Which is not a value to set");
   Check (!Panel.Layout (Parse (R"({ "Control": [ { "sKind": "switch", "sId": "a" } ], "Window": { "a": { "sTitle": "A", "Page": [ { "Control": [] } ] } } })"), sError), "A window and a control cannot share a name");

   Check ( Panel.Layout (Parse (R"({ "Control": [ { "sKind": "choice", "sId": "c", "bConfirm": true, "sPending": "two", "Option": [ { "sId": "one" }, { "sId": "two" } ], "Value": "one" } ] })"), sError)  &&  jContent["Control"][0]["sPending"] == "two", "A choice can wait for its fabric");
   Check ( Panel.Event ("guest.7.c", "two", sId)  &&  sId == "c"  &&  jContent["Value"]["guest.7.c"] == "one", "The module hears of it, and nothing is chosen");
   Check ( Panel.Value (Parse (R"({ "c": "two" })"), sError)  &&  jContent["Value"]["guest.7.c"] == "two", "Until the module says");

   Check (!Panel.Layout (Parse (R"({ "Control": [ { "sKind": "number", "sId": "a" }, { "sKind": "text", "sId": "a" } ] })"), sError), "A number and a text cannot share one");
   Check (!Panel.Layout (Parse (R"({ "Control": [ { "sKind": "switch", "sId": "a" }, { "sKind": "button", "sId": "a" } ] })"), sError), "Nor can a switch and a button");
}

static void TestSound (CONTAINER* pContainer)
{
   std::printf ("\n[Test 6] How everyone else is heard\n");

   COPRESENCE                        Copresence;
   std::vector<COPRESENCE::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true), Provider (pContainer, 2, 1, true) };
   nlohmann::json                    jContent;
   std::string                       sError;
   uint32_t                          nSerial = 0;
   auto                              IsNew   = [&] () { bool bResult = (Copresence.Sound_Serial () != nSerial); nSerial = Copresence.Sound_Serial (); return bResult; };

   Check (!Copresence.Sound (1, R"({ "a": 1 })", sError)  &&  !sError.empty (), "Not before registering");

   Copresence.Register (1, "One", s_szLayout, sError);
   Copresence.Register (2, "Two", s_szLayout, sError);
   Copresence.Update   (aProvider, jContent);
   IsNew ();

   Check (Copresence.Sound ().jSound.empty (), "Nothing until a fabric says");
   Check (!Copresence.Sound (1, R"({ "a": "loud" })", sError)  &&  !Copresence.Sound (1, "[ 1 ]", sError)  &&  !Copresence.Sound (1, "a", sError)  &&  !IsNew (), "What is not numbers is refused");
   Check ( Copresence.Sound (1, R"({ "a": 1, "b": -2.5 })", sError)  &&  IsNew ()  &&  Copresence.Sound ().jSound == Parse (R"({ "a": 1, "b": -2.5 })"), "Numbers are kept, and are news");

   uint64_t twFirst  = Copresence.Sound ().twSoundIx;
   uint64_t twSecond = Copresence.Sound (1, R"({ "a": 1, "b": -2.5 })", sError);

   Check (twFirst != 0  &&  twSecond > twFirst  &&  IsNew ()  &&  Copresence.Sound ().twSoundIx == twSecond  &&  Copresence.Sound ().twFabricIx == 1, "Each has an index of its own, to be answered by");

   Copresence.Sound (2, R"({ "a": 2 })", sError);
   Check (Copresence.Sound ().jSound["a"] == 1, "Only the one with the focus is heard");

   IsNew ();
   aProvider[0].bInside = false;
   Copresence.Update (aProvider, jContent);
   Check (IsNew ()  &&  Copresence.Sound ().jSound["a"] == 2, "It changes with the focus");

   Copresence.Unregister (2);
   Check (IsNew ()  &&  Copresence.Sound ().jSound.empty (), "And goes when the fabric does");
}

static void TestStatus (CONTAINER* pContainer)
{
   std::printf ("\n[Test 7] Whose it is, and how the connection is\n");

   COPRESENCE                        Copresence;
   std::vector<COPRESENCE::PROVIDER> aProvider = { Provider (pContainer, 1, 0, true), Provider (pContainer, 2, 1, true) };
   nlohmann::json                    jContent;
   std::string                       sError;
   auto                              Is = [&] (const char* szOwner, const char* szStatus) { return Copresence.Update (aProvider, jContent)  &&  jContent["sOwner"] == szOwner  &&  jContent["sStatus"] == szStatus; };

   Copresence.Status (COPRESENCE::kSTATUS_OPENING);
   Check (Copresence.Update (aProvider, jContent)  &&  jContent.empty (), "Nothing to show while nobody has the focus");

   Copresence.Register (1, "One", s_szLayout, sError);
   Copresence.Register (2, "Two", s_szLayout, sError);
   Check (Is ("One", "opening"), "The focused fabric's name, and what was said before it registered");

   Copresence.Status (COPRESENCE::kSTATUS_OPEN);
   Check (Is ("One", "open"), "Open");

   Copresence.Status (COPRESENCE::kSTATUS_OPEN);
   Check (!Copresence.Update (aProvider, jContent), "The same again is not news");

   aProvider[0].bInside = false;
   Check (Is ("Two", "open"), "The name goes with the focus");

   Copresence.Status (COPRESENCE::kSTATUS_CLOSED);
   Check (Is ("Two", "closed"), "Closed");
}

int RunCopresenceTests (int nArgc, char** aArgv)
{
   (void) nArgc; (void) aArgv;

   nPassed = 0;
   nFailed = 0;

   std::printf ("=== Copresence Test Suite ===\n");

   COPRESENCE_TEST_HOST         Host;
   COPRESENCE_TEST_CONTEXT_HOST Host_Context;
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

      TestLayout ();
      TestMalformed ();
      TestValue (pContainer);
      TestFocus (pContainer);
      TestButtons ();
      TestSound (pContainer);
      TestStatus (pContainer);

      delete pContainer;
      pEngine->Context_Close (pContext);
   }

   delete pEngine;

   std::error_code ec;
   std::filesystem::remove_all (Host.m_sAppDataPath, ec);

   std::printf ("\n  --- Results: %d passed, %d failed ---\n", nPassed, nFailed);

   return (nFailed > 0) ? 1 : 0;
}
