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

#include "resource/Resource.h"
#include "resource/Tileset.h"
#include "context/viewport/Viewport.h"
#include "control/Control.h"
#include "Network.h"
#include "Sneeze.h"
#include "scene/UrlResolve.h"
#include "stb/stb_image.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <unordered_map>
#include <vector>

using namespace SNEEZE;
using namespace ECLIPS3;

static bool Magic_Is (const std::vector<uint8_t>& aData, char c0, char c1, char c2, char c3)
{
   return aData.size () >= 4  &&  aData[0] == static_cast<uint8_t> (c0)  &&  aData[1] == static_cast<uint8_t> (c1)  &&  aData[2] == static_cast<uint8_t> (c2)  &&  aData[3] == static_cast<uint8_t> (c3);
}

// A JSON document, after a BOM and leading whitespace. A 3D Tiles tileset and
// a glTF JSON both start this way; the tileset reader decides which it is.
static bool Json_Start (const std::vector<uint8_t>& aData, size_t& nStart)
{
   nStart = 0;

   if (aData.size () >= 3  &&  aData[0] == 0xEF  &&  aData[1] == 0xBB  &&  aData[2] == 0xBF)
      nStart = 3;

   while (nStart < aData.size ()  &&  std::isspace (static_cast<unsigned char> (aData[nStart])))
      nStart++;

   return nStart < aData.size ()  &&  aData[nStart] == '{';
}

// The parsed source plus the render streams come to about twice the file;
// decoded textures are counted as they are.
static size_t Model_Bytes (const GLTF_RENDER_MODEL* pModel, size_t nFile);

// The glTF scene a URL ending in #scene=N asks for; -1 (the file's default)
// for anything else, including an index too large to be real.
static int Scene_Index (const std::string& sUrl)
{
   int    nScene = -1;
   size_t nHash  = sUrl.rfind ('#');

   if (nHash != std::string::npos  &&  sUrl.compare (nHash + 1, 6, "scene=") == 0)
   {
      size_t nPos   = nHash + 7;
      int    nValue = 0;
      bool   bDigit = false;
      bool   bRange = true;

      while (nPos < sUrl.size ()  &&  sUrl[nPos] >= '0'  &&  sUrl[nPos] <= '9')
      {
         bDigit = true;
         bRange = bRange  &&  nValue < 100000;
         if (bRange)
            nValue = nValue * 10 + (sUrl[nPos] - '0');
         nPos++;
      }

      if (bDigit  &&  bRange  &&  nPos == sUrl.size ())
         nScene = nValue;
   }

   return nScene;
}

// A glTF that names external buffers or images cannot be built until they have
// been read. With no pExternal, such a glTF builds nothing and reports what it
// needs in paNeed; the caller reads those files and builds again.

static RESOURCE* Build_Gltf (SNEEZE::ENGINE* pEngine, const uint8_t* pData, size_t nLen, const DMATRIX44& mPlacement, const std::string& sUrl, bool bLit, const DEP::GLTF_EXTERNAL_MAP* pExternal, std::vector<DEP::GLTF_EXTERNAL>* paNeed)
{
   RESOURCE*   pResource = nullptr;
   std::string sError;
   DEP::GLTF_MODEL model;
   bool        bNeed = false;
   const int   nScene = Scene_Index (sUrl);

   if (pExternal == nullptr  &&  paNeed != nullptr  &&  pData != nullptr  &&  nLen > 0)
   {
      std::vector<DEP::GLTF_EXTERNAL> aExternal;

      if (DEP::GLTF::External_List (pData, nLen, aExternal, sError)  &&  !aExternal.empty ())
      {
         *paNeed = std::move (aExternal);
         bNeed   = true;
      }
   }

   if (!bNeed)
   {
      if (pData != nullptr  &&  nLen > 0  &&  DEP::GLTF::Load (pData, nLen, model, sError, pExternal, nScene))
      {
         // 3D Tiles content is lit by the scene's lights even when its
         // materials say unlit (photogrammetry bakes its daylight in). Before
         // the render build, so an unlit source is not given the unlit UV
         // flip and is then shaded by the lit material.
         if (bLit)
         {
            for (auto& Material : model.aMaterial)
               Material.bUnlit = false;
         }

         GLTF_RENDER_MODEL* pModel = new GLTF_RENDER_MODEL ();
         size_t             nFile  = nLen;

         if (pExternal)
         {
            for (const auto& Entry : *pExternal)
               nFile += Entry.second ? Entry.second->size () : 0;
         }

         if (Gltf_Render_Model_Build (std::move (model), mPlacement, *pModel, pExternal))
         {
            if (bLit)
               Gltf_Tile_Normals (*pModel);

            pResource = new RESOURCE ();

            pResource->eKind  = kRESOURCE_KIND_MODEL;
            pResource->pModel = pModel;
            pResource->nBytes = Model_Bytes (pModel, nFile);
         }
         else
         {
            delete pModel;

            pEngine->Log (IENGINE::kLOGLEVEL_Error, "GLTF", "glTF produced no drawable primitives (" + std::to_string (nLen) + " bytes) " + sUrl);
         }
      }
      else
         pEngine->Log (IENGINE::kLOGLEVEL_Error, "GLTF", "glTF load failed (" + std::to_string (nLen) + " bytes): " + sError + " " + sUrl);
   }

   return pResource;
}

static size_t Model_Bytes (const GLTF_RENDER_MODEL* pModel, size_t nFile)
{
   size_t nBytes = nFile * 2;

   for (const std::vector<uint8_t>& aPixel : pModel->aTexturePixel)
      nBytes += aPixel.size ();

   for (const std::unique_ptr<GLTF_RENDER_MODEL>& pPackaged : pModel->aPackaged)
      nBytes += Model_Bytes (pPackaged.get (), 0);

   return nBytes;
}

static void Resource_Free (RESOURCE* pResource)
{
   if (pResource)
   {
      if (pResource->pbPixel)
         stbi_image_free (pResource->pbPixel);

      delete pResource->pModel;
      delete pResource->pTileset;
      delete pResource->paBytes;
      delete pResource->pGltf;
      delete pResource->pAnimation;
      delete pResource;
   }
}

namespace SNEEZE
{
   // ---------------------------------------------------------------------------
   // RESOURCE_LOAD -- one file on its way to becoming a resource: opened through
   // its cache, read and closed in its ready callback, then built on a RESOURCE
   // agent. Every field is under the manager's lock.
   // ---------------------------------------------------------------------------

