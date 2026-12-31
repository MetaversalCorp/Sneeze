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

#include <openssl/sha.h>
#include "Network.h"
#include "LocalFile.h"

using namespace SNEEZE;

static std::string HashKey (const std::string& sSeed)
{
   unsigned char aDigest[SHA_DIGEST_LENGTH];

   SHA1 (reinterpret_cast<const unsigned char*> (sSeed.data ()), sSeed.size (), aDigest);

   static const int kTRUNCATED_BYTES = 12;
   char szHex[kTRUNCATED_BYTES * 2 + 1];
   for (int i = 0; i < kTRUNCATED_BYTES; i++)
      std::sprintf (szHex + i * 2, "%02x", aDigest[i]);
   szHex[kTRUNCATED_BYTES * 2] = '\0';

   return std::string (szHex);
}

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------

class SNEEZE::FILE::Impl
{
public:
   Impl (FILE* pFile, ICACHE_IMPL* pICache_Impl, uint32_t nFileIx, const std::string& sUrl, const std::string& sHash, bool bCacheEnabled, const REQUEST& Request, const LOCAL_SCOPE* pLocal_Scope) :
      m_pFile            (pFile),
      m_pICache_Impl     (pICache_Impl),
      m_pINetwork_Impl   (pICache_Impl->Network_Impl ()),
      m_nFileIx          (nFileIx),
      m_sUrl             (sUrl),
      m_sOpenHash        (sHash),
      m_bCacheEnabled    (bCacheEnabled),
      m_Request          (Request),
      m_bLocal           (LOCAL_SCOPE::IsFile (sUrl)),
      m_pLocal_Scope     (LOCAL_SCOPE::Share (pLocal_Scope)),
      m_sDiskKey         (ComputeDiskKey (sUrl, Request.eVerb, (Request.eVerb == kREQUEST_VERB_GET  &&  !LOCAL_SCOPE::IsFile (sUrl)) ? 0 : pICache_Impl->Asset_Index (), LOCAL_SCOPE::IsFile (sUrl))),
      m_pAsset           (nullptr),
      m_pListener        (nullptr),
      m_nCount_Attach    (0),
      m_nAssetIx         (0),
      m_bState           (kASSET_STATE_IDLE),
      m_nSizeBytes       (0),
      m_nHttpStatus      (0),
      m_dFetchQueuedTime (0.0),
      m_dFetchStartTime  (0.0),
      m_dFetchEndTime    (0.0),
      m_bServedFromCache (false),
      m_bPending_Clear   (false),
      m_bPending_Close   (false),
      m_bGuarded         (false),
      m_nRef             (1)
   {
   }

   ~Impl ()
   {
      while (m_nCount_Attach > 0)
         Detach ();

      // Straight to the network, not through the cache: a fetch completion can
      // hold the last reference, and the cache may be gone by the time it drops.
      if (m_pAsset)
      {
         m_pINetwork_Impl->Asset_Close (m_pFile, m_pAsset);

         m_pAsset = nullptr;
      }
   }

   // ---------------------------------------------------------------------------
   // Lifecycle
   // ---------------------------------------------------------------------------

   bool Initialize (IFILE* pListener)
   {
      bool bClear = false;

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxFile);

