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

#include "network/LocalFile.h"

using namespace SNEEZE;

/***********************************************************************************************************************************
**  Impl Class
***********************************************************************************************************************************/

class SNEEZE::CONTEXT::Impl
{
public:

   Impl (CONTEXT* pContext, ENGINE* pEngine, ICONTEXT* pHost, eSESSION kSession, bool bReset, const std::string& sPath_Permanent, const std::string& sPath_Temporary) :
      m_pContext           (pContext),
      m_pEngine            (pEngine),
      m_pHost              (pHost),
      m_kSession           (kSession),
      m_bReset             (bReset),
      m_sPath_Permanent    (sPath_Permanent),
      m_sPath_Temporary    (sPath_Temporary),
      m_pScene             (nullptr),
      m_pViewport          (nullptr)
   {
   }

   bool Initialize (const std::string& sUrl)
   {
      bool bResult = false;

      // Only the URL the host opened the context with grants local access.
      m_pLocal_Scope = LOCAL_SCOPE::Create (sUrl);

      if (!m_pLocal_Scope  &&  LOCAL_SCOPE::IsFile (sUrl))
         m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "CONTEXT", "Cannot open local file " + sUrl);

      m_pScene = new SCENE (m_pContext);

      if (m_pScene->Initialize (sUrl))
      {
         m_pViewport = new VIEWPORT (m_pContext);

         if (m_pViewport->Initialize ())
         {
            bResult = true;

            m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "CONTEXT", "Initialized");
         }
         else m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "CONTEXT", "Failed to initialize viewport");
      }
      else m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "CONTEXT", "Failed to initialize scene");

      return bResult;
   }

   ~Impl ()
   {
      delete m_pViewport;
      m_pViewport = nullptr;

      // Deleting the scene triggers a cascade: the root fabric's nodes are
      // recursively deleted, and each attachment-point node deletes the
      // fabric attached to it. Each fabric, on destruction, closes its
      // container (decrementing its refcount). By the time the scene is
      // fully deleted, all containers should have been freed as well.

      delete m_pScene;
      m_pScene = nullptr;

      for (auto& pair : m_umpContainer)
         delete pair.second;
      m_umpContainer.clear ();
   }

   void Logout ()
   {
      // NETWORK is now an engine singleton, so a blanket Clear() here would wipe the cache for every context.
   }

   void Clear ()
   {
      // tbd
   }

   void Reset ()
   {
      if (!m_sKey_Reset.empty ())
         m_pEngine->Network ()->Reset (m_sKey_Reset);
   }

   CONTAINER* Container_Open (MSF* pMsf)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      CONTAINER* pContainer = nullptr;
      CONTAINER::CID CID;

      bool bValid = true;

      if (pMsf)
      {
         CID.sFingerprint       = pMsf->Fingerprint ();
         CID.sOrganization      = pMsf->Organization ();
         CID.sOrganizationHash  = pMsf->OrganizationHash ();
         CID.sContainer         = pMsf->Container ();

         // A certificate names its owner only when the signature proves the
         // owner wrote this. Anything else gets the identity plain JSON gets,
         // so a copied certificate opens none of its owner's storage.
         if (!pMsf->IsSignatureValid ()  ||  CID.sFingerprint.empty ())
         {
            if (!pMsf->Algorithm ().empty ())
               m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "CONTEXT", "MSF signature is not valid (" + pMsf->SignatureError () + "); opening it as unsigned");

            CID.sFingerprint      = pMsf->Fingerprint_Unsigned ();
            CID.sOrganizationHash = pMsf->OrganizationHash_Unsigned ();
            CID.sOrganization.clear ();
         }

         if (!pMsf->IsContainerValid ())
         {
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "CONTEXT", "MSF container name is not a valid folder name");
            bValid = false;
         }
         else if (CID.sFingerprint.size () < 24)
         {
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "CONTEXT", "MSF has no identity");
            bValid = false;
         }

         CID.sPersonaHash       = m_pEngine->Persona ()->Hash ();

         if (!pMsf->IsSignatureValid ())
            CID.eTrust = kTRUST_UNTRUSTED;
         else if (!pMsf->IsChainTrusted ())
            CID.eTrust = kTRUST_UNVERIFIED;
         else if (pMsf->IsChainExpired ())
            CID.eTrust = kTRUST_EXPIRED;
         else CID.eTrust = kTRUST_VERIFIED;
