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

#include "AnariRenderer.h"
#include "sneeze/control/Control.h"
#include "xr/XrRuntime.h"

#include <atomic>
#include <cmath>
#include <mutex>
#include <string>

using namespace SNEEZE;
using namespace ECLIPS3;

static constexpr float MOUSE_SENSITIVITY = 0.002f;
static constexpr float  SCROLL_FRACTION = 0.10f;   // fraction of the travel altitude per wheel notch
static constexpr double SCROLL_MIN_M    = 10.0;    // least altitude a notch is a fraction of, so the wheel can lift off a surface
static constexpr float PI_F = static_cast<float> (ECLIPS3::PI);
static constexpr float KEY_TURN_RATE       = PI_F / 6.0f;   // arrow-key turn and tilt, radians per second
static constexpr float KEY_TURN_RATE_SHIFT = PI_F;          // the same with Shift held
// Navigation speed vs altitude (height above the body's surface). A fixed crawl at
// the surface plus a term proportional to altitude: speed covers a constant
// fraction of the remaining distance each second, so the approach takes about the
// same time however far out you start (fast far, easing near). The crawl is a true
// speed independent of move-scale (touchdown is always ~2 m/s); the proportional
// term scales with move-scale. The slope is tuned so that at the default
// move-scale (1.0), the Moon's height above Earth (3.78e8 m) -> 25e6 m/s.
static constexpr double NAV_SURFACE_CRAWL_MPS = 2.0;      // fixed touchdown speed at the surface (ignores move-scale)
static constexpr double NAV_SPEED_SLOPE       = 0.06615;  // m/s per metre of altitude at move-scale 1.0
static constexpr double NAV_TURBO_NOTCHES     = 10.0;     // Shift: keys travel as fast as this many wheel notches a second (ignores move-scale)
static constexpr double NAV_BOOST_MULTIPLIER  = 10.0;     // XR grip fully squeezed: stick travel at this many times the normal speed
static constexpr float  KEY_PAN_FRACTION      = 0.02f;    // fraction of the rig distance per held frame at 60 Hz
static constexpr float  KEY_PAN_REFERENCE_HZ  = 60.0f;

static constexpr int RENDERING_TREND_S = 10;   // TEMPORARY -- seconds VIEWPORT::RENDERING::Window_Trend covers

// ===========================================================================
// Impl
// ===========================================================================

class VIEWPORT::Impl
{
public:
   Impl (VIEWPORT* pViewport, CONTEXT* pContext) :
      m_pViewport        (pViewport),
      m_pContext         (pContext),
      m_pHost            (nullptr),
      m_pJob_Compositor  (nullptr),
      m_pRenderer        (nullptr),
      m_bScene_Invalidate (false),
      m_bNavigate         (false),
      m_bPassthrough      (false),
      m_bPassthroughAllow (true),
      m_bMesh_Notify     (false),
      m_nFbWidth         (0),
      m_nFbHeight        (0),
      m_nWidth           (0),
      m_nHeight          (0)
   {
   }

   bool Initialize ()
   {
      return true;
   }

   ~Impl ()
   {
      Deactivate ();
   }

   void Activate (IVIEWPORT* pHost)
   {
      std::lock_guard<std::mutex> guard (m_mxViewport);

      if (!m_pHost  &&  pHost)
      {
         m_pHost = pHost;

         m_pJob_Compositor = new JOB_COMPOSITOR (m_pViewport);
         m_pContext->Engine ()->Queue_Post_Compositor (m_pJob_Compositor);
      }
   }

   void Deactivate ()
   {
      std::lock_guard<std::mutex> guard (m_mxViewport);

      if (m_pHost)
      {
         m_pJob_Compositor->Cancel (); // blocks until renderer is destroyed
         
         delete m_pJob_Compositor;
         m_pJob_Compositor = nullptr;

         for (std::pair<const uint64_t, RESOURCE_HOLD>& Entry : m_CompositorState.m_mapHold)
            m_pContext->Engine ()->Resource_Manager ()->Release (Entry.second);
         m_CompositorState.m_mapHold.clear ();
         for (auto& Node : m_CompositorState.m_mapHold_Tile)
         {
            for (auto& Entry : Node.second)
               m_pContext->Engine ()->Resource_Manager ()->Release (Entry.second.Hold);
         }
         m_CompositorState.m_mapHold_Tile.clear ();
         for (auto& Node : m_CompositorState.m_mapHold_External)
         {
            for (auto& Entry : Node.second)
               m_pContext->Engine ()->Resource_Manager ()->Release (Entry.second);
         }
         m_CompositorState.m_mapHold_External.clear ();

         m_pHost = nullptr;
      }
   }

   // ---------------------------------------------------------------------------
   // Renderer
   // ---------------------------------------------------------------------------

