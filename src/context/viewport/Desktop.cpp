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

#include "Viewport.h"
#include "sneeze/control/Control.h"

using namespace SNEEZE;

// ===========================================================================
// Impl
//
// The renderer is touched on the compositor thread alone (Filament's rule). The
// host's thread only looks at whether there is one, while no job is running that
// could change it.
// ===========================================================================

class DESKTOP::Impl
{
public:
   explicit Impl (ENGINE* pEngine) :
      m_pEngine       (pEngine),
      m_pRenderer     (nullptr),
      m_pNativeWindow (nullptr)
   {
   }

   ENGINE*              m_pEngine;
   VIEWPORT::RENDERER*  m_pRenderer;
   void*                m_pNativeWindow;     // the window m_pRenderer draws in
};

// ===========================================================================
// DESKTOP
// ===========================================================================

DESKTOP::DESKTOP (ENGINE* pEngine) :
   m_pImpl (new Impl (pEngine))
{
}

DESKTOP::~DESKTOP ()
{
   Release ();

   delete m_pImpl;
}

void DESKTOP::Release ()
{
   if (m_pImpl->m_pRenderer)
   {
      JOB_COMPOSITOR* pJob_Compositor = new JOB_COMPOSITOR (this);

      m_pImpl->m_pEngine->Queue_Post_Compositor (pJob_Compositor);

      pJob_Compositor->Cancel (); // blocks until renderer is destroyed

      delete pJob_Compositor;
   }
}

// ---------------------------------------------------------------------------
// Compositor thread
// ---------------------------------------------------------------------------

void DESKTOP::Renderer_Keep (VIEWPORT::RENDERER* pRenderer, void* pNativeWindow)
{
   Renderer_Shutdown ();

   pRenderer->Scene_Release ();

   m_pImpl->m_pRenderer     = pRenderer;
   m_pImpl->m_pNativeWindow = pNativeWindow;
}

VIEWPORT::RENDERER* DESKTOP::Renderer_Take (void* pNativeWindow)
{
   VIEWPORT::RENDERER* pRenderer = nullptr;

   if (m_pImpl->m_pNativeWindow == pNativeWindow)
   {
      pRenderer = m_pImpl->m_pRenderer;

      m_pImpl->m_pRenderer = nullptr;
   }
   else Renderer_Shutdown ();

   return pRenderer;
}

void DESKTOP::Renderer_Shutdown ()
{
   delete m_pImpl->m_pRenderer;
   m_pImpl->m_pRenderer = nullptr;
}
