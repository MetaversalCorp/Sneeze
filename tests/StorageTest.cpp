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

#include <Sneeze.h>

#include <wasmtime.h>

#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace SNEEZE;

static int nPassed = 0;
static int nFailed = 0;

static void Check (bool bCondition, const char* szName)
{
   if (bCondition)
   {
      std::printf ("  PASS: %s\n", szName);
      nPassed++;
   }
   else
   {
      std::printf ("  FAIL: %s\n", szName);
      nFailed++;
   }
}

// ---------------------------------------------------------------------------
// Minimal ISNEEZE for tests
// ---------------------------------------------------------------------------

class STORAGE_TEST_HOST : public SNEEZE::IENGINE
{
public:
   std::string m_sAppDataPath;
   std::string m_sSessionPath;
   std::string m_sRenderer;

   std::atomic<int> m_nCount_Warning { 0 };   // from STORAGE

   STORAGE_TEST_HOST ()
   {
      m_sAppDataPath = (std::filesystem::path (std::getenv ("APPDATA")) / "Metaversal" / "Sneeze" / "Test").string ();
      m_sSessionPath = m_sAppDataPath;
   }

   std::string const& sAppDataPath () const& override { return m_sAppDataPath; }
   std::string const& sRenderer ()    const& override { return m_sRenderer; }

   void Log (eLOGLEVEL Level, const std::string& sModule, const std::string& sMessage) override
   {
      if (Level == kLOGLEVEL_Warning  &&  sModule == "STORAGE")
         m_nCount_Warning++;

      std::printf ("    [%s] %s\n", sModule.c_str (), sMessage.c_str ());
   }
};

class STORAGE_TEST_CONTEXT_HOST : public ICONTEXT
{
public:
   int m_nCreatedCount = 0;
   int m_nChangedCount = 0;
   int m_nDeletedCount = 0;

   void OnStorageSiloCreated (SILO*) override { m_nCreatedCount++; }
   void OnStorageSiloDeleted (SILO*) override { m_nDeletedCount++; }
   void OnStorageUnitChanged (SILO*, eSILO_SCOPE, const std::string&) override { m_nChangedCount++; }
};

static STORAGE_TEST_HOST*          s_pHost        = nullptr;
static STORAGE_TEST_CONTEXT_HOST*  s_pContextHost = nullptr;
static ENGINE*                     s_pSneeze      = nullptr;
static STORAGE*                    s_pStorage     = nullptr;
static CONTEXT*                    s_pContext     = nullptr;

static CONTAINER* MakeTestContainer (const std::string& sContainer = "poker")
{
   CONTAINER::CID CID;
   CID.sFingerprint       = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
   CID.sOrganization      = "TestOrg";
   CID.sOrganizationHash  = "abcdef012345";
   CID.sContainer         = sContainer;
   CID.sPersonaHash       = "persona_hash_test";
   CID.eTrust             = kTRUST_VERIFIED;
   return new CONTAINER (s_pContext, &CID);
}

static void CleanTestDir ()
{
   std::error_code ec;
   std::filesystem::remove_all (std::filesystem::path (std::getenv ("APPDATA")) / "Metaversal" / "Sneeze" / "Test", ec);
}

// ---------------------------------------------------------------------------
// Test 1: Initialize and Open/Close
// ---------------------------------------------------------------------------