         if ((m_pAsset = m_pICache_Impl->Asset_Open (m_pFile)) != nullptr)
         {
            m_pListener = pListener;

            if (m_pListener)
               Attach (true);

            bClear = !m_pICache_Impl->Host ()->OnNetworkFileCreated (m_pFile);
         }
      }

      if (bClear)
         m_pICache_Impl->File_Clear (m_pFile);

      return (m_pAsset != nullptr);
   }

   bool Attach (bool bFetch)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxFile);

      bool bResult = m_pAsset->Attach (m_pFile, bFetch, m_pICache_Impl->Reset_Stale ());

      if (bResult)
         m_nCount_Attach++;

      return bResult;
   }

   void Detach ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxFile);

      if (m_nCount_Attach > 0)
      {
         m_pAsset->Detach (m_pFile);
         m_nCount_Attach--;
      }
   }

   void Clear ()
   {
      m_pICache_Impl->File_Clear (m_pFile);
   }

   void Close ()
   {
      m_pICache_Impl->File_Close (m_pFile);
   }

   void Retain ()
   {
      std::unique_lock<std::recursive_mutex> guard;

      if (m_pAsset)
         guard = m_pAsset->Lock ();
      else
         guard = std::unique_lock<std::recursive_mutex> (m_mxFile);

      m_nRef++;
   }

   void Release ()
   {
      bool bDelete = false;
      FILE* pFile = m_pFile;

      {
         std::unique_lock<std::recursive_mutex> guard;

         if (m_pAsset)
            guard = m_pAsset->Lock ();
         else
            guard = std::unique_lock<std::recursive_mutex> (m_mxFile);

         if (m_nRef > 0)
            m_nRef--;

         bDelete = (m_nRef == 0);
      }

      if (bDelete)
         delete pFile;
   }

   bool Close_Guarded ()
   {
      bool bDelete = false;

      std::unique_lock<std::recursive_mutex> guardAsset;

      // Acquire the asset lock. A cross-thread close BLOCKS here until any
      // in-flight Fetch_Complete on this asset releases m_mxAsset (i.e. the
      // listener callback has returned) -- so the listener is never freed
      // mid-callback. A same-thread re-entrant self-close (from inside
      // OnFileReady) re-enters the recursive mutex immediately and sees the
      // guard still armed, so it defers exactly as before.
      if (m_pAsset)
         guardAsset = m_pAsset->Lock ();

      if (!m_bGuarded.exchange (false))
      {
         if (Pending_Close ())
            bDelete = m_bPending_Clear;
      }

      return bDelete;
   }

   void Reset ()
   {
      m_pICache_Impl->File_Reset (m_pFile);
   }

   // ---------------------------------------------------------------------------
   // Pending flags (one-way gates)
   // ---------------------------------------------------------------------------

   bool Pending_Clear ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxFile);

      bool bChanged = false;

      if (!m_bPending_Clear)
      {
         m_bPending_Clear = true;

         m_pICache_Impl->Host ()->OnNetworkFileDeleted (m_pFile);

         bChanged = true;
      }

      return bChanged;
   }

   bool Pending_Close ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxFile);

      bool bChanged = false;

      if (!m_bPending_Close)
      {
         m_bPending_Close = true;

         Detach ();

         m_pListener = nullptr;

         bChanged = true;
      }

      return bChanged;
   }

   // ---------------------------------------------------------------------------
   // Notifications
   // ---------------------------------------------------------------------------

   void Notify_Changed ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxFile);

      if (!m_bPending_Clear)
         m_pICache_Impl->Host ()->OnNetworkFileChanged (m_pFile);
   }

   // ---------------------------------------------------------------------------
   // Snapshots
   // ---------------------------------------------------------------------------

   void SnapshotInitial ()
   {
      m_nAssetIx = m_pAsset->AssetIx ();
   }

   void SnapshotProgress ()
   {
      m_bState           = m_pAsset->State ();
      m_dFetchQueuedTime = m_pAsset->FetchQueuedTime ();
      m_dFetchStartTime  = m_pAsset->FetchStartTime ();
   }

   void SnapshotFinal ()
   {
      m_bState           = m_pAsset->State ();
      m_sHash            = m_pAsset->Hash ();
      m_sContentType     = m_pAsset->RspHeader ("content-type");
      m_sError           = m_pAsset->Error ();
      m_nSizeBytes       = m_pAsset->SizeBytes ();
      m_nHttpStatus      = m_pAsset->HttpStatus ();
      m_dFetchQueuedTime = m_pAsset->FetchQueuedTime ();
      m_dFetchStartTime  = m_pAsset->FetchStartTime ();
      m_dFetchEndTime    = m_pAsset->FetchEndTime ();
      m_bServedFromCache = m_pAsset->IsServedFromCache ();
   }

   // ---------------------------------------------------------------------------
   // Path helpers
   // ---------------------------------------------------------------------------

   // A cacheable GET keys on its URL alone, which is what lets two callers
   // share one asset and one in-flight fetch. Any other verb folds the verb and
   // a monotonic index into the key instead, so two POSTs to the same URL are
   // two independent fetches holding two independent responses. The uniquifier
   // never touches the URL curl sends. A local file is keyed the same way, so
   // every open reads it afresh and no two opens share an asset.

   static std::string ComputeDiskKey (const std::string& sUrl, eREQUEST_VERB eVerb, uint32_t nUnique, bool bLocal)
   {
      std::string sSeed = sUrl;

      if (eVerb != kREQUEST_VERB_GET  ||  bLocal)
         sSeed += "\n" + std::to_string (static_cast<int> (eVerb)) + "\n" + std::to_string (nUnique);

      return HashKey (sSeed);
   }

   std::string Path () const
   {
      std::string sRoot = IsCacheable () ? m_pICache_Impl->Path () : m_pICache_Impl->Path_Transitory ();

      return (std::filesystem::path (sRoot) / m_sDiskKey.substr (0, 2)).generic_string ();
   }

   bool IsCacheable () const
   {
      return m_Request.eVerb == kREQUEST_VERB_GET  &&  !m_bLocal;
   }

   std::string Filename (const std::string& sExt) const
   {
      std::string sName = m_sDiskKey.substr (2);

      if (!sExt.empty ())
         sName += "." + sExt;

      return sName;
   }

   std::string Pathname (const std::string& sExt) const
   {
      return (std::filesystem::path (Path ()) / Filename (sExt)).generic_string ();
   }

