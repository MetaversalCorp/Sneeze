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

#include <atomic>
#include <cmath>

using namespace SNEEZE;

static constexpr float MOUSE_SENSITIVITY = 0.002f;
static constexpr float SCROLL_FACTOR = 1.05f;
static constexpr float MIN_DISTANCE = 0.001f;
static constexpr float MAX_DISTANCE = 1e14f;
static constexpr float PI_F = 3.14159265358979f;
static constexpr float KEY_PAN_FRACTION = 0.02f;   // fraction of orbit distance per held frame at 60 Hz
static constexpr float KEY_PAN_REFERENCE_HZ = 60.0f;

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
               if (pNativeWindow)
                  pRenderer->SetNativeWindow (pNativeWindow);
   
               if (pRenderer->Initialize (m_nWidth, m_nHeight))
               {
                  m_pRenderer = pRenderer;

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
         delete m_pRenderer;
         m_pRenderer = nullptr;
      }
   }

   // ---------------------------------------------------------------------------
   // Input
   // ---------------------------------------------------------------------------

   void Input_Mouse (int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight)
   {
      std::lock_guard<std::mutex> guard (m_mxInput);

      m_Input.nMouseDX += nDX;
      m_Input.nMouseDY += nDY;
      m_Input.dScrollY += dScrollY;
      m_Input.bMouseLeft = bMouseLeft;
      m_Input.bMouseRight = bMouseRight;
   }

   void Input_Key (bool bKeySpace, bool bKeyPlus, bool bKeyMinus,
                   bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyCtrl)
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

      if (m_Basis.bValid  &&  m_Basis.nWidth > 0  &&  m_Basis.nHeight > 0)
      {
         double dNdcX = ((static_cast<double> (nX) + 0.5) / static_cast<double> (m_Basis.nWidth)) * 2.0 - 1.0;
         double dNdcY = 1.0 - ((static_cast<double> (nY) + 0.5) / static_cast<double> (m_Basis.nHeight)) * 2.0;
         double dSx   = dNdcX * m_Basis.dTanHalf * m_Basis.dAspect;
         double dSy   = dNdcY * m_Basis.dTanHalf;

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

   // Host-owned scene-ambient override (set from the host thread, read by the
   // compositor). m_fAmbient is only meaningful once m_bAmbient_Set is true;
   // the default below is a placeholder, overwritten on the first host push.
   std::mutex              m_mxAmbient;
   float                   m_fAmbient     = 0.2f;
   bool                    m_bAmbient_Set = false;

   // Set once the primary fabric's presentation block has been applied (with or
   // without an authored camera). Gates all camera placement in the compositor.
   std::atomic<bool>       m_bPrimary_Resolved { false };
};


// ===========================================================================
// VIEWPORT
// ===========================================================================

VIEWPORT::VIEWPORT (CONTEXT* pContext) :
   m_pImpl         (new Impl (this, pContext)),
   m_tmNow         (0),
   m_nFrameCount   (0),
   m_nPresentCount (0),
   m_dFpsAccum     (0.0),
   m_dAccumInput   (0.0),
   m_dAccumScene   (0.0),
   m_dAccumSubmit  (0.0),
   m_dAccumRender  (0.0),
   m_dAccumPublish (0.0)
{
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

void VIEWPORT::Ambient (float fIntensity)
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxAmbient);

   m_pImpl->m_fAmbient     = std::clamp (fIntensity, 0.0f, 1.0f);
   m_pImpl->m_bAmbient_Set = true;
}

bool VIEWPORT::Ambient_Override (float& fIntensity) const
{
   std::lock_guard<std::mutex> guard (m_pImpl->m_mxAmbient);

   if (m_pImpl->m_bAmbient_Set)
      fIntensity = m_pImpl->m_fAmbient;

   return m_pImpl->m_bAmbient_Set;
}

void VIEWPORT::Primary_Resolved ()
{
   m_pImpl->m_bPrimary_Resolved.store (true, std::memory_order_release);
}

