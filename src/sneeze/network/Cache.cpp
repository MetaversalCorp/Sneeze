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

#include <filesystem>

using namespace SNEEZE;

/***********************************************************************************************************************************
**  Impl Class
***********************************************************************************************************************************/

ICACHE_IMPL::ICACHE_IMPL ()  {}
ICACHE_IMPL::~ICACHE_IMPL () {}

class CACHE::Impl : public ICACHE_IMPL
{
public:
   Impl (CACHE* pCache, INETWORK_IMPL* pINetwork_Impl, CONTAINER* pContainer) :
      ICACHE_IMPL      (),
      m_pCache         (pCache),
      m_pINetwork_Impl (pINetwork_Impl),
      m_pContainer     (pContainer),
      m_nNextFileIx    (1),
      m_bCacheEnabled  (true)
   {
   }

   void Initialize ()
   {
      std::error_code ec;
      std::filesystem::create_directories (Path (), ec);
   }

   ~Impl ()
   {
      std::vector<FILE*> apFile;

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         apFile.swap (m_apFile);
      }

      for (FILE* pFile : apFile)
         pFile->Release ();
   }

   // ---------------------------------------------------------------------------
   // Identity
   // ---------------------------------------------------------------------------

   std::string DisplayName () const
   {
      return m_pContainer->Identity ()->DisplayName ();
   }

   // ---------------------------------------------------------------------------
   // Path helpers
   // ---------------------------------------------------------------------------

   std::string Path () const override
   {
      return (std::filesystem::path (m_pContainer->Path_Permanent_All ()) / "Network").generic_string ();
   }

   std::string Path_Transitory () const override
   {
      return (std::filesystem::path (m_pContainer->Path_Temporary_All ()) / "Network").generic_string ();
   }

   std::string Filename (const std::string& sExt = "") const
   {
      std::string sName = "container"; // temporary, unused

      if (!sExt.empty ())
         sName += "." + sExt;

      return sName;
   }

   std::string Pathname (const std::string& sExt = "") const
   {
      return (std::filesystem::path (Path ()) / Filename (sExt)).generic_string ();
   }

   // ---------------------------------------------------------------------------
   // File operations
   // ---------------------------------------------------------------------------

   FILE* File_Open (const std::string& sUrl, const std::string& sHash, uint32_t nAssetIx, const REQUEST& Request, IFILE* pListener, bool bLocal = false)
   {
      FILE*              pFile        = nullptr;
      const LOCAL_SCOPE* pLocal_Scope = nullptr;

      // Every load meets here. A local file is read only for a caller that was
      // granted it and only inside the context's folder; any other local open
      // still gets its handle, and fails on the fetch thread like any other.
      if (LOCAL_SCOPE::IsFile (sUrl))
      {
         if (bLocal)
            pLocal_Scope = m_pContainer->Context ()->Local_Scope ();

         if (pLocal_Scope  &&  !pLocal_Scope->Allows (sUrl))
            pLocal_Scope = nullptr;
      }

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         pFile = new FILE (this, m_nNextFileIx++, sUrl, sHash, m_bCacheEnabled, Request, pLocal_Scope);

         m_apFile.push_back (pFile);

         pFile->Initialize (pListener);
      }

      return pFile;
   }

   void File_Enum (IENUM_FILE* pEnum)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxCache);

      for (FILE* pFile : m_apFile)
         pEnum->OnAsset (pFile);
   }

   // ---------------------------------------------------------------------------
   // Cache management
   // ---------------------------------------------------------------------------

   void Discard (const std::string& sUrl)
   {
      std::string sKey = FILE::DiskKey (sUrl);

      if (sKey.size () > 2)
      {
         std::string sPathname = (std::filesystem::path (Path ()) / sKey.substr (0, 2) / sKey.substr (2)).generic_string ();

         if (!m_pINetwork_Impl->Asset_Discard (sPathname))
         {
            std::error_code ec;
            static const char* asExt[] = { ".data", ".temp", ".meta", ".request", ".meta.temp", };

            for (const char* szExt : asExt)
               std::filesystem::remove (sPathname + szExt, ec);
         }
      }
   }

   void Clear ()
   {
      std::vector<FILE*> apRelease;

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         auto it = m_apFile.begin ();

         while (it != m_apFile.end ())
         {
            FILE* pFile = *it;

            if (pFile->Pending_Clear ()  &&  pFile->IsPending_Close ())
            {
               apRelease.push_back (pFile);

               it = m_apFile.erase (it);
            }
            else
               ++it;
         }
      }

      for (FILE* pFile : apRelease)
         pFile->Release ();
   }

   // ---------------------------------------------------------------------------
   // ICACHE_IMPL
   // ---------------------------------------------------------------------------

   ASSET* Asset_Open (FILE* pFile) override
   {
      return m_pINetwork_Impl->Asset_Open (pFile);
   }

   void Asset_Close (FILE* pFile, ASSET* pAsset) override
   {
      m_pINetwork_Impl->Asset_Close (pFile, pAsset);
   }

   uint32_t Asset_Index () override
   {
      return m_pINetwork_Impl->Asset_Index ();
   }

   std::string Reset_Stale () const override
   {
      std::string sResult = m_pContainer->Reset_Stale ();

      if (sResult.empty ())
         sResult = m_pINetwork_Impl->Reset_Stale (m_pContainer->Context ()->Key_Reset ());

      return sResult;
   }

   INETWORK_IMPL* Network_Impl () const override
   {
      return m_pINetwork_Impl;
   }

   ICONTEXT* Host () const override
   {
      return m_pContainer->Context ()->Host ();
   }

   CONTAINER* Container () const override
   {
      return m_pContainer;
   }

   void File_Close (FILE* pFile) override
   {
      // Close_Guarded synchronizes with any in-flight fetch completion on this
      // file's asset (a cross-thread close blocks until the callback returns;
      // a same-thread re-entrant self-close defers via the guard), then returns
      // true only when the file is both close- and clear-pending and must be
      // deleted here.
      bool bRelease = false;

      if (pFile  &&  pFile->Close_Guarded ())
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         auto it = std::find (m_apFile.begin (), m_apFile.end (), pFile);

         if (it != m_apFile.end ())
         {
            m_apFile.erase (it);

            bRelease = true;
         }
      }

      if (bRelease)
         pFile->Release ();
   }

   void File_Clear (FILE* pFile) override
   {
      bool bRelease = false;

      if (pFile  &&  pFile->Pending_Clear ()  &&  pFile->IsPending_Close ())
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         auto it = std::find (m_apFile.begin (), m_apFile.end (), pFile);

         if (it != m_apFile.end ())
         {
            m_apFile.erase (it);

            bRelease = true;
         }
      }

      if (bRelease)
         pFile->Release ();
   }

   void File_Reset (FILE* pFile) override
   {
      if (pFile)
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxCache);

         pFile->Pending_Reset ();
      }
   }

   // ---------------------------------------------------------------------------

   CACHE*                                  m_pCache;
   INETWORK_IMPL*                          m_pINetwork_Impl;
   CONTAINER*                              m_pContainer;

   mutable std::recursive_mutex            m_mxCache;

   bool                                    m_bCacheEnabled;

   // Cache inspector
   std::vector<FILE*>                      m_apFile;
   uint32_t                                m_nNextFileIx;
};