   bool Renderer_Initialize ()
   {
      // Filament requires that the thread that creates the rendering device is the
      // same thread that renders with it. This method is called from the compositor
      // thread rather than during Viewport::Initialize() to satisfy that constraint.

      if (!m_pRenderer)
      {
         if (m_pHost)
         {
            std::string sLibrary = m_pContext->Engine ()->Host ()->sRenderer ();
   
            if (!sLibrary.empty ())
            {
               auto* pRenderer = new RENDERER::ANARI (m_pContext->Engine (), sLibrary);

               void* pNativeWindow = m_pHost->FrameWindow ();
#if defined(__ANDROID__)
               DEP::XR_RUNTIME* pXr = m_pContext->Engine ()->XrRuntime ();
               if (pXr  &&  pXr->WantsSession ())
                  pNativeWindow = nullptr;
#endif
               if (pNativeWindow)
                  pRenderer->SetNativeWindow (pNativeWindow);

               if (pRenderer->Initialize (m_nWidth, m_nHeight))
               {
                  m_pRenderer = pRenderer;

#if defined(__ANDROID__)
                  if (pXr  &&  pXr->WantsSession ())
                  {
                     VIEWPORT::RENDERER::VULKAN Vk = {};
                     if (pRenderer->VulkanHandles (Vk))
                     {
                        if (!pXr->BindGraphics (Vk.nInstance, Vk.nPhysicalDevice, Vk.nDevice, Vk.nQueue, Vk.nQueueFamily, Vk.nQueueIndex))
                           m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "VIEWPORT", "XR BindGraphics failed");
                     }
                     else
                        m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "VIEWPORT", "Halogen Vulkan handles not available");

                     if (pXr->HasSession ())
                     {
                        int nXrW = pXr->RecommendedWidth ();
                        int nXrH = pXr->RecommendedHeight ();
                        if (nXrW > 0  &&  nXrH > 0)
                        {
                           m_pViewport->Resize (nXrW, nXrH);
                           pRenderer->Resize (nXrW, nXrH);
                        }
                     }
                  }
#endif

                  m_pViewport->m_tpLastFrame = std::chrono::steady_clock::now ();
                  m_pViewport->m_tpLastCameraUpdate = m_pViewport->m_tpLastFrame;

                  m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "VIEWPORT", "Renderer initialized on compositor thread");
               }
               else
               {
                  delete pRenderer;

                  m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "VIEWPORT", "Failed to initialize renderer");
               }
            }
         }
      }

      return (m_pRenderer != nullptr);
   }

   void Renderer_Shutdown ()
   {
      if (m_pRenderer)
      {
         // Drop imported OpenXR images while the VkImages still exist, then
         // destroy the session (VkDevice must outlive the session), then Filament.
         m_pRenderer->UnbindExternalImage ();
#if defined(__ANDROID__)
         DEP::XR_RUNTIME* pXr = m_pContext->Engine ()->XrRuntime ();
         if (pXr)
            pXr->UnbindGraphics ();
#endif
         delete m_pRenderer;
         m_pRenderer = nullptr;
      }
   }

   // ---------------------------------------------------------------------------
   // Input
   // ---------------------------------------------------------------------------

   void Input_Mouse (int nX, int nY, int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.nMouseDX += nDX;
      m_Input.nMouseDY += nDY;
      m_Input.dScrollY += dScrollY;
      m_Input.bMouseLeft = bMouseLeft;
      m_Input.bMouseRight = bMouseRight;

      if (m_Basis.bValid)
         Pointer_Offset (nX, nY, m_Input.dPointerX, m_Input.dPointerY);
   }

   // A viewport pixel's offset from the view centre along the camera's right
   // and up axes, per unit of forward. Caller holds m_mxInput and has checked
   // m_Basis.bValid.
   void Pointer_Offset (int nX, int nY, double& dSx, double& dSy) const
   {
      double dNdcX = ((static_cast<double> (nX) + 0.5) / static_cast<double> (m_Basis.nWidth)) * 2.0 - 1.0;
      double dNdcY = 1.0 - ((static_cast<double> (nY) + 0.5) / static_cast<double> (m_Basis.nHeight)) * 2.0;

      dSx = dNdcX * m_Basis.dTanHalf * m_Basis.dAspect;
      dSy = dNdcY * m_Basis.dTanHalf;
   }

   void Input_Key (bool bKeyPlus, bool bKeyMinus, bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyQ, bool bKeyE,
                   bool bKeyLeft, bool bKeyRight, bool bKeyUp, bool bKeyDown, bool bKeyShift)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.bKeyPlus  = bKeyPlus;
      m_Input.bKeyMinus = bKeyMinus;
      m_Input.bKeyA     = bKeyA;
      m_Input.bKeyS     = bKeyS;
      m_Input.bKeyD     = bKeyD;
      m_Input.bKeyW     = bKeyW;
      m_Input.bKeyQ     = bKeyQ;
      m_Input.bKeyE     = bKeyE;
      m_Input.bKeyLeft  = bKeyLeft;
      m_Input.bKeyRight = bKeyRight;
      m_Input.bKeyUp    = bKeyUp;
      m_Input.bKeyDown  = bKeyDown;
      m_Input.bKeyShift = bKeyShift;
   }

#ifdef TEMPORARY_DIGIT_KEYS
   void Input_Digit (unsigned nDigits)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.nDigits |= nDigits;
   }

   void Input_KeyEdge (unsigned nCode)
   {
      // 0..9 belong to the digit-key path. Control characters such as Tab (9)
      // and backspace (8) must not arrive as those codes.
      if (nCode <= 9)
         return;

      std::lock_guard<std::mutex> guard (m_mxInput);

      for (int i = 0; i < m_Input.nKeyEdges; i++)
         if (m_Input.aKeyEdge[i] == nCode)
            return;

      if (m_Input.nKeyEdges < 8)
         m_Input.aKeyEdge[m_Input.nKeyEdges++] = nCode;
   }
#endif

   void Input_MoveScale (float dScale)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.dMoveScale = dScale;
   }

   void Input_Ray (const DPOINT3& dp3Origin, const DVECTOR3& dv3Direction, int ePhase)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.dp3RayOrigin    = dp3Origin;
      m_Input.dv3RayDirection = dv3Direction;
      m_Input.bRay            = true;

      if (ePhase == VIEWPORT::kRAY_DOWN)
         m_Input.bRayDown = true;
      else if (ePhase == VIEWPORT::kRAY_UP)
         m_Input.bRayUp = true;
   }

   bool Ray_From_Pointer (int nX, int nY, DPOINT3& dp3Origin, DVECTOR3& dv3Direction)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      bool bResult = false;

      if (m_Basis.bValid)
      {
         double dSx;
         double dSy;
         Pointer_Offset (nX, nY, dSx, dSy);

         DVECTOR3 dv3Ray = m_Basis.dv3Forward + m_Basis.dv3Right * dSx + m_Basis.dv3Up * dSy;

         if (dv3Ray.Length () > 1.0e-12)
         {
            dv3Direction = dv3Ray.Unit ();
            dp3Origin    = m_Basis.dp3Eye;
            bResult      = true;
         }
      }

      return bResult;
   }

   void Pointer_Basis (const DPOINT3& dp3Eye, const DVECTOR3& dv3Forward, const DVECTOR3& dv3Right, const DVECTOR3& dv3Up, double dTanHalf, double dAspect, int nWidth, int nHeight)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Basis.bValid     = (nWidth > 0  &&  nHeight > 0  &&  dTanHalf > 0.0);
      m_Basis.nWidth     = nWidth;
      m_Basis.nHeight    = nHeight;
      m_Basis.dp3Eye     = dp3Eye;
      m_Basis.dv3Forward = dv3Forward;
      m_Basis.dv3Right   = dv3Right;
      m_Basis.dv3Up      = dv3Up;
      m_Basis.dTanHalf   = dTanHalf;
      m_Basis.dAspect    = (dAspect > 1.0e-6) ? dAspect : 1.0;
   }

   INPUT Input_Consume ()
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      INPUT Input = m_Input;
      m_Input.nMouseDX = 0;
      m_Input.nMouseDY = 0;
      m_Input.dScrollY = 0.0f;
      m_Input.bRay = false;
      m_Input.bRayDown = false;
      m_Input.bRayUp = false;
#ifdef TEMPORARY_DIGIT_KEYS
      m_Input.nDigits   = 0;
      m_Input.nKeyEdges = 0;
#endif

      return Input;
   }

   // ---------------------------------------------------------------------------
   // Framebuffer
   // ---------------------------------------------------------------------------

   void FrameBuffer_Write (const uint32_t* pPixels, int nWidth, int nHeight)
   {
      std::lock_guard<std::mutex> guard (m_mxFrameBuffer);

      int nSize = nWidth * nHeight;
      m_aFrameBuffer.resize (nSize);

      std::memcpy (m_aFrameBuffer.data (), pPixels, nSize * sizeof (uint32_t));

      m_nFbWidth = nWidth;
      m_nFbHeight = nHeight;
   }

   const uint32_t* FrameBuffer_Capture (int& nWidth, int& nHeight)
   {
      m_mxFrameBuffer.lock ();

      nWidth = m_nFbWidth;
      nHeight = m_nFbHeight;
      
      return m_aFrameBuffer.empty () ? nullptr : m_aFrameBuffer.data ();
   }

   void FrameBuffer_Release ()
   {
      m_mxFrameBuffer.unlock ();
   }

