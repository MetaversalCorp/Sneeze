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
#include "LocalFile.h"

#include <openssl/evp.h>

using namespace SNEEZE;

// JSON keys for the per-asset ".meta" sidecar. Every key is read in Meta_Load
// and written in Meta_Save, so a single constant per key keeps the two paths
// from silently drifting apart.
#define META_KEY_URL              "sUrl"
#define META_KEY_HASH             "sHash"
#define META_KEY_ASSET_IX         "nAssetIx"
#define META_KEY_SIZE_BYTES       "nSizeBytes"
#define META_KEY_CREATED_AT       "sCreatedAt"
#define META_KEY_LAST_ACCESSED_AT "sLastAccessedAt"
#define META_KEY_ACCESS_COUNT     "nAccessCount"
#define META_KEY_HTTP_STATUS      "nHttpStatus"
#define META_KEY_RESET            "bReset"
#define META_KEY_REQ_HEADERS      "aReqHeaders"
#define META_KEY_RSP_HEADERS      "aRspHeaders"
#define META_KEY_VERB             "eVerb"
#define META_KEY_REQUEST_BYTES    "nRequestBytes"
#define META_KEY_FRESH_UNTIL      "sFreshUntil"

#define FRESH_SECONDS_MAX         (10LL * 365 * 86400)

// ---------------------------------------------------------------------------
// Fresh_Until -- how long the server lets a reply be used again, as the moment
// that ends. Cache-Control decides, then Expires. A reply with neither is not
// fresh at all.
// ---------------------------------------------------------------------------

static std::string Header_Value (const std::unordered_map<std::string, std::string>& umsHeader, const std::string& sName)
{
   auto it = umsHeader.find (sName);

   return (it != umsHeader.end ()) ? it->second : std::string ();
}

static std::string Fresh_Until (const FETCH_RESULT& Fetch_Result)
{
   int64_t            utNow    = ECLIPS3::Ut_Now ();
   int64_t            nSecond  = 0;
   bool               bKeep    = true;
   bool               bMaxAge  = false;
   std::string        sPart;
   std::istringstream Control (Header_Value (Fetch_Result.mapRspHeaders, "cache-control"));

   while (std::getline (Control, sPart, ','))
   {
      sPart.erase (std::remove_if (sPart.begin (), sPart.end (), [] (unsigned char c) { return c == ' '  ||  c == '\t'  ||  c == '"'; }), sPart.end ());
      std::transform (sPart.begin (), sPart.end (), sPart.begin (), [] (unsigned char c) { return static_cast<char> (std::tolower (c)); });

      if (sPart.compare (0, 8, "no-store") == 0  ||  sPart.compare (0, 8, "no-cache") == 0)
         bKeep = false;
      else if (sPart.compare (0, 8, "max-age=") == 0)
      {
         bMaxAge = true;
         nSecond = std::strtoll (sPart.c_str () + 8, nullptr, 10);
      }
   }

   if (bMaxAge)
      nSecond = std::min<int64_t> (nSecond, FRESH_SECONDS_MAX) - std::max<int64_t> (std::strtoll (Header_Value (Fetch_Result.mapRspHeaders, "age").c_str (), nullptr, 10), 0);
   else if (Fetch_Result.utExpires != 0)
      nSecond = Fetch_Result.utExpires / 1000 - (Fetch_Result.utDate != 0 ? Fetch_Result.utDate : utNow) / 1000;

   nSecond = bKeep ? std::clamp<int64_t> (nSecond, 0, FRESH_SECONDS_MAX) : 0;

   return ECLIPS3::Iso_From_Ut (utNow + nSecond * 1000);
}

// ---------------------------------------------------------------------------
// ASSET_FETCH -- local job class bridging the control-layer fetch pool
//                back to ASSET::FetchComplete.
// ---------------------------------------------------------------------------

class ASSET_FETCH : public JOB_FETCH
{
public:
   ASSET_FETCH (ASSET* pAsset, const std::string& sUrl, const std::string& sPath_Temp, const std::string& sPath_Data, const std::string& sHash, const REQUEST& Request)
      : JOB_FETCH (true, sUrl, sPath_Temp, sPath_Data, sHash, Request),
        m_pAsset  (pAsset),
        m_bState  (kASSET_STATE_FETCHING)
   {}

   ASSET_FETCH (ASSET* pAsset, eASSET_STATE bState)
      : JOB_FETCH (false),
        m_pAsset  (pAsset),
        m_bState  (bState)
   {}

   void OnFetch_Complete (const FETCH_RESULT& Fetch_Result) override
   {
      if (m_bState == kASSET_STATE_FETCHING)
         m_pAsset->Fetch_Complete (Fetch_Result, m_bState);
      else
         m_pAsset->Fetch_Notify ();
   }

private:
   ASSET*            m_pAsset;
   eASSET_STATE      m_bState;
};

