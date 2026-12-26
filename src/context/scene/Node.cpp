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

#include "context/viewport/Viewport.h"
#include "Context.h"
#include "ui/Ui_Panel.h"
#include "control/Control.h"
#include "Sneeze.h"

#include "resource/Resource.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace SNEEZE;
using namespace ECLIPS3;

using CONTAINER = SNEEZE::CONTAINER;

// One panel raster at a time. RmlUi is process-global, so overlapping rasters
// only queue on the UI lock and stall the fabric that is still creating panels.
static std::atomic<int> s_nPanelRaster { 0 };

// One in-flight NODE::Model build. The node and the job share it, so a build
// that finishes after the node is gone drops the model instead of touching it.
struct NODE_MODEL_BUILD
{
   std::mutex               m_mutex;
   std::condition_variable  m_cv;
   void                   (*m_fnPublish) (void*, uint32_t, GLTF_RENDER_MODEL*, const std::string&, size_t) = nullptr;
   void*                    m_pOwner  = nullptr;
   uint32_t                 m_nSerial = 0;
   int                      m_nJob    = 0;
};

class JOB_NODE_MODEL : public JOB_RESOURCE
{
public:
   JOB_NODE_MODEL (std::shared_ptr<NODE_MODEL_BUILD> pBuild, uint32_t nSerial, std::vector<uint8_t> aData) :
      m_pBuild  (std::move (pBuild)),
      m_nSerial (nSerial),
      m_aData   (std::move (aData))
   {
   }

   ~JOB_NODE_MODEL ()
   {
      std::lock_guard<std::mutex> lock (m_pBuild->m_mutex);

      m_pBuild->m_nJob--;
      m_pBuild->m_cv.notify_all ();
   }

   void Execute () override;

private:
   std::shared_ptr<NODE_MODEL_BUILD>  m_pBuild;
   uint32_t                           m_nSerial;
   std::vector<uint8_t>               m_aData;
};

// One in-flight panel raster. The node and the job share it, so a raster that
// finishes after the node is gone does not touch the panel.
struct NODE_PANEL_BUILD
{
   std::mutex               m_mutex;
   std::condition_variable  m_cv;
   NODE*                    m_pOwner   = nullptr;
   SNEEZE::ENGINE*          m_pEngine  = nullptr;
   int                      m_nWidth   = 0;
   int                      m_nHeight  = 0;
   float                    m_dDensity = 1.0f;
   int                      m_nJob     = 0;
};

class JOB_NODE_PANEL : public JOB_RESOURCE
{
public:
   explicit JOB_NODE_PANEL (std::shared_ptr<NODE_PANEL_BUILD> pBuild) :
      m_pBuild (std::move (pBuild))
   {
   }

   ~JOB_NODE_PANEL ()
   {
      std::lock_guard<std::mutex> lock (m_pBuild->m_mutex);

      m_pBuild->m_nJob--;
      m_pBuild->m_cv.notify_all ();
      s_nPanelRaster.store (0);
   }

   void Execute () override;

private:
   std::shared_ptr<NODE_PANEL_BUILD> m_pBuild;
};

// The node's resource, resolved against its fabric. An attachment point's
// reference names a fabric (spawned instead), and action: references are
// skipped for now.
static std::string Resource_Url_Resolve (FABRIC* pFabric, RMAP::MAP::MAP_OBJECT* pMap_Object)
{
   std::string sUrl;

   if (pMap_Object)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;

      pMap_Object->GetPOD (Pod);

      if (Pod.Resource.sReference[0] != '\0'  &&  Pod.Type.bSubtype != 255)
if (strncmp (Pod.Resource.sReference, "action:", 7) != 0) // TODO: REMOVE THIS TEMPORARY!!!
         sUrl = pFabric->Resolve (Pod.Resource.sReference);
   }

   return sUrl;
}

static const std::string sResource_Supplementary_None;

// ---------------------------------------------------------------------------
// SEQLOCK
// ---------------------------------------------------------------------------

class SEQLOCK
{
public:
   SEQLOCK ();

   uint32_t BeginRead () const;
   bool     EndRead (uint32_t nSeq) const;
   void     BeginWrite ();
   void     EndWrite ();

private:
   std::atomic<uint32_t> m_nSequence;
};

SEQLOCK::SEQLOCK () : m_nSequence (0) {}

uint32_t SEQLOCK::BeginRead () const
{
   uint32_t nSeq;
   do
   {
      nSeq = m_nSequence.load (std::memory_order_acquire);
   }
   while (nSeq & 1);
   return nSeq;
}

bool SEQLOCK::EndRead (uint32_t nSeq) const
{
   std::atomic_thread_fence (std::memory_order_acquire);
   return m_nSequence.load (std::memory_order_relaxed) == nSeq;
}

void SEQLOCK::BeginWrite ()
{
   uint32_t nExpected = m_nSequence.load (std::memory_order_relaxed);
   uint32_t nDesired;
   do
   {
      while (nExpected & 1)
         nExpected = m_nSequence.load (std::memory_order_relaxed);
      nDesired = nExpected + 1;
   }
   while (!m_nSequence.compare_exchange_weak (nExpected, nDesired,
      std::memory_order_acquire, std::memory_order_relaxed));
}

