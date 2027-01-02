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

// When a cached reply is used again, and when the server is asked again. The
// server is this test's own, on this machine, so no network is needed.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <asio.hpp>

#include <Sneeze.h>
#include <Container.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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

// ---------------------------------------------------------------------------
// The server. Each path answers with its own headers, and its body is how many
// times that path has been asked for.
// ---------------------------------------------------------------------------

class CACHE_TEST_SERVER
{
public:
   CACHE_TEST_SERVER () :
      m_Acceptor (m_Io, asio::ip::tcp::endpoint (asio::ip::address_v4::loopback (), 0)),
      m_bStop    (false)
   {
      m_nPort  = m_Acceptor.local_endpoint ().port ();
      m_Thread = std::thread ([this] { Main (); });
   }

   ~CACHE_TEST_SERVER ()
   {
      asio::error_code      ec;
      asio::ip::tcp::socket Wake (m_Io);

      m_bStop = true;

      Wake.connect (asio::ip::tcp::endpoint (asio::ip::address_v4::loopback (), m_nPort), ec);
      m_Thread.join ();
   }

   std::string Url (const std::string& sPath) const
   {
      return "http://127.0.0.1:" + std::to_string (m_nPort) + sPath;
   }

private:
   void Main ()
   {
      while (!m_bStop)
      {
         asio::error_code      ec;
         asio::ip::tcp::socket Socket (m_Io);

         m_Acceptor.accept (Socket, ec);

         if (!ec  &&  !m_bStop)
         {
            std::string sRequest;

            asio::read_until (Socket, asio::dynamic_buffer (sRequest), "\r\n\r\n", ec);

            size_t      nPath  = sRequest.find (' ') + 1;
            std::string sPath  = sRequest.substr (nPath, sRequest.find (' ', nPath) - nPath);
            std::string sReply = Reply (sPath, ++m_mapCount[sPath]);

            asio::write (Socket, asio::buffer (sReply), ec);

            Socket.shutdown (asio::ip::tcp::socket::shutdown_both, ec);
         }
      }
   }

   static std::string Reply (const std::string& sPath, int nCount)
   {
      std::string sStatus = "200 OK";
      std::string sHeader;
      std::string sBody   = std::to_string (nCount);

      if      (sPath == "/fresh")     sHeader = "Cache-Control: public, max-age=600\r\n";
      else if (sPath == "/short")     sHeader = "Cache-Control: max-age=2\r\n";
      else if (sPath == "/no-store")  sHeader = "Cache-Control: no-store, max-age=600\r\n";
      else if (sPath == "/aged")      sHeader = "Cache-Control: max-age=600\r\nAge: 600\r\n";
      else if (sPath == "/expires")   sHeader = "Date: Fri, 01 Jan 2027 00:00:00 GMT\r\nExpires: Fri, 01 Jan 2027 01:00:00 GMT\r\n";
      else if (sPath == "/expired")   sHeader = "Expires: 0\r\n";
      else if (sPath == "/recovers"  &&  nCount == 1)
      {
         sStatus = "503 Service Unavailable";
         sHeader = "Cache-Control: max-age=600\r\n";
      }
      else if (sPath == "/redirect")
      {
         sStatus = "302 Found";
         sHeader = "Cache-Control: max-age=600\r\nLocation: /plain-target\r\n";
      }

      return "HTTP/1.1 " + sStatus + "\r\n" + sHeader + "Content-Type: text/plain\r\nContent-Length: " + std::to_string (sBody.size ()) + "\r\nConnection: close\r\n\r\n" + sBody;
   }

   asio::io_context            m_Io;
   asio::ip::tcp::acceptor     m_Acceptor;
   std::atomic<bool>           m_bStop;
   uint16_t                    m_nPort;
   std::map<std::string, int>  m_mapCount;
   std::thread                 m_Thread;
};

// ---------------------------------------------------------------------------
// The engine's side
// ---------------------------------------------------------------------------

class CACHE_EXPIRE_HOST : public SNEEZE::IENGINE
{
public:
   std::string m_sAppDataPath;
   std::string m_sRenderer;

   CACHE_EXPIRE_HOST ()
   {
      m_sAppDataPath = (std::filesystem::temp_directory_path () / "SneezeCacheTest").string ();
   }

