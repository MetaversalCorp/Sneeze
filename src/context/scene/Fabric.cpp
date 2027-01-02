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

#include "wasm/Chrono.h"
#include "UrlResolve.h"
#include "network/LocalFile.h"

using namespace SNEEZE;

// ---------------------------------------------------------------------------
// WASM_FETCH - file-local helper that handles async .wasm module fetches.
// One instance per module declared in the MSF payload.
// ---------------------------------------------------------------------------

class WASM_FETCH : public IFILE
{
public:
   WASM_FETCH (FABRIC* pFabric, SCENE* pScene, const std::string& sUrl, const std::string& sHash) :
      m_pFabric    (pFabric),
      m_pScene     (pScene),
      m_pContainer (nullptr),
      m_sUrl       (sUrl),
      m_sHash      (sHash),
      m_pFile      (nullptr)
   {
   }

   bool Initialize (CONTAINER* pContainer)
   {
      m_pContainer = pContainer;
      m_pFile      = pContainer->Cache ()->File_Open (m_sUrl, m_sHash, REQUEST (), this, m_pFabric->IsLocal ());

      return (m_pFile != nullptr);
   }

   ~WASM_FETCH ()
   {
      if (m_pFile)
      {
         m_pFile->Close ();
         m_pFile = nullptr;
      }
   }

   // Both completions run on a FETCH worker and reach into the container's WASM
   // store and console stream. They run inside the container's completion gate
   // so Release cannot free those under them. When the gate refuses (the
   // container is already releasing) the completion is dropped.
   //
   // The fabric owns this object: only its destructor deletes it, and only that
   // closes the file. A completion must do neither, because the fabric can be
   // closing on another thread at the same moment. That thread waits in
   // FILE::Close for the asset lock this callback runs under, so the file has
   // to outlive the callback.
   void OnFileReady (SNEEZE::FILE* pFile) override
   {
      if (m_pContainer  &&  m_pContainer->Callback_Enter ())
      {
         CONTAINER* pContainer = m_pContainer;

         m_pFabric->OnWasmReady (pFile, m_sUrl, m_sHash);
         Finish (pFile);

         pContainer->Callback_Leave ();
      }
   }

   void OnFileFailed (SNEEZE::FILE* pFile) override
   {
      if (m_pContainer  &&  m_pContainer->Callback_Enter ())
      {
         CONTAINER* pContainer = m_pContainer;

         m_pFabric->OnWasmFailed (pFile, m_sUrl);
         Finish (pFile);

         pContainer->Callback_Leave ();
      }
   }

   // The file stays open until the fabric closes, so stop listening: a later
   // fetch of the same URL notifies every open file and would load the module
   // again. Detaching lets the asset go as it would on a close.
   void Finish (SNEEZE::FILE* pFile)
   {
      pFile->Listener (nullptr);
      pFile->Detach ();
   }

   FABRIC*        m_pFabric;
   SCENE*         m_pScene;
   CONTAINER*     m_pContainer;
   std::string    m_sUrl;
   std::string    m_sHash;
   SNEEZE::FILE*  m_pFile;
};


// ---------------------------------------------------------------------------
// FABRIC::Impl
// ---------------------------------------------------------------------------

class FABRIC::Impl
{
public:
   Impl (FABRIC* pFabric, SCENE* pScene, CONTAINER* pContainer, uint64_t twFabricIx, NODE* pNode_Attach, MSF* pMsf) :
      m_pFabric         (pFabric),
      m_pScene          (pScene),
      m_pContainer      (pContainer),
      m_twFabricIx      (twFabricIx),
      m_pNode_Attach    (pNode_Attach),
      m_pMsf            (pMsf),
      m_pFabric_Parent  (pNode_Attach ? pNode_Attach->Fabric () : nullptr),
      m_pNode_Root      (nullptr),
      m_nWasm_Pending   (0),
      m_dntxPerfOrigin  (0),
      m_ntPerfOrigin    (0)
   {
      // Anchor the PERFORMANCE origin at the fabric's onset (its timeOrigin).
      DEP::Performance_Origin_Capture (m_dntxPerfOrigin, m_ntPerfOrigin);

      if (m_pNode_Attach)
         m_pNode_Attach->Fabric_Add (m_pFabric);
   }