// ---------------------------------------------------------------------------

class ASSET::Impl
{
public:
   Impl (ASSET* pAsset, INETWORK_IMPL* pINetwork_Impl, const std::string& sUrl, const std::string& sPathname) :
      m_pAsset           (pAsset),
      m_pINetwork_Impl   (pINetwork_Impl),
      m_sUrl             (sUrl),
      m_sPathname        (sPathname),
      m_bState           (kASSET_STATE_IDLE),
      m_nSizeBytes       (0),
      m_nAccessCount     (0),
      m_nAssetIx         (0),
      m_eVerb            (kREQUEST_VERB_GET),
      m_nRequestBytes    (0),
      m_nHttpStatus      (0),
      m_dFetchQueuedTime (0.0),
      m_dFetchStartTime  (0.0),
      m_dFetchEndTime    (0.0),
      m_bServedFromCache (false),
      m_bReset           (false),
      m_nCount_Open      (0),
      m_nCount_Attach    (0),
      m_bMeta_Dirty      (false),
      m_pAsset_Fetch     (nullptr),
      m_pAsset_Notify    (nullptr)
   {
      m_sCreatedAt      = NowIso8601 ();
      m_sLastAccessedAt = m_sCreatedAt;
   }

   ~Impl ()
   {
      if (m_bMeta_Dirty  &&  m_bState == kASSET_STATE_READY)
         Meta_Save ();

      if (m_pAsset_Fetch)
      {
         m_pAsset_Fetch->Cancel ();
         m_pAsset_Fetch = nullptr;
      }

      if (m_pAsset_Notify)
      {
         m_pAsset_Notify->Cancel ();
         m_pAsset_Notify = nullptr;
      }
   }

   void TouchAccess ()
   {
      m_sLastAccessedAt = NowIso8601 ();
      m_nAccessCount++;
   }

   // ---------------------------------------------------------------------------
   // Meta file helpers
   // ---------------------------------------------------------------------------

   void Meta_Load ()
   {
      std::string sPathname_Meta = Pathname (kASSET_EXT_META);
      std::string sPathname_Data = Pathname (kASSET_EXT_DATA);

      std::ifstream file (sPathname_Meta);
      if (file.is_open ())
      {
         nlohmann::json jMeta;
         bool bParsed = false;

         try
         {
            file >> jMeta;
            bParsed = true;
         }
         catch (...)
         {
            m_pINetwork_Impl->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Failed to parse sidecar: " + sPathname_Meta);
         }

         if (bParsed)
         {
            std::string sUrl_Meta = jMeta.value (META_KEY_URL, "");
            if (sUrl_Meta == m_sUrl  &&  std::filesystem::exists (sPathname_Data))
            {
               m_sHash              = jMeta.value (META_KEY_HASH, "");
               m_nAssetIx           = jMeta.value (META_KEY_ASSET_IX, static_cast<uint32_t> (0));
               // Data file confirmed on disk - state is READY
               m_nSizeBytes         = jMeta.value (META_KEY_SIZE_BYTES, static_cast<uint64_t> (0));
               m_sCreatedAt         = jMeta.value (META_KEY_CREATED_AT, "");
               m_nHttpStatus        = jMeta.value (META_KEY_HTTP_STATUS, static_cast<long> (0));
               m_bReset             = jMeta.value (META_KEY_RESET, false);
               m_bServedFromCache   = true;

               // Written since the request sidecar landed; a sidecar predating it
               // simply reports GET with no body, which is what it was.
               m_eVerb              = static_cast<eREQUEST_VERB> (jMeta.value (META_KEY_VERB, static_cast<int> (kREQUEST_VERB_GET)));
               m_nRequestBytes      = jMeta.value (META_KEY_REQUEST_BYTES, static_cast<uint64_t> (0));

               // A sidecar without it was written before replies expired, and
               // counts as expired.
               m_sFreshUntil        = jMeta.value (META_KEY_FRESH_UNTIL, "");

               if (jMeta.contains (META_KEY_REQ_HEADERS))
               {
                  for (auto& [sKey, sVal] : jMeta[META_KEY_REQ_HEADERS].items ())
                     m_umsReqHeaders[sKey] = sVal.get<std::string> ();
               }

               if (jMeta.contains (META_KEY_RSP_HEADERS))
               {
                  for (auto& [sKey, sVal] : jMeta[META_KEY_RSP_HEADERS].items ())
                     m_umsRspHeaders[sKey] = sVal.get<std::string> ();
               }

               if (m_nAssetIx > 0)
                  m_bState = kASSET_STATE_READY;
            }
         }
      }
   }

