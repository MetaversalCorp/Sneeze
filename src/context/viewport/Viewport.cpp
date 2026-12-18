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
static constexpr float PI_F = 3.14159265358979f;
// Navigation speed vs altitude (height above the body's surface). A fixed crawl at
// the surface plus a term proportional to altitude: speed covers a constant
// fraction of the remaining distance each second, so the approach takes about the
// same time however far out you start (fast far, easing near). The crawl is a true
// speed independent of move-scale (touchdown is always ~2 m/s); the proportional
// term scales with move-scale. The slope is tuned so that at the hosts' default
// move-scale (about 0.1625), the Moon's height above Earth (3.78e8 m) -> 25e6 m/s.
static constexpr double NAV_SURFACE_CRAWL_MPS = 2.0;    // fixed touchdown speed at the surface (ignores move-scale)
static constexpr double NAV_SPEED_SLOPE       = 0.407;  // m/s per metre of altitude at move-scale 1.0
static constexpr double NAV_TURBO_NOTCHES     = 10.0;   // Shift: keys travel as fast as this many wheel notches a second (ignores move-scale)
static constexpr float  KEY_PAN_FRACTION      = 0.02f;  // fraction of the rig distance per held frame at 60 Hz
static constexpr float  KEY_PAN_REFERENCE_HZ  = 60.0f;

// Radius of the surface ellipsoid along the ray from the body centre through
// (dX, dY, dZ). adOrient is column-major: each column is a unit local axis in
// world. 0 when the offset or a semi-axis is missing.
static double Ellipsoid_Radius (double dX, double dY, double dZ, const double adSemi[3], const double adOrient[9])
{
   double dResult = 0.0;
   double dLen    = std::sqrt (dX * dX + dY * dY + dZ * dZ);

   if (dLen > 0.0  &&  adSemi[0] > 0.0  &&  adSemi[1] > 0.0  &&  adSemi[2] > 0.0)
   {
      double dLX = (dX * adOrient[0] + dY * adOrient[1] + dZ * adOrient[2]) / dLen;
      double dLY = (dX * adOrient[3] + dY * adOrient[4] + dZ * adOrient[5]) / dLen;
      double dLZ = (dX * adOrient[6] + dY * adOrient[7] + dZ * adOrient[8]) / dLen;
      double dQ  = (dLX * dLX) / (adSemi[0] * adSemi[0]) + (dLY * dLY) / (adSemi[1] * adSemi[1]) + (dLZ * dLZ) / (adSemi[2] * adSemi[2]);

      if (dQ > 0.0)
         dResult = 1.0 / std::sqrt (dQ);
   }

   return dResult;
}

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

   void Input_Key (bool bKeySpace, bool bKeyPlus, bool bKeyMinus,
                   bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyCtrl, bool bKeyShift)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.bKeySpace = bKeySpace;
      m_Input.bKeyPlus  = bKeyPlus;
      m_Input.bKeyMinus = bKeyMinus;
      m_Input.bKeyA     = bKeyA;
      m_Input.bKeyS     = bKeyS;
      m_Input.bKeyD     = bKeyD;
      m_Input.bKeyW     = bKeyW;
      m_Input.bKeyCtrl  = bKeyCtrl;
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

   void Input_Ray (double dOx, double dOy, double dOz, double dDx, double dDy, double dDz, int ePhase)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.aRayOrigin[0] = dOx;
      m_Input.aRayOrigin[1] = dOy;
      m_Input.aRayOrigin[2] = dOz;
      m_Input.aRayDirection[0] = dDx;
      m_Input.aRayDirection[1] = dDy;
      m_Input.aRayDirection[2] = dDz;
      m_Input.bRay = true;

      if (ePhase == VIEWPORT::kRAY_DOWN)
         m_Input.bRayDown = true;
      else if (ePhase == VIEWPORT::kRAY_UP)
         m_Input.bRayUp = true;
   }

   bool Ray_From_Pointer (int nX, int nY, double& dOx, double& dOy, double& dOz, double& dDx, double& dDy, double& dDz)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      bool bResult = false;

      if (m_Basis.bValid)
      {
         double dSx;
         double dSy;
         Pointer_Offset (nX, nY, dSx, dSy);

         dDx = m_Basis.aForward[0] + m_Basis.aRight[0] * dSx + m_Basis.aUp[0] * dSy;
         dDy = m_Basis.aForward[1] + m_Basis.aRight[1] * dSx + m_Basis.aUp[1] * dSy;
         dDz = m_Basis.aForward[2] + m_Basis.aRight[2] * dSx + m_Basis.aUp[2] * dSy;

         double dLen = std::sqrt (dDx * dDx + dDy * dDy + dDz * dDz);

         if (dLen > 1.0e-12)
         {
            dDx /= dLen;
            dDy /= dLen;
            dDz /= dLen;
            dOx = m_Basis.aEye[0];
            dOy = m_Basis.aEye[1];
            dOz = m_Basis.aEye[2];
            bResult = true;
         }
      }

      return bResult;
   }

   void Pointer_Basis (double dEyeX, double dEyeY, double dEyeZ,
                       double dFwdX, double dFwdY, double dFwdZ,
                       double dRightX, double dRightY, double dRightZ,
                       double dUpX, double dUpY, double dUpZ,
                       double dTanHalf, double dAspect, int nWidth, int nHeight)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Basis.bValid = (nWidth > 0  &&  nHeight > 0  &&  dTanHalf > 0.0);
      m_Basis.nWidth = nWidth;
      m_Basis.nHeight = nHeight;
      m_Basis.aEye[0] = dEyeX;
      m_Basis.aEye[1] = dEyeY;
      m_Basis.aEye[2] = dEyeZ;
      m_Basis.aForward[0] = dFwdX;
      m_Basis.aForward[1] = dFwdY;
      m_Basis.aForward[2] = dFwdZ;
      m_Basis.aRight[0] = dRightX;
      m_Basis.aRight[1] = dRightY;
      m_Basis.aRight[2] = dRightZ;
      m_Basis.aUp[0] = dUpX;
      m_Basis.aUp[1] = dUpY;
      m_Basis.aUp[2] = dUpZ;
      m_Basis.dTanHalf = dTanHalf;
      m_Basis.dAspect = (dAspect > 1.0e-6) ? dAspect : 1.0;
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
      bool   bValid    = false;
      int    nWidth    = 0;
      int    nHeight   = 0;
      double aEye[3]   = {};
      double aForward[3] = {};
      double aRight[3] = {};
      double aUp[3]    = {};
      double dTanHalf  = 0.0;
      double dAspect   = 1.0;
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

   // Presentation (set from any thread, read by the compositor). The clock
   // read m_ttBase at m_tpBase and advances at m_fTimeScale from there.
   mutable std::mutex                    m_mxPresent;
   float                                 m_fAmbient     = 0.0f;
   float                                 m_fSpread      = 1.0f;
   float                                 m_fTimeScale   = 1.0f;
   float                                 m_fTrailLength = 1.0f / 3.0f;
   int64_t                               m_ttBase       = 0;
   std::chrono::steady_clock::time_point m_tpBase;

   int64_t Time_Locked () const
   {
      double dElapsed = std::chrono::duration<double> (std::chrono::steady_clock::now () - m_tpBase).count ();

      return m_ttBase + std::llround (dElapsed * m_fTimeScale * 64.0);
   }

   // Set once the primary fabric's presentation block has been applied (with or
   // without an authored camera). Gates all camera placement in the compositor.
   std::atomic<bool>       m_bPrimary_Resolved { false };

   // Set by the host when the user accepts a new up; consumed by the compositor.
   std::atomic<bool>       m_bReorient { false };
};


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