static void TestInitializeAndOpenClose ()
{
   std::printf ("\n[Test 1] Initialize and Open/Close\n");

   STORAGE* pStorage = s_pStorage;
   Check (pStorage != nullptr, "Storage exists");

   auto* pContainer = MakeTestContainer ();
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   Check (pSilo != nullptr, "Open returns SILO");
   Check (pSilo->DisplayName () == pContainer->Identity ()->DisplayName (), "SILO holds correct CID");
   Check (pSilo != nullptr, "Silo opened successfully");

   pSilo->Attach ();
   Check (pSilo->DisplayName () == pContainer->Identity ()->DisplayName (), "CID preserved after Attach");

   Check (s_pContextHost->m_nCreatedCount >= 1, "OnStorageSiloCreated fired");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 2: Basic Set/Get/Has/Remove
// ---------------------------------------------------------------------------

static void TestBasicOperations ()
{
   std::printf ("\n[Test 2] Basic Set/Get/Has/Remove\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ();
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   s_pContextHost->m_nChangedCount = 0;

   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name", "Dean");
   Check (s_pContextHost->m_nChangedCount == 1, "OnStorageUnitChanged fired on Set");

   auto jValue = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name");
   Check (jValue.is_string (), "Get returns string type");
   Check (jValue.get<std::string> () == "Dean", "Get returns correct value");

   Check (pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name"), "Has returns true for existing key");
   Check (!pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "player.missing"), "Has returns false for missing key");

   pSilo->Remove (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name");
   Check (!pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name"), "Remove deletes key");
   Check (s_pContextHost->m_nChangedCount == 2, "OnStorageUnitChanged fired on Remove");

   pSilo->Remove (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name");
   Check (s_pContextHost->m_nChangedCount == 2, "Removing what is not there tells no one");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 3: Nested path navigation
// ---------------------------------------------------------------------------

static void TestPathNavigation ()
{
   std::printf ("\n[Test 3] Nested path navigation\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ();
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.color", "green");
   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.seats", 8);

   auto jColor = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.color");
   Check (jColor.is_string ()  &&  jColor.get<std::string> () == "green", "Deep nested string");

   auto jSeats = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.seats");
   Check (jSeats.is_number_integer ()  &&  jSeats.get<int> () == 8, "Deep nested number");

   Check (pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.color"), "Has works for deep path");
   Check (!pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "game.poker.table.missing"), "Has fails for missing deep path");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 4: Array index access
// ---------------------------------------------------------------------------

static void TestArrayAccess ()
{
   std::printf ("\n[Test 4] Array index access\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ();
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[0]", 100);
   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[1]", 200);
   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[2]", 300);

   auto j0 = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[0]");
   auto j1 = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[1]");
   auto j2 = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "scores[2]");

   Check (j0.is_number ()  &&  j0.get<int> () == 100, "Array index 0");
   Check (j1.is_number ()  &&  j1.get<int> () == 200, "Array index 1");
   Check (j2.is_number ()  &&  j2.get<int> () == 300, "Array index 2");

   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "game.players[0].name", "Alice");
   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "game.players[1].name", "Bob");

   auto jAlice = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "game.players[0].name");
   auto jBob   = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "game.players[1].name");

   Check (jAlice.is_string ()  &&  jAlice.get<std::string> () == "Alice", "Nested array object [0]");
   Check (jBob.is_string ()  &&  jBob.get<std::string> () == "Bob", "Nested array object [1]");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 5: Persistence across Open/Close cycles
// ---------------------------------------------------------------------------

static void TestPersistence ()
{
   std::printf ("\n[Test 5] Persistence across Open/Close\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ("persist-test");

   {
      SILO* pSilo = pStorage->Silo_Open (pContainer);
      pSilo->Attach ();
      pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "saved.value", 42);
      pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "saved.text", "hello");
      pSilo->Detach ();
      pStorage->Silo_Close (pContainer, pSilo);
   }

   {
      SILO* pSilo = pStorage->Silo_Open (pContainer);
      pSilo->Attach ();
      auto jValue = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "saved.value");
      auto jText  = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "saved.text");

      Check (jValue.is_number ()  &&  jValue.get<int> () == 42, "Number persisted across Open/Close");
      Check (jText.is_string ()  &&  jText.get<std::string> () == "hello", "String persisted across Open/Close");

      pSilo->Detach ();
      pStorage->Silo_Close (pContainer, pSilo);
   }

   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 6: Organization storage shared across containers
// ---------------------------------------------------------------------------

static void TestOrgSharing ()
{
   std::printf ("\n[Test 6] Organization storage shared across containers\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainerA = MakeTestContainer ("container-a");
   auto* pContainerB = MakeTestContainer ("container-b");

   SILO* pSiloA = pStorage->Silo_Open (pContainerA);
   pSiloA->Attach ();
   pSiloA->Set (kSILO_SCOPE_PERMANENT_ORG, "org.setting", "shared-value");

   SILO* pSiloB = pStorage->Silo_Open (pContainerB);
   pSiloB->Attach ();
   auto jOrgB = pSiloB->Get (kSILO_SCOPE_PERMANENT_ORG, "org.setting");

   Check (jOrgB.is_string ()  &&  jOrgB.get<std::string> () == "shared-value",
      "Org storage visible to second container");


   pSiloA->Detach ();
   pStorage->Silo_Close (pContainerA, pSiloA);
   pSiloB->Detach ();
   pStorage->Silo_Close (pContainerB, pSiloB);
   delete pContainerA;
   delete pContainerB;
}

// ---------------------------------------------------------------------------
// Test 7: Scope isolation
// ---------------------------------------------------------------------------

static void TestScopeIsolation ()
{
   std::printf ("\n[Test 7] Scope isolation\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ("scope-test");
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "key", "permanent");
   pSilo->Set (kSILO_SCOPE_TEMPORARY_CONTAINER, "key", "temporary");
   pSilo->Set (kSILO_SCOPE_PERMANENT_ORG, "key", "org-permanent");
   pSilo->Set (kSILO_SCOPE_TEMPORARY_ORG, "key", "org-temporary");

   auto j1 = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "key");
   auto j2 = pSilo->Get (kSILO_SCOPE_TEMPORARY_CONTAINER, "key");
   auto j3 = pSilo->Get (kSILO_SCOPE_PERMANENT_ORG, "key");
   auto j4 = pSilo->Get (kSILO_SCOPE_TEMPORARY_ORG, "key");

   Check (j1.get<std::string> () == "permanent", "PERMANENT_COMPANY isolated");
   Check (j2.get<std::string> () == "temporary", "TEMPORARY_COMPANY isolated");
   Check (j3.get<std::string> () == "org-permanent", "PERMANENT_ORG isolated");
   Check (j4.get<std::string> () == "org-temporary", "TEMPORARY_ORG isolated");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 8: JSONL crash recovery
// ---------------------------------------------------------------------------

static void TestCrashRecovery ()
{
   std::printf ("\n[Test 8] JSONL crash recovery\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ("crash-test");
   const CONTAINER::CID* pCID = pContainer->Identity ();

   // Compute the actual path that STORAGE will use (company scope: under the container)
   std::filesystem::path sPath = std::filesystem::path (s_pContext->Path_Permanent ()) / pCID->Key_All () / "Storage";

   std::filesystem::create_directories (sPath);

   std::filesystem::path sPathname_Json = sPath / "container.json";
   std::filesystem::path sPathname_Log  = sPath / "container.log";

   // Write a base JSON file
   {
      std::ofstream f (sPathname_Json, std::ios::trunc);
      f << "{\"base\": 1, \"will-remove\": true}";
   }

   // Write a simulated .log file (as if we crashed mid-session)
   {
      std::ofstream f (sPathname_Log, std::ios::trunc);
      f << "[\"Set\",\"recovered\",\"yes\"]\n";
      f << "[\"Set\",\"base\",99]\n";
      f << "[\"Remove\",\"will-remove\"]\n";
   }

   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   auto jRecovered = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "recovered");
   auto jBase      = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "base");
   auto jRemoved   = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "will-remove");

   Check (jRecovered.is_string ()  &&  jRecovered.get<std::string> () == "yes",
      "Log Set replayed on recovery");
   Check (jBase.is_number ()  &&  jBase.get<int> () == 99,
      "Log Set overwrites base value");
   Check (jRemoved.is_null (),
      "Log Remove replayed on recovery");

   Check (!std::filesystem::exists (sPathname_Log), "Log file deleted after recovery");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 9: Bulk JSON get/set
// ---------------------------------------------------------------------------

static void TestBulkJson ()
{
   std::printf ("\n[Test 9] Bulk JSON get/set\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ("bulk-test");
   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();

   pSilo->Json (kSILO_SCOPE_PERMANENT_CONTAINER,
      "{\"bulk\": {\"a\": 1, \"b\": 2}, \"list\": [10, 20, 30]}");

   auto jA = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "bulk.a");
   auto jB = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "bulk.b");
   auto jList1 = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "list[1]");

   Check (jA.is_number ()  &&  jA.get<int> () == 1, "Bulk set: nested value a");
   Check (jB.is_number ()  &&  jB.get<int> () == 2, "Bulk set: nested value b");
   Check (jList1.is_number ()  &&  jList1.get<int> () == 20, "Bulk set: array access");

   std::string sJson = pSilo->Json (kSILO_SCOPE_PERMANENT_CONTAINER);
   Check (sJson.find ("\"bulk\"") != std::string::npos, "Json contains data");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);
   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 10: Meta sidecar written on Close
// ---------------------------------------------------------------------------

static void TestMetaSidecar ()
{
   std::printf ("\n[Test 10] Meta sidecar\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainer = MakeTestContainer ("meta-test");

   SILO* pSilo = pStorage->Silo_Open (pContainer);
   pSilo->Attach ();
   pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "data", "value");

   std::string sPathname_Meta = pSilo->Pathname (kSILO_SCOPE_PERMANENT_CONTAINER, "meta");

   pSilo->Detach ();
   pStorage->Silo_Close (pContainer, pSilo);

   Check (std::filesystem::exists (sPathname_Meta), "Meta sidecar file created on Close");

   if (std::filesystem::exists (std::filesystem::path (sPathname_Meta)))
   {
      std::ifstream f (sPathname_Meta);
      nlohmann::json jMeta = nlohmann::json::parse (f);

      Check (jMeta.value ("sContainer", "") == "meta-test", "Meta contains container");
      Check (jMeta.value ("sOrganization", "") == "TestOrg", "Meta contains organization");
      Check (jMeta.contains ("sCreatedAt"), "Meta contains creation time");
      std::filesystem::path sPathname_Json = std::filesystem::path (sPathname_Meta).replace_extension ("json");
      Check (jMeta.value ("nSizeBytes", static_cast<uint64_t> (0)) == std::filesystem::file_size (sPathname_Json), "Meta contains the size of the file just saved");
   }

   delete pContainer;
}

// ---------------------------------------------------------------------------
// Test 11: Change notification fans out to all silos holding a shared UNIT
// ---------------------------------------------------------------------------

static void TestChangeFanOut ()
{
   std::printf ("\n[Test 11] Change notification fan-out\n");

   STORAGE* pStorage = s_pStorage;
   auto* pContainerA = MakeTestContainer ("fanout-a");
   auto* pContainerB = MakeTestContainer ("fanout-b");

   SILO* pSiloA = pStorage->Silo_Open (pContainerA);
   pSiloA->Attach ();
   SILO* pSiloB = pStorage->Silo_Open (pContainerB);
   pSiloB->Attach ();

   s_pContextHost->m_nChangedCount = 0;

   pSiloA->Set (kSILO_SCOPE_PERMANENT_ORG, "org.broadcast", "ping");

   Check (s_pContextHost->m_nChangedCount == 2, "One write to a shared org UNIT notifies both holding silos");

   pSiloA->Detach ();
   pStorage->Silo_Close (pContainerA, pSiloA);
   pSiloB->Detach ();
   pStorage->Silo_Close (pContainerB, pSiloB);
   delete pContainerA;
   delete pContainerB;
}

// ---------------------------------------------------------------------------
// Silos with no container
// ---------------------------------------------------------------------------

static std::string HostPath ()
{
   return s_pHost->m_sAppDataPath + "/Host";
}

static SILO* HostSilo_Open (const std::string& sUser = "1")
{
   SILO* pSilo = s_pStorage->Silo_Open (HostPath (), s_pSneeze->Path_Session () + "/Host", sUser);
   pSilo->Attach ();

   return pSilo;
}

class SILO_COUNTER : public IENUM_SILO
{
public:
   int m_nCount = 0;

   void OnSilo (SILO*) override { m_nCount++; }
};

// ---------------------------------------------------------------------------
// Test 12: Silo with no container
// ---------------------------------------------------------------------------

static void TestNoContainer ()
{
   std::printf ("\n[Test 12] Silo with no container\n");

   SILO_COUNTER Counter_Before;
   SILO_COUNTER Counter_After;

   s_pStorage->Silo_Enum (&Counter_Before);
   s_pContextHost->m_nCreatedCount = 0;
   s_pContextHost->m_nChangedCount = 0;

   SILO* pSilo1 = HostSilo_Open ("1");
   SILO* pSilo2 = HostSilo_Open ("2");

   s_pStorage->Silo_Enum (&Counter_After);

   Check (pSilo1->Container () == nullptr, "Has no container");
   Check (pSilo1->DisplayName () == "1", "Is named for its user");
   Check (Counter_After.m_nCount == Counter_Before.m_nCount, "Is not enumerated with the containers' silos");

   pSilo1->Set (kSILO_SCOPE_PERMANENT_DEVICE, "shared", 1);
   pSilo1->Set (kSILO_SCOPE_PERMANENT_USER,   "own",    1);
   pSilo1->Set (kSILO_SCOPE_TEMPORARY_USER,   "own",    2);

   Check (pSilo2->Has (kSILO_SCOPE_PERMANENT_DEVICE, "shared"), "Users share the device's document");
   Check (!pSilo2->Has (kSILO_SCOPE_PERMANENT_USER, "own"), "Users do not share their own");
   Check (s_pContextHost->m_nCreatedCount == 0  &&  s_pContextHost->m_nChangedCount == 0, "Tells no context");

   s_pStorage->Silo_Close (pSilo2);
   s_pStorage->Silo_Close (pSilo1);

   Check (std::filesystem::exists (HostPath () + "/Storage/device.json"), "Device document is in the folder given");
   Check (std::filesystem::exists (HostPath () + "/1/Storage/user.json"), "User document is in the user's folder");
   Check (std::filesystem::exists (s_pSneeze->Path_Session () + "/Host/1/Storage/user.json"), "Temporary user document is in the session folder");

   pSilo1 = HostSilo_Open ("1");
   Check (pSilo1->Get (kSILO_SCOPE_PERMANENT_USER, "own") == 1, "Permanent value read back");
   Check (pSilo1->Get (kSILO_SCOPE_TEMPORARY_USER, "own") == 2, "Temporary value read back in the same run");
   s_pStorage->Silo_Close (pSilo1);
}

// ---------------------------------------------------------------------------
// Test 13: Paths that cannot be read, and reads that change nothing
// ---------------------------------------------------------------------------

static void TestPaths ()
{
   std::printf ("\n[Test 13] Paths\n");

   SILO* pSilo = HostSilo_Open ();

   pSilo->Json (kSILO_SCOPE_PERMANENT_USER, "{\"list\": [1, 2], \"text\": \"hello\"}");
   std::string sBefore = pSilo->Json (kSILO_SCOPE_PERMANENT_USER);

   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "a.b.c").is_null (), "Get of a missing path is null");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "text.b").is_null (), "Get through a string is null");
   Check (!pSilo->Has (kSILO_SCOPE_PERMANENT_USER, "list[9].x"), "Has past the end of an array is false");
   Check (pSilo->Json (kSILO_SCOPE_PERMANENT_USER) == sBefore, "Get and Has change nothing");

   std::string sDeep;
   for (int n = 0; n < 100; n++)
      sDeep += "a.";

   nlohmann::json jDeep = 1;
   for (int n = 0; n < 100; n++)
      jDeep = nlohmann::json::array ({ std::move (jDeep) });

   for (const std::string& sPath : { std::string ("list[x]"), std::string ("list[-1]"), std::string ("list[]"), std::string ("list[1"), std::string ("list[99999]"), std::string ("list[99999999999999999999]"), sDeep })
   {
      pSilo->Set    (kSILO_SCOPE_PERMANENT_USER, sPath, 5);
      pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, sPath);
      pSilo->Get    (kSILO_SCOPE_PERMANENT_USER, sPath);
      pSilo->Has    (kSILO_SCOPE_PERMANENT_USER, sPath);
   }
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "deep", jDeep);

   Check (pSilo->Json (kSILO_SCOPE_PERMANENT_USER) == sBefore, "Bad paths and values with too many levels are ignored");

   pSilo->Json (kSILO_SCOPE_PERMANENT_USER, jDeep.dump ());
   pSilo->Json (kSILO_SCOPE_PERMANENT_USER, "{ \"list\": [1,");
   Check (pSilo->Json (kSILO_SCOPE_PERMANENT_USER) == sBefore, "A whole document that is bad is ignored");

   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "x.y.z");
   Check (pSilo->Json (kSILO_SCOPE_PERMANENT_USER) == sBefore, "Removing a missing path creates nothing");

   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "list[0]");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "list[0]") == 2, "Removing an array entry");

   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "text", "bad \xFF byte");
   Check (!pSilo->Json (kSILO_SCOPE_PERMANENT_USER).empty (), "Text that is not UTF-8 can still be written");

   s_pStorage->Silo_Close (pSilo);
}