   bool Initialize (const std::string& sUrl)
   {
      bool bResult = true;

      m_sUrl = sUrl;

      // Local access passes down from the file the context was opened with. A
      // fabric from the web has none and passes none on. The error page (a
      // child with no MSF) has none either.
      const LOCAL_SCOPE* pScope = m_pScene->Context ()->Local_Scope ();

      if (pScope  &&  pScope->Allows (sUrl)  &&  (m_pNode_Attach == nullptr  ||  (m_pMsf  &&  m_pFabric_Parent  &&  m_pFabric_Parent->IsLocal ())))
         m_pLocal_Scope = LOCAL_SCOPE::Share (pScope);

      if (m_pMsf)
      {
         auto aModule = m_pMsf->Modules ();

         if (!aModule.empty ())
         {
            // Set before the first fetch starts: one can complete on a FETCH
            // worker while this loop is still opening the rest.
            m_nWasm_Pending = aModule.size ();

            for (auto& Module : aModule)
            {
               std::string sUrl_Module = Resolve (Module.sUrl);

               // A refused module is still opened, ungranted, so it fails the
               // way any other module that cannot be fetched does.
               if (sUrl_Module.empty ())
                  sUrl_Module = UrlResolve::Resolve (m_sUrl, Module.sUrl);

               WASM_FETCH* pWasm_Fetch = new WASM_FETCH (m_pFabric, m_pScene, sUrl_Module, Module.sHash);

               m_apWasm_Fetch.push_back (pWasm_Fetch);

               pWasm_Fetch->Initialize (m_pContainer);
            }

            std::string sModMsg = "Fetching " + std::to_string (aModule.size ()) + " WASM module(s)";
            m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "FABRIC", sModMsg);
            m_pContainer->Stream ()->Info (sModMsg, true);
         }
      }

      return bResult;
   }

   std::string Resolve (const std::string& sReference) const
   {
      std::string sUrl = UrlResolve::Resolve (m_sUrl, sReference);

      // Silent, because the compositor resolves some references every frame.
      if (LOCAL_SCOPE::IsFile (sUrl)  &&  !(m_pLocal_Scope  &&  m_pLocal_Scope->Allows (sUrl)))
         sUrl.clear ();

      return sUrl;
   }

   ~Impl ()
   {
      // Each delete closes a file, which waits for a completion already running
      // on it. Past this loop no FETCH worker can reach this fabric.
      for (auto* pWasm_Fetch : m_apWasm_Fetch)
         delete pWasm_Fetch;
      m_apWasm_Fetch.clear ();

      if (m_pNode_Root)
      {
         m_pContainer->Node_Close (OBJECTIX_COMPOSE (m_pNode_Root->Map_Object ()->m_wClass, m_pNode_Root->ObjectIx ()));
         m_pNode_Root = nullptr;
      }

      if (!m_apFabric.empty ())
         m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "FABRIC", "Leaked " + std::to_string (m_apFabric.size ()) + " child fabric(s)");

      m_pContainer->MapSvc_Close  (m_twFabricIx);
      m_pContainer->Network_Close (m_twFabricIx);

      for (auto& pair : m_aModule)
         m_pContainer->Instance_Close (m_twFabricIx, pair.first, pair.second);
      m_aModule.clear ();

      if (m_pNode_Attach)
         m_pNode_Attach->Fabric_Remove (m_pFabric);
   }