public:
   VIEWPORT*               m_pViewport;
   CONTEXT*                m_pContext;
   IVIEWPORT*              m_pHost;
   JOB_COMPOSITOR*         m_pJob_Compositor;
   RENDERER*               m_pRenderer;
   std::atomic<bool>       m_bScene_Invalidate;
   std::mutex              m_mxNavigate;
   std::string             m_sNavigateUrl;
   bool                    m_bNavigate;
   std::atomic<bool>       m_bPassthrough;
   std::atomic<bool>       m_bPassthroughAllow;
   std::atomic<bool>       m_bMesh_Notify;
   std::mutex              m_mxViewport;

   // Input
   std::mutex              m_mxInput;
   INPUT                   m_Input;

   // Framebuffer
   std::mutex              m_mxFrameBuffer;
   std::vector<uint32_t>   m_aFrameBuffer;
   int                     m_nFbWidth;
   int                     m_nFbHeight;

   // Dimensions
   int                     m_nWidth;
   int                     m_nHeight;

   // Camera
   VIEW                    m_View;
   COMPOSITOR_STATE        m_CompositorState;

   // Camera basis for Ray_From_Pointer, written by the compositor. Guarded by
   // m_mxInput along with m_Input.
   struct RAY_BASIS
   {
      bool     bValid     = false;
      int      nWidth     = 0;
      int      nHeight    = 0;
      DPOINT3  dp3Eye     = { 0.0, 0.0, 0.0, };
      DVECTOR3 dv3Forward = { 0.0, 0.0, 0.0, };
      DVECTOR3 dv3Right   = { 0.0, 0.0, 0.0, };
      DVECTOR3 dv3Up      = { 0.0, 0.0, 0.0, };
      double   dTanHalf   = 0.0;
      double   dAspect    = 1.0;
   };

   RAY_BASIS               m_Basis;

   // Compositor thread only.
   bool                    m_bRay_Capture = false;
   uint64_t                m_qwRay_Panel  = 0;

   // Absolute world pose (set from any thread; applied by the compositor while
   // active, until the user interacts)
   std::mutex              m_mxCamera;
   CAMERA                  m_Camera;
   bool                    m_bCamera_Active = false;
   bool                    m_bOrientation = false;
   double                  m_aOrientation[4] = { 0.0, 0.0, 0.0, 1.0 };
   bool                    m_bAlignment = false;
   VIEWPORT::ALIGNMENT     m_Alignment;

   // TEMPORARY movement, position and rendering diagnostics (written by the
   // compositor, read by the host)
   std::mutex              m_mxDiagnostic;
   MOVEMENT                m_Movement;
   POSITION                m_Position;
   RENDERING               m_Rendering;

   // TEMPORARY sums of one second of frames for the rendering trend (written
   // and read by Diagnostics only): this second's, and a ring of the last
   // RENDERING_TREND_S.
   struct RENDERING_SUM
   {
      double dSecond  = 0.0;
      int    nFrame   = 0;
      int    nPresent = 0;
      double dWidth   = 0.0;
      double dHeight  = 0.0;
      double dSphere  = 0.0;
      double dCurve   = 0.0;
      double dMesh    = 0.0;
      double dInput   = 0.0;
      double dScene   = 0.0;
      double dSubmit  = 0.0;
      double dRender  = 0.0;
      double dPublish = 0.0;
   };

   RENDERING_SUM           m_Rendering_Sum;
   RENDERING_SUM           m_aRendering_Trend[RENDERING_TREND_S];
   int                     m_nRendering_Trend = 0;   // the ring slot the next second goes in

   // Presentation (set from any thread, read by the compositor). The clock
   // read m_ttBase at m_tpBase and advances at m_fTimeScale from there.
   mutable std::mutex                    m_mxPresent;
   float                                 m_fAmbient      = 0.0f;
   float                                 m_fZoom         = 1.0f;
   float                                 m_fDisplayScale = 1.0f;
   float                                 m_fSpread       = 1.0f;
   float                                 m_fTimeScale    = 1.0f;
   float                                 m_fTrailLength  = 1.0f / 3.0f;
   int64_t                               m_ttBase        = 0;
   std::chrono::steady_clock::time_point m_tpBase;

   int64_t Time_Locked () const
   {
      double dElapsed = std::chrono::duration<double> (std::chrono::steady_clock::now () - m_tpBase).count ();

      return m_ttBase + std::llround (dElapsed * m_fTimeScale * ECLIPS3::TICKS_PER_SECOND);
   }

   // Set once the primary fabric's presentation block has been applied (with or
   // without an authored camera). Gates all camera placement in the compositor.
   std::atomic<bool>       m_bPrimary_Resolved { false };
};


// ===========================================================================
// MESH_DATA
// ===========================================================================

bool SNEEZE::Mesh_IsDrawable (const MESH_DATA& Mesh_Data)
{
   bool bPoint = Mesh_Data.bBound  &&  Mesh_Data.nSkin < 0  &&  Mesh_Data.aBoundMin[0] == Mesh_Data.aBoundMax[0]  &&  Mesh_Data.aBoundMin[1] == Mesh_Data.aBoundMax[1]  &&  Mesh_Data.aBoundMin[2] == Mesh_Data.aBoundMax[2];

   return Mesh_Data.pfPosition  &&  Mesh_Data.uCount_Vertex > 0  &&  !bPoint;
}

// ===========================================================================
// VIEWPORT
// ===========================================================================

VIEWPORT::VIEWPORT (CONTEXT* pContext) :
   m_pImpl         (new Impl (this, pContext)),
   m_ttNow         (0),
   m_nFrameCount   (0),
   m_nPresentCount (0),
   m_dFpsAccum     (0.0),
   m_dAccumInput   (0.0),
   m_dAccumScene   (0.0),
   m_dAccumSubmit  (0.0),
   m_dAccumRender  (0.0),
   m_dAccumPublish (0.0)
{
   Time_Reset ();
}

bool VIEWPORT::Initialize ()
{
   return m_pImpl->Initialize ();
}

VIEWPORT::~VIEWPORT ()
{
   delete m_pImpl;
}

void VIEWPORT::Activate (IVIEWPORT* pHost)
{
   m_pImpl->Activate (pHost);
}

void VIEWPORT::Deactivate ()
{
   m_pImpl->Deactivate ();
}

bool VIEWPORT::Renderer_Initialize ()
{
   return m_pImpl->Renderer_Initialize ();
}

