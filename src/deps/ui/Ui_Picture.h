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

#ifndef SNEEZE_UI_PICTURE_H
#define SNEEZE_UI_PICTURE_H

#include <cstdint>
#include <memory>
#include <vector>

namespace SNEEZE
{
   namespace DEP
   {
      // Premultiplied RGBA8, the top row first.
      struct UI_IMAGE
      {
         int                  nWidth  = 0;
         int                  nHeight = 0;
         std::vector<uint8_t> aPixel;
      };

      // One drawing of an RmlUi context as triangles, for a GPU to draw. It
      // stands by itself: it holds what it draws and needs nothing of RmlUi, so
      // any thread can read it without the RmlUi lock. Positions are pixels from
      // the top left; colors are premultiplied, in sRGB.
      struct UI_PICTURE
      {
         enum eOP : int32_t
         {
            kOP_DRAW = 0,           // draw, whatever the clip shape
            kOP_DRAW_CLIPPED,       // draw inside the clip shape
            kOP_CLIP_SET,           // the clip shape is these triangles
            kOP_CLIP_SET_INVERSE,   // ... is everything but these triangles
            kOP_CLIP_INTERSECT,     // ... is what it was, inside these triangles
         };

         // The layout of the "command" array of Halogen's canvas sampler.
         struct COMMAND
         {
            int32_t eOp;
            int32_t nIndex_First;
            int32_t nIndex_Count;
            int32_t nImage;         // in apImage, or -1 for none
            int32_t nX;             // the rectangle drawing is confined to
            int32_t nY;
            int32_t nWidth;
            int32_t nHeight;
         };

         int                                          nWidth  = 0;
         int                                          nHeight = 0;
         std::vector<float>                           aPosition;   // 2 for each vertex
         std::vector<float>                           aTexCoord;   // 2 for each vertex; 0, 0 is an image's top left
         std::vector<uint8_t>                         aColor;      // 4 for each vertex
         std::vector<uint32_t>                        aIndex;
         std::vector<COMMAND>                         aCommand;
         std::vector<std::shared_ptr<const UI_IMAGE>> apImage;

         // True when something is drawn at this point. A glyph or an image
         // counts as all of its rectangle; a fully transparent color as nothing.
         bool Hit (float fX, float fY) const;

         bool IsSame (const UI_PICTURE& Picture) const;

      private:
         bool Command_Contains (const COMMAND& Command, float fX, float fY) const;
      };
   } // namespace DEP
}
#endif // SNEEZE_UI_PICTURE_H
