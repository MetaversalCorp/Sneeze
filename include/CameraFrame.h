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

#ifndef SNEEZE_CAMERAFRAME_H
#define SNEEZE_CAMERAFRAME_H

#include <string>

namespace SNEEZE
{
   class VIEWPORT;

   // -----------------------------------------------------------------------
   // The camera pose the primary fabric authored.
   //
   // The same keys are read from the primary fabric's Data.Camera object and
   // from the query string of the URL that opened it. A query key overrides
   // the same Data key. Names are case-insensitive.
   //
   //   Position  x,y,z               camera position in world metres.
   //   Rotation  x,y,z,w             camera orientation quaternion. Identity
   //                                 looks along +X in the Z-up world.
   //
   // Either may be set alone. The compositor places the camera at the pose
   // once per scene; with no pose it frames the whole scene instead.
   // -----------------------------------------------------------------------

   struct CAMERA_FRAME
   {
      bool   bPosition = false;
      bool   bRotation = false;
      double aPosition[3] = { 0.0, 0.0, 0.0 };
      double aRotation[4] = { 0.0, 0.0, 0.0, 1.0 };
   };

   // sPayload is the primary fabric's JSON payload. sUrl is the URL that
   // opened it, query included. Starts from Frame as given and overlays keys.
   void CameraFrame_Read (CAMERA_FRAME& Frame, const std::string& sPayload, const std::string& sUrl);

   // Overlay Position / Rotation onto the viewport camera when either was set.
   void CameraFrame_Bind (const CAMERA_FRAME& Frame, VIEWPORT* pViewport);
}

#endif // SNEEZE_CAMERAFRAME_H