void VIEWPORT::Renderer_Shutdown ()
{
   m_pImpl->Renderer_Shutdown ();
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

SNEEZE::ENGINE*      VIEWPORT::Engine          () const { return m_pImpl->m_pContext->Engine (); }
SNEEZE::CONTEXT*     VIEWPORT::Context         () const { return m_pImpl->m_pContext;            }
IVIEWPORT*           VIEWPORT::Host            () const { return m_pImpl->m_pHost;               }
SNEEZE::SCENE*       VIEWPORT::Scene           () const { return m_pImpl->m_pContext->Scene ();  }
bool                 VIEWPORT::IsActive        () const { return m_pImpl->m_pHost != nullptr;     }
VIEWPORT::VIEW&      VIEWPORT::View            ()       { return m_pImpl->m_View;                }
VIEWPORT::COMPOSITOR_STATE& VIEWPORT::CompositorState () { return m_pImpl->m_CompositorState;     }
VIEWPORT::RENDERER*  VIEWPORT::Renderer        () const { return m_pImpl->m_pRenderer;           }

void VIEWPORT::Passthrough (bool bPassthrough)
{
   m_pImpl->m_bPassthrough.store (bPassthrough);

   // Retrigger the consume-once backdrop so the compositor pushes either a
   // 0-alpha clear (AR) or the fabric colour (VR) on the next frame.
   SCENE* pScene = Scene ();
   if (pScene)
      pScene->Background (pScene->Background ());
}

bool VIEWPORT::Passthrough () const
{
   return m_pImpl->m_bPassthrough.load ();
}

void VIEWPORT::Passthrough_User (bool bOn)
{
   m_pImpl->m_bPassthroughAllow.store (bOn);
   Passthrough (bOn);
}

bool VIEWPORT::Passthrough_Allowed () const
{
   return m_pImpl->m_bPassthroughAllow.load ();
}

// ---------------------------------------------------------------------------
// Camera absolute world pose
// ---------------------------------------------------------------------------

void VIEWPORT::Camera (const CAMERA& Camera)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   m_pImpl->m_Camera        = Camera;
   m_pImpl->m_bCamera_Active = true;
}

VIEWPORT::CAMERA VIEWPORT::Camera () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   return m_pImpl->m_Camera;
}

bool VIEWPORT::Camera_Active (CAMERA& Camera) const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   if (m_pImpl->m_bCamera_Active)
      Camera = m_pImpl->m_Camera;

   return m_pImpl->m_bCamera_Active;
}

void VIEWPORT::Camera_Deactivate ()
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   m_pImpl->m_bCamera_Active = false;
}

void VIEWPORT::Orientation_Set (const double aRotation[4])
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   if (aRotation)
   {
      m_pImpl->m_aOrientation[0] = aRotation[0];
      m_pImpl->m_aOrientation[1] = aRotation[1];
      m_pImpl->m_aOrientation[2] = aRotation[2];
      m_pImpl->m_aOrientation[3] = aRotation[3];
      m_pImpl->m_bOrientation = true;
   }
}

bool VIEWPORT::Orientation (double aRotation[4]) const
{
   bool bActive = false;

   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   bActive = m_pImpl->m_bOrientation;
   if (bActive  &&  aRotation)
   {
      aRotation[0] = m_pImpl->m_aOrientation[0];
      aRotation[1] = m_pImpl->m_aOrientation[1];
      aRotation[2] = m_pImpl->m_aOrientation[2];
      aRotation[3] = m_pImpl->m_aOrientation[3];
   }

   return bActive;
}

void VIEWPORT::Orientation_Clear ()
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   m_pImpl->m_bOrientation = false;
}

void VIEWPORT::Alignment_Set (const ALIGNMENT& Alignment)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   m_pImpl->m_Alignment  = Alignment;
   m_pImpl->m_bAlignment = true;
}

bool VIEWPORT::Alignment (ALIGNMENT& Alignment) const
{
   bool bActive = false;

   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   bActive = m_pImpl->m_bAlignment;
   if (bActive)
      Alignment = m_pImpl->m_Alignment;

   return bActive;
}

void VIEWPORT::Alignment_Clear ()
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxCamera);

   m_pImpl->m_bAlignment = false;
}

// ---------------------------------------------------------------------------
// TEMPORARY movement, position and rendering diagnostics
// ---------------------------------------------------------------------------

void VIEWPORT::Movement (const MOVEMENT& Movement)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   m_pImpl->m_Movement = Movement;
}

VIEWPORT::MOVEMENT VIEWPORT::Movement () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   return m_pImpl->m_Movement;
}

void VIEWPORT::Position (const POSITION& Position)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   m_pImpl->m_Position = Position;
}

VIEWPORT::POSITION VIEWPORT::Position () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   return m_pImpl->m_Position;
}

void VIEWPORT::Rendering (const RENDERING& Rendering)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   m_pImpl->m_Rendering = Rendering;
}

VIEWPORT::RENDERING VIEWPORT::Rendering () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxDiagnostic);

   return m_pImpl->m_Rendering;
}

// ---------------------------------------------------------------------------
// Presentation
// ---------------------------------------------------------------------------

void VIEWPORT::Ambient (float fAmbient)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fAmbient))
      m_pImpl->m_fAmbient = std::clamp (fAmbient, AMBIENT_MIN, AMBIENT_MAX);
}

float VIEWPORT::Ambient () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fAmbient;
}

void VIEWPORT::Zoom (float fZoom)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fZoom))
      m_pImpl->m_fZoom = std::clamp (fZoom, ZOOM_MIN, ZOOM_MAX);
}

float VIEWPORT::Zoom () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fZoom;
}

void VIEWPORT::Spread (float fSpread)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fSpread))
      m_pImpl->m_fSpread = std::clamp (fSpread, SPREAD_MIN, SPREAD_MAX);
}

float VIEWPORT::Spread () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fSpread;
}

void VIEWPORT::TimeScale (float fTimeScale)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fTimeScale))
   {
      m_pImpl->m_ttBase     = m_pImpl->Time_Locked ();
      m_pImpl->m_tpBase     = std::chrono::steady_clock::now ();
      m_pImpl->m_fTimeScale = fTimeScale;
   }
}

float VIEWPORT::TimeScale () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fTimeScale;
}

void VIEWPORT::TrailLength (float fTrailLength)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fTrailLength))
      m_pImpl->m_fTrailLength = std::clamp (fTrailLength, TRAIL_LENGTH_MIN, TRAIL_LENGTH_MAX);
}

float VIEWPORT::TrailLength () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fTrailLength;
}

void VIEWPORT::Time_Reset ()
{
   Time (ECLIPS3::Tt_From_Ut (ECLIPS3::Ut_Now ()));
}

void VIEWPORT::Time (int64_t ttNow)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   m_pImpl->m_ttBase = ttNow;
   m_pImpl->m_tpBase = std::chrono::steady_clock::now ();
}

int64_t VIEWPORT::Time () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->Time_Locked ();
}

bool VIEWPORT::Time_Parse (const std::string& sTime, int64_t& ttTime)
{
   int64_t utTime  = 0;
   bool    bResult = ECLIPS3::Ut_From_Iso (sTime, utTime);

   if (bResult)
      ttTime = ECLIPS3::Tt_From_Ut (utTime);

   return bResult;
}

std::string VIEWPORT::Time_Format (int64_t ttTime)
{
   return ECLIPS3::Iso_From_Ut (ECLIPS3::Ut_From_Tt (ttTime));
}

void VIEWPORT::Primary_Resolved ()
{
   m_pImpl->m_bPrimary_Resolved.store (true, std::memory_order_release);
}

bool VIEWPORT::IsPrimaryResolved () const
{
   return m_pImpl->m_bPrimary_Resolved.load (std::memory_order_acquire);
}

