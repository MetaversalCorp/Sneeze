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

#ifndef SNEEZE_VIEWPORT_H
#define SNEEZE_VIEWPORT_H

// REMOVE THIS -- temporary digit-key Notify (VIEWPORT method 60).
#ifndef TEMPORARY_DIGIT_KEYS
#define TEMPORARY_DIGIT_KEYS
#endif

namespace SNEEZE
{
   class VIEWPORT
   {
   public:
      class RENDERER;

      // Persistent compositor state -- defined in the engine-private viewport
      // header. It describes the SCENE and camera VIEW, both of which outlive the
      // transient JOB_COMPOSITOR (destroyed on viewport Deactivate, recreated on
      // Activate). Holding it here, not on the job, keeps a tab switch from
      // resetting it. See CompositorState ().
      struct COMPOSITOR_STATE;

   public:

      // --- Camera orbit state ---

      class VIEW
      {
      public:
         float m_dTheta    = 0.3f;
         float m_dPhi      = 0.4f;
         float m_dDistance = 5.0f;
         RMAP::MAP::MAP_OBJECT::VEC3  m_vTarget   = { 0.0, 0.0, 0.0 };

         // dMoveScale is the host-supplied WASD travel multiplier (1.0 = default).
         // The application owns the user preference; the engine just applies it on
         // top of the distance-relative KEY_PAN_FRACTION step.
         // dDeltaSeconds is the elapsed time since the last compositor camera update;
         // movement is scaled to a 60 Hz reference so refresh rate does not change speed.
         void Update (int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight,
                      bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW,
                      bool bKeySpace, bool bKeyCtrl, float dMoveScale, float dDeltaSeconds);
      };

      // --- Camera absolute world pose ---
      //
      // The long-term camera model: an absolute world position (metres) plus an
      // orientation quaternion (x, y, z, w). The orbit VIEW above is a temporary
      // interaction stop-gap; the compositor seeds it from this pose on change.

      struct CAMERA
      {
         double aPosition[3] = { 0.0, 0.0, 0.0 };
         double aRotation[4] = { 0.0, 0.0, 0.0, 1.0 };
      };

      // --- Per-frame input state ---

      struct INPUT
      {
         int   nMouseDX    = 0;
         int   nMouseDY    = 0;
         float dScrollY    = 0.0f;
         bool  bMouseLeft  = false;
         bool  bMouseRight = false;

         bool  bKeySpace   = false;
         bool  bKeyPlus    = false;
         bool  bKeyMinus   = false;
         bool  bKeyA       = false;
         bool  bKeyS       = false;
         bool  bKeyD       = false;
         bool  bKeyW       = false;
         bool  bKeyCtrl    = false;

         // Host-supplied WASD travel multiplier (application-owned preference).
         // A level, not a delta -- it persists across Input_Consume().
         float dMoveScale  = 1.0f;

#ifdef TEMPORARY_DIGIT_KEYS
         // Rising-edge digit presses (bits 0..9). Consumed like mouse deltas.
         // Digit codes notified to a fabric are 0..9, not ASCII '0'..'9'.
         unsigned nDigits  = 0;

         // Rising-edge bare keys, consumed like mouse deltas. Letters are
         // ASCII uppercase ('A'..'Z'). Other keys are the unshifted ASCII
         // character (space is 32, enter 13, escape 27). Codes 0..9 are
         // digits only and are never queued here. Tab and backspace are
         // not forwarded.
         int      nKeyEdges = 0;
         unsigned aKeyEdge[8] = {};
#endif

         // One pointer ray in world metres, plus button edges since the last
         // consume. Origin and direction stay until the next Input_Ray.
         double aRayOrigin[3]    = {};
         double aRayDirection[3] = {};
         bool   bRay              = false;
         bool   bRayDown          = false;
         bool   bRayUp            = false;
      };

      // Phase for Input_Ray. Down and up are edges; move is a position sample.
      enum eRAY
      {
         kRAY_MOVE = 0,
         kRAY_DOWN = 1,
         kRAY_UP   = 2,
      };

      // ------------------------------------------------------------------------

      explicit VIEWPORT (CONTEXT* pContext);
      ~VIEWPORT ();

      bool Initialize ();
      bool Renderer_Initialize ();
      void Renderer_Shutdown ();

      void Activate (IVIEWPORT* pHost);
      void Deactivate ();

      ENGINE*              Engine   () const;
      CONTEXT*             Context  () const;
      IVIEWPORT*           Host     () const;
      SCENE*               Scene    () const;
      bool                 IsActive () const;

      // --- Input (called by application) ---

      void  Input_Mouse   (int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight);
      void  Input_Key     (bool bKeySpace, bool bKeyPlus, bool bKeyMinus,
                           bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyCtrl);
#ifdef TEMPORARY_DIGIT_KEYS
      void  Input_Digit   (unsigned nDigits);
      void  Input_KeyEdge (unsigned nCode);
#endif
      void  Input_MoveScale (float dScale);

      // Queue a pointer ray. Origin and direction are world metres (the scene
      // graph, before the per-frame render scale). The compositor intersects
      // it with panel quads and, on a click, notifies that panel's fabric.
      void  Input_Ray (double dOx, double dOy, double dOz, double dDx, double dDy, double dDz, int ePhase);

