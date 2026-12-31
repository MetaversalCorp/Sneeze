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

#include "ui/Ui_Picture.h"

#include <cstring>

using namespace SNEEZE::DEP;

static_assert (sizeof (UI_PICTURE::COMMAND) == 8 * sizeof (int32_t), "commands are handed over as an array of integers");

bool UI_PICTURE::Command_Contains (const COMMAND& Command, float fX, float fY) const
{
   bool bResult = false;

   for (int32_t i = Command.nIndex_First; i + 2 < Command.nIndex_First + Command.nIndex_Count  &&  !bResult; i += 3)
   {
      const float*  pfA = &aPosition[aIndex[i + 0] * 2];
      const float*  pfB = &aPosition[aIndex[i + 1] * 2];
      const float*  pfC = &aPosition[aIndex[i + 2] * 2];

      float fAB = (pfB[0] - pfA[0]) * (fY - pfA[1]) - (pfB[1] - pfA[1]) * (fX - pfA[0]);
      float fBC = (pfC[0] - pfB[0]) * (fY - pfB[1]) - (pfC[1] - pfB[1]) * (fX - pfB[0]);
      float fCA = (pfA[0] - pfC[0]) * (fY - pfC[1]) - (pfA[1] - pfC[1]) * (fX - pfC[0]);

      bool bInside = (fAB >= 0.0f  &&  fBC >= 0.0f  &&  fCA >= 0.0f)  ||  (fAB <= 0.0f  &&  fBC <= 0.0f  &&  fCA <= 0.0f);
      bool bArea   = (fAB != 0.0f  ||  fBC != 0.0f  ||  fCA != 0.0f);
      bool bSeen   = (aColor[aIndex[i + 0] * 4 + 3] | aColor[aIndex[i + 1] * 4 + 3] | aColor[aIndex[i + 2] * 4 + 3]) != 0;

      bResult = bInside  &&  bArea  &&  (bSeen  ||  Command.eOp > kOP_DRAW_CLIPPED);
   }

   return bResult;
}

bool UI_PICTURE::Hit (float fX, float fY) const
{
   bool bResult = false;
   bool bShape  = false;   // the point is inside the clip shape

   for (size_t n = 0; n < aCommand.size ()  &&  !bResult; n++)
   {
      const COMMAND& Command = aCommand[n];

      bool bRegion = fX >= Command.nX  &&  fX < Command.nX + Command.nWidth  &&  fY >= Command.nY  &&  fY < Command.nY + Command.nHeight;

      switch (Command.eOp)
      {
         case kOP_DRAW:             bResult = bRegion  &&  Command_Contains (Command, fX, fY);                   break;
         case kOP_DRAW_CLIPPED:     bResult = bRegion  &&  bShape  &&  Command_Contains (Command, fX, fY);       break;
         case kOP_CLIP_SET:         bShape  = Command_Contains (Command, fX, fY);                                break;
         case kOP_CLIP_SET_INVERSE: bShape  = !Command_Contains (Command, fX, fY);                               break;
         case kOP_CLIP_INTERSECT:   bShape  = bShape  &&  Command_Contains (Command, fX, fY);                    break;
      }
   }

   return bResult;
}

bool UI_PICTURE::IsSame (const UI_PICTURE& Picture) const
{
   return nWidth           == Picture.nWidth
      &&  nHeight          == Picture.nHeight
      &&  aCommand.size () == Picture.aCommand.size ()
      &&  apImage          == Picture.apImage
      &&  aIndex           == Picture.aIndex
      &&  aPosition        == Picture.aPosition
      &&  aTexCoord        == Picture.aTexCoord
      &&  aColor           == Picture.aColor
      &&  (aCommand.empty ()  ||  std::memcmp (aCommand.data (), Picture.aCommand.data (), aCommand.size () * sizeof (COMMAND)) == 0);
}