// ---------------------------------------------------------------------------
// Test 14: Documents that cannot be read or saved
// ---------------------------------------------------------------------------

static void TestDamage ()
{
   std::printf ("\n[Test 14] Documents that cannot be read or saved\n");

   std::string     sPathname = HostPath () + "/3/Storage/user";
   std::error_code ec;

   std::filesystem::create_directories (HostPath () + "/3/Storage");

   {
      std::ofstream f (sPathname + ".json", std::ios::trunc);
      f << "{ \"precious\": tru";
   }

   SILO* pSilo = HostSilo_Open ("3");
   Check (std::filesystem::exists (sPathname + ".json.damaged"), "A damaged document is set aside");
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "value", 1);
   s_pStorage->Silo_Close (pSilo);
   Check (std::filesystem::exists (sPathname + ".json"), "A new document is saved in its place");

   // A folder in the way of the temporary file makes the save fail.
   std::filesystem::create_directories (sPathname + ".json.temp");

   pSilo = HostSilo_Open ("3");
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "value", 2);
   s_pStorage->Silo_Close (pSilo);
   Check (std::filesystem::exists (sPathname + ".log"), "A failed save keeps the changelog");

   std::filesystem::remove (sPathname + ".json.temp", ec);

   pSilo = HostSilo_Open ("3");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "value") == 2, "The change is recovered from it");
   Check (!std::filesystem::exists (sPathname + ".log"), "The changelog goes once it is saved");

   // A silo that never detaches still folds its changelog into the document.
   std::string sText (1000, 'x');
   for (int n = 0; n < 300; n++)
      pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "text", sText + std::to_string (n));
   Check (std::filesystem::file_size (sPathname + ".log", ec) < 256 * 1024, "A long changelog is folded into the document");

   s_pStorage->Silo_Close (pSilo);

   // A crash after the document is saved but before its changelog is deleted.
   pSilo = HostSilo_Open ("4");
   sPathname = HostPath () + "/4/Storage/user";
   pSilo->Json (kSILO_SCOPE_PERMANENT_USER, "{\"list\": [1, 2, 3], \"deep\": [[4, 5, 6]]}");
   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "list[0]");
   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "deep[0][0]");
   std::filesystem::copy_file (sPathname + ".log", sPathname + ".copy");
   s_pStorage->Silo_Close (pSilo);

   {
      // Only the removals: the line before them would hide a second removal.
      std::ifstream fIn (sPathname + ".copy");
      std::ofstream fOut (sPathname + ".log", std::ios::trunc);
      std::string   sLine;
      std::getline (fIn, sLine);
      while (std::getline (fIn, sLine))
         fOut << sLine << "\n";
   }

   pSilo = HostSilo_Open ("4");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "list") == nlohmann::json::array ({ 2, 3 })  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "deep[0]") == nlohmann::json::array ({ 5, 6 }), "Replaying a removal twice removes one array entry");
   s_pStorage->Silo_Close (pSilo);

   // A folder in the way of the changelog makes every write to it fail.
   sPathname = HostPath () + "/8/Storage/user";

   pSilo = HostSilo_Open ("8");
   std::filesystem::create_directories (sPathname + ".log");
   s_pHost->m_nCount_Warning = 0;
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "a", 1);
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "b", 2);
   Check (s_pHost->m_nCount_Warning == 2, "A change that cannot be logged is warned about");
   s_pStorage->Silo_Close (pSilo);

   pSilo = HostSilo_Open ("8");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "a") == 1  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "b") == 2, "It is still saved with the document");
   s_pStorage->Silo_Close (pSilo);

   // A crash in the middle of a changelog line, then a save that fails.
   sPathname = HostPath () + "/5/Storage/user";
   std::filesystem::create_directories (sPathname + ".json.temp");

   {
      std::ofstream f (sPathname + ".log", std::ios::trunc);
      f << "[\"Set\",\"first\",1]\n[\"Set\",\"second\",";
   }

   pSilo = HostSilo_Open ("5");
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "third", 3);
   s_pStorage->Silo_Close (pSilo);
   std::filesystem::remove (sPathname + ".json.temp", ec);

   pSilo = HostSilo_Open ("5");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "first") == 1  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "third") == 3, "A half-written changelog line does not spoil the next");
   s_pStorage->Silo_Close (pSilo);

