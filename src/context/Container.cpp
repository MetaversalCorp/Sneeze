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

#include <algorithm>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

#include "wasm/Wasm.h"
#include "scene/RmcObject.h"
#include "context/viewport/Viewport.h"
#include "context/scene/MapSvc.h"
#include "Msf.h"
#include "Context.h"

using namespace SNEEZE;

namespace
{

   // map.wasm builds the node tree and does not call Panel(). A panel node
   // takes its document from Data.sPanel, the same string panel.wasm reads.
   void Panel_Document (NODE* pNode)
   {
      if (pNode)
      {
         RMAP::MAP::MAP_OBJECT* pObj    = pNode->Map_Object ();
         FABRIC*                pFabric = pNode->Fabric ();
         MSF*                   pMsf    = pFabric ? pFabric->Msf () : nullptr;

         if (pObj  &&  pMsf  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
         {
            const nlohmann::json& jPayload = pMsf->Payload ();

            if (jPayload.is_object ()  &&  jPayload.contains ("Data")  &&  jPayload["Data"].is_object ()
             &&  jPayload["Data"].contains ("sPanel")  &&  jPayload["Data"]["sPanel"].is_string ())
            {
               std::string sPanel = jPayload["Data"]["sPanel"].get<std::string> ();
               if (!sPanel.empty ())
                  pNode->Source (sPanel);
            }
         }
      }
   }

   // Releases CONTEXT::Live_Lock on scope exit. Node_Close takes this before
   // m_mxContainer; see Node_Close for the lock order.
   struct CONTEXT_LIVE_GUARD
   {
      SNEEZE::CONTEXT* pContext;

      explicit CONTEXT_LIVE_GUARD (SNEEZE::CONTEXT* pContext_In) : pContext (pContext_In)
      {
         if (pContext)
            pContext->Live_Lock ();
      }

      ~CONTEXT_LIVE_GUARD ()
      {
         if (pContext)
            pContext->Live_Unlock ();
      }

      CONTEXT_LIVE_GUARD (const CONTEXT_LIVE_GUARD&) = delete;
      CONTEXT_LIVE_GUARD& operator= (const CONTEXT_LIVE_GUARD&) = delete;
   };

   // Containers whose completion gate (CONTAINER::Callback_Enter) the current
   // thread is inside, one entry per nested Enter. Release uses it to leave the
   // calling thread's own entries out of the drain, so a close issued from
   // inside a completion cannot wait on itself.
   thread_local std::vector<const void*> t_apCallbackInside;

}

// Structural key of the SOM node schema: a node's child array. Unlike the flat
// RMCOBJECT field keys (which live in scene/RmcObject.cpp), "aChild" is the
// tree's concern -- the branch walker reads it to recurse; it is not part of the
// wire object.
#define NODE_KEY_CHILD    "aChild"

// ============================================================================
// CONTAINER::CID
// ============================================================================

std::string CONTAINER::CID::DisplayName () const
{
   return ((eTrust >= kTRUST_EXPIRED) ? sOrganization : sOrganizationHash) + "/" + sContainer;
}

std::string CONTAINER::CID::Key_Org () const
{
   std::string sPersona = (sPersonaHash.size () >= 12) ? sPersonaHash.substr (0, 12) : sPersonaHash;
   std::string sFp2     = (sFingerprint.size () >=  2) ? sFingerprint.substr (0,  2) : sFingerprint;
   std::string sFp22    = (sFingerprint.size () >= 24) ? sFingerprint.substr (2, 22) : std::string ();

   return sPersona + "/" + sFp2 + "/" + sFp22;
}

std::string CONTAINER::CID::Key_All () const
{
   return Key_Org () + "/" + sContainer;
}


// ============================================================================
// CONTAINER::Impl
// ============================================================================

class CONTAINER::Impl
{
public:

   Impl (CONTAINER* pContainer, CONTEXT* pContext, const CID* pCID) :
      m_pContainer          (pContainer),
      m_pContext            (pContext),
      m_CID                 (*pCID),
      m_sKey_Org            (m_CID.Key_Org ()),
      m_sKey_All            (m_CID.Key_All ()),
      m_sPath_Permanent_Org ((std::filesystem::path (pContext->Path_Permanent ()) / m_sKey_Org).generic_string ()),
      m_sPath_Temporary_Org ((std::filesystem::path (pContext->Path_Temporary ()) / m_sKey_Org).generic_string ()),
      m_sPath_Permanent_All ((std::filesystem::path (pContext->Path_Permanent ()) / m_sKey_All).generic_string ()),
      m_sPath_Temporary_All ((std::filesystem::path (pContext->Path_Temporary ()) / m_sKey_All).generic_string ()),
      m_nCount_Open         (0),
      m_pCache              (nullptr),
      m_pSilo               (nullptr),
      m_pStream             (nullptr),
      m_pWasm_Store         (nullptr),
      m_twObjectIx_Next     (0),
      m_nCallback           (0),
      m_bReleasing          (false)
   {
   }

  ~Impl ()
   {
      if (m_nCount_Open > 0)
      {
         m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "CONTAINER", "Destroyed with refcount " + std::to_string (m_nCount_Open) + " - " + m_CID.DisplayName ());

         // Release engine-level resources (silo/cache/WASM/stream) now, while
         // this container is still alive. Otherwise the SILO -- owned by the
         // engine's STORAGE and destroyed much later -- detaches against a
         // freed container and crashes in UNIT::Meta_Save.
         Release ();
         m_nCount_Open = 0;
      }

      m_umpMapSvc.clear ();

#if COMMENTING_OUT_TILL_DEAN_FIXES_TOBEORNOTTOBE
      for (auto* pMapObj : m_apMap_Object)
         delete pMapObj;
#endif
      m_apMap_Object.clear();
  }

   // -----------------------------------------------------------------------
   // Lifecycle
   // -----------------------------------------------------------------------

   bool Open (bool bReset)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      bool bResult = false;

      if (m_CID.eTrust == kTRUST_ROOT  &&  bReset)
         m_sTime_Stale = NowIso8601 ();

      if (m_nCount_Open++ == 0)
      {
         // Resources are about to be (re)created: let completions in again. A
         // prior Release leaves the gate closed so nothing reaches a freed store.
         {
            std::lock_guard<std::mutex> guardCallback (m_mxCallback);
            m_bReleasing = false;
         }

         std::error_code ec;
         std::filesystem::create_directories (m_sPath_Permanent_All, ec);
         std::filesystem::create_directories (m_sPath_Temporary_All, ec);

         if ((m_pCache = m_pContext->Network ()->Cache_Open (m_pContainer)))
         {
            if ((m_pStream = m_pContext->Console ()->Stream_Open (m_pContainer)))
            {
               if ((m_pSilo = m_pContext->Storage ()->Silo_Open (m_pContainer)))
               {
                  m_pSilo->Attach ();

                  if ((m_pWasm_Store = m_pContext->Wasm_Runtime ()->Store_Open ()))
                  {
                     m_pWasm_Store->HostData (static_cast<void*> (m_pContainer));
                     m_pWasm_Store->Linker_Initialize ();

                     m_pContext->Host ()->OnContainerCreated (m_pContainer);

                     bResult = true;
                  }
               }
            }
         }
      }
      else bResult = true;

      if (!bResult)
         Close ();