   void Meta_Save ()
   {
      std::string sPathname_Meta      = Pathname (kASSET_EXT_META);
      std::string sPathname_Meta_Temp = sPathname_Meta + ".temp";

      nlohmann::json jMeta;
      jMeta[META_KEY_URL]              = m_sUrl;
      jMeta[META_KEY_HASH]             = m_sHash;
      jMeta[META_KEY_ASSET_IX]         = m_nAssetIx;
      jMeta[META_KEY_SIZE_BYTES]       = m_nSizeBytes;
      jMeta[META_KEY_CREATED_AT]       = m_sCreatedAt;
      jMeta[META_KEY_LAST_ACCESSED_AT] = m_sLastAccessedAt;
      jMeta[META_KEY_ACCESS_COUNT]     = m_nAccessCount;
      jMeta[META_KEY_HTTP_STATUS]      = m_nHttpStatus;
      jMeta[META_KEY_RESET]            = m_bReset;
      jMeta[META_KEY_VERB]             = static_cast<int> (m_eVerb);
      jMeta[META_KEY_REQUEST_BYTES]    = m_nRequestBytes;
      jMeta[META_KEY_FRESH_UNTIL]      = m_sFreshUntil;

      nlohmann::json jRspHeaders = nlohmann::json::object ();
      for (auto& [sKey, sVal] : m_umsRspHeaders)
         jRspHeaders[sKey] = sVal;
      jMeta[META_KEY_RSP_HEADERS] = jRspHeaders;

      nlohmann::json jReqHeaders = nlohmann::json::object ();
      for (auto& [sKey, sVal] : m_umsReqHeaders)
         jReqHeaders[sKey] = sVal;
      jMeta[META_KEY_REQ_HEADERS] = jReqHeaders;

      std::error_code ec;
      std::filesystem::create_directories (std::filesystem::path (sPathname_Meta).parent_path (), ec);

      std::ofstream file (sPathname_Meta_Temp, std::ios::trunc);
      if (file.is_open ())
      {
         std::string sDump;
         bool bDumped = false;

         try
         {
            sDump = jMeta.dump (2);
            bDumped = true;
         }
         catch (const nlohmann::json::exception& ex)
         {
            m_pINetwork_Impl->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Meta_Save dump failed for " + m_sUrl + ": " + ex.what ());
            file.close ();
            std::filesystem::remove (sPathname_Meta_Temp, ec);
         }

         if (bDumped)
         {
            file << sDump;
            file.close ();

            std::filesystem::rename (sPathname_Meta_Temp, sPathname_Meta, ec);
            if (ec)
               m_pINetwork_Impl->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Failed to rename meta temp: " + ec.message ());
         }
      }
   }

   // ---------------------------------------------------------------------------
   // Request sidecar
   //
   // A POSTed body is half of what the inspector needs to explain a request, and
   // it must survive long past the caller. It goes to its own file beside the
   // response, and the meta records its length so a later session knows it is
   // there without stat'ing for it.
   // ---------------------------------------------------------------------------

   void Request_Save (const std::vector<uint8_t>& aBody)
   {
      m_nRequestBytes = 0;

      if (!aBody.empty ())
      {
         std::error_code ec;
         std::filesystem::create_directories (Path (), ec);

         std::ofstream file (Pathname (kASSET_EXT_REQUEST), std::ios::binary | std::ios::trunc);
         if (file.is_open ())
         {
            file.write (reinterpret_cast<const char*> (aBody.data ()), static_cast<std::streamsize> (aBody.size ()));

            m_nRequestBytes = aBody.size ();
         }
         else m_pINetwork_Impl->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Failed to write request body: " + Pathname (kASSET_EXT_REQUEST));
      }
   }

   void ReadRequestData (std::vector<uint8_t>& aData) const
   {
      aData.clear ();

      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      if (m_nRequestBytes > 0)
      {
         std::ifstream file (Pathname (kASSET_EXT_REQUEST), std::ios::binary | std::ios::ate);
         if (file.is_open ())
         {
            auto nSize = file.tellg ();
            if (nSize > 0)
            {
               aData.resize (static_cast<size_t> (nSize));
               file.seekg (0, std::ios::beg);
               file.read (reinterpret_cast<char*> (aData.data ()), nSize);
            }
         }
      }
   }

   void Meta_Reset ()
   {
      std::error_code ec;

      std::filesystem::remove (Pathname (kASSET_EXT_DATA), ec);
      std::filesystem::remove (Pathname (kASSET_EXT_META), ec);
      std::filesystem::remove (Pathname (kASSET_EXT_TEMP), ec);
      std::filesystem::remove (Pathname (kASSET_EXT_REQUEST), ec);

      ResetState ();
   }

   void ResetState ()
   {
      m_bState = kASSET_STATE_IDLE;
      m_sHash.clear ();
      m_nSizeBytes = 0;
      m_sCreatedAt.clear ();
      m_sLastAccessedAt.clear ();
      m_sFreshUntil.clear ();
      m_nAccessCount = 0;
      m_nHttpStatus = 0;
      m_dFetchQueuedTime = 0.0;
      m_dFetchStartTime = 0.0;
      m_dFetchEndTime = 0.0;
      m_bServedFromCache = false;
      m_bReset = false;
      m_nAssetIx = 0;
      m_eVerb = kREQUEST_VERB_GET;
      m_nRequestBytes = 0;
      m_sError.clear ();
      m_umsReqHeaders.clear ();
      m_umsRspHeaders.clear ();
   }

