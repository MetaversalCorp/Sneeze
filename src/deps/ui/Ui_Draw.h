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

#ifndef SNEEZE_UI_DRAW_H
#define SNEEZE_UI_DRAW_H

#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/Types.h>

#include "ui/Ui_Picture.h"

#include <memory>
#include <unordered_map>

namespace SNEEZE
{
   namespace DEP
   {
      // RmlUi render interface that draws nothing: it records what a context
      // draws as a UI_PICTURE. Bracket Rml::Context::Render with Begin and End,
      // under the RmlUi lock. Clip masks and transforms are recorded. Layers,
      // filters, shaders, and image files keep RmlUi's no-op defaults, so box
      // shadows, gradients, and <img> show nothing.
      class UI_DRAW : public Rml::RenderInterface
      {
      public:
         UI_DRAW ();
         ~UI_DRAW () override;

         void                              Begin (int nWidth, int nHeight);
         std::shared_ptr<const UI_PICTURE> End   ();

         Rml::CompiledGeometryHandle CompileGeometry (Rml::Span<const Rml::Vertex> aVertex, Rml::Span<const int> aIndex) override;
         void                        RenderGeometry (Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation, Rml::TextureHandle hTexture) override;
         void                        ReleaseGeometry (Rml::CompiledGeometryHandle hGeometry) override;

         Rml::TextureHandle LoadTexture (Rml::Vector2i& vDimensions, const Rml::String& sSource) override;
         Rml::TextureHandle GenerateTexture (Rml::Span<const Rml::byte> aSource, Rml::Vector2i vDimensions) override;
         void               ReleaseTexture (Rml::TextureHandle hTexture) override;

         void EnableScissorRegion (bool bEnable) override;
         void SetScissorRegion (Rml::Rectanglei rRegion) override;

         void EnableClipMask (bool bEnable) override;
         void RenderToClipMask (Rml::ClipMaskOperation eOperation, Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation) override;

         void SetTransform (const Rml::Matrix4f* pTransform) override;

      private:
         // RmlUi keeps the vertices and indices alive until it releases them.
         struct GEOMETRY
         {
            Rml::Span<const Rml::Vertex> aVertex;
            Rml::Span<const int>         aIndex;
         };

         void Record (UI_PICTURE::eOP eOp, Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation, Rml::TextureHandle hTexture);
         int  Image_Index (Rml::TextureHandle hTexture);

         std::unordered_map<Rml::CompiledGeometryHandle, GEOMETRY>               m_umpGeometry;
         std::unordered_map<Rml::TextureHandle, std::shared_ptr<const UI_IMAGE>> m_umpImage;
         Rml::CompiledGeometryHandle                                             m_hGeometry_Next;
         Rml::TextureHandle                                                      m_hTexture_Next;

         std::shared_ptr<UI_PICTURE> m_pPicture;   // being recorded, else null
         bool                        m_bScissor;
         Rml::Rectanglei             m_rScissor;
         bool                        m_bClipMask;
         bool                        m_bTransform;
         Rml::Matrix4f               m_mTransform;
      };
   } // namespace DEP
}
#endif // SNEEZE_UI_DRAW_H