      return bResult;
   }

   size_t Close ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      if (--m_nCount_Open == 0)
         Release ();

      return m_nCount_Open;
   }

   // Releases the engine-level resources that hold a back-pointer to this
   // CONTAINER (silo, cache, WASM store, console stream). Must run while the
   // container is still alive so the SILO/UNIT teardown (Meta_Save) can read
   // the container's identity. Guarded per pointer, so it is safe to call once.
   void Release ()
   {
      m_pContext->Host ()->OnContainerDeleted (m_pContainer);

      // Close the gate, then wait out any fetch completion already inside it.
      // A completion (FABRIC::OnWasmReady) runs on a FETCH worker and uses the
      // WASM store and console stream below; without this the store/stream can
      // be freed under it. No lock is held while waiting: the completion may be
      // holding the asset lock that Cache_Close needs, and it never waits on
      // anything Release owns. Completions that arrive afterwards are refused
      // by Callback_Enter.
      {
         // Entries this thread itself holds (Release reached from inside a
         // completion) can never drain while we wait, so they are not waited on.
         int nSelf = (int)std::count (t_apCallbackInside.begin (), t_apCallbackInside.end (), static_cast<const void*> (this));

         std::unique_lock<std::mutex> lockCallback (m_mxCallback);

         m_bReleasing = true;
         m_cvCallback.wait (lockCallback, [this, nSelf] { return m_nCallback <= nSelf; });
      }

      if (m_pWasm_Store)
      {
         m_pContext->Wasm_Runtime ()->Store_Close (m_pWasm_Store);
         m_pWasm_Store = nullptr;
      }

      if (m_pSilo)
      {
         m_pSilo->Detach ();

         m_pContext->Storage ()->Silo_Close (m_pContainer, m_pSilo);
         m_pSilo = nullptr;
      }

      if (m_pStream)
      {
         m_pContext->Console ()->Stream_Close (m_pStream);
         m_pStream = nullptr;
      }

      // The resource manager's loads through this cache are cancelled and
      // their files closed before the cache itself goes.
      if (m_pCache)
      {
         m_pContext->Engine ()->Resource_Manager ()->Cache_Close (m_pCache);
         m_pContext->Network ()->Cache_Close (m_pContainer, m_pCache);
         m_pCache = nullptr;
      }
   }

   std::string Reset_Stale () const
   {
      std::string sResult;

      if (m_CID.eTrust == kTRUST_ROOT)
      {
         if (!m_sTime_Stale.empty ())
            sResult = m_sTime_Stale;
         else sResult = m_pContext->Network ()->Time_Start ();
      }

      return sResult;
   }

   // -----------------------------------------------------------------------
   // WASM Instance Lifecycle
   // -----------------------------------------------------------------------

   bool Instance_Open (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash, const std::vector<uint8_t>& aWasmBytes, const std::vector<uint8_t>& aSnapshot)
   {
      bool bResult = false;

      if (m_pWasm_Store)
         bResult = m_pWasm_Store->Instance_Open (twFabricIx, sUrl, sHash, aWasmBytes.data (), aWasmBytes.size (), aSnapshot.data (), aSnapshot.size ());

      return bResult;
   }

   void Instance_Close (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash)
   {
      if (m_pWasm_Store)
         m_pWasm_Store->Instance_Close (twFabricIx, sUrl, sHash);
   }

   // -----------------------------------------------------------------------
   // Completion gate (see CONTAINER::Callback_Enter in Container.h)
   // -----------------------------------------------------------------------

   bool Callback_Enter ()
   {
      bool bResult = false;

      std::lock_guard<std::mutex> guard (m_mxCallback);

      if (!m_bReleasing)
      {
         m_nCallback++;
         t_apCallbackInside.push_back (this);
         bResult = true;
      }

      return bResult;
   }

   void Callback_Leave ()
   {
      std::lock_guard<std::mutex> guard (m_mxCallback);

      auto it = std::find (t_apCallbackInside.begin (), t_apCallbackInside.end (), static_cast<const void*> (this));
      if (it != t_apCallbackInside.end ())
         t_apCallbackInside.erase (it);

      if (m_nCallback > 0)
         m_nCallback--;

      m_cvCallback.notify_all ();
   }

   // Drops whatever the fabric left open on the guest network service. Runs
   // ahead of the instance closes, while the fabric's requests can still be
   // named and the container's CACHE still owns their files.
   void Network_Close (uint64_t twFabricIx)
   {
      m_pContext->Engine ()->Wasm_Runtime ()->Network ()->Fabric_Close (m_pWasm_Store, twFabricIx);
   }

   // -----------------------------------------------------------------------
   // Internal Node management
   // -----------------------------------------------------------------------

   // -----------------------------------------------------------------------
   // Scene Node Handle Table
   //
   // REVISIT: Fabrics will operate in one of two mutually exclusive modes:
   // (a) WASM-managed - the WASM code builds the scene graph via Node_Root
   //     and Node_Open, or
   // (b) Map-managed - the WASM code delegates to a map service, and the
   //     browser manages the root node on the fabric's behalf.
   //
   // When the same MSF is loaded into multiple fabrics under the same
   // container, WASM-managed mode requires unique node indices per fabric
   // (the current per-container map cannot hold duplicate template indices).
   // See Scene.md "Fabric Ownership Modes" for the full discussion.
   // -----------------------------------------------------------------------

   uint64_t Node_Root (uint64_t twFabricIx, RMAP::MAP::MAP_OBJECT* pMap_Object)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      uint64_t twObjectIx = OBJECTIX_ERROR;

      if (pMap_Object)
      {
         FABRIC* pFabric = m_pContext->Scene ()->Fabric_Find (twFabricIx);

         if (pFabric  &&  pFabric->Node_Root () == nullptr)
            twObjectIx = Node_Create (pFabric, nullptr, pMap_Object);
      }

      return twObjectIx;
   }

   uint64_t Node_Open (uint64_t qwComposed_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      uint64_t twObjectIx = OBJECTIX_ERROR;

      if (pMap_Object)
      {
         NODE* pNode_Parent = Node_Find (qwComposed_Parent);

         if (pNode_Parent)
            twObjectIx = Node_Create (pNode_Parent->Fabric (), pNode_Parent, pMap_Object);
      }

      return twObjectIx;
   }

   uint64_t Node_Create (FABRIC* pFabric, NODE* pNode_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object)
   {
      uint64_t twObjectIx                 = pMap_Object->m_twObjectIx;
      uint64_t qwComposed;

      if (twObjectIx == OBJECTIX_IDENTITY) // No way that you can put IDENTITY IN OBJECTBANK
      {
         if (m_twObjectIx_Next < OBJECTIX_MAX)
         {
            twObjectIx = pMap_Object->m_twObjectIx = ++m_twObjectIx_Next;
         }
      }
      else if (twObjectIx > OBJECTIX_NULL  &&  twObjectIx <= OBJECTIX_MAX)
      {
         if (m_umpNode.find (OBJECTIX_COMPOSE (pMap_Object->m_wClass, pMap_Object->m_twObjectIx)) == m_umpNode.end ())
         {
            if (m_twObjectIx_Next < twObjectIx)
               m_twObjectIx_Next = twObjectIx;
         }
         else twObjectIx = OBJECTIX_NULL;
      }

      if (twObjectIx > OBJECTIX_NULL  &&  twObjectIx <= OBJECTIX_MAX)
      {
         auto* pNode = new NODE (pFabric, pNode_Parent, pMap_Object);

         pNode->Initialize ();

         qwComposed = OBJECTIX_COMPOSE (pMap_Object->m_wClass, pMap_Object->m_twObjectIx);

         m_umpNode[qwComposed] = pNode;
         m_apMap_Object.push_back (pMap_Object);
      }
      else qwComposed = OBJECTIX_ERROR;

      return qwComposed;
   }

   bool Node_Close (uint64_t twObjectIx)
   {
      // Live first, then m_mxContainer. The compositor holds Live across traversal
      // and calls Node_IsMapManaged (registry) while it does; Collapse drops the
      // registry before calling here. Taking Live while some other caller already
      // held m_mxContainer would invert that and deadlock.
      CONTEXT_LIVE_GUARD                    live (m_pContext);
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      bool  bResult = false;
      NODE* pNode   = Node_Find (twObjectIx);

      if (pNode)
      {
         RMAP::MAP::MAP_OBJECT* pMap_Object = pNode->Map_Object ();

         m_umpNode.erase (twObjectIx);

         delete pNode;

         if (pMap_Object)
         {
            auto it = std::find (m_apMap_Object.begin (), m_apMap_Object.end (), pMap_Object);
            if (it != m_apMap_Object.end ())
               m_apMap_Object.erase (it);

//            delete pMap_Object;                    TODO: Determine if we need to free the memory
         }

         bResult = true;
      }

      return bResult;
   }

   NODE* Node_Find (uint64_t twObjectIx) const
   {
      NODE* pNode = nullptr;

      auto it = m_umpNode.find (twObjectIx);
      if (it != m_umpNode.end ())
         pNode = it->second;

      return pNode;
   }

   // -----------------------------------------------------------------------
   // Scene-branch injection
   //
   // Build a scene subtree from a JSON node branch (an MSF "Data" tree, or any
   // JSON of the same shape). The entrypoint attaches the branch as a new
   // fabric root; the NODE* overload is the recursion, attaching a node's
   // "aChild" under an already-created parent and returning the count of
   // nodes it added. Both run under m_mxContainer (the entrypoint takes it;
   // the recursion is only ever reached from there).
   // -----------------------------------------------------------------------

   uint64_t Branch_Add (uint64_t twFabricIx, const nlohmann::json& jBranch)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxContainer);

      uint64_t twResult = OBJECTIX_ERROR;

      if (jBranch.is_object ())
      {
         RMAP::MAP::MAP_OBJECT_POD           Map_Object_Pod;
         RMAP::MAP::MAP_OBJECT_TYPE          Type_Parent = {};
         uint16_t                            wClass;
         uint64_t                            twObjectIx;
         std::vector<RESOURCE_SUPPLEMENT>    aSupplementary;

         MOCelestial_FromJson (jBranch, 0, Type_Parent, wClass, twObjectIx, Map_Object_Pod, aSupplementary);

         RMAP::MAP::MAP_OBJECT* pMap_Object = RMAP::MAP::MAP_OBJECT::Create (wClass, twObjectIx, Map_Object_Pod);

         uint64_t twRootIx = Node_Root (twFabricIx, pMap_Object);

         if (twRootIx != OBJECTIX_ERROR)
         {
            NODE* pRoot = Node_Find (twRootIx);
            if (pRoot)
            {
               NODE_CUT Cut;

               for (const RESOURCE_SUPPLEMENT& Supplement : aSupplementary)
                  pRoot->Resource_Supplementary (Supplement.sKey, Supplement.sReference);
               Panel_Document (pRoot);

               if (Cut_FromJson (jBranch, Cut))
                  pRoot->Cut (Cut);
            }

            uint32_t nCount = 1 + Branch_Add_Aux (pRoot, wClass, Map_Object_Pod.Type, jBranch);

            m_pContext->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "MAP", "Injected " + std::to_string (nCount) + " nodes");

            // Map injection is async relative to the compositor's first frame
            // after a reload -- invalidate so the renderer rebuilds with the
            // freshly-attached subtree rather than waiting on input.
            if (VIEWPORT* pViewport = m_pContext->Viewport ())
               pViewport->Scene_Invalidate ();

            twResult = twRootIx;
         }
         else delete pMap_Object;
      }

      return twResult;
   }

   uint32_t Branch_Add_Aux (NODE* pParent, uint16_t wClass_Parent, const RMAP::MAP::MAP_OBJECT_TYPE& Type_Parent, const nlohmann::json& jParent)
   {
      uint32_t nCount = 0;

      if (pParent  &&  jParent.contains (NODE_KEY_CHILD)  &&  jParent[NODE_KEY_CHILD].is_array ())
      {
         for (const auto& jChild : jParent[NODE_KEY_CHILD])
         {
            RMAP::MAP::MAP_OBJECT_POD           Map_Object_Pod;
            uint16_t                            wClass;
            uint64_t                            twObjectIx;
            std::vector<RESOURCE_SUPPLEMENT>    aSupplementary;

            MOCelestial_FromJson (jChild, wClass_Parent, Type_Parent, wClass, twObjectIx, Map_Object_Pod, aSupplementary);

            RMAP::MAP::MAP_OBJECT* pMap_Object = RMAP::MAP::MAP_OBJECT::Create (wClass, twObjectIx, Map_Object_Pod);

            uint64_t twChildIx = Node_Create (pParent->Fabric (), pParent, pMap_Object);

            if (twChildIx != OBJECTIX_ERROR)
            {
               NODE* pChild = Node_Find (twChildIx);
               if (pChild)
               {
                  NODE_CUT Cut;

                  for (const RESOURCE_SUPPLEMENT& Supplement : aSupplementary)
                     pChild->Resource_Supplementary (Supplement.sKey, Supplement.sReference);
                  Panel_Document (pChild);

                  if (Cut_FromJson (jChild, Cut))
                     pChild->Cut (Cut);
               }
               nCount += 1 + Branch_Add_Aux (pChild, wClass, Map_Object_Pod.Type, jChild);
            }
            else delete pMap_Object;
         }
      }

      return nCount;
   }

   // -----------------------------------------------------------------------
   // Map services
   //
   // m_mxMapSvc is never held across a call into a service, or while one is
   // built or destroyed: a collapse closes nodes, which takes the live lock,
   // and closing a node can close an attached fabric and with it that
   // fabric's service. A caller holds the service it found (shared_ptr), so a
   // fabric that closes meanwhile frees it only once that call has returned.
   // -----------------------------------------------------------------------

   std::shared_ptr<MAPSVC> MapSvc (uint64_t twFabricIx)
   {
      std::lock_guard<std::mutex> guard (m_mxMapSvc);

      std::shared_ptr<MAPSVC> pMapSvc;

      auto it = m_umpMapSvc.find (twFabricIx);
      if (it != m_umpMapSvc.end ())
         pMapSvc = it->second;

      return pMapSvc;
   }

   // A fabric's connects arrive through its own WASM store, one at a time, so
   // a second connect from the same fabric cannot race the first.
   void MapSvc_Open (uint64_t twFabricIx, const std::string& sNamespace, const std::string& sService, const std::string& sConnect, uint16_t wClass_Map, uint64_t twObjectIx_Map)
   {
      if (MapSvc (twFabricIx) == nullptr)
      {
         std::shared_ptr<MAPSVC> pMapSvc = std::make_shared<MAPSVC> (m_pContainer, twFabricIx, sNamespace, sService, sConnect, wClass_Map, twObjectIx_Map);

         std::lock_guard<std::mutex> guard (m_mxMapSvc);

         m_umpMapSvc[twFabricIx] = pMapSvc;
      }
   }

   void MapSvc_Close (uint64_t twFabricIx)
   {
      std::shared_ptr<MAPSVC> pMapSvc;

      {
         std::lock_guard<std::mutex> guard (m_mxMapSvc);

         auto it = m_umpMapSvc.find (twFabricIx);
         if (it != m_umpMapSvc.end ())
         {
            pMapSvc = it->second;
            m_umpMapSvc.erase (it);
         }
      }
   }

   void Node_Expand (uint64_t twFabricIx, uint64_t qwComposed)
   {
      std::shared_ptr<MAPSVC> pMapSvc = MapSvc (twFabricIx);

      if (pMapSvc)
         pMapSvc->Expand (qwComposed);
   }

   void Node_Collapse (uint64_t twFabricIx, uint64_t qwComposed)
   {
      std::shared_ptr<MAPSVC> pMapSvc = MapSvc (twFabricIx);

      if (pMapSvc)
         pMapSvc->Collapse (qwComposed);
   }

   bool Node_IsMapManaged (uint64_t twFabricIx, uint64_t qwComposed)
   {
      std::shared_ptr<MAPSVC> pMapSvc = MapSvc (twFabricIx);

      bool bResult = (pMapSvc != nullptr  &&  pMapSvc->IsRegistered (qwComposed));

      return bResult;
   }

      // -----------------------------------------------------------------------
   // Members
   // -----------------------------------------------------------------------

   CONTAINER*                            m_pContainer;
   CONTEXT*                              m_pContext;
   CID                                   m_CID;
   std::string                           m_sKey_Org;
   std::string                           m_sKey_All;
   std::string                           m_sPath_Permanent_Org;
   std::string                           m_sPath_Temporary_Org;
   std::string                           m_sPath_Permanent_All;
   std::string                           m_sPath_Temporary_All;

   uint32_t                              m_nCount_Open;
   std::recursive_mutex                  m_mxContainer;
   std::string                           m_sTime_Stale;

   STREAM*                               m_pStream;
   SILO*                                 m_pSilo;
   CACHE*                                m_pCache;
   DEP::WASM_STORE*                      m_pWasm_Store;

   uint64_t                              m_twObjectIx_Next;
   std::unordered_map<uint64_t, NODE*>   m_umpNode;
   std::vector<RMAP::MAP::MAP_OBJECT*>   m_apMap_Object;

   // One map service per map-managed fabric, keyed by fabric index.
   std::unordered_map<uint64_t, std::shared_ptr<MAPSVC>>  m_umpMapSvc;
   std::mutex                                             m_mxMapSvc;

   // Completion gate: in-flight fetch completions inside Callback_Enter/Leave,
   // and whether Release has begun. Own mutex, never held across other work.
   std::mutex                            m_mxCallback;
   std::condition_variable               m_cvCallback;
   int                                   m_nCallback;
   bool                                  m_bReleasing;
};


