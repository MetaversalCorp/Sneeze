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
#include "stb/stb_image.h"
#include "ui/Ui_Panel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>

using namespace SNEEZE;

using CONTAINER = SNEEZE::CONTAINER;

// A fetched resource is identified by its content, not its URL: a binary GLB
// begins with the ASCII magic "glTF", and a glTF JSON document begins (after any
// leading whitespace) with '{'. Image textures are binary and match neither, so
// anything else is decoded as a texture.
static bool IsGltf (const std::vector<uint8_t>& aData)
{
   bool bGltf = false;

   if (aData.size () >= 4  &&  aData[0] == 'g'  &&  aData[1] == 'l'  &&  aData[2] == 'T'  &&  aData[3] == 'F')
      bGltf = true;
   else
   {
      size_t nFirst = 0;
      while (nFirst < aData.size ()  &&  std::isspace (static_cast<unsigned char> (aData[nFirst])))
         nFirst++;

      bGltf = (nFirst < aData.size ()  &&  aData[nFirst] == '{');
   }

   return bGltf;
}

static MAT4 Mat4_Identity ()
{
   MAT4 m = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0, } };
   return m;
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

class NODE::Impl : public IFILE
{
public:
   Impl (NODE* pNode, FABRIC* pFabric, NODE* pNode_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object) :
      m_pNode              (pNode),
      m_pFabric            (pFabric),
      m_pNode_Parent       (pNode_Parent),
      m_pMap_Object        (pMap_Object),
      m_pFabric_Attachment (nullptr),
      m_pFile              (nullptr),
      m_bPrivate           (false),
      m_pRenderModel       (nullptr),
      m_bRenderModelReady  (false),
      m_dTime_Anim         (0.0),
      m_nClip_Anim         (0),
      m_bAnim_Clock        (false),
      m_bVrma_Fetch        (false),
      m_bAnim_Vrma         (false),
      m_nVrma_Slot         (0),
      m_abAnim_Vrma_Slot   {},
      m_pPanel             (nullptr)
   {
      // C++17 atomics are not value-initialized. A peer VRM with ARKit
      // mouth groups would otherwise apply garbage visemes on the first tick.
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

         if (Pod.Resource.sReference[0] != '\0')
         {
            if (Pod.Type.bSubtype == 255)
            {
               std::string sUrl = m_pFabric->Resolve (Pod.Resource.sReference);

               if (!sUrl.empty ())
               {
                  m_pFabric->Scene ()->Fabric_Spawn (m_pNode, sUrl);
               }
            }
            else
               Resource_Request ();
         }
      }
      else bResult = false;

      return bResult;
   }

   ~Impl ()
   {
      while (!m_apNode.empty ())
         m_pFabric->Container ()->Node_Close (m_apNode.back ()->ObjectIx ());

      if (m_pFabric_Attachment)
      {
         m_pFabric->Scene()->Fabric_Close(m_pFabric_Attachment);
         m_pFabric_Attachment = nullptr;
      }

      Resource_Release ();

      if (m_pNode_Parent)
         m_pNode_Parent->Node_Remove (m_pNode);
      else m_pFabric->Node_Root (nullptr);

      Gltf_Render_Model_Release (m_pRenderModel);
      m_pRenderModel = nullptr;
      delete m_pPanel;
   }

// -----------------------------------------------------------------------
// Resource management (fetch by URL, dispatch by content)
// -----------------------------------------------------------------------

   void Resource_Request ()
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;

      m_pMap_Object->GetPOD (Pod);
      if (m_pMap_Object  && Pod.Resource.sReference[0] != '\0')