void SEQLOCK::EndWrite ()
{
   m_nSequence.fetch_add (1, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// NODE::Impl
// ---------------------------------------------------------------------------

class NODE::Impl
{
public:
   Impl (NODE* pNode, FABRIC* pFabric, NODE* pNode_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object) :
      m_pNode              (pNode),
      m_pFabric            (pFabric),
      m_pNode_Parent       (pNode_Parent),
      m_pMap_Object        (pMap_Object),
      m_pFabric_Attachment (nullptr),
      m_sUrl_Resource      (Resource_Url_Resolve (pFabric, pMap_Object)),
      m_bPrivate           (false),
      m_pModel_Own         (nullptr),
      m_pModel             (nullptr),
      m_pAnimation         (nullptr),
      m_qwSerial_Model     (0),
      m_qwSerial_Retarget  (0),
      m_dTime_Anim         (0.0),
      m_nClip_Anim         (0),
      m_bAnim_Clock        (false),
      m_bAnim_Vrma         (false),
      m_nVrma_Slot         (0),
      m_abAnim_Vrma_Slot   {},
      m_pPanel             (nullptr),
      m_pModel_Build       (std::make_shared<NODE_MODEL_BUILD> ()),
      m_pPanel_Build       (std::make_shared<NODE_PANEL_BUILD> ())
   {
      m_pModel_Build->m_fnPublish = Publish;
      m_pModel_Build->m_pOwner    = this;
      m_pPanel_Build->m_pOwner    = m_pNode;

      for (std::atomic<float>& w : m_aLip)
         w.store (0.0f, std::memory_order_relaxed);

      if (m_pNode_Parent)
         m_pNode_Parent->Node_Add (m_pNode);
      else m_pFabric->Node_Root (m_pNode);
   }

   bool Initialize ()
   {
      bool bResult;
      RMAP::MAP::MAP_OBJECT_POD Pod;

      if (m_pMap_Object)
      {
         bResult = true;

         m_pMap_Object->GetPOD (Pod);

         if (m_pMap_Object->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
            EnsurePanel ();

         if (Pod.Resource.sReference[0] != '\0'  &&  Pod.Type.bSubtype == 255)
         {
            std::string sUrl = m_pFabric->Resolve (Pod.Resource.sReference);

            if (!sUrl.empty ())
            {
               m_pFabric->Scene ()->Fabric_Spawn (m_pNode, sUrl);
            }
         }
      }
      else bResult = false;

      return bResult;
   }

   ~Impl ()
   {
      {
         std::unique_lock<std::mutex> lock (m_pModel_Build->m_mutex);

         m_pModel_Build->m_fnPublish = nullptr;
         m_pModel_Build->m_pOwner    = nullptr;
         m_pModel_Build->m_cv.wait (lock, [this] { return m_pModel_Build->m_nJob == 0; });
      }

      {
         std::unique_lock<std::mutex> lock (m_pPanel_Build->m_mutex);

         m_pPanel_Build->m_pOwner = nullptr;
         m_pPanel_Build->m_cv.wait (lock, [this] { return m_pPanel_Build->m_nJob == 0; });
      }

      // A child the container cannot close is dropped from the list, or this
      // loop would never end.
      while (!m_apNode.empty ())
      {
         NODE* pChild = m_apNode.back ();

         if (!m_pFabric->Container ()->Node_Close (OBJECTIX_COMPOSE (pChild->Map_Object ()->m_wClass, pChild->ObjectIx ())))
            m_apNode.pop_back ();
      }

      if (m_pFabric_Attachment)
      {
         m_pFabric->Scene()->Fabric_Close(m_pFabric_Attachment);
         m_pFabric_Attachment = nullptr;
      }

      if (m_pNode_Parent)
         m_pNode_Parent->Node_Remove (m_pNode);
      else m_pFabric->Node_Root (nullptr);

      Model_Own (nullptr);
      delete m_pPanel;
   }

// -----------------------------------------------------------------------
// Accessors
// -----------------------------------------------------------------------

   NODE* Parent () const
   {
      NODE* pResult = m_pNode_Parent;

      if (!pResult  &&  m_pFabric)
         pResult = m_pFabric->Node_Attach ();

      return pResult;
   }

   NODE* Child (int nPosition) const
   {
      std::lock_guard<std::mutex> guard (m_mutex_pNode);

      NODE* pResult = nullptr;
      if (nPosition >= 0  &&  nPosition < static_cast<int> (m_apNode.size ()))
         pResult = m_apNode[nPosition];

      return pResult;
   }

   int Node_Count () const
   {
      std::lock_guard<std::mutex> guard (m_mutex_pNode);
      return static_cast<int> (m_apNode.size ());
   }


// -----------------------------------------------------------------------
// Called internally from child nodes
// -----------------------------------------------------------------------

   void Node_Add (NODE* pNode_Child)
   {
      std::lock_guard<std::mutex> guard (m_mutex_pNode);

      m_apNode.push_back (pNode_Child);
   }

   void Node_Remove (NODE* pNode_Child)
   {
      if (pNode_Child)
      {
         std::lock_guard<std::mutex> guard (m_mutex_pNode);

         auto it = std::find (m_apNode.begin (), m_apNode.end (), pNode_Child);
         if (it != m_apNode.end ())
         {
            *it = m_apNode.back ();
            m_apNode.pop_back ();
         }
      }
   }

   // Compositor thread. Bindings are compared by serial, which is never
   // reused, so a model freed while the node was not drawn can never be
   // mistaken for the one that replaced it; the pointers are only read after
   // a bind in the same frame.
   bool Model_Bind (const RESOURCE* pModel, const RESOURCE* pRetarget)
   {
      uint64_t qwSerial_Model    = pModel    ? pModel->qwSerial    : 0;
      uint64_t qwSerial_Retarget = pRetarget ? pRetarget->qwSerial : 0;
      bool     bChanged          = (qwSerial_Model != m_qwSerial_Model);

      m_pModel     = pModel    ? pModel->pModel        : nullptr;
      m_pAnimation = pRetarget ? pRetarget->pAnimation : nullptr;

      if (bChanged)
      {
         m_qwSerial_Model = qwSerial_Model;
         m_aBonePalette.clear ();
         m_aNode_Pose.clear ();
         m_aMeshWorld.clear ();
         if (m_pModel)
            m_aBonePalette = m_pModel->aBonePalette;
         m_nClip_Anim  = 0;
         m_bAnim_Vrma.store (false, std::memory_order_release);
         ClearVrmaBank ();
      }

      if (bChanged  ||  qwSerial_Retarget != m_qwSerial_Retarget)
      {
         m_qwSerial_Retarget = qwSerial_Retarget;
         m_dTime_Anim  = 0.0;
         m_bAnim_Clock = false;
      }

      return bChanged;
   }

   const RESOURCE* Model_Own () const
   {
      return m_pModel_Own.load (std::memory_order_acquire);
   }

   void Model_Own (GLTF_RENDER_MODEL* pModel)
   {
      RESOURCE_MANAGER* pResource_Manager = m_pFabric->Scene ()->Engine ()->Resource_Manager ();
      const RESOURCE*   pModel_Own        = pModel ? pResource_Manager->Own (pModel) : nullptr;

      pResource_Manager->Own_Release (m_pModel_Own.exchange (pModel_Own, std::memory_order_acq_rel));
   }

   // Publishes a model built on a RESOURCE agent, if this node still wants
   // that build. A newer NODE::Model, or the node's close, drops it.
   void Model_Built (uint32_t nSerial, GLTF_RENDER_MODEL* pModel)
   {
      if (pModel  &&  nSerial == m_pModel_Build->m_nSerial)
         Model_Own (pModel);
      else
         delete pModel;
   }

   static void Publish (void* pOwner, uint32_t nSerial, GLTF_RENDER_MODEL* pModel, const std::string& sError, size_t nSize)
   {
      Impl* pImpl = static_cast<Impl*> (pOwner);

      if (pModel)
         pImpl->Model_Built (nSerial, pModel);
      else
         pImpl->m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF", sError.empty () ? ("glTF produced no drawable primitives (" + std::to_string (nSize) + " bytes)") : ("glTF load failed (" + std::to_string (nSize) + " bytes): " + sError));
   }

   const std::string& Resource_Supplementary (const std::string& sKey) const
   {
      const std::string* psResult = &sResource_Supplementary_None;

      auto it = m_umpResource_Supplementary.find (sKey);
      if (it != m_umpResource_Supplementary.end ())
         psResult = &it->second;

      return *psResult;
   }

   void Resource_Supplementary (const std::string& sKey, const std::string& sReference)
   {
      if (!sKey.empty ())
      {
         if (sReference.empty ())
            m_umpResource_Supplementary.erase (sKey);
         else
            m_umpResource_Supplementary[sKey] = sReference;
      }
   }

   const NODE_CUT& Cut () const
   {
      return m_Cut;
   }

   void Cut (const NODE_CUT& Cut)
   {
      m_Cut = Cut;
   }

   const float* BonePalette (uint32_t nSkin, uint32_t& nBone) const
   {
      const float* pfMatrix = nullptr;
      nBone = 0;

      if (nSkin < m_aBonePalette.size ()  &&  !m_aBonePalette[nSkin].empty ())
      {
         pfMatrix = m_aBonePalette[nSkin].data ();
         nBone    = static_cast<uint32_t> (m_aBonePalette[nSkin].size () / 16);
      }

      return pfMatrix;
   }

   bool MeshWorld (uint32_t nDrawIx, DMATRIX44& mWorld) const
   {
      bool bOk = false;

      if (nDrawIx < m_aMeshWorld.size ())
      {
         const FMATRIX44& mSrc = m_aMeshWorld[nDrawIx];
         mWorld = mSrc.Double ();
         bOk = true;
      }

      return bOk;
   }

   void BonePalette (uint32_t nSkin, const float* pfMatrix, uint32_t nBone)
   {
      if (nSkin >= m_aBonePalette.size ())
         m_aBonePalette.resize (static_cast<size_t> (nSkin) + 1);

      uint32_t nCount = nBone;
      if (nCount > 255)
         nCount = 255;

      if (pfMatrix  &&  nCount > 0)
         m_aBonePalette[nSkin].assign (pfMatrix, pfMatrix + static_cast<size_t> (nCount) * 16);
      else
         m_aBonePalette[nSkin].clear ();
   }

   const GLTF_RENDER_MODEL* Current_Model () const
   {
      if (m_pModel)
         return m_pModel;
      const RESOURCE* pOwn = m_pModel_Own.load (std::memory_order_acquire);
      return pOwn ? pOwn->pModel : nullptr;
   }

   void Animation_Tick ()
   {
      GLTF_RENDER_MODEL* pMutable = const_cast<GLTF_RENDER_MODEL*> (Current_Model ());
      if (pMutable)
      {
         float aW[72];
         bool bChanged = !m_bLipLogged;
         for (int nI = 0; nI < 72; nI++)
         {
            aW[nI] = m_aLip[static_cast<size_t> (nI)].load (std::memory_order_relaxed);
            if (aW[nI] != m_aLipApplied[nI])
               bChanged = true;
         }
         if (bChanged)
         {
            const int nDraw = Gltf_Render_ApplyLipSync (*pMutable, aW, 72);
            for (int nI = 0; nI < 72; nI++)
               m_aLipApplied[nI] = aW[nI];
            if (!m_bLipLogged && m_pFabric && m_pFabric->Scene () && m_pFabric->Scene ()->Engine ())
            {
               m_bLipLogged = true;
               m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "GLTF",
                  "lip sync viseme draws " + std::to_string (nDraw));
            }
         }
      }

      const GLTF_RENDER_MODEL* pModel = Current_Model ();
      if (pModel)
      {
         const DEP::GLTF_MODEL& model = pModel->model;
         const DEP::GLTF_ANIMATION* pAnim = nullptr;
         if (m_bAnim_Vrma.load (std::memory_order_acquire)
          &&  m_nVrma_Slot < NODE::kVrmaSlotCount
          &&  m_abAnim_Vrma_Slot[m_nVrma_Slot])
            pAnim = &m_aAnim_Vrma_Bank[m_nVrma_Slot];
         else if (m_pAnimation)
            pAnim = m_pAnimation;
         else if (m_nClip_Anim < model.aAnimation.size ())
            pAnim = &model.aAnimation[m_nClip_Anim];

         if (pAnim  &&  (!model.aSkin.empty ()  ||  !pAnim->aChannel.empty ()))
         {
            const double dDuration = pAnim->dDuration;
            if (dDuration > 0.0)
            {
               const std::chrono::steady_clock::time_point tpNow = std::chrono::steady_clock::now ();
               double dDt = 0.0;
               if (m_bAnim_Clock)
               {
                  dDt = std::chrono::duration<double> (tpNow - m_tpAnim).count ();
                  if (dDt < 0.0)
                     dDt = 0.0;
                  if (dDt > 0.25)
                     dDt = 0.25;
               }
               m_tpAnim      = tpNow;
               m_bAnim_Clock = true;

               m_dTime_Anim += dDt;
               while (m_dTime_Anim >= dDuration)
                  m_dTime_Anim -= dDuration;

               Gltf_Render_Model_Pose (*pModel, *pAnim, m_dTime_Anim, m_aNode_Pose, m_aBonePalette, &m_aMeshWorld);
            }
         }
      }

      GLTF_HUMANOID_ROT aRot[24];
      char aName[24][32];
      int nRot = 0;
      {
         std::lock_guard<std::mutex> lock (m_mutexOverride);
         for (const Override& over : m_aOverride)
         {
            if (!over.bOn  ||  nRot >= 24)
               continue;
            std::snprintf (aName[nRot], sizeof (aName[nRot]), "%s", over.sName);
            aRot[nRot].sName = aName[nRot];
            aRot[nRot].qx = over.q[0];
            aRot[nRot].qy = over.q[1];
            aRot[nRot].qz = over.q[2];
            aRot[nRot].qw = over.q[3];
            nRot++;
         }
      }
      if (nRot > 0  &&  pModel)
         Gltf_Render_ApplyHumanoidRotations (*pModel, m_aNode_Pose, m_aBonePalette, &m_aMeshWorld, aRot, nRot);
   }


   static void StripHipsTranslation (DEP::GLTF_ANIMATION& anim, const DEP::GLTF_MODEL& modelDst)
   {
      auto isHips = [&] (int nNode) -> bool
      {
         for (const DEP::GLTF_HUMANOID& bone : modelDst.aHumanoid)
         {
            if (bone.nNode == nNode  &&  bone.sName == "hips")
               return true;
         }
         return false;
      };
      anim.aChannel.erase (
         std::remove_if (anim.aChannel.begin (), anim.aChannel.end (),
            [&] (const DEP::GLTF_CHANNEL& channel)
            {
               return channel.ePath == DEP::GLTF_CHANNEL::kTRANSLATION  &&  isHips (channel.nNode);
            }),
         anim.aChannel.end ());
   }

   bool LoadGltfBytes (const uint8_t* pData, size_t nLen)
   {
      DEP::GLTF_MODEL model;
      std::string     sError;
      if (!DEP::GLTF::Load (pData, nLen, model, sError))
         return false;
      GLTF_RENDER_MODEL* pBuilt = new GLTF_RENDER_MODEL ();
      if (!Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), *pBuilt))
      {
         delete pBuilt;
         return false;
      }
      Model_Own (pBuilt);
      m_pModel = pBuilt;
      return true;
   }

   bool LoadVrmaBytes (const uint8_t* pData, size_t nLen, uint32_t nSlot)
   {
      if (!pData  ||  nLen == 0  ||  nSlot >= NODE::kVrmaSlotCount)
         return false;
      const GLTF_RENDER_MODEL* pModel = Current_Model ();
      if (!pModel)
         return false;
      DEP::GLTF_MODEL modelVrma;
      std::string     sError;
      if (!DEP::GLTF::Load (pData, nLen, modelVrma, sError))
         return false;
      DEP::GLTF_ANIMATION anim;
      if (!Gltf_Vrma_Retarget (modelVrma, pModel->model, anim))
         return false;
      StripHipsTranslation (anim, pModel->model);
      m_aAnim_Vrma_Bank[nSlot] = std::move (anim);
      m_abAnim_Vrma_Slot[nSlot] = true;
      if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
         m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "GLTF",
            "VRMA bank slot " + std::to_string (nSlot) + " retargeted "
            + std::to_string (m_aAnim_Vrma_Bank[nSlot].aChannel.size ()) + " channels ("
            + std::to_string (nLen) + " bytes)");
      return true;
   }

   bool SetVrmaClip (uint32_t nSlot)
   {
      if (nSlot >= NODE::kVrmaSlotCount  ||  !m_abAnim_Vrma_Slot[nSlot])
         return false;
      if (m_nVrma_Slot != nSlot  ||  !m_bAnim_Vrma.load (std::memory_order_acquire))
      {
         m_nVrma_Slot = nSlot;
         m_dTime_Anim  = 0.0;
         m_bAnim_Clock = false;
         m_bAnim_Vrma.store (true, std::memory_order_release);
      }
      return true;
   }

   void SetVrmaTime (double dTime)
   {
      if (dTime < 0.0)
         dTime = 0.0;
      m_dTime_Anim = dTime;
   }

   bool HasVrmaClip (uint32_t nSlot) const
   {
      return nSlot < NODE::kVrmaSlotCount  &&  m_abAnim_Vrma_Slot[nSlot];
   }

   double VrmaClipDuration (uint32_t nSlot) const
   {
      if (!HasVrmaClip (nSlot))
         return 0.0;
      return m_aAnim_Vrma_Bank[nSlot].dDuration;
   }

   void ClearVrmaBank ()
   {
      for (uint32_t i = 0; i < NODE::kVrmaSlotCount; ++i)
      {
         m_aAnim_Vrma_Bank[i] = DEP::GLTF_ANIMATION ();
         m_abAnim_Vrma_Slot[i] = false;
      }
      m_nVrma_Slot = 0;
   }

   void SetLipSync (float fAa, float fIh, float fEe, float fOh, float fOu)
   {
      m_aLip[52 + 8].store (fAa, std::memory_order_relaxed);
      m_aLip[52 + 4].store (fIh, std::memory_order_relaxed);
      m_aLip[52 + 17].store (fEe, std::memory_order_relaxed);
      m_aLip[52 + 3].store (fOh, std::memory_order_relaxed);
      m_aLip[52 + 11].store (fOu, std::memory_order_relaxed);
   }

   void SetFaceWeights (const float* pWeight, int nWeight)
   {
      const int nCopy = nWeight < static_cast<int> (m_aLip.size ()) ? nWeight : static_cast<int> (m_aLip.size ());
      for (int nI = 0; nI < nCopy; nI++)
         m_aLip[static_cast<size_t> (nI)].store (pWeight ? pWeight[nI] : 0.0f, std::memory_order_relaxed);
   }

   void EnsurePanel ()
   {
      if (!m_pPanel)
         m_pPanel = new DEP::UI_PANEL ();
   }

   void Source (const std::string& sSource)
   {
      EnsurePanel ();
      if (m_pPanel)
         m_pPanel->Source (sSource);
   }

   std::string Source () const
   {
      std::string sResult;

      if (m_pPanel)
         sResult = m_pPanel->Source ();

      return sResult;
   }

   bool Render (ENGINE* pEngine, int nWidth, int nHeight, float dDensity)
   {
      bool bResult = false;

      EnsurePanel ();
      if (m_pPanel)
         bResult = m_pPanel->Render (pEngine, nWidth, nHeight, dDensity);

      return bResult;
   }

   void Panel_Want (SNEEZE::ENGINE* pEngine, int nWidth, int nHeight, float dDensity)
   {
      bool bPost = false;

      EnsurePanel ();
      if (m_pPanel  &&  pEngine  &&  nWidth > 0  &&  nHeight > 0)
      {
         std::lock_guard<std::mutex> lock (m_pPanel_Build->m_mutex);

         m_pPanel_Build->m_pEngine  = pEngine;
         m_pPanel_Build->m_nWidth   = nWidth;
         m_pPanel_Build->m_nHeight  = nHeight;
         m_pPanel_Build->m_dDensity = dDensity;
         if (m_pPanel_Build->m_nJob == 0)
         {
            int nIdle = 0;
            if (s_nPanelRaster.compare_exchange_strong (nIdle, 1))
            {
               m_pPanel_Build->m_nJob++;
               bPost = true;
            }
         }
      }

      if (bPost)
         m_pFabric->Scene ()->Engine ()->Queue_Post_Resource (new JOB_NODE_PANEL (m_pPanel_Build));
   }

   void Panel_Snapshot (const uint8_t*& pbPixels, int& nWidth, int& nHeight, uint32_t& nSerial) const
   {
      pbPixels = nullptr;
      nWidth   = 0;
      nHeight  = 0;
      nSerial  = 0;

      if (m_pPanel)
         m_pPanel->Snapshot (pbPixels, nWidth, nHeight, nSerial);
   }

   std::string Pointer (int nX, int nY, bool bDown, bool bUp)
   {
      std::string sClick;

      if (m_pPanel)
         sClick = m_pPanel->Pointer (nX, nY, bDown, bUp);

      return sClick;
   }

   const uint8_t* Pixels () const
   {
      const uint8_t* pPixels = nullptr;

      if (m_pPanel)
         pPixels = m_pPanel->Pixels ();

      return pPixels;
   }

   bool Panel_Stale (int nWidth, int nHeight) const
   {
      bool bStale = true;

      if (m_pPanel  &&  m_pPanel->Pixels ()  &&  !m_pPanel->Dirty ()  &&  m_pPanel->Width () == nWidth  &&  m_pPanel->Height () == nHeight)
         bStale = false;

      return bStale;
   }

   int Width () const
   {
      int nWidth = 0;

      if (m_pPanel)
         nWidth = m_pPanel->Width ();

      return nWidth;
   }

   int Height () const
   {
      int nHeight = 0;

      if (m_pPanel)
         nHeight = m_pPanel->Height ();

      return nHeight;
   }

   uint32_t Serial () const
   {
      uint32_t nSerial = 0;

      if (m_pPanel)
         nSerial = m_pPanel->Serial ();

      return nSerial;
   }

