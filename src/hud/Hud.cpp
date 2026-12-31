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

#include "HudContent.h"
#include "ui/Ui_Context.h"
#include "ui/Ui_Draw.h"
#include "ui/Ui_Typing.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/EventListener.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <set>

using namespace SNEEZE;

namespace
{
   std::atomic<int> s_nHud { 0 };
}

// ===========================================================================
// Impl
// ===========================================================================

class HUD::Impl : public Rml::EventListener
{
public:
   enum eINPUT
   {
      kINPUT_MOVE = 0,
      kINPUT_LEAVE,
      kINPUT_DOWN,
      kINPUT_UP,
      kINPUT_WHEEL,
      kINPUT_KEY,
      kINPUT_BLUR,
      kINPUT_CLOSE,
   };

   enum eOWNER
   {
      kOWNER_NONE = 0,
      kOWNER_HUD,
      kOWNER_SCENE,
   };

   struct INPUT
   {
      eINPUT    eInput;
      int       nX;         // picture pixels
      int       nY;
      int       nButton;    // RmlUi's: 0 left, 1 right
      float     fScroll;
      KEYSTROKE Keystroke;
   };

   Impl (HUD* pHud, ENGINE* pEngine) :
      m_tpCreated   (std::chrono::steady_clock::now ()),
      m_pEngine     (pEngine),
      m_fZoom       (1.0f),
      m_fExtentX    (EXTENT_MAX),
      m_fExtentY    (EXTENT_MAX),
      m_nWindowX    (0),
      m_nWindowY    (0),
      m_bShow       (false),
      m_eOwner      (kOWNER_NONE),
      m_bOver       (false),
      m_nX          (0),
      m_nY          (0),
      m_bOpen       (false),
      m_eCursor     (kCURSOR_DEFAULT),
      m_sName       ("hud" + std::to_string (s_nHud.fetch_add (1))),
      m_pContext    (nullptr),
      m_pDocument   (nullptr),
      m_bFailed     (false),
      m_nCanvasX    (0),
      m_nCanvasY    (0),
      m_fDensity    (0.0f),
      m_Content     (pHud),
      m_bShowing    (false)
   {
      m_abButton[0] = false;
      m_abButton[1] = false;
   }

   ~Impl ()
   {
      if (m_pContext)
      {
         ENGINE::UI_GUARD uiGuard;

         Document_Close ();
         Rml::RemoveContext (m_sName);
      }
   }

   // ---------------------------------------------------------------------------
   // Input
   // ---------------------------------------------------------------------------

   // Caller holds m_mxHud. Consecutive moves are one move.
   void Input_Post (eINPUT eInput, int nX, int nY, int nButton, float fScroll)
   {
      if (m_bShow)
      {
         if (eInput == kINPUT_MOVE  &&  !m_aInput.empty ()  &&  m_aInput.back ().eInput == kINPUT_MOVE)
            m_aInput.pop_back ();

         m_aInput.push_back ({ eInput, nX, nY, nButton, fScroll, KEYSTROKE () });
      }
   }

   bool Input_Keystroke (const KEYSTROKE& Keystroke)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      bool bHud = m_bShow  &&  (m_Field.bFocus  ||  (m_bOpen  &&  Keystroke.eKey == KEYSTROKE::kKEY_ESCAPE));

      if (bHud)
         m_aInput.push_back ({ kINPUT_KEY, 0, 0, 0, 0.0f, Keystroke });

