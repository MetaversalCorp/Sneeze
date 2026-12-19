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

#include "ui/Ui_Panel.h"
#include "ui/Ui_Context.h"
#include "ui/Ui_Render.h"
#include "camera/Capture.h"
#include "vps/Vps.h"
#include "Sneeze.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/EventListener.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

using namespace SNEEZE::DEP;

namespace
{
   std::atomic<int> s_nPanelSeq { 0 };

   // Raster generation, engine-wide rather than per panel. The renderer decides
   // whether a panel's pixels are the ones it already uploaded by comparing this
   // value, and it finds a panel by the address of its pixel buffer -- an address
   // the allocator hands out again once a panel is destroyed. A per-panel counter
   // made every freshly built panel claim the same generation, so a reused address
   // carrying a different document looked like an upload already done and the
   // stale image stayed on screen. One counter for all panels means no two rasters
   // anywhere ever share a generation.
   std::atomic<uint32_t> s_nSerialSeq { 0 };

   std::mutex              s_mxRetire;
   std::vector<UI_PANEL*>  s_apRetire;

   // Default panel document: a translucent, bordered panel with Inter text and
   // a glow on the heading -- proves real RML+CSS (background alpha, borders,
   // font effects) rasterized and composited over the 3D scene. RmlUi has no
   // HTML user-agent stylesheet, so block-level display must be set explicitly
   // (elements default to inline). Separators use the literal UTF-8 middot
   // (\xC2\xB7); RML does not decode named entities like &middot;.
   const char* const szDEFAULT_DOC =
      "<rml>"
      "<head><style>"
      "body { display: block; width: 100%; height: 100%; font-family: Inter; font-weight: normal; color: #e9eef6; }"
      "#panel {"
      "   display: block; position: absolute; left: 7%; top: 7%; width: 86%; height: 86%;"
      "   box-sizing: border-box;"
      "   padding: 26px 26px;"
      "   overflow: hidden;"
      "   background-color: rgba(22, 25, 30, 224);"
      "   border-width: 1px; border-color: rgba(255, 255, 255, 30);"
      "   border-radius: 18px;"
      "}"
      ".hd { display: flex; align-items: center; justify-content: space-between; margin: 0 0 20px 0; }"
      ".title { display: inline-block; font-size: 19px; font-weight: 600; color: #f2f5f9; }"
      ".x { display: inline-block; font-size: 17px; color: #8b94a3; }"
      ".row { display: flex; align-items: center; justify-content: space-between; padding: 9px 0; }"
      ".label { display: inline-block; font-size: 15px; color: #c4ccd8; }"
      ".dd { display: inline-block; font-size: 13px; color: #d2d9e4;"
      "      background-color: rgba(255, 255, 255, 16); border-radius: 7px; padding: 5px 11px; }"
      ".toggle { display: inline-block; position: relative; width: 38px; height: 20px;"
      "          border-radius: 10px; background-color: #ff8a3d; }"
      ".knob { position: absolute; top: 3px; left: 21px; width: 14px; height: 14px;"
      "        border-radius: 7px; background-color: #ffffff; }"
      ".btn { display: block; margin: 20px 0 0 0; padding: 12px 0; text-align: center;"
      "       color: #dbe2ec; font-size: 14px; font-weight: 500;"
      "       border-width: 1px; border-color: rgba(255, 255, 255, 40); border-radius: 11px;"
      "       background-color: rgba(255, 255, 255, 8); }"
      "</style></head>"
      "<body>"
      "<div id='panel'>"
      "<div class='hd'><span class='title'>Environment</span><span class='x'>\xC3\x97</span></div>"
      "<div class='row'><span class='label'>Scene</span><span class='dd'>Terminal A \xE2\x96\xBE</span></div>"
      "<div class='row'><span class='label'>Lighting</span><span class='dd'>Evening \xE2\x96\xBE</span></div>"
      "<div class='row'><span class='label'>Crowd Level</span><span class='dd'>Moderate \xE2\x96\xBE</span></div>"
      "<div class='row'><span class='label'>Ambient Audio</span><span class='toggle'><span class='knob'></span></span></div>"
      "<div class='row'><span class='label'>Live Data</span><span class='toggle'><span class='knob'></span></span></div>"
      "<div class='btn'>Reset to Default</div>"
      "</div>"
      "</body>"
      "</rml>";