public:
   FABRIC*                             m_pFabric;
   NODE*                               m_pNode;
   NODE*                               m_pNode_Parent;
   RMAP::MAP::MAP_OBJECT*              m_pMap_Object;
   FABRIC*                             m_pFabric_Attachment;
   const std::string                   m_sUrl_Resource;
   SEQLOCK                             m_Seqlock;

   bool                                m_bPrivate;

   std::vector<NODE*>                  m_apNode;
   mutable std::mutex                  m_mutex_pNode;

   std::atomic<const RESOURCE*>        m_pModel_Own;
   const GLTF_RENDER_MODEL*            m_pModel;                 // bound by the compositor (Model_Bind)
   const DEP::GLTF_ANIMATION*          m_pAnimation;
   uint64_t                            m_qwSerial_Model;
   uint64_t                            m_qwSerial_Retarget;
   std::vector<std::vector<float>>     m_aBonePalette;
   std::vector<DEP::GLTF_NODE>         m_aNode_Pose;
   std::vector<FMATRIX44>              m_aMeshWorld;
   std::unordered_map<std::string, std::string> m_umpResource_Supplementary;
   NODE_CUT                            m_Cut;
   double                              m_dTime_Anim;
   uint32_t                            m_nClip_Anim;
   std::chrono::steady_clock::time_point m_tpAnim;
   bool                                m_bAnim_Clock;
   std::atomic<bool>                   m_bAnim_Vrma;
   uint32_t                            m_nVrma_Slot;
   std::array<DEP::GLTF_ANIMATION, NODE::kVrmaSlotCount> m_aAnim_Vrma_Bank;
   std::array<bool, NODE::kVrmaSlotCount>                m_abAnim_Vrma_Slot;
   std::array<std::atomic<float>, 72>                    m_aLip;
   float                                                 m_aLipApplied[72] = {};
   bool                                                  m_bLipLogged = false;

   struct Override
   {
      char  sName[32] = {};
      float q[4]      = { 0.f, 0.f, 0.f, 1.f };
      bool  bOn       = false;
   };
   std::array<Override, 24>                              m_aOverride;
   std::mutex                                            m_mutexOverride;

   DEP::UI_PANEL*                      m_pPanel;
   std::shared_ptr<NODE_MODEL_BUILD>   m_pModel_Build;
   std::shared_ptr<NODE_PANEL_BUILD>   m_pPanel_Build;
};