   void Evict ()
   {
      m_bState = kASSET_STATE_IDLE;
      m_nSizeBytes = 0;
      m_nHttpStatus = 0;
      m_dFetchQueuedTime = 0.0;
      m_dFetchStartTime = 0.0;
      m_dFetchEndTime = 0.0;
      m_bServedFromCache = false;
      m_umsReqHeaders.clear ();
      m_umsRspHeaders.clear ();
   }

   // ---------------------------------------------------------------------------
   // Disk path helpers
   // ---------------------------------------------------------------------------

   std::string Path () const
   {
      return std::filesystem::path (m_sPathname).parent_path ().generic_string ();
   }

   std::string Pathname (eASSET_EXT eType) const
   {
      static const char* aExt[] = { ".data", ".temp", ".meta", ".request" };

      return m_sPathname + aExt[eType];
   }

   // ---------------------------------------------------------------------------
   // Hash helpers
   // ---------------------------------------------------------------------------

   static bool ParseSriHash (const std::string& sSri, std::string& sAlgo, std::string& sDigest)
   {
      bool bResult = false;

      auto nDash = sSri.find ('-');
      if (nDash != std::string::npos  &&  nDash > 0  &&  nDash < sSri.size () - 1)
      {
         sAlgo   = sSri.substr (0, nDash);
         sDigest = sSri.substr (nDash + 1);
         bResult = (sAlgo == "sha256"  ||  sAlgo == "sha384"  ||  sAlgo == "sha512");
      }

      return bResult;
   }

   static const EVP_MD* GetEvpMd (const std::string& sAlgo)
   {
      const EVP_MD* pMd = nullptr;
      if (sAlgo == "sha256")
         pMd = EVP_sha256 ();
      else if (sAlgo == "sha384")
         pMd = EVP_sha384 ();
      else if (sAlgo == "sha512")
         pMd = EVP_sha512 ();

      return pMd;
   }

   static std::string ComputeFileHash (const std::string& sFilePath, const std::string& sAlgo)
   {
      std::string sResult;

      const EVP_MD* pMd = GetEvpMd (sAlgo);
      if (pMd)
      {
         std::ifstream file (sFilePath, std::ios::binary);
         if (file.is_open ())
         {
            EVP_MD_CTX* pCtx = EVP_MD_CTX_new ();
            if (pCtx)
            {
               EVP_DigestInit_ex (pCtx, pMd, nullptr);

               char aBuffer[8192];
               while (file.read (aBuffer, sizeof (aBuffer))  ||  file.gcount () > 0)
               {
                  EVP_DigestUpdate (pCtx, aBuffer, static_cast<size_t> (file.gcount ()));
                  if (file.eof ())
                     break;
               }

               unsigned char aDigest[EVP_MAX_MD_SIZE];
               unsigned int nDigestLen = 0;
               EVP_DigestFinal_ex (pCtx, aDigest, &nDigestLen);
               EVP_MD_CTX_free (pCtx);

               std::string sHex;
               sHex.reserve (nDigestLen * 2);
               for (unsigned int i = 0; i < nDigestLen; i++)
               {
                  char szByte[3];
                  std::sprintf (szByte, "%02x", aDigest[i]);
                  sHex += szByte;
               }

               sResult = sHex;
            }
         }
      }

      return sResult;
   }

   // ---------------------------------------------------------------------------
   // Lifecycle
   // ---------------------------------------------------------------------------

   void Open (FILE* pFile)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      if (m_nCount_Open == 0)
      {
         std::error_code ec;
         std::filesystem::create_directories (Path (), ec);
      }

      m_apFile.push_back (pFile);