public:
   FILE*                          m_pFile;
   ICACHE_IMPL*                   m_pICache_Impl;
   INETWORK_IMPL*                 m_pINetwork_Impl;
   ASSET*                         m_pAsset;
   IFILE*                         m_pListener;
   uint32_t                       m_nCount_Attach;
   std::recursive_mutex           m_mxFile;

   std::string                    m_sDiskKey;
   std::string                    m_sUrl;
   std::string                    m_sOpenHash;
   REQUEST                        m_Request;
   uint32_t                       m_nFileIx;
   uint32_t                       m_nAssetIx;
   bool                           m_bCacheEnabled;
   bool                           m_bLocal;
   std::shared_ptr<const LOCAL_SCOPE> m_pLocal_Scope;

   eASSET_STATE                   m_bState;
   double                         m_dFetchQueuedTime;
   double                         m_dFetchStartTime;

   std::string                    m_sHash;
   std::string                    m_sContentType;
   std::string                    m_sError;
   uint64_t                       m_nSizeBytes;
   long                           m_nHttpStatus;
   double                         m_dFetchEndTime;
   bool                           m_bServedFromCache;

   bool                           m_bPending_Clear;
   bool                           m_bPending_Close;
   std::atomic<bool>              m_bGuarded;

   // Cache owns the first reference. Touched only while m_mxAsset (or
   // m_mxFile, before an asset is attached) is held.
   int                            m_nRef;
};

// ---------------------------------------------------------------------------
// Constructor / Destructor
// ---------------------------------------------------------------------------

std::string SNEEZE::FILE::DiskKey (const std::string& sUrl)
{
   return HashKey (sUrl);
}

SNEEZE::FILE::FILE (ICACHE_IMPL* pICache_Impl, uint32_t nFileIx, const std::string& sUrl, const std::string& sHash, bool bCacheEnabled, const REQUEST& Request, const LOCAL_SCOPE* pLocal_Scope) :
   m_pImpl (new Impl (this, pICache_Impl, nFileIx, sUrl, sHash, bCacheEnabled, Request, pLocal_Scope))
{
}

bool SNEEZE::FILE::Initialize (IFILE* pListener)
{
   return m_pImpl->Initialize (pListener);
}

SNEEZE::FILE::~FILE ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Attach / Detach / Close
// ---------------------------------------------------------------------------

bool SNEEZE::FILE::Attach        ()                              { return m_pImpl->Attach           (false); }
void SNEEZE::FILE::Detach        ()                              {        m_pImpl->Detach           (); }

bool SNEEZE::FILE::Guard         (bool bValue)                   { return m_pImpl->m_bGuarded.exchange (bValue); }
void SNEEZE::FILE::Retain        ()                              {        m_pImpl->Retain           (); }
void SNEEZE::FILE::Release       ()                              {        m_pImpl->Release          (); }
void SNEEZE::FILE::Clear         ()                              {        m_pImpl->Clear            (); }
void SNEEZE::FILE::Close         ()                              {        m_pImpl->Close            (); }
bool SNEEZE::FILE::Close_Guarded ()                              { return m_pImpl->Close_Guarded    (); }
void SNEEZE::FILE::Reset         ()                              {        m_pImpl->Reset            (); }

bool SNEEZE::FILE::Pending_Clear ()                              { return m_pImpl->Pending_Clear    (); }
bool SNEEZE::FILE::Pending_Close ()                              { return m_pImpl->Pending_Close    (); }
void SNEEZE::FILE::Pending_Reset ()                              {        m_pImpl->m_pAsset->Reset  (); }

// ---------------------------------------------------------------------------
// Notify - host callbacks
// ---------------------------------------------------------------------------

void SNEEZE::FILE::Notify_Changed   ()                           {        m_pImpl->Notify_Changed (); }

// ---------------------------------------------------------------------------
// Snapshot - copies display fields from the attached ASSET
// ---------------------------------------------------------------------------

void SNEEZE::FILE::SnapshotInitial  () { m_pImpl->SnapshotInitial (); }
void SNEEZE::FILE::SnapshotProgress () { m_pImpl->SnapshotProgress (); }
void SNEEZE::FILE::SnapshotFinal    () { m_pImpl->SnapshotFinal (); }

// ---------------------------------------------------------------------------
// ASSET-dependent accessors (require attached ASSET)
// ---------------------------------------------------------------------------

//std::string                                       SNEEZE::FILE::Header            (const std::string& sName) const { return m_pImpl->m_pAsset->Header (sName); }
void                                                SNEEZE::FILE::ReadData          (std::vector<uint8_t>& aData) const { return m_pImpl->m_pAsset->ReadData (aData); }
void                                                SNEEZE::FILE::ReadRequestData   (std::vector<uint8_t>& aData) const { return m_pImpl->m_pAsset->ReadRequestData (aData); }

