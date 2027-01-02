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

#ifndef SNEEZE_CONTAINER_H
#define SNEEZE_CONTAINER_H

// REMOVE THIS -- temporary digit-key Notify (VIEWPORT method 60).
#ifndef TEMPORARY_DIGIT_KEYS
#define TEMPORARY_DIGIT_KEYS
#endif

namespace SNEEZE
{
   class CACHE;
   class SILO;
   class STREAM;
   class FABRIC;
   class NODE;

   enum eTRUST
   {
      kTRUST_NONE,
      kTRUST_UNTRUSTED,
      kTRUST_UNVERIFIED,
      kTRUST_EXPIRED,
      kTRUST_VERIFIED,
      kTRUST_ROOT,
   };

   class CONTAINER
   {
   public:

      class CID
      {
      public:
         std::string sFingerprint;
         std::string sOrganization;
         std::string sOrganizationHash;
         std::string sContainer;
         std::string sPersonaHash;
         eTRUST      eTrust;

         CID () : eTrust (kTRUST_NONE) {}

         std::string DisplayName () const;
         std::string Key_Org     () const;
         std::string Key_All     () const;
      };

      CONTAINER (CONTEXT* pContext, const CID* pCID);
     ~CONTAINER ();

      CONTAINER & operator=   (CONTAINER const  & rhs)   = delete;
      CONTAINER & operator=   (CONTAINER       && rhs)   = delete;
      CONTAINER               (CONTAINER const  & other) = delete;
      CONTAINER               (CONTAINER       && other) = delete;

      bool     Open           (bool bReset);
      size_t   Close          ();

      bool     Instance_Open  (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash, const std::vector<uint8_t>& aWasmBytes, const std::vector<uint8_t>& aSnapshot);
      void     Instance_Close (uint64_t twFabricIx, const std::string& sUrl, const std::string& sHash);
      void     Network_Close  (uint64_t twFabricIx);

      // Gate for completions that arrive on an engine worker (FETCH) and reach
      // into this container's store / console stream. A completion brackets its
      // use with Callback_Enter / Callback_Leave. Enter returns false once the
      // container has begun releasing; Release waits for completions already
      // inside before it frees the store, silo, stream and cache. Leave only
      // after a true Enter.
      bool     Callback_Enter ();
      void     Callback_Leave ();

      uint64_t Node_Root      (uint64_t twFabricIx,        RMAP::MAP::MAP_OBJECT* pMap_Object);
      uint64_t Node_Open      (uint64_t qwComposed_Parent, RMAP::MAP::MAP_OBJECT* pMap_Object);
      bool     Node_Close     (uint64_t twObjectIx);
      NODE*    Node_Find      (uint64_t twObjectIx) const;

      // Proximity-driven lazy loading: request that the node's children stream
      // in. Forwards to the map service of the fabric that holds the node;
      // no-ops when that fabric has none (e.g. a WASM-managed fabric).
      void     Node_Expand    (uint64_t twFabricIx, uint64_t qwComposed);

      // Complement of Node_Expand: unload the node's streamed-in children and
      // unsubscribe its map model. Forwards to the fabric's map service; no-ops without one.
      void     Node_Collapse  (uint64_t twFabricIx, uint64_t qwComposed);

      // True when the node was opened by the fabric's map service (present in its
      // registry). WASM-injected and static-MSF nodes return false and are thus
      // exempt from proximity streaming. False when the fabric has no map service.
      bool     Node_IsMapManaged (uint64_t twFabricIx, uint64_t qwComposed);

      uint64_t Branch_Add     (uint64_t twFabricIx, const nlohmann::json& jBranch);

      // Each map-managed fabric has its own map service, and several fabrics can
      // share a container. A fabric that connects again keeps its first service.
      void     MapSvc_Open    (uint64_t twFabricIx, const std::string& sNamespace, const std::string& sService, const std::string& sConnect, uint16_t wClass_Map, uint64_t twObjectIx_Map);
      void     MapSvc_Close   (uint64_t twFabricIx);

         CONTEXT*           Context    () const;
      const CID*         Identity   () const;
      const std::string& Key        () const;
      std::string        Reset_Stale () const;
      CACHE*             Cache    () const;
      SILO*              Silo     () const;
      STREAM*            Stream   () const;

#ifdef TEMPORARY_DIGIT_KEYS
      void               Digit_Notify (uint64_t twFabricIx, uint64_t nDigit);
#endif
      void               Pointer_Notify (uint64_t twFabricIx, const std::string& sId);

      // Queues a search notification for a fabric's modules. wMethod is the
      // ABI's: a query, one that is no longer wanted, or an action of a result.
      void               Search_Notify  (uint64_t twFabricIx, uint16_t wMethod, uint64_t twQueryIx, uint64_t eStage, const std::string& sText, const std::string& sData);
      void               Copresence_Notify (uint64_t twFabricIx, uint16_t wMethod, uint64_t qwA, uint64_t qwB, const std::string& sId, const std::string& sJson);

      const std::string& Path_Permanent_Org () const;
      const std::string& Path_Temporary_Org () const;
      const std::string& Path_Permanent_All () const;
      const std::string& Path_Temporary_All () const;

   private:
      class Impl;
      Impl* m_pImpl;
   };
}

#endif // SNEEZE_CONTAINER_H