   class RESOURCE_LOAD : public IFILE
   {
   public:
      enum eSTATE
      {
         kSTATE_PENDING,
         kSTATE_DEPS,        // read, waiting for the files it names (m_aDep)
         kSTATE_DONE,
         kSTATE_FAILED,
      };

      // A file this one names (a glTF's .bin or image), read as its own load
      // through the same cache and held until this load has built.
      struct DEP
      {
         std::string    sUri;
         std::string    sUrl;
         bool           bBuffer = false;
         bool           bDone   = false;
         bool           bFailed = false;
         RESOURCE_HOLD  Hold;
      };

      RESOURCE_LOAD (RESOURCE_MANAGER::Impl* pImpl, CACHE* pCache, const std::string& sUrl, eRESOURCE_READ eRead, const std::string& sKey) :
         m_pImpl      (pImpl),
         m_pCache     (pCache),
         m_sUrl       (sUrl),
         m_eRead      (eRead),
         m_sKey       (sKey),
         m_pFile      (nullptr),
         m_bFile_Done (false),
         m_bCancelled (false),
         m_nFile_Busy (0),
         m_nJob       (0),
         m_nHold      (0),
         m_eState     (kSTATE_PENDING),
         m_pResource  (nullptr)
      {
      }

      void OnFileReady  (SNEEZE::FILE* pFile) override;
      void OnFileFailed (SNEEZE::FILE* pFile) override;

      RESOURCE_MANAGER::Impl*                m_pImpl;
      CACHE*                                 m_pCache;
      std::string                            m_sUrl;
      eRESOURCE_READ                         m_eRead;
      std::string                            m_sKey;          // key in the joinable-load index
      SNEEZE::FILE*                          m_pFile;         // open, waiting for its callback
      bool                                   m_bFile_Done;    // the file was taken (by its callback, a cancel or shutdown)
      bool                                   m_bCancelled;    // its cache is closing, or every hold left
      int                                    m_nFile_Busy;    // threads using the file outside the lock
      int                                    m_nJob;          // jobs posted for it, not yet finished
      int                                    m_nHold;         // holds waiting on it
      eSTATE                                 m_eState;
      std::vector<DEP>                       m_aDep;
      std::vector<uint8_t>                   m_aData;         // DEPS: the file's bytes, parked until m_aDep is read
      std::string                            m_sKey_Resource; // DEPS: the file's identity, for the resource it builds
      bool                                   m_bDep_Ready     = false;   // m_aDep is read; the next build uses it
      bool                                   m_bLocal         = false;   // a local file its asker may read
      RESOURCE*                              m_pResource;     // DONE: one reference, handed on to its holds
      std::chrono::steady_clock::time_point  m_tpFailed;
   };

   class JOB_RESOURCE_OPEN : public JOB_RESOURCE
   {
   public:
      JOB_RESOURCE_OPEN (RESOURCE_MANAGER::Impl* pImpl, RESOURCE_LOAD* pLoad) : m_pImpl (pImpl), m_pLoad (pLoad) {}
      void Execute () override;

   private:
      RESOURCE_MANAGER::Impl*  m_pImpl;
      RESOURCE_LOAD*           m_pLoad;
   };

   class JOB_RESOURCE_BUILD : public JOB_RESOURCE
   {
   public:
      JOB_RESOURCE_BUILD (RESOURCE_MANAGER::Impl* pImpl, RESOURCE_LOAD* pLoad, const std::string& sKey, std::vector<uint8_t>&& aData) : m_pImpl (pImpl), m_pLoad (pLoad), m_sKey (sKey), m_aData (std::move (aData)) {}
      void Execute () override;

   private:
      RESOURCE_MANAGER::Impl*  m_pImpl;
      RESOURCE_LOAD*           m_pLoad;
      std::string              m_sKey;
      std::vector<uint8_t>     m_aData;
   };

   class JOB_RESOURCE_RETARGET : public JOB_RESOURCE
   {
   public:
      JOB_RESOURCE_RETARGET (RESOURCE_MANAGER::Impl* pImpl, RESOURCE* pResource, RESOURCE* pModel, RESOURCE* pAnimation) : m_pImpl (pImpl), m_pResource (pResource), m_pModel (pModel), m_pAnimation (pAnimation) {}
      void Execute () override;

   private:
      RESOURCE_MANAGER::Impl*  m_pImpl;
      RESOURCE*                m_pResource;
      RESOURCE*                m_pModel;
      RESOURCE*                m_pAnimation;
   };
}

/***********************************************************************************************************************************
**  Impl Class
***********************************************************************************************************************************/

class SNEEZE::RESOURCE_MANAGER::Impl
{
public:
   Impl (ENGINE* pEngine) :
      m_pEngine       (pEngine),
      m_bShutdown     (false),
      m_qwSerial_Next (0),
      m_nJob          (0)
   {
   }

   // Shutdown follows the engine's contexts, so every cache is already closed
   // and every hold released; what is left is jobs still queued and resources
   // kept for reuse.
   ~Impl ()
   {
      std::vector<RESOURCE_LOAD*> apLoad_Close;
      std::vector<SNEEZE::FILE*>  apFile;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         m_bShutdown = true;

         for (RESOURCE_LOAD* pLoad : m_apLoad)
            File_Take (pLoad, apLoad_Close, apFile);
      }

      for (SNEEZE::FILE* pFile : apFile)
         pFile->Close ();

      {
         std::unique_lock<std::mutex> lock (m_mx);

         for (RESOURCE_LOAD* pLoad : apLoad_Close)
            pLoad->m_nFile_Busy--;

         m_cv.wait (lock, [this] { return m_nJob == 0  &&  std::none_of (m_apLoad.begin (), m_apLoad.end (), [] (const RESOURCE_LOAD* pLoad) { return pLoad->m_nFile_Busy > 0; }); });
      }

      for (RESOURCE_LOAD* pLoad : m_apLoad)
         delete pLoad;

