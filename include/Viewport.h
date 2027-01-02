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
   class HUD;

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

      // --- Camera free-fly state ---

      class VIEW
      {
      public:
         // Free-fly camera state, all relative to Root (the node the eye rides
         // with -- inside a body's bound, the node that says which way is up
         // there; otherwise the star, planet or moon that looks largest from
         // the eye):
         //   m_dv3Position  the eye offset from Root's origin, in WORLD axes
         //                (metres). The compositor re-roots as the eye moves,
         //                so the eye travels with its body while it orbits.
         //   m_dm33Frame  the up frame, in WORLD axes: unit columns X, Y and Z
         //                (Z is up). The compositor sets it each frame from the
         //                regions holding the eye, turning it across the zone
         //                just inside each region's bound (see "Which way is
         //                up" in Control.md). Identity until then.
         //   m_dTheta     yaw (azimuth about the frame's +Z); m_dPhi pitch from
         //                its XY plane. The view has no roll, so the horizon
         //                never tips. The look direction derives from these; the
         //                eye never derives from a pivot + distance.
         float              m_dTheta      = 0.3f;
         float              m_dPhi        = 0.4f;
         ECLIPS3::DVECTOR3  m_dv3Position = { 0.0, 0.0, 0.0 };
         ECLIPS3::DMATRIX33 m_dm33Frame   = { { 1.0, 0.0, 0.0,  0.0, 1.0, 0.0,  0.0, 0.0, 1.0, } };

         // Root: the compositor's identity key for the root node (0 = none;
         // m_dv3Position is then relative to m_dp3Root as it last stood), and the
         // root's origin in world metres as of the last frame. The eye in
         // world metres is m_dp3Root + m_dv3Position.
         uint64_t                     m_qwRoot  = 0;
         ECLIPS3::DPOINT3             m_dp3Root = { 0.0, 0.0, 0.0 };

         // The centre of Root's body as an offset from Root's origin (WORLD
         // axes, metres): the body Root is or belongs to (a terrestrial
         // object's or a surface's). The surface floor and the speed measure
         // from it. Zero when Root is a body or belongs to none.
         ECLIPS3::DVECTOR3 m_dv3RootBody = { 0.0, 0.0, 0.0 };

         // The view key of that body's node (0 when Root has none), so the
         // altitude can tell which drawn sphere is the body the eye is over.
         uint64_t          m_qwRootBody  = 0;

         // The distance (real metres) from the eye to the centre of Root's
         // body (see m_dv3RootBody). -1 = not yet measured.
         double m_dRootDistance = -1.0;

         // Navigation speed governor: the eye's height (metres) above the
         // nearest surface of any star, planet or moon the last frame walked, or
         // above the bounding sphere of any celestial node whose contents have
         // not streamed in, never more than its height above the root's surface.
         // WASD travel and the wheel step scale with THIS, so approaching any
         // body slows the eye whatever it is anchored to and before the body
         // has loaded, and a change of root leaves the speed alone. -1 = not yet
         // measured (fall back to the height above the root's surface).
         double m_dAltitude = -1.0;

         // The root body's SURFACE radius (metres) -- its drawn sphere. 0 = no
         // root body, or one not drawn as a sphere. This is the sphere of the
         // equatorial radius, used only where the ellipsoid below is missing;
         // the hard floor and the travel speed measure from the ellipsoid.
         // Measured from the body's centre (m_dv3RootBody), which is not Root's
         // origin when Root is a terrestrial object (whose origin can sit more
         // than 100 km below the surface) or another body's node.
         double m_dRootSurfaceRadius = 0.0;

         // The surface ellipsoid in the surface node's local frame (metres,
         // centred on the body), and that frame's axes in world (each column a
         // unit local axis). The hard floor stops on this ellipsoid, along the
         // ray from the body centre through the eye. Zero radii leave the floor
         // off.
         ECLIPS3::DELLIPSOID6 m_de6RootSurface  = { { 0.0, 0.0, 0.0, }, { 0.0, 0.0, 0.0, } };
         ECLIPS3::DMATRIX33   m_dm33RootSurface = { { 1.0, 0.0, 0.0,  0.0, 1.0, 0.0,  0.0, 0.0, 1.0, } };

         // Final look basis in WORLD axes, recomputed every Update from yaw,
         // pitch and the up frame. The compositor builds the camera from THESE
         // (not from yaw/pitch) so the view and WASD share one frame.
         ECLIPS3::DVECTOR3 m_dv3LookForward = { 0.0, 0.0, -1.0 };
         ECLIPS3::DVECTOR3 m_dv3LookUp      = { 0.0, 0.0,  1.0 };

         // How long the eye travelled this frame, in seconds, set by Update:
         // the frame's time while a key moves it, plus a steady wheel spin's
         // time for each notch (NAV_TURBO_NOTCHES a second). 0 while it is
         // still. The compositor turns up only while the eye travels.
         double m_dTravelSeconds = 0.0;

         // TEMPORARY movement diagnostics -- set each Update, published by the
         // compositor in MOVEMENT. Remove when settled.
         double m_dDiag_SpeedMps       = 0.0;   // the eye's measured speed this frame (m/s)
         double m_dDiag_SpeedMps_Key   = 0.0;   // the speed the keys travel at (m/s)
         double m_dDiag_SpeedMps_Shift = 0.0;   // the speed the keys travel at with Shift (m/s)
         double m_dDiag_WheelStep      = 0.0;   // the distance one wheel notch glides (m)
         double m_dDiag_Altitude       = 0.0;   // the altitude those are paced by (m)

         // dMoveScale is the host-supplied WASD travel multiplier (1.0 = default).
         // The application owns the user preference; the engine just applies it on
         // top of the altitude-relative travel speed.
         // dDeltaSeconds is the elapsed time since the last compositor camera update;
         // key travel is a speed (metres per second), so refresh rate does not change it.
         // dPointerX / dPointerY are the pointer's offset from the view centre
         // (see INPUT); the wheel glides along the ray through it. The arrow
         // keys turn the head. bKeyShift is turbo: the keys travel as fast as a
         // steady spin of the wheel, and the arrows turn faster.
         void Update (int nDX, int nDY, float dScrollY, double dPointerX, double dPointerY, bool bMouseLeft, bool bMouseRight,
                      bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyQ, bool bKeyE,
                      bool bKeyLeft, bool bKeyRight, bool bKeyUp, bool bKeyDown, bool bKeyShift, float dMoveScale, float dDeltaSeconds);

         // Sets the up frame (see m_dm33Frame). bKeepLook keeps the look
         // pointing where it was in the world; otherwise the look turns by the
         // shortest arc that carries the old up onto the new, as a body
         // standing on the ground tilts with it. Either way yaw and pitch are
         // re-derived in the new frame, pitch held short of the poles.
         void Frame (const ECLIPS3::DMATRIX33& dm33Frame, bool bKeepLook);

         // The look direction in WORLD axes, from yaw, pitch and the up frame.
         ECLIPS3::DVECTOR3 Forward () const;
      };

      // --- Camera absolute world pose ---
      //
      // The long-term camera model: an absolute world position (metres) plus an
      // orientation quaternion (x, y, z, w). The compositor seeds the free-fly
      // VIEW above from this pose on change.

      struct CAMERA
      {
         ECLIPS3::DPOINT3 dp3Position = { 0.0, 0.0, 0.0, };
         ECLIPS3::DQUAT4  dq4Rotation = { 0.0, 0.0, 0.0, 1.0, };
      };

      // --- TEMPORARY movement diagnostic snapshot ---
      //
      // The altitude travel is paced by, the speeds and wheel step it gives,
      // the eye's measured speed and the move scale applied that frame,
      // published by the compositor so a host can read them from its own
      // thread. Remove with the m_dDiag_ fields.

      struct MOVEMENT
      {
         double dAltitude       = 0.0;   // m, distance from the movement anchor's surface or bound
         double dMoveScale      = 1.0;
         double dSpeedMps_Key   = 0.0;   // m/s, the keys
         double dSpeedMps_Shift = 0.0;   // m/s, the keys with Shift
         double dWheelStep      = 0.0;   // m, one wheel notch
         double dSpeedMps       = 0.0;   // m/s, measured; 0 when still
      };

      // --- TEMPORARY position diagnostic snapshot ---
      //
      // The four nodes the view works from (often one and the same), the
      // eye's latitude / longitude / altitude and facing on Root's body, the
      // eye and the camera's turn in the surface's and in the up node's axes
      // (what a map service places an avatar by), the eye and look direction
      // in world and in Root's axes, and whether movement is halted and which
      // way is up, published by the compositor so a host can read them from
      // its own thread. Remove with MOVEMENT.

      struct ANCHOR
      {
         bool        bValid     = false;   // false when there is no such node
         std::string sName;
         std::string sClass;
         std::string sType;
         uint64_t    qwObjectIx = 0;
         double      dDistance  = -1.0;    // m, eye to the node's origin; -1 when the node is not in this frame's walk
      };

      struct POSITION
      {
         ANCHOR            Anchor_Up;                  // the node whose +Z is up where the eye is
         ANCHOR            Anchor_Camera;              // Root, the node the eye rides with
         ANCHOR            Anchor_Movement;            // the surface or bound whose distance sets the travel speed and wheel step
         ANCHOR            Anchor_Location;            // the surface of Root's body, which the values below are measured on, else that body; only when Root is a planet, moon, debris or satellite body, or anything under a body

         bool              bLatLon              = false; // false without a location or when Root's body has no surface
         double            dLatitude            = 0.0;   // radians, geodetic on the surface ellipsoid
         double            dLongitude           = 0.0;   // radians, east of the body's +X
         double            dAltitude            = 0.0;   // m, above the surface along its normal
         double            dSurfaceRadius       = 0.0;   // m, from the body's centre to the surface ellipsoid at that latitude and longitude
         double            dPitch               = 0.0;   // radians, the look above (+) or below (-) the horizontal there
         bool              bHeading             = false; // false when looking straight up or down, or at a pole
         double            dHeading             = 0.0;   // radians, 0 to 2 pi from north (toward the body's +Z pole) through east

         bool              bEye_Location        = false;                    // false when Anchor_Location is not a surface
         ECLIPS3::DVECTOR3 dv3Eye_Location      = { 0.0, 0.0, 0.0 };        // m, from the surface's origin (the body's centre) in its own axes
         ECLIPS3::DQUAT4   dq4Rotation_Location = { 0.0, 0.0, 0.0, 1.0, };  // the camera's turn in the surface's axes
         ECLIPS3::DVECTOR3 dv3Eye_Up            = { 0.0, 0.0, 0.0 };        // m, from Anchor_Up's origin in its own axes; zero without Anchor_Up
         ECLIPS3::DQUAT4   dq4Rotation_Up       = { 0.0, 0.0, 0.0, 1.0, };  // the camera's turn in Anchor_Up's axes

         ECLIPS3::DPOINT3  dp3Eye               = { 0.0, 0.0, 0.0 };        // m, world
         ECLIPS3::DVECTOR3 dv3Forward           = { 1.0, 0.0, 0.0 };        // unit look direction, world axes
         ECLIPS3::DQUAT4   dq4Rotation          = { 0.0, 0.0, 0.0, 1.0, };  // the camera's turn from unrotated (+X forward, +Z top), world axes
         ECLIPS3::DVECTOR3 dv3Eye_Local         = { 0.0, 0.0, 0.0 };        // m, from Root's origin in Root's own axes
         ECLIPS3::DVECTOR3 dv3Forward_Local     = { 1.0, 0.0, 0.0 };        // look direction in Root's axes
         ECLIPS3::DQUAT4   dq4Rotation_Local    = { 0.0, 0.0, 0.0, 1.0, };  // the camera's turn in Root's axes

         ECLIPS3::DVECTOR3 dv3Up                = { 0.0, 0.0, 1.0 };        // the up frame's +Z, world axes
         ECLIPS3::DVECTOR3 dv3Up_Local          = { 0.0, 0.0, 1.0 };        // the up frame's +Z in Root's axes
      };

      // --- TEMPORARY rendering diagnostic snapshot ---
      //
      // Published once a second so a host can read it from its own thread:
      // the rates, the frame's size and what it submitted, and the average
      // time per frame of the whole tick and of each stage. Window_Last holds
      // the last second (rates and times over it, size and counts the last
      // frame's); Window_Trend the last 10 seconds (RENDERING_TREND_S; rates
      // over them, size, counts and times averaged per frame). Remove with
      // MOVEMENT.

      struct RENDERING_WINDOW
      {
         double dDisplayHz    = 0.0;   // frames presented per second
         double dCompositorHz = 0.0;   // frames composed per second
         double dWidth        = 0.0;   // px
         double dHeight       = 0.0;   // px
         double dSphere       = 0.0;   // submitted
         double dCurve        = 0.0;   // submitted
         double dMesh         = 0.0;   // submitted
         double dTick         = 0.0;   // ms, from one frame to the next
         double dInput        = 0.0;   // ms, input, movement and the camera
         double dScene        = 0.0;   // ms, the scene walk and build
         double dSubmit       = 0.0;   // ms, the renderer updating its ANARI scene
         double dRender       = 0.0;   // ms, ANARI rendering the frame
         double dGpu          = 0.0;   // ms, the GPU drawing the frame (0 when the renderer does not report it)
         double dPublish      = 0.0;   // ms, copying the frame out to the host
      };

      struct RENDERING
      {
         RENDERING_WINDOW Window_Last;
         RENDERING_WINDOW Window_Trend;
      };

      // --- Per-frame input state ---

      struct INPUT
      {
         int   nMouseDX    = 0;
         int   nMouseDY    = 0;
         float dScrollY    = 0.0f;
         bool  bMouseLeft  = false;

         // The pointer's offset from the view centre along the camera's right
         // and up axes, per unit of forward (the tangent of its angle off the
         // centre). A level, not a delta. 0, 0 = the centre, until the
         // compositor has published its first camera basis.
         double dPointerX  = 0.0;
         double dPointerY  = 0.0;
         bool  bMouseRight = false;

         bool  bKeyPlus    = false;
         bool  bKeyMinus   = false;
         bool  bKeyA       = false;
         bool  bKeyS       = false;
         bool  bKeyD       = false;
         bool  bKeyW       = false;
         bool  bKeyQ       = false;
         bool  bKeyE       = false;
         bool  bKeyLeft    = false;
         bool  bKeyRight   = false;
         bool  bKeyUp      = false;
         bool  bKeyDown    = false;
         bool  bKeyShift   = false;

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
         ECLIPS3::DPOINT3  dp3RayOrigin    = { 0.0, 0.0, 0.0, };
         ECLIPS3::DVECTOR3 dv3RayDirection = { 0.0, 0.0, 0.0, };
         bool              bRay            = false;
         bool              bRayDown        = false;
         bool              bRayUp          = false;

         // The HUD took the pointer, so no panel in the scene is under it.
         // Comes after any ray queued before it.
         bool              bRayLeave       = false;

         // The pointer's viewport pixel. A level, not a delta.
         int               nPointerX       = 0;
         int               nPointerY       = 0;

         // For the panel in the scene whose field has the keyboard. bBlur is a
         // press on the HUD, which takes it away.
         std::vector<KEYSTROKE> aKeystroke;
         bool              bBlur           = false;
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

      // --- HUD ---
      //
      // What is drawn over the scene while ENGINE::CONFIG::bHud is on. The host
      // owns it, hands it over before Activate, and keeps it until the context
      // has closed. nullptr (the default) draws none.
      void                 Hud      (HUD* pHud);
      HUD*                 Hud      () const;

      // Where the renderer goes when this viewport is done with it, and where
      // one is looked for first. The host hands it over before Activate, as it
      // does the HUD. With none (the default) the viewport makes a renderer and
      // destroys it.
      void                 Desktop  (DESKTOP* pDesktop);

      // --- Input (called by application) ---

      // nX, nY: the pointer's viewport pixel (as for Ray_From_Pointer). The HUD
      // is asked first. While it takes the mouse the scene gets none of it, and
      // Ray_From_Pointer gives no ray.
      void  Input_Mouse   (int nX, int nY, int nDX, int nDY, float dScrollY, bool bMouseLeft, bool bMouseRight);
      void  Input_Key     (bool bKeyPlus, bool bKeyMinus, bool bKeyA, bool bKeyS, bool bKeyD, bool bKeyW, bool bKeyQ, bool bKeyE,
                           bool bKeyLeft, bool bKeyRight, bool bKeyUp, bool bKeyDown, bool bKeyShift);
#ifdef TEMPORARY_DIGIT_KEYS
      void  Input_Digit   (unsigned nDigits);
      void  Input_KeyEdge (unsigned nCode);
#endif
      void  Input_MoveScale (float dScale);

      // Typing, for a text field in the HUD or in a panel in the scene,
      // whichever has the focus. False when none has it, and the key is then
      // the host's to use for something else.
      bool    Input_Keystroke (const KEYSTROKE& Keystroke);

      // The field that has the focus. While there is one, the movement keys
      // belong to it and Input_Key must be given none. For one in the scene the
      // place is where it was pressed.
      FIELD   Field      () const;
      bool    IsKeyboard () const;

      // The shape the mouse cursor should have while it is over the viewport.
      eCURSOR Cursor     () const;

      // Queue a pointer ray in world metres, the frame the scene tree is
      // walked in. The compositor moves that ray onto the camera-relative
      // panel quads and, on a click, notifies that panel's fabric.
      void  Input_Ray (const ECLIPS3::DPOINT3& dp3Origin, const ECLIPS3::DVECTOR3& dv3Direction, int ePhase);

      // World-metre ray through a viewport pixel, from the camera basis the
      // compositor published last frame. False until that basis exists, and
      // while the HUD has the pointer.
      bool  Ray_From_Pointer (int nX, int nY, ECLIPS3::DPOINT3& dp3Origin, ECLIPS3::DVECTOR3& dv3Direction);

      // Compositor publishes the camera so Ray_From_Pointer can build a ray
      // that matches the picture on screen. Eye is metres; the three axes are
      // unit vectors in that same space.
      void  Pointer_Basis (const ECLIPS3::DPOINT3& dp3Eye, const ECLIPS3::DVECTOR3& dv3Forward, const ECLIPS3::DVECTOR3& dv3Right, const ECLIPS3::DVECTOR3& dv3Up, double dTanHalf, double dAspect, int nWidth, int nHeight);

      // A press that landed on a panel holds the pointer until release, so
      // the free-fly camera does not also turn. Compositor thread only.
      bool  Ray_Captured () const;
      void  Ray_Captured (bool bCaptured);
      uint64_t Ray_Panel () const;
      void  Ray_Panel (uint64_t qwObjectIx);

      // The panel whose field has the focus, 0 for none. Compositor thread only.
      uint64_t Field_Panel  () const;
      void     Field_Panel  (uint64_t qwObjectIx, const FIELD& Field);
      void     Cursor_Panel (eCURSOR eCursor);

      INPUT Input_Consume ();

      // --- Framebuffer ---

      void            FrameBuffer_Write   (const uint32_t* pPixels, int nWidth, int nHeight);
      const uint32_t* FrameBuffer_Capture (int& nWidth, int& nHeight);
      void            FrameBuffer_Release ();

      // --- Dimensions ---

      void Size   (int& nWidth, int& nHeight);
      void Resize (int  nWidth, int  nHeight);

      // Physical pixels per logical pixel on the display the view is shown on:
      // the OS display scale, 1 at 96 DPI. The host sets it; any thread.
      void  DisplayScale (float fDisplayScale);
      float DisplayScale () const;

      // --- Camera ---

      VIEW& View ();

      // Persistent per-view compositor state: the one-shot placement latch, the
      // scene-swap detector, the last frame's scene reach, and the learned
      // per-node extents. Lives on the viewport (via Impl) so a detach/reattach
      // -- which destroys and recreates the JOB_COMPOSITOR -- does not reset it
      // and re-place the camera on a tab switch.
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
      void   Camera_Live       (ECLIPS3::DPOINT3& dp3Position, ECLIPS3::DQUAT4& dq4Rotation) const;

      // TEMPORARY movement, position and rendering diagnostics (see MOVEMENT,
      // POSITION, RENDERING). The compositor sets the first two every frame
      // and Diagnostics the third once a second; any thread reads them.
      void      Movement        (const MOVEMENT& Movement);
      MOVEMENT  Movement        () const;
      void      Position        (const POSITION& Position);
      POSITION  Position        () const;
      void      Rendering       (const RENDERING& Rendering);
      RENDERING Rendering       () const;

      // --- Presentation (per tab) ---
      //
      // How this tab presents its scene. SCENE seeds every value from the
      // primary fabric each time it loads (Primary.Ambient, Primary.Camera,
      // Primary.Celestial); the host's Settings sliders read and write them
      // afterwards. Set from any thread; the compositor reads them every frame.
      //
      //   Ambient    scene-ambient intensity in [AMBIENT_MIN, AMBIENT_MAX]. The
      //              compositor maps AMBIENT_MAX to the brightest useful
      //              renderer ambient and keeps the fabric-authored colour.
      //   Zoom       magnification in [ZOOM_MIN, ZOOM_MAX]. At 1 the world looks
      //              the size the eye sees it: a logical pixel (see
      //              DisplayScale) covers the angle of a 1/96 inch pixel seen
      //              from 28 inches, the CSS reference pixel. Under 1 is a wider
      //              view, over 1 a narrower one.
      //   Spread     celestial distance multiplier in [SPREAD_MIN, SPREAD_MAX].
      //              The compositor scales each celestial system's position in
      //              its parent by a power of it that depends on the type.
      //   TimeScale  simulated seconds per real second. 0 freezes the clock and
      //              a negative value runs it backward. A change continues from
      //              the current simulated time, so the scene never jumps.
      //   TrailLength share of a full orbit each orbit trail covers, in
      //              [TRAIL_LENGTH_MIN, TRAIL_LENGTH_MAX]; 0 draws no trails.
      //
      // Compass, a compass in the scene, ahead of and below the eye, is the host's
      // alone: no fabric says, and it is off until the host turns it on.

      static constexpr float AMBIENT_MIN      = 0.0f;
      static constexpr float AMBIENT_MAX      = 1.0f;
      static constexpr float ZOOM_MIN         = 0.1f;
      static constexpr float ZOOM_MAX         = 10.0f;
      static constexpr float SPREAD_MIN       = 0.1f;
      static constexpr float SPREAD_MAX       = 1.0f;
      static constexpr float TRAIL_LENGTH_MIN = 0.0f;
      static constexpr float TRAIL_LENGTH_MAX = 1.0f;

      void    Ambient     (float fAmbient);
      float   Ambient     () const;
      void    Zoom        (float fZoom);
      float   Zoom        () const;
      void    Spread      (float fSpread);
      float   Spread      () const;
      void    TimeScale   (float fTimeScale);
      float   TimeScale   () const;
      void    TrailLength (float fTrailLength);
      float   TrailLength () const;
      void    Compass     (bool bCompass);
      bool    Compass     () const;

      // Simulation clock in ticks (1/64 s of TT since J2000.0). Time_Reset
      // sets it to the wall clock and Time (ttNow) to a given instant; Time ()
      // returns it, advanced since the last set or rate change by the elapsed
      // real time times TimeScale.
      void    Time_Reset ();
      void    Time       (int64_t ttNow);
      int64_t Time       () const;

      // UTC as ISO-8601 ("2027-01-01T00:00:00Z") to and from the clock's
      // ticks. Time_Parse takes an optional fraction of a second and needs the
      // trailing Z; it returns false, leaving ttTime alone, for anything else.
      // Time_Format writes whole seconds.
      static bool        Time_Parse  (const std::string& sTime, int64_t& ttTime);
      static std::string Time_Format (int64_t ttTime);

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
         kACCUMULATE_GPU,
         kACCUMULATE_PUBLISH,
      };

      void Accumulate  (eACCUMULATE eType, std::chrono::steady_clock::time_point tpStart);
      void Accumulate  (eACCUMULATE eType, double dSeconds);
      void Diagnostics (bool bPresented);

      std::chrono::steady_clock::time_point     m_tpLastFrame;
      std::chrono::steady_clock::time_point     m_tpLastCameraUpdate;
      int64_t                                   m_ttNow;

      int    m_nFrameCount;
      int    m_nPresentCount;
      double m_dFpsAccum;
      double m_dAccumInput;
      double m_dAccumScene;
      double m_dAccumSubmit;
      double m_dAccumRender;
      double m_dAccumGpu;
      double m_dAccumPublish;

   private:
      class Impl;
      Impl* m_pImpl;
   };

   // ------------------------------------------------------------------------
   // DESKTOP -- what a tab draws on: its window's surface, and the renderer made
   // for it, kept from one viewport to the next.
   //
   // A URL change closes the context, and its viewport with it. The renderer
   // comes here, lets go of the scene without drawing, and goes on to the next
   // context's viewport, so the window holds the last picture until that one
   // draws, and the HUD, which the renderer also holds, is in both.
   //
   // The host makes one for each tab and deletes it after the context has closed,
   // before the window, the HUD, and the engine.
   // ------------------------------------------------------------------------

   class DESKTOP
   {
   public:
      explicit DESKTOP (ENGINE* pEngine);
      ~DESKTOP ();

      // Destroy the renderer kept here, if one is. For a tab going out of sight,
      // or a window about to go away. Blocks until it is done.
      void Release ();

      // --- Compositor thread ---

      void                 Renderer_Keep     (VIEWPORT::RENDERER* pRenderer, void* pNativeWindow);
      VIEWPORT::RENDERER*  Renderer_Take     (void* pNativeWindow);    // nullptr: none is kept for that window
      void                 Renderer_Shutdown ();

   private:
      class Impl;
      Impl* m_pImpl;

      DESKTOP            (const DESKTOP&) = delete;
      DESKTOP& operator= (const DESKTOP&) = delete;
   };
}
#endif // SNEEZE_VIEWPORT_H