      m_nCount_Open++;
   }

   uint32_t Close (FILE* pFile)
   {
      // if pFile == nullptr, the fetch thread is releasing its implicit lock

      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      m_nCount_Open--;

      if (pFile)
      {
         auto it = std::find (m_apFile.begin (), m_apFile.end (), pFile);
         if (it != m_apFile.end ())
            m_apFile.erase (it);

         auto itNotify = std::find (m_apFile_Notify.begin (), m_apFile_Notify.end (), pFile);
         if (itNotify != m_apFile_Notify.end ())
            m_apFile_Notify.erase (itNotify);
      }

      return m_nCount_Open;
   }

   uint32_t Count_Open () const
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      return m_nCount_Open;
   }

   // Whether what is cached may answer this caller. An error answers only the
   // request that got it. Bytes that match a hash never go stale.
   bool IsReusable (FILE* pFile) const
   {
      bool bError = (m_nHttpStatus != 0  &&  (m_nHttpStatus < 200  ||  m_nHttpStatus >= 300));
      bool bFresh = !pFile->Request ().bExpire  ||  !pFile->OpenHash ().empty ()  ||  m_sFreshUntil > NowIso8601 ();

      return !bError  &&  bFresh;
   }

   bool Attach (FILE* pFile, bool bFetch_Allowed, const std::string& sStaleAt)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      bool bResult = false;

      if (pFile->AssetIx () == 0  ||  pFile->AssetIx () == m_nAssetIx)
      {
         m_nCount_Attach++;

         if (m_nCount_Attach == 1  &&  m_bState == kASSET_STATE_IDLE)
            Meta_Load ();

         std::string sHash         = pFile->OpenHash ();
         bool        bCacheEnabled = pFile->CacheEnabled ();

         // A caller that may not fetch is looking at what arrived, expired or not.
         bool        bStale        = m_bState == kASSET_STATE_READY  &&  (m_sCreatedAt < sStaleAt  ||  (bFetch_Allowed  &&  !IsReusable (pFile)));

         bool bFetch  = false;
         bool bReady  = false;
         bool bFailed = false;

         eASSET_STATE bState = m_bState;

         if (bState == kASSET_STATE_READY  &&  bStale)
         {
            // Cached but stale per reset, expired, or an error - discard and re-fetch
            Meta_Reset ();
            bFetch = true;
         }
         else if (bState == kASSET_STATE_READY  &&  !sHash.empty ()  &&  m_sHash.empty ())
         {
            // Cached without hash - caller now requires integrity verification
            if (VerifyHash (Pathname (kASSET_EXT_DATA), sHash))
            {
               m_sHash = sHash;
               TouchAccess ();
               m_bServedFromCache = true;
               bReady  = true;
            }
            else
            {
               // Hash mismatch - cached data is stale or corrupt, re-fetch
               m_sHash = sHash;
               bFetch = true;
            }
         }
         else if (bState != kASSET_STATE_FETCHING  &&  !sHash.empty ()  &&  !m_sHash.empty ()  &&  m_sHash != sHash)
         {
            // Caller's hash differs from the asset's - content has been revised, re-fetch
            m_sHash = sHash;
            bFetch = true;
         }
         else if (bState == kASSET_STATE_READY  &&  !bCacheEnabled)
         {
            // Cached but caller has caching disabled - force a fresh fetch
            m_bServedFromCache = false;
            bFetch = true;
         }
         else if (bState == kASSET_STATE_READY)
         {
            // Cached and valid - serve from disk
            TouchAccess ();
            m_bServedFromCache = true;
            bReady  = true;
         }
         else if (bState == kASSET_STATE_FAILED)
         {
            // Previous fetch failed - propagate the failure to this caller
            bFailed = true;
         }
         else if (bState == kASSET_STATE_IDLE)
         {
            // Never fetched - first request for this URL
            if (!sHash.empty ())
               m_sHash = sHash;

            bFetch = true;
         }
         // TODO: second attach with a different hash triggers re-fetch, which will
         // notify the first file again with OnFileReady - need to decide whether
         // to suppress re-notification or version-gate callbacks.

         else if (bState == kASSET_STATE_FETCHING)
         {
            // Already in flight - this caller will be notified when it completes
         }

         if (bFetch  &&  bFetch_Allowed  &&  m_nAssetIx == 0)
            m_nAssetIx = m_pINetwork_Impl->Asset_Index ();

         pFile->SnapshotInitial ();

         if (bFetch  &&  bFetch_Allowed)
         {
            if (m_pAsset_Fetch)
            {
               m_pAsset_Fetch->Cancel ();
               m_pAsset_Fetch = nullptr;
            }

            m_bState = kASSET_STATE_FETCHING;
            m_dFetchStartTime = m_pINetwork_Impl->SecondsSinceEpoch ();
            pFile->SnapshotProgress ();

            m_nCount_Open++;
            m_nCount_Attach++;

            // The attaching file brings the verb, headers, body, timeout, and
            // size cap. insert leaves a caller-supplied User-Agent alone.
            REQUEST Request = pFile->Request ();

            Request.umsHeader.insert ({ "User-Agent", "Sneeze/1.0 (Windows NT 10.0; Win64; x64)" });
         // Request.umsHeader.insert ({ "Accept-Encoding", "gzip, deflate, br, zstd" });

            m_eVerb = Request.eVerb;

            Request_Save (Request.aBody);

            auto* pJob = new ASSET_FETCH (m_pAsset, m_sUrl, Pathname (kASSET_EXT_TEMP), Pathname (kASSET_EXT_DATA), m_sHash, Request);

            pJob->Local_Scope (LOCAL_SCOPE::Share (pFile->Local_Scope ()));

            m_pAsset_Fetch = pJob;
            m_pINetwork_Impl->Queue_Post_Fetch (pJob);
         }
         else if (bReady  ||  bFailed)
         {
            // Stay READY or FAILED. The notify job delivers this file after
            // File_Open returns; other files already heard the result.
            m_apFile_Notify.push_back (pFile);

            if (m_pAsset_Notify == nullptr)
            {
               m_nCount_Open++;
               m_nCount_Attach++;

               auto* pJob = new ASSET_FETCH (m_pAsset, bState);

               m_pAsset_Notify = pJob;
               m_pINetwork_Impl->Queue_Post_Fetch (pJob);
            }
         }

         bResult = true;
      }
      else
      {
         // Asset index mismatch - caller holds a stale version, reject the attach
      }

      return bResult;
   }

   void Detach (FILE* pFile)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      m_nCount_Attach--;

      if (m_nCount_Attach == 0)
      {
         if (m_bState == kASSET_STATE_READY)
            m_bMeta_Dirty = true;
         else if (m_bState == kASSET_STATE_FAILED)
         {
            Meta_Reset ();
            Evict ();
         }
         else if (m_bState != kASSET_STATE_FETCHING)
            Evict ();
      }
   }

   void Reset ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      if (m_bState == kASSET_STATE_READY)
      {
         m_bReset = true;

         Meta_Save ();
         m_bMeta_Dirty = false;
      }
      else Meta_Reset ();
   }

   // Drop a cached GET that is not being fetched, so the next open fetches it.
   // Closed files stay on m_apFile as history, so they do not count. A fetch
   // in flight is left as it is.
   bool Expire ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      bool bExpired = (m_bState != kASSET_STATE_FETCHING);

      if (bExpired)
         Meta_Reset ();

      return bExpired;
   }

   // ---------------------------------------------------------------------------
   // Fetch
   // ---------------------------------------------------------------------------

   void Fetch_Complete (const FETCH_RESULT& Fetch_Result, eASSET_STATE bState)
   {
      std::vector<FILE*> apPin;
      std::vector<FILE*> apDelete;

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

         if (bState == kASSET_STATE_FETCHING)
         {
            m_dFetchEndTime   = m_pINetwork_Impl->SecondsSinceEpoch ();
            m_nHttpStatus     = Fetch_Result.nHttpStatus;
            m_sRemoteAddress  = Fetch_Result.sRemoteAddress;
            m_sError          = Fetch_Result.sError;
            m_umsReqHeaders   = Fetch_Result.mapReqHeaders;
            m_umsRspHeaders   = Fetch_Result.mapRspHeaders;

            if (Fetch_Result.bSuccess)
            {
               m_nSizeBytes      = Fetch_Result.nSizeBytes;
               m_sCreatedAt      = NowIso8601 ();
               m_sLastAccessedAt = m_sCreatedAt;
               m_sFreshUntil     = Fresh_Until (Fetch_Result);

               bState = kASSET_STATE_READY;
            }
            else bState = kASSET_STATE_FAILED;
         }

         m_bState = bState;
         m_apFile_Notify.clear ();

         // Copy and pin before any listener runs. A callback may close the
         // cache, and the deferred Close below runs after this lock drops.
         // A file closed on an earlier fetch keeps the reply it got.
         for (auto* pFile : m_apFile)
         {
            if (!pFile->IsPending_Close ()  ||  pFile->AssetIx () == 0  ||  pFile->AssetIx () == m_nAssetIx)
               apPin.push_back (pFile);
         }

         for (auto* pFile : apPin)
            pFile->Retain ();

         for (auto* pFile : apPin)
         {
            pFile->Guard (true); // the guard defers closure and deletion of a file in the middle of processing a fetch completion

            pFile->SnapshotFinal ();
            pFile->Notify_Changed ();

            IFILE* pListener = pFile->Listener ();
            if (pListener)
            {
               if (m_bState == kASSET_STATE_READY)
                  pListener->OnFileReady (pFile);
               else pListener->OnFileFailed (pFile);
            }

            if (!pFile->Guard (false))
               apDelete.push_back (pFile);
         }

         m_pAsset_Fetch = nullptr;
      }

      for (auto* pFile : apDelete)
         pFile->Close ();

      Detach (nullptr);
      m_pINetwork_Impl->Asset_Close (nullptr, m_pAsset);

      for (auto* pFile : apPin)
         pFile->Release ();
   }

   // Cache-hit delivery. The asset stays READY or FAILED, and only the files
   // that attached since the last delivery are told.
   void Fetch_Notify ()
   {
      std::vector<FILE*> apNotify;
      std::vector<FILE*> apPin;
      std::vector<FILE*> apDelete;

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

         while (!m_apFile_Notify.empty ())
         {
            apNotify.swap (m_apFile_Notify);

            for (FILE* pFile : apNotify)
            {
               if (std::find (m_apFile.begin (), m_apFile.end (), pFile) != m_apFile.end ()  &&  (m_bState == kASSET_STATE_READY  ||  m_bState == kASSET_STATE_FAILED))
               {
                  // Pinned for the same reason as in Fetch_Complete: the
                  // deferred Close below runs after this lock drops.
                  pFile->Retain ();
                  apPin.push_back (pFile);

                  pFile->Guard (true);

                  pFile->SnapshotFinal ();
                  pFile->Notify_Changed ();

                  IFILE* pListener = pFile->Listener ();
                  if (pListener)
                  {
                     if (m_bState == kASSET_STATE_READY)
                        pListener->OnFileReady (pFile);
                     else
                        pListener->OnFileFailed (pFile);
                  }

                  if (!pFile->Guard (false))
                     apDelete.push_back (pFile);
               }
            }

            apNotify.clear ();
         }

         m_pAsset_Notify = nullptr;
      }

      for (FILE* pFile : apDelete)
         pFile->Close ();

      Detach (nullptr);
      m_pINetwork_Impl->Asset_Close (nullptr, m_pAsset);

      for (FILE* pFile : apPin)
         pFile->Release ();
   }

   // ---------------------------------------------------------------------------
   // Data access
   // ---------------------------------------------------------------------------

   void ReadData (std::vector<uint8_t>& aData) const
   {
      aData.clear ();

      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      if (m_bState == kASSET_STATE_READY)
      {
         std::ifstream file (Pathname (kASSET_EXT_DATA), std::ios::binary | std::ios::ate);
         if (file.is_open ())
         {
            auto nSize = file.tellg ();
            if (nSize > 0)
            {
               aData.resize (static_cast<size_t> (nSize));
               file.seekg (0, std::ios::beg);
               file.read (reinterpret_cast<char*> (aData.data ()), nSize);
            }
         }
      }
   }

   std::string RspHeader (const std::string& sName) const
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxAsset);

      std::string sResult;

      auto it = m_umsRspHeaders.find (sName);
      if (it != m_umsRspHeaders.end ())
         sResult = it->second;

      return sResult;
   }

   // ---------------------------------------------------------------------------
   // Hash verification
   // ---------------------------------------------------------------------------

   bool VerifyHash (const std::string& sFilePath, const std::string& sHash) const
   {
      bool bResult = true;

      if (!sHash.empty ())
      {
         bResult = false;
         std::string sAlgo, sExpected;
         if (ParseSriHash (sHash, sAlgo, sExpected))
         {
            std::string sActual = ComputeFileHash (sFilePath, sAlgo);
            bResult = (sActual == sExpected);
         }
      }

      return bResult;
   }