#ifdef _WIN32
   // A folder by the document's name exists but cannot be opened. Elsewhere it
   // opens, and only reading it fails.
   sPathname = HostPath () + "/6/Storage/user";
   std::filesystem::create_directories (sPathname + ".json");

   pSilo = HostSilo_Open ("6");
   Check (std::filesystem::exists (sPathname + ".json")  &&  !std::filesystem::exists (sPathname + ".json.damaged"), "A document that cannot be opened is left where it is");
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "value", 1);
   s_pStorage->Silo_Close (pSilo);

   std::filesystem::remove (sPathname + ".json", ec);

   {
      std::ofstream f (sPathname + ".json", std::ios::trunc);
      f << "{\"kept\": 1}";
   }

   pSilo = HostSilo_Open ("6");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "kept") == 1  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "value") == 1, "Changes made meanwhile are added once it opens");
   s_pStorage->Silo_Close (pSilo);

   // The same for a changelog: saving without it would delete what is in it.
   sPathname = HostPath () + "/9/Storage/user";
   std::filesystem::create_directories (sPathname + ".log");

   {
      std::ofstream f (sPathname + ".json", std::ios::trunc);
      f << "{\"kept\": 1}";
   }

   uintmax_t nSize = std::filesystem::file_size (sPathname + ".json");

   pSilo = HostSilo_Open ("9");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "kept") == 1, "A document whose changelog cannot be opened is still read");
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "value", 1);
   s_pStorage->Silo_Close (pSilo);
   Check (std::filesystem::exists (sPathname + ".log")  &&  std::filesystem::file_size (sPathname + ".json") == nSize, "Neither file is touched");