   void Element_Text (Rml::ElementDocument* pDocument, const char* szId, const char* szText)
   {
      if (pDocument  &&  szId  &&  szText)
      {
         if (Rml::Element* pElement = pDocument->GetElementById (szId))
            pElement->SetInnerRML (szText);
      }
   }

   // Opt-in: a fabric that wants live calibration puts spans with these ids in
   // its RML. camera.json has none of them, so it is unchanged.
   bool Fill_Intrinsics (Rml::ElementDocument* pDocument, CAPTURE* pCapture, int nDevice, std::string& sLast)
   {
      bool bChanged = false;

      if (pDocument  &&  pCapture
       &&  (pDocument->GetElementById ("cam-status")
         ||  pDocument->GetElementById ("cam-name")
         ||  pDocument->GetElementById ("cam-model")
         ||  pDocument->GetElementById ("cam-size")
         ||  pDocument->GetElementById ("cam-fx")
         ||  pDocument->GetElementById ("cam-fy")
         ||  pDocument->GetElementById ("cam-cx")
         ||  pDocument->GetElementById ("cam-cy")
         ||  pDocument->GetElementById ("cam-orientation")))
      {
         CAPTURE::INTRINSICS Intrinsics;
         const bool          bOk = (nDevice >= 0)  &&  pCapture->Device_Intrinsics (nDevice, Intrinsics);
         const std::string   sName = (nDevice >= 0) ? pCapture->Device_Name (nDevice) : std::string ();

         char szKey[256];
         if (bOk)
         {
            std::snprintf (szKey, sizeof (szKey), "%s %s %dx%d %.6f %.6f %.6f %.6f %d",
               CAPTURE::Model_Name (Intrinsics.eModel),
               sName.c_str (),
               Intrinsics.nWidth, Intrinsics.nHeight,
               Intrinsics.dFx, Intrinsics.dFy, Intrinsics.dCx, Intrinsics.dCy,
               static_cast<int> (Intrinsics.eOrientation));
         }
         else
         {
            std::snprintf (szKey, sizeof (szKey), "waiting %d", nDevice);
         }

         if (sLast != szKey)
         {
            sLast = szKey;
            if (bOk)
            {
               char szSize[32];
               char szFx[32];
               char szFy[32];
               char szCx[32];
               char szCy[32];
               std::snprintf (szSize, sizeof (szSize), "%d x %d", Intrinsics.nWidth, Intrinsics.nHeight);
               std::snprintf (szFx,   sizeof (szFx),   "%.2f",    Intrinsics.dFx);
               std::snprintf (szFy,   sizeof (szFy),   "%.2f",    Intrinsics.dFy);
               std::snprintf (szCx,   sizeof (szCx),   "%.2f",    Intrinsics.dCx);
               std::snprintf (szCy,   sizeof (szCy),   "%.2f",    Intrinsics.dCy);
               Element_Text (pDocument, "cam-status",      "ready");
               Element_Text (pDocument, "cam-name",        sName.c_str ());
               Element_Text (pDocument, "cam-model",       CAPTURE::Model_Name (Intrinsics.eModel));
               Element_Text (pDocument, "cam-size",        szSize);
               Element_Text (pDocument, "cam-fx",          szFx);
               Element_Text (pDocument, "cam-fy",          szFy);
               Element_Text (pDocument, "cam-cx",          szCx);
               Element_Text (pDocument, "cam-cy",          szCy);
               Element_Text (pDocument, "cam-orientation", CAPTURE::Orientation_Name (Intrinsics.eOrientation));
            }
            else
            {
               Element_Text (pDocument, "cam-status", "waiting");
            }
            bChanged = true;
         }
      }

      return bChanged;
   }