   std::string const& sAppDataPath () const& override { return m_sAppDataPath; }
   std::string const& sRenderer ()    const& override { return m_sRenderer; }

   void Log (eLOGLEVEL, const std::string&, const std::string&) override {}
};

class CACHE_EXPIRE_CONTEXT_HOST : public ICONTEXT
{
};

class CACHE_EXPIRE_LISTENER : public IFILE
{
public:
   void OnFileReady  (SNEEZE::FILE*) override { Done (); }
   void OnFileFailed (SNEEZE::FILE*) override { Done (); }

   bool Wait ()
   {
      std::unique_lock<std::mutex> lock (m_mxDone);

      return m_cvDone.wait_for (lock, std::chrono::seconds (15), [this] { return m_bDone; });
   }

private:
   void Done ()
   {
      std::lock_guard<std::mutex> guard (m_mxDone);

      m_bDone = true;
      m_cvDone.notify_all ();
   }

   std::mutex              m_mxDone;
   std::condition_variable m_cvDone;
   bool                    m_bDone { false };
};

static std::string Body (SNEEZE::FILE* pFile)
{
   std::vector<uint8_t> aData;

   pFile->ReadData (aData);

   return std::string (aData.begin (), aData.end ());
}

// Opens a URL, waits for it, and closes it. The closed file stays in the cache's
// history, so the caller can go on looking at it.
static SNEEZE::FILE* Get (CACHE* pCache, const std::string& sUrl, bool bModule, std::string& sBody)
{
   CACHE_EXPIRE_LISTENER Listener;
   REQUEST               Request;

   Request.bAnyStatus = bModule;
   Request.bExpire    = bModule;

   SNEEZE::FILE* pFile = pCache->File_Open (sUrl, std::string (), Request, &Listener);

   sBody = Listener.Wait () ? Body (pFile) : "timed out";

   pFile->Close ();

   return pFile;
}

static std::string Module (CACHE* pCache, const std::string& sUrl)
{
   std::string sBody;

   Get (pCache, sUrl, true, sBody);

   return sBody;
}

static std::string Engine (CACHE* pCache, const std::string& sUrl)
{
   std::string sBody;

   Get (pCache, sUrl, false, sBody);

   return sBody;
}

static void TestExpire (CACHE* pCache, CACHE_TEST_SERVER& Server)
{
   std::printf ("\n[Test 1] A module's reply lasts as long as the server says\n");

   Check (Module (pCache, Server.Url ("/fresh")) == "1"  &&  Module (pCache, Server.Url ("/fresh")) == "1", "max-age: used again");
   Check (Module (pCache, Server.Url ("/expires")) == "1"  &&  Module (pCache, Server.Url ("/expires")) == "1", "Expires: used again");
   Check (Module (pCache, Server.Url ("/plain")) == "1"  &&  Module (pCache, Server.Url ("/plain")) == "2", "Nothing said: asked again");
   Check (Module (pCache, Server.Url ("/no-store")) == "1"  &&  Module (pCache, Server.Url ("/no-store")) == "2", "no-store: asked again");
   Check (Module (pCache, Server.Url ("/aged")) == "1"  &&  Module (pCache, Server.Url ("/aged")) == "2", "Already at its max-age: asked again");
   Check (Module (pCache, Server.Url ("/expired")) == "1"  &&  Module (pCache, Server.Url ("/expired")) == "2", "Expires in the past: asked again");
   Check (Module (pCache, Server.Url ("/redirect")) == "1"  &&  Module (pCache, Server.Url ("/redirect")) == "2", "A redirect's max-age is not the reply's");

   Check (Module (pCache, Server.Url ("/short")) == "1"  &&  Module (pCache, Server.Url ("/short")) == "1", "A short max-age: used again");
   std::this_thread::sleep_for (std::chrono::seconds (3));
   Check (Module (pCache, Server.Url ("/short")) == "2", "And asked again once it is over");
}