void JOB_NODE_PANEL::Execute ()
{
   NODE*   pOwner   = nullptr;
   SNEEZE::ENGINE* pEngine  = nullptr;
   int     nWidth   = 0;
   int     nHeight  = 0;
   float   dDensity = 1.0f;

   {
      std::lock_guard<std::mutex> lock (m_pBuild->m_mutex);

      pOwner   = m_pBuild->m_pOwner;
      pEngine  = m_pBuild->m_pEngine;
      nWidth   = m_pBuild->m_nWidth;
      nHeight  = m_pBuild->m_nHeight;
      dDensity = m_pBuild->m_dDensity;
   }

   if (pOwner)
      pOwner->Render (pEngine, nWidth, nHeight, dDensity);
}

void JOB_NODE_MODEL::Execute ()
{
   DEP::GLTF_MODEL     model;
   std::string         sError;
   GLTF_RENDER_MODEL*  pModel = nullptr;

   if (DEP::GLTF::Load (m_aData.data (), m_aData.size (), model, sError))
   {
      pModel = new GLTF_RENDER_MODEL ();

      if (!Gltf_Render_Model_Build (std::move (model), DMATRIX44::Identity (), *pModel))
      {
         delete pModel;
         pModel = nullptr;
      }
   }

   {
      std::lock_guard<std::mutex> lock (m_pBuild->m_mutex);

      if (m_pBuild->m_fnPublish)
         m_pBuild->m_fnPublish (m_pBuild->m_pOwner, m_nSerial, pModel, sError, m_aData.size ());
      else
         delete pModel;
   }
}