CID.eTrust = kTRUST_EXPIRED;
      }
      else
      {
         CID.sFingerprint       = std::string (64, '0');
         CID.sOrganization      = "Sneeze";
         CID.sOrganizationHash  = std::string (64, '0');
         CID.sContainer         = "Root";
         CID.sPersonaHash       = m_pEngine->Persona ()->Hash ();
         CID.eTrust             = kTRUST_ROOT;
      }   

      if (bValid)
      {
         std::string sKey = CID.Key_All ();

         auto it = m_umpContainer.find (sKey);
         if (it == m_umpContainer.end ())
         {
            pContainer = new CONTAINER (m_pContext, &CID);

            m_umpContainer[sKey] = pContainer;
         }
         else pContainer = it->second;

         if (pContainer->Open (m_bReset))
         {
            if (pMsf  &&  m_sKey_Reset.empty ())
            {
               // This first MSF-bearing container is the context's primary.

               m_sKey_Reset = sKey;

               if (m_bReset)
                  Reset ();
            }
         }
         else
         {
            m_umpContainer.erase (sKey);
            delete pContainer;

            pContainer = nullptr;
         }
      }

      return pContainer;
   }

   void Container_Close (CONTAINER* pContainer)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      pContainer->Close ();
   }

public:
   CONTEXT*                                        m_pContext;
   ENGINE*                                         m_pEngine;
   ICONTEXT*                                       m_pHost;

   eSESSION                                        m_kSession;
   bool                                            m_bReset;

   std::string                                     m_sPath_Permanent;
   std::string                                     m_sPath_Temporary;
   std::string                                     m_sKey_Reset;
   std::shared_ptr<const LOCAL_SCOPE>              m_pLocal_Scope;

   SCENE*                                          m_pScene;
   VIEWPORT*                                       m_pViewport;

   std::unordered_map<std::string, CONTAINER*>     m_umpContainer;
   std::recursive_mutex                            m_mxContainer;

   // Held by the compositor from scene traversal through panel submit, and by
   // Node_Close before a node is deleted. Recursive so ~NODE can Node_Close
   // its children while the parent's close already holds it.
   std::recursive_mutex                            m_mxLive;
};

/***********************************************************************************************************************************
**  CONTEXT Class
***********************************************************************************************************************************/

SNEEZE::CONTEXT::CONTEXT (ENGINE* pEngine, ICONTEXT* pHost, eSESSION kSession, bool bReset, const std::string& sPath_Permanent, const std::string& sPath_Temporary) :
   m_pImpl (new Impl (this, pEngine, pHost, kSession, bReset, sPath_Permanent, sPath_Temporary))
{
}

bool SNEEZE::CONTEXT::Initialize (const std::string& sUrl)
{
   return m_pImpl->Initialize (sUrl);
}

SNEEZE::CONTEXT::~CONTEXT ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

SNEEZE::ENGINE*             SNEEZE::CONTEXT::Engine         () const { return m_pImpl->m_pEngine; }
SNEEZE::ICONTEXT*           SNEEZE::CONTEXT::Host           () const { return m_pImpl->m_pHost; }
SNEEZE::CONSOLE*            SNEEZE::CONTEXT::Console        () const { return m_pImpl->m_pEngine->Console (); }
SNEEZE::NETWORK*            SNEEZE::CONTEXT::Network        () const { return m_pImpl->m_pEngine->Network (); }
SNEEZE::STORAGE*            SNEEZE::CONTEXT::Storage        () const { return m_pImpl->m_pEngine->Storage (); }
SNEEZE::SCENE*              SNEEZE::CONTEXT::Scene          () const { return m_pImpl->m_pScene; }
SNEEZE::VIEWPORT*           SNEEZE::CONTEXT::Viewport       () const { return m_pImpl->m_pViewport; }
SNEEZE::DEP::WASM_RUNTIME*  SNEEZE::CONTEXT::Wasm_Runtime   () const { return m_pImpl->m_pEngine->Wasm_Runtime (); }
const std::string&          SNEEZE::CONTEXT::Path_Permanent () const { return m_pImpl->m_sPath_Permanent; }
const std::string&          SNEEZE::CONTEXT::Path_Temporary () const { return m_pImpl->m_sPath_Temporary; }
const std::string&          SNEEZE::CONTEXT::Key_Reset      () const { return m_pImpl->m_sKey_Reset; }

// ---------------------------------------------------------------------------
// Methods
// ---------------------------------------------------------------------------

void                        SNEEZE::CONTEXT::Logout          ()                                       {        m_pImpl->Logout (); }
void                        SNEEZE::CONTEXT::Clear           ()                                       {        m_pImpl->Clear (); }
void                        SNEEZE::CONTEXT::Reset           ()                                       {        m_pImpl->Reset (); }

// ---------------------------------------------------------------------------
// Internal functions
// ---------------------------------------------------------------------------

SNEEZE::CONTAINER*          SNEEZE::CONTEXT::Container_Open  (MSF* pMsf)                              { return m_pImpl->Container_Open  (pMsf); }
void                        SNEEZE::CONTEXT::Container_Close (CONTAINER* pContainer)                  {        m_pImpl->Container_Close (pContainer); }
const SNEEZE::LOCAL_SCOPE*  SNEEZE::CONTEXT::Local_Scope     () const                                 { return m_pImpl->m_pLocal_Scope.get (); }
void                        SNEEZE::CONTEXT::Live_Lock       ()                                       {        m_pImpl->m_mxLive.lock (); }
void                        SNEEZE::CONTEXT::Live_Unlock     ()                                       {        m_pImpl->m_mxLive.unlock (); }