public:
   ASSET*                        m_pAsset;
   INETWORK_IMPL*                m_pINetwork_Impl;
   std::string                   m_sUrl;
   std::string                   m_sHash;
   std::string                   m_sPathname;
   eASSET_STATE                  m_bState;

   uint64_t                      m_nSizeBytes;
   std::string                   m_sCreatedAt;
   std::string                   m_sLastAccessedAt;
   std::string                   m_sFreshUntil;
   uint32_t                      m_nAccessCount;
   uint32_t                      m_nAssetIx;

   eREQUEST_VERB                 m_eVerb;
   uint64_t                      m_nRequestBytes;

   long                          m_nHttpStatus;
   double                        m_dFetchQueuedTime;
   double                        m_dFetchStartTime;
   double                        m_dFetchEndTime;
   bool                          m_bServedFromCache;
   bool                          m_bReset;
   uint32_t                      m_nCount_Open;
   uint32_t                      m_nCount_Attach;
   bool                          m_bMeta_Dirty;

   std::string                   m_sRemoteAddress;
   std::string                   m_sError;

   IJOB*                         m_pAsset_Fetch;
   IJOB*                         m_pAsset_Notify;

   std::vector<FILE*>            m_apFile;
   std::vector<FILE*>            m_apFile_Notify;

   mutable std::recursive_mutex  m_mxAsset;

   std::unordered_map<std::string, std::string> m_umsRspHeaders;
   std::unordered_map<std::string, std::string> m_umsReqHeaders;
};