// ---------------------------------------------------------------------------
// NODE
// ---------------------------------------------------------------------------

NODE::NODE (FABRIC* pFabric, NODE* pNode_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object) :
   m_pImpl (new Impl (this, pFabric, pNode_Parent, pMap_Object))
{
}

bool NODE::Initialize ()
{
   return m_pImpl->Initialize ();
}

NODE::~NODE ()
{
   delete m_pImpl;
   m_pImpl = nullptr;
}

// -----------------------------------------------------------------------
// Accessors
// -----------------------------------------------------------------------

uint64_t    NODE::ObjectIx          ()                    const { return m_pImpl->m_pMap_Object->m_twObjectIx; }

std::string NODE::Name () const
{
   std::string sResult;

   if (m_pImpl->m_pMap_Object)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;

      m_pImpl->m_pMap_Object->GetPOD (Pod);

      // m_Name.wsName is a fixed-size UTF-16 buffer (BMP only for names).
      const uint16_t* pwName = Pod.Name.wsName;
      const int       nMax   = static_cast<int> (sizeof (Pod.Name.wsName) / sizeof (uint16_t));

      for (int i = 0; i < nMax  &&  pwName[i] != 0; i++)
      {
         uint32_t cp = pwName[i];

         if (cp < 0x80)
         {
            sResult += static_cast<char> (cp);
         }
         else if (cp < 0x800)
         {
            sResult += static_cast<char> (0xC0 | (cp >> 6));
            sResult += static_cast<char> (0x80 | (cp & 0x3F));
         }
         else
         {
            sResult += static_cast<char> (0xE0 | (cp >> 12));
            sResult += static_cast<char> (0x80 | ((cp >> 6) & 0x3F));
            sResult += static_cast<char> (0x80 | (cp & 0x3F));
         }
      }
   }

   return sResult;
}

