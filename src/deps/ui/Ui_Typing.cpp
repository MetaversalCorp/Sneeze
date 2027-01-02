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

#include "ui/Ui_Typing.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>

using namespace SNEEZE;
using namespace SNEEZE::DEP;

namespace
{
   Rml::Input::KeyIdentifier Key_Rml (KEYSTROKE::eKEY eKey)
   {
      Rml::Input::KeyIdentifier eResult = Rml::Input::KI_UNKNOWN;

      switch (eKey)
      {
         case KEYSTROKE::kKEY_NONE:                                       break;
         case KEYSTROKE::kKEY_LEFT:     eResult = Rml::Input::KI_LEFT;    break;
         case KEYSTROKE::kKEY_RIGHT:    eResult = Rml::Input::KI_RIGHT;   break;
         case KEYSTROKE::kKEY_UP:       eResult = Rml::Input::KI_UP;      break;
         case KEYSTROKE::kKEY_DOWN:     eResult = Rml::Input::KI_DOWN;    break;
         case KEYSTROKE::kKEY_HOME:     eResult = Rml::Input::KI_HOME;    break;
         case KEYSTROKE::kKEY_END:      eResult = Rml::Input::KI_END;     break;
         case KEYSTROKE::kKEY_PAGEUP:   eResult = Rml::Input::KI_PRIOR;   break;
         case KEYSTROKE::kKEY_PAGEDOWN: eResult = Rml::Input::KI_NEXT;    break;
         case KEYSTROKE::kKEY_BACK:     eResult = Rml::Input::KI_BACK;    break;
         case KEYSTROKE::kKEY_DELETE:   eResult = Rml::Input::KI_DELETE;  break;
         case KEYSTROKE::kKEY_RETURN:   eResult = Rml::Input::KI_RETURN;  break;
         case KEYSTROKE::kKEY_TAB:      eResult = Rml::Input::KI_TAB;     break;
         case KEYSTROKE::kKEY_ESCAPE:   eResult = Rml::Input::KI_ESCAPE;  break;
         case KEYSTROKE::kKEY_A:        eResult = Rml::Input::KI_A;       break;
         case KEYSTROKE::kKEY_C:        eResult = Rml::Input::KI_C;       break;
         case KEYSTROKE::kKEY_X:        eResult = Rml::Input::KI_X;       break;
      }

      return eResult;
   }

   struct SHAPE
   {
      const char* szName;
      eCURSOR     eCursor;
   };

   // RCSS leaves the names to the host. These are the web's, and RmlUi's own.
   const SHAPE s_aShape[] =
   {
      { "pointer",     kCURSOR_POINTER,  },
      { "text",        kCURSOR_TEXT,     },
      { "move",        kCURSOR_MOVE,     },
      { "crosshair",   kCURSOR_CROSS,    },
      { "cross",       kCURSOR_CROSS,    },
      { "ew-resize",   kCURSOR_RESIZE_X, },
      { "ns-resize",   kCURSOR_RESIZE_Y, },
      { "nwse-resize", kCURSOR_RESIZE,   },
      { "nesw-resize", kCURSOR_RESIZE_UP, },
      { "resize",      kCURSOR_RESIZE,   },
      { "wait",        kCURSOR_WAIT,     },
      { "not-allowed", kCURSOR_REFUSE,   },
      { "unavailable", kCURSOR_REFUSE,   },
   };
}

Rml::Element* UI_TYPING::Field (Rml::Context* pContext)
{
   Rml::Element* pFocus  = pContext->GetFocusElement ();
   Rml::Element* pResult = nullptr;

   if (pFocus  &&  !pFocus->HasAttribute ("disabled"))
   {
      if (pFocus->GetTagName () == "textarea")
         pResult = pFocus;
      else if (pFocus->GetTagName () == "input")
      {
         Rml::String sType = pFocus->GetAttribute<Rml::String> ("type", "text");

         if (sType == "text"  ||  sType == "password")
            pResult = pFocus;
      }
   }

   return pResult;
}

FIELD UI_TYPING::Place (Rml::Context* pContext)
{
   Rml::Element* pField = Field (pContext);
   FIELD         Result;

   if (pField)
   {
      Rml::Vector2f v2Offset = pField->GetAbsoluteOffset (Rml::BoxArea::Border);
      Rml::Vector2f v2Size   = pField->GetBox ().GetSize (Rml::BoxArea::Border);

      Result.bFocus  = true;
      Result.bLines  = (pField->GetTagName () == "textarea");
      Result.nX      = static_cast<int> (v2Offset.x);
      Result.nY      = static_cast<int> (v2Offset.y);
      Result.nWidth  = static_cast<int> (v2Size.x);
      Result.nHeight = static_cast<int> (v2Size.y);
   }

   return Result;
}

void UI_TYPING::Apply (Rml::Context* pContext, const KEYSTROKE& Keystroke)
{
   if (Keystroke.eKey != KEYSTROKE::kKEY_NONE)
   {
      int                       nModifier = (Keystroke.bShift ? Rml::Input::KM_SHIFT : 0) | (Keystroke.bCtrl ? Rml::Input::KM_CTRL : 0);
      Rml::Input::KeyIdentifier eKey      = Key_Rml (Keystroke.eKey);
      Rml::Element*             pField    = Field (pContext);

      // The key alone does not break the line.
      bool                      bBreak    = pField  &&  pField->GetTagName () == "textarea"  &&  Keystroke.eKey == KEYSTROKE::kKEY_RETURN;

      pContext->ProcessKeyDown (eKey, nModifier);

      if (bBreak)
         pContext->ProcessTextInput (Rml::String ("\n"));

      pContext->ProcessKeyUp (eKey, nModifier);
   }
   else if (!Keystroke.sText.empty ())
      pContext->ProcessTextInput (Keystroke.sText);
}

void UI_TYPING::Blur (Rml::Context* pContext)
{
   Rml::Element* pFocus = pContext->GetFocusElement ();

   if (pFocus)
      pFocus->Blur ();
}

eCURSOR UI_TYPING::Cursor (Rml::Context* pContext)
{
   eCURSOR       eResult = kCURSOR_DEFAULT;
   Rml::Element* pHover  = pContext->GetHoverElement ();

   if (pHover)
   {
      const Rml::String sName = pHover->GetComputedValues ().cursor ();

      for (const SHAPE& Shape : s_aShape)
      {
         if (sName == Shape.szName)
            eResult = Shape.eCursor;
      }
   }

   return eResult;
}