// ---------------------------------------------------------------------------
// ASSET
// ---------------------------------------------------------------------------

ASSET::ASSET (INETWORK_IMPL* pINetwork_Impl, const std::string& sUrl, const std::string& sPathname) :
   m_pImpl (new Impl (this, pINetwork_Impl, sUrl, sPathname))
{
}

ASSET::~ASSET ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void        ASSET::Open          (FILE* pFile)                                                   {        m_pImpl->Open   (pFile); }
uint32_t    ASSET::Close         (FILE* pFile)                                                   { return m_pImpl->Close  (pFile); }
uint32_t    ASSET::Count_Open    () const                                                        { return m_pImpl->Count_Open (); }
bool        ASSET::Attach        (FILE* pFile, bool bFetch_Allowed, const std::string& sStaleAt) { return m_pImpl->Attach (pFile, bFetch_Allowed, sStaleAt); }
void        ASSET::Detach        (FILE* pFile)                                                   {        m_pImpl->Detach (pFile); }
void        ASSET::Reset         ()                                                              {        m_pImpl->Reset  (); }
bool        ASSET::Expire        ()                                                              { return m_pImpl->Expire (); }

std::unique_lock<std::recursive_mutex> ASSET::Lock () { return std::unique_lock<std::recursive_mutex> (m_pImpl->m_mxAsset); }