      return bHud;
   }

   bool Input_Mouse (int nX, int nY, float fScrollY, bool bLeft, bool bRight)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      bool bHit     = false;
      bool bHeld    = m_abButton[0]  ||  m_abButton[1];
      bool abNow[2] = { bLeft, bRight };
      bool bSolid   = m_bShow  &&  Solid_Hit (nX + 0.5f, nY + 0.5f);

      if (m_bShow  &&  m_pPicture)
      {
         nX -= (m_nWindowX - m_pPicture->nWidth)  / 2;
         nY -= (m_nWindowY - m_pPicture->nHeight) / 2;

         bHit = bSolid  ||  m_pPicture->Hit (nX + 0.5f, nY + 0.5f);
      }

      if (!bHeld)
      {
         m_eOwner = kOWNER_NONE;

         if (bLeft  ||  bRight)
         {
            m_eOwner = bHit ? kOWNER_HUD : kOWNER_SCENE;

            if (m_eOwner == kOWNER_SCENE)
               Input_Post (kINPUT_BLUR, 0, 0, 0, 0.0f);
         }
      }

      bool bHud = (m_eOwner == kOWNER_HUD)  ||  (m_eOwner == kOWNER_NONE  &&  bHit);

      if (bHud)
      {
         if (!m_bOver  ||  nX != m_nX  ||  nY != m_nY)
            Input_Post (kINPUT_MOVE, nX, nY, 0, 0.0f);

         for (int n = 0; n < 2; n++)
         {
            if (abNow[n] != m_abButton[n])
               Input_Post (abNow[n] ? kINPUT_DOWN : kINPUT_UP, nX, nY, n, 0.0f);
         }

         if (fScrollY != 0.0f)
            Input_Post (kINPUT_WHEEL, nX, nY, 0, fScrollY);
      }
      else if (m_bOver)
         Input_Post (kINPUT_LEAVE, 0, 0, 0, 0.0f);

      m_bOver       = bHud;
      m_nX          = nX;
      m_nY          = nY;
      m_abButton[0] = bLeft;
      m_abButton[1] = bRight;

      return bHud;
   }

   // Queued even while the HUD is hidden, so it is closed when next shown.
   void Close_All ()
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      m_aInput.push_back ({ kINPUT_CLOSE, 0, 0, 0, 0.0f, KEYSTROKE () });

      m_bOpen = false;
      m_Field = FIELD ();
   }

   // Caller holds m_mxHud. The outline is convex, so a point inside it is on the
   // same side of every edge.
   bool Solid_Hit (float fX, float fY) const
   {
      size_t nCount = m_afSolid.size () / 2;
      int    nLeft  = 0;
      int    nRight = 0;

      for (size_t n = 0; n < nCount; n++)
      {
         size_t nNext  = (n + 1) % nCount;
         float  fCross = (m_afSolid[nNext * 2] - m_afSolid[n * 2]) * (fY - m_afSolid[n * 2 + 1]) - (m_afSolid[nNext * 2 + 1] - m_afSolid[n * 2 + 1]) * (fX - m_afSolid[n * 2]);

         nLeft  += (fCross > 0.0f);
         nRight += (fCross < 0.0f);
      }

      return nCount >= 3  &&  (nLeft == 0  ||  nRight == 0);
   }

   // Caller holds m_mxHud. The HUD's document is left as if the pointer had
   // gone and the keyboard with it; it catches up when it is next shown.
   void Hide ()
   {
      for (int n = 0; n < 2; n++)
      {
         if (m_abButton[n]  &&  m_eOwner == kOWNER_HUD)
            Input_Post (kINPUT_UP, m_nX, m_nY, n, 0.0f);
      }

      Input_Post (kINPUT_LEAVE, 0, 0, 0, 0.0f);
      Input_Post (kINPUT_BLUR,  0, 0, 0, 0.0f);

      m_bShow   = false;
      m_bOver   = false;
      m_bOpen   = false;
      m_Field   = FIELD ();
      m_eCursor = kCURSOR_DEFAULT;
      m_afSolid.clear ();
   }

   // ---------------------------------------------------------------------------
   // Document. Everything from here on runs under the RmlUi lock.
   // ---------------------------------------------------------------------------

   void Document_Close ()
   {
      if (m_pDocument)
      {
         m_pDocument->RemoveEventListener (Rml::EventId::Click,  this, false);
         m_pDocument->RemoveEventListener (Rml::EventId::Change, this, false);
         m_pDocument->Close ();
         m_pDocument = nullptr;
      }
   }

   // The document is made again when the skin or its layout is another one. What
   // is in it comes from Content_Show.
   bool Document_Open ()
   {
      DEP::UI_CONTEXT* pUi_Context = m_pEngine->Ui_Context ();

      if (m_pDocument  &&  m_sKey != m_Content.Key ())
         Document_Close ();

      if (!m_pDocument  &&  !m_bFailed  &&  pUi_Context  &&  pUi_Context->Draw ())
      {
         if (!m_pContext)
         {
            m_pContext = Rml::CreateContext (m_sName, Rml::Vector2i (m_nCanvasX, m_nCanvasY), pUi_Context->Draw ());

            // The cursor is the host's to set, on a thread of its own.
            if (m_pContext)
               m_pContext->EnableMouseCursor (false);
         }

         if (m_pContext)
            m_pDocument = m_pContext->LoadDocumentFromMemory (m_Content.Document ());

         if (m_pDocument)
         {
            m_sKey = m_Content.Key ();
            m_mapMarkup.clear ();

            m_pDocument->AddEventListener (Rml::EventId::Click,  this, false);
            m_pDocument->AddEventListener (Rml::EventId::Change, this, false);
            m_pDocument->Show (Rml::ModalFlag::None, Rml::FocusFlag::None);

            for (const std::string& sWarning : m_Content.Skin ().Warning ())
               m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "HUD", "Skin " + m_Content.Skin ().Name () + ": " + sWarning);
         }
         else
         {
            m_bFailed = true;
            m_pEngine->Log (IENGINE::kLOGLEVEL_Error, "HUD", "The HUD's document failed to load");
         }
      }

      return m_pDocument != nullptr;
   }

   Rml::ElementFormControlInput* Field_Find (const std::string& sField) const
   {
      return rmlui_dynamic_cast<Rml::ElementFormControlInput*> (m_pDocument->QuerySelector ("input[field=\"" + sField + "\"]"));
   }

   // What each field holds is the content's, and so is the hint over an empty one.
   void Field_Show ()
   {
      Rml::ElementList apField;
      bool             bChanged = false;

      m_pDocument->QuerySelectorAll (apField, "input[field]");

      for (Rml::Element* pElement : apField)
      {
         Rml::ElementFormControlInput* pField = rmlui_dynamic_cast<Rml::ElementFormControlInput*> (pElement);
         std::string                   sField = pElement->GetAttribute<Rml::String> ("field", "");
         std::string                   sText  = m_Content.Field_Text (sField);
         Rml::Element*                 pHint  = m_pDocument->GetElementById ("hint-" + sField);

         if (pField  &&  pField->GetValue () != sText)
         {
            pField->SetValue (sText);
            bChanged = true;
         }

         if (pHint)
            pHint->SetClass ("off", !sText.empty ());
      }

      if (bChanged)
         m_pContext->Update ();
   }

   // Puts each region whose markup has changed in the document. A list that was
   // scrolled stays where it was, and a field that was being typed in keeps the
   // focus.
   void Content_Show ()
   {
      std::set<std::string>         setChanged;
      std::map<std::string, float>  mapScroll;
      Rml::ElementFormControlInput* pFocus = rmlui_dynamic_cast<Rml::ElementFormControlInput*> (DEP::UI_TYPING::Field (m_pContext));
      std::string                   sFocus;
      int                           nStart = 0;
      int                           nEnd   = 0;
      bool                          bAll   = false;

      if (pFocus)
      {
         sFocus = pFocus->GetAttribute<Rml::String> ("field", "");
         pFocus->GetSelection (&nStart, &nEnd, nullptr);
      }

      m_bShowing = true;

      for (const CONTENT::REGION& Region : CONTENT::Region ())
      {
         Rml::Element* pElement = m_pDocument->GetElementById (Region.szId);
         std::string   sMarkup  = m_Content.Markup (Region.szId);
         auto          it       = m_mapMarkup.find (Region.szId);
         bool          bLost    = Region.szParent  &&  setChanged.count (Region.szParent) > 0;

         if (pElement  &&  (bLost  ||  it == m_mapMarkup.end ()  ||  it->second != sMarkup))
         {
            Rml::Element* pPopup = pElement->QuerySelector (".pop");

            if (pPopup  &&  pPopup->GetScrollTop () > 0.0f)
               mapScroll[Region.szId] = pPopup->GetScrollTop ();

            pElement->SetInnerRML (sMarkup);
            pElement->SetClass ("off", sMarkup.empty ());

            setChanged.insert (Region.szId);
            m_mapMarkup[Region.szId] = sMarkup;
         }
      }

      if (!setChanged.empty ())
         m_pContext->Update ();

      for (const auto& Scroll : mapScroll)
      {
         Rml::Element* pPopup = m_pDocument->GetElementById (Scroll.first)->QuerySelector (".pop");

         if (pPopup)
            pPopup->SetScrollTop (Scroll.second);
      }

      Field_Show ();

      bool                          bAsked = m_Content.Focus_Take (sFocus, bAll);
      Rml::ElementFormControlInput* pField = sFocus.empty () ? nullptr : Field_Find (sFocus);

      if (pField  &&  (bAsked  ||  pField != DEP::UI_TYPING::Field (m_pContext))  &&  pField->Focus ())
      {
         if (bAll)
            pField->Select ();
         else if (!bAsked)
            pField->SetSelectionRange (nStart, nEnd);
      }

      m_bShowing = false;
   }

   // Acts are only noted here, since doing one can replace the element whose
   // event this is.
   void ProcessEvent (Rml::Event& Event) override
   {
      Rml::Element* pElement = Event.GetTargetElement ();

      if (Event.GetId () == Rml::EventId::Click)
      {
         while (pElement  &&  !pElement->HasAttribute ("act"))
            pElement = pElement->GetParentNode ();

         if (pElement)
            m_asAct.push_back (pElement->GetAttribute<Rml::String> ("act", ""));
      }
      else if (pElement  &&  pElement->HasAttribute ("slide")  &&  !m_bShowing)
      {
         std::string   sId    = pElement->GetAttribute<Rml::String> ("slide", "");
         Rml::Element* pValue = m_pDocument->GetElementById ("value-" + sId);

         m_Content.Slide (sId, Event.GetParameter<float> ("value", 0.0f));

         if (pValue)
            pValue->SetInnerRML (m_Content.Value_Text (sId));

         // The slider being dragged is as it should be already, and replacing it
         // would end the drag.
         m_mapMarkup["page"] = m_Content.Markup ("page");
      }
      else if (pElement  &&  pElement->HasAttribute ("field")  &&  !m_bShowing)
      {
         std::string sField = pElement->GetAttribute<Rml::String> ("field", "");

         m_Content.Type (sField, Event.GetParameter<Rml::String> ("value", ""));

         if (Event.GetParameter<bool> ("linebreak", false))
            m_Content.Enter (sField);
      }
   }

   // False when the document had to be made again and could not be.
   bool Act ()
   {
      bool bResult = true;

      if (!m_asAct.empty ())
      {
         std::vector<std::string> asAct;
         asAct.swap (m_asAct);

         for (const std::string& sAct : asAct)
            m_Content.Act (sAct);

         bResult = Document_Open ();

         if (bResult)
            Content_Show ();
      }

      return bResult;
   }

   void Input_Apply (const INPUT& Input)
   {
      bool bBlur = (Input.eInput == kINPUT_BLUR  ||  Input.eInput == kINPUT_CLOSE  ||  (Input.eInput == kINPUT_KEY  &&  Input.Keystroke.eKey == KEYSTROKE::kKEY_ESCAPE));

      switch (Input.eInput)
      {
         case kINPUT_MOVE:  m_pContext->ProcessMouseMove (Input.nX, Input.nY, 0);                        break;
         case kINPUT_LEAVE: m_pContext->ProcessMouseLeave ();                                            break;
         case kINPUT_DOWN:  m_pContext->ProcessMouseButtonDown (Input.nButton, 0);                       break;
         case kINPUT_UP:    m_pContext->ProcessMouseButtonUp (Input.nButton, 0);                         break;
         case kINPUT_WHEEL: m_pContext->ProcessMouseWheel (Rml::Vector2f (0.0f, -Input.fScroll), 0);     break;
         case kINPUT_KEY:
            if (!bBlur)
               DEP::UI_TYPING::Apply (m_pContext, Input.Keystroke);
            break;
         case kINPUT_BLUR:                                                                               break;
         case kINPUT_CLOSE: m_Content.Close_All ();                                                      break;
      }

      if (bBlur)
      {
         DEP::UI_TYPING::Blur (m_pContext);
         m_Content.Dismiss ();
      }
   }

   // The rectangle's size along one axis. An odd number of pixels left over
   // would center it between two, and blur it.
   static int Canvas_Size (int nWindow, float fExtent)
   {
      int nResult = static_cast<int> (std::lround (nWindow * fExtent));

      return nResult - ((nWindow - nResult) & 1);
   }

   void Update (bool bShow, int nWidth, int nHeight, float fDisplayScale)
   {
      int   nCanvasX = 0;
      int   nCanvasY = 0;
      float fDensity = 0.0f;

      {
         std::lock_guard<std::mutex> guard (m_mxHud);

         if (m_bShow  &&  !bShow)
            Hide ();

         m_bShow    = bShow;
         m_nWindowX = nWidth;
         m_nWindowY = nHeight;
         nCanvasX   = Canvas_Size (nWidth,  m_fExtentX);
         nCanvasY   = Canvas_Size (nHeight, m_fExtentY);
         fDensity   = fDisplayScale * m_fZoom;
      }

      if (bShow  &&  nCanvasX > 0  &&  nCanvasY > 0  &&  fDensity > 0.0f  &&  ENGINE::Ui_TryLock ())
      {
         std::vector<INPUT> aInput;

         {
            std::lock_guard<std::mutex> guard (m_mxHud);
            aInput.swap (m_aInput);
         }

         auto tpNow = std::chrono::steady_clock::now ();
         bool bFit  = (nCanvasX == m_nCanvasX  &&  nCanvasY == m_nCanvasY  &&  fDensity == m_fDensity);

         if (!bFit  ||  !aInput.empty ()  ||  tpNow >= m_tpNext)
         {
            m_nCanvasX = nCanvasX;
            m_nCanvasY = nCanvasY;
            m_fDensity = fDensity;

            m_Content.Room (nCanvasX / fDensity, nCanvasY / fDensity);
            m_Content.Tick ();

            if (Document_Open ())
               Draw (aInput, tpNow);
         }

         ENGINE::Ui_Unlock ();
      }
   }

   void Draw (const std::vector<INPUT>& aInput, std::chrono::steady_clock::time_point tpNow)
   {
      bool bOpen = true;

      m_pContext->SetDimensions (Rml::Vector2i (m_nCanvasX, m_nCanvasY));
      m_pContext->SetDensityIndependentPixelRatio (m_fDensity);

      Content_Show ();

      for (size_t n = 0; n < aInput.size ()  &&  bOpen; n++)
      {
         Input_Apply (aInput[n]);
         bOpen = Act ();
      }

      if (bOpen)
         Picture_Update (tpNow);
   }

   void Picture_Update (std::chrono::steady_clock::time_point tpNow)
   {
      Content_Show ();
      m_pContext->Update ();

      DEP::UI_DRAW* pDraw = m_pEngine->Ui_Context ()->Draw ();

      pDraw->Begin (m_nCanvasX, m_nCanvasY);
      m_pContext->Render ();
      std::shared_ptr<const DEP::UI_PICTURE> pPicture = pDraw->End ();

      double dDelay   = m_pContext->GetNextUpdateDelay ();
      double dContent = m_Content.Delay ();

      if (dContent >= 0.0)
         dDelay = std::min (dDelay, dContent);

      m_tpNext = std::isfinite (dDelay) ? tpNow + std::chrono::duration_cast<std::chrono::steady_clock::duration> (std::chrono::duration<double> (std::min (dDelay, 3600.0))) : std::chrono::steady_clock::time_point::max ();

      std::lock_guard<std::mutex> guard (m_mxHud);

      if (m_bShow)
      {
         m_Field      = DEP::UI_TYPING::Place (m_pContext);
         m_Field.nX  += (m_nWindowX - m_nCanvasX) / 2;
         m_Field.nY  += (m_nWindowY - m_nCanvasY) / 2;
         m_eCursor    = DEP::UI_TYPING::Cursor (m_pContext);
         m_bOpen      = m_Content.IsOpen ();
      }

      if (!m_pPicture  ||  !m_pPicture->IsSame (*pPicture))
         m_pPicture = pPicture;
   }

   // ---------------------------------------------------------------------------
   // Settings
   // ---------------------------------------------------------------------------

   void Zoom (float fZoom)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      m_fZoom = std::clamp (fZoom, ZOOM_MIN, ZOOM_MAX);
   }

   void Extent (float fExtentX, float fExtentY)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      m_fExtentX = std::clamp (fExtentX, EXTENT_MIN, EXTENT_MAX);
      m_fExtentY = std::clamp (fExtentY, EXTENT_MIN, EXTENT_MAX);
   }

   float Zoom    () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_fZoom;    }
   float ExtentX () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_fExtentX; }
   float ExtentY () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_fExtentY; }

   FIELD   Field  () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_Field;   }
   eCURSOR Cursor () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_eCursor; }

   std::shared_ptr<const DEP::UI_PICTURE> Picture () const { std::lock_guard<std::mutex> guard (m_mxHud); return m_pPicture; }

   void Solid (const std::vector<float>& afOutline)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      if (m_bShow)
         m_afSolid = afOutline;
   }