// -----------------------------------------------------------------------
// Snapshot_Build - the immutable blob the engine pushes into guest memory
// at Open. One JSON document of fixed-shape sections - RESOURCE / CONTAINER /
// SIGNATURE / AGENT / MODULES - each parsed guest-side into a typed object. The
// payload's open-ended "Data" and its "Services" are not pushed here; they are
// served read-only on demand from the fabric's MSF payload, like storage. Object members are
// Proper Case, scalar leaves are Hungarian (mirroring the source structs).
// qwResource is a decimal string; eTrust is the eSNEEZE_ABI_TRUST integer; the
// LOCATION view splits the URL guest-side from Resource.sReference.
// -----------------------------------------------------------------------

   std::string Snapshot_Build () const
   {
      nlohmann::json jSnapshot = nlohmann::json::object ();

      // RESOURCE - the launching resource's identity (the attaching node's map
      // object), plus this fabric's URL as sReference. The primary fabric has no
      // attaching node, so qwResource/sName are empty there.
      {
         uint64_t    qwResource = 0;
         std::string sName;

         if (m_pNode_Attach  &&  m_pNode_Attach->Map_Object ())
         {
            RMAP::MAP::MAP_OBJECT_POD Pod;

            m_pNode_Attach->Map_Object ()->GetPOD (Pod);
            const RMAP::MAP::MAP_OBJECT_RESOURCE Resource = Pod.Resource;

            qwResource = Resource.qwResource;
            sName.assign (Resource.sName, ::strnlen (Resource.sName, sizeof (Resource.sName)));
         }

         nlohmann::json jResource = nlohmann::json::object ();
         jResource["qwResource"] = std::to_string (qwResource);
         jResource["sName"]      = sName;
         jResource["sReference"] = m_sUrl;
         jSnapshot["Resource"]   = jResource;
      }

      // CONTAINER - the container identity (CID). Display names are composed
      // guest-side, not transported. The CID carries only the persona hash; the
      // persona name comes off the live PERSONA (the same object the hash came
      // from), reached through the engine.
      {
         const CONTAINER::CID* pCID     = m_pContainer->Identity ();
         persona::PERSONA*     pPersona = m_pScene->Engine ()->Persona ();

         nlohmann::json jContainer = nlohmann::json::object ();
         jContainer["sContainer"]        = pCID ? pCID->sContainer        : std::string ();
         jContainer["sOrganization"]     = pCID ? pCID->sOrganization     : std::string ();
         jContainer["sOrganizationHash"] = pCID ? pCID->sOrganizationHash : std::string ();
         jContainer["sPersona"]          = pPersona ? pPersona->Name ()   : std::string ();
         jContainer["sPersonaHash"]      = pCID ? pCID->sPersonaHash      : std::string ();
         jContainer["sFingerprint"]      = pCID ? pCID->sFingerprint      : std::string ();
         jContainer["eTrust"]            = static_cast<int> (pCID ? pCID->eTrust : kTRUST_NONE);
         jSnapshot["Container"]          = jContainer;
      }

      // SIGNATURE - the MSF verification result.
      {
         nlohmann::json jSignature = nlohmann::json::object ();
         jSignature["sAlgorithm"]      = m_pMsf ? m_pMsf->Algorithm ()        : std::string ();
         jSignature["bSignatureValid"] = m_pMsf ? m_pMsf->IsSignatureValid () : false;
         jSignature["bChainTrusted"]   = m_pMsf ? m_pMsf->IsChainTrusted ()   : false;
         jSignature["bChainExpired"]   = m_pMsf ? m_pMsf->IsChainExpired ()   : false;
         jSnapshot["Signature"]        = jSignature;
      }

      // AGENT - host-supplied identity (navigator analog). Placeholder values
      // until the host supplies the real browser/platform/locale; the engine
      // name/version are the engine's own.
      {
         nlohmann::json jAgent = nlohmann::json::object ();
         jAgent["sBrowser_Name"]    = "Unknown";
         jAgent["sBrowser_Version"] = "0.0.0";
         jAgent["sEngine_Name"]     = "Sneeze";
         jAgent["sEngine_Version"]  = "0.1.0";
         jAgent["sPlatform"]        = "Unknown";
         jAgent["sLanguage"]        = "en-US";
         jSnapshot["Agent"]         = jAgent;
      }

      // MODULES - the fabric's wasm modules (url/hash), lifted into a fixed-shape
      // array so the guest parses them as typed objects. Services are NOT pushed
      // here: they are served read-only and on-demand from the fabric's MSF
      // payload (keyed by service name), the same as the "Data" tree.
      {
         nlohmann::json jModules = nlohmann::json::array ();

         if (m_pMsf)
         {
            for (const MSF::MODULE& Module : m_pMsf->Modules ())
            {
               nlohmann::json jModule = nlohmann::json::object ();
               jModule["sUrl"]  = Module.sUrl;
               jModule["sHash"] = Module.sHash;
               jModules.push_back (jModule);
            }
         }

         jSnapshot["Modules"] = jModules;
      }

      return jSnapshot.dump ();
   }

