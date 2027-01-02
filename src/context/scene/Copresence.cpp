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

#include "Copresence.h"
#include "Container.h"

#include <sneeze_abi.h>

using namespace SNEEZE;

bool COPRESENCE::Register (uint64_t twFabricIx, const std::string& sOwner, const std::string& sJson, std::string& sError)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   auto  it      = m_mapPanel.find (twFabricIx);
   PANEL Panel   = (it == m_mapPanel.end ()) ? PANEL ("guest." + std::to_string (twFabricIx) + ".", sOwner) : it->second;
   bool  bResult = Panel.Layout (nlohmann::json::parse (sJson, nullptr, false), sError);

   if (bResult)
   {
      m_mapPanel.insert_or_assign (twFabricIx, std::move (Panel));
      m_bChanged = true;
   }

   return bResult;
}

void COPRESENCE::Unregister (uint64_t twFabricIx)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   m_mapPanel.erase (twFabricIx);
   m_mapSound.erase (twFabricIx);

   // It knows, so it is not told, and if it registers again it has to be.
   if (twFabricIx == m_twFabricIx_Focus)
   {
      m_twFabricIx_Focus = 0;
      m_bActive          = false;
      m_bChanged         = true;
      m_nSound++;
   }
}

bool COPRESENCE::IsRegistered (uint64_t twFabricIx) const
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   return m_mapPanel.count (twFabricIx) > 0;
}

bool COPRESENCE::Value (uint64_t twFabricIx, const std::string& sJson, std::string& sError)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   auto it      = m_mapPanel.find (twFabricIx);
   bool bResult = false;

   if (it == m_mapPanel.end ())
      sError = "the fabric has not registered";
   else
      bResult = it->second.Value (nlohmann::json::parse (sJson, nullptr, false), sError);

   m_bChanged = m_bChanged  ||  bResult;

   return bResult;
}

uint64_t COPRESENCE::Sound (uint64_t twFabricIx, const std::string& sJson, std::string& sError)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   nlohmann::json jSound   = nlohmann::json::parse (sJson, nullptr, false);
   uint64_t       twResult = 0;

   sError.clear ();

   if (m_mapPanel.count (twFabricIx) == 0)
      sError = "the fabric has not registered";
   else if (!jSound.is_object ())
      sError = "it is not a JSON object";
   else
   {
      for (const auto& One : jSound.items ())
      {
         if (!One.value ().is_number ())
            sError = One.key () + " is not a number";
      }
   }

   if (sError.empty ())
   {
      twResult               = ++m_twSoundIx;
      m_mapSound[twFabricIx] = { twFabricIx, twResult, std::move (jSound) };
      m_nSound++;
   }

   return twResult;
}

COPRESENCE::SOUND COPRESENCE::Sound () const
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   auto it = m_mapSound.find (m_twFabricIx_Focus);

   return (it == m_mapSound.end ()) ? SOUND () : it->second;
}

void COPRESENCE::Sound_Result (uint64_t twFabricIx, uint64_t twSoundIx, bool bAccepted)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   m_aResult.push_back ({ twFabricIx, twSoundIx, bAccepted });
}

void COPRESENCE::Status (eSTATUS eStatus)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   m_bChanged = m_bChanged  ||  (eStatus != m_eStatus);
   m_eStatus  = eStatus;
}

uint32_t COPRESENCE::Sound_Serial () const
{
   return m_nSound;
}

bool COPRESENCE::IsActive () const
{
   return m_bActive;
}

// The HUD already shows what the user did, so nothing has changed for it.
void COPRESENCE::Event (const std::vector<PROVIDER>& aProvider, const std::string& sName, const nlohmann::json& jValue)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   for (const PROVIDER& Provider : aProvider)
   {
      auto        it = m_mapPanel.find (Provider.twFabricIx);
      std::string sId;

      if (it != m_mapPanel.end ()  &&  it->second.Event (sName, jValue, sId))
         Provider.pContainer->Copresence_Notify (Provider.twFabricIx, kSNEEZE_ABI_METHOD_COPRESENCE_EVENT, 0, 0, sId, jValue.dump ());
   }
}

bool COPRESENCE::Update (const std::vector<PROVIDER>& aProvider, nlohmann::json& jContent)
{
   std::lock_guard<std::mutex> guard (m_mxCopresence);

   const PROVIDER* pFocus = nullptr;
   const PROVIDER* pWas   = nullptr;

   for (const PROVIDER& Provider : aProvider)
   {
      if (Provider.twFabricIx == m_twFabricIx_Focus)
         pWas = &Provider;

      if (Provider.bInside  &&  m_mapPanel.count (Provider.twFabricIx) > 0  &&  (!pFocus  ||  Provider.nDepth < pFocus->nDepth  ||  (Provider.nDepth == pFocus->nDepth  &&  Provider.twFabricIx < pFocus->twFabricIx)))
         pFocus = &Provider;

      for (const RESULT& Result : m_aResult)
      {
         if (Result.twFabricIx == Provider.twFabricIx)
            Provider.pContainer->Copresence_Notify (Provider.twFabricIx, kSNEEZE_ABI_METHOD_COPRESENCE_SOUND_RESULT, Result.twSoundIx, Result.bAccepted ? 1 : 0, std::string (), std::string ());
      }
   }

   m_aResult.clear ();

   uint64_t twFocus = pFocus ? pFocus->twFabricIx : 0;

   if (twFocus != m_twFabricIx_Focus)
   {
      // One that has closed is not there to be told.
      if (pWas)
         pWas->pContainer->Copresence_Notify (pWas->twFabricIx, kSNEEZE_ABI_METHOD_COPRESENCE_FOCUS, 0, 0, std::string (), std::string ());

      if (pFocus)
         pFocus->pContainer->Copresence_Notify (twFocus, kSNEEZE_ABI_METHOD_COPRESENCE_FOCUS, 1, 0, std::string (), std::string ());

      m_twFabricIx_Focus = twFocus;
      m_bActive          = (pFocus != nullptr);
      m_bChanged         = true;
      m_nSound++;
   }

   bool bResult = m_bChanged;

   if (bResult)
   {
      jContent = nlohmann::json::object ();

      if (pFocus)
      {
         const PANEL& Panel = m_mapPanel.at (twFocus);

         jContent            = Panel.Content ();
         jContent["sOwner"]  = Panel.Owner ();
         jContent["sStatus"] = (m_eStatus == kSTATUS_OPEN) ? "open" : (m_eStatus == kSTATUS_OPENING) ? "opening" : "closed";
      }

      m_bChanged = false;
   }

   return bResult;
}