public:
   std::chrono::steady_clock::time_point  m_tpCreated;
   ENGINE*                                m_pEngine;

   // Taken after the RmlUi lock, never before it.
   mutable std::mutex                     m_mxHud;
   float                                  m_fZoom;
   float                                  m_fExtentX;
   float                                  m_fExtentY;
   int                                    m_nWindowX;
   int                                    m_nWindowY;
   bool                                   m_bShow;
   std::shared_ptr<const DEP::UI_PICTURE> m_pPicture;
   std::vector<float>                     m_afSolid;       // x and y of each corner, window pixels
   std::vector<INPUT>                     m_aInput;
   eOWNER                                 m_eOwner;        // of the buttons held now
   bool                                   m_bOver;         // the HUD had the pointer last time
   int                                    m_nX;
   int                                    m_nY;
   bool                                   m_abButton[2];
   bool                                   m_bOpen;         // something is open that Escape closes
   FIELD                                  m_Field;         // window pixels
   eCURSOR                                m_eCursor;

   // Under the RmlUi lock.
   std::string                            m_sName;
   Rml::Context*                          m_pContext;
   Rml::ElementDocument*                  m_pDocument;
   bool                                   m_bFailed;
   int                                    m_nCanvasX;
   int                                    m_nCanvasY;
   float                                  m_fDensity;
   std::chrono::steady_clock::time_point  m_tpNext;        // when RmlUi next has something to do by itself
   CONTENT                                m_Content;
   std::string                            m_sKey;          // what the document was made for
   std::map<std::string, std::string>     m_mapMarkup;     // what each region holds
   std::vector<std::string>               m_asAct;         // clicked and not yet done
   bool                                   m_bShowing;
};

