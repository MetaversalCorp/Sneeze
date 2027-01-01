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

#include "Storage.h"

using namespace SNEEZE;

// ---------------------------------------------------------------------------
// SILO::Impl
// ---------------------------------------------------------------------------

class SILO::Impl
{
public:
   Impl (SILO* pSilo, ISTORAGE_IMPL* pIStorage_Impl, CONTAINER* pContainer) :
      m_pSilo          (pSilo),
      m_pIStorage_Impl (pIStorage_Impl),
      m_pContainer     (pContainer),
      m_nCount_Attach  (0)
   {
      m_asPath[kSILO_SCOPE_PERMANENT_ORG]       = Path_Join (pContainer->Path_Permanent_Org (), "Storage");
      m_asPath[kSILO_SCOPE_PERMANENT_CONTAINER] = Path_Join (pContainer->Path_Permanent_All (), "Storage");
      m_asPath[kSILO_SCOPE_TEMPORARY_ORG]       = Path_Join (pContainer->Path_Temporary_Org (), "Storage");
      m_asPath[kSILO_SCOPE_TEMPORARY_CONTAINER] = Path_Join (pContainer->Path_Temporary_All (), "Storage");

      for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
         m_apUnit[nScope] = nullptr;
   }

   Impl (SILO* pSilo, ISTORAGE_IMPL* pIStorage_Impl, const std::string& sPath_Permanent, const std::string& sPath_Temporary, const std::string& sUser) :
      m_pSilo          (pSilo),
      m_pIStorage_Impl (pIStorage_Impl),
      m_pContainer     (nullptr),
      m_sUser          (sUser),
      m_nCount_Attach  (0)
   {
      m_asPath[kSILO_SCOPE_PERMANENT_DEVICE]    = Path_Join (sPath_Permanent, "Storage");
      m_asPath[kSILO_SCOPE_PERMANENT_USER]      = Path_Join (Path_Join (sPath_Permanent, sUser), "Storage");
      m_asPath[kSILO_SCOPE_TEMPORARY_DEVICE]    = Path_Join (sPath_Temporary, "Storage");
      m_asPath[kSILO_SCOPE_TEMPORARY_USER]      = Path_Join (Path_Join (sPath_Temporary, sUser), "Storage");

      for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
         m_apUnit[nScope] = nullptr;
   }

   void Initialize ()
   {
      for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
      {
         eSILO_SCOPE eScope = static_cast<eSILO_SCOPE> (nScope);

         m_apUnit[nScope] = m_pIStorage_Impl->Unit_Open (m_pSilo, eScope);
      }
   }

   ~Impl ()
   {
      while (m_nCount_Attach > 0)
         Detach ();

      for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
      {
         if (m_apUnit[nScope])
         {
            m_pIStorage_Impl->Unit_Close (m_pSilo, m_apUnit[nScope]);
            m_apUnit[nScope] = nullptr;
         }
      }
   }

   // ---------------------------------------------------------------------------
   // Path helpers
   // ---------------------------------------------------------------------------

   static std::string Path_Join (const std::string& sPath, const std::string& sName)
   {
      return (std::filesystem::path (sPath) / sName).generic_string ();
   }

   std::string Path (eSILO_SCOPE eScope) const
   {
      return m_asPath[eScope];
   }

   std::string Filename (eSILO_SCOPE eScope, const std::string& sExt = "") const
   {
      bool        bShared = (eScope == kSILO_SCOPE_PERMANENT_ORG  ||  eScope == kSILO_SCOPE_TEMPORARY_ORG);
      std::string sName;

      if (m_pContainer)
         sName = bShared ? "organization" : "container";
      else
         sName = bShared ? "device" : "user";

      if (!sExt.empty ())
         sName += "." + sExt;

      return sName;
   }

   std::string Pathname (eSILO_SCOPE eScope, const std::string& sExt = "") const
   {
      return Path_Join (Path (eScope), Filename (eScope, sExt));
   }

   // ---------------------------------------------------------------------------
   // Attach / Detach
   //
   // A silo can have several users at once (its container and the inspector), so
   // the units stay loaded until the last one detaches.
   // ---------------------------------------------------------------------------

   void Attach ()
   {
      std::lock_guard<std::mutex> guard (m_mxSilo);

      if (m_nCount_Attach++ == 0)
      {
         for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
            m_apUnit[nScope]->Attach ();
      }
   }