if (strncmp (Pod.Resource.sReference, "action:", 7) != 0) // TODO: REMOVE THIS TEMPORARY!!!
         m_pFile = m_pFabric->Container ()->Cache ()->File_Open (m_pFabric->Resolve (Pod.Resource.sReference), this);
   }

   void Resource_Release ()
   {
      if (m_pFile)
      {
         m_pFile->Close ();
         m_pFile = nullptr;
      }
   }

   // A fetched resource is sniffed by content: a glTF model (binary GLB or glTF
   // JSON) becomes this node's render model; anything else is decoded as an
   // image texture on the map object.
   void Resource_Load (const std::vector<uint8_t>& aData, const std::string& sUrl)
   {
      if (IsGltf (aData))
         Gltf_Load (aData, sUrl);
      else Texture_Load (aData);
   }

   bool Gltf_Load (const std::vector<uint8_t>& aData, const std::string& sUrl)
   {
      bool bResult = false;
      GLTF_RENDER_MODEL* pModel = nullptr;

      if (Gltf_Render_Model_Acquire (sUrl, pModel))
      {
         Gltf_Render_Model (pModel);
         Vrma_Request ();
         bResult = true;
      }
      else
      {
         DEP::GLTF_MODEL model;
         std::string     sError;

         if (DEP::GLTF::Load (aData.data (), aData.size (), model, sError))
         {
            // Built in place -- MESH_DATA borrows into the model's own storage
            // -- then published into the process-wide URL cache and stored on
            // this node for the compositor.
            pModel = new GLTF_RENDER_MODEL ();

            if (Gltf_Render_Model_Build (std::move (model), Mat4_Identity (), *pModel))
            {
               Gltf_Render_Model_Publish (pModel, sUrl, pModel);
               Gltf_Render_Model (pModel);

               if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
               {
                  uint32_t nVertex = 0;
                  uint32_t nTextured = 0;
                  for (const MESH_DATA& mesh : pModel->aMesh)
                  {
                     nVertex += mesh.uCount_Vertex;
                     if (mesh.pbTexturePixels  &&  mesh.dimTexture.nW > 0  &&  mesh.dimTexture.nH > 0)
                     {
                        nTextured++;
                        if (nTextured == 1)
                        {
                           m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "GLTF",
                              "PBR draw metallic=" + std::to_string (mesh.fMetallic)
                              + " roughness=" + std::to_string (mesh.fRoughness)
                              + " albedo=" + std::to_string (mesh.dimTexture.nW) + "x" + std::to_string (mesh.dimTexture.nH)
                              + " " + sUrl);
                        }
                     }
                  }
                  m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "GLTF",
                     "loaded " + std::to_string (pModel->aMesh.size ()) + " draws, "
                     + std::to_string (nTextured) + " textured, "
                     + std::to_string (nVertex) + " vertices (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
               }

               Vrma_Request ();
               bResult = true;
            }
            else
            {
               delete pModel;
               if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
                  m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF",
                     "glTF produced no drawable primitives (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
            }
         }
         else if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
         {
            m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF",
               "glTF load failed (" + std::to_string (aData.size ()) + " bytes): " + sError + " " + sUrl);
         }
      }

      return bResult;
   }

   void Texture_Load (const std::vector<uint8_t>& aData)
   {
      int nW = 0, nH = 0, nChannels = 0;
      unsigned char* pPixels = stbi_load_from_memory (aData.data (), static_cast<int> (aData.size ()), &nW, &nH, &nChannels, 4);

      if (pPixels)
      {
         m_pMap_Object->SetTexture (pPixels, nW, nH);

         stbi_image_free (pPixels);
      }
   }

   void Vrma_Request ()
   {
      const std::string& sVrma = Resource_Supplementary ("vrma");
      if (!sVrma.empty ()  &&  m_pFabric  &&  m_pFabric->Container ()  &&  m_pFabric->Container ()->Cache ())
      {
         m_bVrma_Fetch = true;
         m_pFile = m_pFabric->Container ()->Cache ()->File_Open (m_pFabric->Resolve (sVrma), this);
         if (!m_pFile)
            m_bVrma_Fetch = false;
      }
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

   void Vrma_Load (const std::vector<uint8_t>& aData, const std::string& sUrl)
   {
      const GLTF_RENDER_MODEL* pModel = Gltf_Render_Model ();
      if (pModel)
      {
         DEP::GLTF_MODEL modelVrma;
         std::string     sError;

         if (DEP::GLTF::Load (aData.data (), aData.size (), modelVrma, sError))
         {
            DEP::GLTF_ANIMATION anim;
            if (Gltf_Vrma_Retarget (modelVrma, pModel->model, anim))
            {
               StripHipsTranslation (anim, pModel->model);
               m_Anim_Vrma = std::move (anim);
               m_dTime_Anim  = 0.0;
               m_bAnim_Clock = false;
               m_bAnim_Vrma.store (true, std::memory_order_release);
               if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
                  m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "GLTF",
                     "VRMA retargeted " + std::to_string (m_Anim_Vrma.aChannel.size ()) + " channels (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
            }
            else if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
               m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF",
                  "VRMA retarget produced no humanoid channels " + sUrl);
         }
         else if (m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
            m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF",
               "VRMA load failed (" + std::to_string (aData.size ()) + " bytes): " + sError + " " + sUrl);
      }
   }

   bool LoadVrmaBytes (const uint8_t* pData, size_t nLen, uint32_t nSlot)
   {
      if (!pData  ||  nLen == 0  ||  nSlot >= NODE::kVrmaSlotCount)
         return false;
      const GLTF_RENDER_MODEL* pModel = Gltf_Render_Model ();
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

   void OnFileReady (FILE* pFile) override
   {
      std::vector<uint8_t> aData;
      std::string          sUrl;
      const bool           bVrma = m_bVrma_Fetch;

      // Load the resource BEFORE relinquishing the file handle. m_pFile is the
      // barrier a concurrent teardown uses to synchronize -- while it is
      // non-null and the fetch-completion lock is held, ~Impl blocks in
      // Resource_Release (FILE::Close) until this callback returns. Nulling it
      // before the load would let the node be freed out from under
      // Resource_Load / Vrma_Load (use-after-free).
      if (m_pMap_Object)
      {
         pFile->ReadData (aData);
         sUrl = pFile->Url ();

         if (!aData.empty ())
         {
            if (bVrma)
               Vrma_Load (aData, sUrl);
            else
               Resource_Load (aData, sUrl);
         }
      }

      pFile->Close ();
      m_pFile = nullptr;
      m_bVrma_Fetch = false;
   }

   void OnFileFailed (FILE* pFile) override
   {
      const bool bVrma = m_bVrma_Fetch;
      pFile->Close ();
      m_pFile = nullptr;
      m_bVrma_Fetch = false;
      if (bVrma  &&  m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Engine ())
         m_pFabric->Scene ()->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "GLTF", "VRMA fetch failed");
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

   // glTF/GLB model: built on the network thread, published via
   // m_bRenderModelReady, and read on the compositor thread. Cached models are
   // refcounted by URL (Acquire/Release); the pointer is immutable once
   // published, so the acquire/release pair alone makes it safe to read
   // without a lock.
   const GLTF_RENDER_MODEL* Gltf_Render_Model () const
   {
      const GLTF_RENDER_MODEL* pResult = nullptr;

      if (m_bRenderModelReady.load (std::memory_order_acquire))
         pResult = m_pRenderModel;

      return pResult;
   }

   void Gltf_Render_Model (GLTF_RENDER_MODEL* pModel)
   {
      if (m_pRenderModel != pModel)
      {
         Gltf_Render_Model_Release (m_pRenderModel);
         m_pRenderModel = pModel;
         m_aBonePalette.clear ();
         m_aNode_Pose.clear ();
         m_aMeshWorld.clear ();
         if (pModel)
            m_aBonePalette = pModel->aBonePalette;
         m_dTime_Anim  = 0.0;
         m_nClip_Anim  = 0;
         m_bAnim_Clock = false;
         m_Anim_Vrma   = DEP::GLTF_ANIMATION ();
         m_bAnim_Vrma.store (false, std::memory_order_release);
         ClearVrmaBank ();
         m_bRenderModelReady.store (pModel != nullptr, std::memory_order_release);
         if (pModel  &&  m_pFabric  &&  m_pFabric->Scene ()  &&  m_pFabric->Scene ()->Context ()  &&  m_pFabric->Scene ()->Context ()->Viewport ())
            m_pFabric->Scene ()->Context ()->Viewport ()->Mesh_Notify ();
      }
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

   bool MeshWorld (uint32_t nDrawIx, MAT4& mWorld) const
   {
      bool bOk = false;

      if (nDrawIx < m_aMeshWorld.size ())
      {
         const MAT4F& mSrc = m_aMeshWorld[nDrawIx];
         for (int n = 0; n < 16; n++)
            mWorld.d[n] = mSrc.f[n];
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

   void Animation_Tick ()
   {
      if (m_pRenderModel)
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
            const int nDraw = Gltf_Render_ApplyLipSync (*m_pRenderModel, aW, 72);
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

      const GLTF_RENDER_MODEL* pModel = Gltf_Render_Model ();
      if (pModel)
      {
         const DEP::GLTF_MODEL& model = pModel->model;
         const DEP::GLTF_ANIMATION* pAnim = nullptr;
         if (m_bAnim_Vrma.load (std::memory_order_acquire)
          &&  m_nVrma_Slot < NODE::kVrmaSlotCount
          &&  m_abAnim_Vrma_Slot[m_nVrma_Slot])
            pAnim = &m_aAnim_Vrma_Bank[m_nVrma_Slot];
         else if (m_bAnim_Vrma.load (std::memory_order_acquire))
            pAnim = &m_Anim_Vrma;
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
      if (nRot > 0  &&  m_pRenderModel)
         Gltf_Render_ApplyHumanoidRotations (*m_pRenderModel, m_aNode_Pose, m_aBonePalette, &m_aMeshWorld, aRot, nRot);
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
   FILE*                               m_pFile;
   SEQLOCK                             m_Seqlock;

   bool                                m_bPrivate;

   std::vector<NODE*>                  m_apNode;
   mutable std::mutex                  m_mutex_pNode;

   GLTF_RENDER_MODEL*                  m_pRenderModel;
   std::atomic<bool>                   m_bRenderModelReady;
   std::vector<std::vector<float>>     m_aBonePalette;
   std::vector<DEP::GLTF_NODE>         m_aNode_Pose;
   std::vector<MAT4F>                  m_aMeshWorld;
   std::unordered_map<std::string, std::string> m_umpResource_Supplementary;
   double                              m_dTime_Anim;
   uint32_t                            m_nClip_Anim;
   std::chrono::steady_clock::time_point m_tpAnim;
   bool                                m_bAnim_Clock;
   bool                                m_bVrma_Fetch;
   DEP::GLTF_ANIMATION                 m_Anim_Vrma;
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
};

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

const GLTF_RENDER_MODEL* NODE::Gltf_Render_Model () const                     { return m_pImpl->Gltf_Render_Model (); }
void                     NODE::Gltf_Render_Model (GLTF_RENDER_MODEL* pModel)  { m_pImpl->Gltf_Render_Model (pModel);  }

bool NODE::LoadGltfBytes (const uint8_t* pData, size_t nLen, double& outScale)
{
   outScale = 1.0;
   if (!m_pImpl || !pData || nLen == 0) return false;
   std::vector<uint8_t> aData (pData, pData + nLen);
   static int nPick = 0;
   const std::string sKey = "walker-picked-" + std::to_string (++nPick);
   m_pImpl->Gltf_Load (aData, sKey);
   const GLTF_RENDER_MODEL* pModel = m_pImpl->Gltf_Render_Model ();
   double dFoot = 0.0;
   double dHeight = 0.0;
   if (WalkStandMetrics (dFoot, dHeight) && dHeight > 1e-3)
      outScale = 1.8 / dHeight;
   return pModel != nullptr;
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
   const GLTF_RENDER_MODEL* pModel = Gltf_Render_Model ();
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
         const double wy = mesh.mWorld.f[1] * px + mesh.mWorld.f[5] * py + mesh.mWorld.f[9] * pz + mesh.mWorld.f[13];
         const double wz = mesh.mWorld.f[2] * px + mesh.mWorld.f[6] * py + mesh.mWorld.f[10] * pz + mesh.mWorld.f[14];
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
   // Standing height is the long vertical axis. After Y-up to Z-up that is Z.
   // If the box is still Y-up, height is Y. Scaling by the short thickness
   // (the other axis) is what made the walker several times too tall.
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
   const GLTF_RENDER_MODEL* pModel = Gltf_Render_Model ();
   if (!pModel) return 0;
   // Floors, capsule decks, and rock tops are the contact the feet need.
   // Taking triangles in file order filled the old 80k cap with the first
   // meshes and dropped those surfaces, so the walker slid on the ground plane.
   std::vector<float> aFloor;
   std::vector<float> aWall;
   constexpr size_t kFloorCap = 250000;
   constexpr size_t kWallCap = 60000;
   for (const MESH_DATA& mesh : pModel->aMesh)
   {
      if (mesh.nSkin >= 0) continue;
      if (!mesh.pfPosition || !mesh.puIndex || mesh.uCount_Index < 3) continue;
      const MAT4F& m = mesh.mWorld;
      auto world = [&] (uint32_t v, float& x, float& y, float& z) {
         const float px = mesh.pfPosition[v * 3 + 0];
         const float py = mesh.pfPosition[v * 3 + 1];
         const float pz = mesh.pfPosition[v * 3 + 2];
         x = m.f[0] * px + m.f[4] * py + m.f[8]  * pz + m.f[12];
         y = m.f[1] * px + m.f[5] * py + m.f[9]  * pz + m.f[13];
         z = m.f[2] * px + m.f[6] * py + m.f[10] * pz + m.f[14];
      };
      const uint32_t nTri = mesh.uCount_Index / 3;
      for (uint32_t t = 0; t < nTri; ++t)
      {
         float p[3][3];
         for (int k = 0; k < 3; ++k)
            world (mesh.puIndex[t * 3 + k], p[k][0], p[k][1], p[k][2]);
         const float e1x = p[1][0] - p[0][0], e1y = p[1][1] - p[0][1], e1z = p[1][2] - p[0][2];
         const float e2x = p[2][0] - p[0][0], e2y = p[2][1] - p[0][1], e2z = p[2][2] - p[0][2];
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
            dest.push_back (p[k][0]);
            dest.push_back (p[k][1]);
            dest.push_back (p[k][2]);
         }
      }
   }
   xyz.insert (xyz.end (), aFloor.begin (), aFloor.end ());
   xyz.insert (xyz.end (), aWall.begin (), aWall.end ());
   return (aFloor.size () + aWall.size ()) / 9;
}

const std::string& NODE::Resource_Supplementary (const std::string& sKey) const
{
   return m_pImpl->Resource_Supplementary (sKey);
}

void NODE::Resource_Supplementary (const std::string& sKey, const std::string& sReference)
{
   m_pImpl->Resource_Supplementary (sKey, sReference);
}

const float* NODE::BonePalette (uint32_t nSkin, uint32_t& nBone) const
{
   return m_pImpl->BonePalette (nSkin, nBone);
}

void NODE::BonePalette (uint32_t nSkin, const float* pfMatrix, uint32_t nBone)
{
   m_pImpl->BonePalette (nSkin, pfMatrix, nBone);
}

bool NODE::MeshWorld (uint32_t nDrawIx, MAT4& mWorld) const
{
   return m_pImpl->MeshWorld (nDrawIx, mWorld);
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
      // Every load needs its own cache key; stores on different threads can
      // call this at once.
      static std::atomic<uint32_t> s_nModel (0);
      std::vector<uint8_t> aData (pData, pData + nSize);

      bResult = m_pImpl->Gltf_Load (aData, "memory:model/" + std::to_string (++s_nModel));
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

std::string NODE::Pointer (int nX, int nY, bool bDown, bool bUp)
{
   return m_pImpl->Pointer (nX, nY, bDown, bUp);
}

const uint8_t* NODE::Pixels () const
{
   return m_pImpl->Pixels ();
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
