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

#ifndef SNEEZE_HUD_HUDDISPLAY_H
#define SNEEZE_HUD_HUDDISPLAY_H

#include <cstdint>
#include <memory>
#include <vector>

// Forward declarations of the ANARI types the class body names, so the ANARI
// headers stay out of what includes this one.
namespace anari
{
   namespace api
   {
      struct Object;
      struct Device;
      struct World;
      struct Camera;
      struct Renderer;
      struct Frame;
      struct Instance;
      struct Array1D;
   }
}

namespace SNEEZE
{
   namespace DEP
   {
      struct UI_IMAGE;
   }

   // The HUD's own ANARI world, camera, and renderer on one device, drawn as a
   // frame's overlay (Halogen's HALOGEN_FRAME_OVERLAY extension). Attach adds
   // it to a frame that draws a scene, or to one that has no scene and yields
   // the HUD alone on transparent pixels. The caller commits the frame.
   //
   // HUD space is metres with the camera at the origin, looking along +X, with
   // +Y to the left and +Z up. The camera never moves. The HUD's picture is a
   // flat panel facing it, sized so that each of its pixels is one of the
   // frame's; anything solid stands in front of it.
   class HUD::DISPLAY
   {
   public:
      DISPLAY (HUD* pHud, anari::api::Device* pDevice);
      ~DISPLAY ();

      DISPLAY & operator=(DISPLAY const & rhs)   = delete;
      DISPLAY            (DISPLAY const & other) = delete;

      // Brings the HUD up to date for a frame of this size, in pixels.
      void Update (int nWidth, int nHeight);

      void Attach (anari::api::Frame* pFrame);
      void Detach (anari::api::Frame* pFrame);

      // Takes everything out of the world. The next frame rendered on the
      // device lets go of it, after which the display can be deleted.
      void Empty ();

   private:
      // Everything made for a picture of one size. Its canvas sampler takes new
      // contents, but never a new size.
      struct PANEL
      {
         int                              nWidth    = 0;
         int                              nHeight   = 0;
         anari::api::Object*              pSampler  = nullptr;
         anari::api::Instance*            pInstance = nullptr;
         std::vector<anari::api::Object*> apObject;
      };

      struct IMAGE
      {
         std::shared_ptr<const DEP::UI_IMAGE> pImage;
         anari::api::Object*                  pSampler = nullptr;
      };

      // A panel taken out of the world, kept until the frames that let go of it
      // have been rendered.
      struct RETIRED
      {
         int                              nFrame = 0;
         std::vector<anari::api::Object*> apObject;
      };

      HUD*                                   m_pHud;
      anari::api::Device*                    m_pDevice;
      anari::api::World*                     m_pWorld;
      anari::api::Camera*                    m_pCamera;
      anari::api::Renderer*                  m_pRenderer;
      anari::api::Object*                    m_pGeometry_Panel;
      anari::api::Instance*                  m_pInstance_Object;
      anari::api::Array1D*                   m_pInstanceArray;
      std::vector<anari::api::Object*>       m_apObject;         // what lasts as long as the display, released in reverse
      PANEL                                  m_Panel;
      std::vector<IMAGE>                     m_aImage;           // what the picture shown draws with
      std::vector<RETIRED>                   m_aRetired;
      std::shared_ptr<const DEP::UI_PICTURE> m_pPicture;         // the one shown, null before the first
      int                                    m_nWidth;
      int                                    m_nHeight;
      int                                    m_nFrame;

      anari::api::Array1D*  Array_New       (std::vector<anari::api::Object*>& apObject, const void* pSource, int eType, size_t nElementSize, size_t nCount);
      anari::api::Instance* Instance_New    (std::vector<anari::api::Object*>& apObject, anari::api::Object* pGeometry, anari::api::Object* pMaterial);
      void                  Release         (std::vector<anari::api::Object*>& apObject);
      void                  Geometry_Create ();
      void                  Object_Create   ();
      void                  World_Create    ();
      void                  Panel_Create    (int nWidth, int nHeight);
      void                  Instance_Update ();
      void                  Picture_Show    ();
      void                  Canvas_Array    (const char* szParameter, const void* pSource, int eType, size_t nElementSize, size_t nCount);
      anari::api::Object*   Image_New       (const DEP::UI_IMAGE& Image);
      void                  Panel_Place     ();
      void                  Object_Place    ();
      void                  Object_Outline  (const float* afTransform);
      float                 Pixel_Size      (float fDistance) const;
   };
}

#endif // SNEEZE_HUD_HUDDISPLAY_H