      for (RESOURCE* pResource : m_apResource)
         Resource_Free (pResource);
   }

   const RESOURCE* Want (RESOURCE_HOLD& Hold, CACHE* pCache, const std::string& sUrl, eRESOURCE_READ eRead, bool bLocal)
   {
      const RESOURCE*            pResult;
      std::vector<JOB_RESOURCE*> apJob;

      bLocal = bLocal  &&  UrlResolve::IsFile (sUrl);

      if (Hold.pCache != pCache  ||  Hold.sUrl != sUrl  ||  Hold.eRead != eRead  ||  Hold.bLocal != bLocal)
      {
         Release (Hold);

         Hold.pCache = pCache;
         Hold.sUrl   = sUrl;
         Hold.eRead  = eRead;
         Hold.bLocal = bLocal;
      }

      {
         std::lock_guard<std::mutex> lock (m_mx);

         pResult = Want_Locked (Hold, apJob);
      }

      for (JOB_RESOURCE* pJob : apJob)
         m_pEngine->Queue_Post_Resource (pJob);

      return pResult;
   }

   const RESOURCE* Want_Retarget (RESOURCE_HOLD& Hold, const RESOURCE* pModel, const RESOURCE* pAnimation)
   {
      const RESOURCE*         pResult = nullptr;
      JOB_RESOURCE_RETARGET*  pJob    = nullptr;

      if (Hold.pResource  &&  (Hold.pResource->qwSerial_Model != pModel->qwSerial  ||  Hold.pResource->qwSerial_Animation != pAnimation->qwSerial))
         Release (Hold);

      {
         std::lock_guard<std::mutex> lock (m_mx);

         if (Hold.pResource == nullptr  &&  !m_bShutdown  &&  pModel->eKind == kRESOURCE_KIND_MODEL  &&  pAnimation->eKind == kRESOURCE_KIND_ANIMATION)
         {
            std::string sKey = "retarget\n" + std::to_string (pModel->qwSerial) + "\n" + std::to_string (pAnimation->qwSerial);

            std::unordered_map<std::string, RESOURCE*>::iterator it = m_umpResource.find (sKey);

            if (it != m_umpResource.end ())
               Hold.pResource = it->second;
            else
            {
               // The sources are the manager's own; the job keeps them alive.
               RESOURCE* pModel_Source     = const_cast<RESOURCE*> (pModel);
               RESOURCE* pAnimation_Source = const_cast<RESOURCE*> (pAnimation);

               Hold.pResource = new RESOURCE ();

               Hold.pResource->eKind              = kRESOURCE_KIND_RETARGET;
               Hold.pResource->qwSerial           = ++m_qwSerial_Next;
               Hold.pResource->qwSerial_Model     = pModel->qwSerial;
               Hold.pResource->qwSerial_Animation = pAnimation->qwSerial;
               Hold.pResource->sKey               = sKey;
               Hold.pResource->bReady             = false;
               Hold.pResource->nRef               = 1;

               m_apResource.push_back (Hold.pResource);
               m_umpResource[sKey] = Hold.pResource;

               pModel_Source->nRef++;
               pAnimation_Source->nRef++;
               m_nJob++;
               pJob = new JOB_RESOURCE_RETARGET (this, Hold.pResource, pModel_Source, pAnimation_Source);
            }

            Hold.pResource->nRef++;
         }

         if (Hold.pResource  &&  Hold.pResource->bReady)
            pResult = Hold.pResource;
      }

      if (pJob)
         m_pEngine->Queue_Post_Resource (pJob);

      return pResult;
   }

   void Release (RESOURCE_HOLD& Hold)
   {
      std::lock_guard<std::mutex> lock (m_mx);

      Hold_Release_Locked (Hold);
   }

   bool IsFailed (const RESOURCE_HOLD& Hold)
   {
      std::lock_guard<std::mutex> lock (m_mx);

      return Hold.pResource == nullptr  &&  Hold.pLoad != nullptr  &&  Hold.pLoad->m_eState == RESOURCE_LOAD::kSTATE_FAILED;
   }

   void Session_Fail (const std::string& sSession)
   {
      if (!sSession.empty ())
      {
         std::lock_guard<std::mutex> lock (m_mxSession);

         bool bHave = false;

         for (const std::string& sPending : m_asSession)
         {
            if (sPending == sSession)
               bHave = true;
         }

         if (!bHave)
            m_asSession.push_back (sSession);
      }
   }

   void Session_Take (std::vector<std::string>& aSession)
   {
      std::lock_guard<std::mutex> lock (m_mxSession);

      aSession.swap (m_asSession);
      m_asSession.clear ();
   }

   bool Session_Refresh (const std::string& sUrl)
   {
      std::lock_guard<std::mutex> lock (m_mxSession);

      std::chrono::steady_clock::time_point tpNow = std::chrono::steady_clock::now ();
      bool bAllow = true;
      std::unordered_map<std::string, std::chrono::steady_clock::time_point>::iterator it = m_mapRefresh.find (sUrl);

      if (it != m_mapRefresh.end ()  &&  tpNow - it->second < std::chrono::seconds (SESSION_REFRESH_SEC))
         bAllow = false;
      else
         m_mapRefresh[sUrl] = tpNow;

      return bAllow;
   }

   void Frame_End ()
   {
      std::vector<RESOURCE*> apFree;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         std::chrono::steady_clock::time_point tpNow = std::chrono::steady_clock::now ();
         size_t                                nBytes_Unused = 0;

         for (size_t n = 0; n < m_apResource.size (); )
         {
            RESOURCE* pResource = m_apResource[n];

            if (pResource->nRef == 0  &&  (pResource->sKey.empty ()  ||  tpNow - pResource->tpRelease >= std::chrono::seconds (RESOURCE_RETAIN_SEC)))
               apFree.push_back (Resource_Remove (n));
            else
            {
               if (pResource->nRef == 0)
                  nBytes_Unused += pResource->nBytes;
               n++;
            }
         }

         bool bOver = true;

         while (bOver  &&  nBytes_Unused > static_cast<size_t> (RESOURCE_MEMORY_MAX_MB) * 1024 * 1024)
         {
            size_t nOldest = m_apResource.size ();

            for (size_t n = 0; n < m_apResource.size (); n++)
            {
               if (m_apResource[n]->nRef == 0  &&  (nOldest == m_apResource.size ()  ||  m_apResource[n]->tpRelease < m_apResource[nOldest]->tpRelease))
                  nOldest = n;
            }

            if (nOldest < m_apResource.size ())
            {
               nBytes_Unused -= m_apResource[nOldest]->nBytes;
               apFree.push_back (Resource_Remove (nOldest));
            }
            else bOver = false;
         }
      }

      for (RESOURCE* pResource : apFree)
         Resource_Free (pResource);
   }

   const RESOURCE* Own (GLTF_RENDER_MODEL* pModel)
   {
      RESOURCE* pResource = nullptr;

      if (pModel)
      {
         std::lock_guard<std::mutex> lock (m_mx);

         pResource = new RESOURCE ();

         pResource->eKind    = kRESOURCE_KIND_MODEL;
         pResource->qwSerial = ++m_qwSerial_Next;
         pResource->pModel   = pModel;
         pResource->nRef     = 1;
         pResource->nBytes   = Model_Bytes (pModel, 0);

         m_apResource.push_back (pResource);
      }

      return pResource;
   }

   void Own_Release (const RESOURCE* pResource)
   {
      if (pResource)
      {
         std::lock_guard<std::mutex> lock (m_mx);

         Ref_Release (const_cast<RESOURCE*> (pResource));
      }
   }

   // A load waiting on its file callback could be called back after the cache
   // has gone, so its file is taken and closed here; a load whose file is in
   // use on another thread (an open in progress, a callback reading it) is
   // waited out. This wait shares the existing completion wait's limit: it
   // must not run on a thread whose own fetch completion holds the lock of an
   // asset one of these loads is opening.
   void Cache_Close (CACHE* pCache)
   {
      std::vector<RESOURCE_LOAD*> apLoad_Close;
      std::vector<SNEEZE::FILE*>  apFile;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         for (RESOURCE_LOAD* pLoad : m_apLoad)
         {
            if (pLoad->m_pCache == pCache)
            {
               pLoad->m_bCancelled = true;
               Load_Unindex (pLoad);
               File_Take (pLoad, apLoad_Close, apFile);
            }
         }
      }

      for (SNEEZE::FILE* pFile : apFile)
         pFile->Close ();

      {
         std::unique_lock<std::mutex> lock (m_mx);

         for (RESOURCE_LOAD* pLoad : apLoad_Close)
         {
            pLoad->m_nFile_Busy--;
            Load_Free_Check (pLoad);
         }

         m_cv.wait (lock, [this, pCache] { return std::none_of (m_apLoad.begin (), m_apLoad.end (), [pCache] (const RESOURCE_LOAD* pLoad) { return pLoad->m_pCache == pCache  &&  pLoad->m_nFile_Busy > 0; }); });
      }
   }

   // -----------------------------------------------------------------------
   // Load steps (RESOURCE agents and file callbacks)
   // -----------------------------------------------------------------------

   void Load_Open (RESOURCE_LOAD* pLoad)
   {
      bool          bOpen;
      bool          bFailed = false;
      SNEEZE::FILE* pFile_Close = nullptr;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         Load_Abandon_Check (pLoad);
         bOpen = !m_bShutdown  &&  !pLoad->m_bCancelled;
         if (bOpen)
            pLoad->m_nFile_Busy++;
      }

      if (bOpen)
      {
         // The callback may run, on a fetch agent, before File_Open returns.
         SNEEZE::FILE* pFile = pLoad->m_pCache->File_Open (pLoad->m_sUrl, std::string (), REQUEST (), pLoad, pLoad->m_bLocal);

         {
            std::lock_guard<std::mutex> lock (m_mx);

            if (!pLoad->m_bFile_Done)
            {
               if (pFile == nullptr)
               {
                  pLoad->m_bFile_Done = true;
                  bFailed = !pLoad->m_bCancelled  &&  !m_bShutdown;
                  if (bFailed)
                     Load_Fail (pLoad);
               }
               else if (pLoad->m_bCancelled  ||  m_bShutdown)
               {
                  pLoad->m_bFile_Done = true;
                  pFile_Close = pFile;
               }
               else pLoad->m_pFile = pFile;
            }
         }

         if (pFile_Close)
            pFile_Close->Close ();

         if (bFailed)
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "RESOURCE", "open failed " + pLoad->m_sUrl);
      }

      {
         std::lock_guard<std::mutex> lock (m_mx);

         if (bOpen)
            pLoad->m_nFile_Busy--;

         pLoad->m_nJob--;
         m_nJob--;
         Load_Free_Check (pLoad);
      }

      m_cv.notify_all ();
   }

   // The file is read and closed here, at once, and nothing else keeps it. A
   // file matching a resource already built (same asset index, creation time
   // and size) is not read at all.
   void Load_File (RESOURCE_LOAD* pLoad, SNEEZE::FILE* pFile, bool bReady)
   {
      bool bTake;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         bTake = !pLoad->m_bFile_Done;
         if (bTake)
         {
            pLoad->m_bFile_Done = true;
            pLoad->m_pFile      = nullptr;
            pLoad->m_nFile_Busy++;
         }
      }

      if (bTake)
      {
         std::string           sUrl = pLoad->m_sUrl;
         std::string           sKey;
         std::vector<uint8_t>  aData;
         bool                  bRead   = false;
         bool                  bFailed = false;
         JOB_RESOURCE_BUILD*   pJob    = nullptr;

         if (bReady)
            sKey = Key_Resource (pLoad->m_eRead, sUrl, pFile->AssetIx (), pFile->CreatedTime (), pFile->SizeBytes ());

         {
            std::lock_guard<std::mutex> lock (m_mx);

            Load_Abandon_Check (pLoad);
            if (!pLoad->m_bCancelled  &&  !m_bShutdown)
            {
               if (bReady)
               {
                  std::unordered_map<std::string, RESOURCE*>::iterator it = m_umpResource.find (sKey);

                  if (it != m_umpResource.end ())
                     Load_Done (pLoad, it->second);
                  else bRead = true;
               }
               else
               {
                  Load_Fail (pLoad);
                  bFailed = true;
               }
            }
         }

         long nHttp = 0;

         if (bRead)
            pFile->ReadData (aData);
         else if (pFile)
            nHttp = pFile->HttpStatus ();

         pFile->Close ();

         {
            std::lock_guard<std::mutex> lock (m_mx);

            Load_Abandon_Check (pLoad);
            if (bRead  &&  !pLoad->m_bCancelled  &&  !m_bShutdown)
            {
               if (!aData.empty ())
               {
                  pLoad->m_nJob++;
                  m_nJob++;
                  pJob = new JOB_RESOURCE_BUILD (this, pLoad, sKey, std::move (aData));
               }
               else
               {
                  Load_Fail (pLoad);
                  bFailed = true;
               }
            }

            pLoad->m_nFile_Busy--;
            Load_Free_Check (pLoad);
         }

         m_cv.notify_all ();

         if (pJob)
            m_pEngine->Queue_Post_Resource (pJob);

         if (bFailed)
         {
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "RESOURCE", "fetch failed " + sUrl);

            std::string sSession;

            if (nHttp == 400)
            {
               UrlResolve::PARTS Parts = UrlResolve::Parse (sUrl);
               std::string       sParam;

               if (Parts.bQuery  &&  UrlResolve::Query_Find (Parts.sQuery, "session", sParam))
               {
                  size_t nEq = sParam.find ('=');

                  if (nEq != std::string::npos  &&  nEq + 1 < sParam.size ())
                     sSession = sParam.substr (nEq + 1);
               }
            }

            if (!sSession.empty ())
               Session_Fail (sSession);
         }
      }
   }

   void Load_Build (RESOURCE_LOAD* pLoad, const std::string& sKey, const std::vector<uint8_t>& aData)
   {
      bool                            bBuild;
      bool                            bExternal = false;
      RESOURCE*                       pResource = nullptr;
      RESOURCE*                       pFree     = nullptr;
      std::vector<DEP::GLTF_EXTERNAL> aNeed;
      DEP::GLTF_EXTERNAL_MAP          mapExternal;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         Load_Abandon_Check (pLoad);
         bBuild = !m_bShutdown  &&  !pLoad->m_bCancelled;

         // The files it names are held by this load until it has built, so the
         // pointers stay valid outside the lock.
         if (bBuild  &&  pLoad->m_bDep_Ready)
         {
            bExternal = true;

            for (const RESOURCE_LOAD::DEP& Dep : pLoad->m_aDep)
            {
               if (Dep.Hold.pResource  &&  Dep.Hold.pResource->eKind == kRESOURCE_KIND_BYTES  &&  Dep.Hold.pResource->paBytes)
                  mapExternal[Dep.sUri] = Dep.Hold.pResource->paBytes;
            }
         }
      }

      if (bBuild)
         pResource = Build (pLoad->m_eRead, pLoad->m_sUrl, aData, bExternal ? &mapExternal : nullptr, &aNeed);

      {
         std::lock_guard<std::mutex> lock (m_mx);

         if (pResource  &&  m_bShutdown)
            pFree = pResource;
         else if (pResource)
         {
            std::unordered_map<std::string, RESOURCE*>::iterator it = m_umpResource.find (sKey);

            if (it != m_umpResource.end ())
            {
               pFree     = pResource;
               pResource = it->second;
            }
            else
            {
               pResource->qwSerial  = ++m_qwSerial_Next;
               pResource->sKey      = sKey;
               pResource->tpRelease = std::chrono::steady_clock::now ();

               m_apResource.push_back (pResource);
               m_umpResource[sKey] = pResource;
            }

            Load_Done (pLoad, pResource);
            Deps_Release (pLoad);
         }
         else if (bBuild  &&  !aNeed.empty ()  &&  !pLoad->m_bCancelled)
         {
            // The file names others (a glTF's .bin and images). Park its
            // bytes and read those through the same cache; the next ask for
            // this resource posts the build again once they are in.
            pLoad->m_aData         = aData;
            pLoad->m_sKey_Resource = sKey;

            bool bDep = true;

            for (const DEP::GLTF_EXTERNAL& Need : aNeed)
            {
               RESOURCE_LOAD::DEP Dep;

               Dep.sUri         = Need.sUri;
               Dep.sUrl         = Dep_Url (pLoad->m_sUrl, Need.sUri);
               Dep.bBuffer      = Need.bBuffer;
               Dep.Hold.pCache  = pLoad->m_pCache;
               Dep.Hold.sUrl    = Dep.sUrl;
               Dep.Hold.eRead   = kRESOURCE_READ_BYTES;
               Dep.Hold.bLocal  = pLoad->m_bLocal  &&  UrlResolve::IsFile (Dep.sUrl);

               if (Dep.sUrl.empty ())
                  bDep = false;
               else
                  pLoad->m_aDep.push_back (std::move (Dep));
            }

            if (bDep)
               pLoad->m_eState = RESOURCE_LOAD::kSTATE_DEPS;
            else
            {
               Load_Fail (pLoad);
               Deps_Release (pLoad);
            }
         }
         else if (bBuild)
         {
            Load_Fail (pLoad);
            Deps_Release (pLoad);
         }

         pLoad->m_nJob--;
         m_nJob--;
         Load_Free_Check (pLoad);
      }

      m_cv.notify_all ();

      Resource_Free (pFree);
   }

   void Retarget_Build (RESOURCE* pResource, RESOURCE* pModel, RESOURCE* pAnimation)
   {
      bool                 bBuild;
      DEP::GLTF_ANIMATION* pRetarget = nullptr;

      {
         std::lock_guard<std::mutex> lock (m_mx);

         bBuild = !m_bShutdown;
      }

      if (bBuild)
      {
         pRetarget = new DEP::GLTF_ANIMATION ();

         if (Gltf_Vrma_Retarget (*pAnimation->pGltf, pModel->pModel->model, *pRetarget))
            m_pEngine->Log (IENGINE::kLOGLEVEL_Trace, "GLTF", "VRMA retargeted " + std::to_string (pRetarget->aChannel.size ()) + " channels");
         else
         {
            delete pRetarget;
            pRetarget = nullptr;

            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "GLTF", "VRMA retarget produced no humanoid channels");
         }
      }

      {
         std::lock_guard<std::mutex> lock (m_mx);

         pResource->pAnimation = pRetarget;
         pResource->bReady     = (pRetarget != nullptr);

         Ref_Release (pResource);
         Ref_Release (pModel);
         Ref_Release (pAnimation);
         m_nJob--;
      }

      m_cv.notify_all ();
   }

