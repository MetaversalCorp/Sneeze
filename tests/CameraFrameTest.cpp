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

#include "CameraFrame.h"

#include <cstdio>
#include <string>

static int g_nTests  = 0;
static int g_nPassed = 0;

static void Check (bool bPass, const char* sName)
{
   g_nTests++;

   if (bPass)
   {
      g_nPassed++;
      printf ("  PASS: %s\n", sName);
   }
   else
      printf ("  FAIL: %s\n", sName);
}

static SNEEZE::CAMERA_FRAME Read (const char* sPayload, const char* sUrl)
{
   SNEEZE::CAMERA_FRAME Frame;

   SNEEZE::CameraFrame_Read (Frame, sPayload ? sPayload : "", sUrl ? sUrl : "");

   return Frame;
}

int RunCameraFrameTests (int nArgc, char** aArgv)
{
   (void) nArgc;
   (void) aArgv;

   printf ("\n========================================\n");
   printf ("Camera Frame Tests\n");
   printf ("========================================\n");

   {
      SNEEZE::CAMERA_FRAME Frame = Read ("{}", "");

      Check (!Frame.bPosition && !Frame.bRotation, "default pose is unset");
   }

   {
      const char* sPayload =
         "{"
         "\"Data\":{"
         "\"Camera\":{"
         "\"Position\":[1,2,3],"
         "\"Rotation\":[0,0,0,1]"
         "}"
         "}"
         "}";

      SNEEZE::CAMERA_FRAME Frame = Read (sPayload, "https://h.com/atc.msf");

      Check (Frame.bPosition && Frame.aPosition[0] == 1.0 && Frame.aPosition[1] == 2.0 && Frame.aPosition[2] == 3.0, "Data position");
      Check (Frame.bRotation && Frame.aRotation[3] == 1.0, "Data rotation");
   }

   {
      const char* sPayload =
         "{"
         "\"Data\":{"
         "\"camera\":{"
         "\"Position\":[9,9,9]"
         "}"
         "}"
         "}";

      SNEEZE::CAMERA_FRAME Frame = Read (sPayload, "https://h.com/atc.msf?Position=4,5,6&Rotation=0,0,0,1");

      Check (Frame.bPosition && Frame.aPosition[0] == 4.0 && Frame.aPosition[1] == 5.0 && Frame.aPosition[2] == 6.0, "query position overrides Data");
      Check (Frame.bRotation && Frame.aRotation[3] == 1.0, "query rotation");
   }

   {
      SNEEZE::CAMERA_FRAME Frame = Read ("{\"Data\":{\"Camera\":{\"Position\":\"1, 2, 3\"}}}", "");

      Check (Frame.bPosition && Frame.aPosition[2] == 3.0, "position string");
      Check (!Frame.bRotation, "rotation stays unset");
   }

   {
      SNEEZE::CAMERA_FRAME Frame = Read ("{\"Data\":{\"Camera\":{\"Position\":[1,2]}}}", "https://h.com/atc.msf?Rotation=1,2,3");

      Check (!Frame.bPosition, "short position is ignored");
      Check (!Frame.bRotation, "short rotation is ignored");
   }

   printf ("\n========================================\n");
   printf ("Camera Frame Tests: %d/%d passed\n", g_nPassed, g_nTests);
   printf ("========================================\n");

   return (g_nPassed == g_nTests) ? 0 : 1;
}
