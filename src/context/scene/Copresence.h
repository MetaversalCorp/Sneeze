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

#ifndef SNEEZE_SCENE_COPRESENCE_H
#define SNEEZE_SCENE_COPRESENCE_H

#include "Panel.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace SNEEZE
{
   class CONTAINER;

   // ------------------------------------------------------------------------
   // COPRESENCE - the fabrics that bring people together, and the one of them
   // that has the browser's attention. That one fills part of the quick menu.
   //
   // Fabrics register and set values from NETWORK agents, and the compositor
   // calls Update and Event. m_mxCopresence is never held across a call into a
   // module.
   // ------------------------------------------------------------------------

   class COPRESENCE
   {
   public:
      static constexpr int LAYOUT_MAX = 256 * 1024;      // bytes

      enum eSTATUS
      {
         kSTATUS_CLOSED,
         kSTATUS_OPENING,
         kSTATUS_OPEN,
      };

      struct PROVIDER
      {
         uint64_t   twFabricIx = 0;
         CONTAINER* pContainer = nullptr;
         int        nDepth     = 0;          // 0 is the primary
         bool       bInside    = false;      // the user is inside it
      };

      // The fabric's part of the quick menu, and its windows: see PANEL::Layout.
      // Again, it replaces them. sOwner is the fabric's name.
      bool Register     (uint64_t twFabricIx, const std::string& sOwner, const std::string& sJson, std::string& sError);
      void Unregister   (uint64_t twFabricIx);
      bool IsRegistered (uint64_t twFabricIx) const;
      bool Value        (uint64_t twFabricIx, const std::string& sJson, std::string& sError);

      struct SOUND
      {
         uint64_t       twFabricIx = 0;
         uint64_t       twSoundIx  = 0;
         nlohmann::json jSound     = nlohmann::json::object ();
      };

      // How people are to be heard: numbers by name, in the terms of the fabric's
      // own service, which is all that knows what they mean. Returns the twSoundIx
      // its answer will have, or 0 when it is malformed.
      uint64_t Sound        (uint64_t twFabricIx, const std::string& sJson, std::string& sError);

      // What the fabric with the focus gave, empty when it gave nothing. The serial
      // changes whenever that may have, starts at 1, and takes no lock.
      SOUND    Sound        () const;
      uint32_t Sound_Serial () const;

      // Whether the service took one. The fabric is told at the next Update.
      void     Sound_Result (uint64_t twFabricIx, uint64_t twSoundIx, bool bAccepted);

      // The connection to the service that carries everyone, from whatever holds it.
      // Closed until it says.
      void Status       (eSTATUS eStatus);

      // Whether any fabric has the focus. Takes no lock.
      bool IsActive     () const;

      // What the user did, as the HUD names it.
      void Event        (const std::vector<PROVIDER>& aProvider, const std::string& sName, const nlohmann::json& jValue);

      // Once a frame. Gives the focus to the outermost fabric the user is inside,
      // the earliest of several, and tells them. True when jContent is new for the
      // HUD: that fabric's panel, with its name (sOwner) and the connection's status
      // (sStatus: closed, opening, or open), or an empty object.
      bool Update       (const std::vector<PROVIDER>& aProvider, nlohmann::json& jContent);

   private:
      struct RESULT
      {
         uint64_t twFabricIx;
         uint64_t twSoundIx;
         bool     bAccepted;
      };

      mutable std::mutex        m_mxCopresence;
      std::map<uint64_t, PANEL> m_mapPanel;              // by fabric
      std::map<uint64_t, SOUND> m_mapSound;              // by fabric
      std::vector<RESULT>       m_aResult;               // not yet told
      uint64_t                  m_twSoundIx        = 0;  // the last given out
      uint64_t                  m_twFabricIx_Focus = 0;
      eSTATUS                   m_eStatus          = kSTATUS_CLOSED;
      std::atomic<uint32_t>     m_nSound   { 1 };
      std::atomic<bool>         m_bActive  { false };
      bool                      m_bChanged = true;
   };
}

#endif // SNEEZE_SCENE_COPRESENCE_H
