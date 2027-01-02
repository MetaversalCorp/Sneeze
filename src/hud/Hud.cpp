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
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <set>

using namespace SNEEZE;

static constexpr int   HOLD_TIME_MS = 500;
static constexpr int   HOVER_TIME_MS = 250;
static constexpr float BESIDE_GAP   = 8.0f;      // dp
static constexpr float HOLD_SLIP    = 8.0f;      // pixels at 1x the pointer can stray and still be holding
static constexpr float CANVAS_MIN_X = 320.0f;    // dp
static constexpr float CANVAS_MIN_Y = 320.0f;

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
      kINPUT_ASK,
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
      int       nX;         // window pixels
      int       nY;
      int       nButton;    // RmlUi's: 0 left, 1 right
      float     fScroll;
      KEYSTROKE   Keystroke;
      std::string sAct;     // what the host asked for
   };

   Impl (HUD* pHud, ENGINE* pEngine, IHUD* pHost) :
      m_tpCreated   (std::chrono::steady_clock::now ()),
      m_pEngine     (pEngine),
      m_pHost       (pHost),
      m_nWindowX    (0),
      m_nWindowY    (0),
      m_bShow       (false),
      m_bAlone      (false),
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
      m_nOffsetX    (0),
      m_nOffsetY    (0),
      m_fScale      (1.0f),
      m_Content     (pHud, pEngine),
      m_fGrabX      (0.0f),
      m_fGrabY      (0.0f),
      m_nSpot       (-1),
      m_nSpot_From  (-1),
      m_bHeld       (false),
      m_nHoldX      (0),
      m_nHoldY      (0),
      m_bHover      (false),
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
   // The host's content. Both ways it waits in a queue, since the host and the
   // compositor each have a thread of their own.
   // ---------------------------------------------------------------------------

   // Only the newest of each name matters, so a hidden HUD's queue stays small.
   // Values, and the parts of the drawer, can come a few at a time.
   void Content (const std::string& sName, const nlohmann::json& jContent)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      if ((sName == "value"  ||  sName == "drawer")  &&  jContent.is_object ())
         m_mapGiven[sName].update (jContent);
      else
         m_mapGiven[sName] = jContent;
   }

   // A HUD that is off is shown for as long as what the host asked for is open.
   void Ask (const std::string& sAct)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      m_aInput.push_back ({ kINPUT_ASK, 0, 0, 0, 0.0f, KEYSTROKE (), sAct });
      m_bAlone = true;
   }

   void Menu_Toggle ()
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      if (m_bShow  &&  !m_bAlone)
         m_aInput.push_back ({ kINPUT_ASK, 0, 0, 0, 0.0f, KEYSTROKE (), "menu" });
   }

   bool Event_Take (EVENT& Event)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      bool bResult = !m_aEvent.empty ();

      if (bResult)
      {
         Event = std::move (m_aEvent.front ());
         m_aEvent.pop_front ();
      }

      return bResult;
   }

   bool Scene_Take (EVENT& Event)
   {
      std::lock_guard<std::mutex> guard (m_mxHud);

      bool bResult = !m_aScene.empty ();

      if (bResult)
      {
         Event = std::move (m_aScene.front ());
         m_aScene.pop_front ();
      }

      return bResult;
   }

   // Under the RmlUi lock. A slider being dragged is one event, with its last
   // value, until it is taken. True when there is something new for the host.
   bool Event_Post ()
   {
      EVENT Event;
      bool  bResult = false;

      while (m_Content.Event_Take (Event))
      {
         bool bScene = (Event.sId.compare (0, 7, "search.") == 0  ||  Event.sId.compare (0, 6, "guest.") == 0);

         if (bScene  ||  m_pHost)
         {
            std::lock_guard<std::mutex> guard (m_mxHud);

            std::deque<EVENT>& aEvent = bScene ? m_aScene : m_aEvent;

            if (!aEvent.empty ()  &&  Event.jValue.is_number ()  &&  aEvent.back ().sId == Event.sId)
               aEvent.back () = Event;
            else
               aEvent.push_back (Event);

            bResult = bResult  ||  !bScene;
         }
      }

      return bResult;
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
         bHit = bSolid  ||  m_pPicture->Hit (nX - (m_nWindowX - m_pPicture->nWidth) / 2 + 0.5f, nY - (m_nWindowY - m_pPicture->nHeight) / 2 + 0.5f);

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

      m_bOpen  = false;
      m_bAlone = false;
      m_Field  = FIELD ();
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
   // gone and the keyboard with it, and everything closed; it catches up when it
   // is next shown.
   void Hide ()
   {
      for (int n = 0; n < 2; n++)
      {
         if (m_abButton[n]  &&  m_eOwner == kOWNER_HUD)
            Input_Post (kINPUT_UP, m_nX, m_nY, n, 0.0f);
      }

      Input_Post (kINPUT_LEAVE, 0, 0, 0, 0.0f);
      Input_Post (kINPUT_CLOSE, 0, 0, 0, 0.0f);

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

   // What each field holds is the content's, and so is the placeholder over an empty one.
   void Field_Show ()
   {
      Rml::ElementList apField;
      bool             bChanged = false;

      m_pDocument->QuerySelectorAll (apField, "input[field]");

      for (Rml::Element* pElement : apField)
      {
         Rml::ElementFormControlInput* pField       = rmlui_dynamic_cast<Rml::ElementFormControlInput*> (pElement);
         std::string                   sField       = pElement->GetAttribute<Rml::String> ("field", "");
         std::string                   sText        = m_Content.Field_Text (sField);
         Rml::Element*                 pPlaceholder = m_pDocument->GetElementById ("placeholder-" + sField);

         if (pField  &&  pField->GetValue () != sText)
         {
            pField->SetValue (sText);
            bChanged = true;
         }

         if (pPlaceholder)
            pPlaceholder->SetClass ("off", !sText.empty ());
      }

      if (bChanged)
         m_pContext->Update ();
   }

   // Puts a side menu next to the element it belongs to: to the right of the
   // panel that one is in, to the left when there is no room there, and under the
   // element when there is none on either side.
   void Beside_Place ()
   {
      Rml::ElementList apElement;
      bool             bChanged = false;

      m_pDocument->QuerySelectorAll (apElement, "[beside]");

      for (Rml::Element* pElement : apElement)
      {
         Rml::Element* pRow    = m_pDocument->GetElementById (pElement->GetAttribute<Rml::String> ("beside", ""));
         Rml::Element* pPanel  = pRow ? pRow->Closest (".pop") : nullptr;
         Rml::Element* pParent = pElement->GetOffsetParent ();

         if (pPanel  &&  pParent)
         {
            Rml::Vector2f vRow    = pRow->GetAbsoluteOffset (Rml::BoxArea::Border);
            Rml::Vector2f vPanel  = pPanel->GetAbsoluteOffset (Rml::BoxArea::Border);
            Rml::Vector2f vParent = pParent->GetAbsoluteOffset (Rml::BoxArea::Padding);
            float         fGap    = BESIDE_GAP * m_fDensity;
            float         fWidth  = pElement->GetOffsetWidth ();
            float         fHeight = pElement->GetOffsetHeight ();
            float         fX      = vPanel.x + pPanel->GetOffsetWidth () + fGap;
            float         fY      = vRow.y;

            if (fX + fWidth > m_nCanvasX)
               fX = vPanel.x - fGap - fWidth;

            if (fX < 0.0f)
            {
               fX = vPanel.x;
               fY = vRow.y + pRow->GetOffsetHeight ();
            }

            fY = std::max (std::min (fY, m_nCanvasY - fGap - fHeight), fGap);

            std::string sPlace = std::to_string (std::lround (fX - vParent.x)) + "px " + std::to_string (std::lround (fY - vParent.y)) + "px";

            if (pElement->GetAttribute<Rml::String> ("place", "") != sPlace)
            {
               pElement->SetAttribute ("place", sPlace);
               pElement->SetProperty (Rml::PropertyId::Left, Rml::Property (std::round (fX - vParent.x), Rml::Unit::PX));
               pElement->SetProperty (Rml::PropertyId::Top,  Rml::Property (std::round (fY - vParent.y), Rml::Unit::PX));
               bChanged = true;
            }
         }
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
         m_Content.Focused (sFocus);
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

      Beside_Place ();
      Field_Show ();

      bool                          bAsked = m_Content.Focus_Take (sFocus, bAll);
      Rml::ElementFormControlInput* pField = sFocus.empty () ? nullptr : Field_Find (sFocus);

      if (bAsked  &&  sFocus.empty ())
         DEP::UI_TYPING::Blur (m_pContext);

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
         std::string   sId     = pElement->GetAttribute<Rml::String> ("slide", "");
         Rml::Element* pRegion = pElement;

         while (pRegion  &&  m_mapMarkup.count (pRegion->GetId ()) == 0)
            pRegion = pRegion->GetParentNode ();

         Rml::Element* pValue = pRegion ? pRegion->GetElementById ("value-" + sId) : nullptr;

         m_Content.Slide (sId, Event.GetParameter<float> ("value", 0.0f));

         if (pValue)
            pValue->SetInnerRML (m_Content.Value_Text (sId));

         // The slider being dragged is as it should be already, and replacing it
         // would end the drag.
         if (pRegion)
            m_mapMarkup[pRegion->GetId ()] = m_Content.Markup (pRegion->GetId ());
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

   // ---------------------------------------------------------------------------
   // Dragging and holding. RmlUi's own drag ends when the element it began on is
   // replaced, which here every step of it can do, so these follow the pointer
   // themselves: a grip of the HUD's own frame ("grip"), an icon being moved
   // among its like ("spot"), and one being held ("hold").
   // ---------------------------------------------------------------------------

   // The attribute of the nearest element under the pointer that has it.
   std::string Hover_Attribute (const char* szAttribute) const
   {
      Rml::Element* pElement = m_pContext->GetHoverElement ();

      while (pElement  &&  !pElement->HasAttribute (szAttribute))
         pElement = pElement->GetParentNode ();

      return pElement ? pElement->GetAttribute<Rml::String> (szAttribute, "") : std::string ();
   }

   void Press (const INPUT& Input)
   {
      std::string sSpot = Hover_Attribute ("spot");

      m_sGrip      = Hover_Attribute ("grip");
      m_sHold      = Hover_Attribute ("hold");
      m_tpHold     = std::chrono::steady_clock::now () + std::chrono::milliseconds (HOLD_TIME_MS);
      m_nHoldX     = Input.nX;
      m_nHoldY     = Input.nY;
      m_nSpot      = sSpot.empty () ? -1 : std::atoi (sSpot.c_str ());
      m_nSpot_From = m_nSpot;

      if (!m_sGrip.empty ())
      {
         m_Choice_Grip = Choice ();
         m_fGrabX      = std::abs (Input.nX - 0.5f * (m_nCanvasX + 2 * m_nOffsetX)) - 0.5f * m_nCanvasX;
         m_fGrabY      = std::abs (Input.nY - 0.5f * (m_nCanvasY + 2 * m_nOffsetY)) - 0.5f * m_nCanvasY;

         Grip_Move (Input);
      }
   }

   // The HUD stays centered, so a side goes where the pointer is and the other
   // one mirrors it.
   void Grip_Move (const INPUT& Input)
   {
      float fWindowX = static_cast<float> (m_nCanvasX + 2 * m_nOffsetX);
      float fWindowY = static_cast<float> (m_nCanvasY + 2 * m_nOffsetY);
      float fX       = Input.nX - 0.5f * fWindowX;
      float fY       = Input.nY - 0.5f * fWindowY;

      if (m_sGrip == "zoom")
      {
         float fShare = std::clamp (fX / (CONTENT::ADJUST_TRACK * m_fScale) + 0.5f, 0.0f, 1.0f);

         m_Choice_Grip.fZoom = std::round (ZOOM_MIN * std::pow (ZOOM_MAX / ZOOM_MIN, fShare) * 20.0f) / 20.0f;
      }
      else
      {
         if (m_sGrip.find ("left") != std::string::npos)
            m_Choice_Grip.fExtentX = std::clamp (2.0f * (-fX - m_fGrabX) / fWindowX, EXTENT_MIN, EXTENT_MAX);
         else if (m_sGrip.find ("right") != std::string::npos)
            m_Choice_Grip.fExtentX = std::clamp (2.0f * ( fX - m_fGrabX) / fWindowX, EXTENT_MIN, EXTENT_MAX);

         if (m_sGrip.find ("top") != std::string::npos)
            m_Choice_Grip.fExtentY = std::clamp (2.0f * (-fY - m_fGrabY) / fWindowY, EXTENT_MIN, EXTENT_MAX);
         else if (m_sGrip.find ("bottom") != std::string::npos)
            m_Choice_Grip.fExtentY = std::clamp (2.0f * ( fY - m_fGrabY) / fWindowY, EXTENT_MIN, EXTENT_MAX);
      }
   }

   void Drag (const INPUT& Input)
   {
      if (std::abs (Input.nX - m_nHoldX) + std::abs (Input.nY - m_nHoldY) > HOLD_SLIP * m_fScale)
         m_sHold.clear ();

      if (!m_sGrip.empty ())
         Grip_Move (Input);
      else if (m_nSpot >= 0)
      {
         std::string sSpot = Hover_Attribute ("spot");
         int         nSpot = sSpot.empty () ? m_nSpot : std::atoi (sSpot.c_str ());

         if (nSpot != m_nSpot)
         {
            m_asAct.push_back ("shift:" + std::to_string (m_nSpot) + "=" + std::to_string (nSpot));
            m_nSpot = nSpot;
            m_bHeld = true;
         }
      }
   }

   // What was dragged is saved only now.
   void Drop ()
   {
      if (!m_sGrip.empty ())
      {
         ENGINE::CONFIG Config;

         m_pEngine->GetConfig (Config);
         Config.Hud.fZoom    = m_Choice_Grip.fZoom;
         Config.Hud.fExtentX = m_Choice_Grip.fExtentX;
         Config.Hud.fExtentY = m_Choice_Grip.fExtentY;
         m_pEngine->SetConfig (Config);
      }

      if (m_nSpot != m_nSpot_From)
         m_asAct.push_back ("shifted:" + std::to_string (m_nSpot_From) + "=" + std::to_string (m_nSpot));

      m_sGrip.clear ();
      m_sHold.clear ();
      m_nSpot      = -1;
      m_nSpot_From = -1;
   }

   bool IsHold_Due (std::chrono::steady_clock::time_point tpNow) const
   {
      return !m_sHold.empty ()  &&  tpNow >= m_tpHold;
   }

   // What the pointer rests on does its act once, a moment after it got there.
   void Hover_Update ()
   {
      std::string sHover = Hover_Attribute ("hover");

      if (sHover != m_sHover)
      {
         m_sHover  = sHover;
         m_bHover  = !sHover.empty ();
         m_tpHover = std::chrono::steady_clock::now () + std::chrono::milliseconds (HOVER_TIME_MS);
      }
   }

   bool IsHover_Due (std::chrono::steady_clock::time_point tpNow) const
   {
      return m_bHover  &&  tpNow >= m_tpHover;
   }

   void Input_Apply (const INPUT& Input)
   {
      bool bEscape = (Input.eInput == kINPUT_KEY  &&  Input.Keystroke.eKey == KEYSTROKE::kKEY_ESCAPE);
      bool bBlur   = (Input.eInput == kINPUT_BLUR  ||  Input.eInput == kINPUT_CLOSE  ||  bEscape);

      switch (Input.eInput)
      {
         case kINPUT_MOVE:
            m_pContext->ProcessMouseMove (Input.nX - m_nOffsetX, Input.nY - m_nOffsetY, 0);
            Drag (Input);
            Hover_Update ();
            break;
         case kINPUT_LEAVE:
            m_pContext->ProcessMouseLeave ();
            m_sHover.clear ();
            m_bHover = false;
            break;
         case kINPUT_DOWN:
            m_bHover = false;
            if (Input.nButton == 0)
               Press (Input);
            m_pContext->ProcessMouseButtonDown (Input.nButton, 0);
            break;
         case kINPUT_UP:
            m_pContext->ProcessMouseButtonUp (Input.nButton, 0);

            // What was held or moved has done its work, and is not clicked too.
            if (m_bHeld)
               m_asAct.clear ();
            m_bHeld = false;

            if (Input.nButton == 0)
               Drop ();
            break;
         case kINPUT_WHEEL: m_pContext->ProcessMouseWheel (Rml::Vector2f (0.0f, -Input.fScroll), 0);     break;
         case kINPUT_KEY:
            if (!bBlur)
               DEP::UI_TYPING::Apply (m_pContext, Input.Keystroke);
            break;
         case kINPUT_BLUR:                                                                               break;
         case kINPUT_CLOSE: m_Content.Close_All ();                                                      break;
         case kINPUT_ASK:
            m_asAct.push_back ("adjust-done");
            m_asAct.push_back (Input.sAct);
            break;
      }

      if (bBlur)
      {
         DEP::UI_TYPING::Blur (m_pContext);
         m_Content.Dismiss ();
      }

      if (bEscape)
         m_asAct.push_back ("adjust-done");
   }

   // What the HUD needs to be usable, pixels, whatever its zoom.
   float Canvas_Least (float fLeast, float fDensity, float fDisplayScale) const
   {
      return fLeast * std::max (fDensity, fDisplayScale);
   }

   // The rectangle's size along one axis, and no less than what can be used,
   // while the window has that much. An odd number of pixels left over would
   // center it between two, and blur it.
   static int Canvas_Size (int nWindow, float fExtent, float fLeast)
   {
      int nResult = std::min (static_cast<int> (std::lround (std::max (nWindow * fExtent, fLeast))), nWindow);

      return nResult - ((nWindow - nResult) & 1);
   }

   float Inset (int nHeight, float fDisplayScale) const
   {
      ENGINE::HUD_CHOICE Choice_Now = m_sGrip.empty () ? Choice () : m_Choice_Grip;
      float              fDensity   = fDisplayScale * Choice_Now.fZoom;
      int                nCanvasY   = Canvas_Size (nHeight, Choice_Now.fExtentY, Canvas_Least (CANVAS_MIN_Y, fDensity, fDisplayScale));

      return 0.5f * static_cast<float> (nHeight - nCanvasY) + m_Content.Skin ().Margin () * fDensity;
   }

   bool Update (bool bHud, int nWidth, int nHeight, float fDisplayScale)
   {
      ENGINE::HUD_CHOICE Choice_Now = m_sGrip.empty () ? Choice () : m_Choice_Grip;
      float              fDensity   = fDisplayScale * Choice_Now.fZoom;
      int                nCanvasX   = Canvas_Size (nWidth,  Choice_Now.fExtentX, Canvas_Least (CANVAS_MIN_X, fDensity, fDisplayScale));
      int                nCanvasY   = Canvas_Size (nHeight, Choice_Now.fExtentY, Canvas_Least (CANVAS_MIN_Y, fDensity, fDisplayScale));
      bool               bShow      = bHud;

      {
         std::lock_guard<std::mutex> guard (m_mxHud);

         bShow = bHud  ||  m_bAlone;

         if (m_bShow  &&  !bShow)
            Hide ();

         m_bShow    = bShow;
         m_nWindowX = nWidth;
         m_nWindowY = nHeight;
      }

      if (bShow  &&  nCanvasX > 0  &&  nCanvasY > 0  &&  fDensity > 0.0f  &&  ENGINE::Ui_TryLock ())
      {
         std::vector<INPUT>                    aInput;
         std::map<std::string, nlohmann::json> mapGiven;
         bool                                  bEvent = false;

         {
            std::lock_guard<std::mutex> guard (m_mxHud);
            aInput.swap (m_aInput);
            mapGiven.swap (m_mapGiven);
         }

         for (const auto& Given : mapGiven)
            m_Content.Give (Given.first, Given.second);

         auto tpNow = std::chrono::steady_clock::now ();
         bool bFit  = (nCanvasX == m_nCanvasX  &&  nCanvasY == m_nCanvasY  &&  fDensity == m_fDensity);
         bool bNew  = m_Content.Config (Choice_Now);

         bNew = m_Content.Alone (!bHud)  ||  bNew;

         if (bNew  ||  !bFit  ||  !aInput.empty ()  ||  !mapGiven.empty ()  ||  IsHold_Due (tpNow)  ||  IsHover_Due (tpNow)  ||  tpNow >= m_tpNext)
         {
            m_nCanvasX = nCanvasX;
            m_nCanvasY = nCanvasY;
            m_fDensity = fDensity;
            m_nOffsetX = (nWidth  - nCanvasX) / 2;
            m_nOffsetY = (nHeight - nCanvasY) / 2;
            m_fScale   = fDisplayScale;

            m_Content.Room (nCanvasX / fDensity, nCanvasY / fDensity, fDisplayScale);
            m_Content.Tick ();

            if (Document_Open ())
               Draw (aInput, tpNow);

            bEvent = Event_Post ();

            std::lock_guard<std::mutex> guard (m_mxHud);

            if (m_aInput.empty ()  &&  !m_Content.IsInUse ())
               m_bAlone = false;
         }

         ENGINE::Ui_Unlock ();

         if (bEvent)
            m_pHost->OnHudEvent ();
      }

      return bShow;
   }

   void Draw (const std::vector<INPUT>& aInput, std::chrono::steady_clock::time_point tpNow)
   {
      m_pContext->SetDimensions (Rml::Vector2i (m_nCanvasX, m_nCanvasY));
      m_pContext->SetDensityIndependentPixelRatio (m_fDensity);

      Content_Show ();

      bool bOpen = true;

      for (size_t n = 0; n < aInput.size ()  &&  bOpen; n++)
      {
         Input_Apply (aInput[n]);
         bOpen = Act ();
      }

      if (bOpen  &&  IsHold_Due (tpNow))
      {
         m_asAct.push_back (m_sHold);
         m_sHold.clear ();
         m_bHeld = true;
         bOpen   = Act ();
      }

      if (bOpen  &&  IsHover_Due (tpNow))
      {
         m_asAct.push_back (m_sHover);
         m_bHover = false;
         bOpen    = Act ();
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

   // The saved document can hold anything, so what is read is brought in range.
   ENGINE::HUD_CHOICE Choice () const
   {
      ENGINE::CONFIG Config;

      m_pEngine->GetConfig (Config);

      Config.Hud.fZoom    = std::clamp (Config.Hud.fZoom,    ZOOM_MIN,   ZOOM_MAX);
      Config.Hud.fExtentX = std::clamp (Config.Hud.fExtentX, EXTENT_MIN, EXTENT_MAX);
      Config.Hud.fExtentY = std::clamp (Config.Hud.fExtentY, EXTENT_MIN, EXTENT_MAX);

      return Config.Hud;
   }

   void Zoom (float fZoom)
   {
      ENGINE::CONFIG Config;

      m_pEngine->GetConfig (Config);
      Config.Hud.fZoom = std::clamp (fZoom, ZOOM_MIN, ZOOM_MAX);
      m_pEngine->SetConfig (Config);
   }

   void Extent (float fExtentX, float fExtentY)
   {
      ENGINE::CONFIG Config;

      m_pEngine->GetConfig (Config);
      Config.Hud.fExtentX = std::clamp (fExtentX, EXTENT_MIN, EXTENT_MAX);
      Config.Hud.fExtentY = std::clamp (fExtentY, EXTENT_MIN, EXTENT_MAX);
      m_pEngine->SetConfig (Config);
   }

   float Zoom    () const { return Choice ().fZoom;    }
   float ExtentX () const { return Choice ().fExtentX; }
   float ExtentY () const { return Choice ().fExtentY; }

   bool  IsSample () const { return Choice ().bSample; }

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
   IHUD*                                  m_pHost;         // or null

   // Taken after the RmlUi lock, never before it.
   mutable std::mutex                     m_mxHud;
   std::map<std::string, nlohmann::json>  m_mapGiven;      // the host's content, by name, not yet taken up
   std::deque<EVENT>                      m_aEvent;        // for the host
   std::deque<EVENT>                      m_aScene;        // for the scene's fabrics
   int                                    m_nWindowX;
   int                                    m_nWindowY;
   bool                                   m_bShow;
   bool                                   m_bAlone;        // the HUD may be off, but the host has opened something in it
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
   int                                    m_nOffsetX;      // from the window's corner to the canvas's
   int                                    m_nOffsetY;
   float                                  m_fScale;        // the display's own
   std::chrono::steady_clock::time_point  m_tpNext;        // when RmlUi next has something to do by itself
   CONTENT                                m_Content;
   std::string                            m_sKey;          // what the document was made for
   std::map<std::string, std::string>     m_mapMarkup;     // what each region holds
   std::vector<std::string>               m_asAct;         // clicked and not yet done
   std::string                            m_sGrip;         // the one being dragged, or empty
   ENGINE::HUD_CHOICE                     m_Choice_Grip;   // as it is being dragged
   float                                  m_fGrabX;        // from the HUD's side to where it was grabbed
   float                                  m_fGrabY;
   int                                    m_nSpot;         // where the icon being dragged is now, or -1
   int                                    m_nSpot_From;
   std::string                            m_sHold;         // what happens if the button stays down until m_tpHold, or empty
   std::chrono::steady_clock::time_point  m_tpHold;
   bool                                   m_bHeld;         // the button down now has done something already
   int                                    m_nHoldX;
   int                                    m_nHoldY;
   std::string                            m_sHover;        // the act of what the pointer is on, or empty
   std::chrono::steady_clock::time_point  m_tpHover;
   bool                                   m_bHover;        // and it has not been done
   bool                                   m_bShowing;
};

// ===========================================================================
// HUD
// ===========================================================================

HUD::HUD (ENGINE* pEngine, IHUD* pHost) :
   m_pImpl (new Impl (this, pEngine, pHost))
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
float  HUD::Inset      (int nHeight, float fDisplayScale) const { return m_pImpl->Inset (nHeight, fDisplayScale); }
bool   HUD::IsKeyboard () const                           { return m_pImpl->Field ().bFocus;      }
bool   HUD::IsSample   () const                           { return m_pImpl->IsSample ();          }
FIELD  HUD::Field      () const                           { return m_pImpl->Field ();             }
eCURSOR HUD::Cursor    () const                           { return m_pImpl->Cursor ();            }
double HUD::Elapsed    () const                           { return std::chrono::duration<double> (std::chrono::steady_clock::now () - m_pImpl->m_tpCreated).count (); }

void HUD::Content      (const std::string& sName, const nlohmann::json& jContent) { m_pImpl->Content (sName, jContent);     }
bool HUD::Event_Take   (EVENT& Event)                                             { return m_pImpl->Event_Take (Event);     }
bool HUD::Scene_Take   (EVENT& Event)                                             { return m_pImpl->Scene_Take (Event);     }
void HUD::Window_Open  (const std::string& sWindow)                               { m_pImpl->Ask ("open:" + sWindow);       }
void HUD::Address_Open ()                                                         { m_pImpl->Ask ("address-open");          }
void HUD::Menu_Toggle  ()                                                         { m_pImpl->Menu_Toggle ();                }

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

bool HUD::Update (bool bShow, int nWidth, int nHeight, float fDisplayScale)
{
   return m_pImpl->Update (bShow, nWidth, nHeight, fDisplayScale);
}

std::shared_ptr<const DEP::UI_PICTURE> HUD::Picture () const
{
   return m_pImpl->Picture ();
}

void HUD::Solid (const std::vector<float>& afOutline)
{
   m_pImpl->Solid (afOutline);
}
