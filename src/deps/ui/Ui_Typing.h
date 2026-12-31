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

#ifndef SNEEZE_UI_TYPING_H
#define SNEEZE_UI_TYPING_H

#include "Typing.h"

namespace Rml
{
   class Context;
   class Element;
}

namespace SNEEZE
{
   namespace DEP
   {
      // Typing and the mouse cursor for one RmlUi context, the same for the HUD
      // and for a panel in the scene. Every call is made under the RmlUi lock.
      //
      // The system interface RmlUi would use for the cursor and the on-screen
      // keyboard is one for the whole process and knows nothing of which
      // context is asking, so both are read from the context instead.
      class UI_TYPING
      {
      public:
         // The text field with the focus, or null. A slider or a button is not one.
         static Rml::Element* Field  (Rml::Context* pContext);

         // Where it is, in the context's own pixels.
         static FIELD         Place  (Rml::Context* pContext);

         static void          Apply  (Rml::Context* pContext, const KEYSTROKE& Keystroke);

         // Whatever has the focus loses it.
         static void          Blur   (Rml::Context* pContext);

         // For what the pointer is on.
         static eCURSOR       Cursor (Rml::Context* pContext);
      };
   }
}

#endif // SNEEZE_UI_TYPING_H