// ============================================================================
// CONTAINER
// ============================================================================

CONTAINER::CONTAINER (CONTEXT* pContext, const CID* pCID) :
   m_pImpl (new Impl (this, pContext, pCID))
{
}

CONTAINER::~CONTAINER ()
{
   delete m_pImpl;
}

bool                  CONTAINER::Open        (bool bReset)                       { return  m_pImpl->Open  (bReset); }
size_t                CONTAINER::Close       ()                                  { return  m_pImpl->Close (); }
std::string           CONTAINER::Reset_Stale () const                            { return  m_pImpl->Reset_Stale (); }

SNEEZE::CONTEXT*      CONTAINER::Context     () const                            { return  m_pImpl->m_pContext; }
const CONTAINER::CID* CONTAINER::Identity    () const                            { return &m_pImpl->m_CID; }
const std::string&    CONTAINER::Key         () const                            { return  m_pImpl->m_sKey_All; }
STREAM*               CONTAINER::Stream      () const                            { return  m_pImpl->m_pStream; }
SILO*                 CONTAINER::Silo        () const                            { return  m_pImpl->m_pSilo; }
CACHE*                CONTAINER::Cache       () const                            { return  m_pImpl->m_pCache; }

#ifdef TEMPORARY_DIGIT_KEYS
void CONTAINER::Digit_Notify (uint64_t twFabricIx, uint64_t nDigit)
{
   if (m_pImpl->m_pWasm_Store)
      m_pImpl->m_pContext->Engine ()->Wasm_Runtime ()->Network ()->Viewport_Key (m_pImpl->m_pWasm_Store, twFabricIx, nDigit);
}
#endif