#endif
}

// ---------------------------------------------------------------------------
// Test 15: Attachments are counted
//
// The container and the Inspector both attach to a container's silo. Its
// documents stay loaded until the last of them detaches.
// ---------------------------------------------------------------------------

static void TestAttachCount ()
{
   std::printf ("\n[Test 15] Attachments are counted\n");

   std::string    sPathname = HostPath () + "/7/Storage/user";
   nlohmann::json jList     = nlohmann::json::array ({ 1, 2, 3 });
   bool           bKept     = true;

   SILO* pSilo = HostSilo_Open ("7");

   for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
   {
      pSilo->Set (static_cast<eSILO_SCOPE> (nScope), "value", nScope);
      pSilo->Set (static_cast<eSILO_SCOPE> (nScope), "list",  jList);
   }

   pSilo->Attach ();
   pSilo->Detach ();

   for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
      bKept = bKept  &&  pSilo->Get (static_cast<eSILO_SCOPE> (nScope), "value") == nScope  &&  pSilo->Get (static_cast<eSILO_SCOPE> (nScope), "list") == jList;

   Check (bKept, "All four documents stay loaded when one of two detaches");

   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "value");
   pSilo->Set    (kSILO_SCOPE_PERMANENT_USER, "list[1]", 9);
   pSilo->Remove (kSILO_SCOPE_PERMANENT_USER, "list[0]");

   pSilo->Detach ();
   Check (!pSilo->Has (kSILO_SCOPE_PERMANENT_USER, "list"), "They are unloaded when the last one does");
   Check (std::filesystem::exists (sPathname + ".json")  &&  !std::filesystem::exists (sPathname + ".log"), "They are saved then");

   // One detach too many must not cancel the next attach.
   pSilo->Detach ();
   pSilo->Attach ();
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "list") == nlohmann::json::array ({ 9, 3 })  &&  !pSilo->Has (kSILO_SCOPE_PERMANENT_USER, "value"), "Changes made after the first detach are saved, and a detach too many does no harm");

   // Closed while attached more than once, as when a tab closes with its
   // container shown in the Inspector.
   pSilo->Attach ();
   pSilo->Attach ();
   pSilo->Set (kSILO_SCOPE_PERMANENT_USER, "last", true);
   s_pStorage->Silo_Close (pSilo);
   Check (!std::filesystem::exists (sPathname + ".log"), "Closing a silo lets go of every attachment");

   pSilo = HostSilo_Open ("7");
   Check (pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "last") == true, "And saves its documents");

   // Another thread attaching and detaching never unloads them.
   std::atomic<bool> bDone (false);

   std::thread thAttach ([pSilo, &bDone]
   {
      for (int n = 0; n < 2000; n++)
      {
         pSilo->Attach ();
         pSilo->Detach ();
      }
      bDone = true;
   });

   bKept = true;
   do
      bKept = bKept  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "last") == true;
   while (!bDone);

   thAttach.join ();
   Check (bKept  &&  pSilo->Get (kSILO_SCOPE_PERMANENT_USER, "last") == true, "Another thread attaching and detaching never unloads them");
   s_pStorage->Silo_Close (pSilo);

   // Two containers that share the organization's document.
   auto* pContainerA = MakeTestContainer ("attach-a");
   auto* pContainerB = MakeTestContainer ("attach-b");
   SILO* pSiloA      = s_pStorage->Silo_Open (pContainerA);
   SILO* pSiloB      = s_pStorage->Silo_Open (pContainerB);

   pSiloA->Attach ();
   pSiloB->Attach ();
   pSiloB->Attach ();

   pSiloA->Set (kSILO_SCOPE_PERMANENT_ORG,       "attach.org", 1);
   pSiloB->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "attach.own", 2);

   pSiloB->Detach ();
   Check (pSiloB->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "attach.own") == 2, "A container keeps its document when the Inspector leaves");

   pSiloA->Detach ();
   Check (pSiloB->Get (kSILO_SCOPE_PERMANENT_ORG, "attach.org") == 1, "The organization's stays loaded for the container still attached");

   pSiloB->Detach ();
   Check (!pSiloB->Has (kSILO_SCOPE_PERMANENT_ORG, "attach.org"), "And is unloaded after the last one");

   s_pStorage->Silo_Close (pContainerA, pSiloA);
   s_pStorage->Silo_Close (pContainerB, pSiloB);
   delete pContainerA;
   delete pContainerB;
}

