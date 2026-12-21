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

#include "Network.h"

#include <Eclips3/Chrono.h>

#define RESERVE_BLOCK  1000

// JSON keys for the engine-wide "network_reset.json" record (read in Reset_Load,
// written in Reset_Save).
#define RESET_KEY_ASSET_IX_NEXT "nAssetIx_Next"
#define RESET_KEY_TIME_STALE    "sTime_Stale"
#define RESET_KEY_RESETS        "resets"

using namespace SNEEZE;

// Validates a stored timestamp is a well-formed ISO-8601 instant in the exact
// format NowIso8601 emits. Anything else (empty, garbage, partial, a fraction
// of a second) is rejected: the stored timestamps are compared as text.

static bool IsIso8601 (const std::string& sTime)
{
   int64_t utTime = 0;

   return ECLIPS3::Ut_From_Iso (sTime, utTime)  &&  ECLIPS3::Iso_From_Ut (utTime) == sTime;
}

/***********************************************************************************************************************************
**  Impl Class
***********************************************************************************************************************************/

class ILOGGERApp : public RMAP::CORE::ILOGGER
{
public:
   ILOGGERApp (SNEEZE::ENGINE* pEngine) :
      m_pEngine (pEngine)
   {
   }

   ~ILOGGERApp ()
   {
   }

   void onMessage (uint64_t tNow, RMAP::CORE::LOGGER::eLOGLEVEL eLevel, std::string& sModule, std::string& sLine) override
   {
      std::string s = "RMAP (" + sModule + ")";
      m_pEngine->Log ((SNEEZE::IENGINE::eLOGLEVEL)eLevel, s, sLine);
   }

   void onMessage (std::string& sLine) override
   {
   }

private:
   SNEEZE::ENGINE*        m_pEngine;
};

INETWORK_IMPL::INETWORK_IMPL ()  {}
INETWORK_IMPL::~INETWORK_IMPL () {}

class NETWORK::Impl : public INETWORK_IMPL
{
public:
   Impl (NETWORK* pNetwork, ENGINE* pEngine) :
      INETWORK_IMPL      (),
      m_pNetwork         (pNetwork),
      m_pEngine          (pEngine),
      m_nAssetIx_Next    (1),
      m_pLoggerApp       (nullptr),
      m_nAssetIx_Reserve (1),
      m_pSocket_Hub      (nullptr),
      m_nSocketIx_Next   (1),
      m_nSocketIOIx_Next (1)
   {
   }

   bool Initialize (const std::string& sPath_Root)
   {
      bool bResult = false;
      RMAP::CORE::APP* pCore = RMAP::CORE::APP::GetInstance ();

      m_tpEpoch     = std::chrono::steady_clock::now ();
      m_sTime_Start = NowIso8601 ();

      m_sPathname_Reset = (std::filesystem::path (sPath_Root) / "network_reset.json").generic_string ();

      m_pLoggerApp = new ILOGGERApp (m_pEngine);

      pCore->LoggerStart (m_pLoggerApp, true);

      RMAP::CORE::Install ();
      RMAP::SVC_SB::Install ();
      RMAP::SVC_REST::Install ();
      RMAP::SVC_SOCKETIO::Install ();
      RMAP::MAP::Install ();

      Reset_Load ();

      bResult = true;

      m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "NETWORK", "Initialized (reset: " + m_sPathname_Reset + ", resets: " + std::to_string (m_umsReset.size ()) + ", nAssetIx_Next: " + std::to_string (m_nAssetIx_Next) + ")");