void CONTAINER::Pointer_Notify (uint64_t twFabricIx, const std::string& sId)
{
   if (m_pImpl->m_pWasm_Store)
      m_pImpl->m_pContext->Engine ()->Wasm_Runtime ()->Network ()->Viewport_Pointer (m_pImpl->m_pWasm_Store, twFabricIx, sId);
}

const std::string&    CONTAINER::Path_Permanent_Org () const                     { return  m_pImpl->m_sPath_Permanent_Org; }
const std::string&    CONTAINER::Path_Temporary_Org () const                     { return  m_pImpl->m_sPath_Temporary_Org; }
const std::string&    CONTAINER::Path_Permanent_All () const                     { return  m_pImpl->m_sPath_Permanent_All; }
const std::string&    CONTAINER::Path_Temporary_All () const                     { return  m_pImpl->m_sPath_Temporary_All; }

bool CONTAINER::Instance_Open (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash, const std::vector<uint8_t>& aWasmBytes, const std::vector<uint8_t>& aSnapshot)
{
   return m_pImpl->Instance_Open  (twFabricIx, sUrl, sHash, aWasmBytes, aSnapshot);
}

void CONTAINER::Instance_Close (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash)
{
   m_pImpl->Instance_Close (twFabricIx, sUrl, sHash);
}