   // Opt-in, same as the cam-* ids. A fabric that wants the latest VPS answer
   // puts a span with id vps-status in its RML. The panel stays where its
   // node transform put it.
   bool Fill_Vps (Rml::ElementDocument* pDocument, SNEEZE::ENGINE* pEngine, std::string& sLast)
   {
      bool bChanged = false;
      bool bHas     = pDocument  &&  pDocument->GetElementById ("vps-status");

      if (bHas)
      {
         VPS* pVps = pEngine ? pEngine->Vps () : nullptr;
         VPS::POSE Pose;
         std::string sStatus = "off";
         std::string sMap = "--";
         std::string sPos = "--";
         std::string sRot = "--";
         std::string sConf = "--";

         if (pVps  &&  pVps->IsRunning ())
         {
            Pose = pVps->Pose ();
            std::string sSelected = pVps->Map_Selected ();
            std::string sNote = pVps->Note ();

            if (sSelected.empty ())
            {
               sStatus = "choose a map";
            }
            else if (Pose.bValid)
            {
               sStatus = "pose";
               char szPos[96];
               char szRot[128];
               char szConf[32];
               std::snprintf (szPos, sizeof (szPos), "%.2f, %.2f, %.2f", Pose.aPosition[0], Pose.aPosition[1], Pose.aPosition[2]);
               std::snprintf (szRot, sizeof (szRot), "%.3f %.3f %.3f %.3f", Pose.aRotation[0], Pose.aRotation[1], Pose.aRotation[2], Pose.aRotation[3]);
               std::snprintf (szConf, sizeof (szConf), "%.3f", Pose.dConfidence);
               sPos = szPos;
               sRot = szRot;
               sConf = szConf;
            }
            else if (!sNote.empty ())
            {
               sStatus = sNote;
               sPos    = sNote;
            }
            else
            {
               sStatus = "localizing";
               sPos    = "localizing";
            }

            if (!sSelected.empty ())
            {
               std::vector<VPS::MAP> aMap;
               pVps->Maps (aMap);
               sMap = sSelected;
               for (const VPS::MAP& Map : aMap)
               {
                  if (Map.sId == sSelected  &&  !Map.sName.empty ())
                     sMap = Map.sName;
               }
            }
         }

         std::string sKey = sStatus + "|" + sMap + "|" + sPos + "|" + sRot + "|" + sConf;
         if (sLast != sKey)
         {
            sLast = sKey;
            Element_Text (pDocument, "vps-status", sStatus.c_str ());
            Element_Text (pDocument, "vps-map",    sMap.c_str ());
            Element_Text (pDocument, "vps-pos",    sPos.c_str ());
            Element_Text (pDocument, "vps-rot",    sRot.c_str ());
            Element_Text (pDocument, "vps-conf",   sConf.c_str ());
            bChanged = true;
         }
      }

      return bChanged;
   }
} // anonymous namespace

class SNEEZE::DEP::UI_PANEL::CLICK : public Rml::EventListener
{
public:
   explicit CLICK (std::string* pId) : m_pId (pId) {}

   void ProcessEvent (Rml::Event& Event) override
   {
      if (!m_pId)
         return;

      Rml::Element* pElement = Event.GetTargetElement ();

      while (pElement)
      {
         const Rml::String& sId = pElement->GetId ();

         if (!sId.empty ())
         {
            *m_pId = sId;
            return;
         }

         pElement = pElement->GetParentNode ();
      }
   }

private:
   std::string* m_pId;
};

UI_PANEL::UI_PANEL ()
   : m_pEngine (nullptr)
   , m_pRmlContext (nullptr)
   , m_pDocument (nullptr)
   , m_pClick (nullptr)
   , m_sSource (szDEFAULT_DOC)
   , m_sName ("panel" + std::to_string (s_nPanelSeq.fetch_add (1)))
   , m_nWidth (0)
   , m_nHeight (0)
   , m_dDensity (0.0f)
   , m_nSerial (0)
   , m_nWaitLive (0)
   , m_bDirty (true)
   , m_sIntrinsicsLast ()
   , m_sVpsLast ()
   , m_bOver (false)
   , m_bListening (false)
{
   m_pClick = new CLICK (&m_sClick);
}