void VIEWPORT::Camera_Live (DPOINT3& dp3Position, DQUAT4& dq4Rotation) const
{
   bool bLive = false;

   {
      std::lock_guard<std::mutex> guard (m_pImpl->m_mxInput);

      if (m_pImpl->m_Basis.bValid)
      {
         dp3Position = m_pImpl->m_Basis.dp3Eye;
         dq4Rotation = DQUAT4::Arc ({ 1.0, 0.0, 0.0 }, m_pImpl->m_Basis.dv3Forward);
         bLive       = true;
      }
   }

   if (!bLive)
   {
      CAMERA Camera = this->Camera ();

      dp3Position = Camera.dp3Position;
      dq4Rotation = Camera.dq4Rotation;
   }
}

void VIEWPORT::Scene_Invalidate ()
{
   m_pImpl->m_bScene_Invalidate.store (true);
}

bool VIEWPORT::Scene_Invalidate_Consume ()
{
   return m_pImpl->m_bScene_Invalidate.exchange (false);
}

void VIEWPORT::Navigate (const std::string& sUrl)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxNavigate);

   m_pImpl->m_sNavigateUrl = sUrl;
   m_pImpl->m_bNavigate    = true;
}

bool VIEWPORT::Navigate_Consume (std::string& sUrl)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxNavigate);

   bool bPending = m_pImpl->m_bNavigate;
   if (bPending)
   {
      sUrl = m_pImpl->m_sNavigateUrl;
      m_pImpl->m_bNavigate = false;
   }

   return bPending;
}

void VIEWPORT::Mesh_Notify ()
{
   m_pImpl->m_bMesh_Notify.store (true);
}

bool VIEWPORT::Mesh_Notify_Consume ()
{
   return m_pImpl->m_bMesh_Notify.exchange (false);
}

void VIEWPORT::Size (int& nWidth, int& nHeight)
{
   nWidth  = m_pImpl->m_nWidth;
   nHeight = m_pImpl->m_nHeight;
}

void VIEWPORT::Resize (int nWidth, int nHeight)
{
   m_pImpl->m_nWidth  = nWidth;
   m_pImpl->m_nHeight = nHeight;
}

void VIEWPORT::DisplayScale (float fDisplayScale)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   if (std::isfinite (fDisplayScale)  &&  fDisplayScale > 0.0f)
      m_pImpl->m_fDisplayScale = fDisplayScale;
}

float VIEWPORT::DisplayScale () const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxPresent);

   return m_pImpl->m_fDisplayScale;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

void VIEWPORT::Input_Mouse (int nX, int nY, int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight)
{
   m_pImpl->Input_Mouse (nX, nY, nDX, nDY, dScrollY, bMouseLeft, bMouseRight);
}

void VIEWPORT::Input_Key (bool bKeyPlus, bool bKeyMinus, bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyQ, bool bKeyE,
                          bool bKeyLeft, bool bKeyRight, bool bKeyUp, bool bKeyDown, bool bKeyShift)
{
   m_pImpl->Input_Key (bKeyPlus, bKeyMinus, bKeyA, bKeyS, bKeyD, bKeyW, bKeyQ, bKeyE, bKeyLeft, bKeyRight, bKeyUp, bKeyDown, bKeyShift);
}

#ifdef TEMPORARY_DIGIT_KEYS
void VIEWPORT::Input_Digit (unsigned nDigits)
{
   m_pImpl->Input_Digit (nDigits);
}

void VIEWPORT::Input_KeyEdge (unsigned nCode)
{
   m_pImpl->Input_KeyEdge (nCode);
}
#endif

void VIEWPORT::Input_MoveScale (float dScale)
{
   m_pImpl->Input_MoveScale (dScale);
}

void VIEWPORT::Input_Ray (const DPOINT3& dp3Origin, const DVECTOR3& dv3Direction, int ePhase)
{
   m_pImpl->Input_Ray (dp3Origin, dv3Direction, ePhase);
}

bool VIEWPORT::Ray_From_Pointer (int nX, int nY, DPOINT3& dp3Origin, DVECTOR3& dv3Direction)
{
   return m_pImpl->Ray_From_Pointer (nX, nY, dp3Origin, dv3Direction);
}

void VIEWPORT::Pointer_Basis (const DPOINT3& dp3Eye, const DVECTOR3& dv3Forward, const DVECTOR3& dv3Right, const DVECTOR3& dv3Up, double dTanHalf, double dAspect, int nWidth, int nHeight)
{
   m_pImpl->Pointer_Basis (dp3Eye, dv3Forward, dv3Right, dv3Up, dTanHalf, dAspect, nWidth, nHeight);
}

bool VIEWPORT::Ray_Captured () const
{
   return m_pImpl->m_bRay_Capture;
}

void VIEWPORT::Ray_Captured (bool bCaptured)
{
   m_pImpl->m_bRay_Capture = bCaptured;
}

uint64_t VIEWPORT::Ray_Panel () const
{
   return m_pImpl->m_qwRay_Panel;
}

void VIEWPORT::Ray_Panel (uint64_t qwObjectIx)
{
   m_pImpl->m_qwRay_Panel = qwObjectIx;
}

VIEWPORT::INPUT VIEWPORT::Input_Consume ()
{
   return m_pImpl->Input_Consume ();
}

// ---------------------------------------------------------------------------
// Framebuffer
// ---------------------------------------------------------------------------

void VIEWPORT::FrameBuffer_Write (const uint32_t* pPixels, int nWidth, int nHeight)
{
   m_pImpl->FrameBuffer_Write (pPixels, nWidth, nHeight);
}

const uint32_t* VIEWPORT::FrameBuffer_Capture (int& nWidth, int& nHeight)
{
   return m_pImpl->FrameBuffer_Capture (nWidth, nHeight);
}

void VIEWPORT::FrameBuffer_Release ()
{
   m_pImpl->FrameBuffer_Release ();
}

void VIEWPORT::Accumulate (eACCUMULATE eType, std::chrono::steady_clock::time_point tpStart)
{
   double dDuration = std::chrono::duration<double> (std::chrono::steady_clock::now () - tpStart).count ();

   switch (eType)
   {
      case kACCUMULATE_INPUT:   m_dAccumInput   += dDuration;  break;
      case kACCUMULATE_SCENE:   m_dAccumScene   += dDuration;  break;
      case kACCUMULATE_SUBMIT:  m_dAccumSubmit  += dDuration;  break;
      case kACCUMULATE_RENDER:  m_dAccumRender  += dDuration;  break;
      case kACCUMULATE_PUBLISH: m_dAccumPublish += dDuration;  break;
   }
}

void VIEWPORT::Accumulate (eACCUMULATE eType, double dSeconds)
{
   switch (eType)
   {
      case kACCUMULATE_INPUT:   m_dAccumInput   += dSeconds;  break;
      case kACCUMULATE_SCENE:   m_dAccumScene   += dSeconds;  break;
      case kACCUMULATE_SUBMIT:  m_dAccumSubmit  += dSeconds;  break;
      case kACCUMULATE_RENDER:  m_dAccumRender  += dSeconds;  break;
      case kACCUMULATE_PUBLISH: m_dAccumPublish += dSeconds;  break;
   }
}