      // World-metre ray through a viewport pixel, from the camera basis the
      // compositor published last frame. False until that basis exists.
      bool  Ray_From_Pointer (int nX, int nY, double& dOx, double& dOy, double& dOz, double& dDx, double& dDy, double& dDz);

      // Compositor publishes the camera so Ray_From_Pointer can build a ray
      // that matches the picture on screen. Eye is metres; the three axes are
      // unit vectors in that same space.
      void  Pointer_Basis (double dEyeX, double dEyeY, double dEyeZ,
                           double dFwdX, double dFwdY, double dFwdZ,
                           double dRightX, double dRightY, double dRightZ,
                           double dUpX, double dUpY, double dUpZ,
                           double dTanHalf, double dAspect, int nWidth, int nHeight);

      // A press that landed on a panel holds the pointer until release, so
      // the orbit camera does not also turn. Compositor thread only.
      bool  Ray_Captured () const;
      void  Ray_Captured (bool bCaptured);
      uint64_t Ray_Panel () const;
      void  Ray_Panel (uint64_t qwObjectIx);

      INPUT Input_Consume ();

      // --- Framebuffer ---

      void            FrameBuffer_Write   (const uint32_t* pPixels, int nWidth, int nHeight);
      const uint32_t* FrameBuffer_Capture (int& nWidth, int& nHeight);
      void            FrameBuffer_Release ();

      // --- Dimensions ---

      void Size   (int& nWidth, int& nHeight);
      void Resize (int  nWidth, int  nHeight);

      // --- Camera ---

      VIEW& View ();

      // Persistent per-view compositor state: the scene-swap detector, the
      // previous frame's render scale, the camera-held latch, and the learned
      // per-node extents. Lives on the viewport (via Impl) so a detach/reattach
      // -- which destroys and recreates the JOB_COMPOSITOR -- does not reset it.
      COMPOSITOR_STATE& CompositorState ();

      // Absolute world pose. Setting it (any thread) makes the pose "active": the
      // compositor re-seeds the orbit VIEW from it every frame while the fabric
      // leaves bounds dynamic (so it self-corrects while the scene streams in),
      // and once when the fabric holds them, until the user interacts, which
      // deactivates it.
      void   Camera            (const CAMERA& Camera);
      CAMERA Camera            () const;
      bool   Camera_Active     (CAMERA& Camera) const;
      void   Camera_Deactivate ();

      // Eye in world metres and the quaternion that turns identity +X onto the
      // look direction. Uses the basis the compositor published last frame, so
      // this is where the picture is, including after the user orbits. Falls
      // back to the stored pose before that basis exists.
      void   Camera_Live       (double aPosition[3], double aRotation[4]) const;

      // Host-owned scene-ambient override (an application preference, e.g. the
      // Settings "Ambient Light" slider). Set from the host thread; the compositor
      // reads it every frame and, when set, replaces the scene ambient's intensity
      // with this value (keeping the fabric-authored colour) before pushing to the
      // renderer. Re-asserted each frame, so the compositor's per-frame lighting
      // push cannot stomp it. fIntensity is clamped to [0, 1].
      void   Ambient          (float fIntensity);
      bool   Ambient_Override (float& fIntensity) const;

      // Primary-fabric gate. The compositor makes no attempt to place or frame
      // the camera until the primary fabric has been resolved -- i.e. its
      // presentation block has been applied, whether or not it authored a camera
      // pose. Set once by SCENE when the primary MSF loads; read every frame.
      void   Primary_Resolved     ();
      bool   IsPrimaryResolved    () const;

      // --- Renderer ---

      RENDERER* Renderer () const;

      // --- Scene invalidation (set from any thread, consumed by compositor) ---

      void Scene_Invalidate         ();
      bool Scene_Invalidate_Consume ();

      // A node just published a glTF/VRM. Set from the fetch thread; the
      // compositor consumes it so the first frame of a new model skips pose
      // (rest palettes) while unique geometry is still streaming onto the GPU.
      void Mesh_Notify         ();
      bool Mesh_Notify_Consume ();

      // --- Frame timing (written by compositor, per-viewport) ---

      enum eACCUMULATE
      {
         kACCUMULATE_INPUT,
         kACCUMULATE_SCENE,
         kACCUMULATE_SUBMIT,
         kACCUMULATE_RENDER,
         kACCUMULATE_PUBLISH,
      };

      void Accumulate  (eACCUMULATE eType, std::chrono::steady_clock::time_point tpStart);
      void Accumulate  (eACCUMULATE eType, double dSeconds);
      void Diagnostics (bool bPresented);

      std::chrono::steady_clock::time_point     m_tpLastFrame;
      std::chrono::steady_clock::time_point     m_tpLastCameraUpdate;
      int64_t                                   m_tmNow;

      int    m_nFrameCount;
      int    m_nPresentCount;
      double m_dFpsAccum;
      double m_dAccumInput;
      double m_dAccumScene;
      double m_dAccumSubmit;
      double m_dAccumRender;
      double m_dAccumPublish;

   private:
      class Impl;
      Impl* m_pImpl;
   };
}
#endif // SNEEZE_VIEWPORT_H