std::string                                         SNEEZE::FILE::DiskPath          () const { return m_pImpl->m_pAsset->DiskPath (); }
std::string                                         SNEEZE::FILE::CreatedTime       () const { return m_pImpl->m_pAsset->CreatedTime (); }
std::string                                         SNEEZE::FILE::LastAccessTime    () const { return m_pImpl->m_pAsset->LastAccessTime (); }
uint32_t                                            SNEEZE::FILE::AccessCount       () const { return m_pImpl->m_pAsset->AccessCount (); }
const std::unordered_map<std::string, std::string>& SNEEZE::FILE::RspHeaders        () const { return m_pImpl->m_pAsset->RspHeaders (); }
const std::unordered_map<std::string, std::string>& SNEEZE::FILE::ReqHeaders        () const { return m_pImpl->m_pAsset->ReqHeaders (); }
std::string                                         SNEEZE::FILE::ContainerName     () const { return m_pImpl->m_pICache_Impl->Container ()->Identity ()->DisplayName (); }
eASSET_STATE                                        SNEEZE::FILE::State             () const { return m_pImpl->m_bState; }
bool                                                SNEEZE::FILE::IsReady           () const { return m_pImpl->m_bState == kASSET_STATE_READY; }
std::string                                         SNEEZE::FILE::Url               () const { return m_pImpl->m_sUrl; }
std::string                                         SNEEZE::FILE::Hash              () const { return m_pImpl->m_sHash; }
bool                                                SNEEZE::FILE::IsHashed          () const { return !m_pImpl->m_sHash.empty (); }
uint32_t                                            SNEEZE::FILE::FileIx            () const { return m_pImpl->m_nFileIx; }
uint32_t                                            SNEEZE::FILE::AssetIx           () const { return m_pImpl->m_nAssetIx; }
long                                                SNEEZE::FILE::HttpStatus        () const { return m_pImpl->m_nHttpStatus; }
double                                              SNEEZE::FILE::FetchQueuedTime   () const { return m_pImpl->m_dFetchQueuedTime; }
double                                              SNEEZE::FILE::FetchStartTime    () const { return m_pImpl->m_dFetchStartTime; }
double                                              SNEEZE::FILE::FetchEndTime      () const { return m_pImpl->m_dFetchEndTime; }
double                                              SNEEZE::FILE::FetchDuration     () const { return m_pImpl->m_dFetchEndTime - m_pImpl->m_dFetchStartTime; }
bool                                                SNEEZE::FILE::IsServedFromCache () const { return m_pImpl->m_bServedFromCache; }
std::string                                         SNEEZE::FILE::ContentType       () const { return m_pImpl->m_sContentType; }
std::string                                         SNEEZE::FILE::Error             () const { return m_pImpl->m_sError; }
uint64_t                                            SNEEZE::FILE::SizeBytes         () const { return m_pImpl->m_nSizeBytes; }

bool                                                SNEEZE::FILE::IsPending_Clear   () const { return m_pImpl->m_bPending_Clear; }
bool                                                SNEEZE::FILE::IsPending_Close   () const { return m_pImpl->m_bPending_Close; }
std::string                                         SNEEZE::FILE::Path              () const { return m_pImpl->Path (); }
std::string                                         SNEEZE::FILE::Filename          (const std::string& sExt) const { return m_pImpl->Filename (sExt); }
std::string                                         SNEEZE::FILE::Pathname          (const std::string& sExt) const { return m_pImpl->Pathname (sExt); }

IFILE*                                              SNEEZE::FILE::Listener          () const { return m_pImpl->m_pListener; }

void SNEEZE::FILE::Listener (IFILE* pListener)
{
   std::lock_guard<std::recursive_mutex> guard (m_pImpl->m_mxFile);

   m_pImpl->m_pListener = pListener;
}

const std::string&                                  SNEEZE::FILE::OpenHash          () const { return m_pImpl->m_sOpenHash; }
bool                                                SNEEZE::FILE::CacheEnabled      () const { return m_pImpl->m_bCacheEnabled; }
const SNEEZE::REQUEST&                              SNEEZE::FILE::Request           () const { return m_pImpl->m_Request; }
const LOCAL_SCOPE*                                  SNEEZE::FILE::Local_Scope       () const { return m_pImpl->m_pLocal_Scope.get (); }
eREQUEST_VERB                                       SNEEZE::FILE::Verb              () const { return m_pImpl->m_Request.eVerb; }
bool                                                SNEEZE::FILE::IsCacheable       () const { return m_pImpl->IsCacheable (); }

const std::string&                                  SNEEZE::FILE::RemoteAddress     () const { return m_pImpl->m_pAsset->RemoteAddress (); }