private:
   // -----------------------------------------------------------------------
   // Helpers (under m_mx, except Build)
   // -----------------------------------------------------------------------

   // Want, with the lock held: Hold's cache, URL and read are set. Jobs it
   // creates are returned for the caller to post once the lock is released.
   const RESOURCE* Want_Locked (RESOURCE_HOLD& Hold, std::vector<JOB_RESOURCE*>& apJob)
   {
      if (Hold.pResource == nullptr  &&  Hold.pCache != nullptr  &&  !Hold.sUrl.empty ()  &&  !m_bShutdown)
      {
         std::chrono::steady_clock::time_point tpNow = std::chrono::steady_clock::now ();

         if (Hold.pLoad  &&  Load_IsRetry (Hold.pLoad, tpNow))
         {
            Load_Detach (Hold.pLoad);
            Hold.pLoad = nullptr;
         }

         if (Hold.pLoad == nullptr)
         {
            std::string sKey = Key_Load (Hold.pCache, Hold.sUrl, Hold.eRead);

            // A refused asker never joins a granted one's load.
            if (Hold.bLocal)
               sKey = "local\n" + sKey;

            std::unordered_map<std::string, RESOURCE_LOAD*>::iterator it = m_umpLoad.find (sKey);

            if (it != m_umpLoad.end ()  &&  !Load_IsRetry (it->second, tpNow))
               Hold.pLoad = it->second;
            else
            {
               Hold.pLoad = new RESOURCE_LOAD (this, Hold.pCache, Hold.sUrl, Hold.eRead, sKey);
               Hold.pLoad->m_bLocal = Hold.bLocal;

               m_apLoad.push_back (Hold.pLoad);
               m_umpLoad[sKey] = Hold.pLoad;

               Hold.pLoad->m_nJob++;
               m_nJob++;
               apJob.push_back (new JOB_RESOURCE_OPEN (this, Hold.pLoad));
            }

            Hold.pLoad->m_nHold++;
         }

         if (Hold.pLoad->m_eState == RESOURCE_LOAD::kSTATE_DEPS)
            Deps_Poll (Hold.pLoad, apJob);

         if (Hold.pLoad->m_eState == RESOURCE_LOAD::kSTATE_DONE)
         {
            Hold.pResource = Hold.pLoad->m_pResource;
            Hold.pResource->nRef++;

            Load_Detach (Hold.pLoad);
            Hold.pLoad = nullptr;
         }
      }

      return Hold.pResource;
   }

   void Hold_Release_Locked (RESOURCE_HOLD& Hold)
   {
      if (Hold.pResource)
         Ref_Release (Hold.pResource);

      if (Hold.pLoad)
         Load_Detach (Hold.pLoad);

      Hold = RESOURCE_HOLD ();
   }

   // A load waiting for the files it names asks for them each time its holder
   // asks (the holder is the compositor, every frame it wants the resource).
   // Once all are read the build is posted again; a buffer that failed fails
   // the load, an image that failed only leaves its texture empty.
   void Deps_Poll (RESOURCE_LOAD* pLoad, std::vector<JOB_RESOURCE*>& apJob)
   {
      if (pLoad->m_eState == RESOURCE_LOAD::kSTATE_DEPS  &&  !pLoad->m_bCancelled)
      {
         bool bAll  = true;
         bool bFail = false;

         for (RESOURCE_LOAD::DEP& Dep : pLoad->m_aDep)
         {
            if (!Dep.bDone)
            {
               if (Want_Locked (Dep.Hold, apJob))
                  Dep.bDone = true;
               else if (Dep.Hold.pLoad  &&  Dep.Hold.pLoad->m_eState == RESOURCE_LOAD::kSTATE_FAILED)
               {
                  Dep.bDone   = true;
                  Dep.bFailed = true;
                  if (Dep.bBuffer)
                     bFail = true;
               }
               else
                  bAll = false;
            }
         }

         if (bFail)
         {
            Load_Fail (pLoad);
            Deps_Release (pLoad);
         }
         else if (bAll)
         {
            pLoad->m_bDep_Ready = true;
            pLoad->m_eState     = RESOURCE_LOAD::kSTATE_PENDING;
            pLoad->m_nJob++;
            m_nJob++;
            apJob.push_back (new JOB_RESOURCE_BUILD (this, pLoad, pLoad->m_sKey_Resource, std::move (pLoad->m_aData)));
         }
      }
   }

   void Deps_Release (RESOURCE_LOAD* pLoad)
   {
      std::vector<RESOURCE_LOAD::DEP> aDep = std::move (pLoad->m_aDep);

      pLoad->m_aDep.clear ();
      pLoad->m_aData.clear ();
      pLoad->m_aData.shrink_to_fit ();

      for (RESOURCE_LOAD::DEP& Dep : aDep)
         Hold_Release_Locked (Dep.Hold);
   }

   // A glTF's external reference as a URL: percent-encoded (the glTF parser
   // decoded it) and resolved against the glTF's own URL.
   static std::string Dep_Url (const std::string& sBase, const std::string& sUri)
   {
      static const char s_szHex[] = "0123456789ABCDEF";
      std::string       sEncoded;

      for (char c : sUri)
      {
         unsigned char b = static_cast<unsigned char> (c);

         if ((b >= 'A'  &&  b <= 'Z')  ||  (b >= 'a'  &&  b <= 'z')  ||  (b >= '0'  &&  b <= '9')  ||  c == '-'  ||  c == '.'  ||  c == '_'  ||  c == '~'  ||  c == '/'  ||  c == ':'  ||  c == '?'  ||  c == '&'  ||  c == '=')
            sEncoded += c;
         else
         {
            sEncoded += '%';
            sEncoded += s_szHex[b >> 4];
            sEncoded += s_szHex[b & 15];
         }
      }

      std::string sUrl = UrlResolve::Resolve (sBase, sEncoded);

      if (UrlResolve::IsLocal_From_Remote (sBase, sUrl))
         sUrl.clear ();

      return sUrl;
   }

   static std::string Key_Load (CACHE* pCache, const std::string& sUrl, eRESOURCE_READ eRead)
   {
      return std::to_string (reinterpret_cast<uintptr_t> (pCache)) + "\n" + std::to_string (static_cast<int> (eRead)) + "\n" + sUrl;
   }

   static std::string Key_Resource (eRESOURCE_READ eRead, const std::string& sUrl, uint32_t nAssetIx, const std::string& sCreated, uint64_t nSize)
   {
      return std::to_string (static_cast<int> (eRead)) + "\n" + sUrl + "\n" + std::to_string (nAssetIx) + "\n" + sCreated + "\n" + std::to_string (nSize);
   }

   // A failed load is tried again once RESOURCE_RETRY_SEC has passed, and a
   // cancelled one at once (a new container may sit where the old one was).
   static bool Load_IsRetry (const RESOURCE_LOAD* pLoad, std::chrono::steady_clock::time_point tpNow)
   {
      return pLoad->m_bCancelled  ||  (pLoad->m_eState == RESOURCE_LOAD::kSTATE_FAILED  &&  tpNow - pLoad->m_tpFailed >= std::chrono::seconds (RESOURCE_RETRY_SEC));
   }

   static void Ref_Release (RESOURCE* pResource)
   {
      if (--pResource->nRef == 0)
         pResource->tpRelease = std::chrono::steady_clock::now ();
   }

   void Load_Unindex (RESOURCE_LOAD* pLoad)
   {
      std::unordered_map<std::string, RESOURCE_LOAD*>::iterator it = m_umpLoad.find (pLoad->m_sKey);

      if (it != m_umpLoad.end ()  &&  it->second == pLoad)
         m_umpLoad.erase (it);
   }

   // Once built, a load is no longer joined: a later ask opens the file again
   // and reuses the resource if the file matches.
   void Load_Done (RESOURCE_LOAD* pLoad, RESOURCE* pResource)
   {
      pLoad->m_eState    = RESOURCE_LOAD::kSTATE_DONE;
      pLoad->m_pResource = pResource;
      pResource->nRef++;

      Load_Unindex (pLoad);
   }

   static void Load_Fail (RESOURCE_LOAD* pLoad)
   {
      pLoad->m_eState   = RESOURCE_LOAD::kSTATE_FAILED;
      pLoad->m_tpFailed = std::chrono::steady_clock::now ();
   }

   void Load_Detach (RESOURCE_LOAD* pLoad)
   {
      pLoad->m_nHold--;
      Load_Free_Check (pLoad);
   }

   // A load every hold has left is dropped before its next step (open, read
   // or build), so a file nobody wants any more is not fetched, read or
   // built. A step already under way finishes; a resource it builds waits in
   // retention.
   void Load_Abandon_Check (RESOURCE_LOAD* pLoad)
   {
      if (pLoad->m_nHold == 0  &&  !pLoad->m_bCancelled)
      {
         pLoad->m_bCancelled = true;
         Load_Unindex (pLoad);
      }
   }

   void Load_Free_Check (RESOURCE_LOAD* pLoad)
   {
      if (pLoad->m_nHold == 0  &&  pLoad->m_nJob == 0  &&  pLoad->m_nFile_Busy == 0  &&  pLoad->m_pFile == nullptr)
      {
         Load_Unindex (pLoad);
         m_apLoad.erase (std::find (m_apLoad.begin (), m_apLoad.end (), pLoad));

         if (pLoad->m_pResource)
            Ref_Release (pLoad->m_pResource);

         Deps_Release (pLoad);

         delete pLoad;
      }
   }

   static void File_Take (RESOURCE_LOAD* pLoad, std::vector<RESOURCE_LOAD*>& apLoad_Close, std::vector<SNEEZE::FILE*>& apFile)
   {
      if (!pLoad->m_bFile_Done  &&  pLoad->m_pFile)
      {
         pLoad->m_bFile_Done = true;
         pLoad->m_nFile_Busy++;

         apFile.push_back (pLoad->m_pFile);
         apLoad_Close.push_back (pLoad);

         pLoad->m_pFile = nullptr;
      }
   }

   RESOURCE* Resource_Remove (size_t n)
   {
      RESOURCE* pResource = m_apResource[n];

      if (!pResource->sKey.empty ())
      {
         std::unordered_map<std::string, RESOURCE*>::iterator it = m_umpResource.find (pResource->sKey);

         if (it != m_umpResource.end ()  &&  it->second == pResource)
            m_umpResource.erase (it);
      }

      m_apResource[n] = m_apResource.back ();
      m_apResource.pop_back ();

      return pResource;
   }

   // Not under m_mx: this is the expensive part, on a RESOURCE agent.
   // A glTF that names external files builds nothing until they are given in
   // pExternal; until then it lists them in paNeed.
   RESOURCE* Build (eRESOURCE_READ eRead, const std::string& sUrl, const std::vector<uint8_t>& aData, const DEP::GLTF_EXTERNAL_MAP* pExternal, std::vector<DEP::GLTF_EXTERNAL>* paNeed)
   {
      RESOURCE*   pResource = nullptr;
      std::string sError;
      size_t      nJson     = 0;

      if (eRead == kRESOURCE_READ_BYTES)
      {
         pResource = new RESOURCE ();

         pResource->eKind   = kRESOURCE_KIND_BYTES;
         pResource->paBytes = new std::vector<uint8_t> (aData);
         pResource->nBytes  = aData.size ();
      }
      else if (eRead == kRESOURCE_READ_ANIMATION)
      {
         DEP::GLTF_MODEL* pGltf = new DEP::GLTF_MODEL ();

         if (DEP::GLTF::Load (aData.data (), aData.size (), *pGltf, sError))
         {
            pResource = new RESOURCE ();

            pResource->eKind  = kRESOURCE_KIND_ANIMATION;
            pResource->pGltf  = pGltf;
            pResource->nBytes = aData.size () * 2;
         }
         else
         {
            delete pGltf;

            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "GLTF", "VRMA load failed (" + std::to_string (aData.size ()) + " bytes): " + sError + " " + sUrl);
         }
      }
      else if (Magic_Is (aData, 'b', '3', 'd', 'm'))
      {
         const uint8_t* pGlb = nullptr;
         size_t         nGlb = 0;
         DMATRIX44      mPlacement;

         if (Tileset_B3dm (aData.data (), aData.size (), pGlb, nGlb, mPlacement)  &&  pGlb != nullptr  &&  nGlb > 0)
            pResource = Build_Gltf (m_pEngine, pGlb, nGlb, mPlacement, sUrl, eRead == kRESOURCE_READ_TILE, nullptr, nullptr);
         else
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "TILESET", "b3dm payload is truncated (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
      }
      else if (Magic_Is (aData, 'i', '3', 'd', 'm')  ||  Magic_Is (aData, 'p', 'n', 't', 's')  ||  Magic_Is (aData, 'c', 'm', 'p', 't'))
      {
         const char* szKind = "i3dm";

         if (Magic_Is (aData, 'p', 'n', 't', 's'))
            szKind = "pnts";
         else if (Magic_Is (aData, 'c', 'm', 'p', 't'))
            szKind = "cmpt";

         m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "TILESET", std::string ("3D Tiles ") + szKind + " content is not loaded; GLB and b3dm are (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
      }
      else if (Json_Start (aData, nJson))
      {
         TILESET*        pTileset = new TILESET ();
         eTILESET_PARSE  eParse   = Tileset_Load (aData.data () + nJson, aData.size () - nJson, sUrl, *pTileset, sError);

         if (eParse == kTILESET_PARSE_OK)
         {
            size_t nBytes = aData.size ();

            for (const TILE& Tile : pTileset->aTile)
            {
               for (const std::string& sContent : Tile.aContent)
                  nBytes += sContent.size ();
            }

            pResource = new RESOURCE ();

            pResource->eKind    = kRESOURCE_KIND_TILESET;
            pResource->pTileset = pTileset;
            pResource->nBytes   = nBytes;
            pTileset = nullptr;

            if (pResource->pTileset->bImplicit)
               m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "TILESET", "implicit tiling is not walked; only explicit children are used " + sUrl);
         }

         delete pTileset;

         if (eParse == kTILESET_PARSE_NOT)
            pResource = Build_Gltf (m_pEngine, aData.data (), aData.size (), DMATRIX44::Identity (), sUrl, eRead == kRESOURCE_READ_TILE, pExternal, paNeed);
         else if (eParse == kTILESET_PARSE_ERROR)
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "TILESET", "tileset parse failed (" + std::to_string (aData.size ()) + " bytes): " + sError + " " + sUrl);
      }
      else if (Magic_Is (aData, 'g', 'l', 'T', 'F'))
      {
         TILESET*       pTileset = new TILESET ();
         eTILESET_PARSE eGlb     = Tileset_Load (aData.data (), aData.size (), sUrl, *pTileset, sError);

         if (eGlb == kTILESET_PARSE_OK)
         {
            pResource = new RESOURCE ();

            pResource->eKind    = kRESOURCE_KIND_TILESET;
            pResource->pTileset = pTileset;
            pResource->nBytes   = aData.size ();
            pTileset = nullptr;

            if (pResource->pTileset->bImplicit)
               m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "TILESET", "implicit tiling is not walked; only explicit children are used " + sUrl);
         }
         else if (eGlb == kTILESET_PARSE_ERROR)
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "TILESET", "tileset parse failed (" + std::to_string (aData.size ()) + " bytes): " + sError + " " + sUrl);
         else
            pResource = Build_Gltf (m_pEngine, aData.data (), aData.size (), DMATRIX44::Identity (), sUrl, eRead == kRESOURCE_READ_TILE, pExternal, paNeed);

         delete pTileset;
      }
      else
      {
         int      nW        = 0;
         int      nH        = 0;
         int      nChannels = 0;
         uint8_t* pbPixel   = stbi_load_from_memory (aData.data (), static_cast<int> (aData.size ()), &nW, &nH, &nChannels, 4);

         if (pbPixel)
         {
            pResource = new RESOURCE ();

            pResource->eKind   = kRESOURCE_KIND_TEXTURE;
            pResource->pbPixel = pbPixel;
            pResource->dim     = { nW, nH };
            pResource->nBytes  = static_cast<size_t> (nW) * static_cast<size_t> (nH) * 4;
         }
         else m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "RESOURCE", "image decode failed (" + std::to_string (aData.size ()) + " bytes) " + sUrl);
      }

      return pResource;
   }

   ENGINE*                                            m_pEngine;

   std::mutex                                         m_mx;
   std::mutex                                         m_mxSession;
   std::vector<std::string>                           m_asSession;
   std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_mapRefresh;
   std::condition_variable                            m_cv;
   bool                                               m_bShutdown;

   std::vector<RESOURCE_LOAD*>                        m_apLoad;
   std::unordered_map<std::string, RESOURCE_LOAD*>    m_umpLoad;        // joinable loads, by cache, read and URL
   std::vector<RESOURCE*>                             m_apResource;
   std::unordered_map<std::string, RESOURCE*>         m_umpResource;    // reusable resources, by file identity
   uint64_t                                           m_qwSerial_Next;
   int                                                m_nJob;           // jobs posted, not yet finished
};