std::string NODE::ClassName () const
{
   return m_pImpl->m_pMap_Object ? RMAP::MAP::MAP_OBJECT::ClassName (static_cast <RMAP::MAP::MAP_OBJECT_CLASS> (m_pImpl->m_pMap_Object->m_wClass)) : "";
}

std::string NODE::TypeName () const
{
   std::string sResult;

   if (m_pImpl->m_pMap_Object)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;

      m_pImpl->m_pMap_Object->GetPOD (Pod);

      uint8_t bType = Pod.Type.bType;

      // Type identifiers are class-specific; only celestial bodies have named
      // types today. Other classes fall back to the raw numeric type.
      if (m_pImpl->m_pMap_Object->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         sResult = RMAP::MAP::MAP_OBJECT_CELESTIAL::GetTypeName (static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL::eTYPE> (bType));

      if (sResult.empty ())
         sResult = "type" + std::to_string (static_cast<int> (bType));
   }

   return sResult;
}

int NODE::Subtype () const
{
   RMAP::MAP::MAP_OBJECT_POD Pod;

   m_pImpl->m_pMap_Object->GetPOD (Pod);

   return m_pImpl->m_pMap_Object ? static_cast<int> (Pod.Type.bSubtype) : 0;
}

FABRIC*     NODE::Fabric            ()                    const { return m_pImpl->m_pFabric; }
FABRIC*     NODE::Fabric_Attachment ()                    const { return m_pImpl->m_pFabric_Attachment; }

bool                   NODE::IsPrivate  ()                const { return m_pImpl->m_bPrivate; }
RMAP::MAP::MAP_OBJECT* NODE::Map_Object ()                const { return m_pImpl->m_pMap_Object; }

NODE*       NODE::Parent            ()                    const { return m_pImpl->Parent (); }
NODE*       NODE::Child             (int nPosition)       const { return m_pImpl->Child (nPosition); }
int         NODE::Node_Count        ()                    const { return m_pImpl->Node_Count (); }

// -----------------------------------------------------------------------
// Mutators
// -----------------------------------------------------------------------

void        NODE::Private           (bool bPrivate)             {        m_pImpl->m_bPrivate   = bPrivate; }

// -----------------------------------------------------------------------
// Called internally from child nodes
// -----------------------------------------------------------------------

void        NODE::Fabric_Add        (FABRIC* pFabric_Child)
{
   m_pImpl->m_pFabric_Attachment = pFabric_Child;
   m_pImpl->m_pFabric->Fabric_Add (pFabric_Child);
}

void        NODE::Fabric_Remove     (FABRIC* pFabric_Child)
{
   m_pImpl->m_pFabric_Attachment = nullptr;
   m_pImpl->m_pFabric->Fabric_Remove (pFabric_Child);
}