bool VIEWPORT::IsPrimaryResolved () const
{
   return m_pImpl->m_bPrimary_Resolved.load (std::memory_order_acquire);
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

void VIEWPORT::Input_Mouse (int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight)
{
   m_pImpl->Input_Mouse (nDX, nDY, dScrollY, bMouseLeft, bMouseRight);
}

void VIEWPORT::Input_Key (bool bKeySpace, bool bKeyPlus, bool bKeyMinus,
                          bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyCtrl)
{
   m_pImpl->Input_Key (bKeySpace, bKeyPlus, bKeyMinus, bKeyA, bKeyS, bKeyD, bKeyW, bKeyCtrl);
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
// VIEW (camera orbit)
// ---------------------------------------------------------------------------

void VIEWPORT::VIEW::Update (int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight,
                             bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW,
                             bool bKeySpace, bool bKeyCtrl, float dMoveScale, float dDeltaSeconds)
{
   if (bMouseLeft)
   {
      // First-person look: hold the eye fixed and swing the view direction, so
      // the target orbits the eye (not the eye orbiting the target). Mouse-left
      // looks left, mouse-right looks right; a full sweep returns to the start.
      float dCosPhi = std::cos (m_dPhi);
      RMAP::MAP::MAP_OBJECT::VEC3  vEye;
      vEye.dX = m_vTarget.dX + m_dDistance * dCosPhi * std::cos (m_dTheta);
      vEye.dY = m_vTarget.dY + m_dDistance * dCosPhi * std::sin (m_dTheta);
      vEye.dZ = m_vTarget.dZ + m_dDistance * std::sin (m_dPhi);

      m_dTheta -= nDX * MOUSE_SENSITIVITY;
      m_dPhi   += nDY * MOUSE_SENSITIVITY;
      m_dPhi = std::max (-PI_F * 0.49f, std::min (PI_F * 0.49f, m_dPhi));

      dCosPhi = std::cos (m_dPhi);
      m_vTarget.dX = vEye.dX - m_dDistance * dCosPhi * std::cos (m_dTheta);
      m_vTarget.dY = vEye.dY - m_dDistance * dCosPhi * std::sin (m_dTheta);
      m_vTarget.dZ = vEye.dZ - m_dDistance * std::sin (m_dPhi);
   }

   if (dScrollY != 0.0f)
   {
      float dFactor = (dScrollY > 0.0f) ? (1.0f / SCROLL_FACTOR) : SCROLL_FACTOR;
      m_dDistance *= dFactor;
      m_dDistance = std::max (MIN_DISTANCE, std::min (MAX_DISTANCE, m_dDistance));
   }

   // WASD pans the orbit target on the XY ground plane, relative to camera
   // facing (azimuth). Space / Ctrl move along +Z / -Z. Speed scales with
   // orbit distance.
   if (bKeyA  ||  bKeyS  ||  bKeyD  ||  bKeyW  ||  bKeySpace  ||  bKeyCtrl)
   {
      float dCos = std::cos (m_dTheta);
      float dSin = std::sin (m_dTheta);
      float dFwdX = -dCos;
      float dFwdY = -dSin;
      float dRightX = -dSin;
      float dRightY =  dCos;
      float dStep = m_dDistance * KEY_PAN_FRACTION * dMoveScale * dDeltaSeconds * KEY_PAN_REFERENCE_HZ;
      float dMoveX = 0.0f;
      float dMoveY = 0.0f;
      float dMoveZ = 0.0f;

      if (bKeyW)     { dMoveX += dFwdX;   dMoveY += dFwdY; }
      if (bKeyS)     { dMoveX -= dFwdX;   dMoveY -= dFwdY; }
      if (bKeyD)     { dMoveX += dRightX; dMoveY += dRightY; }
      if (bKeyA)     { dMoveX -= dRightX; dMoveY -= dRightY; }
      if (bKeySpace) { dMoveZ += 1.0f; }
      if (bKeyCtrl)  { dMoveZ -= 1.0f; }

      float dLen = std::sqrt (dMoveX * dMoveX + dMoveY * dMoveY + dMoveZ * dMoveZ);
      if (dLen > 1e-6f)
      {
         m_vTarget.dX += static_cast<double> (dMoveX / dLen * dStep);
         m_vTarget.dY += static_cast<double> (dMoveY / dLen * dStep);
         m_vTarget.dZ += static_cast<double> (dMoveZ / dLen * dStep);
      }
   }
}
