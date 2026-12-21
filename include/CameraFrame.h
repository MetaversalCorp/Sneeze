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

#include <Eclips3/Geometry.h>
#include <string>

namespace SNEEZE
{
   class VIEWPORT;

   // -----------------------------------------------------------------------
   // The camera pose given in the query string of the URL that opened the
   // primary fabric. It overrides the fabric's Primary.Camera. Names are
   // case-insensitive.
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
      bool             bPosition   = false;
      bool             bRotation   = false;
      ECLIPS3::DPOINT3 dp3Position = { 0.0, 0.0, 0.0, };
      ECLIPS3::DQUAT4  dq4Rotation = { 0.0, 0.0, 0.0, 1.0, };
   };

   // sUrl is the URL that opened the primary fabric, query included. Starts
   // from Frame as given and overlays keys.
   void CameraFrame_Read (CAMERA_FRAME& Frame, const std::string& sUrl);

   // Overlay Position / Rotation onto the viewport camera when either was set.
   void CameraFrame_Bind (const CAMERA_FRAME& Frame, VIEWPORT* pViewport);
}

#endif // SNEEZE_CAMERAFRAME_H