UI_PANEL::~UI_PANEL ()
{
   SNEEZE::ENGINE::UI_GUARD uiGuard;   // serialize process-global RmlUi access

   {
      std::lock_guard<std::mutex> lock (s_mxRetire);
      s_apRetire.erase (std::remove (s_apRetire.begin (), s_apRetire.end (), this), s_apRetire.end ());
   }

   DetachClick ();

   if (m_pDocument)
   {
      m_pDocument->Close ();
      m_pDocument = nullptr;
   }

   delete m_pClick;
   m_pClick = nullptr;
   // Remove only this panel's context. The render interface is shared and owned
   // by UI_CONTEXT, so it is not touched here -- that single interface must stay
   // alive for the whole engine so RmlUi never releases a render manager for a
   // freed interface (which is what the host's ReleaseRenderManagers would hit).
   if (m_pRmlContext)
   {
      Rml::RemoveContext (m_sName);
      m_pRmlContext = nullptr;
   }
}

const std::string& UI_PANEL::Source () const
{
   return m_sSource;
}

void UI_PANEL::Source (const std::string& sSource)
{
   // Close() mutates the process-global RmlUi tree. The compositor renders
   // that tree under the same lock; doing it here without the lock aborts
   // the host (the failure a live RML rewrite used to hit).
   SNEEZE::ENGINE::UI_GUARD uiGuard;

   if (sSource != m_sSource)
   {
      m_sSource = sSource;
      DetachClick ();
      if (m_pDocument)
      {
         m_pDocument->Close ();
         m_pDocument = nullptr;
      }
      m_bOver = false;
      m_bDirty = true;
   }
}

void UI_PANEL::DetachClick ()
{
   if (m_pDocument  &&  m_pClick  &&  m_bListening)
   {
      m_pDocument->RemoveEventListener (Rml::EventId::Click, m_pClick, false);
      m_bListening = false;
   }
}

std::string UI_PANEL::Pointer (int nX, int nY, bool bDown, bool bUp)
{
   SNEEZE::ENGINE::UI_GUARD uiGuard;

   std::string sClick;
   m_sClick.clear ();

   if (m_pRmlContext  &&  m_pDocument)
   {
      if (nX < 0  ||  nY < 0)
      {
         if (m_bOver)
         {
            m_pRmlContext->ProcessMouseLeave ();
            m_bOver = false;
            m_bDirty = true;
         }

         if (bUp)
         {
            m_pRmlContext->ProcessMouseButtonUp (0, 0);
            m_bDirty = true;
         }
      }
      else
      {
         bool bMiss = m_pRmlContext->ProcessMouseMove (nX, nY, 0);
         bool bOver = !bMiss;

         if (bOver != m_bOver)
         {
            m_bOver = bOver;
            m_bDirty = true;
         }

         if (bDown)
         {
            m_pRmlContext->ProcessMouseButtonDown (0, 0);
            m_bDirty = true;
         }

         if (bUp)
         {
            m_pRmlContext->ProcessMouseButtonUp (0, 0);
            m_bDirty = true;
            sClick = m_sClick;
         }
      }
   }

   return sClick;
}

bool UI_PANEL::EnsureDocument ()
{
   bool bResult = (m_pDocument != nullptr);

   if (!bResult  &&  m_pRmlContext)
   {
      m_pDocument = m_pRmlContext->LoadDocumentFromMemory (m_sSource);
      if (m_pDocument)
      {
         m_pDocument->Show ();

         if (m_pClick  &&  !m_bListening)
         {
            m_pDocument->AddEventListener (Rml::EventId::Click, m_pClick, false);
            m_bListening = true;
         }

         bResult = true;
      }
      else if (m_pEngine)
      {
         m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "UI_PANEL", "LoadDocumentFromMemory failed");
      }
   }

   return bResult;
}