      return bResult;
   }

   ~Impl ()
   {
      RMAP::CORE::APP* pCore = RMAP::CORE::APP::GetInstance ();

      m_nAssetIx_Reserve = m_nAssetIx_Next; // persist the exact next index so a clean shutdown wastes no reserve

      Reset_Save ();

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Cache);

         // Engine-level teardown: every CONTAINER has already closed its CACHE,
         // so this is a leak safety net. The owning contexts/containers are gone,
         // so no OnNetworkCacheDeleted callback can be routed - delete directly.

         for (auto* pCache : m_apCache)
            delete pCache;

         m_apCache.clear ();
      }

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Socket);

         // Sockets go before the hub, in that order: each one detaches from the
         // hub as it dies, and the hub stops its io thread once nothing is left
         // to report to.

         for (auto* pSocket : m_apSocket)
            delete pSocket;

         m_apSocket.clear ();

         if (m_pSocket_Hub)
         {
            m_pSocket_Hub->Shutdown ();

            delete m_pSocket_Hub;

            m_pSocket_Hub = nullptr;
         }
      }

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_SocketIO);

         for (auto* pSocketIO : m_apSocketIO)
            delete pSocketIO;

         m_apSocketIO.clear ();
      }

      // See note below
      //
      // for (auto& [sUrl, pAsset] : m_umpAsset)
      // {
      //    m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "NETWORK", "Leaked ASSET: " + pAsset->Url ());
      //    delete pAsset;
      // }
      // m_umpAsset.clear ();

      // There is a race condition in which fetch jobs in flight will set m_pAsset_Fetch to nullptr before
      // an asset being deleted has a chance to close it. There is no other known way to handle this, other 
      // than to wait for the assets to drain naturally. If all [leaked or otherwise] files have been deleted, 
      // then all of the assets should eventually drain unless there is a bug in the asset code.

      size_t nBusy;
      do
      {
         std::this_thread::sleep_for(std::chrono::milliseconds(1));

         {
            std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Asset);

            nBusy = 0;
            for (auto& Item : m_umpAsset)
            {
               if (Item.second->Count_Open () > 0)
                  nBusy++;
            }
         }
      }
      while (nBusy > 0);

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Asset);

         for (auto& Item : m_umpAsset)
            delete Item.second;

         m_umpAsset.clear ();
      }

      RMAP::CORE::Unstall ();
      RMAP::SVC_SB::Unstall ();
      RMAP::SVC_REST::Unstall ();
      RMAP::SVC_SOCKETIO::Unstall ();
      RMAP::MAP::Unstall ();

      pCore->LoggerStop ();
      delete m_pLoggerApp;
   }

   // ---------------------------------------------------------------------------
   // Reset management
   // ---------------------------------------------------------------------------

   void Reset_Load ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Reset);

      bool bValid = true;
            
      std::ifstream file (m_sPathname_Reset);
      if (file.is_open ())
      {
         try
         {
            nlohmann::json jReset;
            file >> jReset;

            m_nAssetIx_Next = jReset.value (RESET_KEY_ASSET_IX_NEXT, static_cast<uint32_t> (0));
            m_sTime_Stale   = jReset.at (RESET_KEY_TIME_STALE).get<std::string> ();

            bValid &= (m_nAssetIx_Next > 0);
            bValid &= IsIso8601 (m_sTime_Stale);

            for (auto& [sKey, jStale] : jReset.at (RESET_KEY_RESETS).items ())
            {
               std::string sStale = jStale.get<std::string> ();

               m_umsReset[sKey] = sStale;

               bValid &= IsIso8601 (sStale);
            }

            m_nAssetIx_Reserve = m_nAssetIx_Next;
         }
         catch (...)
         {
            bValid = false;  // any glitch -- parse, map, or value -- forces the failure path
         }
      }
      else bValid = false;

      if (!bValid)
      {
         // Missing, unparseable, or incomplete -- the counter cannot be trusted. Restart it and
         // stale every asset created before this session so reused indices cannot pass as fresh.

         m_nAssetIx_Reserve = m_nAssetIx_Next = 1;
         m_umsReset.clear ();
         m_sTime_Stale = NowIso8601 ();

         m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "NETWORK", "network_reset.json not loaded -- starting fresh");
      }
   }

   void Reset_Save ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Reset);

      nlohmann::json jReset;
      jReset[RESET_KEY_ASSET_IX_NEXT] = m_nAssetIx_Reserve;
      jReset[RESET_KEY_TIME_STALE]    = m_sTime_Stale;

      nlohmann::json jResets = nlohmann::json::object ();
      for (auto& [sKey, sStale] : m_umsReset)
         jResets[sKey] = sStale;
      jReset[RESET_KEY_RESETS] = jResets;

      std::string sPathname_Temp = m_sPathname_Reset + ".temp";

      std::ofstream file (sPathname_Temp, std::ios::trunc);
      if (file.is_open ())
      {
         file << jReset.dump (2);
         file.close ();

         std::error_code ec;
         std::filesystem::rename (sPathname_Temp, m_sPathname_Reset, ec);
      }
   }

   std::string Reset_Stale (const std::string& sKey) const override
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Reset);

      std::string sResult = m_sTime_Stale;

      auto it = m_umsReset.find (sKey);
      if (it != m_umsReset.end ()  &&  it->second > sResult)
         sResult = it->second;

      return sResult;
   }

   void Reset (const std::string& sKey)
   {
      if (!sKey.empty ())
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Reset);

         m_umsReset[sKey] = NowIso8601 ();

         Reset_Save ();
      }
   }

   // ---------------------------------------------------------------------------
   // Cache management
   // ---------------------------------------------------------------------------

   CACHE* Cache_Open (CONTAINER* pContainer)
   {
      CACHE* pCache = nullptr;

      if (pContainer)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Cache);

         pCache = new CACHE (this, pContainer);

         m_apCache.push_back (pCache);

         pCache->Initialize ();

         pContainer->Context ()->Host ()->OnNetworkCacheCreated (pCache);
      }

      return pCache;
   }

   void Cache_Close (CONTAINER* pContainer, CACHE* pCache)
   {
      if (pCache)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Cache);

         // Every file still listed is reported deleted before the cache frees it.
         pCache->Clear ();

         pContainer->Context ()->Host ()->OnNetworkCacheDeleted (pCache);

         auto it = std::find (m_apCache.begin (), m_apCache.end (), pCache);
         if (it != m_apCache.end ())
            m_apCache.erase (it);
            
         delete pCache;
      }
   }

   void Cache_Enum (IENUM_CACHE* pEnum)
   {
      if (pEnum)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Cache);

         for (CACHE* pCache : m_apCache)
            pEnum->OnCache (pCache);
      }
   }

   // ---------------------------------------------------------------------------
   // Sockets
   // ---------------------------------------------------------------------------

   // The hub carries an io thread, so it is built on the first socket rather
   // than at startup: a session that never opens one never pays for it.

   SOCKET_HUB* Socket_Hub ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Socket);

      if (!m_pSocket_Hub)
      {
         SOCKET_HUB* pSocket_Hub = new SOCKET_HUB ();

         if (pSocket_Hub->Initialize ())
         {
            m_pSocket_Hub = pSocket_Hub;

            m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "NETWORK", "Socket hub started");
         }
         else
         {
            delete pSocket_Hub;

            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "NETWORK", "Socket hub failed to start");
         }
      }

      return m_pSocket_Hub;
   }

   SOCKET* Socket_Open (CONTAINER* pContainer, const std::string& sUrl, const std::string& sProtocol, ISOCKET* pListener)
   {
      SOCKET* pSocket = nullptr;

      if (pContainer  &&  !sUrl.empty ())
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Socket);

         SOCKET_HUB* pSocket_Hub = Socket_Hub ();

         if (pSocket_Hub)
         {
            pSocket = new SOCKET (pSocket_Hub, pContainer, m_nSocketIx_Next++, sUrl, sProtocol);

            m_apSocket.push_back (pSocket);

            // A URL that is not a socket URL never becomes a socket, so the
            // handle is withdrawn rather than handed back dead.
            if (!pSocket->Initialize (pListener))
            {
               Socket_Close (pSocket);

               pSocket = nullptr;
            }
         }
      }

      return pSocket;
   }

   void Socket_Close (SOCKET* pSocket)
   {
      if (pSocket)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Socket);

         auto it = std::find (m_apSocket.begin (), m_apSocket.end (), pSocket);
         if (it != m_apSocket.end ())
            m_apSocket.erase (it);

         delete pSocket;
      }
   }

   void Socket_Enum (IENUM_SOCKET* pEnum)
   {
      if (pEnum)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Socket);

         for (SOCKET* pSocket : m_apSocket)
            pEnum->OnSocket (pSocket);
      }
   }

   SOCKETIO* SocketIO_Open (CONTAINER* pContainer, const std::string& sUrl, ISOCKETIO* pListener)
   {
      SOCKETIO* pSocketIO = nullptr;

      if (pContainer  &&  !sUrl.empty ())
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_SocketIO);

         pSocketIO = new SOCKETIO (pContainer, m_nSocketIOIx_Next++, sUrl);

         m_apSocketIO.push_back (pSocketIO);

         if (!pSocketIO->Initialize (pListener))
         {
            SocketIO_Close (pSocketIO);

            pSocketIO = nullptr;
         }
      }

      return pSocketIO;
   }

   void SocketIO_Close (SOCKETIO* pSocketIO)
   {
      if (pSocketIO)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_SocketIO);

         auto it = std::find (m_apSocketIO.begin (), m_apSocketIO.end (), pSocketIO);
         if (it != m_apSocketIO.end ())
            m_apSocketIO.erase (it);

         delete pSocketIO;
      }
   }

   void SocketIO_Enum (IENUM_SOCKETIO* pEnum)
   {
      if (pEnum)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_SocketIO);

         for (SOCKETIO* pSocketIO : m_apSocketIO)
            pEnum->OnSocketIO (pSocketIO);
      }
   }

   // ---------------------------------------------------------------------------
   // Timing helpers
   // ---------------------------------------------------------------------------

   double SecondsSinceEpoch () const override
   {
      auto tpNow = std::chrono::steady_clock::now ();

      return std::chrono::duration<double> (tpNow - m_tpEpoch).count ();
   }

   // ---------------------------------------------------------------------------
   // INETWORK_IMPL
   // ---------------------------------------------------------------------------

   ASSET* Asset_Open (FILE* pFile) override
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Asset);

      ASSET* pAsset = nullptr;

      std::string sUrl      = pFile->Url ();
      std::string sPathname = pFile->Pathname ("");

      auto it = m_umpAsset.find (sPathname);
      if (it == m_umpAsset.end ())
      {
         pAsset = new ASSET (this, sUrl, sPathname);

         m_umpAsset[sPathname] = pAsset;
      }
      else pAsset = it->second;

      pAsset->Open (pFile);

      return pAsset;
   }

   bool Asset_Discard (const std::string& sPathname) override
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Asset);

      bool bFound = false;
      std::unordered_map<std::string, ASSET*>::iterator it = m_umpAsset.find (sPathname);

      if (it != m_umpAsset.end ())
      {
         bFound = true;

         bool bExpired = it->second->Expire ();

         m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "NETWORK", std::string (bExpired ? "discarded cached " : "kept (fetch in flight) ") + it->second->Url ());
      }
      else
         m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "NETWORK", "discarded cached files for " + sPathname);

      return bFound;
   }

   void Asset_Close (FILE* pFile, ASSET* pAsset) override
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Asset);

      if (pAsset->Close (pFile) == 0  &&  pAsset->State () != kASSET_STATE_READY)
      {
         m_umpAsset.erase (pAsset->Pathname ()); // should be the same as pFile->Pathname ()

         delete pAsset;
      }
   }

   uint32_t Asset_Index () override
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxNetwork_Reset); // yes, m_mxNetwork_Reset (not m_mxNetwork_Asset)

      if (m_nAssetIx_Reserve <= m_nAssetIx_Next)
      {
         m_nAssetIx_Reserve = m_nAssetIx_Next + RESERVE_BLOCK;

         Reset_Save ();
      }

      return m_nAssetIx_Next++;
   }

   void Queue_Post_Fetch (JOB_FETCH* pJob_Fetch) override
   { 
      m_pEngine->Queue_Post_Fetch (pJob_Fetch); 
   }

   void Log (IENGINE::eLOGLEVEL Level, const std::string& sModule, const std::string& sMessage) override
   {
      m_pEngine->Log (Level, sModule, sMessage);
   }

   // ---------------------------------------------------------------------------

   NETWORK*                                        m_pNetwork;
   ENGINE*                                         m_pEngine;
   ILOGGERApp*                                     m_pLoggerApp;

   uint32_t                                        m_nAssetIx_Next;
   uint32_t                                        m_nAssetIx_Reserve;
   std::string                                     m_sPathname_Reset;
   std::string                                     m_sTime_Stale;
   std::string                                     m_sTime_Start;

   std::chrono::steady_clock::time_point           m_tpEpoch;

   std::unordered_map<std::string, std::string>    m_umsReset;
   std::vector<CACHE*>                             m_apCache;
   std::unordered_map<std::string, ASSET*>         m_umpAsset;

   SOCKET_HUB*                                     m_pSocket_Hub;
   std::vector<SOCKET*>                            m_apSocket;
   uint32_t                                        m_nSocketIx_Next;

   std::vector<SOCKETIO*>                          m_apSocketIO;
   uint32_t                                        m_nSocketIOIx_Next;

   mutable std::recursive_mutex                    m_mxNetwork_Reset;
   mutable std::recursive_mutex                    m_mxNetwork_Cache;
   mutable std::recursive_mutex                    m_mxNetwork_Asset;
   mutable std::recursive_mutex                    m_mxNetwork_Socket;
   mutable std::recursive_mutex                    m_mxNetwork_SocketIO;
};