// ---------------------------------------------------------------------------
// Test 16: A module that names a scope there is not
// ---------------------------------------------------------------------------

// Open takes the scope to try where a fabric's index would be. It sets "own" in
// that scope, then adds up what came back: 1 if it is there, 2 if it can be read,
// and 4 if it is still there once removed. The total goes in "done", in the
// container's permanent document.

static const char* s_szWat_Scope =
   "(module"
   "  (import \"Sneeze\" \"Call\" (func $call (param i32 i32) (result i64)))"
   "  (memory (export \"memory\") 1)"
   "  (data (i32.const 256) \"own\")"
   "  (data (i32.const 288) \"done\")"
   "  (func $send (param $method i32) (param $scope i32) (param $path i32) (param $len i32) (param $size i32) (result i64)"
   "    (i32.store16 (i32.const 8)  (i32.const 3))"
   "    (i32.store16 (i32.const 10) (local.get $method))"
   "    (i32.store   (i32.const 12) (local.get $size))"
   "    (i64.store   (i32.const 16) (i64.const 0))"
   "    (i32.store   (i32.const 24) (local.get $scope))"
   "    (i32.store   (i32.const 28) (local.get $path))"
   "    (i32.store   (i32.const 32) (local.get $len))"
   "    (i32.store   (i32.const 36) (i32.const 272))"
   "    (i32.store   (i32.const 40) (i32.const 1))"
   "    (call $call (i32.const 8) (i32.add (local.get $size) (i32.const 8))))"
   "  (func (export \"Open\") (param $fabric i64) (param i32 i32)"
   "    (local $scope i32) (local $sum i32)"
   "    (local.set $scope (i32.wrap_i64 (local.get $fabric)))"
   "    (i32.store8 (i32.const 272) (i32.const 55))"
   "    (drop (call $send (i32.const 3) (local.get $scope) (i32.const 256) (i32.const 3) (i32.const 28)))"
   "    (if (i64.ne (call $send (i32.const 1) (local.get $scope) (i32.const 256) (i32.const 3) (i32.const 20)) (i64.const 0))"
   "      (then (local.set $sum (i32.const 1))))"
   "    (if (i64.ne (call $send (i32.const 2) (local.get $scope) (i32.const 256) (i32.const 3) (i32.const 28)) (i64.const 0))"
   "      (then (local.set $sum (i32.add (local.get $sum) (i32.const 2)))))"
   "    (drop (call $send (i32.const 4) (local.get $scope) (i32.const 256) (i32.const 3) (i32.const 20)))"
   "    (if (i64.ne (call $send (i32.const 1) (local.get $scope) (i32.const 256) (i32.const 3) (i32.const 20)) (i64.const 0))"
   "      (then (local.set $sum (i32.add (local.get $sum) (i32.const 4)))))"
   "    (i32.store8 (i32.const 272) (i32.add (local.get $sum) (i32.const 48)))"
   "    (drop (call $send (i32.const 3) (i32.const 1) (i32.const 288) (i32.const 4) (i32.const 28)))))";