// tt is 1/64 s of TT since J2000.0 (2000-01-01 12:00:00 TT), the timeline the
// celestial data is stated on. Unix time is ms since 1970 UTC with leap seconds
// left out. J2000.0 fell at 2000-01-01 11:58:55.816 UTC (TT - UTC was 64.184 s
// then), and every leap second since is a real second Unix time skips, so each
// one passed is added back. Add an entry when IERS announces one.
static const int64_t s_anLeap_Unix[] =
{
   1136073600LL,   // 2006-01-01
   1230768000LL,   // 2009-01-01
   1341100800LL,   // 2012-07-01
   1435708800LL,   // 2015-07-01
   1483228800LL,   // 2017-01-01
};

static const int64_t MS_UNIX_J2000 = 946727935816LL;
static const int64_t MS_PER_DAY    = 86400000LL;

static int64_t Floor_Div (int64_t nNumerator, int64_t nDenominator)
{
   int64_t nQuotient = nNumerator / nDenominator;

   if ((nNumerator % nDenominator != 0)  &&  ((nNumerator < 0) != (nDenominator < 0)))
      nQuotient--;

   return nQuotient;
}

static int64_t Tick_J2000 (int64_t nMsUnix)
{
   int64_t nLeap = 0;
   for (int64_t nLeap_Unix : s_anLeap_Unix)
   {
      if (nMsUnix >= nLeap_Unix * 1000LL)
         nLeap++;
   }

   return Floor_Div ((nMsUnix - MS_UNIX_J2000 + nLeap * 1000LL) * 64LL + 500LL, 1000LL);
}

// Tick_J2000's inverse, to the millisecond. During a leap second it repeats
// the second before.
static int64_t Ms_Unix (int64_t ttTime)
{
   int64_t nMs   = Floor_Div (ttTime * 1000LL, 64LL) + MS_UNIX_J2000;
   int64_t nLeap = 0;

   for (int64_t nLeap_Unix : s_anLeap_Unix)
   {
      if (nMs - (nLeap + 1) * 1000LL >= nLeap_Unix * 1000LL)
         nLeap++;
   }

   return nMs - nLeap * 1000LL;
}

// Days since 1970-01-01 for a proleptic Gregorian date, and back (Howard
// Hinnant's civil-date algorithms; months 1-12).
static int64_t Days_From_Civil (int64_t nYear, int nMonth, int nDay)
{
   nYear -= (nMonth <= 2) ? 1 : 0;

   int64_t nEra = Floor_Div (nYear, 400);
   int64_t nYoe = nYear - nEra * 400;
   int64_t nDoy = (153 * (nMonth + (nMonth > 2 ? -3 : 9)) + 2) / 5 + nDay - 1;
   int64_t nDoe = nYoe * 365 + nYoe / 4 - nYoe / 100 + nDoy;

   return nEra * 146097 + nDoe - 719468;
}