// ---------------------------------------------------------------------------
// CACHE
// ---------------------------------------------------------------------------

CACHE::CACHE (INETWORK_IMPL* pINetwork_Impl, CONTAINER* pContainer) :
   m_pImpl (new Impl (this, pINetwork_Impl, pContainer))
{
}

CACHE::~CACHE ()
{
   delete m_pImpl;
}

void CACHE::Initialize ()
{
   m_pImpl->Initialize ();
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

std::string        CACHE::DisplayName       ()                                     const { return m_pImpl->DisplayName (); }

bool               CACHE::IsCacheEnabled    ()                                     const { return m_pImpl->m_bCacheEnabled; }

std::string        CACHE::Path              ()                                     const { return m_pImpl->Path (); }
std::string        CACHE::Filename          (const std::string& sExt)             const { return m_pImpl->Filename (sExt); }
std::string        CACHE::Pathname          (const std::string& sExt)             const { return m_pImpl->Pathname (sExt); }

// ---------------------------------------------------------------------------
// Methods
// ---------------------------------------------------------------------------

SNEEZE::FILE* CACHE::File_Open (const std::string& sUrl, IFILE* pListener)
{
   return File_Open (sUrl, std::string (), 0, pListener);
}

SNEEZE::FILE* CACHE::File_Open (const std::string& sUrl, const std::string& sHash, uint32_t nAssetIx, IFILE* pListener)
{
   return m_pImpl->File_Open (sUrl, sHash, nAssetIx, REQUEST (), pListener);
}

SNEEZE::FILE* CACHE::File_Open (const std::string& sUrl, const std::string& sHash, const REQUEST& Request, IFILE* pListener)
{
   return m_pImpl->File_Open (sUrl, sHash, 0, Request, pListener);
}

SNEEZE::FILE* CACHE::File_Open (const std::string& sUrl, const std::string& sHash, const REQUEST& Request, IFILE* pListener, bool bLocal)
{
   return m_pImpl->File_Open (sUrl, sHash, 0, Request, pListener, bLocal);
}

void CACHE::File_Enum  (IENUM_FILE* pEnum) { m_pImpl->File_Enum (pEnum); }

// ---------------------------------------------------------------------------
// Cache management
// ---------------------------------------------------------------------------

void CACHE::Clear             ()        { m_pImpl->Clear (); }
void CACHE::Discard           (const std::string& sUrl) { m_pImpl->Discard (sUrl); }
void CACHE::SetCacheEnabled   (bool b)  { m_pImpl->m_bCacheEnabled = b; }