void        NODE::Node_Add          (NODE* pNode_Child)         {        m_pImpl->Node_Add    (pNode_Child); }
void        NODE::Node_Remove       (NODE* pNode_Child)         {        m_pImpl->Node_Remove (pNode_Child); }

const std::string& NODE::Resource_Url () const                                          { return m_pImpl->m_sUrl_Resource; }
bool               NODE::Model_Bind   (const RESOURCE* pModel, const RESOURCE* pRetarget) { return m_pImpl->Model_Bind (pModel, pRetarget); }
const RESOURCE*    NODE::Model_Own    () const                                          { return m_pImpl->Model_Own (); }
void               NODE::Model_Own    (GLTF_RENDER_MODEL* pModel)                       {        m_pImpl->Model_Own (pModel); }

const std::string& NODE::Resource_Supplementary (const std::string& sKey) const
{
   return m_pImpl->Resource_Supplementary (sKey);
}

void NODE::Resource_Supplementary (const std::string& sKey, const std::string& sReference)
{
   m_pImpl->Resource_Supplementary (sKey, sReference);
}

const NODE_CUT& NODE::Cut () const
{
   return m_pImpl->Cut ();
}

void NODE::Cut (const NODE_CUT& Cut)
{
   m_pImpl->Cut (Cut);
}

const float* NODE::BonePalette (uint32_t nSkin, uint32_t& nBone) const
{
   return m_pImpl->BonePalette (nSkin, nBone);
}

void NODE::BonePalette (uint32_t nSkin, const float* pfMatrix, uint32_t nBone)
{
   m_pImpl->BonePalette (nSkin, pfMatrix, nBone);
}

bool NODE::MeshWorld (uint32_t nDrawIx, DMATRIX44& mWorld) const
{
   return m_pImpl->MeshWorld (nDrawIx, mWorld);
}


bool NODE::LoadGltfBytes (const uint8_t* pData, size_t nLen, double& outScale)
{
   outScale = 1.0;
   if (!m_pImpl || !pData || nLen == 0) return false;
   if (!m_pImpl->LoadGltfBytes (pData, nLen))
      return false;
   double dFoot = 0.0;
   double dHeight = 0.0;
   if (WalkStandMetrics (dFoot, dHeight) && dHeight > 1e-3)
      outScale = 1.8 / dHeight;
   return true;
}

bool NODE::LoadVrmaBytes (const uint8_t* pData, size_t nLen, uint32_t nSlot)
{
   if (!m_pImpl) return false;
   return m_pImpl->LoadVrmaBytes (pData, nLen, nSlot);
}

bool NODE::SetVrmaClip (uint32_t nSlot)
{
   if (!m_pImpl) return false;
   return m_pImpl->SetVrmaClip (nSlot);
}

void NODE::SetVrmaTime (double dTime)
{
   if (!m_pImpl) return;
   m_pImpl->SetVrmaTime (dTime);
}

bool NODE::HasVrmaClip (uint32_t nSlot) const
{
   if (!m_pImpl) return false;
   return m_pImpl->HasVrmaClip (nSlot);
}

double NODE::VrmaClipDuration (uint32_t nSlot) const
{
   if (!m_pImpl) return 0.0;
   return m_pImpl->VrmaClipDuration (nSlot);
}

bool NODE::WalkStandMetrics (double& footZ, double& height) const
{
   footZ = 0.0;
   height = 0.0;
   const GLTF_RENDER_MODEL* pModel = m_pImpl ? m_pImpl->Current_Model () : nullptr;
   if (!pModel) return false;
   double yMin = std::numeric_limits<double>::max ();
   double yMax = -std::numeric_limits<double>::max ();
   double zMin = std::numeric_limits<double>::max ();
   double zMax = -std::numeric_limits<double>::max ();
   bool bAny = false;
   for (const MESH_DATA& mesh : pModel->aMesh)
   {
      if (!mesh.bBound) continue;
      for (int nCorner = 0; nCorner < 8; nCorner++)
      {
         const double px = (nCorner & 1) ? mesh.aBoundMax[0] : mesh.aBoundMin[0];
         const double py = (nCorner & 2) ? mesh.aBoundMax[1] : mesh.aBoundMin[1];
         const double pz = (nCorner & 4) ? mesh.aBoundMax[2] : mesh.aBoundMin[2];
         const double wy = mesh.mWorld.afElement[1] * px + mesh.mWorld.afElement[5] * py + mesh.mWorld.afElement[9] * pz + mesh.mWorld.afElement[13];
         const double wz = mesh.mWorld.afElement[2] * px + mesh.mWorld.afElement[6] * py + mesh.mWorld.afElement[10] * pz + mesh.mWorld.afElement[14];
         if (wy < yMin) yMin = wy;
         if (wy > yMax) yMax = wy;
         if (wz < zMin) zMin = wz;
         if (wz > zMax) zMax = wz;
         bAny = true;
      }
   }
   if (!bAny) return false;
   const double ySpan = yMax - yMin;
   const double zSpan = zMax - zMin;
   if (zSpan >= ySpan) {
      if (zSpan < 0.02) return false;
      footZ = zMin;
      height = zSpan;
   } else {
      if (ySpan < 0.02) return false;
      footZ = yMin;
      height = ySpan;
   }
   return true;
}