// -----------------------------------------------------------------------
// WASM module fetched - compile and insert into container
// -----------------------------------------------------------------------

   void OnWasmReady (SNEEZE::FILE* pFile, const std::string& sUrl, const std::string& sHash)
   {
      std::vector<uint8_t> aData;

      pFile->ReadData (aData);

      if (!aData.empty ())
      {
         std::string          sSnapshot = Snapshot_Build ();
         std::vector<uint8_t> aSnapshot (sSnapshot.begin (), sSnapshot.end ());

         if (m_pContainer->Instance_Open (m_twFabricIx, sUrl, sHash, aData, aSnapshot))
         {
            {
               // Two modules can complete on two FETCH workers at once.
               std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

               m_aModule.push_back (std::make_pair (sUrl, sHash));
            }

            std::string sWasmMsg = "Loaded WASM: " + sUrl;
            m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "FABRIC", sWasmMsg);
            m_pContainer->Stream ()->Info (sWasmMsg, true);
         }
         else
         {
            std::string sWasmErr = "Failed to load WASM: " + sUrl;
            m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "FABRIC", sWasmErr);
            m_pContainer->Stream ()->Error (sWasmErr, true);
         }
      }

      WasmFetch_Done ();
   }

   void OnWasmFailed (SNEEZE::FILE* pFile, const std::string& sUrl)
   {
      std::string sFetchErr = "Failed to fetch WASM: " + sUrl;
      m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "FABRIC", sFetchErr);
      m_pContainer->Stream ()->Error (sFetchErr, true);

      WasmFetch_Done ();
   }

   // Counts a completion without touching m_apWasm_Fetch, which the destructor
   // may be walking on another thread.
   void WasmFetch_Done ()
   {
      if (--m_nWasm_Pending == 0)
         WasmFetch_Complete ();
   }

   void WasmFetch_Complete ()
   {
      if (!m_aModule.empty ())
      {
         std::string sActiveMsg = std::to_string (m_aModule.size ()) + " WASM instance(s) active";
         m_pScene->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "FABRIC", sActiveMsg);
         m_pContainer->Stream ()->Info (sActiveMsg, true);
      }
   }

// -----------------------------------------------------------------------
// Called internally from child fabrics
// -----------------------------------------------------------------------

   void Fabric_Add (FABRIC* pFabric_Child)
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      m_apFabric.push_back (pFabric_Child);
   }

   void Fabric_Remove (FABRIC* pFabric_Child)
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      auto it = std::find (m_apFabric.begin (), m_apFabric.end (), pFabric_Child);
      if (it != m_apFabric.end ())
      {
         (*it)->m_pImpl->m_pFabric_Parent = nullptr;
         m_apFabric.erase (it);
      }
   }

   // -----------------------------------------------------------------------
   // Search
   // -----------------------------------------------------------------------

   SEARCH_STATE Search_State () const
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      return m_Search;
   }

   void Search_Register (const std::string& sPlaceholder)
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      m_Search.bRegistered  = true;
      m_Search.sPlaceholder = sPlaceholder;
   }

   void Search_Unregister ()
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      m_Search = SEARCH_STATE ();
   }

   void Search_Pick (bool bPick)
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      m_Search.bPick = bPick  &&  m_Search.bRegistered;
   }

   bool IsInside () const
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      return m_bInside;
   }

   void Inside (bool bInside)
   {
      std::lock_guard<std::recursive_mutex> lock (m_mxFabric);

      m_bInside      = bInside;
      m_Search.bPick = m_Search.bPick  &&  bInside;
   }

public:
   SCENE*                                              m_pScene;
   FABRIC*                                             m_pFabric;
   FABRIC*                                             m_pFabric_Parent;
   std::vector<FABRIC*>                                m_apFabric;
   NODE*                                               m_pNode_Root;
   NODE*                                               m_pNode_Attach;
   CONTAINER*                                          m_pContainer;
   uint64_t                                            m_twFabricIx;
   MSF*                                                m_pMsf;
   std::string                                         m_sUrl;
   std::shared_ptr<const LOCAL_SCOPE>                  m_pLocal_Scope;
   std::vector<WASM_FETCH*>                            m_apWasm_Fetch;     // filled by Initialize, emptied by ~Impl, untouched between
   std::atomic<size_t>                                 m_nWasm_Pending;    // fetches not yet completed
   std::vector<std::pair<std::string, std::string>>    m_aModule;
   mutable std::recursive_mutex                        m_mxFabric;
   SEARCH_STATE                                        m_Search;           // guarded by m_mxFabric
   bool                                                m_bInside = false;  // guarded by m_mxFabric
   int64_t                                             m_dntxPerfOrigin;
   int64_t                                             m_ntPerfOrigin;
};