   void Detach ()
   {
      std::lock_guard<std::mutex> guard (m_mxSilo);

      if (m_nCount_Attach > 0  &&  --m_nCount_Attach == 0)
      {
         for (int nScope = 0; nScope < kSILO_SCOPE_COUNT; nScope++)
            m_apUnit[nScope]->Detach (m_pContainer);
      }
   }

   // ---------------------------------------------------------------------------
   // UNIT Pass-through
   // ---------------------------------------------------------------------------

   nlohmann::json Get (eSILO_SCOPE eScope, const std::string& sPath) const
   {
      return m_apUnit[eScope]->Get (sPath);
   }

   void Set (eSILO_SCOPE eScope, const std::string& sPath, const nlohmann::json& jValue)
   {
      m_apUnit[eScope]->Set (sPath, jValue);
   }

   void Remove (eSILO_SCOPE eScope, const std::string& sPath)
   {
      m_apUnit[eScope]->Remove (sPath);
   }

   bool Has (eSILO_SCOPE eScope, const std::string& sPath) const
   {
      return m_apUnit[eScope]->Has (sPath);
   }

   std::string Json (eSILO_SCOPE eScope) const
   {
      return m_apUnit[eScope]->Json ();
   }

   void Json (eSILO_SCOPE eScope, const std::string& sJson)
   {
      m_apUnit[eScope]->Json (sJson);
   }

public:
   SILO*                            m_pSilo;
   ISTORAGE_IMPL*                   m_pIStorage_Impl;
   CONTAINER*                       m_pContainer;
   std::string                      m_sUser;
   std::string                      m_asPath[kSILO_SCOPE_COUNT];
   UNIT*                            m_apUnit[kSILO_SCOPE_COUNT];
   std::mutex                       m_mxSilo;
   uint32_t                         m_nCount_Attach;
};

// ===========================================================================
// STORAGE::SILO
// ===========================================================================

SILO::SILO (ISTORAGE_IMPL* pIStorage_Impl, CONTAINER* pContainer) :
   m_pImpl (new Impl (this, pIStorage_Impl, pContainer))
{
}

SILO::SILO (ISTORAGE_IMPL* pIStorage_Impl, const std::string& sPath_Permanent, const std::string& sPath_Temporary, const std::string& sUser) :
   m_pImpl (new Impl (this, pIStorage_Impl, sPath_Permanent, sPath_Temporary, sUser))
{
}

void SILO::Initialize ()
{
   m_pImpl->Initialize ();
}

SILO::~SILO ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

std::string SILO::DisplayName ()                                                                           const { return m_pImpl->m_pContainer ? m_pImpl->m_pContainer->Identity ()->DisplayName () : m_pImpl->m_sUser; }
CONTAINER*  SILO::Container   ()                                                                           const { return m_pImpl->m_pContainer; }

std::string SILO::Path        (eSILO_SCOPE eScope)                                                         const { return m_pImpl->Path     (eScope);       }
std::string SILO::Filename    (eSILO_SCOPE eScope, const std::string& sExt)                                const { return m_pImpl->Filename (eScope, sExt); }
std::string SILO::Pathname    (eSILO_SCOPE eScope, const std::string& sExt)                                const { return m_pImpl->Pathname (eScope, sExt); }

// ---------------------------------------------------------------------------
// Modifiers
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// UNIT Caching
// ---------------------------------------------------------------------------

void        SILO::Attach      ()                                                                                 {        m_pImpl->Attach    (); }
void        SILO::Detach      ()                                                                                 {        m_pImpl->Detach    (); }

// ---------------------------------------------------------------------------
// UNIT Pass-through
// ---------------------------------------------------------------------------

nlohmann::json SILO::Get      (eSILO_SCOPE eScope, const std::string& sPath)                               const { return m_pImpl->Get    (eScope, sPath); }
void           SILO::Set      (eSILO_SCOPE eScope, const std::string& sPath, const nlohmann::json& jValue)       {        m_pImpl->Set    (eScope, sPath, jValue); }
void           SILO::Remove   (eSILO_SCOPE eScope, const std::string& sPath)                                     {        m_pImpl->Remove (eScope, sPath); }
bool           SILO::Has      (eSILO_SCOPE eScope, const std::string& sPath)                               const { return m_pImpl->Has    (eScope, sPath); }
std::string    SILO::Json     (eSILO_SCOPE eScope)                                                         const { return m_pImpl->Json   (eScope); }
void           SILO::Json     (eSILO_SCOPE eScope, const std::string& sJson)                                     {        m_pImpl->Json   (eScope, sJson); }