bool CONTAINER::Callback_Enter ()
{
   return m_pImpl->Callback_Enter ();
}

void CONTAINER::Callback_Leave ()
{
   m_pImpl->Callback_Leave ();
}

void CONTAINER::Network_Close (uint64_t twFabricIx)
{
   m_pImpl->Network_Close (twFabricIx);
}

uint64_t CONTAINER::Node_Root  (uint64_t twFabricIx,        RMAP::MAP::MAP_OBJECT* pMap_Object) { return m_pImpl->Node_Root  (twFabricIx, pMap_Object); }
uint64_t CONTAINER::Node_Open  (uint64_t qwComposed_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object) { return m_pImpl->Node_Open  (qwComposed_Parent, pMap_Object); }
bool     CONTAINER::Node_Close (uint64_t twObjectIx)                                            { return m_pImpl->Node_Close (twObjectIx); }
NODE*    CONTAINER::Node_Find  (uint64_t twObjectIx) const                                      { return m_pImpl->Node_Find  (twObjectIx); }
void     CONTAINER::Node_Expand (uint64_t twFabricIx, uint64_t qwComposed)                      { m_pImpl->Node_Expand (twFabricIx, qwComposed); }
void     CONTAINER::Node_Collapse (uint64_t twFabricIx, uint64_t qwComposed)                    { m_pImpl->Node_Collapse (twFabricIx, qwComposed); }
bool     CONTAINER::Node_IsMapManaged (uint64_t twFabricIx, uint64_t qwComposed)                { return m_pImpl->Node_IsMapManaged (twFabricIx, qwComposed); }
uint64_t CONTAINER::Branch_Add (uint64_t twFabricIx, const nlohmann::json& jBranch)             { return m_pImpl->Branch_Add (twFabricIx, jBranch); }

void CONTAINER::MapSvc_Open (uint64_t twFabricIx, const std::string& sNamespace, const std::string& sService, const std::string& sConnect, uint16_t wClass_Map, uint64_t twObjectIx_Map)
{
   m_pImpl->MapSvc_Open (twFabricIx, sNamespace, sService, sConnect, wClass_Map, twObjectIx_Map);
}

void CONTAINER::MapSvc_Close (uint64_t twFabricIx)
{
   m_pImpl->MapSvc_Close (twFabricIx);
}