/***********************************************************************************************************************************
**  Load callbacks and jobs
***********************************************************************************************************************************/

void SNEEZE::RESOURCE_LOAD::OnFileReady (SNEEZE::FILE* pFile)
{
   m_pImpl->Load_File (this, pFile, true);
}

void SNEEZE::RESOURCE_LOAD::OnFileFailed (SNEEZE::FILE* pFile)
{
   m_pImpl->Load_File (this, pFile, false);
}

void SNEEZE::JOB_RESOURCE_OPEN::Execute ()
{
   m_pImpl->Load_Open (m_pLoad);
}

void SNEEZE::JOB_RESOURCE_BUILD::Execute ()
{
   m_pImpl->Load_Build (m_pLoad, m_sKey, m_aData);
}

void SNEEZE::JOB_RESOURCE_RETARGET::Execute ()
{
   m_pImpl->Retarget_Build (m_pResource, m_pModel, m_pAnimation);
}

/***********************************************************************************************************************************
**  RESOURCE_MANAGER
***********************************************************************************************************************************/

SNEEZE::RESOURCE_MANAGER::RESOURCE_MANAGER (ENGINE* pEngine) :
   m_pImpl (new Impl (pEngine))
{
}

SNEEZE::RESOURCE_MANAGER::~RESOURCE_MANAGER ()
{
   delete m_pImpl;
   m_pImpl = nullptr;
}