size_t NODE::AppendWalkTriangles (std::vector<float>& xyz) const
{
   const GLTF_RENDER_MODEL* pModel = m_pImpl ? m_pImpl->Current_Model () : nullptr;
   if (!pModel) return 0;
   std::vector<float> aFloor;
   std::vector<float> aWall;
   constexpr size_t kFloorCap = 250000;
   constexpr size_t kWallCap = 60000;
   for (const MESH_DATA& mesh : pModel->aMesh)
   {
      if (mesh.nSkin >= 0) continue;
      if (!mesh.pfPosition || !mesh.puIndex || mesh.uCount_Index < 3) continue;
      const FMATRIX44& m = mesh.mWorld;
      auto world = [&] (uint32_t v, float& x, float& y, float& z) {
         const float px = mesh.pfPosition[v * 3 + 0];
         const float py = mesh.pfPosition[v * 3 + 1];
         const float pz = mesh.pfPosition[v * 3 + 2];
         x = m.afElement[0] * px + m.afElement[4] * py + m.afElement[8]  * pz + m.afElement[12];
         y = m.afElement[1] * px + m.afElement[5] * py + m.afElement[9]  * pz + m.afElement[13];
         z = m.afElement[2] * px + m.afElement[6] * py + m.afElement[10] * pz + m.afElement[14];
      };
      const uint32_t nTri = mesh.uCount_Index / 3;
      for (uint32_t t = 0; t < nTri; ++t)
      {
         float pt[3][3];
         for (int k = 0; k < 3; ++k)
            world (mesh.puIndex[t * 3 + k], pt[k][0], pt[k][1], pt[k][2]);
         const float e1x = pt[1][0] - pt[0][0], e1y = pt[1][1] - pt[0][1], e1z = pt[1][2] - pt[0][2];
         const float e2x = pt[2][0] - pt[0][0], e2y = pt[2][1] - pt[0][1], e2z = pt[2][2] - pt[0][2];
         const float nx = e1y * e2z - e1z * e2y;
         const float ny = e1z * e2x - e1x * e2z;
         const float nz = e1x * e2y - e1y * e2x;
         const float n2 = nx * nx + ny * ny + nz * nz;
         if (n2 < 1e-12f) continue;
         const bool bFloor = (nz * nz) > (0.42f * 0.42f) * n2;
         std::vector<float>& dest = bFloor ? aFloor : aWall;
         const size_t nCap = bFloor ? kFloorCap : kWallCap;
         if (dest.size () / 9 >= nCap) continue;
         for (int k = 0; k < 3; ++k)
         {
            dest.push_back (pt[k][0]);
            dest.push_back (pt[k][1]);
            dest.push_back (pt[k][2]);
         }
      }
   }
   xyz.insert (xyz.end (), aFloor.begin (), aFloor.end ());
   xyz.insert (xyz.end (), aWall.begin (), aWall.end ());
   return (aFloor.size () + aWall.size ()) / 9;
}

void NODE::SetLipSync (float fAa, float fIh, float fEe, float fOh, float fOu)
{
   m_pImpl->SetLipSync (fAa, fIh, fEe, fOh, fOu);
}

void NODE::SetFaceWeights (const float* pWeight, int nWeight)
{
   m_pImpl->SetFaceWeights (pWeight, nWeight);
}

void NODE::SetHumanoidRotation (const char* sName, float qx, float qy, float qz, float qw)
{
   if (!sName  ||  !sName[0]  ||  !m_pImpl)
      return;
   std::lock_guard<std::mutex> lock (m_pImpl->m_mutexOverride);
   NODE::Impl::Override* pSlot = nullptr;
   for (NODE::Impl::Override& over : m_pImpl->m_aOverride)
   {
      if (over.bOn  &&  std::strcmp (over.sName, sName) == 0)
      {
         pSlot = &over;
         break;
      }
      if (!over.bOn  &&  !pSlot)
         pSlot = &over;
   }
   if (!pSlot)
      return;
   std::snprintf (pSlot->sName, sizeof (pSlot->sName), "%s", sName);
   pSlot->q[0] = qx;
   pSlot->q[1] = qy;
   pSlot->q[2] = qz;
   pSlot->q[3] = qw;
   pSlot->bOn = true;
}

void NODE::ClearHumanoidRotations ()
{
   if (!m_pImpl)
      return;
   std::lock_guard<std::mutex> lock (m_pImpl->m_mutexOverride);
   for (NODE::Impl::Override& over : m_pImpl->m_aOverride)
      over.bOn = false;
}

void NODE::Animation_Tick ()
{
   m_pImpl->Animation_Tick ();
}

bool NODE::Model (const uint8_t* pData, size_t nSize)
{
   bool bResult = false;

   if (pData != nullptr  &&  nSize > 0)
   {
      std::vector<uint8_t> aData (pData, pData + nSize);
      uint32_t             nSerial = 0;

      {
         std::lock_guard<std::mutex> lock (m_pImpl->m_pModel_Build->m_mutex);

         nSerial = ++m_pImpl->m_pModel_Build->m_nSerial;
         m_pImpl->m_pModel_Build->m_nJob++;
      }

      m_pImpl->m_pFabric->Scene ()->Engine ()->Queue_Post_Resource (new JOB_NODE_MODEL (m_pImpl->m_pModel_Build, nSerial, std::move (aData)));
      bResult = true;
   }

   return bResult;
}

void NODE::Source (const std::string& sSource)
{
   m_pImpl->Source (sSource);
}

std::string NODE::Source () const
{
   return m_pImpl->Source ();
}

bool NODE::Render (ENGINE* pEngine, int nWidth, int nHeight, float dDensity)
{
   return m_pImpl->Render (pEngine, nWidth, nHeight, dDensity);
}

void NODE::Panel_Want (SNEEZE::ENGINE* pEngine, int nWidth, int nHeight, float dDensity)
{
   m_pImpl->Panel_Want (pEngine, nWidth, nHeight, dDensity);
}

void NODE::Panel_Snapshot (const uint8_t*& pbPixels, int& nWidth, int& nHeight, uint32_t& nSerial) const
{
   m_pImpl->Panel_Snapshot (pbPixels, nWidth, nHeight, nSerial);
}

std::string NODE::Pointer (int nX, int nY, bool bDown, bool bUp)
{
   return m_pImpl->Pointer (nX, nY, bDown, bUp);
}

const uint8_t* NODE::Pixels () const
{
   return m_pImpl->Pixels ();
}

bool NODE::Panel_Stale (int nWidth, int nHeight) const
{
   return m_pImpl->Panel_Stale (nWidth, nHeight);
}

int NODE::Width () const
{
   return m_pImpl->Width ();
}

int NODE::Height () const
{
   return m_pImpl->Height ();
}

uint32_t NODE::Serial () const
{
   return m_pImpl->Serial ();
}