void VIEWPORT::Diagnostics (bool bPresented)
{
   auto tpNow = std::chrono::steady_clock::now ();

   if (m_tpLastFrame.time_since_epoch ().count () == 0)
      m_tpLastFrame = tpNow;

   m_nFrameCount++;

   if (bPresented)
      m_nPresentCount++;

   m_dFpsAccum += std::chrono::duration<double> (tpNow - m_tpLastFrame).count ();

   RENDERER* pRenderer = Renderer ();

   // TEMPORARY -- this frame's size and counts, summed for the rendering trend.
   if (pRenderer)
   {
      Impl::RENDERING_SUM& Sum = m_pImpl->m_Rendering_Sum;

      Sum.dWidth  += pRenderer->GetWidth ();
      Sum.dHeight += pRenderer->GetHeight ();
      Sum.dSphere += pRenderer->SubmittedSpheres ();
      Sum.dCurve  += pRenderer->SubmittedCurves ();
      Sum.dMesh   += pRenderer->SubmittedMeshes ();
   }

   if (m_dFpsAccum >= 1.0  &&  m_nFrameCount > 0)
   {
      // TEMPORARY -- the host's inspector reads this second and the last
      // RENDERING_TREND_S.
      Impl::RENDERING_SUM& Sum = m_pImpl->m_Rendering_Sum;

      Sum.dSecond  = m_dFpsAccum;
      Sum.nFrame   = m_nFrameCount;
      Sum.nPresent = m_nPresentCount;
      Sum.dInput   = m_dAccumInput;
      Sum.dScene   = m_dAccumScene;
      Sum.dSubmit  = m_dAccumSubmit;
      Sum.dRender  = m_dAccumRender;
      Sum.dPublish = m_dAccumPublish;

      m_pImpl->m_aRendering_Trend[m_pImpl->m_nRendering_Trend] = Sum;
      m_pImpl->m_nRendering_Trend = (m_pImpl->m_nRendering_Trend + 1) % RENDERING_TREND_S;
      Sum = Impl::RENDERING_SUM ();

      Impl::RENDERING_SUM Total;

      for (const Impl::RENDERING_SUM& Second : m_pImpl->m_aRendering_Trend)
      {
         Total.dSecond  += Second.dSecond;
         Total.nFrame   += Second.nFrame;
         Total.nPresent += Second.nPresent;
         Total.dWidth   += Second.dWidth;
         Total.dHeight  += Second.dHeight;
         Total.dSphere  += Second.dSphere;
         Total.dCurve   += Second.dCurve;
         Total.dMesh    += Second.dMesh;
         Total.dInput   += Second.dInput;
         Total.dScene   += Second.dScene;
         Total.dSubmit  += Second.dSubmit;
         Total.dRender  += Second.dRender;
         Total.dPublish += Second.dPublish;
      }

      RENDERING Rendering;

      if (pRenderer)
      {
         Rendering.Window_Last.dWidth  = pRenderer->GetWidth ();
         Rendering.Window_Last.dHeight = pRenderer->GetHeight ();
         Rendering.Window_Last.dSphere = pRenderer->SubmittedSpheres ();
         Rendering.Window_Last.dCurve  = pRenderer->SubmittedCurves ();
         Rendering.Window_Last.dMesh   = pRenderer->SubmittedMeshes ();
      }

      Rendering.Window_Last.dDisplayHz    = m_nPresentCount / m_dFpsAccum;
      Rendering.Window_Last.dCompositorHz = m_nFrameCount   / m_dFpsAccum;
      Rendering.Window_Last.dTick         = m_dFpsAccum     / m_nFrameCount * 1000.0;
      Rendering.Window_Last.dInput        = m_dAccumInput   / m_nFrameCount * 1000.0;
      Rendering.Window_Last.dScene        = m_dAccumScene   / m_nFrameCount * 1000.0;
      Rendering.Window_Last.dSubmit       = m_dAccumSubmit  / m_nFrameCount * 1000.0;
      Rendering.Window_Last.dRender       = m_dAccumRender  / m_nFrameCount * 1000.0;
      Rendering.Window_Last.dPublish      = m_dAccumPublish / m_nFrameCount * 1000.0;

      Rendering.Window_Trend.dDisplayHz    = Total.nPresent / Total.dSecond;
      Rendering.Window_Trend.dCompositorHz = Total.nFrame   / Total.dSecond;
      Rendering.Window_Trend.dWidth        = Total.dWidth   / Total.nFrame;
      Rendering.Window_Trend.dHeight       = Total.dHeight  / Total.nFrame;
      Rendering.Window_Trend.dSphere       = Total.dSphere  / Total.nFrame;
      Rendering.Window_Trend.dCurve        = Total.dCurve   / Total.nFrame;
      Rendering.Window_Trend.dMesh         = Total.dMesh    / Total.nFrame;
      Rendering.Window_Trend.dTick         = Total.dSecond  / Total.nFrame * 1000.0;
      Rendering.Window_Trend.dInput        = Total.dInput   / Total.nFrame * 1000.0;
      Rendering.Window_Trend.dScene        = Total.dScene   / Total.nFrame * 1000.0;
      Rendering.Window_Trend.dSubmit       = Total.dSubmit  / Total.nFrame * 1000.0;
      Rendering.Window_Trend.dRender       = Total.dRender  / Total.nFrame * 1000.0;
      Rendering.Window_Trend.dPublish      = Total.dPublish / Total.nFrame * 1000.0;

      this->Rendering (Rendering);

      m_nFrameCount   = 0;
      m_nPresentCount = 0;
      m_dFpsAccum     = 0.0;
      m_dAccumInput   = 0.0;
      m_dAccumScene   = 0.0;
      m_dAccumSubmit  = 0.0;
      m_dAccumRender  = 0.0;
      m_dAccumPublish = 0.0;
   }

   m_tpLastFrame = tpNow;
}

// ---------------------------------------------------------------------------
// VIEW (free-fly camera)
// ---------------------------------------------------------------------------

// The root surface's radius along a WORLD offset from the body centre; 0 when
// the offset or a radius is missing.
static double Surface_Radius (const VIEWPORT::VIEW& View, const DVECTOR3& dv3World)
{
   return View.m_de6RootSurface.Radius (View.m_dm33RootSurface.Transpose () * dv3World);
}

DVECTOR3 VIEWPORT::VIEW::Forward () const
{
   double dCosT = std::cos (static_cast<double> (m_dTheta));
   double dSinT = std::sin (static_cast<double> (m_dTheta));
   double dCosP = std::cos (static_cast<double> (m_dPhi));
   double dSinP = std::sin (static_cast<double> (m_dPhi));

   return m_dm33Frame * DVECTOR3 { -dCosP * dCosT, -dCosP * dSinT, -dSinP };
}