// ---------------------------------------------------------------------------
// NETWORK
// ---------------------------------------------------------------------------

NETWORK::NETWORK (ENGINE* pEngine) :
   m_pImpl (new Impl (this, pEngine))
{
}

bool NETWORK::Initialize (const std::string& sPath_Root)
{
   return m_pImpl->Initialize (sPath_Root);
}

NETWORK::~NETWORK ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Methods
// ---------------------------------------------------------------------------

CACHE*      NETWORK::Cache_Open  (CONTAINER* pContainer)                { return m_pImpl->Cache_Open  (pContainer); }
void        NETWORK::Cache_Close (CONTAINER* pContainer, CACHE* pCache) {        m_pImpl->Cache_Close (pContainer, pCache); }
void        NETWORK::Cache_Enum  (IENUM_CACHE* pEnum)                   {        m_pImpl->Cache_Enum  (pEnum); }

SOCKET*     NETWORK::Socket_Open  (CONTAINER* pContainer, const std::string& sUrl, const std::string& sProtocol, ISOCKET* pListener) { return m_pImpl->Socket_Open (pContainer, sUrl, sProtocol, pListener); }
void        NETWORK::Socket_Close (SOCKET* pSocket)                     {        m_pImpl->Socket_Close (pSocket); }
void        NETWORK::Socket_Enum  (IENUM_SOCKET* pEnum)                 {        m_pImpl->Socket_Enum  (pEnum); }

SOCKETIO*   NETWORK::SocketIO_Open  (CONTAINER* pContainer, const std::string& sUrl, ISOCKETIO* pListener) { return m_pImpl->SocketIO_Open (pContainer, sUrl, pListener); }
void        NETWORK::SocketIO_Close (SOCKETIO* pSocketIO)               {        m_pImpl->SocketIO_Close (pSocketIO); }
void        NETWORK::SocketIO_Enum  (IENUM_SOCKETIO* pEnum)             {        m_pImpl->SocketIO_Enum  (pEnum); }

void        NETWORK::Reset       (const std::string& sKey)              {        m_pImpl->Reset (sKey); }

std::string NETWORK::Time_Start  () const                               { return m_pImpl->m_sTime_Start; }
