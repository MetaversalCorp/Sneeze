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

#ifndef SNEEZE_UI_PANEL_H
#define SNEEZE_UI_PANEL_H

#include "Typing.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace Rml
{
   class Context;
   class ElementDocument;
}

namespace SNEEZE
{
   class ENGINE;
   class LOCAL_SCOPE;

   namespace DEP
   {
      class UI_RENDER;

      // One in-scene UI panel: its own RmlUi context and document, rasterized
      // into a straight-alpha pixel buffer it owns. The owning MAP_OBJECT_PANEL
      // holds one of these; a scene may hold many. Global RmlUi lifecycle (init,
      // fonts) and the single shared render interface live in UI_CONTEXT; each
      // panel drives its own document through that shared interface (panels
      // render one at a time under the UI lock) and copies the result out.
      class UI_PANEL
      {
      public:
         UI_PANEL ();
         ~UI_PANEL ();

         // Set the RML+CSS document source. Marks the canvas dirty so the next
         // Render rasterizes. If never called, a built-in default document is
         // used (the current test panel).
         void Source (const std::string& sSource);
         const std::string& Source () const;

         // Rasterize the document into the canvas at the given pixel size.
         // dDensity is RmlUi's dp-to-px ratio (1 = CSS px is one texture pixel).
         // Lazily creates the RmlUi context/document on the first call. Runs on
         // a RESOURCE agent. Re-rasterizes only when dirty, so calling every
         // frame is cheap. Returns true if Pixels() is valid.
         bool Render (ENGINE* pEngine, int nWidth, int nHeight, float dDensity, const std::string& sUrl_Fabric = std::string (), const LOCAL_SCOPE* pLocal_Scope = nullptr);

         // Pointer sample in raster pixels, origin at the top left. A negative
         // coordinate means the pointer left the quad. Must be called on the
         // compositor thread. Returns the id of an element clicked by bUp.
         std::string Pointer (int nX, int nY, bool bDown, bool bUp);

         // For the text field a press gave the focus. Escape takes it away, and
         // so does Blur. Must be called on the compositor thread.
         void        Keystroke (const KEYSTROKE& Keystroke);
         void        Blur ();

         // Whether a field has the focus and takes lines. Where it is in the
         // window is not known here.
         FIELD       Field () const;

         // For what the last Pointer was on.
         eCURSOR     Cursor () const;

         int            Width  () const { return m_nWidth; }
         int            Height () const { return m_nHeight; }
         uint32_t       Serial () const { return m_nSerial; }
         const uint8_t* Pixels () const;   // straight-alpha RGBA8, row-major, top-down
         bool           Dirty  () const;
         void           Snapshot (const uint8_t*& pbPixels, int& nWidth, int& nHeight, uint32_t& nSerial) const;

         // Age out replaced pixel buffers. Called after EndFrame. Keeps the
         // last few so a deferred GPU read cannot hit a freed buffer.
         static void Retire ();

      private:
         class CLICK;

         bool EnsureDocument ();
         void Straighten (UI_RENDER* pUi_Render);   // premultiplied canvas -> straight-alpha output
         void Publish (int nWidth, int nHeight);
         void DetachClick ();
         void Field_Update ();
         bool IsBlink () const;                     // the caret has to be drawn again

         ENGINE*               m_pEngine;
         Rml::Context*         m_pRmlContext;
         Rml::ElementDocument* m_pDocument;
         CLICK*                m_pClick;
         std::string           m_sSource;
         std::string           m_sName;
         std::string           m_sUrl_Fabric;
         const LOCAL_SCOPE*    m_pLocal_Scope;
         std::string           m_sClick;
         std::vector<uint8_t>  m_aStraight;
         std::vector<uint8_t>  m_aStraight_Draw;
         std::vector<std::vector<uint8_t>> m_aRetired;
         mutable std::mutex    m_mxPanel;
         int                   m_nWidth;
         int                   m_nHeight;
         float                 m_dDensity;
         uint32_t              m_nSerial;
         int                   m_nWaitLive;
         bool                  m_bDirty;
         bool                  m_bOver;
         bool                  m_bListening;
         FIELD                 m_Field;             // under m_mxPanel
         std::atomic<eCURSOR>  m_eCursor;
         std::atomic<int64_t>  m_nBlink;            // steady_clock ticks, or the largest when no caret shows
      };
   } // namespace DEP
}
#endif // SNEEZE_UI_PANEL_H