static void Civil_From_Days (int64_t nDays, int64_t& nYear, int& nMonth, int& nDay)
{
   nDays += 719468;

   int64_t nEra = Floor_Div (nDays, 146097);
   int64_t nDoe = nDays - nEra * 146097;
   int64_t nYoe = (nDoe - nDoe / 1460 + nDoe / 36524 - nDoe / 146096) / 365;
   int64_t nDoy = nDoe - (365 * nYoe + nYoe / 4 - nYoe / 100);
   int64_t nMp  = (5 * nDoy + 2) / 153;

   nDay   = static_cast<int> (nDoy - (153 * nMp + 2) / 5 + 1);
   nMonth = static_cast<int> (nMp < 10 ? nMp + 3 : nMp - 9);
   nYear  = nYoe + nEra * 400 + (nMonth <= 2 ? 1 : 0);
}

void VIEWPORT::Time_Reset ()
{
   int64_t nMsUnix = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::system_clock::now ().time_since_epoch ()).count ();

   Time (Tick_J2000 (nMsUnix));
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
   bool bResult = false;
   int  nYear   = 0;
   int  nMonth  = 0;
   int  nDay    = 0;
   int  nHour   = 0;
   int  nMinute = 0;
   int  nSecond = 0;
   int  nLength = 0;

   if (std::sscanf (sTime.c_str (), "%4d-%2d-%2dT%2d:%2d:%2d%n", &nYear, &nMonth, &nDay, &nHour, &nMinute, &nSecond, &nLength) == 6  &&  nLength == 19)
   {
      const char* pszRest = sTime.c_str () + nLength;
      int64_t     nMilli  = 0;
      int64_t     nScale  = 100;

      if (*pszRest == '.')
      {
         pszRest++;
         while (*pszRest >= '0'  &&  *pszRest <= '9')
         {
            nMilli += (*pszRest - '0') * nScale;
            nScale /= 10;
            pszRest++;
         }
      }

      int64_t nDays       = Days_From_Civil (nYear, nMonth, nDay);
      int64_t nYear_Back  = 0;
      int     nMonth_Back = 0;
      int     nDay_Back   = 0;

      Civil_From_Days (nDays, nYear_Back, nMonth_Back, nDay_Back);

      if (pszRest[0] == 'Z'  &&  pszRest[1] == '\0'  &&  nMonth >= 1  &&  nMonth <= 12  &&  nMonth_Back == nMonth  &&  nDay_Back == nDay  &&  nHour <= 23  &&  nMinute <= 59  &&  nSecond <= 59)
      {
         ttTime  = Tick_J2000 (nDays * MS_PER_DAY + ((nHour * 60LL + nMinute) * 60LL + nSecond) * 1000LL + nMilli);
         bResult = true;
      }
   }

   return bResult;
}

std::string VIEWPORT::Time_Format (int64_t ttTime)
{
   int64_t nMs     = Ms_Unix (ttTime);
   int64_t nDays   = Floor_Div (nMs, MS_PER_DAY);
   int64_t nSecond = (nMs - nDays * MS_PER_DAY) / 1000LL;
   int64_t nYear   = 0;
   int     nMonth  = 0;
   int     nDay    = 0;
   char    acTime[48];

   Civil_From_Days (nDays, nYear, nMonth, nDay);

   std::snprintf (acTime, sizeof (acTime), "%04lld-%02d-%02dT%02d:%02d:%02dZ", static_cast<long long> (nYear), nMonth, nDay, static_cast<int> (nSecond / 3600), static_cast<int> (nSecond / 60 % 60), static_cast<int> (nSecond % 60));

   return std::string (acTime);
}

void VIEWPORT::Primary_Resolved ()
{
   m_pImpl->m_bPrimary_Resolved.store (true, std::memory_order_release);
}

bool VIEWPORT::IsPrimaryResolved () const
{
   return m_pImpl->m_bPrimary_Resolved.load (std::memory_order_acquire);
}

void VIEWPORT::Reorient ()
{
   m_pImpl->m_bReorient.store (true);
}

bool VIEWPORT::Reorient_Consume ()
{
   return m_pImpl->m_bReorient.exchange (false);
}

static void Quat_From_Forward (double dX, double dY, double dZ, double aRotation[4])
{
   double dLen = std::sqrt (dX * dX + dY * dY + dZ * dZ);

   if (dLen > 1.0e-9)
   {
      dX /= dLen;
      dY /= dLen;
      dZ /= dLen;
   }
   else
   {
      dX = 1.0;
      dY = 0.0;
      dZ = 0.0;
   }

   double dW    = 1.0 + dX;
   double dQy   = -dZ;
   double dQz   = dY;
   double dNorm = std::sqrt (dQy * dQy + dQz * dQz + dW * dW);

   if (dNorm < 1.0e-8)
   {
      aRotation[0] = 0.0;
      aRotation[1] = 0.0;
      aRotation[2] = 1.0;
      aRotation[3] = 0.0;
   }
   else
   {
      aRotation[0] = 0.0;
      aRotation[1] = dQy / dNorm;
      aRotation[2] = dQz / dNorm;
      aRotation[3] = dW  / dNorm;
   }
}