bool UI_PANEL::Render (ENGINE* pEngine, int nWidth, int nHeight, float dDensity)
{
   SNEEZE::ENGINE::UI_GUARD uiGuard;   // serialize process-global RmlUi access

   bool bResult = false;

   m_pEngine = pEngine;

   if (dDensity < 1.0f)
      dDensity = 1.0f;

   UI_CONTEXT* pUi_Context = pEngine ? pEngine->Ui_Context () : nullptr;
   UI_RENDER*  pUi_Render  = pUi_Context ? pUi_Context->Render () : nullptr;

   if (pUi_Context  &&  pUi_Render  &&  nWidth > 0  &&  nHeight > 0)
   {
      // Bind this panel's context to the one shared render interface. Many
      // contexts on one interface is the normal RmlUi arrangement; panels render
      // one at a time on the compositor thread, so the interface's single canvas
      // is reused as scratch and the result is copied out per panel.
      // dDensity scales the 'dp' unit. CSS 'px' stays one texture pixel, so a
      // document written in dp keeps its layout when the raster is supersampled.
      if (!m_pRmlContext)
      {
         m_pRmlContext = Rml::CreateContext (m_sName, Rml::Vector2i (nWidth, nHeight), pUi_Render);
         if (m_pRmlContext)
         {
            m_pRmlContext->SetDensityIndependentPixelRatio (dDensity);
            m_dDensity = dDensity;
            m_bDirty = true;
         }
      }
      else
      {
         if (m_nWidth != nWidth  ||  m_nHeight != nHeight)
         {
            m_pRmlContext->SetDimensions (Rml::Vector2i (nWidth, nHeight));
            m_bDirty = true;
         }
         if (m_dDensity != dDensity)
         {
            m_pRmlContext->SetDensityIndependentPixelRatio (dDensity);
            m_dDensity = dDensity;
            m_bDirty = true;
         }
      }

      if (m_pRmlContext  &&  EnsureDocument ())
      {
         const bool bLive = pUi_Render->LiveTexture_Update ();
         if (Fill_Intrinsics (m_pDocument, pEngine ? pEngine->Capture () : nullptr, pUi_Render->LiveDevice (), m_sIntrinsicsLast))
            m_bDirty = true;
         if (Fill_Vps (m_pDocument, pEngine, m_sVpsLast))
            m_bDirty = true;

         // A new camera sample only needs the img rect rewritten. A full RmlUi
         // software raster of the panel is what drops a 60 Hz compositor.
         // A size or density change sets m_bDirty and must take the full path,
         // because the stamp writes into the previous canvas.
         bool bStamp = false;
         int  nStampW = 0;
         int  nStampH = 0;
         {
            std::lock_guard<std::mutex> lock (m_mxPanel);
            bStamp = bLive  &&  !m_bDirty  &&  !m_aStraight.empty ();
            if (bStamp)
            {
               m_aStraight_Draw = m_aStraight;
               nStampW = m_nWidth;
               nStampH = m_nHeight;
            }
         }

         if (bStamp)
         {
            if (pUi_Render->LiveTexture_Stamp (m_aStraight_Draw.data (), nStampW, nStampH))
               Publish (nStampW, nStampH);
         }
         else
         {
            if (bLive)
               m_bDirty = true;

            if (m_bDirty)
            {
               // The shared canvas may have been left at another panel's size, so
               // size it to this panel before rendering. The first pass also runs
               // LoadTexture so camera:// devices open.
               pUi_Render->Resize (nWidth, nHeight);
               m_pRmlContext->Update ();
               pUi_Render->Clear ();
               m_pRmlContext->Render ();
               Straighten (pUi_Render);
               m_bDirty = false;
            }
         }

         // Hold the panel off the GPU until the first camera sample (or a
         // short timeout) so the first ANARI copy is a real frame, not the
         // opaque placeholder that LoadTexture installs.
         if (pUi_Render->LiveTexture_Waiting ()  &&  m_nWaitLive < 90)
         {
            m_nWaitLive++;
            m_bDirty = true;
         }
         else
         {
            std::lock_guard<std::mutex> lock (m_mxPanel);
            bResult = !m_aStraight.empty ();
         }
      }
   }

   return bResult;
}

