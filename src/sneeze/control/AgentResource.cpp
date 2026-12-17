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

#include "Control.h"

using namespace SNEEZE;

void JOB_RESOURCE::Complete_Deliver ()
{
}

AGENT::RESOURCE::RESOURCE (POOL* pPool, int nAgentIz)
   : AGENT (pPool, nAgentIz)
{
}

AGENT::RESOURCE::~RESOURCE ()
{
   Join ();
}

void AGENT::RESOURCE::Main ()
{
   Ready ();

   Wait ([this] { return Job (); });
}

bool AGENT::RESOURCE::Job ()
{
   bool bResult, bJob;
   JOB_RESOURCE* pJob_Resource = nullptr;
   auto* pPool_Queue = static_cast<POOL_QUEUE<JOB_RESOURCE*>*> (m_pPool);

   while (true)
   {
      bResult = IsShutdown ();
      bJob    = pPool_Queue->Grab (pJob_Resource);

      m_bBusy.store (bJob, std::memory_order_release);

      if (bJob)  // flush out all jobs before shutdown
      {
         if (!pJob_Resource->IsCancelled ())
            pJob_Resource->Execute ();

         pJob_Resource->Complete ();
      }
      else break;
   }

   return bResult;
}