void VIEWPORT::Camera_Live (double aPosition[3], double aRotation[4]) const
{
   bool bLive = false;

   {
      std::lock_guard<std::mutex> guard (m_pImpl->m_mxInput);

      if (m_pImpl->m_Basis.bValid)
      {
         aPosition[0] = m_pImpl->m_Basis.aEye[0];
         aPosition[1] = m_pImpl->m_Basis.aEye[1];
         aPosition[2] = m_pImpl->m_Basis.aEye[2];
         Quat_From_Forward (m_pImpl->m_Basis.aForward[0], m_pImpl->m_Basis.aForward[1], m_pImpl->m_Basis.aForward[2], aRotation);
         bLive = true;
      }
   }

   if (!bLive)
   {
      CAMERA Camera = this->Camera ();

      aPosition[0] = Camera.aPosition[0];
      aPosition[1] = Camera.aPosition[1];
      aPosition[2] = Camera.aPosition[2];
      aRotation[0] = Camera.aRotation[0];
      aRotation[1] = Camera.aRotation[1];
      aRotation[2] = Camera.aRotation[2];
      aRotation[3] = Camera.aRotation[3];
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

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

void VIEWPORT::Input_Mouse (int nX, int nY, int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight)
{
   m_pImpl->Input_Mouse (nX, nY, nDX, nDY, dScrollY, bMouseLeft, bMouseRight);
}

void VIEWPORT::Input_Key (bool bKeySpace, bool bKeyPlus, bool bKeyMinus,
                          bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyCtrl, bool bKeyShift)
{
   m_pImpl->Input_Key (bKeySpace, bKeyPlus, bKeyMinus, bKeyA, bKeyS, bKeyD, bKeyW, bKeyCtrl, bKeyShift);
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

void VIEWPORT::Input_Ray (double dOx, double dOy, double dOz, double dDx, double dDy, double dDz, int ePhase)
{
   m_pImpl->Input_Ray (dOx, dOy, dOz, dDx, dDy, dDz, ePhase);
}

bool VIEWPORT::Ray_From_Pointer (int nX, int nY, double& dOx, double& dOy, double& dOz, double& dDx, double& dDy, double& dDz)
{
   return m_pImpl->Ray_From_Pointer (nX, nY, dOx, dOy, dOz, dDx, dDy, dDz);
}

void VIEWPORT::Pointer_Basis (double dEyeX, double dEyeY, double dEyeZ,
                              double dFwdX, double dFwdY, double dFwdZ,
                              double dRightX, double dRightY, double dRightZ,
                              double dUpX, double dUpY, double dUpZ,
                              double dTanHalf, double dAspect, int nWidth, int nHeight)
{
   m_pImpl->Pointer_Basis (dEyeX, dEyeY, dEyeZ, dFwdX, dFwdY, dFwdZ, dRightX, dRightY, dRightZ, dUpX, dUpY, dUpZ, dTanHalf, dAspect, nWidth, nHeight);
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

   if (m_dFpsAccum >= 1.0  &&  m_nFrameCount > 0)
   {
      double dAvgInput   = m_dAccumInput   / m_nFrameCount * 1000.0;
      double dAvgScene   = m_dAccumScene   / m_nFrameCount * 1000.0;
      double dAvgSubmit  = m_dAccumSubmit  / m_nFrameCount * 1000.0;
      double dAvgRender  = m_dAccumRender  / m_nFrameCount * 1000.0;
      double dAvgPublish = m_dAccumPublish / m_nFrameCount * 1000.0;
      double dAvgTick    = m_dFpsAccum     / m_nFrameCount * 1000.0;
      int    nDisplayHz  = static_cast<int> (m_nPresentCount / m_dFpsAccum + 0.5);

      int nFrameWidth  = 0;
      int nFrameHeight = 0;
      int nSphere      = 0;
      int nCurve       = 0;
      int nMesh        = 0;

      RENDERER* pRenderer = Renderer ();
      if (pRenderer)
      {
         nFrameWidth  = pRenderer->GetWidth ();
         nFrameHeight = pRenderer->GetHeight ();
         nSphere      = pRenderer->SubmittedSpheres ();
         nCurve       = pRenderer->SubmittedCurves ();
         nMesh        = pRenderer->SubmittedMeshes ();
      }

      char szFps[384];
      std::snprintf (szFps, sizeof (szFps),
         "display %d Hz  (presented %d | compositor %d | frame %dx%d | spheres %d | curves %d | meshes %d | tick %.1f ms | input %.1f ms | scene %.1f ms | submit %.1f ms | render %.1f ms | publish %.1f ms)",
         nDisplayHz, m_nPresentCount, m_nFrameCount, nFrameWidth, nFrameHeight, nSphere, nCurve, nMesh, dAvgTick, dAvgInput, dAvgScene, dAvgSubmit, dAvgRender, dAvgPublish);

      Engine ()->Log (IENGINE::kLOGLEVEL_Trace, "FPS", std::string (szFps));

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

// A direction given in the up frame's axes, in WORLD axes.
static DVECTOR3 Frame_ToWorld (const double adFrame[9], double dX, double dY, double dZ)
{
   DVECTOR3 dv3World;
   dv3World.dX = adFrame[0] * dX + adFrame[3] * dY + adFrame[6] * dZ;
   dv3World.dY = adFrame[1] * dX + adFrame[4] * dY + adFrame[7] * dZ;
   dv3World.dZ = adFrame[2] * dX + adFrame[5] * dY + adFrame[8] * dZ;
   return dv3World;
}

// A WORLD direction in the up frame's axes. The frame is orthonormal, so its
// transpose undoes it.
static DVECTOR3 Frame_FromWorld (const double adFrame[9], const DVECTOR3& dv3World)
{
   DVECTOR3 dv3Frame;
   dv3Frame.dX = adFrame[0] * dv3World.dX + adFrame[1] * dv3World.dY + adFrame[2] * dv3World.dZ;
   dv3Frame.dY = adFrame[3] * dv3World.dX + adFrame[4] * dv3World.dY + adFrame[5] * dv3World.dZ;
   dv3Frame.dZ = adFrame[6] * dv3World.dX + adFrame[7] * dv3World.dY + adFrame[8] * dv3World.dZ;
   return dv3Frame;
}

DVECTOR3 VIEWPORT::VIEW::Forward () const
{
   double dCosT = std::cos (static_cast<double> (m_dTheta));
   double dSinT = std::sin (static_cast<double> (m_dTheta));
   double dCosP = std::cos (static_cast<double> (m_dPhi));
   double dSinP = std::sin (static_cast<double> (m_dPhi));

   return Frame_ToWorld (m_adFrame, -dCosP * dCosT, -dCosP * dSinT, -dSinP);
}

void VIEWPORT::VIEW::Frame (const double adFrame[9], bool bKeepLook)
{
   DVECTOR3 dv3Look = Forward ();

   // The shortest arc from the old up to the new (Rodrigues). Opposite ups
   // have no single shortest arc, so then the look stays as it is.
   if (!bKeepLook)
   {
      double dAxisX = m_adFrame[7] * adFrame[8] - m_adFrame[8] * adFrame[7];
      double dAxisY = m_adFrame[8] * adFrame[6] - m_adFrame[6] * adFrame[8];
      double dAxisZ = m_adFrame[6] * adFrame[7] - m_adFrame[7] * adFrame[6];
      double dSin   = std::sqrt (dAxisX * dAxisX + dAxisY * dAxisY + dAxisZ * dAxisZ);
      double dCos   = m_adFrame[6] * adFrame[6] + m_adFrame[7] * adFrame[7] + m_adFrame[8] * adFrame[8];

      if (dSin > 1.0e-12)
      {
         double dKx     = dAxisX / dSin;
         double dKy     = dAxisY / dSin;
         double dKz     = dAxisZ / dSin;
         double dKdotV  = dKx * dv3Look.dX + dKy * dv3Look.dY + dKz * dv3Look.dZ;
         double dCrossX = dKy * dv3Look.dZ - dKz * dv3Look.dY;
         double dCrossY = dKz * dv3Look.dX - dKx * dv3Look.dZ;
         double dCrossZ = dKx * dv3Look.dY - dKy * dv3Look.dX;

         dv3Look = { dv3Look.dX * dCos + dCrossX * dSin + dKx * dKdotV * (1.0 - dCos),
                   dv3Look.dY * dCos + dCrossY * dSin + dKy * dKdotV * (1.0 - dCos),
                   dv3Look.dZ * dCos + dCrossZ * dSin + dKz * dKdotV * (1.0 - dCos), };
      }
   }

   for (int i = 0; i < 9; i++)
      m_adFrame[i] = adFrame[i];

   DVECTOR3 dv3Local = Frame_FromWorld (m_adFrame, dv3Look);
   float    dPitch   = static_cast<float> (std::asin (std::max (-1.0, std::min (1.0, -dv3Local.dZ))));

   m_dPhi = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, dPitch));

   // Looking straight along up leaves no heading to read, so yaw is kept.
   if (dv3Local.dX * dv3Local.dX + dv3Local.dY * dv3Local.dY > 1.0e-18)
      m_dTheta = static_cast<float> (std::atan2 (-dv3Local.dY, -dv3Local.dX));
}

void VIEWPORT::VIEW::Update (int nDX, int nDY, float dScrollY, double dPointerX, double dPointerY, bool bMouseLeft, bool bMouseRight,
                             bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW,
                             bool bKeySpace, bool bKeyCtrl, bool bKeyShift, float dMoveScale, float dDeltaSeconds)
{
   // Free-fly camera. The eye (m_dv3Position) is the state; the facing is yaw
   // (m_dTheta, about the up frame's +Z) and pitch (m_dPhi), so the horizon
   // never rolls. Dragging turns the head in place; the wheel and the keys
   // slide the eye, except while halted at a boundary (m_bHalted), when they
   // do nothing. Everything here is in world axes and Root-centred.
   if (m_bHalted)
   {
      dScrollY  = 0.0f;
      bKeyA     = false;
      bKeyS     = false;
      bKeyD     = false;
      bKeyW     = false;
      bKeySpace = false;
      bKeyCtrl  = false;
   }

   // Mouse-left drag turns the view in place -- no positional change. Left/right
   // yaws, up/down pitches; pitch is clamped just shy of the poles so the look
   // never flips through straight up / straight down.
   if (bMouseLeft  &&  (nDX != 0  ||  nDY != 0))
   {
      m_dTheta -= nDX * MOUSE_SENSITIVITY;
      m_dPhi   += nDY * MOUSE_SENSITIVITY;
      m_dPhi = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, m_dPhi));
   }

   // Facing basis from yaw/pitch in the up frame, carried into world axes.
   // Forward is the full look ray (carries pitch) and drives both the wheel and
   // W/S, so forward always goes where you look -- face the ground and W dives
   // toward it, same as Ctrl. Right stays level (strafe); Space and Ctrl lift
   // along the frame's up.
   double dCosT = std::cos (static_cast<double> (m_dTheta));
   double dSinT = std::sin (static_cast<double> (m_dTheta));

   DVECTOR3 dv3Fwd   = Forward ();
   DVECTOR3 dv3Right = Frame_ToWorld (m_adFrame, -dSinT, dCosT, 0.0);
   DVECTOR3 dv3Up    = Frame_ToWorld (m_adFrame, 0.0, 0.0, 1.0);

   // Navigation speed is a pure function of the eye's height above the nearest
   // body's surface (m_dAltitude, fed by the compositor): fast out in the gulfs,
   // easing down as you approach any body, whatever the eye is anchored to. The
   // same law applies everywhere -- there is no separate "atmosphere"
   // slow-down. The eye eases to the crawl speed at, and is stopped by the hard
   // floor at, the body's SURFACE sphere (m_dRootSurfaceRadius), NOT the
   // atmosphere (m_dRootRadius); you descend THROUGH the atmosphere, slowing as
   // you near the surface, and never sink past the surface.
   double dRootDist = (m_dRootDistance      > 0.0) ? m_dRootDistance      : 1.0;
   double dSurface  = (m_dRootSurfaceRadius > 0.0) ? m_dRootSurfaceRadius : 0.0;
   double dAltitude = (m_dAltitude >= 0.0) ? m_dAltitude : std::max (0.0, dRootDist - dSurface);
   double dSpeedMps = NAV_SURFACE_CRAWL_MPS
                    + NAV_SPEED_SLOPE * static_cast<double> (dMoveScale) * dAltitude;

   // Shift is turbo: the keys travel as fast as a steady spin of the wheel.
   if (bKeyShift)
      dSpeedMps = std::max (dSpeedMps, NAV_TURBO_NOTCHES * SCROLL_FRACTION * std::max (dAltitude, SCROLL_MIN_M));

   // The pre-move eye: the surface floor below needs it for the skim normal.
   double dStartX = m_dv3Position.dX;
   double dStartY = m_dv3Position.dY;
   double dStartZ = m_dv3Position.dZ;

   // Wheel glides the eye along the ray through the pointer (the view centre
   // while the drag turns the head): moving straight toward a point keeps it
   // under the pointer. Each notch covers a fixed fraction of the same altitude
   // that sets the travel speed, so it eases in on whatever is nearest.
   // Positive scroll moves closer.
   if (dScrollY != 0.0f)
   {
      double dGlide  = static_cast<double> (dScrollY) * std::max (dAltitude, SCROLL_MIN_M) * SCROLL_FRACTION;
      double dPointX = bMouseLeft ? 0.0 : dPointerX;
      double dPointY = bMouseLeft ? 0.0 : dPointerY;

      // The camera's screen up: right x forward.
      double dCamUpX = dv3Right.dY * dv3Fwd.dZ - dv3Right.dZ * dv3Fwd.dY;
      double dCamUpY = dv3Right.dZ * dv3Fwd.dX - dv3Right.dX * dv3Fwd.dZ;
      double dCamUpZ = dv3Right.dX * dv3Fwd.dY - dv3Right.dY * dv3Fwd.dX;

      double dRayX   = dv3Fwd.dX + dv3Right.dX * dPointX + dCamUpX * dPointY;
      double dRayY   = dv3Fwd.dY + dv3Right.dY * dPointX + dCamUpY * dPointY;
      double dRayZ   = dv3Fwd.dZ + dv3Right.dZ * dPointX + dCamUpZ * dPointY;
      double dRayLen = std::sqrt (dRayX * dRayX + dRayY * dRayY + dRayZ * dRayZ);

      m_dv3Position.dX += dRayX / dRayLen * dGlide;
      m_dv3Position.dY += dRayY / dRayLen * dGlide;
      m_dv3Position.dZ += dRayZ / dRayLen * dGlide;
   }

   // WASD slides relative to facing; Space / Ctrl lift along the frame's up. A
   // diagonal combination is normalised so it is not faster.
   if (bKeyA  ||  bKeyS  ||  bKeyD  ||  bKeyW  ||  bKeySpace  ||  bKeyCtrl)
   {
      double dStep  = dSpeedMps * static_cast<double> (dDeltaSeconds);
      double dMoveX = 0.0;
      double dMoveY = 0.0;
      double dMoveZ = 0.0;

      if (bKeyW)     { dMoveX += dv3Fwd.dX;   dMoveY += dv3Fwd.dY;   dMoveZ += dv3Fwd.dZ; }
      if (bKeyS)     { dMoveX -= dv3Fwd.dX;   dMoveY -= dv3Fwd.dY;   dMoveZ -= dv3Fwd.dZ; }
      if (bKeyD)     { dMoveX += dv3Right.dX; dMoveY += dv3Right.dY; dMoveZ += dv3Right.dZ; }
      if (bKeyA)     { dMoveX -= dv3Right.dX; dMoveY -= dv3Right.dY; dMoveZ -= dv3Right.dZ; }
      if (bKeySpace) { dMoveX += dv3Up.dX;    dMoveY += dv3Up.dY;    dMoveZ += dv3Up.dZ; }
      if (bKeyCtrl)  { dMoveX -= dv3Up.dX;    dMoveY -= dv3Up.dY;    dMoveZ -= dv3Up.dZ; }

      double dLen = std::sqrt (dMoveX * dMoveX + dMoveY * dMoveY + dMoveZ * dMoveZ);
      if (dLen > 1e-6)
      {
         m_dv3Position.dX += dMoveX / dLen * dStep;
         m_dv3Position.dY += dMoveY / dLen * dStep;
         m_dv3Position.dZ += dMoveZ / dLen * dStep;
      }
   }

   // Hard floor on the surface ellipsoid. The stop distance is the ellipsoid
   // radius along the ray from the body centre through the eye. If this frame's
   // slide would cross in, strip the inward (radial) part of the step and keep
   // its full magnitude as tangential travel, so the eye glides ALONG the
   // surface at the navigation speed instead of stalling against it. The skim
   // normal is the pre-move eye direction from the body's centre.
   double dFloorEyeX = m_dv3Position.dX - m_dv3RootBody.dX;
   double dFloorEyeY = m_dv3Position.dY - m_dv3RootBody.dY;
   double dFloorEyeZ = m_dv3Position.dZ - m_dv3RootBody.dZ;
   double dSurfaceEllip = Ellipsoid_Radius (dFloorEyeX, dFloorEyeY, dFloorEyeZ, m_adRootSurfaceSemi, m_adRootSurfaceOrient);
   if (dSurfaceEllip <= 0.0)
      dSurfaceEllip = dSurface;

   if (dSurfaceEllip > 0.0)
   {
      double dEyeX    = dFloorEyeX;
      double dEyeY    = dFloorEyeY;
      double dEyeZ    = dFloorEyeZ;
      double dEyeDist = std::sqrt (dEyeX * dEyeX + dEyeY * dEyeY + dEyeZ * dEyeZ);
      if (dEyeDist > 0.0  &&  dEyeDist < dSurfaceEllip)
      {
         double dStartRelX   = dStartX - m_dv3RootBody.dX;
         double dStartRelY   = dStartY - m_dv3RootBody.dY;
         double dStartRelZ   = dStartZ - m_dv3RootBody.dZ;
         double dStartLength = std::sqrt (dStartRelX * dStartRelX + dStartRelY * dStartRelY + dStartRelZ * dStartRelZ);
         double dNormalX     = (dStartLength > 0.0) ? dStartRelX / dStartLength : 0.0;
         double dNormalY     = (dStartLength > 0.0) ? dStartRelY / dStartLength : 0.0;
         double dNormalZ     = (dStartLength > 0.0) ? dStartRelZ / dStartLength : 0.0;

         double dStepX      = m_dv3Position.dX - dStartX;
         double dStepY      = m_dv3Position.dY - dStartY;
         double dStepZ      = m_dv3Position.dZ - dStartZ;
         double dStepLength = std::sqrt (dStepX * dStepX + dStepY * dStepY + dStepZ * dStepZ);

         double dRadialDot  = dStepX * dNormalX + dStepY * dNormalY + dStepZ * dNormalZ;
         double dTangentX   = dStepX - dRadialDot * dNormalX;
         double dTangentY   = dStepY - dRadialDot * dNormalY;
         double dTangentZ   = dStepZ - dRadialDot * dNormalZ;
         double dTangentLen = std::sqrt (dTangentX * dTangentX + dTangentY * dTangentY + dTangentZ * dTangentZ);

         if (dTangentLen > 1e-9)
         {
            double dBoost  = dStepLength / dTangentLen;
            m_dv3Position.dX = dStartX + dTangentX * dBoost;
            m_dv3Position.dY = dStartY + dTangentY * dBoost;
            m_dv3Position.dZ = dStartZ + dTangentZ * dBoost;
         }
         else
         {
            m_dv3Position.dX = dStartX;
            m_dv3Position.dY = dStartY;
            m_dv3Position.dZ = dStartZ;
         }

         double dRelX      = m_dv3Position.dX - m_dv3RootBody.dX;
         double dRelY      = m_dv3Position.dY - m_dv3RootBody.dY;
         double dRelZ      = m_dv3Position.dZ - m_dv3RootBody.dZ;
         double dLengthNow = std::sqrt (dRelX * dRelX + dRelY * dRelY + dRelZ * dRelZ);
         double dPinRadius = Ellipsoid_Radius (dRelX, dRelY, dRelZ, m_adRootSurfaceSemi, m_adRootSurfaceOrient);
         if (dPinRadius <= 0.0)
            dPinRadius = dSurfaceEllip;
         if (dLengthNow > 0.0)
         {
            double dPin    = dPinRadius / dLengthNow;
            m_dv3Position.dX = m_dv3RootBody.dX + dRelX * dPin;
            m_dv3Position.dY = m_dv3RootBody.dY + dRelY * dPin;
            m_dv3Position.dZ = m_dv3RootBody.dZ + dRelZ * dPin;
         }
      }
   }

   // Hand the final world-axis look basis to the compositor (it builds the camera
   // from these, not from yaw/pitch, so the rendered view matches the movement frame).
   m_dv3LookForward = dv3Fwd;
   m_dv3LookUp      = dv3Up;

   // TEMPORARY -- report the ACTUAL motion: real eye displacement this frame over
   // frame time (captures move-scale, diagonal normalisation, scroll and the surface
   // clamp), paired with the CURRENT post-move altitude. Remove when settled.
   double dNowX       = m_dv3Position.dX - m_dv3RootBody.dX;
   double dNowY       = m_dv3Position.dY - m_dv3RootBody.dY;
   double dNowZ       = m_dv3Position.dZ - m_dv3RootBody.dZ;
   double dEyeDistNow = std::sqrt (dNowX * dNowX + dNowY * dNowY + dNowZ * dNowZ);
   double dMovedX     = m_dv3Position.dX - dStartX;
   double dMovedY     = m_dv3Position.dY - dStartY;
   double dMovedZ     = m_dv3Position.dZ - dStartZ;
   double dMovedDist  = std::sqrt (dMovedX * dMovedX + dMovedY * dMovedY + dMovedZ * dMovedZ);

   // alt-planet = above the ATMOSPHERE sphere (planet object's radius); alt-surface
   // = above the surface ellipsoid along this ray. Both are measured from the
   // body's centre (m_dv3RootBody).
   double dSurfaceNow = Ellipsoid_Radius (dNowX, dNowY, dNowZ, m_adRootSurfaceSemi, m_adRootSurfaceOrient);
   if (dSurfaceNow <= 0.0)
      dSurfaceNow = m_dRootSurfaceRadius;
   m_dDiag_SpeedMps   = (dDeltaSeconds > 0.0f) ? dMovedDist / static_cast<double> (dDeltaSeconds) : 0.0;
   m_dDiag_AltPlanet  = dEyeDistNow - m_dRootRadius;
   m_dDiag_AltSurface = dEyeDistNow - dSurfaceNow;
   m_dDiag_RootDist   = dEyeDistNow;
   m_bDiag_Moving   = (bKeyA  ||  bKeyS  ||  bKeyD  ||  bKeyW  ||  bKeySpace  ||  bKeyCtrl  ||  dScrollY != 0.0f);
}

void VIEWPORT::VIEW::Move (float dStrafe, float dForward, float dUp, float dLookX, float dLookY,
                           float dMoveScale, float dDeltaSeconds)
{
   float dFwdX = dLookX;
   float dFwdY = dLookY;
   float dLook = std::sqrt (dFwdX * dFwdX + dFwdY * dFwdY);
   if (dLook > 1e-4f)
   {
      dFwdX /= dLook;
      dFwdY /= dLook;
   }
   else
   {
      dFwdX = -std::cos (m_dTheta);
      dFwdY = -std::sin (m_dTheta);
   }

   float dRightX =  dFwdY;
   float dRightY = -dFwdX;
   float dMoveX = dFwdX * dForward + dRightX * dStrafe;
   float dMoveY = dFwdY * dForward + dRightY * dStrafe;
   float dMoveZ = dUp;
   float dMag = std::sqrt (dMoveX * dMoveX + dMoveY * dMoveY + dMoveZ * dMoveZ);
   if (dMag > 1.0f)
   {
      dMoveX /= dMag;
      dMoveY /= dMag;
      dMoveZ /= dMag;
      dMag = 1.0f;
   }

   if (dMag > 1e-4f)
   {
      double dDist = m_dv3Position.Length ();
      if (dDist < 1e-9)
         dDist = 1.0;
      float dStep = static_cast<float> (dDist) * KEY_PAN_FRACTION * dMoveScale * dDeltaSeconds * KEY_PAN_REFERENCE_HZ;
      m_dp3Root.dX += static_cast<double> (dMoveX * dStep);
      m_dp3Root.dY += static_cast<double> (dMoveY * dStep);
      m_dp3Root.dZ += static_cast<double> (dMoveZ * dStep);
   }
}

void VIEWPORT::VIEW::Yaw (float dRadians)
{
   if (std::fabs (dRadians) > 1e-6f)
      m_dTheta -= dRadians;
}
