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

#ifndef SNEEZE_SCENE_SEARCH_H
#define SNEEZE_SCENE_SEARCH_H

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace SNEEZE
{
   class CONTAINER;

   // The query in hand, who has been sent it, and what they have answered. One
   // for each SCENE. The fabrics the user has picked answer, through their
   // modules; nothing here answers by itself.
   //
   // Result and Done are called from any thread, inside a guest's call. The rest
   // is the compositor's. The lock is never held across a call into a guest: a
   // query is only queued for one.
   class SEARCH
   {
   public:
      static constexpr int    RESULT_MAX = 256 * 1024;    // bytes of one group
      static constexpr size_t ITEM_MAX   = 50;            // in one group
      static constexpr size_t GROUP_MAX  = 16;            // from one fabric for one query
      static constexpr size_t QUERY_MAX  = 1024;          // bytes

      // A registered fabric that the user is inside.
      struct PROVIDER
      {
         uint64_t    twFabricIx = 0;
         CONTAINER*  pContainer = nullptr;
         std::string sName;
         std::string sPlaceholder;
         int         nDepth     = 0;       // 0 is the primary
         bool        bPick      = false;
         bool        bFixed     = false;   // cannot be unpicked
      };

      // One group of results, and whether more of its type are on their way. False
      // when it is malformed, and sError says how, or when the query is over, and
      // sError is left empty.
      bool Result (uint64_t twFabricIx, uint64_t twQueryIx, const std::string& sJson, std::string& sError);
      bool Done   (uint64_t twFabricIx, uint64_t twQueryIx);

      // What is in the search box now, and whether Enter was pressed on it.
      void Ask    (const std::string& sText, bool bEnter);

      // Whether the box is open. What changes while it is closed waits.
      void Open   (bool bOpen);

      // Once a frame, outermost fabric first. Sends what is due, and true when
      // jContent is not what it was last time.
      bool Update (const std::vector<PROVIDER>& aProvider, nlohmann::json& jContent);

   private:
      struct ASKED
      {
         uint64_t              twFabricIx = 0;
         int                   nDepth     = 0;
         size_t                nGroup     = 0;
         bool                  bDone      = false;
         std::set<std::string> asPending;              // the types it has said are on their way
      };

      struct GROUP
      {
         uint64_t       twFabricIx = 0;
         int            nDepth     = 0;
         bool           bPending   = false;            // stands for what is on its way, and has no items
         std::string    sType;
         nlohmann::json jItem;
      };

      ASKED* Asked_Find (uint64_t twFabricIx, uint64_t twQueryIx);
      void   Cancel     (const std::vector<PROVIDER>& aProvider);
      void   Send       (const std::vector<PROVIDER>& aProvider);
      bool   IsAsking   () const;

      std::mutex                            m_mxSearch;
      std::string                           m_sText;
      bool                                  m_bEnter    = false;
      bool                                  m_bOpen     = false;
      bool                                  m_bDue      = false;    // m_sText has not been sent
      std::chrono::steady_clock::time_point m_tpDue;
      std::chrono::steady_clock::time_point m_tpSent;
      uint64_t                              m_twQueryIx = 0;
      std::vector<ASKED>                    m_aAsked;
      std::vector<GROUP>                    m_aGroup;
      bool                                  m_bStale    = false;    // m_aGroup answers the query before this one
      bool                                  m_bChanged  = true;
      nlohmann::json                        m_jFabric;
   };
}

#endif // SNEEZE_SCENE_SEARCH_H