// ===========================================================================
// HUD
// ===========================================================================

HUD::HUD (ENGINE* pEngine) :
   m_pImpl (new Impl (this, pEngine))
{
}

HUD::~HUD ()
{
   delete m_pImpl;
}

void   HUD::Zoom       (float fZoom)                      { m_pImpl->Zoom (fZoom);                }
float  HUD::Zoom       () const                           { return m_pImpl->Zoom ();              }
void   HUD::Extent     (float fExtentX, float fExtentY)   { m_pImpl->Extent (fExtentX, fExtentY); }
float  HUD::ExtentX    () const                           { return m_pImpl->ExtentX ();           }
float  HUD::ExtentY    () const                           { return m_pImpl->ExtentY ();           }
bool   HUD::IsKeyboard () const                           { return m_pImpl->Field ().bFocus;      }
FIELD  HUD::Field      () const                           { return m_pImpl->Field ();             }
eCURSOR HUD::Cursor    () const                           { return m_pImpl->Cursor ();            }
double HUD::Elapsed    () const                           { return std::chrono::duration<double> (std::chrono::steady_clock::now () - m_pImpl->m_tpCreated).count (); }

void HUD::Close_All ()
{
   m_pImpl->Close_All ();
}

bool HUD::Input_Mouse (int nX, int nY, float fScrollY, bool bLeft, bool bRight)
{
   return m_pImpl->Input_Mouse (nX, nY, fScrollY, bLeft, bRight);
}

bool HUD::Input_Keystroke (const KEYSTROKE& Keystroke)
{
   return m_pImpl->Input_Keystroke (Keystroke);
}

void HUD::Update (bool bShow, int nWidth, int nHeight, float fDisplayScale)
{
   m_pImpl->Update (bShow, nWidth, nHeight, fDisplayScale);
}

std::shared_ptr<const DEP::UI_PICTURE> HUD::Picture () const
{
   return m_pImpl->Picture ();
}

void HUD::Solid (const std::vector<float>& afOutline)
{
   m_pImpl->Solid (afOutline);
}