// ---------------------------------------------------------------------------
// FABRIC
// ---------------------------------------------------------------------------

FABRIC::FABRIC (SCENE* pScene, CONTAINER* pContainer, uint64_t twFabricIx, NODE* pNode_Attach, MSF* pMsf) :
   m_pImpl (new Impl (this, pScene, pContainer, twFabricIx, pNode_Attach, pMsf))
{
}

bool FABRIC::Initialize (const std::string& sUrl)
{
   return m_pImpl->Initialize (sUrl);
}

FABRIC::~FABRIC ()
{
   delete m_pImpl;
   m_pImpl = nullptr;
}

// -----------------------------------------------------------------------
// Accessors
// -----------------------------------------------------------------------

SCENE*             FABRIC::Scene                     ()                              const { return m_pImpl->m_pScene; }
CONTAINER*         FABRIC::Container                 ()                              const { return m_pImpl->m_pContainer; }
MSF*               FABRIC::Msf                       ()                              const { return m_pImpl->m_pMsf; }
uint64_t           FABRIC::FabricIx                  ()                              const { return m_pImpl->m_twFabricIx; }
FABRIC*            FABRIC::Fabric_Parent             ()                              const { return m_pImpl->m_pFabric_Parent; }
NODE*              FABRIC::Node_Root                 ()                              const { return m_pImpl->m_pNode_Root; }
NODE*              FABRIC::Node_Attach               ()                              const { return m_pImpl->m_pNode_Attach; }
const std::string& FABRIC::Url                       ()                              const { return m_pImpl->m_sUrl; }
std::string        FABRIC::Resolve                   (const std::string& sReference) const { return m_pImpl->Resolve (sReference); }
bool               FABRIC::IsLocal                   ()                              const { return m_pImpl->m_pLocal_Scope != nullptr; }
int64_t            FABRIC::Performance_Origin_Steady ()                              const { return m_pImpl->m_dntxPerfOrigin; }
int64_t            FABRIC::Performance_Origin_Wall   ()                              const { return m_pImpl->m_ntPerfOrigin; }

FABRIC::SEARCH_STATE FABRIC::Search_State                 () const { return m_pImpl->Search_State (); }
void                 FABRIC::Search_Register   (const std::string& sPlaceholder) { m_pImpl->Search_Register (sPlaceholder); }
void                 FABRIC::Search_Unregister                         () { m_pImpl->Search_Unregister (); }
void                 FABRIC::Search_Pick                     (bool bPick) { m_pImpl->Search_Pick (bPick); }
bool                 FABRIC::IsInside                     () const { return m_pImpl->IsInside (); }
void                 FABRIC::Inside                        (bool bInside) { m_pImpl->Inside (bInside); }

std::string FABRIC::Name () const
{
   std::string sResult = Msf () ? Msf ()->Application_Name () : std::string ();

   return sResult.empty () ? Container ()->Identity ()->DisplayName () : sResult;
}

// -----------------------------------------------------------------------
// Mutators
// -----------------------------------------------------------------------

void               FABRIC::Node_Root      (NODE* pNode_Root)              {         m_pImpl->m_pNode_Root = pNode_Root; }

// -----------------------------------------------------------------------
// Called internally from child fabrics
// -----------------------------------------------------------------------

void               FABRIC::Fabric_Add     (FABRIC* pFabric_Child)         {         m_pImpl->Fabric_Add    (pFabric_Child); }
void               FABRIC::Fabric_Remove  (FABRIC* pFabric_Child)         {         m_pImpl->Fabric_Remove (pFabric_Child); }

// -----------------------------------------------------------------------
// Fetch callbacks (delegated from WASM_FETCH helpers)
// -----------------------------------------------------------------------

void               FABRIC::OnWasmReady   (SNEEZE::FILE* pFile, const std::string& sUrl, const std::string& sHash)   { m_pImpl->OnWasmReady  (pFile, sUrl, sHash); }
void               FABRIC::OnWasmFailed  (SNEEZE::FILE* pFile, const std::string& sUrl)                             { m_pImpl->OnWasmFailed (pFile, sUrl); } 