void VIEWPORT::VIEW::Frame (const DMATRIX33& dm33Frame, bool bKeepLook)
{
   DVECTOR3 dv3Look = Forward ();

   // The shortest arc from the old up to the new. Opposite ups have no single
   // shortest arc, so then the look stays as it is.
   if (!bKeepLook)
   {
      DVECTOR3 dv3UpOld = m_dm33Frame.Column (2);
      DVECTOR3 dv3UpNew = dm33Frame.Column (2);
      DVECTOR3 dv3Axis  = dv3UpOld.Cross (dv3UpNew);

      if (dv3Axis.Length () > 1.0e-12)
         dv3Look = DQUAT4::Axis_Angle (dv3Axis, dv3UpOld.Angle (dv3UpNew)).Rotate (dv3Look);
   }

   m_dm33Frame = dm33Frame;

   // The frame is orthonormal, so its transpose carries a WORLD direction into it.
   DVECTOR3 dv3Local = m_dm33Frame.Transpose () * dv3Look;
   float    dPitch   = static_cast<float> (std::asin (std::max (-1.0, std::min (1.0, -dv3Local.dZ))));

   m_dPhi = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, dPitch));

   // Looking straight along up leaves no heading to read, so yaw is kept.
   if (dv3Local.dX * dv3Local.dX + dv3Local.dY * dv3Local.dY > 1.0e-18)
      m_dTheta = static_cast<float> (std::atan2 (-dv3Local.dY, -dv3Local.dX));
}

void VIEWPORT::VIEW::Update (int nDX, int nDY, float dScrollY, double dPointerX, double dPointerY, bool bMouseLeft, bool bMouseRight,
                             bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyQ, bool bKeyE,
                             bool bKeyLeft, bool bKeyRight, bool bKeyUp, bool bKeyDown, bool bKeyShift, float dMoveScale, float dDeltaSeconds)
{
   // Free-fly camera. The eye (m_dv3Position) is the state; the facing is yaw
   // (m_dTheta, about the up frame's +Z) and pitch (m_dPhi), so the horizon
   // never rolls. Dragging turns the head in place; the wheel and the keys
   // slide the eye. Everything here is in world axes and Root-centred.

   // Mouse-left drag turns the view in place -- no positional change. Left/right
   // yaws, up/down pitches; pitch is clamped just shy of the poles so the look
   // never flips through straight up / straight down.
   if (bMouseLeft  &&  (nDX != 0  ||  nDY != 0))
   {
      m_dTheta -= nDX * MOUSE_SENSITIVITY;
      m_dPhi   += nDY * MOUSE_SENSITIVITY;
      m_dPhi = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, m_dPhi));
   }

   // The arrow keys turn the head the same way: Left / Right yaw, Up / Down
   // pitch, at a fixed rate while held.
   if (bKeyLeft  ||  bKeyRight  ||  bKeyUp  ||  bKeyDown)
   {
      float dTurn = (bKeyShift ? KEY_TURN_RATE_SHIFT : KEY_TURN_RATE) * dDeltaSeconds;

      if (bKeyLeft)  m_dTheta += dTurn;
      if (bKeyRight) m_dTheta -= dTurn;
      if (bKeyUp)    m_dPhi   -= dTurn;
      if (bKeyDown)  m_dPhi   += dTurn;

      m_dTheta = std::remainder (m_dTheta, 2.0f * PI_F);
      m_dPhi   = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, m_dPhi));
   }

   // Facing basis from yaw/pitch in the up frame, carried into world axes.
   // Forward is the full look ray (carries pitch) and drives both the wheel and
   // W/S, so forward always goes where you look -- face the ground and W dives
   // toward it, same as Q. Right stays level (strafe); E rises and Q descends
   // along the frame's up.
   double dCosT = std::cos (static_cast<double> (m_dTheta));
   double dSinT = std::sin (static_cast<double> (m_dTheta));

   DVECTOR3 dv3Fwd   = Forward ();
   DVECTOR3 dv3Right = m_dm33Frame * DVECTOR3 { -dSinT, dCosT, 0.0 };
   DVECTOR3 dv3Up    = m_dm33Frame.Column (2);

   // Navigation speed is a pure function of the eye's height above the nearest
   // body's surface (m_dAltitude, fed by the compositor): fast out in the gulfs,
   // easing down as you approach any body, whatever the eye is anchored to. The
   // same law applies everywhere -- there is no separate "atmosphere"
   // slow-down. The eye eases to the crawl speed at, and is stopped by the hard
   // floor at, the body's SURFACE sphere (m_dRootSurfaceRadius), NOT the
   // atmosphere; you descend THROUGH the atmosphere, slowing as
   // you near the surface, and never sink past the surface.
   double dRootDist = (m_dRootDistance      > 0.0) ? m_dRootDistance      : 1.0;
   double dSurface  = (m_dRootSurfaceRadius > 0.0) ? m_dRootSurfaceRadius : 0.0;
   double dAltitude = (m_dAltitude >= 0.0) ? m_dAltitude : std::max (0.0, dRootDist - dSurface);

   double dSpeedMps_Key = NAV_SURFACE_CRAWL_MPS + NAV_SPEED_SLOPE * static_cast<double> (dMoveScale) * dAltitude;
   double dWheelStep    = std::max (dAltitude, SCROLL_MIN_M) * SCROLL_FRACTION;

   // Shift is turbo: the keys travel as fast as a steady spin of the wheel.
   double dSpeedMps_Shift = std::max (dSpeedMps_Key, NAV_TURBO_NOTCHES * dWheelStep);
   double dSpeedMps       = bKeyShift ? dSpeedMps_Shift : dSpeedMps_Key;

   // The pre-move eye: the surface floor below needs it for the skim normal.
   DVECTOR3 dv3Start = m_dv3Position;

   m_dTravelSeconds = std::fabs (static_cast<double> (dScrollY)) / NAV_TURBO_NOTCHES;

   // Wheel glides the eye along the ray through the pointer (the view centre
   // while the drag turns the head): moving straight toward a point keeps it
   // under the pointer. Each notch covers a fixed fraction of the same altitude
   // that sets the travel speed, so it eases in on whatever is nearest.
   // Positive scroll moves closer.
   if (dScrollY != 0.0f)
   {
      double dGlide  = static_cast<double> (dScrollY) * dWheelStep;
      double dPointX = bMouseLeft ? 0.0 : dPointerX;
      double dPointY = bMouseLeft ? 0.0 : dPointerY;

      // The camera's screen up: right x forward.
      DVECTOR3 dv3CamUp = dv3Right.Cross (dv3Fwd);
      DVECTOR3 dv3Ray   = dv3Fwd + dv3Right * dPointX + dv3CamUp * dPointY;

      m_dv3Position += dv3Ray.Unit () * dGlide;
   }

   // WASD slides relative to facing; E rises and Q descends along the frame's
   // up. A diagonal combination is normalised so it is not faster.
   if (bKeyA  ||  bKeyS  ||  bKeyD  ||  bKeyW  ||  bKeyQ  ||  bKeyE)
   {
      double   dStep   = dSpeedMps * static_cast<double> (dDeltaSeconds);
      DVECTOR3 dv3Move = { 0.0, 0.0, 0.0 };

      if (bKeyW) dv3Move += dv3Fwd;
      if (bKeyS) dv3Move -= dv3Fwd;
      if (bKeyD) dv3Move += dv3Right;
      if (bKeyA) dv3Move -= dv3Right;
      if (bKeyE) dv3Move += dv3Up;
      if (bKeyQ) dv3Move -= dv3Up;

      if (dv3Move.Length () > 1e-6)
      {
         m_dv3Position    += dv3Move.Unit () * dStep;
         m_dTravelSeconds += static_cast<double> (dDeltaSeconds);
      }
   }

   // Hard floor on the surface ellipsoid. The stop distance is the ellipsoid
   // radius along the ray from the body centre through the eye. If this frame's
   // slide would cross in, strip the inward (radial) part of the step and keep
   // its full magnitude as tangential travel, so the eye glides ALONG the
   // surface at the navigation speed instead of stalling against it. The skim
   // normal is the pre-move eye direction from the body's centre.
   DVECTOR3 dv3FloorEye   = m_dv3Position - m_dv3RootBody;
   double   dSurfaceEllip = Surface_Radius (*this, dv3FloorEye);
   if (dSurfaceEllip <= 0.0)
      dSurfaceEllip = dSurface;

   if (dSurfaceEllip > 0.0)
   {
      double dEyeDist = dv3FloorEye.Length ();
      if (dEyeDist > 0.0  &&  dEyeDist < dSurfaceEllip)
      {
         DVECTOR3 dv3Normal   = (dv3Start - m_dv3RootBody).Unit ();
         DVECTOR3 dv3Step     = m_dv3Position - dv3Start;
         double   dStepLength = dv3Step.Length ();
         DVECTOR3 dv3Tangent  = dv3Step - dv3Normal * dv3Step.Dot (dv3Normal);
         double   dTangentLen = dv3Tangent.Length ();

         if (dTangentLen > 1e-9)
            m_dv3Position = dv3Start + dv3Tangent * (dStepLength / dTangentLen);
         else
            m_dv3Position = dv3Start;

         DVECTOR3 dv3Rel     = m_dv3Position - m_dv3RootBody;
         double   dLengthNow = dv3Rel.Length ();
         double   dPinRadius = Surface_Radius (*this, dv3Rel);
         if (dPinRadius <= 0.0)
            dPinRadius = dSurfaceEllip;
         if (dLengthNow > 0.0)
            m_dv3Position = m_dv3RootBody + dv3Rel * (dPinRadius / dLengthNow);
      }
   }

   // Hand the final world-axis look basis to the compositor (it builds the camera
   // from these, not from yaw/pitch, so the rendered view matches the movement frame).
   m_dv3LookForward = dv3Fwd;
   m_dv3LookUp      = dv3Up;

   // TEMPORARY -- report the ACTUAL motion: real eye displacement this frame over
   // frame time (captures move-scale, diagonal normalisation, scroll and the surface
   // clamp). Remove when settled.
   double dMovedDist = (m_dv3Position - dv3Start).Length ();

   m_dDiag_SpeedMps       = (dDeltaSeconds > 0.0f) ? dMovedDist / static_cast<double> (dDeltaSeconds) : 0.0;
   m_dDiag_SpeedMps_Key   = dSpeedMps_Key;
   m_dDiag_SpeedMps_Shift = dSpeedMps_Shift;
   m_dDiag_WheelStep      = dWheelStep;
   m_dDiag_Altitude       = dAltitude;
}

