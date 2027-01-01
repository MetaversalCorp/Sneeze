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

#ifndef SNEEZE_RENDERER_ANARIRENDERER_H
#define SNEEZE_RENDERER_ANARIRENDERER_H

#include "Viewport.h"

// Forward declarations for ANARI types used in RENDERER::ANARI class body
// to avoid transitively including in every unit that uses AnariRenderer.h
namespace anari 
{ 
   namespace api 
   {
      struct Library;
      struct Object;
      struct Device;
      struct Camera;
      struct Array;
      struct Frame;
      struct Renderer;
      struct World;
   }
} // namespace api::anari

namespace SNEEZE
{
   // A textured sphere's vertex colours, baked for one texture on one shape:
   // its Y and Z semi-axes over its X semi-axis.
   typedef std::map<std::pair<const uint8_t*, std::pair<float, float>>, std::vector<float>> SPHERE_COLOR_CACHE;

   class VIEWPORT::RENDERER::ANARI : public VIEWPORT::RENDERER
   {
   public:
      explicit ANARI (ENGINE* pEngine, const std::string& sLibrary);
      ~ANARI () override;

      void SetNativeWindow (void* pHandle) override;
      bool IsRenderingToNativeSurface () const override;

      bool Initialize (int nWidth, int nHeight) override;
      void Resize (int nWidth, int nHeight) override;

      void SetCamera     (const CAMERA_DATA& pCamera) override;
      void SetBackground (float dRed, float dGreen, float dBlue, float dAlpha) override;
      void SetLights     (const std::vector<LIGHT_DATA>&  aLight_Data)  override;
      void SetSceneLighting (const SCENE_LIGHT& Ambient, const SCENE_LIGHT& Directional) override;
      void SubmitSpheres (const std::vector<SPHERE_DATA>& aSphere_Data) override;
      void SubmitCurves  (const std::vector<CURVE_DATA>&  aCurve_Data)  override;
#ifdef STARFIELD
      void SubmitStarfield (const std::vector<STARFIELD_POINT>& aStarfield_Data) override;
#endif
      void SubmitBoxes   (const std::vector<BOX_DATA>&    aBox_Data)    override;
      void BoundingBoxOverlay (bool bEnable) override;
      void SubmitPanels  (const std::vector<PANEL_DATA>&  aPanel_Data)  override;
      void SubmitMeshes  (const std::vector<MESH_DATA>&   aMesh_Data)   override;
      void Hud           (HUD* pHud) override { m_pHud = pHud; }
      void LoadElapsed   (double dSeconds) override { m_dLoadElapsed = dSeconds; }
      void DisplayElapsed (double dSeconds) override { m_dLastDisplaySeconds = dSeconds; }
      bool Mesh_Streaming () const override { return m_nPendingUnique > 0  ||  m_nPendingInstance > 0; }
      bool Mesh_Shown    (const void* pOwner, uint32_t nDrawIx) const override;
      void BeginFrame    () override;
      void EndFrame      () override;

      void InvalidateScene () override;
      void Scene_Release   () override;

      const uint32_t* GetFrameBuffer () const override;
      int GetWidth () const override;
      int GetHeight () const override;
      int SubmittedSpheres () const override { return static_cast<int> (m_aSphere_Data.size ()); }
      int SubmittedCurves () const override { return static_cast<int> (m_aCurve_Data.size ()); }
      int SubmittedMeshes () const override { return static_cast<int> (m_aMesh_Data.size ()); }

      double GetLastSubmitSeconds () const override { return m_dLastSubmitSeconds; }
      double GetLastRenderSeconds () const override { return m_dLastRenderSeconds; }
      double GetLastGpuSeconds    () const override { return m_dLastGpuSeconds; }
      bool   LastPresented        () const override { return m_bLastPresented; }

      // Defined in AnariRenderer.cpp. Nested entries are named by file-local
      // incremental-sync helpers (create/release one mesh without rebuilding
      // the world).
      struct SCENE_STATE;

   private:
      ENGINE*                 m_pEngine;
      std::string             m_sLibrary;
      anari::api::Library*    m_pLibrary;
      anari::api::Device*     m_pDevice;
      anari::api::World*      m_pWorld;
      anari::api::Camera*     m_pCamera;
      anari::api::Renderer*   m_pRenderer;
      anari::api::Frame*      m_pFrame;
      anari::api::Object*     m_pNativeSurface;

      void* m_pNativeWindow;
      bool  m_bNativeSurface;

      int m_nWidth;
      int m_nHeight;

      std::vector<uint32_t> m_aPixels;

      std::vector<SPHERE_DATA>    m_aSphere_Data;
      std::vector<CURVE_DATA>     m_aCurve_Data;
#ifdef STARFIELD
      std::vector<STARFIELD_POINT> m_aStarfield_Data;
#endif
      std::vector<BOX_DATA>       m_aBox_Data;
      std::vector<PANEL_DATA>     m_aPanel_Data;
      std::vector<MESH_DATA>      m_aMesh_Data;

      UV_SPHERE m_pUnitSphere;
      bool      m_bUnitSphereReady;

      UV_SPHERE m_pUnitBox;
      bool      m_bUnitBoxReady;
      SPHERE_COLOR_CACHE m_pColorCache;

      SCENE_STATE* m_pSceneState;

      bool m_bSceneDirty;
      bool m_bLightingDirty;
      bool m_bBoundingBoxOverlay;

      std::vector<LIGHT_DATA> m_aLight;

      SCENE_LIGHT m_Ambient;
      SCENE_LIGHT m_Directional;

      // The HUD asked for, and this device's drawing of it: made the first time
      // one is asked for, and kept, out of the frame, while none is.
      HUD*          m_pHud;
      HUD::DISPLAY* m_pHud_Display;
      bool          m_bHud_Attached;
      bool          m_bOverlay;   // the device can draw a second world over a frame's first
      bool          m_bMorph;     // the device can apply morph weights on the GPU

      void ReleaseScene      ();
      void Hud_Update        ();
      void DrainRetired      ();
      void BuildScene        (const std::vector<BOX_DATA>& aBox_Data, const std::vector<PANEL_DATA>& aPanel_Data, const std::vector<MESH_DATA>& aMesh_Data);
      void UpdateScene       (const std::vector<BOX_DATA>& aBox_Data, const std::vector<PANEL_DATA>& aPanel_Data, const std::vector<MESH_DATA>& aMesh_Data);

      double m_dLoadElapsed;
      double m_dLastDisplaySeconds;
      size_t m_nAdmitGeometry;
      size_t m_nAdmitInstance;
      size_t m_nAdmitCreatesLast;
      size_t m_nPendingUnique;
      size_t m_nPendingInstance;
      double m_dLastSubmitSeconds;
      double m_dLastRenderSeconds;
      double m_dLastGpuSeconds;
      bool   m_bLastPresented;
      bool   m_bPresentAfterCreate;
      bool   m_bSkinCreateLast;
   };
}
#endif // SNEEZE_RENDERER_ANARIRENDERER_H