void UI_PANEL::Straighten (UI_RENDER* pUi_Render)
{
   // The UI canvas is premultiplied alpha; the renderer's unlit "blend" material
   // expects straight alpha, so convert here -- the panel owns the UI-format
   // knowledge so the renderer stays UI-agnostic.
   const int      nWidth  = pUi_Render->Width ();
   const int      nHeight = pUi_Render->Height ();
   const uint8_t* pSrc    = pUi_Render->Pixels ();
   const size_t   nPixel  = static_cast<size_t> (nWidth) * static_cast<size_t> (nHeight);

   m_aStraight_Draw.resize (nPixel * 4);

   for (size_t i = 0; i < nPixel; i++)
   {
      const uint32_t nA = pSrc[i * 4 + 3];
      if (nA == 0)
      {
         m_aStraight_Draw[i * 4 + 0] = 0;
         m_aStraight_Draw[i * 4 + 1] = 0;
         m_aStraight_Draw[i * 4 + 2] = 0;
         m_aStraight_Draw[i * 4 + 3] = 0;
      }
      else
      {
         m_aStraight_Draw[i * 4 + 0] = static_cast<uint8_t> (std::min<uint32_t> (255, pSrc[i * 4 + 0] * 255 / nA));
         m_aStraight_Draw[i * 4 + 1] = static_cast<uint8_t> (std::min<uint32_t> (255, pSrc[i * 4 + 1] * 255 / nA));
         m_aStraight_Draw[i * 4 + 2] = static_cast<uint8_t> (std::min<uint32_t> (255, pSrc[i * 4 + 2] * 255 / nA));
         m_aStraight_Draw[i * 4 + 3] = static_cast<uint8_t> (nA);
      }
   }

   Publish (nWidth, nHeight);
}

void UI_PANEL::Publish (int nWidth, int nHeight)
{
   {
      std::lock_guard<std::mutex> lock (m_mxPanel);

      if (!m_aStraight.empty ())
         m_aRetired.push_back (std::move (m_aStraight));
      m_aStraight = std::move (m_aStraight_Draw);
      m_nWidth    = nWidth;
      m_nHeight   = nHeight;
      m_nSerial   = ++s_nSerialSeq;
   }

   std::lock_guard<std::mutex> lockRetire (s_mxRetire);
   if (std::find (s_apRetire.begin (), s_apRetire.end (), this) == s_apRetire.end ())
      s_apRetire.push_back (this);
}

void UI_PANEL::Retire ()
{
   // Keep a few replaced buffers alive. EndFrame copies into ANARI, but the
   // device may still read the host bytes for a frame or two afterwards.
   static constexpr size_t nRetireKeep = 3;

   std::vector<UI_PANEL*> apPanel;

   {
      std::lock_guard<std::mutex> lock (s_mxRetire);
      apPanel = s_apRetire;
   }

   std::vector<UI_PANEL*> apKeep;
   apKeep.reserve (apPanel.size ());

   for (UI_PANEL* pPanel : apPanel)
   {
      bool bPending = false;

      {
         std::lock_guard<std::mutex> lock (pPanel->m_mxPanel);
         while (pPanel->m_aRetired.size () > nRetireKeep)
            pPanel->m_aRetired.erase (pPanel->m_aRetired.begin ());
         bPending = !pPanel->m_aRetired.empty ();
      }

      if (bPending)
         apKeep.push_back (pPanel);
   }

   std::lock_guard<std::mutex> lock (s_mxRetire);
   s_apRetire.swap (apKeep);
}

const uint8_t* UI_PANEL::Pixels () const
{
   std::lock_guard<std::mutex> lock (m_mxPanel);

   return m_aStraight.empty () ? nullptr : m_aStraight.data ();
}

bool UI_PANEL::Dirty () const
{
   return m_bDirty;
}

void UI_PANEL::Snapshot (const uint8_t*& pbPixels, int& nWidth, int& nHeight, uint32_t& nSerial) const
{
   std::lock_guard<std::mutex> lock (m_mxPanel);

   pbPixels = m_aStraight.empty () ? nullptr : m_aStraight.data ();
   nWidth   = m_nWidth;
   nHeight  = m_nHeight;
   nSerial  = m_nSerial;
}