void VIEWPORT::VIEW::Move (float dStrafe, float dForward, float dUp, float dLookX, float dLookY,
                           float dBoost, float dMoveScale, float dDeltaSeconds)
{
      double dFwdX = static_cast<double> (dLookX);
      double dFwdY = static_cast<double> (dLookY);
      double dLook = std::hypot (dFwdX, dFwdY);
      if (dLook > 1e-4)
      {
         dFwdX /= dLook;
         dFwdY /= dLook;
      }
      else
      {
         dFwdX = -std::cos (static_cast<double> (m_dTheta));
         dFwdY = -std::sin (static_cast<double> (m_dTheta));
      }

      DVECTOR3 dv3Fwd   = m_dm33Frame * DVECTOR3 { dFwdX,  dFwdY, 0.0 };
      DVECTOR3 dv3Right = m_dm33Frame * DVECTOR3 { dFwdY, -dFwdX, 0.0 };
      DVECTOR3 dv3Up    = m_dm33Frame.Column (2);
      DVECTOR3 dv3Move  = dv3Fwd * static_cast<double> (dForward)
                        + dv3Right * static_cast<double> (dStrafe)
                        + dv3Up * static_cast<double> (dUp);
      double   dMag     = dv3Move.Length ();
      if (dMag > 1.0)
      {
         dv3Move = dv3Move * (1.0 / dMag);
         dMag    = 1.0;
      }

      if (dMag > 1e-4)
      {
         double   dRootDist = (m_dRootDistance      > 0.0) ? m_dRootDistance      : 1.0;
         double   dSurface  = (m_dRootSurfaceRadius > 0.0) ? m_dRootSurfaceRadius : 0.0;
         double   dAltitude = (m_dAltitude >= 0.0) ? m_dAltitude : std::max (0.0, dRootDist - dSurface);
         double   dSpeedMps = NAV_SURFACE_CRAWL_MPS + NAV_SPEED_SLOPE * static_cast<double> (dMoveScale) * dAltitude;
         DVECTOR3 dv3Start  = m_dv3Position;

         dSpeedMps *= 1.0 + (NAV_BOOST_MULTIPLIER - 1.0) * std::max (0.0, std::min (1.0, static_cast<double> (dBoost)));

         m_dv3Position += dv3Move * (dSpeedMps * static_cast<double> (dDeltaSeconds));

         DVECTOR3 dv3FloorEye   = m_dv3Position - m_dv3RootBody;
         double   dSurfaceEllip = Surface_Radius (*this, dv3FloorEye);
         if (dSurfaceEllip <= 0.0)
            dSurfaceEllip = dSurface;

         if (dSurfaceEllip > 0.0)
         {
            double dEyeDist = dv3FloorEye.Length ();
            if (dEyeDist > 0.0  &&  dEyeDist < dSurfaceEllip)
            {
               DVECTOR3 dv3Normal   = (dv3Start - m_dv3RootBody).Unit ();
               DVECTOR3 dv3Step     = m_dv3Position - dv3Start;
               double   dStepLength = dv3Step.Length ();
               DVECTOR3 dv3Tangent  = dv3Step - dv3Normal * dv3Step.Dot (dv3Normal);
               double   dTangentLen = dv3Tangent.Length ();

               if (dTangentLen > 1e-9)
                  m_dv3Position = dv3Start + dv3Tangent * (dStepLength / dTangentLen);
               else
                  m_dv3Position = dv3Start;

               DVECTOR3 dv3Rel     = m_dv3Position - m_dv3RootBody;
               double   dLengthNow = dv3Rel.Length ();
               double   dPinRadius = Surface_Radius (*this, dv3Rel);
               if (dPinRadius <= 0.0)
                  dPinRadius = dSurfaceEllip;
               if (dLengthNow > 0.0)
                  m_dv3Position = m_dv3RootBody + dv3Rel * (dPinRadius / dLengthNow);
            }
         }
      }
}

void VIEWPORT::VIEW::Yaw (float dRadians)
{
   if (std::fabs (dRadians) > 1e-6f)
      m_dTheta -= dRadians;
}