bool SNEEZE::RESOURCE_MANAGER::Initialize ()
{
   return true;
}

const SNEEZE::RESOURCE* SNEEZE::RESOURCE_MANAGER::Want          (RESOURCE_HOLD& Hold, CACHE* pCache, const std::string& sUrl, eRESOURCE_READ eRead, bool bLocal)  { return m_pImpl->Want (Hold, pCache, sUrl, eRead, bLocal); }
const SNEEZE::RESOURCE* SNEEZE::RESOURCE_MANAGER::Want_Retarget (RESOURCE_HOLD& Hold, const RESOURCE* pModel, const RESOURCE* pAnimation)           { return m_pImpl->Want_Retarget (Hold, pModel, pAnimation); }
void                    SNEEZE::RESOURCE_MANAGER::Release       (RESOURCE_HOLD& Hold)                                                                {        m_pImpl->Release (Hold); }
void                    SNEEZE::RESOURCE_MANAGER::Frame_End     ()                                                                                   {        m_pImpl->Frame_End (); }
bool                    SNEEZE::RESOURCE_MANAGER::IsFailed      (const RESOURCE_HOLD& Hold)                                                          { return m_pImpl->IsFailed (Hold); }
void                    SNEEZE::RESOURCE_MANAGER::Session_Fail  (const std::string& sSession)                                                        {        m_pImpl->Session_Fail (sSession); }
void                    SNEEZE::RESOURCE_MANAGER::Session_Take  (std::vector<std::string>& aSession)                                                 {        m_pImpl->Session_Take (aSession); }
bool                    SNEEZE::RESOURCE_MANAGER::Session_Refresh (const std::string& sUrl)                                                          { return m_pImpl->Session_Refresh (sUrl); }
const SNEEZE::RESOURCE* SNEEZE::RESOURCE_MANAGER::Own           (GLTF_RENDER_MODEL* pModel)                                                          { return m_pImpl->Own (pModel); }
void                    SNEEZE::RESOURCE_MANAGER::Own_Release   (const RESOURCE* pResource)                                                          {        m_pImpl->Own_Release (pResource); }
void                    SNEEZE::RESOURCE_MANAGER::Cache_Close   (CACHE* pCache)                                                                      {        m_pImpl->Cache_Close (pCache); }