static void TestModuleScope ()
{
   std::printf ("\n[Test 16] A module that names a scope there is not\n");

   wasm_byte_vec_t   vWasm;
   wasmtime_error_t* pError = wasmtime_wat2wasm (s_szWat_Scope, std::strlen (s_szWat_Scope), &vWasm);

   Check (pError == nullptr, "Test module built");

   if (pError)
      wasmtime_error_delete (pError);
   else
   {
      std::vector<uint8_t> aWasm (vWasm.data, vWasm.data + vWasm.size);
      wasm_byte_vec_delete (&vWasm);

      auto* pContainer = MakeTestContainer ("scope-module");
      bool  bOpen      = pContainer->Open (false);

      Check (bOpen, "Container opened");

      if (bOpen)
      {
         SILO* pSilo = pContainer->Silo ();

         auto Try = [&] (int32_t nScope)
         {
            int nResult = -1;

            pSilo->Remove (kSILO_SCOPE_PERMANENT_CONTAINER, "done");

            if (pContainer->Instance_Open (static_cast<uint32_t> (nScope), "test://scope", "", aWasm, {}))
            {
               nlohmann::json jDone = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "done");

               if (jDone.is_number_integer ())
                  nResult = jDone.get<int> ();
            }

            return nResult;
         };

         for (int32_t nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
            Check (Try (nScope) == 3, ("Scope " + std::to_string (nScope) + " works from a module").c_str ());

         for (int32_t nScope : { -1, static_cast<int32_t> (kSILO_SCOPE_COUNT), 99, INT_MAX, INT_MIN })
            Check (Try (nScope) == 0, ("Scope " + std::to_string (nScope) + " is ignored").c_str ());

         pContainer->Close ();
      }

      delete pContainer;
   }
}

