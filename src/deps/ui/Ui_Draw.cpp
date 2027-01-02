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

#include "ui/Ui_Draw.h"

#include <Image.h>

#include <filesystem>
#include <fstream>
#include <iterator>

static constexpr int IMAGE_SIZE_MAX = 1024;

using namespace SNEEZE::DEP;

UI_DRAW::UI_DRAW () :
   m_hGeometry_Next (1),
   m_hTexture_Next  (1),
   m_bScissor       (false),
   m_rScissor       (Rml::Rectanglei::FromSize ({ 0, 0 })),
   m_bClipMask      (false),
   m_bTransform     (false),
   m_mTransform     (Rml::Matrix4f::Identity ())
{
}

UI_DRAW::~UI_DRAW ()
{
}

void UI_DRAW::Begin (int nWidth, int nHeight)
{
   m_pPicture = std::make_shared<UI_PICTURE> ();

   m_pPicture->nWidth  = nWidth;
   m_pPicture->nHeight = nHeight;
}

std::shared_ptr<const UI_PICTURE> UI_DRAW::End ()
{
   return std::move (m_pPicture);
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

Rml::CompiledGeometryHandle UI_DRAW::CompileGeometry (Rml::Span<const Rml::Vertex> aVertex, Rml::Span<const int> aIndex)
{
   m_umpGeometry.emplace (m_hGeometry_Next, GEOMETRY { aVertex, aIndex });

   return m_hGeometry_Next++;
}

void UI_DRAW::ReleaseGeometry (Rml::CompiledGeometryHandle hGeometry)
{
   m_umpGeometry.erase (hGeometry);
}

void UI_DRAW::RenderGeometry (Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation, Rml::TextureHandle hTexture)
{
   Record (m_bClipMask ? UI_PICTURE::kOP_DRAW_CLIPPED : UI_PICTURE::kOP_DRAW, hGeometry, vTranslation, hTexture);
}

void UI_DRAW::RenderToClipMask (Rml::ClipMaskOperation eOperation, Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation)
{
   UI_PICTURE::eOP eOp = UI_PICTURE::kOP_CLIP_SET;

   if (eOperation == Rml::ClipMaskOperation::SetInverse)
      eOp = UI_PICTURE::kOP_CLIP_SET_INVERSE;
   else if (eOperation == Rml::ClipMaskOperation::Intersect)
      eOp = UI_PICTURE::kOP_CLIP_INTERSECT;

   Record (eOp, hGeometry, vTranslation, 0);
}

void UI_DRAW::Record (UI_PICTURE::eOP eOp, Rml::CompiledGeometryHandle hGeometry, Rml::Vector2f vTranslation, Rml::TextureHandle hTexture)
{
   auto it = m_umpGeometry.find (hGeometry);

   if (m_pPicture  &&  it != m_umpGeometry.end ())
   {
      UI_PICTURE& Picture = *m_pPicture;
      bool        bDraw   = (eOp == UI_PICTURE::kOP_DRAW  ||  eOp == UI_PICTURE::kOP_DRAW_CLIPPED);

      UI_PICTURE::COMMAND Command;
      Command.eOp          = eOp;
      Command.nIndex_First = static_cast<int32_t> (Picture.aIndex.size ());
      Command.nIndex_Count = static_cast<int32_t> (it->second.aIndex.size ());
      Command.nImage       = bDraw ? Image_Index (hTexture) : -1;
      Command.nX           = 0;
      Command.nY           = 0;
      Command.nWidth       = Picture.nWidth;
      Command.nHeight      = Picture.nHeight;

      // The clip shape is recorded whole. RmlUi may move the scissor while the
      // shape stays, and each draw is confined to its own scissor anyway.
      if (bDraw  &&  m_bScissor)
      {
         Command.nX      = m_rScissor.Left ();
         Command.nY      = m_rScissor.Top ();
         Command.nWidth  = m_rScissor.Width ();
         Command.nHeight = m_rScissor.Height ();
      }

      uint32_t nBase = static_cast<uint32_t> (Picture.aPosition.size () / 2);

      for (const Rml::Vertex& Vertex : it->second.aVertex)
      {
         Rml::Vector2f vPosition = Vertex.position + vTranslation;

         if (m_bTransform)
         {
            Rml::Vector4f vPoint = m_mTransform * Rml::Vector4f (vPosition.x, vPosition.y, 0.0f, 1.0f);

            if (vPoint.w != 0.0f)
               vPosition = Rml::Vector2f (vPoint.x / vPoint.w, vPoint.y / vPoint.w);
         }

         Picture.aPosition.insert (Picture.aPosition.end (), { vPosition.x, vPosition.y });
         Picture.aTexCoord.insert (Picture.aTexCoord.end (), { Vertex.tex_coord.x, Vertex.tex_coord.y });
         Picture.aColor.insert    (Picture.aColor.end (),    { Vertex.colour.red, Vertex.colour.green, Vertex.colour.blue, Vertex.colour.alpha });
      }

      for (int nIndex : it->second.aIndex)
         Picture.aIndex.push_back (nBase + static_cast<uint32_t> (nIndex));

      UI_PICTURE::COMMAND* pLast = Picture.aCommand.empty () ? nullptr : &Picture.aCommand.back ();

      bool bJoin = bDraw  &&  pLast
         &&  pLast->eOp    == Command.eOp     &&  pLast->nImage  == Command.nImage
         &&  pLast->nX     == Command.nX      &&  pLast->nY      == Command.nY
         &&  pLast->nWidth == Command.nWidth  &&  pLast->nHeight == Command.nHeight;

      if (bJoin)
         pLast->nIndex_Count += Command.nIndex_Count;
      else
         Picture.aCommand.push_back (Command);
   }
}

// ---------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------

int UI_DRAW::Image_Index (Rml::TextureHandle hTexture)
{
   int  nResult = -1;
   auto it      = m_umpImage.find (hTexture);

   if (it != m_umpImage.end ())
   {
      std::vector<std::shared_ptr<const UI_IMAGE>>& apImage = m_pPicture->apImage;

      for (size_t n = 0; n < apImage.size ()  &&  nResult < 0; n++)
      {
         if (apImage[n] == it->second)
            nResult = static_cast<int> (n);
      }

      if (nResult < 0)
      {
         nResult = static_cast<int> (apImage.size ());
         apImage.push_back (it->second);
      }
   }

   return nResult;
}

// An image the host has saved, named by its path after "file:", which also
// keeps RmlUi from taking the path for one relative to the document. No other
// source is read.
Rml::TextureHandle UI_DRAW::LoadTexture (Rml::Vector2i& vDimensions, const Rml::String& sSource)
{
   Rml::TextureHandle hResult = 0;

   if (sSource.compare (0, 5, "file:") == 0)
   {
      std::ifstream        file (std::filesystem::u8path (sSource.substr (5)), std::ios::binary);
      std::vector<uint8_t> aFile ((std::istreambuf_iterator<char> (file)), std::istreambuf_iterator<char> ());
      std::vector<uint8_t> aPixel;
      int                  nWidth  = 0;
      int                  nHeight = 0;

      if (IMAGE::Decode (aFile, nWidth, nHeight, aPixel)  &&  nWidth > 0  &&  nHeight > 0  &&  nWidth <= IMAGE_SIZE_MAX  &&  nHeight <= IMAGE_SIZE_MAX)
      {
         for (size_t n = 0; n < aPixel.size (); n += 4)
         {
            for (size_t nChannel = 0; nChannel < 3; nChannel++)
               aPixel[n + nChannel] = static_cast<uint8_t> (aPixel[n + nChannel] * aPixel[n + 3] / 255);
         }

         vDimensions = Rml::Vector2i (nWidth, nHeight);
         hResult     = GenerateTexture (Rml::Span<const Rml::byte> (aPixel.data (), aPixel.size ()), vDimensions);
      }
   }

   return hResult;
}

Rml::TextureHandle UI_DRAW::GenerateTexture (Rml::Span<const Rml::byte> aSource, Rml::Vector2i vDimensions)
{
   auto pImage = std::make_shared<UI_IMAGE> ();

   pImage->nWidth  = vDimensions.x;
   pImage->nHeight = vDimensions.y;
   pImage->aPixel.assign (aSource.begin (), aSource.end ());

   m_umpImage.emplace (m_hTexture_Next, pImage);

   return m_hTexture_Next++;
}

void UI_DRAW::ReleaseTexture (Rml::TextureHandle hTexture)
{
   m_umpImage.erase (hTexture);
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

void UI_DRAW::EnableScissorRegion (bool bEnable)               { m_bScissor  = bEnable; }
void UI_DRAW::SetScissorRegion    (Rml::Rectanglei rRegion)    { m_rScissor  = rRegion; }
void UI_DRAW::EnableClipMask      (bool bEnable)               { m_bClipMask = bEnable; }

void UI_DRAW::SetTransform (const Rml::Matrix4f* pTransform)
{
   m_mTransform = pTransform ? *pTransform : Rml::Matrix4f::Identity ();
   m_bTransform = (m_mTransform != Rml::Matrix4f::Identity ());
}