static void TestEngine (CACHE* pCache, CACHE_TEST_SERVER& Server)
{
   std::printf ("\n[Test 2] The engine's own files do not expire\n");

   Check (Engine (pCache, Server.Url ("/texture")) == "1"  &&  Engine (pCache, Server.Url ("/texture")) == "1", "Used again with nothing said");
   Check (Module (pCache, Server.Url ("/texture")) == "2"  &&  Engine (pCache, Server.Url ("/texture")) == "2", "One that a module asked for again is the one the engine gets");
}

static void TestError (CACHE* pCache, CACHE_TEST_SERVER& Server)
{
   std::printf ("\n[Test 3] An error is never used again\n");

   std::string   sBody;
   SNEEZE::FILE* pError = Get (pCache, Server.Url ("/recovers"), true, sBody);

   Check (pError->HttpStatus () == 503  &&  sBody == "1", "The module gets the error, and what came with it");

   SNEEZE::FILE* pNext = Get (pCache, Server.Url ("/recovers"), true, sBody);

   Check (pNext->HttpStatus () == 200  &&  sBody == "2", "The next request asks the server again");
   Check (pError->HttpStatus () == 503, "The first one still shows what it got");
}

static void TestInspect (CACHE* pCache, CACHE_TEST_SERVER& Server)
{
   std::printf ("\n[Test 4] An expired reply can still be looked at\n");

   std::string   sBody;
   SNEEZE::FILE* pFile = Get (pCache, Server.Url ("/inspect"), true, sBody);

   Check (pFile->Attach ()  &&  Body (pFile) == "1", "Attaching without fetching reads it");
   pFile->Detach ();
   Check (pFile->Attach ()  &&  Body (pFile) == "1", "And leaves it there");
   pFile->Detach ();
}

static void TestRestart (CACHE* pCache, CACHE_TEST_SERVER& Server)
{
   std::printf ("\n[Test 5] After a restart\n");

   Check (Module (pCache, Server.Url ("/fresh")) == "1", "What is fresh comes from the disk");
   Check (Module (pCache, Server.Url ("/plain")) == "3", "What is not is asked for again");
   Check (Engine (pCache, Server.Url ("/texture")) == "2", "The engine's own files come from the disk");
}

int RunCacheTests (int /*nArgc*/, char** /*aArgv*/)
{
   std::printf ("=== Cache Test Suite ===\n");

   CACHE_EXPIRE_HOST         Host;
   CACHE_EXPIRE_CONTEXT_HOST Context_Host;
   CACHE_TEST_SERVER         Server;
   std::error_code           ec;

   std::filesystem::remove_all (Host.m_sAppDataPath, ec);

   SNEEZE::ENGINE* pEngine = new SNEEZE::ENGINE (&Host);
   pEngine->Initialize ();

   SNEEZE::CONTEXT* pContext = pEngine->Context_Open (&Context_Host);

   CONTAINER::CID CID;
   CID.sFingerprint      = "TestFingerprint_0123456789abcdef";
   CID.sOrganization     = "TestOrg";
   CID.sOrganizationHash = "abcdef012345";
   CID.sContainer        = "TestStore";
   CID.sPersonaHash      = "TestPersona";
   CID.eTrust            = kTRUST_VERIFIED;

   CONTAINER*  pContainer = new CONTAINER (pContext, &CID);
   std::string sPath_Root = (std::filesystem::path (Host.m_sAppDataPath) / "Root").string ();

   // The engine makes this folder in a browser. Without it the record of what was
   // cleared is not kept, and everything cached before the restart is stale.
   std::filesystem::create_directories (sPath_Root, ec);

   NETWORK* pNetwork = new NETWORK (pEngine);
   pNetwork->Initialize (sPath_Root);

   CACHE* pCache = pNetwork->Cache_Open (pContainer);

   TestExpire  (pCache, Server);
   TestEngine  (pCache, Server);
   TestError   (pCache, Server);
   TestInspect (pCache, Server);

   delete pNetwork;

   pNetwork = new NETWORK (pEngine);
   pNetwork->Initialize (sPath_Root);

   TestRestart (pNetwork->Cache_Open (pContainer), Server);

   delete pNetwork;
   delete pContainer;

   // The engine is left to the process, as in the other suites.

   std::printf ("\n=== Results: %d passed, %d failed ===\n", nPassed, nFailed);

   return (nFailed > 0) ? 1 : 0;
}