// ---------------------------------------------------------------------------
// Test 17: The engine's own settings
//
// Replaces the engine, so it runs last, after the context has closed.
// ---------------------------------------------------------------------------

static void TestConfig ()
{
   std::printf ("\n[Test 17] Engine settings\n");

   ENGINE::CONFIG Config;
   std::string    sPath_Session = s_pSneeze->Path_Session ();

   s_pSneeze->GetConfig (Config);
   Check (!Config.bHud  &&  Config.bLabels_Body  &&  Config.fMoveScale == 1.0f  &&  !Config.Default.bZoom, "Built-in values when nothing is saved");

   Config.bHud             = true;
   Config.fMoveScale       = 2.5f;
   Config.Default.bZoom    = true;
   Config.Default.fZoom    = 0.7f;
   Config.Default.bSpread  = true;
   Config.Default.fSpread  = 0.5f;
   s_pSneeze->SetConfig (Config);

   Config.Default.bSpread  = false;
   s_pSneeze->SetConfig (Config);

   delete s_pSneeze;

   Check (std::filesystem::exists (s_pHost->m_sAppDataPath + "/Sneeze/Engine/" + ENGINE::sUSER_DEFAULT + "/Storage/user.json"), "Settings are in the user's folder in the engine's");
   Check (!std::filesystem::exists (sPath_Session), "The session folder is deleted at shutdown");

   s_pSneeze = new ENGINE (s_pHost);
   Check (s_pSneeze->Initialize (), "Engine initialized again");

   Config = ENGINE::CONFIG ();
   s_pSneeze->GetConfig (Config);

   Check (Config.bHud  &&  Config.fMoveScale == 2.5f, "Settings read back");
   Check (Config.Default.bZoom  &&  Config.Default.fZoom == 0.7f, "Saved default read back");
   Check (!Config.Default.bSpread, "Cleared default stays cleared");
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int RunStorageTests (int nArgc, char** aArgv)
{
   (void) nArgc; (void) aArgv;

   nPassed = 0;
   nFailed = 0;

   std::printf ("=== Storage Test Suite ===\n");

   CleanTestDir ();

   s_pHost = new STORAGE_TEST_HOST ();
   s_pSneeze = new ENGINE (s_pHost);
   s_pContextHost = new STORAGE_TEST_CONTEXT_HOST ();

   bool bEngineInit = s_pSneeze->Initialize ();
   Check (bEngineInit, "Engine initialized");

   s_pContext = s_pSneeze->Context_Open (s_pContextHost);
   Check (s_pContext != nullptr, "Context opened");

   s_pStorage = s_pContext->Storage ();
   Check (s_pStorage != nullptr, "Context storage exists");

   bool bRun = bEngineInit  &&  s_pContext  &&  s_pStorage;

   if (bRun)
   {
      TestInitializeAndOpenClose ();
      TestBasicOperations ();
      TestPathNavigation ();
      TestArrayAccess ();
      TestPersistence ();
      TestOrgSharing ();
      TestScopeIsolation ();
      TestCrashRecovery ();
      TestBulkJson ();
      TestMetaSidecar ();
      TestChangeFanOut ();
      TestNoContainer ();
      TestPaths ();
      TestDamage ();
      TestAttachCount ();
      TestModuleScope ();
   }

   s_pStorage = nullptr;
   s_pSneeze->Context_Close (s_pContext);
   s_pContext = nullptr;

   if (bRun)
      TestConfig ();

   delete s_pSneeze;
   s_pSneeze = nullptr;
   delete s_pContextHost;
   s_pContextHost = nullptr;
   delete s_pHost;
   s_pHost = nullptr;

   CleanTestDir ();

   std::printf ("\n  --- Results: %d passed, %d failed ---\n", nPassed, nFailed);
   return (nFailed > 0) ? 1 : 0;
}