// ---------------------------------------------------------------------------
// Fetch
// ---------------------------------------------------------------------------

void        ASSET::Fetch_Complete (const FETCH_RESULT& Fetch_Result, eASSET_STATE bState) { m_pImpl->Fetch_Complete (Fetch_Result, bState); }
void        ASSET::Fetch_Notify   ()                                                      {        m_pImpl->Fetch_Notify (); }

// ---------------------------------------------------------------------------
// Data access
// ---------------------------------------------------------------------------

void        ASSET::ReadData        (std::vector<uint8_t>& aData) const      {        m_pImpl->ReadData        (aData); }
void        ASSET::ReadRequestData (std::vector<uint8_t>& aData) const      {        m_pImpl->ReadRequestData (aData); }
std::string ASSET::RspHeader       (const std::string& sName) const         { return m_pImpl->RspHeader       (sName); }

// ---------------------------------------------------------------------------
// Hash verification
// ---------------------------------------------------------------------------

bool        ASSET::VerifyHash    (const std::string& sFilePath, const std::string& sHash) const { return m_pImpl->VerifyHash (sFilePath, sHash); }

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

eASSET_STATE         ASSET::State ()                        const { return m_pImpl->m_bState;            }
bool                 ASSET::IsReset ()                      const { return m_pImpl->m_bReset;            }
size_t               ASSET::File_Count ()                   const { return m_pImpl->m_apFile.size ();    }
const std::string&   ASSET::Url ()                          const { return m_pImpl->m_sUrl;              }
uint64_t             ASSET::SizeBytes ()                    const { return m_pImpl->m_nSizeBytes;        }
std::string          ASSET::CreatedTime ()                  const { return m_pImpl->m_sCreatedAt;        }
std::string          ASSET::LastAccessTime ()               const { return m_pImpl->m_sLastAccessedAt;   }
uint32_t             ASSET::AccessCount ()                  const { return m_pImpl->m_nAccessCount;      }
uint32_t             ASSET::AssetIx ()                      const { return m_pImpl->m_nAssetIx;          }
const std::string&   ASSET::Hash ()                         const { return m_pImpl->m_sHash;             }
bool                 ASSET::IsHashed ()                     const { return !m_pImpl->m_sHash.empty ();   }
std::string          ASSET::Path ()                         const { return m_pImpl->Path ();             }
const std::string&   ASSET::Pathname ()                     const { return m_pImpl->m_sPathname;         }
std::string          ASSET::Pathname (eASSET_EXT eType)     const { return m_pImpl->Pathname (eType);    }
std::string          ASSET::DiskPath ()                     const { return m_pImpl->Pathname (kASSET_EXT_DATA); }
long                 ASSET::HttpStatus ()                   const { return m_pImpl->m_nHttpStatus;       }
double               ASSET::FetchStartTime ()               const { return m_pImpl->m_dFetchStartTime;   }
double               ASSET::FetchEndTime ()                 const { return m_pImpl->m_dFetchEndTime;     }
double               ASSET::FetchDuration ()                const { return m_pImpl->m_dFetchEndTime - m_pImpl->m_dFetchStartTime; }
double               ASSET::FetchQueuedTime ()              const { return m_pImpl->m_dFetchQueuedTime;  }
double               ASSET::QueueDuration ()                const { return m_pImpl->m_dFetchStartTime - m_pImpl->m_dFetchQueuedTime; }
bool                 ASSET::IsServedFromCache ()            const { return m_pImpl->m_bServedFromCache;  }
eREQUEST_VERB        ASSET::Verb ()                         const { return m_pImpl->m_eVerb;             }
uint64_t             ASSET::RequestBytes ()                 const { return m_pImpl->m_nRequestBytes;     }
const std::string&   ASSET::RemoteAddress ()                const { return m_pImpl->m_sRemoteAddress;    }
const std::string&   ASSET::Error ()                        const { return m_pImpl->m_sError;            }

const std::unordered_map<std::string, std::string>&   ASSET::RspHeaders ()      const { return m_pImpl->m_umsRspHeaders; }
const std::unordered_map<std::string, std::string>&   ASSET::ReqHeaders ()      const { return m_pImpl->m_umsReqHeaders; }
