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

#ifndef SNEEZE_TYPING_H
#define SNEEZE_TYPING_H

#include <string>

namespace SNEEZE
{
   // ------------------------------------------------------------------------
   // KEYSTROKE -- a key a text field does something with, or text to put in it.
   //
   // Text is what the keyboard, an input method, or the clipboard gave, as
   // UTF-8, and comes with kKEY_NONE. Pasting is the host's: it reads the
   // clipboard and sends what was there as text.
   // ------------------------------------------------------------------------

   struct KEYSTROKE
   {
      enum eKEY
      {
         kKEY_NONE = 0,
         kKEY_LEFT,
         kKEY_RIGHT,
         kKEY_UP,
         kKEY_DOWN,
         kKEY_HOME,
         kKEY_END,
         kKEY_PAGEUP,
         kKEY_PAGEDOWN,
         kKEY_BACK,
         kKEY_DELETE,
         kKEY_RETURN,
         kKEY_TAB,
         kKEY_ESCAPE,
         kKEY_A,           // with Ctrl: everything
         kKEY_C,           // with Ctrl: copy
         kKEY_X,           // with Ctrl: cut
      };

      eKEY        eKey   = kKEY_NONE;
      bool        bShift = false;
      bool        bCtrl  = false;      // Command on a Mac
      std::string sText;
   };

   // ------------------------------------------------------------------------
   // FIELD -- the text field that has the keyboard, for placing an on-screen
   // keyboard or an input method's window. In window pixels.
   // ------------------------------------------------------------------------

   struct FIELD
   {
      bool bFocus  = false;            // false: no field has it, and the rest means nothing
      bool bLines  = false;            // it takes more than one line
      int  nX      = 0;
      int  nY      = 0;
      int  nWidth  = 0;
      int  nHeight = 0;
   };

   // ------------------------------------------------------------------------
   // eCURSOR -- the shape the mouse cursor should have.
   // ------------------------------------------------------------------------

   enum eCURSOR
   {
      kCURSOR_DEFAULT = 0,
      kCURSOR_POINTER,
      kCURSOR_TEXT,
      kCURSOR_MOVE,
      kCURSOR_CROSS,
      kCURSOR_RESIZE_X,
      kCURSOR_RESIZE_Y,
      kCURSOR_RESIZE,            // toward the bottom right
      kCURSOR_RESIZE_UP,         // toward the top right
      kCURSOR_WAIT,
      kCURSOR_REFUSE,
   };
}

#endif // SNEEZE_TYPING_H
