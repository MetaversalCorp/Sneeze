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

#include "HostFunctions.h"
#include "Wasm.h"
#include "Chrono.h"
#include "Viewport.h"
#include "scene/RmcObject.h"
#include "scene/Search.h"
#include "scene/Copresence.h"

#include <sneeze_abi.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace SNEEZE
{
namespace DEP
{

   typedef struct tagOBJECT_HEADX
   {
      uint64_t                                                 qwComposed_Parent;
      uint64_t                                                 qwComposed_Self;
      uint64_t                                                 qwEvent;
   }
   OBJECT_HEADX;

   typedef struct tagMAP_OBJECT_PODX
   {
      OBJECT_HEADX                                             Object_Head;
      RMAP::MAP::MAP_OBJECT_POD                                Map_Object_Pod;
   }
   MAP_OBJECT_PODX;

// Key of the MSF payload block that holds the scene/node tree.
#define PAYLOAD_KEY_DATA                "Data"

// Key of the MSF payload block that holds the declared services (a name-keyed
// object; each value an arbitrary service-config object).
#define PAYLOAD_KEY_SERVICES            "Services"

// ---------------------------------------------------------------------------
// ReadWasmString - reads a UTF-8 string from the caller's linear memory.
// ---------------------------------------------------------------------------

std::string ReadWasmString (wasmtime_caller_t* pCaller, int32_t nPtr, int32_t nLen)
{
   std::string sResult;

   if (nPtr < 0  ||  nLen <= 0)
      return sResult;

   wasmtime_extern_t ext;
   bool bFound = wasmtime_caller_export_get (pCaller, "memory", 6, &ext);

   if (bFound  &&  ext.kind == WASMTIME_EXTERN_MEMORY)
   {
      wasmtime_context_t* pCtx = wasmtime_caller_context (pCaller);
      uint8_t* pData = wasmtime_memory_data (pCtx, &ext.of.memory);
      size_t nMemSize = wasmtime_memory_data_size (pCtx, &ext.of.memory);

      if (static_cast<size_t> (nPtr) + static_cast<size_t> (nLen) <= nMemSize)
         sResult.assign (reinterpret_cast<const char*> (pData + nPtr), static_cast<size_t> (nLen));
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// ReadWasmBytes - reads raw bytes from the caller's linear memory.
// ---------------------------------------------------------------------------

const uint8_t* ReadWasmBytes (wasmtime_caller_t* pCaller, int32_t nPtr, int32_t nLen)
{
   if (nPtr < 0  ||  nLen <= 0)
      return nullptr;

   wasmtime_extern_t ext;
   bool bFound = wasmtime_caller_export_get (pCaller, "memory", 6, &ext);

   if (bFound  &&  ext.kind == WASMTIME_EXTERN_MEMORY)
   {
      wasmtime_context_t* pCtx = wasmtime_caller_context (pCaller);
      uint8_t* pData = wasmtime_memory_data (pCtx, &ext.of.memory);
      size_t nMemSize = wasmtime_memory_data_size (pCtx, &ext.of.memory);

      if (static_cast<size_t> (nPtr) + static_cast<size_t> (nLen) <= nMemSize)
         return pData + nPtr;
   }

   return nullptr;
}

// ---------------------------------------------------------------------------
// WriteWasmString - writes a UTF-8 string into the caller's linear memory.
//
// Always returns the full size of sValue (the bytes needed), regardless of
// how many were actually written. Writes up to nLen bytes; the caller derives
// the count written as min(return, nLen). A query call (nLen == 0) returns the
// required size without writing - the caller can then allocate exactly and
// call again. A return greater than the nLen passed in signals truncation.
// ---------------------------------------------------------------------------

int32_t WriteWasmString (wasmtime_caller_t* pCaller, int32_t nPtr, int32_t nLen, const std::string& sValue)
{
   int32_t nNeeded = static_cast<int32_t> (sValue.size ());

   if (nPtr >= 0  &&  nLen > 0)
   {
      wasmtime_extern_t ext;
      bool bFound = wasmtime_caller_export_get (pCaller, "memory", 6, &ext);

      if (bFound  &&  ext.kind == WASMTIME_EXTERN_MEMORY)
      {
         wasmtime_context_t* pCtx = wasmtime_caller_context (pCaller);
         uint8_t* pData = wasmtime_memory_data (pCtx, &ext.of.memory);
         size_t nMemSize = wasmtime_memory_data_size (pCtx, &ext.of.memory);

         if (static_cast<size_t> (nPtr) + static_cast<size_t> (nLen) <= nMemSize)
         {
            int32_t nWritten = (nNeeded < nLen) ? nNeeded : nLen;

            memcpy (pData + nPtr, sValue.data (), static_cast<size_t> (nWritten));
         }
      }
   }

   return nNeeded;
}

// ---------------------------------------------------------------------------
// WriteWasmBytes - writes a raw struct into the caller's linear memory.
//
// Mirrors WriteWasmString for host -> guest binary payloads (a filled MOMENT):
// returns the full byte size of the source, writing min(nSize, nLen) bytes. A
// query call (nLen == 0) returns the size without writing.
// ---------------------------------------------------------------------------

static int32_t WriteWasmBytes (wasmtime_caller_t* pCaller, int32_t nPtr, int32_t nLen, const void* pSrc, int32_t nSize)
{
   if (nPtr >= 0  &&  nLen > 0  &&  nSize > 0)
   {
      wasmtime_extern_t ext;
      bool bFound = wasmtime_caller_export_get (pCaller, "memory", 6, &ext);

      if (bFound  &&  ext.kind == WASMTIME_EXTERN_MEMORY)
      {
         wasmtime_context_t* pCtx = wasmtime_caller_context (pCaller);
         uint8_t* pData = wasmtime_memory_data (pCtx, &ext.of.memory);
         size_t nMemSize = wasmtime_memory_data_size (pCtx, &ext.of.memory);

         if (static_cast<size_t> (nPtr) + static_cast<size_t> (nLen) <= nMemSize)
         {
            int32_t nWritten = (nSize < nLen) ? nSize : nLen;

            memcpy (pData + nPtr, pSrc, static_cast<size_t> (nWritten));
         }
      }
   }

   return nSize;
}

// ---------------------------------------------------------------------------
// Container - recovers the CONTAINER* from the store pointer chain.
// pWasm_Store is a WASM_STORE* whose HostData() points to the owning CONTAINER.
// One store per container, so this is always the right container; the packet's
// twFabricIx selects which fabric within it.
// ---------------------------------------------------------------------------

static CONTAINER* Container (void* pWasm_Store)
{
   WASM_STORE* pStore = static_cast<WASM_STORE*> (pWasm_Store);

   CONTAINER* pContainer = nullptr;

   if (pStore)
   {
      pContainer = static_cast<CONTAINER*> (pStore->HostData ());
   }

   return pContainer;
}

static SCENE* Scene (void* pWasm_Store)
{
   CONTAINER* pContainer = Container (pWasm_Store);

   return pContainer ? pContainer->Context ()->Scene () : nullptr;
}

// A fabric by index, for calls that act in its name: null unless the fabric
// belongs to the caller's own container.
static FABRIC* Fabric_Own (void* pWasm_Store, uint64_t twFabricIx)
{
   CONTAINER* pContainer = Container (pWasm_Store);
   SCENE*     pScene     = Scene (pWasm_Store);
   FABRIC*    pFabric    = pScene ? pScene->Fabric_Find (twFabricIx) : nullptr;

   if (pFabric  &&  pFabric->Container () != pContainer)
      pFabric = nullptr;

   return pFabric;
}

// A fabric by index, for calls that read its contents: what a fabric loaded
// from a local file holds stays inside its own container.
static FABRIC* Fabric_Read (void* pWasm_Store, uint64_t twFabricIx)
{
   SCENE*  pScene  = Scene (pWasm_Store);
   FABRIC* pFabric = pScene ? pScene->Fabric_Find (twFabricIx) : nullptr;

   if (pFabric  &&  pFabric->IsLocal ()  &&  pFabric->Container () != Container (pWasm_Store))
      pFabric = nullptr;

   return pFabric;
}

static STREAM* Stream (void* pWasm_Store)
{
   CONTAINER* pContainer = Container (pWasm_Store);

   return pContainer ? pContainer->Stream () : nullptr;
}

static SILO* Silo (void* pWasm_Store)
{
   CONTAINER* pContainer = Container (pWasm_Store);

   return pContainer ? pContainer->Silo () : nullptr;
}

// ---------------------------------------------------------------------------
// PAYLOAD - a bounds-checked cursor over one packet's payload block. Every read
// verifies the field fits within the declared payload size; a short read trips
// m_bOk (and yields 0) and poisons every read that follows. Host (x64) and
// guest (wasm32) are both little-endian, so a plain memcpy is the wire decode.
// Layout per method is documented in sneeze_abi.h.
//
// A dispatcher must gate the operation on Exact(): the payload is only acted on
// when no read overran AND the cursor consumed exactly the whole payload - no
// under- or over-sized packet is ever executed. A zero-length payload (dwSize
// == 0) therefore fails the very first read and is rejected.
// ExactOrAlign() is the same, except leftover wasm32 struct tail-padding
// (fewer than 8 bytes) is allowed. TIMER_SET ends on an i32 after a u64, so a
// packed C struct is 28 bytes and an aligned one is 32.
// ---------------------------------------------------------------------------

class PAYLOAD
{
   public:
      PAYLOAD (const uint8_t* pData, size_t nSize) : m_pData (pData), m_nSize (nSize), m_n (0), m_bOk (true)
      {
      }

      uint64_t U64 ()
      {
         uint64_t v = 0;
         Read (&v, sizeof (v));
         return v;
      }

      int32_t I32 ()
      {
         int32_t v = 0;
         Read (&v, sizeof (v));
         return v;
      }

      double F64 ()
      {
         double v = 0.0;
         Read (&v, sizeof (v));
         return v;
      }

      bool Exact () const
      {
         return m_bOk  &&  m_n == m_nSize;
      }

      // True when every read succeeded and any leftover is wasm32 alignment
      // padding rather than another field (0..7 bytes).
      bool ExactOrAlign () const
      {
         return m_bOk  &&  m_n <= m_nSize  &&  (m_nSize - m_n) < 8;
      }

   private:
      void Read (void* pOut, size_t nBytes)
      {
         if (m_bOk  &&  m_n + nBytes <= m_nSize)
         {
            memcpy (pOut, m_pData + m_n, nBytes);
            m_n += nBytes;
         }
         else
         {
            m_bOk = false;
         }
      }

      const uint8_t* m_pData;
      size_t         m_nSize;
      size_t         m_n;
      bool           m_bOk;
};

// Resolve a dot-separated path inside a JSON object (e.g. "scene" or "a.b.c").
// An empty path returns the root itself. Returns nullptr if any segment is
// missing or a non-object is traversed. The returned pointer aliases jRoot, so
// it is only valid while jRoot is alive.
static const nlohmann::json* Data_Resolve (const nlohmann::json& jRoot, const std::string& sPath)
{
   const nlohmann::json* pNode  = &jRoot;
   bool                  bFound = true;
   size_t                nStart = 0;

   while (bFound  &&  nStart < sPath.size ())
   {
      size_t      nDot = sPath.find ('.', nStart);
      size_t      nEnd = (nDot == std::string::npos) ? sPath.size () : nDot;
      std::string sKey = sPath.substr (nStart, nEnd - nStart);

      if (pNode->is_object ()  &&  pNode->contains (sKey))
         pNode = &(*pNode)[sKey];
      else
         bFound = false;

      nStart = nEnd + 1;
   }

   return bFound ? pNode : nullptr;
}

// ---------------------------------------------------------------------------
// CONSOLE dispatch - forwards to the container's STREAM.
// Payload: (u64 twFabricIx, then per method - see sneeze.h).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Console (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   STREAM* pStream = Stream (pWasm_Store);

   if (pStream)
   {
      uint64_t twFabricIx = payload.U64 ();   // reserved: per-fabric routing / permissions

      (void) twFabricIx;

      if (wMethod == kSNEEZE_ABI_METHOD_CONSOLE_GROUP_END)
      {
         if (payload.Exact ())
            pStream->GroupEnd ();
      }
      else if (wMethod == kSNEEZE_ABI_METHOD_CONSOLE_ASSERT)
      {
         int32_t bCondition = payload.I32 ();
         int32_t nOffset    = payload.I32 ();
         int32_t nLen       = payload.I32 ();

         if (payload.Exact ())
         {
            std::string sMessage = ReadWasmString (pCaller, nOffset, nLen);

            pStream->Assert (bCondition != 0, sMessage);
         }
      }
      else
      {
         int32_t nOffset = payload.I32 ();
         int32_t nLen    = payload.I32 ();

         if (payload.Exact ())
         {
            std::string sMessage = ReadWasmString (pCaller, nOffset, nLen);

            switch (wMethod)
            {
               case kSNEEZE_ABI_METHOD_CONSOLE_LOG:             pStream->Log            (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_DEBUG:           pStream->Debug          (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_INFO:            pStream->Info           (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_WARN:            pStream->Warn           (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_ERROR:           pStream->Error          (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_GROUP:           pStream->Group          (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_GROUP_COLLAPSED: pStream->GroupCollapsed (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_COUNT:           pStream->Count          (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_COUNT_RESET:     pStream->CountReset     (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_TIME:            pStream->Time           (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_TIME_END:        pStream->TimeEnd        (sMessage); break;
               case kSNEEZE_ABI_METHOD_CONSOLE_TIME_LOG:        pStream->TimeLog        (sMessage); break;
               default:                                                                             break;
            }
         }
      }
   }

   return 0;
}

// ---------------------------------------------------------------------------
// STORAGE dispatch - forwards to the container's SILO.
// Payload: (u64 twFabricIx, i32 eScope, i32 pathOffset, i32 pathLen, ...).
//
// An empty path ("") addresses the scope's root document: Get returns the whole
// document, Set replaces it, Remove clears it, Has reports the root. Get returns
// the full byte size of the value (min(return, outLen) written; outLen == 0
// queries size only; return > outLen means truncation).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Storage (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   SILO* pSilo = Silo (pWasm_Store);

   if (pSilo)
   {
      uint64_t twFabricIx = payload.U64 ();   // reserved: per-fabric routing / permissions

      (void) twFabricIx;

      int32_t     nScope   = payload.I32 ();
      int32_t     nPathOff = payload.I32 ();
      int32_t     nPathLen = payload.I32 ();
      bool        bScope   = (nScope >= 0  &&  nScope < kSILO_SCOPE_COUNT);
      eSILO_SCOPE eScope   = static_cast<eSILO_SCOPE> (nScope);

      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_STORAGE_HAS:
         {
            if (payload.Exact ()  &&  bScope)
            {
               std::string sPath = ReadWasmString (pCaller, nPathOff, nPathLen);

               nResult = pSilo->Has (eScope, sPath) ? 1 : 0;
            }
         } break;

         case kSNEEZE_ABI_METHOD_STORAGE_GET:
         {
            int32_t nOutOff = payload.I32 ();
            int32_t nOutLen = payload.I32 ();

            if (payload.Exact ()  &&  bScope)
            {
               std::string    sPath  = ReadWasmString (pCaller, nPathOff, nPathLen);
               nlohmann::json jValue = pSilo->Get (eScope, sPath);
               std::string    sValue = jValue.is_null () ? std::string () : jValue.dump (-1, ' ', false, nlohmann::json::error_handler_t::replace);

               nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
            }
         } break;

         case kSNEEZE_ABI_METHOD_STORAGE_SET:
         {
            int32_t nValOff = payload.I32 ();
            int32_t nValLen = payload.I32 ();

            if (payload.Exact ()  &&  bScope)
            {
               std::string    sPath  = ReadWasmString (pCaller, nPathOff, nPathLen);
               std::string    sValue = ReadWasmString (pCaller, nValOff, nValLen);
               nlohmann::json jValue = nlohmann::json::parse (sValue, nullptr, false);

               if (!jValue.is_discarded ())
               {
                  pSilo->Set (eScope, sPath, jValue);
                  nResult = 1;
               }
            }
         } break;

         case kSNEEZE_ABI_METHOD_STORAGE_REMOVE:
         {
            if (payload.Exact ()  &&  bScope)
            {
               std::string sPath = ReadWasmString (pCaller, nPathOff, nPathLen);

               pSilo->Remove (eScope, sPath);
               nResult = 1;
            }
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// DATA dispatch - read-only reads of the fabric's config "Data" tree, resolved
// from the fabric's MSF payload (the immutable analog of STORAGE, so no
// Set/Remove and no scope). Mirrors NODE_MAP's read of the same "Data" block.
// Payload: (u64 twFabricIx, i32 pathOffset, i32 pathLen, then per method).
//
// An empty path ("") addresses the whole data document. Get returns the value
// as JSON text (query outLen == 0 for size only; return > outLen means truncation).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Data (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   SCENE* pScene = Scene (pWasm_Store);

   if (pScene)
   {
      uint64_t twFabricIx = payload.U64 ();
      int32_t  nPathOff   = payload.I32 ();
      int32_t  nPathLen   = payload.I32 ();
      int32_t  nOutOff    = 0;
      int32_t  nOutLen    = 0;

      if (wMethod == kSNEEZE_ABI_METHOD_DATA_GET)
      {
         nOutOff = payload.I32 ();
         nOutLen = payload.I32 ();
      }

      if (payload.Exact ())
      {
         std::string sPath   = ReadWasmString (pCaller, nPathOff, nPathLen);
         FABRIC*     pFabric = Fabric_Read (pWasm_Store, twFabricIx);
         MSF*        pMsf    = pFabric ? pFabric->Msf () : nullptr;

         if (pMsf)
         {
            const nlohmann::json& jPayload = pMsf->Payload ();
            const nlohmann::json* pNode    = nullptr;

            if (jPayload.is_object ()  &&  jPayload.contains (PAYLOAD_KEY_DATA)  &&  jPayload[PAYLOAD_KEY_DATA].is_object ())
               pNode = Data_Resolve (jPayload[PAYLOAD_KEY_DATA], sPath);

            switch (wMethod)
            {
               case kSNEEZE_ABI_METHOD_DATA_HAS:
               {
                  nResult = (pNode  &&  !pNode->is_null ()) ? 1 : 0;
               } break;

               case kSNEEZE_ABI_METHOD_DATA_GET:
               {
                  std::string sValue = (pNode  &&  !pNode->is_null ()) ? pNode->dump () : std::string ();

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               } break;

               default:
                  break;
            }
         }
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// SERVICES dispatch - read-only reads of the fabric's declared services, resolved
// from the fabric's MSF payload keyed by service name. The immutable analog of
// STORAGE, and the sibling of DATA: DATA resolves a dotted path within the
// "Data" tree, SERVICES resolves one service by name within the "Services" object.
// A service object may carry any fields the author chose, so Get returns the
// whole service object as JSON text.
// Payload: (u64 twFabricIx, i32 nameOffset, i32 nameLen, then per method).
//
//   HAS (...)                       -> 0/1
//   GET (..., i32 outOffset, i32 outLen) -> byte size (query outLen == 0
//                                                for size; return > outLen == truncation)
// ---------------------------------------------------------------------------

static int64_t Dispatch_Services (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   SCENE* pScene = Scene (pWasm_Store);

   if (pScene)
   {
      uint64_t twFabricIx = payload.U64 ();
      int32_t  nNameOff   = payload.I32 ();
      int32_t  nNameLen   = payload.I32 ();
      int32_t  nOutOff    = 0;
      int32_t  nOutLen    = 0;

      if (wMethod == kSNEEZE_ABI_METHOD_SERVICES_GET)
      {
         nOutOff = payload.I32 ();
         nOutLen = payload.I32 ();
      }

      if (payload.Exact ())
      {
         std::string sName   = ReadWasmString (pCaller, nNameOff, nNameLen);
         FABRIC*     pFabric = Fabric_Read (pWasm_Store, twFabricIx);
         MSF*        pMsf    = pFabric ? pFabric->Msf () : nullptr;

         if (pMsf)
         {
            const nlohmann::json& jPayload = pMsf->Payload ();
            const nlohmann::json* pService = nullptr;

            if (jPayload.is_object ()  &&  jPayload.contains (PAYLOAD_KEY_SERVICES)  &&  jPayload[PAYLOAD_KEY_SERVICES].is_object ()  &&  jPayload[PAYLOAD_KEY_SERVICES].contains (sName))
               pService = &jPayload[PAYLOAD_KEY_SERVICES][sName];

            switch (wMethod)
            {
               case kSNEEZE_ABI_METHOD_SERVICES_HAS:
               {
                  nResult = (pService  &&  !pService->is_null ()) ? 1 : 0;
               } break;

               case kSNEEZE_ABI_METHOD_SERVICES_GET:
               {
                  std::string sValue = (pService  &&  !pService->is_null ()) ? pService->dump () : std::string ();

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               } break;

               default:
                  break;
            }
         }
      }
   }

   return nResult;
}

static int64_t Dispatch_Fabric (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload);

// ---------------------------------------------------------------------------
// SCENE dispatch - the four retired node methods forward to the FABRIC
// subsystem, which owns node-tree construction, so modules built before FABRIC
// existed keep working. Each call warns on the module's developer (inspector)
// console - not the host log - so the author sees the retirement.
// ---------------------------------------------------------------------------

static int64_t Dispatch_Scene (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   uint16_t    wFabric = 0;
   const char* sOld    = nullptr;
   const char* sNew    = nullptr;

   switch (wMethod)
   {
      case kRETIRED_METHOD_SCENE_NODE_ROOT:      wFabric = kSNEEZE_ABI_METHOD_FABRIC_NODE_ROOT;      sOld = "Scene.Node_Root";     sNew = "Fabric.Node_Root";     break;
      case kRETIRED_METHOD_SCENE_NODE_MAP_DATA:  wFabric = kSNEEZE_ABI_METHOD_FABRIC_NODE_MAP_DATA;  sOld = "Scene.Node_Map_Data"; sNew = "Fabric.Node_Map_Data"; break;
      case kRETIRED_METHOD_SCENE_NODE_OPEN:      wFabric = kSNEEZE_ABI_METHOD_FABRIC_NODE_OPEN;      sOld = "Scene.Node_Open";     sNew = "Fabric.Node_Open";     break;
      case kRETIRED_METHOD_SCENE_NODE_CLOSE:     wFabric = kSNEEZE_ABI_METHOD_FABRIC_NODE_CLOSE;     sOld = "Scene.Node_Close";    sNew = "Fabric.Node_Close";    break;
      default:                                   break;
   }

   if (wFabric)
   {
      STREAM* pStream = Stream (pWasm_Store);

      if (pStream)
         pStream->Warn (std::string (sOld) + " is retired; rebuild the module to use " + sNew + ".");
   }

   return wFabric ? Dispatch_Fabric (pWasm_Store, pCaller, wFabric, payload) : 0;
}

// ---------------------------------------------------------------------------
// Map-service helpers - used by FABRIC's NODE_MAP_SERVICE / NODE_MAP_SERVICE_EX methods.
// Field_Set copies a std::string into a fixed NUL-padded ABI char[N] field,
// truncating and always leaving a terminator. Map_Service_From_Json fills a
// SNEEZE_ABI_MAP_SERVICE from a service-config JSON object (the EX path, where
// the host reads the service itself). Map_Service_Connect is the single landing
// point for a resolved map-service connection: it logs every field plus the
// container's organization fingerprint, then opens the fabric's map service on
// its container (CONTAINER::MapSvc_Open).
// ---------------------------------------------------------------------------

static void Field_Set (char* aField, size_t nCap, const std::string& sValue)
{
   size_t nCopy = (sValue.size () < nCap - 1) ? sValue.size () : nCap - 1;

   memset (aField, 0, nCap);
   memcpy (aField, sValue.data (), nCopy);
}

static void Map_Service_From_Json (const nlohmann::json& jService, SNEEZE_ABI_MAP_SERVICE& svc)
{
   memset (&svc, 0, sizeof (svc));

   if (jService.is_object ())
   {
      if (jService.contains ("sNamespace")  &&  jService["sNamespace"].is_string  ())   Field_Set (svc.sNamespace, sizeof (svc.sNamespace), jService["sNamespace"].get<std::string> ());
      if (jService.contains ("sService"  )  &&  jService["sService"  ].is_string  ())   Field_Set (svc.sService,   sizeof (svc.sService),   jService["sService"  ].get<std::string> ());
      if (jService.contains ("sConnect"  )  &&  jService["sConnect"  ].is_string  ())   Field_Set (svc.sConnect,   sizeof (svc.sConnect),   jService["sConnect"  ].get<std::string> ());
      if (jService.contains ("sRootUrl"  )  &&  jService["sRootUrl"  ].is_string  ())   Field_Set (svc.sRootUrl,   sizeof (svc.sRootUrl),   jService["sRootUrl"  ].get<std::string> ());
      if (jService.contains ("bAuth"     )  &&  jService["bAuth"     ].is_boolean ())   svc.bAuth      = jService["bAuth"].get<bool> () ? 1 : 0;
      if (jService.contains ("wClass"    )  &&  jService["wClass"    ].is_number  ())   svc.wClass     = static_cast<uint16_t> (jService["wClass"].get<uint64_t> ());
      if (jService.contains ("twObjectIx")  &&  jService["twObjectIx"].is_number  ())   svc.twObjectIx = jService["twObjectIx"].get<uint64_t> ();
   }
}

static void Map_Service_Connect (CONTAINER* pContainer, uint64_t twFabricIx, const SNEEZE_ABI_MAP_SERVICE& svc, FABRIC* pFabric)
{
   const CONTAINER::CID* pCID         = pContainer->Identity ();
   std::string           sFingerprint = pCID ? pCID->sFingerprint : std::string ();

   std::string sNamespace (svc.sNamespace, strnlen (svc.sNamespace, sizeof (svc.sNamespace)));
   std::string sService   (svc.sService,   strnlen (svc.sService,   sizeof (svc.sService)));
   std::string sConnect   (svc.sConnect,   strnlen (svc.sConnect,   sizeof (svc.sConnect)));
   std::string sRootUrl   (svc.sRootUrl,   strnlen (svc.sRootUrl,   sizeof (svc.sRootUrl)));

   std::string sMessage =
      "Map service connect (fabric " + std::to_string (twFabricIx) + "):"
      + " namespace="   + sNamespace
      + " service="     + sService
      + " connect="     + sConnect
      + " rootUrl="     + sRootUrl
      + " auth="        + (svc.bAuth ? std::string ("true") : std::string ("false"))
      + " class="       + std::to_string (svc.wClass)
      + " objectIx="    + std::to_string (svc.twObjectIx)
      + " fingerprint=" + sFingerprint;

   pContainer->Context ()->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "FABRIC", sMessage);

   pContainer->MapSvc_Open (twFabricIx, sNamespace, sService, sConnect, svc.wClass, svc.twObjectIx);
}

// ---------------------------------------------------------------------------
// FABRIC dispatch - node-tree construction on the container.
//
//   NODE_MAP_SERVICE    (u64 twFabricIx, i32 svcOffset, i32 svcLen)  -> 0/1
//   NODE_MAP_SERVICE_EX (u64 twFabricIx, i32 nameOffset, i32 nameLen)-> 0/1
//   NODE_MAP_DATA       (u64 twFabricIx, i32 pathOffset, i32 pathLen)-> twRootIx
//   NODE_ROOT           (u64 twFabricIx, i32 objOffset, i32 objLen)  -> twObjectIx
//   NODE_OPEN           (i32 objOffset, i32 objLen)                  -> twObjectIx
//   NODE_CLOSE          (u64 twObjectIx)                             -> 0/1
//
// NODE_MAP_SERVICE reads a guest-filled SNEEZE_ABI_MAP_SERVICE from guest memory;
// NODE_MAP_SERVICE_EX names a service in the MSF "Services" object and lets the
// host fill the struct from it. Both land at Map_Service_Connect (see above).
// The two map-service calls and NODE_MAP_DATA are each mutually exclusive with
// building the tree by hand (NODE_ROOT / NODE_OPEN / NODE_CLOSE): once a fabric
// is handed to the browser to map, the guest may no longer edit its nodes.
// NODE_MAP_DATA reads a node tree out of the MSF "Data" block (a dot-separated
// path locating the tree; empty path = the "Data" object itself) and builds the
// whole fabric graph host-side. NODE_ROOT / NODE_OPEN read an RMCOBJECT from
// guest memory (NODE_OPEN carries its parent inside that object, not in the
// payload). Every payload is size-validated before it is acted on.
//
// The deprecated SCENE node methods (type 6) forward here (see Dispatch_Scene).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Fabric (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   CONTAINER* pContainer = Container (pWasm_Store);
   SCENE*     pScene     = Scene (pWasm_Store);

   if (pContainer  &&  pScene)
   {
      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_FABRIC_NODE_MAP_SERVICE:
         {
            uint64_t twFabricIx = payload.U64 ();
            int32_t  nSvcOff    = payload.I32 ();
            int32_t  nSvcLen    = payload.I32 ();

            if (payload.Exact ())
            {
               FABRIC* pFabric = Fabric_Own (pWasm_Store, twFabricIx);

               if (pFabric  &&  nSvcLen == static_cast<int32_t> (sizeof (SNEEZE_ABI_MAP_SERVICE)))
               {
                  const uint8_t* pBytes = ReadWasmBytes (pCaller, nSvcOff, nSvcLen);

                  if (pBytes)
                  {
                     SNEEZE_ABI_MAP_SERVICE svc;
                     memcpy (&svc, pBytes, sizeof (svc));
                     Map_Service_Connect (pContainer, twFabricIx, svc, pFabric);
                     nResult = 1;
                  }
               }
            }
         } break;

         case kSNEEZE_ABI_METHOD_FABRIC_NODE_MAP_SERVICE_EX:
         {
            uint64_t twFabricIx = payload.U64 ();
            int32_t  nNameOff   = payload.I32 ();
            int32_t  nNameLen   = payload.I32 ();

            if (payload.Exact ())
            {
               std::string sName   = ReadWasmString (pCaller, nNameOff, nNameLen);
               FABRIC*     pFabric = Fabric_Own (pWasm_Store, twFabricIx);
               MSF*        pMsf    = pFabric ? pFabric->Msf () : nullptr;

               if (pMsf)
               {
                  const nlohmann::json& jPayload = pMsf->Payload ();

                  if (jPayload.is_object ()  &&  jPayload.contains (PAYLOAD_KEY_SERVICES)  &&  jPayload[PAYLOAD_KEY_SERVICES].is_object ()  &&  jPayload[PAYLOAD_KEY_SERVICES].contains (sName))
                  {
                     SNEEZE_ABI_MAP_SERVICE svc;
                     Map_Service_From_Json (jPayload[PAYLOAD_KEY_SERVICES][sName], svc);
                     Map_Service_Connect (pContainer, twFabricIx, svc, pFabric);
                     nResult = 1;
                  }
               }
            }
         } break;

         case kSNEEZE_ABI_METHOD_FABRIC_NODE_MAP_DATA:
         {
            uint64_t twFabricIx = payload.U64 ();
            int32_t  nPathOff   = payload.I32 ();
            int32_t  nPathLen   = payload.I32 ();
            uint64_t twResult   = OBJECTIX_ERROR;

            if (payload.Exact ())
            {
               std::string sPath   = ReadWasmString (pCaller, nPathOff, nPathLen);
               FABRIC*     pFabric = Fabric_Own (pWasm_Store, twFabricIx);
               MSF*        pMsf    = pFabric ? pFabric->Msf () : nullptr;

               if (pMsf)
               {
                  const nlohmann::json& jPayload = pMsf->Payload ();

                  if (jPayload.is_object ()  &&  jPayload.contains (PAYLOAD_KEY_DATA)  &&  jPayload[PAYLOAD_KEY_DATA].is_object ())
                  {
                     const nlohmann::json* pRoot = Data_Resolve (jPayload[PAYLOAD_KEY_DATA], sPath);

                     if (pRoot)
                        twResult = pContainer->Branch_Add (twFabricIx, *pRoot);
                  }
               }
            }

            nResult = static_cast<int64_t> (twResult);
         } break;

         case kSNEEZE_ABI_METHOD_FABRIC_NODE_ROOT:
         {
            uint64_t twFabricIx = payload.U64 ();
            int32_t  nObjOff    = payload.I32 ();
            int32_t  nObjLen    = payload.I32 ();
            uint64_t twResult   = OBJECTIX_ERROR;

            if (payload.Exact ()  &&  nObjLen == static_cast<int32_t> (sizeof (MAP_OBJECT_PODX) ))
            {
               const uint8_t* pBytes = ReadWasmBytes (pCaller, nObjOff, nObjLen);

               if (pBytes)
               {
                  MAP_OBJECT_PODX Pod;
                  memcpy (&Pod, pBytes, sizeof (Pod));

                  RMAP::CORE::MEM::OBJECTIX ObjectIx;

                  ObjectIx.qwComposed = Pod.Object_Head.qwComposed_Self;

                  RMAP::MAP::MAP_OBJECT* pMap_Object = RMAP::MAP::MAP_OBJECT::Create (ObjectIx.Class (), ObjectIx.ObjectIx (), Pod.Map_Object_Pod);
                  twResult = pContainer->Node_Root (twFabricIx, pMap_Object);
                  // delete pMap_Object; FREED by Container
               }
            }

            nResult = static_cast<int64_t> (twResult);
         } break;

         case kSNEEZE_ABI_METHOD_FABRIC_NODE_OPEN:
         {
            int32_t  nObjOff  = payload.I32 ();
            int32_t  nObjLen  = payload.I32 ();
            uint64_t twResult = OBJECTIX_ERROR;

            if (payload.Exact ()  &&  nObjLen == static_cast<int32_t> (sizeof (MAP_OBJECT_PODX)))
            {
               const uint8_t* pBytes = ReadWasmBytes (pCaller, nObjOff, nObjLen);

               if (pBytes)
               {
                  MAP_OBJECT_PODX Pod;
                  memcpy (&Pod, pBytes, sizeof (Pod));

                  RMAP::CORE::MEM::OBJECTIX ObjectIx;

                  ObjectIx.qwComposed = Pod.Object_Head.qwComposed_Self;

                  RMAP::MAP::MAP_OBJECT* pMap_Object = RMAP::MAP::MAP_OBJECT::Create (ObjectIx.Class (), ObjectIx.ObjectIx (), Pod.Map_Object_Pod);
                  twResult = pContainer->Node_Open (Pod.Object_Head.qwComposed_Parent, pMap_Object);
                  // delete pMap_Object; Freed by Container
               }
            }

            nResult = static_cast<int64_t> (twResult);
         } break;

         case kSNEEZE_ABI_METHOD_FABRIC_NODE_CLOSE:
         {
            uint64_t twObjectIx = payload.U64 ();

            if (payload.Exact ())
               nResult = pContainer->Node_Close (twObjectIx) ? 1 : 0;
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// NODE dispatch - property mutators and readers on a live MAP_OBJECT. Each
// method reads its fields, then runs only when the payload was exactly the
// size the method expects (see PAYLOAD::Exact). Readers use the DATA GET
// out-buffer contract: they return the full byte size and write min(size,
// nOutLen). A missing node returns 0.
// Payload: (u64 twObjectIx, then per method - see sneeze_abi.h).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Node (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;
   CONTAINER* pContainer = Container (pWasm_Store);

   if (pContainer)
   {
      uint64_t twObjectIx = payload.U64 ();

      NODE*       pNode = pContainer->Node_Find (twObjectIx);
      RMAP::MAP::MAP_OBJECT* pMap_Object  = pNode ? pNode->Map_Object () : nullptr;

      if (pMap_Object)
      {
         switch (wMethod)
         {
            case kSNEEZE_ABI_METHOD_NODE_POSITION:
            {
               double dX = payload.F64 ();
               double dY = payload.F64 ();
               double dZ = payload.F64 ();

               if (payload.Exact ())
               {
                  pMap_Object->m_POD.Transform.d3Position[0] = dX;
                  pMap_Object->m_POD.Transform.d3Position[1] = dY;
                  pMap_Object->m_POD.Transform.d3Position[2] = dZ;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_ROTATION:
            {
               double dX = payload.F64 ();
               double dY = payload.F64 ();
               double dZ = payload.F64 ();
               double dW = payload.F64 ();

               if (payload.Exact ())
               {
                  pMap_Object->m_POD.Transform.d4Rotation[0] = dX;
                  pMap_Object->m_POD.Transform.d4Rotation[1] = dY;
                  pMap_Object->m_POD.Transform.d4Rotation[2] = dZ;
                  pMap_Object->m_POD.Transform.d4Rotation[3] = dW;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_SCALE:
            {
               double dScale = payload.F64 ();

               if (payload.Exact ())
               {
                  pMap_Object->m_POD.Transform.d3Scale[0] = dScale;
                  pMap_Object->m_POD.Transform.d3Scale[1] = dScale;
                  pMap_Object->m_POD.Transform.d3Scale[2] = dScale;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_SCALE_AXES:
            {
               double dX = payload.F64 ();
               double dY = payload.F64 ();
               double dZ = payload.F64 ();

               if (payload.Exact ())
               {
                  pMap_Object->m_POD.Transform.d3Scale[0] = dX;
                  pMap_Object->m_POD.Transform.d3Scale[1] = dY;
                  pMap_Object->m_POD.Transform.d3Scale[2] = dZ;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_BOUND:
            {
               double dX = payload.F64 ();
               double dY = payload.F64 ();
               double dZ = payload.F64 ();

               if (payload.Exact ())
               {
                  pMap_Object->m_POD.Bound.d3Max[0] = dX;
                  pMap_Object->m_POD.Bound.d3Max[1] = dY;
                  pMap_Object->m_POD.Bound.d3Max[2] = dZ;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_NAME:
            {
               int32_t nOffset = payload.I32 ();
               int32_t nLen    = payload.I32 ();

               if (payload.Exact ())
               {
                  std::string sName = ReadWasmString (pCaller, nOffset, nLen);

                  Name_Set (pMap_Object->m_POD.Name, sName);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_RESOURCE:
            {
               int32_t nOffset = payload.I32 ();
               int32_t nLen    = payload.I32 ();

               if (payload.Exact ())
               {
                  std::string sUrl = ReadWasmString (pCaller, nOffset, nLen);

                  size_t nCopyLength = sizeof (pMap_Object->m_POD.Resource.sReference) / sizeof (uint8_t);
                  nCopyLength = std::min (sUrl.size (), static_cast<size_t>(nCopyLength - 1));

                  std::transform (sUrl.begin (), sUrl.begin () + nCopyLength, pMap_Object->m_POD.Resource.sReference, [](unsigned char ch) { return static_cast<uint8_t> (ch); });
                  pMap_Object->m_POD.Resource.sReference[nCopyLength] = 0;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_PANEL:
            {
               int32_t nOffset = payload.I32 ();
               int32_t nLen    = payload.I32 ();

               if (payload.Exact ())
               {
                  std::string       sRml   = ReadWasmString (pCaller, nOffset, nLen);

                  if (!sRml.empty ())
                     pNode->Source (sRml);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_MODEL:
            {
               int32_t nOffset = payload.I32 ();
               int32_t nLen    = payload.I32 ();

               if (payload.Exact () && pNode && nLen > 0)
               {
                  const uint8_t* pBytes = ReadWasmBytes (pCaller, nOffset, nLen);

                  if (pBytes  &&  pNode->Model (pBytes, static_cast<size_t> (nLen)))
                     nResult = 1;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_POSITION_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  double aValue[3];

                  aValue[0] = pMap_Object->m_POD.Transform.d3Position[0];
                  aValue[1] = pMap_Object->m_POD.Transform.d3Position[1];
                  aValue[2] = pMap_Object->m_POD.Transform.d3Position[2];

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aValue, static_cast<int32_t> (sizeof (aValue)));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_ROTATION_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  double aValue[4];

                  aValue[0] = pMap_Object->m_POD.Transform.d4Rotation[0];
                  aValue[1] = pMap_Object->m_POD.Transform.d4Rotation[1];
                  aValue[2] = pMap_Object->m_POD.Transform.d4Rotation[2];
                  aValue[3] = pMap_Object->m_POD.Transform.d4Rotation[3];

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aValue, static_cast<int32_t> (sizeof (aValue)));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_SCALE_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  double dScale = pMap_Object->m_POD.Transform.d3Scale[0];

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, &dScale, static_cast<int32_t> (sizeof (dScale)));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_SCALE_AXES_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  double aValue[3];

                  aValue[0] = pMap_Object->m_POD.Transform.d3Scale[0];
                  aValue[1] = pMap_Object->m_POD.Transform.d3Scale[1];
                  aValue[2] = pMap_Object->m_POD.Transform.d3Scale[2];

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aValue, static_cast<int32_t> (sizeof (aValue)));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_BOUND_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  double aValue[3];

                  aValue[0] = pMap_Object->m_POD.Bound.d3Max[0];
                  aValue[1] = pMap_Object->m_POD.Bound.d3Max[1];
                  aValue[2] = pMap_Object->m_POD.Bound.d3Max[2];

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aValue, static_cast<int32_t> (sizeof (aValue)));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_NAME_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, pNode->Name ());
            } break;

            case kSNEEZE_ABI_METHOD_NODE_RESOURCE_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
               {
                  const char* pReference = pMap_Object->m_POD.Resource.sReference;
                  size_t      nCap        = sizeof (pMap_Object->m_POD.Resource.sReference);
                  size_t      nLen        = 0;

                  while (nLen < nCap  &&  pReference[nLen] != '\0')
                     nLen++;

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, std::string (pReference, nLen));
               }
            } break;

            case kSNEEZE_ABI_METHOD_NODE_PANEL_GET:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.Exact ())
                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, pNode->Source ());
            } break;

            default:
               break;
         }
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// CHRONO dispatch - the clocks and every calendar. Clocks are global, so this
// needs neither the store nor the container. WT/UT/TT/MT return bare scalars;
// NOW/MOMENT/SET/PARSE fill a guest-supplied SNEEZE_ABI_MOMENT by (offset,
// length); FORMAT reads a filled MOMENT back and returns a string. The retired
// 3-7 do the same for the 44-byte MOMENT of SDK 0.2.
// Payload: (u64 twFabricIx reserved, then per method - see sneeze_abi.h).
// ---------------------------------------------------------------------------

// Reads a guest MOMENT (either size) back into a host copy, zeroed when short.
template<typename MOMENT_T>
static void Moment_Read (wasmtime_caller_t* pCaller, int32_t nMomentOffset, int32_t nMomentLen, MOMENT_T& Moment)
{
   memset (&Moment, 0, sizeof (Moment));

   const uint8_t* pMoment = ReadWasmBytes (pCaller, nMomentOffset, nMomentLen);

   if (pMoment  &&  nMomentLen >= static_cast<int32_t> (sizeof (Moment)))
      memcpy (&Moment, pMoment, sizeof (Moment));
}

template<typename MOMENT_T>
static void Moment_Write (wasmtime_caller_t* pCaller, int32_t nMomentOffset, int32_t nMomentLen, const MOMENT_T& Moment)
{
   WriteWasmBytes (pCaller, nMomentOffset, nMomentLen, &Moment, static_cast<int32_t> (sizeof (Moment)));
}

static int64_t Dispatch_Chrono (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   uint64_t twFabricIx = payload.U64 ();   // reserved: per-fabric routing / permissions

   (void) pWasm_Store;
   (void) twFabricIx;

   switch (wMethod)
   {
      case kSNEEZE_ABI_METHOD_CHRONO_WT:
      {
         if (payload.Exact ())
            nResult = Chrono_Wt ();
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_UT:
      {
         if (payload.Exact ())
            nResult = Chrono_Ut ();
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_TT:
      {
         if (payload.Exact ())
            nResult = Chrono_Tt ();
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_MT:
      {
         if (payload.Exact ())
            nResult = Chrono_Mt ();
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_NOW:
      {
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            SNEEZE_ABI_MOMENT Moment;
            Chrono_Moment_Now (Moment);

            Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            nResult = 1;
         }
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_MOMENT:
      {
         int32_t eScale        = payload.I32 ();
         int64_t nTime         = static_cast<int64_t> (payload.U64 ());
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            SNEEZE_ABI_MOMENT Moment;
            bool bOk = Chrono_Moment_Time (Moment, eScale, nTime);

            Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            nResult = bOk ? 1 : 0;
         }
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_SET:
      case kRETIRED_METHOD_CHRONO_SET:
      {
         int32_t eZone         = payload.I32 ();
         int32_t nYear         = payload.I32 ();
         int32_t nMonth        = payload.I32 ();
         int32_t nDay          = payload.I32 ();
         int32_t nHour         = payload.I32 ();
         int32_t nMinute       = payload.I32 ();
         int32_t nSecond       = payload.I32 ();
         int32_t nFraction     = payload.I32 ();
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            bool bOk = false;

            if (wMethod == kSNEEZE_ABI_METHOD_CHRONO_SET)
            {
               SNEEZE_ABI_MOMENT Moment;
               bOk = Chrono_Moment_Set (Moment, eZone, nYear, nMonth, nDay, nHour, nMinute, nSecond, nFraction);

               Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            }
            else
            {
               RETIRED_MOMENT Moment;
               bOk = Retired_Moment_Set (Moment, eZone, nYear, nMonth, nDay, nHour, nMinute, nSecond, nFraction);

               Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            }

            nResult = bOk ? 1 : 0;
         }
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_PARSE:
      case kRETIRED_METHOD_CHRONO_PARSE:
      {
         int32_t eZone         = payload.I32 ();
         int32_t nTextOffset   = payload.I32 ();
         int32_t nTextLen      = payload.I32 ();
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            std::string sText = ReadWasmString (pCaller, nTextOffset, nTextLen);
            bool        bOk   = false;

            if (wMethod == kSNEEZE_ABI_METHOD_CHRONO_PARSE)
            {
               SNEEZE_ABI_MOMENT Moment;
               bOk = Chrono_Moment_Parse (Moment, eZone, sText);

               Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            }
            else
            {
               RETIRED_MOMENT Moment;
               bOk = Retired_Moment_Parse (Moment, eZone, sText);

               Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            }

            nResult = bOk ? 1 : 0;
         }
      } break;

      case kSNEEZE_ABI_METHOD_CHRONO_FORMAT:
      case kRETIRED_METHOD_CHRONO_FORMAT:
      {
         int32_t eZone         = payload.I32 ();
         int32_t nSpecOffset   = payload.I32 ();
         int32_t nSpecLen      = payload.I32 ();
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();
         int32_t nOutOffset    = payload.I32 ();
         int32_t nOutLen       = payload.I32 ();

         if (payload.Exact ())
         {
            std::string sSpec = ReadWasmString (pCaller, nSpecOffset, nSpecLen);
            std::string sOut;

            if (wMethod == kSNEEZE_ABI_METHOD_CHRONO_FORMAT)
            {
               SNEEZE_ABI_MOMENT Moment;
               Moment_Read (pCaller, nMomentOffset, nMomentLen, Moment);

               sOut = Chrono_Format (Moment, eZone, sSpec);
            }
            else
            {
               RETIRED_MOMENT Moment;
               Moment_Read (pCaller, nMomentOffset, nMomentLen, Moment);

               sOut = Retired_Format (Moment, eZone, sSpec);
            }

            nResult = WriteWasmString (pCaller, nOutOffset, nOutLen, sOut);
         }
      } break;

      case kRETIRED_METHOD_CHRONO_NOW:
      {
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            RETIRED_MOMENT Moment;
            Retired_Moment_Now (Moment);

            Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            nResult = 1;
         }
      } break;

      case kRETIRED_METHOD_CHRONO_MOMENT:
      {
         int32_t eSource       = payload.I32 ();
         int64_t nTime         = static_cast<int64_t> (payload.U64 ());
         int32_t nMomentOffset = payload.I32 ();
         int32_t nMomentLen    = payload.I32 ();

         if (payload.Exact ())
         {
            RETIRED_MOMENT Moment;
            Retired_Moment_Time (Moment, nTime, eSource == 1);

            Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
            nResult = 1;
         }
      } break;

      default:
         break;
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// PERFORMANCE dispatch - the monotonic high-resolution clock. NOW returns
// 100 ns since this fabric's origin; ORIGIN fills the MOMENT captured at that
// origin (JS performance.timeOrigin), and the retired 2 the 44-byte MOMENT of
// SDK 0.2. The origin is per fabric (each FABRIC captures it at load), so
// twFabricIx selects whose origin to read.
// Payload: (u64 twFabricIx, then per method - see sneeze_abi.h).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Performance (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   uint64_t twFabricIx = payload.U64 ();

   SCENE*  pScene  = Scene (pWasm_Store);
   FABRIC* pFabric = pScene ? pScene->Fabric_Find (twFabricIx) : nullptr;

   if (pFabric)
   {
      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_PERFORMANCE_NOW:
         {
            if (payload.Exact ())
               nResult = Performance_Now (pFabric->Performance_Origin_Steady ());
         } break;

         case kSNEEZE_ABI_METHOD_PERFORMANCE_ORIGIN:
         case kRETIRED_METHOD_PERFORMANCE_ORIGIN:
         {
            int32_t nMomentOffset = payload.I32 ();
            int32_t nMomentLen    = payload.I32 ();

            if (payload.Exact ())
            {
               if (wMethod == kSNEEZE_ABI_METHOD_PERFORMANCE_ORIGIN)
               {
                  SNEEZE_ABI_MOMENT Moment;
                  Performance_Origin (pFabric->Performance_Origin_Wall (), Moment);

                  Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
               }
               else
               {
                  RETIRED_MOMENT Moment;
                  Retired_Performance_Origin (pFabric->Performance_Origin_Wall (), Moment);

                  Moment_Write (pCaller, nMomentOffset, nMomentLen, Moment);
               }

               nResult = 1;
            }
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// TIMER dispatch - arm and disarm guest timers on the engine-wide timer
// service (owned by WASM_RUNTIME). SET returns a nonzero twTimerIx (0 on an
// invalid unit/value); CLEAR returns 0/1. The store is the timer's home, so
// the entry is keyed by (store, id); firing is driven later by the TIMER agent
// pool, which Notifies the store. Payload: (u64 twFabricIx, then per method).
// ---------------------------------------------------------------------------

static int64_t Dispatch_Timer (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   (void) pCaller;

   WASM_STORE*  pStore  = static_cast<WASM_STORE*> (pWasm_Store);
   WASM_TIMERS* pTimers = pStore ? pStore->Engine ()->Wasm_Runtime ()->Timers () : nullptr;

   if (pTimers)
   {
      uint64_t twFabricIx = payload.U64 ();

      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_TIMER_SET:
         {
            int32_t  eUnit   = payload.I32 ();
            int32_t  nValue  = payload.I32 ();
            uint64_t qwParam = payload.U64 ();
            int32_t  bRepeat = payload.I32 ();

            // Packed layout is 28 bytes; wasm32 aligns the trailing i32 to 32.
            if (payload.ExactOrAlign ())
               nResult = static_cast<int64_t> (pTimers->Arm (pStore, twFabricIx, eUnit, nValue, qwParam, bRepeat != 0));
         } break;

         case kSNEEZE_ABI_METHOD_TIMER_CLEAR:
         {
            uint64_t twTimerIx = payload.U64 ();

            if (payload.Exact ())
               nResult = pTimers->Clear (pStore, twTimerIx) ? 1 : 0;
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// Status_Text - the reason phrase for an HTTP status code.
//
// curl reports the numeric status but not the phrase, and the phrase is part of
// what XHR hands a caller, so it is reconstructed from the code. Only the codes
// a fabric realistically meets are named; anything else gets its class, which
// is what the phrase is actually for.
// ---------------------------------------------------------------------------

static std::string Status_Text (long nStatus)
{
   std::string sResult;

   switch (nStatus)
   {
      case 200: sResult = "OK";                    break;
      case 201: sResult = "Created";               break;
      case 202: sResult = "Accepted";              break;
      case 204: sResult = "No Content";            break;
      case 301: sResult = "Moved Permanently";     break;
      case 302: sResult = "Found";                 break;
      case 304: sResult = "Not Modified";          break;
      case 307: sResult = "Temporary Redirect";    break;
      case 308: sResult = "Permanent Redirect";    break;
      case 400: sResult = "Bad Request";           break;
      case 401: sResult = "Unauthorized";          break;
      case 403: sResult = "Forbidden";             break;
      case 404: sResult = "Not Found";             break;
      case 405: sResult = "Method Not Allowed";    break;
      case 408: sResult = "Request Timeout";       break;
      case 409: sResult = "Conflict";              break;
      case 413: sResult = "Payload Too Large";     break;
      case 415: sResult = "Unsupported Media Type"; break;
      case 429: sResult = "Too Many Requests";     break;
      case 500: sResult = "Internal Server Error"; break;
      case 501: sResult = "Not Implemented";       break;
      case 502: sResult = "Bad Gateway";           break;
      case 503: sResult = "Service Unavailable";   break;
      case 504: sResult = "Gateway Timeout";       break;

      default:
      {
         if      (nStatus >= 500) sResult = "Server Error";
         else if (nStatus >= 400) sResult = "Client Error";
         else if (nStatus >= 300) sResult = "Redirection";
         else if (nStatus >= 200) sResult = "Success";
         else if (nStatus >= 100) sResult = "Informational";
      } break;
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// NETWORK dispatch - the guest's request, socket, and Socket.IO APIs, in the
// three blocks the ABI lays them out as: requests 1-29, sockets 30-59, IO 60-89.
//
// Requests are shaped like XHR: OPEN reserves a handle, headers and the timeout
// are set on it, SEND puts it on the wire, and the answer arrives as a
// REQUEST_COMPLETED notify. Everything after that reads the completed request.
//
// A request is issued against the container's CACHE, so it is an ordinary FILE
// like any engine fetch - cached when it is a GET, kept in transitory space
// otherwise, and visible in the inspector either way. The guest gets XHR
// semantics on top of that: any HTTP status is a completed request (a 404 keeps
// its body), and a response is capped at kREQUEST_SIZE_MAX.
//
// Sockets are shaped like WebSocket: OPEN starts connecting, OPENED/RECEIVED/
// FAILED/CLOSED arrive as notifies, RECV takes a message off the queue, CLOSE
// runs the closing handshake, and FREE retires the handle. A socket URL must be
// absolute - unlike a request there is no relative form to resolve.
//
// Socket.IO is the same shape as a socket, with named events and a second
// (ack) queue. IO_OPEN starts connecting; the guest ABI still says IO_*, the
// engine object is SOCKETIO.
//
// Payload: (u64 twFabricIx, then per method) for either OPEN, (u64 handle, then
// per method) for everything else - a handle already names its fabric.
// ---------------------------------------------------------------------------

static int64_t Dispatch_Network (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t nResult = 0;

   WASM_STORE*   pStore   = static_cast<WASM_STORE*> (pWasm_Store);
   WASM_NETWORK* pNetwork = pStore ? pStore->Engine ()->Wasm_Runtime ()->Network () : nullptr;

   if (pNetwork)
   {
      if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_REQUEST_OPEN)
      {
         uint64_t twFabricIx  = payload.U64 ();
         int32_t  eVerb       = payload.I32 ();
         int32_t  nUrlOff     = payload.I32 ();
         int32_t  nUrlLen     = payload.I32 ();
         int32_t  nHashOff    = payload.I32 ();
         int32_t  nHashLen    = payload.I32 ();

         // Packed layout is 28 bytes; wasm32 aligns the trailing i32 group to 32.
         if (payload.ExactOrAlign ()  &&  eVerb >= kREQUEST_VERB_GET  &&  eVerb <= kREQUEST_VERB_HEAD)
         {
            FABRIC* pFabric = Fabric_Own (pWasm_Store, twFabricIx);

            if (pFabric)
            {
               // Relative to the fabric that asked, exactly like a node's
               // resource or a module URL.
               std::string sReference = ReadWasmString (pCaller, nUrlOff, nUrlLen);
               std::string sUrl       = pFabric->Resolve (sReference);
               std::string sHash      = ReadWasmString (pCaller, nHashOff, nHashLen);

               if (sUrl.empty ()  &&  !sReference.empty ())
                  Stream (pWasm_Store)->Warn ("Local file access refused: " + sReference);

               nResult = static_cast<int64_t> (pNetwork->Request_Open (pStore, twFabricIx, static_cast<eREQUEST_VERB> (eVerb), sUrl, sHash, pFabric->IsLocal ()));
            }
         }
      }
      else if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_SOCKET_OPEN)
      {
         uint64_t twFabricIx = payload.U64 ();
         int32_t  nUrlOff    = payload.I32 ();
         int32_t  nUrlLen    = payload.I32 ();
         int32_t  nProtoOff  = payload.I32 ();
         int32_t  nProtoLen  = payload.I32 ();

         if (payload.ExactOrAlign ())
         {
            CONTAINER* pContainer = Container (pWasm_Store);

            // A socket URL is absolute or it is nothing - there is no relative
            // form to resolve, which is the browser's rule as well.
            std::string sUrl      = ReadWasmString (pCaller, nUrlOff,   nUrlLen);
            std::string sProtocol = ReadWasmString (pCaller, nProtoOff, nProtoLen);

            nResult = static_cast<int64_t> (pNetwork->Socket_Open (pStore, twFabricIx, pContainer, sUrl, sProtocol));
         }
      }
      else if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_OPEN)
      {
         uint64_t twFabricIx = payload.U64 ();
         int32_t  nUrlOff    = payload.I32 ();
         int32_t  nUrlLen    = payload.I32 ();

         if (payload.ExactOrAlign ())
         {
            FABRIC*    pFabric    = Fabric_Own (pWasm_Store, twFabricIx);
            CONTAINER* pContainer = Container (pWasm_Store);

            if (pFabric  &&  pContainer)
            {
               std::string sUrl = ReadWasmString (pCaller, nUrlOff, nUrlLen);

               nResult = static_cast<int64_t> (pNetwork->SocketIO_Open (pStore, twFabricIx, pContainer, sUrl));
            }
         }
      }
      else if (wMethod >= kSNEEZE_ABI_METHOD_NETWORK_IO_OPEN)
      {
         uint64_t twSocketIOIx = payload.U64 ();

         switch (wMethod)
         {
            case kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_TEXT:
            case kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_BINARY:
            case kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_TEXT_EX:
            case kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_BINARY_EX:
            {
               int32_t  nEventOff = payload.I32 ();
               int32_t  nEventLen = payload.I32 ();
               int32_t  nOffset   = payload.I32 ();
               int32_t  nLen      = payload.I32 ();
               uint64_t qwParam   = 0;
               bool     bAck      = (wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_TEXT_EX
                                 ||  wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_BINARY_EX);

               if (bAck)
                  qwParam = payload.U64 ();

               if (payload.ExactOrAlign ())
               {
                  std::string    sEvent = ReadWasmString (pCaller, nEventOff, nEventLen);
                  const uint8_t* pData  = (nLen > 0) ? ReadWasmBytes (pCaller, nOffset, nLen) : nullptr;

                  if (!sEvent.empty ()  &&  (nLen <= 0  ||  pData))
                  {
                     bool bBinary = (wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_BINARY
                                 ||  wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_EMIT_BINARY_EX);

                     nResult = pNetwork->SocketIO_Emit (pStore, twSocketIOIx, sEvent, pData, pData ? static_cast<size_t> (nLen) : 0, bBinary, bAck, qwParam) ? 1 : 0;
                  }
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_CLOSE:
            {
               if (payload.Exact ())
                  nResult = pNetwork->SocketIO_Close (pStore, twSocketIOIx) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_FREE:
            {
               if (payload.Exact ())
                  nResult = pNetwork->SocketIO_Free (pStore, twSocketIOIx) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_STATE:
            {
               WASM_NETWORK::SOCKETIO_RESULT Result;

               if (payload.Exact ()  &&  pNetwork->SocketIO_Result (pStore, twSocketIOIx, Result))
                  nResult = Result.eState;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_BUFFERED:
            {
               if (payload.Exact ())
                  nResult = static_cast<int64_t> (pNetwork->SocketIO_Buffered (pStore, twSocketIOIx));
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_URL:
            case kSNEEZE_ABI_METHOD_NETWORK_IO_ERROR:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  WASM_NETWORK::SOCKETIO_RESULT Result;

                  std::string sValue;

                  if (pNetwork->SocketIO_Result (pStore, twSocketIOIx, Result))
                  {
                     if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_URL)
                        sValue = Result.sUrl;
                     else
                        sValue = Result.sError;
                  }

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_RECV_EVENT:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::string sEvent;

                  if (pNetwork->SocketIO_Recv_Event (pStore, twSocketIOIx, sEvent))
                     nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sEvent);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_IO_RECV:
            case kSNEEZE_ABI_METHOD_NETWORK_IO_RECV_ACK:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::vector<uint8_t> aData;

                  bool bBinary = false;

                  bool bGot = false;

                  if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_IO_RECV)
                     bGot = pNetwork->SocketIO_Recv (pStore, twSocketIOIx, (nOutLen > 0) ? static_cast<size_t> (nOutLen) : 0, aData, bBinary);
                  else
                     bGot = pNetwork->SocketIO_Recv_Ack (pStore, twSocketIOIx, (nOutLen > 0) ? static_cast<size_t> (nOutLen) : 0, aData, bBinary);

                  if (bGot)
                     nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aData.data (), static_cast<int32_t> (aData.size ()));
               }
            } break;

            default:
               break;
         }
      }
      else if (wMethod >= kSNEEZE_ABI_METHOD_NETWORK_SOCKET_OPEN)
      {
         uint64_t twSocketIx = payload.U64 ();

         switch (wMethod)
         {
            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_SEND_TEXT:
            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_SEND_BINARY:
            {
               int32_t nOffset = payload.I32 ();
               int32_t nLen    = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  const uint8_t* pData = (nLen > 0) ? ReadWasmBytes (pCaller, nOffset, nLen) : nullptr;

                  // A frame the guest declared but did not supply is a malformed
                  // call, not an empty frame.
                  if (nLen <= 0  ||  pData)
                  {
                     bool bBinary = (wMethod == kSNEEZE_ABI_METHOD_NETWORK_SOCKET_SEND_BINARY);

                     nResult = pNetwork->Socket_Send (pStore, twSocketIx, pData, pData ? static_cast<size_t> (nLen) : 0, bBinary) ? 1 : 0;
                  }
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_CLOSE:
            {
               int32_t wCode      = payload.I32 ();
               int32_t nReasonOff = payload.I32 ();
               int32_t nReasonLen = payload.I32 ();

               if (payload.ExactOrAlign ()  &&  wCode >= 0  &&  wCode <= 0xFFFF)
               {
                  std::string sReason = ReadWasmString (pCaller, nReasonOff, nReasonLen);

                  nResult = pNetwork->Socket_Close (pStore, twSocketIx, static_cast<uint16_t> (wCode), sReason) ? 1 : 0;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_FREE:
            {
               if (payload.Exact ())
                  nResult = pNetwork->Socket_Free (pStore, twSocketIx) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_STATE:
            {
               WASM_NETWORK::SOCKET_RESULT Result;

               if (payload.Exact ()  &&  pNetwork->Socket_Result (pStore, twSocketIx, Result))
                  nResult = Result.eState;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_BUFFERED:
            {
               if (payload.Exact ())
                  nResult = static_cast<int64_t> (pNetwork->Socket_Buffered (pStore, twSocketIx));
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_PROTOCOL:
            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_URL:
            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_ERROR:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  WASM_NETWORK::SOCKET_RESULT Result;

                  std::string sValue;

                  if (pNetwork->Socket_Result (pStore, twSocketIx, Result))
                  {
                     switch (wMethod)
                     {
                        case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_PROTOCOL: sValue = Result.sProtocol; break;
                        case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_URL:      sValue = Result.sUrl;      break;
                        case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_ERROR:    sValue = Result.sError;    break;
                        default:                                                                    break;
                     }
                  }

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_SOCKET_RECV:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::vector<uint8_t> aData;

                  bool bBinary = false;

                  // Same contract as every other out-buffer method: the return
                  // is the size the message needs, and only what fits is
                  // written. Socket_Recv leaves the message queued unless the
                  // buffer could take all of it, so a query call (nOutLen 0)
                  // reports the size without consuming anything.
                  if (pNetwork->Socket_Recv (pStore, twSocketIx, (nOutLen > 0) ? static_cast<size_t> (nOutLen) : 0, aData, bBinary))
                     nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aData.data (), static_cast<int32_t> (aData.size ()));
               }
            } break;

            default:
               break;
         }
      }
      else
      {
         uint64_t twRequestIx = payload.U64 ();

         switch (wMethod)
         {
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_HEADER_SET:
            {
               int32_t nNameOff  = payload.I32 ();
               int32_t nNameLen  = payload.I32 ();
               int32_t nValueOff = payload.I32 ();
               int32_t nValueLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::string sName  = ReadWasmString (pCaller, nNameOff,  nNameLen);
                  std::string sValue = ReadWasmString (pCaller, nValueOff, nValueLen);

                  nResult = pNetwork->Request_Header_Set (pStore, twRequestIx, sName, sValue) ? 1 : 0;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_TIMEOUT_SET:
            {
               int32_t nMilli = payload.I32 ();

               if (payload.ExactOrAlign ())
                  nResult = pNetwork->Request_Timeout_Set (pStore, twRequestIx, nMilli) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_SEND:
            {
               int32_t nBodyOff = payload.I32 ();
               int32_t nBodyLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  CONTAINER* pContainer = Container (pWasm_Store);
                  CACHE*     pCache     = pContainer ? pContainer->Cache () : nullptr;

                  const uint8_t* pBody = (nBodyLen > 0) ? ReadWasmBytes (pCaller, nBodyOff, nBodyLen) : nullptr;

                  // A body the guest declared but did not actually supply is a
                  // malformed call, not an empty body.
                  if (nBodyLen <= 0  ||  pBody)
                     nResult = pNetwork->Request_Send (pStore, twRequestIx, pCache, pBody, pBody ? static_cast<size_t> (nBodyLen) : 0) ? 1 : 0;
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_ABORT:
            {
               if (payload.Exact ())
                  nResult = pNetwork->Request_Abort (pStore, twRequestIx) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_CLOSE:
            {
               if (payload.Exact ())
                  nResult = pNetwork->Request_Close (pStore, twRequestIx) ? 1 : 0;
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATE:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATUS:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_SIZE:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_IS_CACHED:
            {
               WASM_NETWORK::RESULT Result;

               if (payload.Exact ()  &&  pNetwork->Request_Result (pStore, twRequestIx, Result))
               {
                  switch (wMethod)
                  {
                     case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATE:     nResult = Result.eState;                        break;
                     case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATUS:    nResult = Result.nHttpStatus;                   break;
                     case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_SIZE:      nResult = static_cast<int64_t> (Result.nSizeBytes); break;
                     case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_IS_CACHED: nResult = Result.bCached ? 1 : 0;               break;
                     default:                                                                                          break;
                  }
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATUS_TEXT:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_URL:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_CONTENT_TYPE:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_ERROR:
            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_HEADER_ALL:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::string sValue;

                  if (wMethod == kSNEEZE_ABI_METHOD_NETWORK_REQUEST_HEADER_ALL)
                  {
                     pNetwork->Request_Headers (pStore, twRequestIx, sValue);
                  }
                  else
                  {
                     WASM_NETWORK::RESULT Result;

                     if (pNetwork->Request_Result (pStore, twRequestIx, Result))
                     {
                        switch (wMethod)
                        {
                           case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_STATUS_TEXT:  sValue = Status_Text (Result.nHttpStatus); break;
                           case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_URL:          sValue = Result.sUrl;                     break;
                           case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_CONTENT_TYPE: sValue = Result.sContentType;             break;
                           case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_ERROR:        sValue = Result.sError;                   break;
                           default:                                                                                       break;
                        }
                     }
                  }

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_HEADER_GET:
            {
               int32_t nNameOff = payload.I32 ();
               int32_t nNameLen = payload.I32 ();
               int32_t nOutOff  = payload.I32 ();
               int32_t nOutLen  = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::string sName = ReadWasmString (pCaller, nNameOff, nNameLen);
                  std::string sValue;

                  pNetwork->Request_Header (pStore, twRequestIx, sName, sValue);

                  nResult = WriteWasmString (pCaller, nOutOff, nOutLen, sValue);
               }
            } break;

            case kSNEEZE_ABI_METHOD_NETWORK_REQUEST_BODY:
            {
               int32_t nOutOff = payload.I32 ();
               int32_t nOutLen = payload.I32 ();

               if (payload.ExactOrAlign ())
               {
                  std::vector<uint8_t> aBody;

                  pNetwork->Request_Body (pStore, twRequestIx, aBody);

                  nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, aBody.data (), static_cast<int32_t> (aBody.size ()));
               }
            } break;

            default:
               break;
         }
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// VIEWPORT dispatch - the user's camera. Reads return the live eye (world
// metres) and the quaternion that turns identity +X onto the look direction.
// Writes store an absolute pose and mark it active. The compositor applies
// that pose once, on the next frame. A write keeps the half it does not
// replace. A pose already stored (a second write in the same turn) supplies
// that half; otherwise it comes from the live camera.
//
//   POSITION_GET : (u64 twFabricIx, i32 nOutOffset, i32 nOutLen) -> size  3 x f64
//   POSITION_SET : (u64 twFabricIx, f64 dX, f64 dY, f64 dZ)       -> 0/1
//   ROTATION_GET : (u64 twFabricIx, i32 nOutOffset, i32 nOutLen) -> size  4 x f64
//   ROTATION_SET : (u64 twFabricIx, f64 dX, f64 dY, f64 dZ, f64 dW) -> 0/1
// ---------------------------------------------------------------------------

static VIEWPORT* ViewportOf (void* pWasm_Store)
{
   CONTAINER* pContainer = Container (pWasm_Store);

   return (pContainer  &&  pContainer->Context ()) ? pContainer->Context ()->Viewport () : nullptr;
}

// The VIEWPORT position and rotation getters write these structs to the guest
// as they are: three doubles (x, y, z) and four (x, y, z, w).
static_assert (sizeof (ECLIPS3::DPOINT3) == 3 * sizeof (double), "VIEWPORT position is three doubles on the wire");
static_assert (sizeof (ECLIPS3::DQUAT4)  == 4 * sizeof (double), "VIEWPORT rotation is four doubles on the wire");

static void Camera_Overlay (VIEWPORT* pViewport, VIEWPORT::CAMERA& Camera)
{
   if (!pViewport->Camera_Active (Camera))
      pViewport->Camera_Live (Camera.dp3Position, Camera.dq4Rotation);
}

static int64_t Dispatch_Viewport (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t    nResult   = 0;
   VIEWPORT*  pViewport = ViewportOf (pWasm_Store);

   if (pViewport)
   {
      uint64_t twFabricIx = payload.U64 ();

      (void) twFabricIx;

      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_VIEWPORT_POSITION_GET:
         {
            int32_t nOutOff = payload.I32 ();
            int32_t nOutLen = payload.I32 ();

            if (payload.Exact ())
            {
               ECLIPS3::DPOINT3 dp3Position;
               ECLIPS3::DQUAT4  dq4Rotation;

               pViewport->Camera_Live (dp3Position, dq4Rotation);
               nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, &dp3Position, static_cast<int32_t> (sizeof (dp3Position)));
            }
         } break;

         case kSNEEZE_ABI_METHOD_VIEWPORT_POSITION_SET:
         {
            double dX = payload.F64 ();
            double dY = payload.F64 ();
            double dZ = payload.F64 ();

            if (payload.Exact ())
            {
               VIEWPORT::CAMERA Camera;

               Camera_Overlay (pViewport, Camera);
               Camera.dp3Position = { dX, dY, dZ };
               pViewport->Camera (Camera);
               nResult = 1;
            }
         } break;

         case kSNEEZE_ABI_METHOD_VIEWPORT_ROTATION_GET:
         {
            int32_t nOutOff = payload.I32 ();
            int32_t nOutLen = payload.I32 ();

            if (payload.Exact ())
            {
               ECLIPS3::DPOINT3 dp3Position;
               ECLIPS3::DQUAT4  dq4Rotation;

               pViewport->Camera_Live (dp3Position, dq4Rotation);
               nResult = WriteWasmBytes (pCaller, nOutOff, nOutLen, &dq4Rotation, static_cast<int32_t> (sizeof (dq4Rotation)));
            }
         } break;

         case kSNEEZE_ABI_METHOD_VIEWPORT_ROTATION_SET:
         {
            double dX = payload.F64 ();
            double dY = payload.F64 ();
            double dZ = payload.F64 ();
            double dW = payload.F64 ();

            if (payload.Exact ())
            {
               VIEWPORT::CAMERA Camera;

               Camera_Overlay (pViewport, Camera);
               Camera.dq4Rotation = { dX, dY, dZ, dW };
               pViewport->Camera (Camera);
               nResult = 1;
            }
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// SEARCH dispatch - a fabric registers to answer the browser's search box, and
// gives its results for the query in hand.
//
//   REGISTER   : (u64 twFabricIx, i32 nPlaceholderOffset, i32 nPlaceholderLen)  -> 0/1
//   UNREGISTER : (u64 twFabricIx)                                               -> 0/1
//   RESULT     : (u64 twFabricIx, u64 twQueryIx, i32 nJsonOffset, i32 nJsonLen) -> 0/1
//   DONE       : (u64 twFabricIx, u64 twQueryIx)                                -> 0/1
// ---------------------------------------------------------------------------

static int64_t Dispatch_Search (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t  nResult    = 0;
   uint64_t twFabricIx = payload.U64 ();
   FABRIC*  pFabric    = Fabric_Own (pWasm_Store, twFabricIx);

   if (pFabric)
   {
      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_SEARCH_REGISTER:
         {
            int32_t nPlaceholderOff = payload.I32 ();
            int32_t nPlaceholderLen = payload.I32 ();

            if (payload.Exact ())
            {
               pFabric->Search_Register (ReadWasmString (pCaller, nPlaceholderOff, nPlaceholderLen));
               nResult = 1;
            }
         } break;

         case kSNEEZE_ABI_METHOD_SEARCH_UNREGISTER:
         {
            if (payload.Exact ())
            {
               pFabric->Search_Unregister ();
               nResult = 1;
            }
         } break;

         case kSNEEZE_ABI_METHOD_SEARCH_RESULT:
         {
            uint64_t twQueryIx = payload.U64 ();
            int32_t  nJsonOff  = payload.I32 ();
            int32_t  nJsonLen  = payload.I32 ();

            if (payload.Exact ())
            {
               std::string sError;

               if (nJsonLen > SEARCH::RESULT_MAX)
                  sError = "it is over " + std::to_string (SEARCH::RESULT_MAX) + " bytes";
               else
                  nResult = Scene (pWasm_Store)->Search ()->Result (twFabricIx, twQueryIx, ReadWasmString (pCaller, nJsonOff, nJsonLen), sError) ? 1 : 0;

               if (!sError.empty ())
                  Stream (pWasm_Store)->Warn ("Search.Result was refused: " + sError + ".");
            }
         } break;

         case kSNEEZE_ABI_METHOD_SEARCH_DONE:
         {
            uint64_t twQueryIx = payload.U64 ();

            if (payload.Exact ())
               nResult = Scene (pWasm_Store)->Search ()->Done (twFabricIx, twQueryIx) ? 1 : 0;
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// COPRESENCE dispatch - a fabric that brings people together registers, with what
// it puts in the browser's quick menu.
//
//   REGISTER   : (u64 twFabricIx, i32 nJsonOffset, i32 nJsonLen) -> 0/1
//   UNREGISTER : (u64 twFabricIx)                                -> 0/1
//   VALUE      : (u64 twFabricIx, i32 nJsonOffset, i32 nJsonLen) -> 0/1
//   SOUND      : (u64 twFabricIx, i32 nJsonOffset, i32 nJsonLen) -> u64 twSoundIx, or 0
// ---------------------------------------------------------------------------

static int64_t Dispatch_Copresence (void* pWasm_Store, wasmtime_caller_t* pCaller, uint16_t wMethod, PAYLOAD payload)
{
   int64_t  nResult    = 0;
   uint64_t twFabricIx = payload.U64 ();
   FABRIC*  pFabric    = Fabric_Own (pWasm_Store, twFabricIx);

   if (pFabric)
   {
      COPRESENCE* pCopresence = Scene (pWasm_Store)->Copresence ();

      switch (wMethod)
      {
         case kSNEEZE_ABI_METHOD_COPRESENCE_REGISTER:
         case kSNEEZE_ABI_METHOD_COPRESENCE_VALUE:
         case kSNEEZE_ABI_METHOD_COPRESENCE_SOUND:
         {
            int32_t nJsonOff = payload.I32 ();
            int32_t nJsonLen = payload.I32 ();

            if (payload.Exact ())
            {
               const char* szMethod = "Register";
               std::string sError;

               if (nJsonLen > COPRESENCE::LAYOUT_MAX)
                  sError = "it is over " + std::to_string (COPRESENCE::LAYOUT_MAX) + " bytes";
               else
               {
                  std::string sJson = ReadWasmString (pCaller, nJsonOff, nJsonLen);

                  if (wMethod == kSNEEZE_ABI_METHOD_COPRESENCE_REGISTER)
                     nResult = pCopresence->Register (twFabricIx, pFabric->Name (), sJson, sError) ? 1 : 0;
                  else if (wMethod == kSNEEZE_ABI_METHOD_COPRESENCE_VALUE)
                     nResult = pCopresence->Value (twFabricIx, sJson, sError) ? 1 : 0;
                  else
                     nResult = static_cast<int64_t> (pCopresence->Sound (twFabricIx, sJson, sError));
               }

               if (wMethod == kSNEEZE_ABI_METHOD_COPRESENCE_VALUE)
                  szMethod = "Value";
               else if (wMethod == kSNEEZE_ABI_METHOD_COPRESENCE_SOUND)
                  szMethod = "Sound";

               if (!sError.empty ())
                  Stream (pWasm_Store)->Warn (std::string ("Copresence.") + szMethod + " was refused: " + sError + ".");
            }
         } break;

         case kSNEEZE_ABI_METHOD_COPRESENCE_UNREGISTER:
         {
            if (payload.Exact ())
            {
               pCopresence->Unregister (twFabricIx);
               nResult = 1;
            }
         } break;

         default:
            break;
      }
   }

   return nResult;
}

// ---------------------------------------------------------------------------
// Call - the single guest -> host entry point (import module "Sneeze").
//
// Reads the 8-byte SNEEZE_ABI_PACKET_HEADER at (offset, size), then the payload,
// routes on (wType, wMethod), and returns the subsystem's i64 result. Unknown
// or not-yet-implemented (wType, wMethod) pairs (the SCENE global slots) fall
// through to a 0 result. VIEWPORT pointer and key are host -> guest Notify
// only; a guest Call with those method numbers returns 0.
// ---------------------------------------------------------------------------

wasm_trap_t* Call (void* pWasm_Store, wasmtime_caller_t* pCaller, const wasmtime_val_t* pArgs, size_t nArgs, wasmtime_val_t* pResults, size_t nResults)
{
   int64_t nResult = 0;

   if (nArgs >= 2)
   {
      int32_t nPacketOffset = pArgs[0].of.i32;
      int32_t nPacketSize   = pArgs[1].of.i32;

      if (nPacketSize >= static_cast<int32_t> (sizeof (SNEEZE_ABI_PACKET_HEADER)))
      {
         const uint8_t* pHeader = ReadWasmBytes (pCaller, nPacketOffset, static_cast<int32_t> (sizeof (SNEEZE_ABI_PACKET_HEADER)));

         if (pHeader)
         {
            uint16_t wType;
            uint16_t wMethod;
            uint32_t dwSize;

            memcpy (&wType,   pHeader + 0, sizeof (wType));
            memcpy (&wMethod, pHeader + 2, sizeof (wMethod));
            memcpy (&dwSize,  pHeader + 4, sizeof (dwSize));

            const uint8_t* pPayload = (dwSize > 0)
               ? ReadWasmBytes (pCaller, nPacketOffset + static_cast<int32_t> (sizeof (SNEEZE_ABI_PACKET_HEADER)), static_cast<int32_t> (dwSize))
               : pHeader;

            if (pPayload)
            {
               PAYLOAD payload (pPayload, static_cast<size_t> (dwSize));

               switch (wType)
               {
                  case kSNEEZE_ABI_TYPE_DATA:        nResult = Dispatch_Data        (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_VIEWPORT:    nResult = Dispatch_Viewport    (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_CONSOLE:     nResult = Dispatch_Console     (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_STORAGE:     nResult = Dispatch_Storage     (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_SCENE:       nResult = Dispatch_Scene       (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_FABRIC:      nResult = Dispatch_Fabric      (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_NODE:        nResult = Dispatch_Node        (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_CHRONO:      nResult = Dispatch_Chrono      (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_PERFORMANCE: nResult = Dispatch_Performance (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_TIMER:       nResult = Dispatch_Timer       (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_SERVICES:    nResult = Dispatch_Services    (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_NETWORK:     nResult = Dispatch_Network     (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_SEARCH:      nResult = Dispatch_Search      (pWasm_Store, pCaller, wMethod, payload); break;
                  case kSNEEZE_ABI_TYPE_COPRESENCE:  nResult = Dispatch_Copresence  (pWasm_Store, pCaller, wMethod, payload); break;
                  default:                                                                                                     break;
               }
            }
         }
      }
   }

   if (nResults > 0)
   {
      pResults[0].kind   = WASMTIME_I64;
      pResults[0].of.i64 = nResult;
   }

   return nullptr;
}

} // namespace DEP
} // namespace SNEEZE
