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

// ---------------------------------------------------------------------------
// THREAD AFFINITY WORKAROUND (Halogen / Filament)
//
// Problem:
//   Filament requires its Engine to be created and destroyed on the same
//   thread. Halogen (our ANARI implementation backed by Filament) does not
//   expose Filament's adoptCommandStream() or any thread-transfer API.
//   This means we cannot create the renderer on one thread and destroy it
//   on another without triggering:
//     "Precondition: shutdown() called from the wrong thread!"
//
// Mitigation:
//   Compositor agent index 0 is the designated lifecycle thread. All
//   JOB_COMPOSITOR jobs in kSTATE_CREATE or kSTATE_DESTROY are routed
//   exclusively to agent 0 by POOL_CYCLE::Grab(). This guarantees
//   renderer creation and destruction happen on the same OS thread.
//
// Preferred fix (Halogen):
//   Expose a thread-transfer API on the ANARI device (equivalent to
//   Filament's adoptCommandStream or unprotect) so that
//   ownership can be handed from the compositor thread back to the main
//   thread before destruction.
// ---------------------------------------------------------------------------

#include "Control.h"
#include "Types.h"
#include "xr/XrRuntime.h"
#include "scene/UrlResolve.h"
#include "Container.h"
#include "Context.h"
#include "Scene.h"
#include "CameraFrame.h"
#include "context/viewport/Viewport.h"
#include "camera/Capture.h"
#include "resource/Tileset.h"
#include "scene/RmcObject.h"
#include "vps/Vps.h"
#include "wasm/Chrono.h"
#include <chrono>
#include "ui/Ui_Panel.h"
#include "ui/Ui_Context.h"
#include "ui/Ui_Render.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <memory>
#include <thread>
#include <unordered_set>
#include <utility>

#if defined(__ANDROID__)
#include <android/log.h>
#define PTDBG(fmt, ...) __android_log_print (ANDROID_LOG_INFO, "Sneeze.PT", fmt, ##__VA_ARGS__)
#endif

using namespace SNEEZE;
using namespace ECLIPS3;

// ===========================================================================
// JOB_COMPOSITOR
// ===========================================================================

JOB_COMPOSITOR::JOB_COMPOSITOR (VIEWPORT* pViewport) :
   m_pViewport        (pViewport),
   m_eState           (kSTATE_CREATE),
   m_bBusy            (false),
   m_bCancelled       (false),
   m_nLastFrame       (0),
   m_dRenderScale     (0.0f),
   m_bXrFramed        (false),
   m_bCameraHeld      (false),
   m_bOrientation_Ref (false),
   m_dOrientation_Yaw (0.0)
{
}

JOB_COMPOSITOR::eSTATE JOB_COMPOSITOR::State () const
{
   return m_eState;
}

VIEWPORT* JOB_COMPOSITOR::Viewport () const
{
   return m_pViewport;
}

bool JOB_COMPOSITOR::Busy ()
{
   // this function is called exclusively by POOL_CYCLE::Grab () to lock a job

   bool bBusy = !m_bBusy;

   if (bBusy)
   {
      m_mxJob.lock ();
      {
         m_bBusy = true;
      }
   }


   return bBusy;
}

void JOB_COMPOSITOR::Idle ()
{
   // this function is called exclusively by POOL_CYCLE::Grab () on a locked job

   {
      m_bBusy = false;
   }
   m_mxJob.unlock ();
}

void JOB_COMPOSITOR::Unlock ()
{
   // this function is called exclusively by POOL_CYCLE::Grab () on a locked job

   {
   }
   m_mxJob.unlock ();
}

void JOB_COMPOSITOR::Return (eSTATE eState)
{
   // this function is called exclusively by AGENT::COMPOSITOR::Job () on a grabbed job

   m_mxJob.lock ();
   {
      if (m_eState != kSTATE_DESTROY)
         m_eState = eState;

      m_bBusy  = false;
   }
   m_mxJob.unlock ();
}

void JOB_COMPOSITOR::Cancel ()
{
   std::unique_lock<std::recursive_mutex> lock (m_mxCancel);

   m_mxJob.lock ();
   {
      m_eState = kSTATE_DESTROY;
   }
   m_mxJob.unlock ();

   m_cvCancel.wait (lock, [this] { return m_bCancelled; });
}

void JOB_COMPOSITOR::Complete ()
{
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxCancel);

      m_bCancelled = true;
   }
   m_cvCancel.notify_one ();
}

void JOB_COMPOSITOR::Complete_Deliver ()
{
}

// ===========================================================================
// AGENT::COMPOSITOR
// ===========================================================================

// An engine-generated star point light is set from the camera's distance d to
// the star: I = E * d^2, so a body at the camera's distance is lit at
// E = E0 * (STAR_REF_AU / d)^STAR_FALLOFF, where E0 = star fIntensity * this.
// Halogen fixes the exposure, so the true inverse square (a power of 2) would
// leave the outer planets black; a power of 0.5 still darkens them (Jupiter about
// two fifths of Earth, Saturn a third, Pluto a sixth). Bodies far from the
// camera get the true 1/r^2 from there, but they are small. This is the single
// brightness dial for sun-lit bodies. With the Sun's fIntensity (0.09), E0 is
// about pi lux, at which Filament's diffuse shading (albedo / pi, exposure 1)
// shows a surface facing the star in its texture's own colour.
static constexpr double STAR_GAIN           = 35.0;
static constexpr double STAR_REF_AU         = 1.495978707e11;   // metres; E = E0 at this camera distance
static constexpr double STAR_FALLOFF        = 0.5;

// A camera farther than this from a star is treated as at this distance, so a
// star seen from galaxy scale does not overflow the float32 intensity and blow
// the frame to white.
static constexpr double STAR_REF_MAX        = 1.0e13;   // metres (~solar-system reach)

// The temperature a star is white at (see ColorFromKelvin): the Sun's.
static constexpr double STAR_WHITE_K        = 5900.0;   // kelvin

// The renderer ambient (Halogen's indirect-light intensity at unit exposure)
// that the viewport's AMBIENT_MAX maps to. At 1.0 the ambient alone lights a
// white surface to full display white, which blows out under any sun; half of
// that is the brightest useful setting.
static constexpr float  AMBIENT_RADIANCE_MAX = 0.5f;

// A body or region takes the camera from its anchor only once it looks this many
// times larger (see View_Anchor).
static constexpr double ROOT_HANDOFF        = 1.25;

// Up turns to a region's up across a zone just inside its bound, this share of
// the way in (see Up_Share): a body's from its bound to its surface, any other
// region's from its bound to its centre. The same both ways.
static constexpr double UP_TRANSITION_DEPTH = 0.25;

// Up turns no faster than this while the eye travels (radians per second of
// travel, VIEW::m_dTravelSeconds; see Up_Limit). While it is still, up turns
// only as far as the up it is turning toward has moved (the scene streaming
// in): a fast pass through a zone turns smoothly, and stopping leaves up
// short of the zone's rather than letting it catch up.
static constexpr double UP_TURN_RATE_MAX    = 30.0 * DEG_TO_RAD;

// Points along a full orbit's trail before splitting; a trail covering part of
// the orbit (VIEWPORT::TrailLength) gets that share of them.
static constexpr int    TRAIL_SEGMENTS      = 128;

// A trail segment is split while it is longer than TRAIL_SPLIT_RATIO of its
// distance from the camera. Each point's tube radius follows its own camera
// distance and the tube is interpolated between points, so a long segment
// passing close to the camera would carry the radius of its far ends and draw
// as a wedge (and its chord would stray from the orbit). Splitting near the
// camera keeps the radius true and the curve on the orbit. TRAIL_SPLIT_DEPTH
// bounds the halvings of one segment, TRAIL_POINT_MAX the points of one trail.
static constexpr double TRAIL_SPLIT_RATIO   = 0.25;
static constexpr int    TRAIL_SPLIT_DEPTH   = 40;
static constexpr size_t TRAIL_POINT_MAX     = 2048;

// Orbit trails are a visual aid, not scene geometry, so their tube is a fixed
// width on screen at any distance and zoom: each point's radius is half that
// width in this frame's pixels, times the point's distance from the camera.
static constexpr double TRAIL_WIDTH_PX_PLANET = 2.0;     // tube width on screen, pixels
static constexpr double TRAIL_WIDTH_PX_MOON   = 1.0;
static constexpr float  ORBIT_TRAIL_DIM     = 0.4f;      // orbit-trail colour dim factor

// Orbit-trail intensity per orbiting system type, the SolarSystem app's
// unselected-trail opacities. Against black, opacity is a colour multiplier.
static constexpr float  TRAIL_OPACITY_PLANET = 0.45f;
static constexpr float  TRAIL_OPACITY_MOON   = 0.20f;
static constexpr float  TRAIL_OPACITY_DEBRIS = 0.25f;

// Trail visibility (see Orbit_Fade). An orbit in a star system (a planet's, a
// comet's) is seen across the whole system. M is the parent system's bound and
// Q the orbiting system's bound over M -- both read from the two nodes, nothing
// else. A trail starts to appear when the camera comes within M * (1 + lead) of
// the parent system's centre and brightens linearly to full strength at M. Q
// spans six decades in practice, so the lead is logarithmic in Q: 1 at
// TRAIL_RATIO_REF, falling by 1 / TRAIL_RATIO_DECADES per decade below it,
// clamped to [TRAIL_LEAD_MIN, 1] so even the smallest trail fades in rather
// than popping on at M.
//
// Every other orbit (a moon's, a satellite's) shows by the orbiting system's
// apparent size, its bound over its distance from the camera. Outside its
// parent system it starts to appear ORBIT_APPARENT_DECADES decades below
// ORBIT_APPARENT_FULL and is full strength there, linear in the logarithm
// between, so bigger moons appear first, and nearer ones before farther ones of
// their size, from whichever side the camera comes. Inside its parent system
// it is never hidden (see INSIDE_*). The fade is quantized to TRAIL_FADE_STEPS
// levels, because each level is a new colour.
static constexpr double TRAIL_RATIO_REF        = 0.004;
static constexpr double TRAIL_RATIO_DECADES    = 5.0;
static constexpr double TRAIL_LEAD_MIN         = 0.1;
static constexpr double ORBIT_APPARENT_FULL    = 3.0e-3;
static constexpr double ORBIT_APPARENT_DECADES = 2.0;
static constexpr double TRAIL_FADE_STEPS       = 32.0;

// Strength inside the container that holds an object (see Inside_Fade): never
// below INSIDE_FADE_MIN, the dimmest that still reads, rising to full as the
// object's apparent size rises INSIDE_APPARENT_DECADES decades to
// INSIDE_APPARENT_FULL, linear in the logarithm, so nearer and bigger things
// read brighter. Moons' trails and labels inside their planet's system, and
// every label shown inside its region, use it.
static constexpr double INSIDE_FADE_MIN         = 0.375;
static constexpr double INSIDE_APPARENT_FULL    = 1.0e-3;
static constexpr double INSIDE_APPARENT_DECADES = 4.0;

// Trail rebuilds. A drawn trail is re-emitted unchanged until its live shape
// (body phase, parent motion, tube thickness against the camera) has drifted
// from it on screen. Trails are rebuilt most-drifted first, at most
// TRAIL_BUILD_BUDGET per frame; a frame with budget to spare rebuilds trails
// that have drifted only TRAIL_PREBUILD_PX, ahead of need, so the work stays
// spread out instead of arriving all at once.
static constexpr double TRAIL_PREBUILD_PX     = 0.2;
static constexpr int    TRAIL_BUILD_BUDGET    = 16;

// A curve's shape drift is measured against its nearest distance from the
// camera, floored at this fraction of its reach, so a camera sitting on an orbit
// (or on a guide) does not demand an exact curve every frame. A trail's
// thickness drift is not floored: its tube radii were set from the camera's
// distance at build time, so a camera that closes on a trail must rebuild it or
// the near part draws too fat. A curve never built
// counts as CURVE_UNBUILT_PX of drift.
static constexpr double CURVE_NEAR_FLOOR      = 0.02;
static constexpr double CURVE_UNBUILT_PX      = 1.0e30;

// Pixel gates on a body's drawn diameter. A non-emissive body under
// SPHERE_MIN_PX is not drawn (a star never is, see STAR_MIN_PX); a body
// under GUIDE_MIN_PX has no guides. Once
// drawn, an item hides only below PIXEL_GATE_HYSTERESIS of its threshold, so a
// body on the line does not flicker. Guides are rebuilt once their live shape
// has drifted GUIDE_ERROR_PX on screen.
static constexpr double SPHERE_MIN_PX         = 1.0;
static constexpr double GUIDE_MIN_PX          = 10.0;
static constexpr double PIXEL_GATE_HYSTERESIS = 0.75;
static constexpr double GUIDE_ERROR_PX        = 0.5;

// Planetary rings (MAP_OBJECT_CELESTIAL::Ring) are drawn as an annulus of
// RING_SLICES slices, so the outer edge's chords sag at most 1 - cos (pi /
// RING_SLICES), about 2e-5 of the outer radius. A ring under SPHERE_MIN_PX
// across is not drawn.
static constexpr int    RING_SLICES           = 512;

// A node's model is asked for once its bound spans MODEL_MIN_PX on screen, and
// released below PIXEL_GATE_HYSTERESIS of that. A node with no bound is
// guessed from its nearest ancestor that has one: RESOURCE_GUESS_FILL of that
// bound, shared among the ancestor's children (divided by the cube root of
// their count).
static constexpr double MODEL_MIN_PX          = 1.0;
static constexpr double RESOURCE_GUESS_FILL   = 0.5;

// Body guides (Config.bGuides_Body) and orbit guides (Config.bGuides_Orbit).
// Built at the flatten seam, once the camera fixes each body's or orbit's drawn
// size on screen, and submitted as curves GUIDE_WIDTH_PX wide on screen. A
// body's rings sit GUIDE_SURFACE_LIFT x its surface's semi-axes out and each
// of its lines reaches GUIDE_AXIS_EXTEND x the surface's radius along it. Each
// line's points are halved toward its origin and toward the eye, and each
// ring's toward the eye, GUIDE_HALVINGS times. Curve colours are linear, not
// sRGB.
static constexpr double GUIDE_WIDTH_PX         = 1.0;
static constexpr double GUIDE_AXIS_EXTEND      = 1.5;
static constexpr double GUIDE_SURFACE_LIFT     = 1.002;
static constexpr int    GUIDE_SEGMENTS         = 128;
static constexpr int    GUIDE_HALVINGS         = 24;
static const RGB        GUIDE_RGB_X            = { 1.0f, 0.0f, 0.0f };   // body +X axis
static const RGB        GUIDE_RGB_Y            = { 0.0f, 1.0f, 0.0f };   // body +Y axis
static const RGB        GUIDE_RGB_Z            = { 0.0f, 0.0f, 1.0f };   // body +Z axis (spin axis)
static const RGB        GUIDE_RGB_EQUATOR      = { 1.0f, 1.0f, 0.0f };   // equator ring (body XY plane) -- yellow
static const RGB        GUIDE_RGB_MERIDIAN_0   = { 0.0f, 1.0f, 1.0f };   // longitude 0 meridian, pole->+X->pole -- cyan
static const RGB        GUIDE_RGB_MERIDIAN_180 = { 1.0f, 0.0f, 1.0f };   // longitude 180 meridian, pole->-X->pole -- magenta
static const RGB        GUIDE_RGB_BARYCENTER   = { 0.8f, 0.4f, 0.1f };   // line toward the barycenter the body orbits -- light orange, as GUIDE_RGB_SYSTEM_Z
static const RGB        GUIDE_RGB_SYSTEM_Z     = { 0.8f, 0.4f, 0.1f };   // system +Z axis through its barycenter -- light orange (sRGB about 0.91, 0.66, 0.35)
static const RGB        GUIDE_RGB_ORBIT_X      = { 0.8f, 0.1f, 0.1f };   // orbit major axis (orbit +X) -- light red (sRGB about 0.91, 0.35, 0.35)
static const RGB        GUIDE_RGB_ORBIT_Y      = { 0.1f, 0.8f, 0.1f };   // orbit +Y through the focus -- light green (sRGB about 0.35, 0.91, 0.35)
static const RGB        GUIDE_RGB_ORBIT_MINOR  = { 0.8f, 0.8f, 0.1f };   // orbit minor axis, parallel to +Y through the centre -- light yellow (sRGB about 0.91, 0.91, 0.35)
static const RGB        GUIDE_RGB_ORBIT_Z      = { 0.1f, 0.25f, 0.8f };  // orbit normal (orbit +Z) through the focus -- light blue (sRGB about 0.35, 0.54, 0.91)
static const RGB        GUIDE_RGB_EQUINOX      = { 0.1f, 0.8f, 0.8f };   // equinox line through the focus -- light cyan (sRGB about 0.35, 0.91, 0.91)
static const RGB        GUIDE_RGB_SOLSTICE     = { 0.8f, 0.1f, 0.8f };   // solstice line through the focus -- light magenta (sRGB about 0.91, 0.35, 0.91)

// Body labels (Config.bLabels_Body): a body's name in Inter Light,
// LABEL_FONT_PX high, over a tick LABEL_TICK_PX long that starts LABEL_GAP_PX
// above the body's drawn disk, the same size on screen at any distance. A
// label's quad and tick keys carry LABEL_KEY, which no node key or object
// index sets. A label shows in LABEL_FADE_STEPS steps: text and tick are grey,
// from LABEL_GREY_DIM (the first step) to LABEL_GREY_FULL (sRGB byte values).
// A label is as bright as its object looks large, and inside the container that
// holds its object never hidden (see INSIDE_*). A star's label is always full.
// A moon's or a satellite's shows as strongly as its trail, which can hide it
// while the camera is outside its parent system. Every other label is shown
// only inside its region (see Labels_Build). At most LABEL_RASTER_BUDGET names
// are drawn into pixels a frame.
static constexpr uint64_t LABEL_KEY            = 1ull << 63;
static constexpr int      LABEL_FONT_PX        = 13;
static constexpr int      LABEL_GREY_DIM       = 0x11;
static constexpr int      LABEL_GREY_FULL      = 0xAA;
static constexpr int      LABEL_HEIGHT_PX      = 16;      // raster height; the name's width is its own
static constexpr int      LABEL_RASTER_W       = 512;     // widest name drawn
static constexpr double   LABEL_GAP_PX         = 3.0;
static constexpr double   LABEL_TICK_PX        = 12.0;
static constexpr double   LABEL_WIDTH_PX       = 1.0;     // tick width
static constexpr int      LABEL_FADE_STEPS     = 8;
static constexpr int      LABEL_RASTER_BUDGET  = 8;
static constexpr double   LABEL_ANGLE_MAX      = 1.5;     // radians above the view axis past which a disk's top has no place on screen
static constexpr int      LABEL_TANGENT_PASSES = 3;       // refinements of a disk's top on an ellipsoid (see Labels_Build)

// A star is drawn only once its surface's texture has arrived, and is then never
// hidden: its sphere is drawn at least STAR_MIN_PX across, so it shrinks with
// distance down to a small dot and holds there. Being seen is not being a light
// source -- for that a star system holding it must hold the eye (see
// Lights_Star_Cull). Tunable.
static constexpr double STAR_MIN_PX           = 2.0;     // least drawn diameter, pixels

// Default camera frustum. The base vertical FOV assumes a reference viewport
// height and is rescaled to the actual height. Clip planes are in real world
// metres (1:1, no render scale).
//
// Filament's render projection is ALWAYS infinite-far reverse-Z (verified in
// filament FCamera::projection: the near-only projection form plus the
// GL->inverted-DX flip in getProjectionMatrix), so the depth buffer resolves 1:1
// metres from a near floor out to infinity, and the "far" we hand Halogen only
// sizes frustum culling + shadow cascades. Geometry submits in true metres
// relative to a submit origin near the eye, near is a small local floor, and far
// is the true scene reach (culling + shadows).
//
// The field of view follows the tab's zoom (VIEWPORT::Zoom). At zoom 1 a
// logical pixel covers the angle of the CSS reference pixel, 1/96 inch seen
// from 28 inches, so the focal length is 28 * 96 logical pixels.
static constexpr double EYE_FOCAL_PX        = 2688.0;    // focal length at zoom 1, logical pixels
static constexpr double FAR_PLANE_MIN       = 1000.0;    // far-plane floor, world metres (~1 km)
static constexpr double REVERSE_Z_NEAR_M    = 0.05;      // near plane (world metres); larger = more reverse-Z precision, but clips closer approaches

// A positional light farther from the camera than this (metres) is promoted to a
// "global" light: it bypasses Filament's froxel (clustered) grid -- which is
// numerically reliable only within ~tens of km of the camera at a mm-scale near
// plane -- and is evaluated on every lit fragment instead. This is what lets a
// star (~1e11 m away) or a light nested inside a hugely-scaled fabric still light
// the scene. Kept well inside the froxel-safe band so promotion happens before
// froxel precision degrades. Near lights stay froxel-culled (cheap, shadowed).
static constexpr double GLOBAL_LIGHT_PROMOTE_M = 10000.0;

// A point/spot light's reach (Halogen "falloff", metres) is the distance at which
// its light on a surface facing it drops to LIGHT_REACH_LUX: r = sqrt (I / lux).
// Filament fades the light to nothing by that distance. The same radius sizes the
// light's shadow far plane, so it must stay tight: a 100 km plane around a light
// 50 m above the ground leaves no depth precision and the ground shadows itself
// black. 1 lux gives 10 cd ~3 m, 100,000 cd ~300 m, 10,000,000 cd ~3 km.
static constexpr double LIGHT_REACH_LUX   = 1.0;
static constexpr double LIGHT_REACH_MIN_M = 1.0;

static void ColorFromU32 (uint32_t nColor, RGB& rgb)
{
   rgb.fR = static_cast<float> ((nColor >> 16) & 0xFF) / 255.0f;
   rgb.fG = static_cast<float> ((nColor >> 8)  & 0xFF) / 255.0f;
   rgb.fB = static_cast<float> ( nColor        & 0xFF) / 255.0f;
}

static void ColorFromPropertyFloat (float fColor, RGB& rgb)
{
   uint32_t nColor;
   memcpy (&nColor, &fColor, 4);
   ColorFromU32 (nColor & 0x00FFFFFF, rgb);
}

struct BLACKBODY
{
   double                        dR;
   double                        dG;
   double                        dB;
};

// One lobe of the Wyman, Sloan and Shirley (2013) fit to the CIE 1931
// 2-degree colour matching functions: a Gaussian with a different width on
// each side of its peak. Wavelengths in nm.
static double Cie_Lobe (double dLambda, double dPeak, double dWidth_Below, double dWidth_Above)
{
   double dT = (dLambda - dPeak) / ((dLambda < dPeak) ? dWidth_Below : dWidth_Above);

   return std::exp (-0.5 * dT * dT);
}

// A blackbody's colour in linear sRGB primaries, scaled to unit luminance: its
// Planck spectrum, 380-780 nm in 5 nm steps, seen through the CIE observer.
static BLACKBODY Blackbody_Linear (double dKelvin)
{
   double dX = 0.0;
   double dY = 0.0;
   double dZ = 0.0;

   for (int nLambda = 380; nLambda <= 780; nLambda += 5)
   {
      double dLambda = static_cast<double> (nLambda);
      double dMetre  = dLambda * 1.0e-9;
      double dPlanck = 1.0 / (std::pow (dMetre, 5.0) * (std::exp (1.438777e-2 / (dMetre * dKelvin)) - 1.0));

      dX += dPlanck * (1.056 * Cie_Lobe (dLambda, 599.8, 37.9, 31.0)  +  0.362 * Cie_Lobe (dLambda, 442.0, 16.0, 26.7)  -  0.065 * Cie_Lobe (dLambda, 501.1, 20.4, 26.2));
      dY += dPlanck * (0.821 * Cie_Lobe (dLambda, 568.8, 46.9, 40.5)  +  0.286 * Cie_Lobe (dLambda, 530.9, 16.3, 31.1));
      dZ += dPlanck * (1.217 * Cie_Lobe (dLambda, 437.0, 11.8, 36.0)  +  0.681 * Cie_Lobe (dLambda, 459.0, 26.0, 13.8));
   }

   BLACKBODY Blackbody;
   Blackbody.dR = ( 3.2406 * dX - 1.5372 * dY - 0.4986 * dZ) / dY;
   Blackbody.dG = (-0.9689 * dX + 1.8758 * dY + 0.0415 * dZ) / dY;
   Blackbody.dB = ( 0.0557 * dX - 0.2040 * dY + 1.0570 * dZ) / dY;

   return Blackbody;
}

static float Srgb_Encode (double dLinear)
{
   double dEncoded = (dLinear <= 0.0031308) ? 12.92 * dLinear : 1.055 * std::pow (dLinear, 1.0 / 2.4) - 0.055;

   return static_cast<float> (std::min (std::max (dEncoded, 0.0), 1.0));
}

// A star's colour from its temperature, carried as an integer in kelvin in the
// bits of its fColor: its blackbody colour relative to a star at STAR_WHITE_K,
// so the Sun is white, scaled to a brightest channel of 1 and encoded like an
// authored 0xRRGGBB (3000 K reads 0xFFC376, 10000 K 0xBFD5FF). A star with no
// temperature is white.
static void ColorFromKelvin (float fColor, RGB& rgb)
{
   uint32_t nKelvin;
   memcpy (&nKelvin, &fColor, 4);

   rgb = { 1.0f, 1.0f, 1.0f };

   if (nKelvin > 0  &&  nKelvin < 1000000)
   {
      static const BLACKBODY Blackbody_White = Blackbody_Linear (STAR_WHITE_K);

      BLACKBODY Blackbody = Blackbody_Linear (static_cast<double> (nKelvin));
      double    dR        = std::max (Blackbody.dR / Blackbody_White.dR, 0.0);
      double    dG        = std::max (Blackbody.dG / Blackbody_White.dG, 0.0);
      double    dB        = std::max (Blackbody.dB / Blackbody_White.dB, 0.0);
      double    dMax      = std::max (std::max (dR, dG), dB);

      if (dMax > 0.0)
      {
         rgb.fR = Srgb_Encode (dR / dMax);
         rgb.fG = Srgb_Encode (dG / dMax);
         rgb.fB = Srgb_Encode (dB / dMax);
      }
   }
}

// --- Double-precision 4x4 transforms (column-major, translation in adElement[12..14]) ---

// The frame's average axis scale: the mean length of its three basis columns.
static double Mat4_Scale (const DMATRIX44& m)
{
   double dCol0 = std::sqrt (m.adElement[0] * m.adElement[0] + m.adElement[1] * m.adElement[1] + m.adElement[2]  * m.adElement[2]);
   double dCol1 = std::sqrt (m.adElement[4] * m.adElement[4] + m.adElement[5] * m.adElement[5] + m.adElement[6]  * m.adElement[6]);
   double dCol2 = std::sqrt (m.adElement[8] * m.adElement[8] + m.adElement[9] * m.adElement[9] + m.adElement[10] * m.adElement[10]);
   return (dCol0 + dCol1 + dCol2) / 3.0;
}

// The frame's rotation: its upper 3x3 with the frame's scale divided out.
static DMATRIX33 Mat4_Basis (const DMATRIX44& m)
{
   double dScale = Mat4_Scale (m);
   double dInv   = (dScale > 1.0e-300) ? 1.0 / dScale : 0.0;

   return DMATRIX33::Scale ({ dInv, dInv, dInv }) * m.Cartesian ();
}

// Ray against the panel quad. The quad is dp3Center + s * dv3AxisX + t * dv3AxisY
// with s and t in [-0.5, 0.5] (the axes are the full width and height).
// Accepts either face. dK is the ray distance.
static bool Ray_Quad (const DPOINT3& dp3Origin, const DVECTOR3& dv3Dir, const DPOINT3& dp3Center, const DVECTOR3& dv3AxisX, const DVECTOR3& dv3AxisY, double& dK, double& dS, double& dT)
{
   bool bHit = false;
   double dXX = dv3AxisX.Dot (dv3AxisX);
   double dYY = dv3AxisY.Dot (dv3AxisY);

   if (dXX > 1.0e-18  &&  dYY > 1.0e-18)
   {
      DVECTOR3 dv3Normal = dv3AxisX.Cross (dv3AxisY);
      double dDen = dv3Dir.Dot (dv3Normal);

      if (std::fabs (dDen) > 1.0e-12)
      {
         DVECTOR3 dv3Off;
         dv3Off.dX = dp3Center.dX - dp3Origin.dX;
         dv3Off.dY = dp3Center.dY - dp3Origin.dY;
         dv3Off.dZ = dp3Center.dZ - dp3Origin.dZ;
         dK = dv3Off.Dot (dv3Normal) / dDen;

         if (dK > 1.0e-6)
         {
            DVECTOR3 dv3Rel;
            dv3Rel.dX = dp3Origin.dX + dv3Dir.dX * dK - dp3Center.dX;
            dv3Rel.dY = dp3Origin.dY + dv3Dir.dY * dK - dp3Center.dY;
            dv3Rel.dZ = dp3Origin.dZ + dv3Dir.dZ * dK - dp3Center.dZ;
            dS = dv3Rel.Dot (dv3AxisX) / dXX;
            dT = dv3Rel.Dot (dv3AxisY) / dYY;
            bHit = (dS >= -0.5  &&  dS <= 0.5  &&  dT >= -0.5  &&  dT <= 0.5);
         }
      }
   }

   return bHit;
}

// dv3Fallback stands in for a vector too short to have a direction.
static DVECTOR3 Vec3_Unit (const DVECTOR3& dv3Vector, const DVECTOR3& dv3Fallback)
{
   return (dv3Vector.Length () > 1.0e-9) ? dv3Vector.Unit () : dv3Fallback;
}

// Orthonormal screen up for the camera, matching Filament's lookTo: right is
// forward x up-hint, screen up is right x forward. When the hint is parallel
// to the view, the hint is cycled so the basis still exists.
static DVECTOR3 Camera_ScreenUp (const DVECTOR3& dv3Direction, const DVECTOR3& dv3UpHint)
{
   DVECTOR3 dv3Forward = Vec3_Unit (dv3Direction, { 1.0, 0.0, 0.0 });
   DVECTOR3 dv3Hint    = dv3UpHint;
   DVECTOR3 dv3HintUnit = Vec3_Unit (dv3Hint, { 0.0, 0.0, 1.0 });

   if (std::fabs (dv3Forward.Dot (dv3HintUnit)) > 0.999)
   {
      dv3Hint.dX = dv3UpHint.dZ;
      dv3Hint.dY = dv3UpHint.dX;
      dv3Hint.dZ = dv3UpHint.dY;
   }

   DVECTOR3 dv3Right = Vec3_Unit (dv3Forward.Cross (dv3Hint), { 0.0, 1.0, 0.0 });
   return dv3Right.Cross (dv3Forward);
}

// Layout pixels from the authored size. A zero axis follows dAspect so the
// canvas matches the quad and texels stay square. bDensity then multiplies
// both axes (RmlUi's dp ratio) and is lowered until the raster fits the cap.
static void Panel_ResolveRaster (int nWidth, int nHeight, int nDensity, double dAspect, int& nRasterW, int& nRasterH, float& dDensity)
{
   if (dAspect < 1.0e-6)
      dAspect = 1.0;

   int nW = 0;
   int nH = 0;

   if (nWidth > 0  &&  nHeight > 0)
   {
      nW = nWidth;
      nH = nHeight;
   }
   else if (nHeight > 0)
   {
      nH = nHeight;
      nW = static_cast<int> (std::lround (static_cast<double> (nHeight) * dAspect));
   }
   else if (nWidth > 0)
   {
      nW = nWidth;
      nH = static_cast<int> (std::lround (static_cast<double> (nWidth) / dAspect));
   }
   else
   {
      nH = PANEL_TEX_REF_H;
      nW = static_cast<int> (std::lround (static_cast<double> (PANEL_TEX_REF_H) * dAspect));
   }

   if (nW < 1) nW = 1;
   if (nH < 1) nH = 1;

   int nDen = nDensity;
   if (nDen < 1)
      nDen = 1;
   if (nDen > PANEL_DENSITY_MAX)
      nDen = PANEL_DENSITY_MAX;

   while (nDen > 1  &&  (nW > PANEL_TEX_MAX / nDen  ||  nH > PANEL_TEX_MAX / nDen))
      nDen--;

   if (nW > PANEL_TEX_MAX) nW = PANEL_TEX_MAX;
   if (nH > PANEL_TEX_MAX) nH = PANEL_TEX_MAX;

   nRasterW = nW * nDen;
   nRasterH = nH * nDen;
   dDensity = static_cast<float> (nDen);
}

// dv3Vector less its part along the unit dv3Axis.
static DVECTOR3 Vec3_Level (const DVECTOR3& dv3Vector, const DVECTOR3& dv3Axis)
{
   return dv3Vector - dv3Axis * dv3Vector.Dot (dv3Axis);
}

// Quad axes in metres: dv3AxisX is the panel's right (full width), dv3AxisY its
// up (full height), dv3AxisZ the unit normal out of its front. A panel follows
// the bounds rule: its front faces local +X, its right is local +Y and its up
// local +Z, so it is Bound.y wide and Bound.z tall times the world-matrix
// column lengths (accumulated scale), and it stands on its origin, which is the
// middle of its bottom edge; its centre is the origin plus half dv3AxisY. kOFF
// keeps the node's rotation. kCAMERA turns about the origin until the normal
// from its centre meets the eye, up along the screen's up (the centre is first
// taken along the screen's up). kWORLD stays upright along the current up and
// turns only about it, front toward the eye; with the eye straight above or
// below it faces against the camera's level look.
//
// To do: a configurable pivot. kCAMERA could pivot on any of nine points (the
// four corners, the middles of the four edges, the centre) and kWORLD on any
// of three upright axes (the left edge, the centre, the right edge). Both are
// hardcoded to the middle of the bottom edge.
static void Panel_Axes (uint8_t bBillboard, const DMATRIX44& mWorld, double dBoundW, double dBoundH, const DPOINT3& dp3Anchor, const DPOINT3& dp3Eye, const DVECTOR3& dv3Direction, const DVECTOR3& dv3ScreenUp, const DVECTOR3& dv3Up, DVECTOR3& dv3AxisX, DVECTOR3& dv3AxisY, DVECTOR3& dv3AxisZ)
{
   DVECTOR3 dv3Col0 = mWorld.Column (0).Cartesian ();
   DVECTOR3 dv3Col1 = mWorld.Column (1).Cartesian ();
   DVECTOR3 dv3Col2 = mWorld.Column (2).Cartesian ();

   double dWidth  = dBoundW * dv3Col1.Length ();
   double dHeight = dBoundH * dv3Col2.Length ();

   if (bBillboard == PANEL_PROPERTIES::kOFF)
   {
      dv3AxisX = dv3Col1 * dBoundW;
      dv3AxisY = dv3Col2 * dBoundH;

      DVECTOR3 dv3Fallback = Vec3_Unit (dv3Col1, { 0.0, 1.0, 0.0 }).Cross (Vec3_Unit (dv3Col2, { 0.0, 0.0, 1.0 }));
      dv3AxisZ = Vec3_Unit (dv3Col0, Vec3_Unit (dv3Fallback, { 1.0, 0.0, 0.0 }));
   }
   else if (bBillboard == PANEL_PROPERTIES::kCAMERA)
   {
      DVECTOR3 dv3Hint   = Vec3_Unit (dv3ScreenUp, { 0.0, 0.0, 1.0 });
      DPOINT3  dp3Center = dp3Anchor + dv3Hint * (0.5 * dHeight);
      DVECTOR3 dv3Normal = Vec3_Unit (dp3Eye - dp3Center, { 1.0, 0.0, 0.0 });
      DVECTOR3 dv3Right  = Vec3_Unit (dv3Hint.Cross (dv3Normal), { 0.0, 1.0, 0.0 });
      DVECTOR3 dv3UpAxis = Vec3_Unit (dv3Normal.Cross (dv3Right), dv3Hint);

      dv3AxisX = dv3Right * dWidth;
      dv3AxisY = dv3UpAxis * dHeight;
      dv3AxisZ = dv3Normal;
   }
   else
   {
      DVECTOR3 dv3UpAxis = Vec3_Unit (dv3Up, { 0.0, 0.0, 1.0 });
      DVECTOR3 dv3Facing = Vec3_Level (dp3Eye - dp3Anchor, dv3UpAxis);

      if (dv3Facing.Length () <= 1.0e-6)
         dv3Facing = -Vec3_Level (dv3Direction, dv3UpAxis);
      if (dv3Facing.Length () <= 1.0e-6)
         dv3Facing = -Vec3_Level (dv3ScreenUp, dv3UpAxis);

      DVECTOR3 dv3Normal = Vec3_Unit (dv3Facing, { 1.0, 0.0, 0.0 });
      DVECTOR3 dv3Right  = Vec3_Unit (dv3UpAxis.Cross (dv3Normal), { 0.0, 1.0, 0.0 });

      dv3AxisX = dv3Right * dWidth;
      dv3AxisY = dv3UpAxis * dHeight;
      dv3AxisZ = dv3Normal;
   }
}

// Every submitted position is relative to a submit origin near the eye, so it
// stays small near the camera even when the eye is astronomically far from the
// world origin. This is essential -- the caller narrows to float32, and an
// absolute submit at eye-magnitude ~1e11 m has a ~tens-of-km ulp that would
// quantize nearby geometry onto one grid cell, collapsing coincident curve
// points and crashing the tube builder in anariRenderFrame. The origin holds
// still while the eye moves, so geometry that did not move submits the same
// floats and the renderer re-uploads nothing; it snaps to the eye once the eye
// has drifted SUBMIT_ORIGIN_SNAP times its altitude above the nearest surface.
// float32 keeps about 6e-8 of a value, so the error at the eye is then about
// 6e-6 of that altitude, far below a pixel on the nearest surface. pFrame names
// the frame dp3Eye is in (null for the world frame); a new frame always snaps.
static constexpr double SUBMIT_ORIGIN_SNAP  = 100.0;
static constexpr double SUBMIT_ORIGIN_MIN_M = 1.0;   // altitude floor, metres

static DPOINT3 Submit_Origin (VIEWPORT::COMPOSITOR_STATE& rState, const DPOINT3& dp3Eye, double dAltitude, const NODE* pFrame)
{
   double dSnap = SUBMIT_ORIGIN_SNAP * std::max (dAltitude, SUBMIT_ORIGIN_MIN_M);

   if (!rState.m_bOrigin_Submit  ||  rState.m_pOrigin_Frame != pFrame  ||  !(dp3Eye.Distance (rState.m_dp3Origin_Submit) <= dSnap))
   {
      rState.m_dp3Origin_Submit = dp3Eye;
      rState.m_pOrigin_Frame    = pFrame;
      rState.m_bOrigin_Submit   = true;
   }

   return rState.m_dp3Origin_Submit;
}

// Re-express a point relative to the submit origin, in double.
static DPOINT3 Submit_Relative (const DPOINT3& dp3Submit, const DPOINT3& dp3Point)
{
   DPOINT3 dp3Rel = { dp3Point.dX - dp3Submit.dX, dp3Point.dY - dp3Submit.dY, dp3Point.dZ - dp3Submit.dZ };

   return dp3Rel;
}

// A scene with real, non-zero content: the reach (largest node distance from the
// world origin, in metres) exceeds this floor. Used to gate framing and clip
// planes -- there is no render scale.
static constexpr double MIN_REACH     = 1e-6;
static constexpr double TARGET_EXTENT = 5.0;

// Proximity-driven lazy loading (screen-space LOD): a map-managed node loads its
// next child tier once its apparent angular size -- node radius (metres) divided
// by camera distance (metres) -- exceeds this ratio. Scale-independent: works for
// a room, a planet, or a solar system without a magic absolute distance.
// ~0.10 => expand when the node's radius spans roughly a tenth of its distance
// (angular radius ~5.7 deg). Tune to taste.
static constexpr double PROXIMITY_LOAD_ANGULAR_RATIO = 0.15;

// Hysteresis band below the load ratio: a previously expanded node unloads its
// children only once its angular size drops under this. Same threshold as load
// would flicker Expand/Collapse at the boundary every frame.
//
// Kept far below the load ratio, not just under it. A node's children are often
// its ONLY renderable form -- a planet is drawn by its tile subtree, not by the
// node itself -- so collapsing does not coarsen that node, it erases it. At 0.10
// (a 5.7 deg angular radius, so ~11 deg of screen) content was being erased
// while still plainly visible, which reads as "the fabric is empty". 0.01 puts
// the cutoff at roughly half a degree, by which point there is genuinely nothing
// to see, and the wide band leaves ample room for camera jitter.
static constexpr double PROXIMITY_UNLOAD_ANGULAR_RATIO = 0.01;

// Terrestrial quadtree tiles (the planet-surface sector hierarchy streamed by the
// map service) get their own, much lower load ratio. The default system ratio
// (0.15) only resolves continental-scale nodes at any camera distance the user
// actually reaches, so the map appears to bottom out at county level even though
// the service provides tiles down to ~1 km features. A lower ratio lets each tier
// expand from farther away, so counties / towns / streets populate at a normal
// viewing distance. Lower = finer detail but heavier traversal (expanding more of
// the frustum per frame); higher = coarser but lighter. 0.05 keeps county- and
// town-scale tiles resident at comfortable zoom; drop toward 0.01 for maximum
// detail. This is the finest terrestrial cull. The walk raises it while more than
// TERRESTRIAL_NODE_MAX terrestrial nodes are resident, and lowers it back
// toward this value when the count falls. A terrestrial node loads at the
// current ratio and unloads at TERRESTRIAL_UNLOAD_FRACTION of that ratio, so a
// tile sitting on the load threshold does not blink. See Cull_Terrestrial_Adjust.
static constexpr double TERRESTRIAL_LOAD_ANGULAR_RATIO = 0.05;

// Unload ratio as a fraction of the current terrestrial cull. 0.2 keeps the
// original 0.05 / 0.01 band, and the band rises with the adaptive cull so a
// tighter cull still unloads tiles.
static constexpr double TERRESTRIAL_UNLOAD_FRACTION = 0.2;

// Resident terrestrial nodes the cull tries to stay under. Above this the cull
// ratio rises; under half of it the ratio eases back toward
// TERRESTRIAL_LOAD_ANGULAR_RATIO.
static constexpr int TERRESTRIAL_NODE_MAX = 4096;

// Ceiling on the adaptive terrestrial cull. A node the eye is inside of still
// passes, whatever the ratio.
static constexpr double TERRESTRIAL_CULL_MAX = 2.0;

static constexpr double TERRESTRIAL_CULL_RAISE = 1.08;
static constexpr double TERRESTRIAL_CULL_EASE  = 0.97;

// A celestial node is gated on its bounding sphere: its radius (the largest of
// its bound's semi-axes, never less than the body's own radius) over its
// distance from the camera, against one ratio for showing and hiding alike.
//
// A body (see Celestial_GatedAsBody) loads once it would be big enough to see:
// once its sphere's radius covers CELESTIAL_BODY_PX pixels, a disc about two
// pixels across. The ratio follows the field of view, so zooming in loads a
// body sooner.
//
// Every other celestial node is a container, whose sphere is mostly empty
// space: a galaxy's looks large long before anything in it could be seen. A
// container loads as the eye approaches it, once its sphere's radius is a tenth
// of its distance.
static constexpr double CELESTIAL_BODY_PX                 = 1.0;
static constexpr double CELESTIAL_CONTAINER_ANGULAR_RATIO = 0.1;

static int64_t s_nGlobalFrameSeq = 0;

// ---------------------------------------------------------------------------

AGENT::COMPOSITOR::COMPOSITOR (POOL* pPool, int nAgentIz) : AGENT (pPool, nAgentIz)
{
}

AGENT::COMPOSITOR::~COMPOSITOR ()
{
   Join ();
}

void AGENT::COMPOSITOR::Main ()
{
   Ready ();

   Wait ([this] { return Job (); });
}

bool AGENT::COMPOSITOR::Job ()
{
   auto* pPool_Cycle = static_cast<POOL_CYCLE*> (m_pPool);

   bool bResult, bJob;
   JOB_COMPOSITOR* pJob_Compositor = nullptr;

   while (true)
   {
      bResult = IsShutdown ();
      if (bResult)
         break;

      bJob    = pPool_Cycle->Grab (pJob_Compositor, m_nAgentIz);

      m_bBusy.store (bJob, std::memory_order_release);

      if (bJob)
      {
         switch (pJob_Compositor->State ())
         {
            case JOB_COMPOSITOR::kSTATE_CREATE:   Execute_Create  (pJob_Compositor);  break;
            case JOB_COMPOSITOR::kSTATE_RENDER:   Execute_Render  (pJob_Compositor);  break;
            case JOB_COMPOSITOR::kSTATE_PRESENT:  Execute_Present (pJob_Compositor);  break;
            case JOB_COMPOSITOR::kSTATE_DESTROY:  Execute_Destroy (pJob_Compositor);  break;
         }
      }
      else break;
   }

   return bResult;
}

void AGENT::COMPOSITOR::Execute_Create (JOB_COMPOSITOR* pJob_Compositor)
{
   VIEWPORT*           pViewport = pJob_Compositor->Viewport();
   IVIEWPORT*          pHost     = pViewport->Host();

   int nHostW, nHostH;

   if (m_nAgentIz == 0)
   {
      VIEWPORT* pViewport = pJob_Compositor->Viewport ();

      pViewport->Size (nHostW, nHostH);

      pHost->FrameSize  (nHostW, nHostH);
      pViewport->Resize (nHostW, nHostH);

      pViewport->Renderer_Initialize ();

      pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_RENDER);
   }      
   else pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_CREATE);
}

void AGENT::COMPOSITOR::Execute_Destroy (JOB_COMPOSITOR* pJob_Compositor)
{
   auto* pPool_Cycle = static_cast<POOL_CYCLE*> (m_pPool);

   if (m_nAgentIz == 0)
   {
      VIEWPORT* pViewport = pJob_Compositor->Viewport ();

      pViewport->Renderer_Shutdown ();

      pPool_Cycle->Remove (pJob_Compositor);

      pJob_Compositor->Complete ();
   }
   else pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_DESTROY);
}

// Carried parent->child during traversal. mWorld is the accumulated world
// transform in SI metres (double); it is narrowed to float at the single flatten
// seam and rendered 1:1, so the SOM stays metres end to end.
// nType/dExtent/dSize describe the frame's own node -- a child's parent -- for
// the celestial spread, for trail visibility, and for a surface's body.
struct WORLD_FRAME
{
   DMATRIX44                     mWorld  = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0 } };
   int                           nType   = -1;                  // celestial type of the frame's node, or -1
   double                        dExtent = 0.0;                 // the frame's node's learned extent, metres
   double                        dSize   = 0.0;                 // the frame's node's bound (largest semi-axis), metres
};

// Everything is gathered during traversal in SI metres (double); at the flatten
// seam these are narrowed to the renderer's float structures and rendered 1:1
// (no render scale). No AU, no per-emit scaling.
//
// Nothing emits a box today, but the box path (BOX_BUILD -> BOX_DATA ->
// RENDERER::SubmitBoxes -> the ANARI box pool on GenerateUnitBox) is kept so
// the feature can be turned back on, e.g. translucent boxes or box outlines
// for debugging terrestrial objects.
struct BOX_BUILD
{
   DMATRIX44 mWorld;                 // metres
   RGB       rgbColor;
};

// A drawable's identity across frames, for the renderer's keyed sync: the
// emitting node's address times eight plus a slot (0..7), so one node can emit
// several curves (a trail, or a surface's guides) under distinct keys. Node
// addresses are distinct while the nodes live, so keys never collide.
static uint64_t Node_Key (const NODE* pNode, uint64_t qwSlot)
{
   return static_cast<uint64_t> (reinterpret_cast<uintptr_t> (pNode)) * 8 + qwSlot;
}

struct SPHERE_BUILD
{
   uint64_t                      qwKey;                // Node_Key of the surface node
   DPOINT3                       dp3Position;             // metres
   DDIAGONAL3                    dd3RadiusM;           // the surface's own semi-axes along mOrient's axes, metres
   double                        dRadiusM;             // the largest of them
   bool                          bEmissive;
   bool                          bRoot;                // body may carry the camera (see View_Anchor)
   bool                          bTerrestrial;         // body is a planet or moon
   NODE*                         pAnchor = nullptr;    // the body node the camera anchors to (see View_Anchor)
   NODE*                         pNode   = nullptr;    // the surface node, whose resource is its texture
   RGB                           rgbColor;
   DMATRIX44                     mOrient = DMATRIX44::Identity ();   // body orientation (rotation only); ties the texture to the body
};

// The bounding sphere of a celestial node whose contents are not resident this
// frame (see TraverseNode). Metres.
struct BOUND_BUILD
{
   DPOINT3                       dp3Position;
   double                        dBoundM;
   NODE*                         pNode;
};

// A node that can say which way is up (see View_Up): the universe, a galaxy, a
// star system, a body, a body's surface, or a terrestrial object; or another
// region (a supercluster down to a black hole), which only decides which
// labels show (see Labels_Build).
struct FRAME_BUILD
{
   NODE*                         pNode;
   DMATRIX44                     mWorld;               // the node's frame, metres
   int                           nType;                // celestial type; -1 = terrestrial
   double                        ad3Bound[3];          // a celestial node's bound semi-axes in its own frame, metres (a terrestrial box is not used)
};

// One orbit trail gathered during traversal. Only what decides whether the trail
// is drawn and whether it must be rebuilt is gathered here; the points are
// computed later, and only for the trails that need it (see Trails_Build).
struct TRAIL_BUILD
{
   uint64_t                           qwKey;          // Node_Key of the system node
   RMAP::MAP::MAP_OBJECT_CELESTIAL*   pCelestial;     // the orbiting system; valid while the live lock is held
   DMATRIX44                          mParent;        // parent frame the orbit lives in, counterweight included, metres
   DQUAT4                             dq4Orbit;       // the orbit plane's orientation at ttNow, in the parent frame
   DPOINT3                            dp3Head;        // the system's world position, metres
   double                             dFactor;        // spread factor on the orbit points
   double                             dScreenFrac;    // tube radius as a fraction of camera distance
   double                             dRatio;         // the system's bound over its parent system's bound (both as authored)
   double                             dSize_Parent;   // the parent system's bound as drawn (spread factor applied), metres
   bool                               bApparent;      // an orbit outside a star system: shown by its own apparent size (see Orbit_Fade)
   double                             dSize;          // the system's bound, metres
   RGB                                rgbColor;
};

// One label gathered during traversal (see Labels_Build): an orbiting
// system's body, a star, always full, or a region (a star system up to a
// supercluster). Labels_Build applies the region rule to all of them.
struct LABEL_BUILD
{
   uint64_t                      qwKey;          // Node_Key of pNode, slot 0, with LABEL_KEY
   NODE*                         pNode;          // the orbiting system, star or region; valid while the live lock is held
   std::string                   sName;          // UTF-8
   const NODE*                   pBody;          // the body, once streamed in; its drawn sphere places the label
   DPOINT3                       dp3Position;    // pNode's world position, metres, while the body has no sphere
   bool                          bApparent;      // a moon's or satellite's: as strong as its trail (as TRAIL_BUILD)
   bool                          bDepth;         // any other but a star's: as bright as it looks large (see Inside_Fade)
   DPOINT3                       dp3Origin;      // bApparent only: the parent system's centre, metres
   double                        dSize_Parent;   // bApparent only: as TRAIL_BUILD
   double                        dSize;          // pNode's bound, metres
};

struct GUIDE_BUILD
{
   uint64_t                      qwKey;                 // Node_Key of the surface or orbiting system node, slot 0, or of a system's +Z line, slot 7; each guide adds its own slot
   DPOINT3                       dp3Center;             // a body's centre, an orbit's occupied focus, or a system's barycenter, metres
   DVECTOR3                      dv3AxisX;              // body or system axes, or the orbit plane's (+X toward periapsis), world, unit
   DVECTOR3                      dv3AxisY;
   DVECTOR3                      dv3AxisZ;
   double                        dRadiusM;              // the body's largest semi-axis, the orbit's semi-major axis as drawn, or the system's bound, metres
   DDIAGONAL3                    dd3RadiusM;            // the body's surface semi-axes along dv3AxisX, Y and Z, metres (body only)
   double                        dMinorM;               // the orbit's semi-minor axis as drawn, metres (orbit only)
   DVECTOR3                      dv3BaryDir;            // toward the barycenter, world, unit
   bool                          bBary;
   bool                          bOrbit;                // an orbit's guides, not a body's
   bool                          bSystem;               // a system's +Z line through its barycenter, not a body's guides
   double                        dRatio;                // orbit only: as TRAIL_BUILD, for the orbit's fade
   double                        dSize_Parent;          // orbit only: as TRAIL_BUILD, for the orbit's fade
   DPOINT3                       dp3Head;               // orbit only: the orbiting system's world position, metres
   DVECTOR3                      dv3EquinoxDir;         // orbit only: along the equinox line, in the orbit plane, world, unit
   bool                          bEquinox;              // orbit only: the orbiting body's spin axis is tilted to the orbit, so it has seasons
};

struct LIGHT_BUILD
{
   DPOINT3                       dp3Position   = { 0.0, 0.0, 0.0 };      // metres (point / spot world position)
   DVECTOR3                      dv3Direction  = { 1.0, 0.0, 0.0 };      // spot aim (world, unit); identity forward = +X
   RGB                           rgbColor      = { 1.0f, 1.0f, 0.95f };  // defaults match a warm star key light
   float                         fIntensity    = 4.0f;
   double                        dWorldScale   = 1.0;                    // accumulated linear scale at the light's node frame
   bool                          bCompensate   = true;                   // apply worldScale^2 falloff invariance to a point/spot light
   bool                          bStar         = false;                  // engine-generated star light: always global; intensity from the camera's distance (see flatten)
   NODE*                         pNode_Star    = nullptr;                // a star light's star body, whose star systems decide whether it lights (see Lights_Star_Cull)
   int                           eType         = LIGHT_DATA::kPOINT;
   float                         fOpeningAngle = 0.0f;                   // spot cone opening, radians
   float                         fFalloffAngle = 0.0f;                   // spot cone penumbra, radians
};

struct PANEL_BUILD
{
   const uint8_t*                pbPixels;      // straight-alpha RGBA8, top-down (owned by the panel node)
   DIM2                          dim;           // pixel buffer dimensions
   uint32_t                      nSerial;       // UI_PANEL raster generation
   uint64_t                      qwObjectIx;    // composed OBJECTIX of the emitting node
   NODE*                         pNode;         // emitting node; valid while the live lock is held
   DMATRIX44                     mWorld;        // node world transform, metres
   double                        dBoundW;       // Bound.Max.y, metres
   double                        dBoundH;       // Bound.Max.z, metres
   uint8_t                       bBillboard;    // PANEL_PROPERTIES::eBILLBOARD
   uint8_t                       bFilter;       // PANEL_PROPERTIES::eFILTER
};

struct PANEL_CLICK
{
   CONTAINER*  pContainer;
   uint64_t    twFabricIx;
   std::string sId;
};

// A map-managed node to expand or collapse after the walk, through the map
// service of the fabric that holds it.
struct MAP_REQUEST
{
   CONTAINER*  pContainer;
   uint64_t    twFabricIx;
   uint64_t    qwComposed;
};

// One glTF/GLB draw. mWorld is the draw's full world transform in metres
// (node world * the model-internal draw transform); pSrc borrows the model's
// MESH_DATA for its vertex streams and material, which are copied through
// unchanged at the flatten seam (only m16 is rescaled).
struct MESH_BUILD
{
   DMATRIX44        mWorld;           // metres
   const MESH_DATA* pSrc;
   const void*      pInstanceOwner;   // NODE* that placed this draw
   uint32_t         nDrawIx;
   bool             bTile = false;    // 3D Tiles ground
};

// A resident node's cut, gathered during traversal. The prism is the node's
// Cut in its world frame. Only tile draws are clipped against it.
struct CUT_BUILD
{
   DMATRIX44 mWorld;
   NODE_CUT  Cut;
};

// A node that may draw a model, gathered during traversal: one with a model
// of its own, or a resource that is not a ring's texture. Whether
// it is big enough to ask for, and so to draw, is decided after the walk (see
// Model_Emit). dRadiusM is its bound in metres, guessed when it has none, or
// -1 when nothing above it has one either (always asked for).
struct MODEL_BUILD
{
   uint64_t         qwKey;            // Node_Key of the node
   NODE*            pNode;
   DMATRIX44        mWorld;           // metres
   double           dRadiusM;
};

// One planetary ring gathered during traversal (see MAP_OBJECT_CELESTIAL::Ring).
// mWorld is the ring node's world frame in metres, whose XY plane is its
// body's equator; the texture is the ring's own radial strip, its node's
// resource. Built into a mesh at the flatten seam.
struct RING_BUILD
{
   uint64_t         qwKey;
   DMATRIX44        mWorld;           // metres
   double           dInner;           // metres
   double           dOuter;           // metres
   NODE*            pNode;            // the ring node
};

// A terrestrial or physical bound is a box standing on the node's origin:
// x and y are its full widths, centred on the origin, and z its height above
// it (-x/2..x/2, -y/2..y/2, 0..z in the node's own frame). The radius about
// the origin that holds the box reaches a top corner. A celestial bound is
// different: semi-axes about the origin.
static double Bound_Box_Radius (const double* d3Max)
{
   return std::sqrt (0.25 * d3Max[0] * d3Max[0] + 0.25 * d3Max[1] * d3Max[1] + d3Max[2] * d3Max[2]);
}

// A bound read as semi-axes about the node's origin: a celestial node's, and
// a cylindrical or geodetic mantle's, which carries its body's radii. Any
// other is a box standing on the origin.
static bool Bound_IsSemiAxes (const RMAP::MAP::MAP_OBJECT* pObj, const RMAP::MAP::MAP_OBJECT_POD& Pod)
{
   bool bMantle = pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL  &&  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_TERRESTRIAL::MANTLE
              &&  (Pod.Type.bSubtype == kSUBTYPE_COORD_CYLINDRICAL  ||  Pod.Type.bSubtype == kSUBTYPE_COORD_GEODETIC);

   return pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  ||  bMantle;
}

// The radius about a node's origin that holds its bound: the largest
// semi-axis, or the box's top corner (see Bound_IsSemiAxes).
static double Bound_Radius (const RMAP::MAP::MAP_OBJECT* pObj, const RMAP::MAP::MAP_OBJECT_POD& Pod)
{
   const double* d3Max = Pod.Bound.d3Max;

   return Bound_IsSemiAxes (pObj, Pod) ? std::max (std::max (d3Max[0], d3Max[1]), d3Max[2]) : Bound_Box_Radius (d3Max);
}

// A celestial bound's semi-axes. A missing Y or Z copies X, so a one-radius
// bound stays a sphere.
static DDIAGONAL3 Bound_Semi_Axes (const double* d3Max)
{
   return { d3Max[0], (d3Max[1] > 0.0) ? d3Max[1] : d3Max[0], (d3Max[2] > 0.0) ? d3Max[2] : d3Max[0] };
}

// Celestial spread: the viewport's spread multiplier scales a celestial object's
// computed position in its parent by a power of it, chosen by the object's type
// and the system it sits directly under:
//   - star systems and every type above them: the square
//   - a planet, moon, debris or satellite system directly under a star system
//     (so a comet's debris system too): the multiplier itself
//   - a moon system directly under a planet system: its square root
// Everything else keeps its true position -- notably the rings (debris systems)
// and satellite systems that hug a planet. nParentType is the parent's
// celestial type, or -1 when the parent is not celestial.
static double Spread_Factor (const RMAP::MAP::MAP_OBJECT* pObj, uint8_t bType, int nParentType, double dSpread)
{
   double dFactor = 1.0;

   if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
   {
      bool bSystem = (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
                  ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
                  ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM
                  ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM);

      if (bType <= RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM)
         dFactor = dSpread * dSpread;
      else if (bSystem  &&  nParentType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM)
         dFactor = dSpread;
      else if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM  &&  nParentType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM)
         dFactor = std::sqrt (dSpread);
   }

   return dFactor;
}

// A node's celestial type, or -1 when it is absent or not celestial.
static int Node_CelestialType (NODE* pNode)
{
   int nType = -1;

   RMAP::MAP::MAP_OBJECT* pObj = pNode ? pNode->Map_Object () : nullptr;

   if (pObj  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pObj->GetPOD (Pod);
      nType = Pod.Type.bType;
   }

   return nType;
}

static bool Celestial_IsBody (int nType)
{
   return nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_TRANSPORT;
}

// The star, planet, moon, debris, satellite or transport pNode sits on, walking
// up through parents and across an attached fabric's attachment point. Null
// when there is no such body.
static NODE* Body_Find (NODE* pNode)
{
   NODE* pBody = pNode;

   while (pBody  &&  !Celestial_IsBody (Node_CelestialType (pBody)))
   {
      NODE*   pUp     = pBody->Parent ();
      FABRIC* pFabric = pBody->Fabric ();

      if (pUp == nullptr  &&  pFabric  &&  pFabric->Node_Root () == pBody)
         pUp = pFabric->Node_Attach ();

      pBody = pUp;
   }

   return pBody;
}

// A sphere about the body's centre that lies wholly inside its ground, in
// metres: the smallest semi-axis of the body's surface bound (the body's own
// bound when it has no surface child), less TILESET_OCCLUDER_MARGIN. 0 when
// pNode sits on no body, which turns the horizon test of a tileset off.
static double Body_Occluder (NODE* pNode)
{
   double dOccluder = 0.0;
   NODE*  pBody     = Body_Find (pNode);

   RMAP::MAP::MAP_OBJECT* pBodyObj = pBody ? pBody->Map_Object () : nullptr;

   if (pBodyObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pBodyObj->GetPOD (Pod);

      double adBound[3] = { Pod.Bound.d3Max[0], Pod.Bound.d3Max[1], Pod.Bound.d3Max[2] };

      for (int nChild = 0; nChild < pBody->Node_Count (); ++nChild)
      {
         NODE*                  pChild    = pBody->Child (nChild);
         RMAP::MAP::MAP_OBJECT* pChildObj = pChild ? pChild->Map_Object () : nullptr;

         if (pChildObj  &&  pChildObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            RMAP::MAP::MAP_OBJECT_POD PodChild;
            pChildObj->GetPOD (PodChild);

            if (PodChild.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE)
            {
               adBound[0] = PodChild.Bound.d3Max[0];
               adBound[1] = PodChild.Bound.d3Max[1];
               adBound[2] = PodChild.Bound.d3Max[2];
               break;
            }
         }
      }

      for (int n = 0; n < 3; ++n)
      {
         if (adBound[n] > 0.0  &&  (dOccluder == 0.0  ||  adBound[n] < dOccluder))
            dOccluder = adBound[n];
      }

      dOccluder *= TILESET_OCCLUDER_MARGIN;
   }

   return dOccluder;
}

// A region: a star system up to the universe, subtype 0 (or 255, an attachment
// point). Any other subtype is a sub-object of a region (a star subsystem, for
// one) and is not a region of its own.
static bool Node_IsRegion (NODE* pNode)
{
   int nType    = Node_CelestialType (pNode);
   int nSubtype = pNode ? pNode->Subtype () : 0;

   return nType >= RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE
      &&  nType <= RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM
      &&  (nSubtype == 0  ||  nSubtype == 255);
}

// A celestial type gated as a body: something drawn (a star, planet, moon,
// debris, satellite or transport), or the system wrapped around one. A body
// exists only once its system is loaded, and a system's bound can be as small
// as its body (Mercury System's is Mercury), so the system must load as early
// as its body could be seen. Every other celestial type is a container.
static bool Celestial_GatedAsBody (int nType)
{
   return nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_TRANSPORT;
}

// A sub-container: a container with a subtype above 0 (255 is an attachment
// point, not a sub-container) whose parent is the same type with subtype 0,
// such as a star subsystem of a star system or a sub-sector of a sector. It
// divides its parent rather than holding space of its own, so it loads
// whenever its parent is loaded.
static bool Node_IsSubContainer (NODE* pNode)
{
   NODE* pParent  = pNode ? pNode->Parent () : nullptr;
   int   nType    = Node_CelestialType (pNode);
   int   nSubtype = pNode ? pNode->Subtype () : 0;

   return pParent  &&  nType >= 0  &&  !Celestial_GatedAsBody (nType)
      &&  nSubtype > 0  &&  nSubtype != 255
      &&  Node_CelestialType (pParent) == nType  &&  pParent->Subtype () == 0;
}

// The shift a system node applies to each of its children so that its origin is
// its barycentre (see MAP_OBJECT_CELESTIAL::Counterweight), added to a child's
// position after spread. Map balances the children's true positions; spread
// pulls the massive child systems in by their factor, so the shift is scaled by
// the same factor to keep the drawn origin their balance point. The factor is
// that of the first massive child system: in every system so far all of them
// share one. Zero under anything that is not such a system.
static DVECTOR3 Node_Counterweight (NODE* pNode, int64_t ttNow, double dSpread)
{
   DVECTOR3               dv3Shift = { 0.0, 0.0, 0.0 };
   RMAP::MAP::MAP_OBJECT* pObj     = pNode ? pNode->Map_Object () : nullptr;

   if (pObj  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->IsCounterweight ())
   {
      static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Counterweight (ttNow, static_cast<uint32_t> (pNode->Node_Count ()), [pNode] (uint32_t n) -> const RMAP::MAP::MAP_OBJECT*
      {
         NODE* pChild = pNode->Child (static_cast<int> (n));

         return pChild ? pChild->Map_Object () : nullptr;
      }, dv3Shift);

      int    nType   = Node_CelestialType (pNode);
      double dFactor = 1.0;
      bool   bFound  = false;

      for (int i = 0; i < pNode->Node_Count ()  &&  !bFound; i++)
      {
         NODE*                  pChild    = pNode->Child (i);
         RMAP::MAP::MAP_OBJECT* pChildObj = pChild ? pChild->Map_Object () : nullptr;

         if (pChildObj  &&  pChildObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pChildObj)->IsSystem ())
         {
            RMAP::MAP::MAP_OBJECT_POD Pod;
            pChildObj->GetPOD (Pod);

            if (Pod.Properties.Celestial.fMass > 0.0f)
            {
               dFactor = Spread_Factor (pChildObj, Pod.Type.bType, nType, dSpread);
               bFound  = true;
            }
         }
      }

      dv3Shift *= dFactor;
   }

   return dv3Shift;
}

// A node's declared bound need not enclose its subtree: a container can declare
// less than its children reach, or nothing at all, and gated on that alone it
// would unload from any realistic viewing distance. Measuring the children that
// are already resident gives the gate a size that reflects what the node
// actually draws. Only the immediate children are walked, so the cost follows
// the fan-out of the node being tested rather than the whole subtree. nType is
// pNode's own celestial type (its children's parent type), or -1.
static double Node_ExtentMeasured (NODE* pNode, int nType, const DMATRIX44& mWorld, const DPOINT3& dp3World, double dExtentOwn, int64_t ttNow, double dSpread)
{
   double   dExtent  = dExtentOwn;
   DVECTOR3 dv3Shift = Node_Counterweight (pNode, ttNow, dSpread);

   for (int i = 0; i < pNode->Node_Count (); i++)
   {
      NODE*                  pChild    = pNode->Child (i);
      RMAP::MAP::MAP_OBJECT* pChildObj = pChild ? pChild->Map_Object () : nullptr;

      if (pChildObj)
      {
         RMAP::MAP::MAP_OBJECT_POD ChildPod;
         pChildObj->GetPOD (ChildPod);

         DVECTOR3   dv3Position = pChildObj->Position (ttNow).Vector ();
         DQUAT4     dq4Rotation = pChildObj->Rotation (ttNow);
         DDIAGONAL3 dd3Scale    = pChildObj->Scale ();

         dv3Position = dv3Position * Spread_Factor (pChildObj, ChildPod.Type.bType, nType, dSpread) + dv3Shift;

         DMATRIX44 mChild = mWorld * DMATRIX44::Compose (dv3Position.Point (), dq4Rotation, dd3Scale);

         double dOffset = DPOINT3 { mChild.adElement[12], mChild.adElement[13], mChild.adElement[14] }.Distance (dp3World);

         double dChildExtent = Bound_Radius (pChildObj, ChildPod);

         if (pChildObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            double dRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pChildObj)->Radius ();
            if (dRadius > dChildExtent)
               dChildExtent = dRadius;
         }

         if (dOffset + dChildExtent > dExtent)
            dExtent = dOffset + dChildExtent;
      }
   }

   return dExtent;
}

// A fabric's root is the fabric's world: it has no position, rotation or orbit
// of its own. Its data places it in a parent that is either not in the scene (a
// primary fabric's) or already placed by its attachment point (an attached
// fabric's).
static bool Node_IsRoot (NODE* pNode)
{
   return pNode  &&  pNode->Fabric ()  &&  pNode->Fabric ()->Node_Root () == pNode;
}

// A node's own local transform (metres). The object computes its own position and
// rotation at ttNow (MAP_OBJECT_CELESTIAL folds in the orbit, spin and precession),
// so this single helper is the authoritative placement of a node relative to its
// parent: every walk and every frame transform places a node with it. The spread
// slider pulls orbits in (see Spread_Factor), then the parent system's
// counterweight is added (see Node_Counterweight); everything else stays 1:1
// (metres). The parent's type is read from the node's own parent, not from the
// walk. A fabric's root keeps only its scale (see Node_IsRoot).
static DMATRIX44 Node_LocalTRS (NODE* pNode, int64_t ttNow, double dSpread)
{
   DMATRIX44 mLocal = DMATRIX44::Identity ();

   RMAP::MAP::MAP_OBJECT* pObj = pNode ? pNode->Map_Object () : nullptr;

   if (pObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pObj->GetPOD (Pod);

      DVECTOR3   dv3Position = { 0.0, 0.0, 0.0 };
      DQUAT4     dq4Rotation = DQUAT4::Identity ();
      DDIAGONAL3 dd3Scale    = pObj->Scale ();

      if (!Node_IsRoot (pNode))
      {
         dv3Position = pObj->Position (ttNow).Vector () * Spread_Factor (pObj, Pod.Type.bType, Node_CelestialType (pNode->Parent ()), dSpread) + Node_Counterweight (pNode->Parent (), ttNow, dSpread);
         dq4Rotation = pObj->Rotation (ttNow);
      }

      mLocal = DMATRIX44::Compose (dv3Position.Point (), dq4Rotation, dd3Scale);
   }

   return mLocal;
}

// Walks the tree carrying each node's world transform twice -- at true distances
// and at the viewport's spread -- and keeps the pair for the smallest celestial
// node whose bounding sphere, at true distances, contains dp3Point. Nodes without a
// map object pass their parent's frames through.
static void Spread_Point_Container (NODE* pNode, const DMATRIX44& mTrue, const DMATRIX44& mSpread, int64_t ttNow, double dSpread, const DPOINT3& dp3Point, DMATRIX44& mTrue_Container, DMATRIX44& mSpread_Container, double& dContainer)
{
   if (pNode)
   {
      DMATRIX44              mTrue_Node   = mTrue;
      DMATRIX44              mSpread_Node = mSpread;
      RMAP::MAP::MAP_OBJECT* pObj         = pNode->Map_Object ();

      if (pObj)
      {
         mTrue_Node   = mTrue * Node_LocalTRS (pNode, ttNow, 1.0);
         mSpread_Node = mSpread * Node_LocalTRS (pNode, ttNow, dSpread);

         if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            RMAP::MAP::MAP_OBJECT_POD Pod;
            pObj->GetPOD (Pod);

            double dRadius = std::max (std::max (std::max (Pod.Bound.d3Max[0], Pod.Bound.d3Max[1]), Pod.Bound.d3Max[2]), static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Radius ());
            double dDist   = DPOINT3 { mTrue_Node.adElement[12], mTrue_Node.adElement[13], mTrue_Node.adElement[14] }.Distance (dp3Point);

            if (dRadius > 0.0  &&  dDist <= dRadius  &&  (dContainer < 0.0  ||  dRadius < dContainer))
            {
               mTrue_Container   = mTrue_Node;
               mSpread_Container = mSpread_Node;
               dContainer        = dRadius;
            }
         }
      }

      for (int i = 0; i < pNode->Node_Count (); i++)
         Spread_Point_Container (pNode->Child (i), mTrue_Node, mSpread_Node, ttNow, dSpread, dp3Point, mTrue_Container, mSpread_Container, dContainer);

      FABRIC* pAttached = pNode->Fabric_Attachment ();
      if (pAttached  &&  pAttached->Node_Root ())
         Spread_Point_Container (pAttached->Node_Root (), mTrue_Node, mSpread_Node, ttNow, dSpread, dp3Point, mTrue_Container, mSpread_Container, dContainer);
   }
}

// Maps a point authored in true world metres (a fabric's camera pose) into the
// spread world the walk draws. Spread moves nodes, not the space inside them, so
// the point keeps its true offset from the smallest celestial node that contains
// it: a universe pose 1.5 AU from the Sun stays 1.5 AU from the Solar System
// however far spread has pulled that system in. A point no node contains is
// used as is. The identity at spread 1.
static DPOINT3 Spread_Point (NODE* pSomRoot, int64_t ttNow, double dSpread, const DPOINT3& dp3Point)
{
   DMATRIX44 mTrue_Container   = DMATRIX44::Identity ();
   DMATRIX44 mSpread_Container = DMATRIX44::Identity ();
   double    dContainer        = -1.0;

   Spread_Point_Container (pSomRoot, DMATRIX44::Identity (), DMATRIX44::Identity (), ttNow, dSpread, dp3Point, mTrue_Container, mSpread_Container, dContainer);

   return mSpread_Container * (mTrue_Container.Inverse () * dp3Point);
}

// Strips scale and translation from a world transform, leaving the pure
// rotation (unit basis columns). A textured body's surface texture is mapped to
// the unit sphere's local axes; feeding the renderer this rotation orients that
// texture by the body's own frame instead of the render-space axes.
static DMATRIX44 Mat4_OrientOnly (const DMATRIX44& m)
{
   DMATRIX33 dm33Orient = m.Cartesian ();
   DVECTOR3  dv3X       = dm33Orient.Column (0);
   DVECTOR3  dv3Y       = dm33Orient.Column (1);
   DVECTOR3  dv3Z       = dm33Orient.Column (2);

   if (dv3X.Length () > 1.0e-12  &&  dv3Y.Length () > 1.0e-12  &&  dv3Z.Length () > 1.0e-12)
      dm33Orient = DMATRIX33::Basis (dv3X.Unit (), dv3Y.Unit (), dv3Z.Unit ());
   else
      dm33Orient = DMATRIX33::Identity ();

   return dm33Orient.Homogeneous ();
}

// One straight guide, from dp3Origin + dv3Dir * dFrom to dp3Origin + dv3Dir * dTo.
struct GUIDE_LINE
{
   DPOINT3                       dp3Origin;
   DVECTOR3                      dv3Dir;
   double                        dFrom;
   double                        dTo;
   RGB                           rgbColor;
};

// One guide ring, dp3Center + dRadiusA cos t dv3A + dRadiusB sin t dv3B for t from
// dStart to dEnd, drawn with at least nSeg even steps, at key slot qwSlot.
struct GUIDE_ARC
{
   DPOINT3                       dp3Center;
   DVECTOR3                      dv3A;
   DVECTOR3                      dv3B;
   double                        dRadiusA;
   double                        dRadiusB;
   double                        dStart;
   double                        dEnd;
   int                           nSeg;
   RGB                           rgbColor;
   uint64_t                      qwSlot;
};

// A body's lines are its three axes (X red, Y green, Z blue) and, with bBary,
// a light-orange line toward the barycenter it orbits, each from its centre out to
// GUIDE_AXIS_EXTEND x its surface's radius along that line.
//
// A system's guide (bSystem) is one line along its +Z through its origin,
// which the counterweight makes its barycenter, its bound each way.
//
// An orbit's guides, with the occupied focus F at vCenter, a the semi-major
// axis, b the semi-minor, c = a e the focus's distance from the ellipse's
// centre and p = b^2 / a: the major axis (orbit +X) from apoapsis through both
// foci to periapsis; the orbit's +Y through F, from the ellipse to the ellipse
// (the latus rectum, p each way); the minor axis, parallel to it through the
// centre; and the orbit's normal (+Z) through F, a each way. With bEquinox,
// also the equinox and solstice lines through F, each from the ellipse to the
// ellipse: a chord through F at angle t from periapsis meets the ellipse
// p / (1 + e cos t) out and p / (1 - e cos t) back. Their four ends are where
// the body is at its equinoxes and solstices. Returns the count: 3 or 4 for a
// body, 1 for a system, 4 or 6 for an orbit.
static int Guide_Lines (const GUIDE_BUILD& Guide_Build, GUIDE_LINE aLine[6])
{
   const DPOINT3&  dp3Focus = Guide_Build.dp3Center;
   const DVECTOR3& dv3X     = Guide_Build.dv3AxisX;
   double          dA       = Guide_Build.dRadiusM;
   double          dB       = Guide_Build.dMinorM;
   double          dC       = std::sqrt (std::max (0.0, dA * dA - dB * dB));
   double          dP       = dB * dB / dA;
   double          dE       = dC / dA;
   int             nLine    = 4;

   DPOINT3 dp3Ellipse = { dp3Focus.dX - dv3X.dX * dC, dp3Focus.dY - dv3X.dY * dC, dp3Focus.dZ - dv3X.dZ * dC };

   if (Guide_Build.bSystem)
   {
      aLine[0] = { dp3Focus, Guide_Build.dv3AxisZ, -dA, dA, GUIDE_RGB_SYSTEM_Z };
      nLine = 1;
   }
   else if (!Guide_Build.bOrbit)
   {
      const DDIAGONAL3& dd3Radius = Guide_Build.dd3RadiusM;
      double            dExtend   = GUIDE_SURFACE_LIFT * GUIDE_AXIS_EXTEND;

      aLine[0] = { dp3Focus, dv3X,                 0.0, dd3Radius.dX * dExtend, GUIDE_RGB_X };
      aLine[1] = { dp3Focus, Guide_Build.dv3AxisY, 0.0, dd3Radius.dY * dExtend, GUIDE_RGB_Y };
      aLine[2] = { dp3Focus, Guide_Build.dv3AxisZ, 0.0, dd3Radius.dZ * dExtend, GUIDE_RGB_Z };
      nLine = 3;

      if (Guide_Build.bBary)
      {
         DELLIPSOID6 de6Surface = { { 0.0, 0.0, 0.0 }, dd3Radius };
         DVECTOR3    dv3Bary    = { Guide_Build.dv3BaryDir.Dot (dv3X), Guide_Build.dv3BaryDir.Dot (Guide_Build.dv3AxisY), Guide_Build.dv3BaryDir.Dot (Guide_Build.dv3AxisZ) };

         aLine[3] = { dp3Focus, Guide_Build.dv3BaryDir, 0.0, de6Surface.Radius (dv3Bary) * dExtend, GUIDE_RGB_BARYCENTER };
         nLine = 4;
      }
   }
   else
   {
      aLine[0] = { dp3Focus,   dv3X,                 -(dA + dC), dA - dC, GUIDE_RGB_ORBIT_X };
      aLine[1] = { dp3Focus,   Guide_Build.dv3AxisY, -dP,        dP,      GUIDE_RGB_ORBIT_Y };
      aLine[2] = { dp3Ellipse, Guide_Build.dv3AxisY, -dB,        dB,      GUIDE_RGB_ORBIT_MINOR };
      aLine[3] = { dp3Focus,   Guide_Build.dv3AxisZ, -dA,        dA,      GUIDE_RGB_ORBIT_Z };
   }

   if (Guide_Build.bOrbit  &&  Guide_Build.bEquinox)
   {
      DVECTOR3 dv3Equinox  = Guide_Build.dv3EquinoxDir;
      DVECTOR3 dv3Solstice = Guide_Build.dv3AxisZ.Cross (dv3Equinox);
      double   dCosEq      = dv3Equinox.Dot (dv3X);
      double   dCosSol     = dv3Solstice.Dot (dv3X);

      aLine[4] = { dp3Focus, dv3Equinox,  -dP / (1.0 - dE * dCosEq),  dP / (1.0 + dE * dCosEq),  GUIDE_RGB_EQUINOX };
      aLine[5] = { dp3Focus, dv3Solstice, -dP / (1.0 - dE * dCosSol), dP / (1.0 + dE * dCosSol), GUIDE_RGB_SOLSTICE };
      nLine = 6;
   }

   return nLine;
}

// Where along a guide line the point nearest dp3Eye lies.
static double Guide_Line_Foot (const GUIDE_LINE& Line, const DPOINT3& dp3Eye)
{
   double dFoot = (dp3Eye.dX - Line.dp3Origin.dX) * Line.dv3Dir.dX + (dp3Eye.dY - Line.dp3Origin.dY) * Line.dv3Dir.dY + (dp3Eye.dZ - Line.dp3Origin.dZ) * Line.dv3Dir.dZ;

   return std::max (Line.dFrom, std::min (Line.dTo, dFoot));
}

static DPOINT3 Guide_Line_Point (const GUIDE_LINE& Line, double dS)
{
   return { Line.dp3Origin.dX + Line.dv3Dir.dX * dS, Line.dp3Origin.dY + Line.dv3Dir.dY * dS, Line.dp3Origin.dZ + Line.dv3Dir.dZ * dS };
}

// Each point's tube radius follows its own distance from the eye and the tube
// interpolates between points, so a long span next to the eye would swell into
// a wedge. A line's points are its ends, its origin and its point nearest the
// eye, with the spacing halved toward the origin and toward that point
// GUIDE_HALVINGS times, which keeps every span short next to its distance.
static std::vector<DPOINT3> Guide_Line_Points (const GUIDE_LINE& Line, const DPOINT3& dp3Eye)
{
   double dLength = std::max (std::fabs (Line.dFrom), std::fabs (Line.dTo));
   double dFoot   = Guide_Line_Foot (Line, dp3Eye);

   std::vector<double> adS = { Line.dFrom, 0.0, dFoot, Line.dTo };
   for (int k = 0; k <= GUIDE_HALVINGS; k++)
   {
      double dStep = dLength * std::ldexp (1.0, -k);
      double adStep[4] = { -dStep, dStep, dFoot - dStep, dFoot + dStep };

      for (double dS : adStep)
      {
         if (dS > Line.dFrom  &&  dS < Line.dTo)
            adS.push_back (dS);
      }
   }
   std::sort (adS.begin (), adS.end ());
   adS.erase (std::unique (adS.begin (), adS.end ()), adS.end ());

   std::vector<DPOINT3> aPt;
   aPt.reserve (adS.size ());
   for (double dS : adS)
      aPt.push_back (Guide_Line_Point (Line, dS));

   return aPt;
}

// A body's rings: its equator over the full turn in (X, Y), and its two
// half-meridians over a half turn each in (X, Z), longitude 0 running pole ->
// +X -> pole (cyan) and longitude 180 pole -> -X -> pole (magenta), all just
// above the surface ellipsoid. Returns the count: 3 for a body, 0 otherwise.
static int Guide_Arcs (const GUIDE_BUILD& Guide_Build, GUIDE_ARC aArc[3])
{
   int nArc = 0;

   if (!Guide_Build.bOrbit  &&  !Guide_Build.bSystem)
   {
      const DPOINT3&  dp3Center = Guide_Build.dp3Center;
      const DVECTOR3& dv3X      = Guide_Build.dv3AxisX;
      const DVECTOR3& dv3Y      = Guide_Build.dv3AxisY;
      const DVECTOR3& dv3Z      = Guide_Build.dv3AxisZ;
      double          dRadiusX  = Guide_Build.dd3RadiusM.dX * GUIDE_SURFACE_LIFT;
      double          dRadiusY  = Guide_Build.dd3RadiusM.dY * GUIDE_SURFACE_LIFT;
      double          dRadiusZ  = Guide_Build.dd3RadiusM.dZ * GUIDE_SURFACE_LIFT;

      aArc[0] = { dp3Center, dv3X, dv3Y, dRadiusX, dRadiusY, 0.0,      TWO_PI,       GUIDE_SEGMENTS,     GUIDE_RGB_EQUATOR,      5 };
      aArc[1] = { dp3Center, dv3X, dv3Z, dRadiusX, dRadiusZ, -HALF_PI, HALF_PI,      GUIDE_SEGMENTS / 2, GUIDE_RGB_MERIDIAN_0,   6 };
      aArc[2] = { dp3Center, dv3X, dv3Z, dRadiusX, dRadiusZ, HALF_PI,  HALF_PI + PI, GUIDE_SEGMENTS / 2, GUIDE_RGB_MERIDIAN_180, 7 };
      nArc = 3;
   }

   return nArc;
}

// Where along a guide ring the point nearest dp3Eye lies: the ring's point in
// the eye's direction from its centre, or, past either end, the nearer end.
static double Guide_Arc_Foot (const GUIDE_ARC& Arc, const DPOINT3& dp3Eye)
{
   DVECTOR3 dv3ToEye = { dp3Eye.dX - Arc.dp3Center.dX, dp3Eye.dY - Arc.dp3Center.dY, dp3Eye.dZ - Arc.dp3Center.dZ };

   double dT = std::fmod (std::atan2 (dv3ToEye.Dot (Arc.dv3B) / Arc.dRadiusB, dv3ToEye.Dot (Arc.dv3A) / Arc.dRadiusA) - Arc.dStart, TWO_PI);
   if (dT < 0.0)
      dT += TWO_PI;
   dT += Arc.dStart;

   if (dT > Arc.dEnd)
      dT = (dT - Arc.dEnd < Arc.dStart + TWO_PI - dT) ? Arc.dEnd : Arc.dStart;

   return dT;
}

static DPOINT3 Guide_Arc_Point (const GUIDE_ARC& Arc, double dT)
{
   double dCos = std::cos (dT) * Arc.dRadiusA;
   double dSin = std::sin (dT) * Arc.dRadiusB;

   return { Arc.dp3Center.dX + Arc.dv3A.dX * dCos + Arc.dv3B.dX * dSin, Arc.dp3Center.dY + Arc.dv3A.dY * dCos + Arc.dv3B.dY * dSin, Arc.dp3Center.dZ + Arc.dv3A.dZ * dCos + Arc.dv3B.dZ * dSin };
}

// A ring's points: nSeg even steps, plus its point nearest the eye with the
// spacing halved toward it GUIDE_HALVINGS times, for the same reason as a
// line's (Guide_Line_Points).
static std::vector<DPOINT3> Guide_Arc_Points (const GUIDE_ARC& Arc, const DPOINT3& dp3Eye)
{
   double dSpan = (Arc.dEnd - Arc.dStart) / static_cast<double> (Arc.nSeg);
   double dFoot = Guide_Arc_Foot (Arc, dp3Eye);

   std::vector<double> adT = { dFoot };
   for (int i = 0; i <= Arc.nSeg; i++)
      adT.push_back (Arc.dStart + dSpan * static_cast<double> (i));
   for (int k = 0; k <= GUIDE_HALVINGS; k++)
   {
      double dStep = dSpan * std::ldexp (1.0, -k);
      double adStep[2] = { dFoot - dStep, dFoot + dStep };

      for (double dT : adStep)
      {
         if (dT > Arc.dStart  &&  dT < Arc.dEnd)
            adT.push_back (dT);
      }
   }
   std::sort (adT.begin (), adT.end ());
   adT.erase (std::unique (adT.begin (), adT.end ()), adT.end ());

   std::vector<DPOINT3> aPt;
   aPt.reserve (adT.size ());
   for (double dT : adT)
      aPt.push_back (Guide_Arc_Point (Arc, dT));

   return aPt;
}

// Build the guides for one body, orbit or system: a body's lines (see
// Guide_Lines) and rings (see Guide_Arcs); an orbit's lines, in light colours:
// the major axis red, the +Y through the focus green, the minor axis yellow,
// the normal blue, and with bEquinox the equinox line cyan and the solstice
// line magenta; a system's light-orange +Z line through its barycenter. Each
// point's tube radius is dScreenFrac of its distance from the eye. Runs at the
// flatten seam: dp3Eye and the emitted curves are world metres (the cache keeps
// them there; the emit makes them submit-relative), and the rings hug the same
// ellipsoid the sphere emit draws. A body's axes run from the centre out past the
// surface; their inner half is occluded by the body, like each ring's far arc.
static void Guides_Build (const GUIDE_BUILD& Guide_Build, const DPOINT3& dp3Eye, double dScreenFrac, std::vector<CURVE_DATA>& aCurve_Data)
{
   auto fnPush = [&] (const std::vector<DPOINT3>& aPt, const RGB& rgb, uint64_t qwSlot)
   {
      CURVE_DATA Curve_Data;
      Curve_Data.qwKey    = Guide_Build.qwKey + qwSlot;
      Curve_Data.rgbColor = rgb;
      Curve_Data.aPoints.reserve (aPt.size ());
      for (const DPOINT3& dp3Pt : aPt)
      {
         DVECTOR3 dv3ToEye = { dp3Pt.dX - dp3Eye.dX, dp3Pt.dY - dp3Eye.dY, dp3Pt.dZ - dp3Eye.dZ };
         CURVE_POINT Curve_Point;
         Curve_Point.dp3Position = dp3Pt;
         Curve_Point.fRadius     = static_cast<float> (dScreenFrac * dv3ToEye.Length ());
         Curve_Data.aPoints.push_back (Curve_Point);
      }
      aCurve_Data.push_back (std::move (Curve_Data));
   };

   // Each guide has a fixed slot, so its key holds whether or not the
   // barycenter line is drawn. An orbit's lines take slots 1-6 of its key, a
   // body's lines slots 1-4 and its rings 5-7; a system's line has a key of its
   // own (slot 7), drawn at offset 0.
   GUIDE_LINE aLine[6];
   int        nLine = Guide_Lines (Guide_Build, aLine);

   for (int n = 0; n < nLine; n++)
      fnPush (Guide_Line_Points (aLine[n], dp3Eye), aLine[n].rgbColor, Guide_Build.bSystem ? 0 : static_cast<uint64_t> (n + 1));

   GUIDE_ARC aArc[3];
   int       nArc = Guide_Arcs (Guide_Build, aArc);

   for (int n = 0; n < nArc; n++)
      fnPush (Guide_Arc_Points (aArc[n], dp3Eye), aArc[n].rgbColor, aArc[n].qwSlot);
}

// A body's drawn diameter in pixels; from inside, the body spans a half turn.
static double Sphere_Pixels (double dRadius, double dEye, double dPixelPerRad)
{
   double dAngle = PI;

   if (dEye > dRadius)
      dAngle = 2.0 * std::asin (dRadius / dEye);

   return dAngle * dPixelPerRad;
}

// Asks the resource manager for sUrl under this viewport's hold for one node
// and slot (see Node_Key), through the node's container cache, and marks the
// hold as used this frame. The mark comes after the ask, because an ask
// that changes what the hold names resets the whole hold.
static const RESOURCE* Resource_Want (VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, uint64_t qwKey, NODE* pNode, const std::string& sUrl, eRESOURCE_READ eRead)
{
   FABRIC*         pFabric    = pNode->Fabric ();
   CONTAINER*      pContainer = pFabric ? pFabric->Container () : nullptr;
   RESOURCE_HOLD&  Hold       = rState.m_mapHold[qwKey];
   const RESOURCE* pResource  = pResource_Manager->Want (Hold, pContainer ? pContainer->Cache () : nullptr, sUrl, eRead);

   Hold.nFrame = rState.m_nFrame;

   return pResource;
}

// A node's own texture, once the manager has it.
static const uint8_t* Resource_Texture (VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, uint64_t qwKey, NODE* pNode, DIM2& dimTexture)
{
   const uint8_t*  pbPixel   = nullptr;
   const RESOURCE* pResource = Resource_Want (rState, pResource_Manager, qwKey, pNode, pNode->Resource_Url (), kRESOURCE_READ_CONTENT);

   if (pResource  &&  pResource->eKind == kRESOURCE_KIND_TEXTURE)
   {
      pbPixel    = pResource->pbPixel;
      dimTexture = pResource->dim;
   }

   return pbPixel;
}

// The X, Y, Z and barycenter directions a body's guides are drawn along; for an
// orbit, the equinox direction in place of the barycenter's.
static void Guide_Axes (const GUIDE_BUILD& Guide_Build, DVECTOR3 adv3Axis[4])
{
   bool bFourth = Guide_Build.bOrbit ? Guide_Build.bEquinox : Guide_Build.bBary;

   adv3Axis[0] = Guide_Build.dv3AxisX;
   adv3Axis[1] = Guide_Build.dv3AxisY;
   adv3Axis[2] = Guide_Build.dv3AxisZ;
   adv3Axis[3] = !bFourth ? DVECTOR3 { 0.0, 0.0, 0.0 } : Guide_Build.bOrbit ? Guide_Build.dv3EquinoxDir : Guide_Build.dv3BaryDir;
}

// How far a body's, orbit's or system's guides reach from their centre: a
// body's longest axis runs GUIDE_AXIS_EXTEND x its largest semi-axis; an
// orbit's lines reach no farther from the focus than apoapsis, a + c; a
// system's line, its bound. Metres.
static double Guide_Reach (const GUIDE_BUILD& Guide_Build)
{
   double dReach = Guide_Build.dRadiusM * GUIDE_AXIS_EXTEND;

   if (Guide_Build.bOrbit)
      dReach = Guide_Build.dRadiusM + std::sqrt (std::max (0.0, Guide_Build.dRadiusM * Guide_Build.dRadiusM - Guide_Build.dMinorM * Guide_Build.dMinorM));
   else if (Guide_Build.bSystem)
      dReach = Guide_Build.dRadiusM;

   return dReach;
}

// How near the guides come to the eye: each line and ring measured directly at
// its point nearest the eye, floored at the finest point spacing. Metres.
static double Guide_Near (const GUIDE_BUILD& Guide_Build, const DPOINT3& dp3Eye, double dReach)
{
   GUIDE_LINE aLine[6];
   int        nLine = Guide_Lines (Guide_Build, aLine);
   GUIDE_ARC  aArc[3];
   int        nArc  = Guide_Arcs (Guide_Build, aArc);
   double     dNear = dp3Eye.Distance (Guide_Build.dp3Center) + dReach;

   for (int n = 0; n < nLine; n++)
      dNear = std::min (dNear, dp3Eye.Distance (Guide_Line_Point (aLine[n], Guide_Line_Foot (aLine[n], dp3Eye))));
   for (int n = 0; n < nArc; n++)
      dNear = std::min (dNear, dp3Eye.Distance (Guide_Arc_Point (aArc[n], Guide_Arc_Foot (aArc[n], dp3Eye))));

   return std::max (dNear, dReach * std::ldexp (1.0, -GUIDE_HALVINGS));
}

// Keeps one orbit's guides, the orbit whose system is nearest the eye, and
// drops every other orbit's; a body's guides are all kept. Every orbit shares
// its star as a focus, so all of them at once is a starburst; this stands in
// for selecting an orbit. Metres.
static void Guides_Orbit_Nearest (std::vector<GUIDE_BUILD>& aGuide_Build, const DPOINT3& dp3Eye)
{
   const GUIDE_BUILD* pNearest = nullptr;
   double             dNearest = 0.0;

   for (const GUIDE_BUILD& Guide_Build : aGuide_Build)
   {
      if (Guide_Build.bOrbit)
      {
         double dEye = Guide_Build.dp3Head.Distance (dp3Eye);

         if (!pNearest  ||  dEye < dNearest)
         {
            pNearest = &Guide_Build;
            dNearest = dEye;
         }
      }
   }

   uint64_t qwKey = pNearest ? pNearest->qwKey : 0;

   aGuide_Build.erase (std::remove_if (aGuide_Build.begin (), aGuide_Build.end (), [qwKey] (const GUIDE_BUILD& Guide_Build) { return Guide_Build.bOrbit  &&  Guide_Build.qwKey != qwKey; }), aGuide_Build.end ());
}

// How far, in pixels, drawn guides are from the guides a rebuild would draw now.
// The centre's motion, the axes' turn and the reach's change bound how far any
// guide point moved. A camera move changes each point's tube thickness by up to
// its length times the thickness fraction, which shows most at the nearest
// point; it also moves where the guides pack their points. A zoom change alters
// the thickness by the change in its fraction. dNear is the guides' nearest
// distance to the eye (Guide_Near). Metres.
static double Guide_Error (const VIEWPORT::COMPOSITOR_STATE::SURFACE_CACHE& Surface_Cache, const DPOINT3& dp3Center, const DVECTOR3 adv3Axis[4], double dReach, const DPOINT3& dp3Eye, double dNear, double dScreenFrac, double dPixelPerRad)
{
   double dError = CURVE_UNBUILT_PX;

   if (!Surface_Cache.aGuide.empty ()  &&  dNear > 0.0)
   {
      double dTurn = 0.0;
      for (int i = 0; i < 4; i++)
      {
         DVECTOR3 dv3Turn = adv3Axis[i] - Surface_Cache.adv3Axis[i];
         dTurn = std::max ({ dTurn, std::fabs (dv3Turn.dX), std::fabs (dv3Turn.dY), std::fabs (dv3Turn.dZ) });
      }

      double dMove    = dp3Center.Distance (Surface_Cache.dp3Center) + dTurn * dReach + std::fabs (dReach - Surface_Cache.dReach);
      double dShapePx = dMove / dNear * dPixelPerRad;
      double dThickPx = 2.0 * dPixelPerRad * (dScreenFrac * dp3Eye.Distance (Surface_Cache.dp3Eye) / dNear + std::fabs (dScreenFrac - Surface_Cache.dScreenFrac));

      dError = std::max (dShapePx, dThickPx);
   }

   return dError;
}

// How strongly something shows by its apparent size, 0 to 1: its bound dSize
// over its distance from the camera, 1 from dFull up, falling linearly in the
// logarithm to 0 dDecades decades below. 0 without a bound. Metres.
static double Apparent_Fade (const DPOINT3& dp3Position, double dSize, const DPOINT3& dp3Eye, double dFull, double dDecades)
{
   double dFade = 0.0;

   if (dSize > 0.0)
   {
      double dEye = std::max (dp3Eye.Distance (dp3Position), dSize);

      dFade = std::min (std::max (1.0 + std::log10 (dSize / dEye / dFull) / dDecades, 0.0), 1.0);
   }

   return dFade;
}

// How strongly something shows inside the container that holds it, from
// INSIDE_FADE_MIN to 1, by its apparent size (see INSIDE_*). Metres.
static double Inside_Fade (const DPOINT3& dp3Position, double dSize, const DPOINT3& dp3Eye)
{
   return INSIDE_FADE_MIN + (1.0 - INSIDE_FADE_MIN) * Apparent_Fade (dp3Position, dSize, dp3Eye, INSIDE_APPARENT_FULL, INSIDE_APPARENT_DECADES);
}

// An orbit's strength, 0 (not drawn) to 1 (see TRAIL_FADE_STEPS). In a star
// system, from the camera's distance to the parent system's centre dp3Origin,
// with dRatio and dSize_Parent as TRAIL_BUILD; otherwise (bApparent) from the
// apparent size of the orbiting system, at dp3Head with bound dSize, by
// Inside_Fade while the camera is within dSize_Parent of dp3Origin. Its
// trail, its label and its guides share it. Metres.
static double Orbit_Fade (const DPOINT3& dp3Origin, double dRatio, double dSize_Parent, bool bApparent, const DPOINT3& dp3Head, double dSize, const DPOINT3& dp3Eye)
{
   double dFade = 0.0;

   if (bApparent)
   {
      if (dp3Eye.Distance (dp3Origin) <= dSize_Parent)
         dFade = Inside_Fade (dp3Head, dSize, dp3Eye);
      else
         dFade = Apparent_Fade (dp3Head, dSize, dp3Eye, ORBIT_APPARENT_FULL, ORBIT_APPARENT_DECADES);
   }
   else
   {
      double dLead = TRAIL_LEAD_MIN;
      double dEye  = dp3Eye.Distance (dp3Origin);
      double dFull = dSize_Parent;

      if (dRatio > 0.0)
         dLead = std::min (std::max (1.0 + std::log10 (dRatio / TRAIL_RATIO_REF) / TRAIL_RATIO_DECADES, TRAIL_LEAD_MIN), 1.0);

      double dStart = dFull * (1.0 + dLead);

      if (dEye <= dFull)
         dFade = 1.0;
      else if (dEye < dStart)
         dFade = (dStart - dEye) / (dStart - dFull);
   }

   return std::round (dFade * TRAIL_FADE_STEPS) / TRAIL_FADE_STEPS;
}

static double Trail_Fade (const TRAIL_BUILD& Trail_Build, const DPOINT3& dp3Eye)
{
   DPOINT3 dp3Origin = { Trail_Build.mParent.adElement[12], Trail_Build.mParent.adElement[13], Trail_Build.mParent.adElement[14] };

   return Orbit_Fade (dp3Origin, Trail_Build.dRatio, Trail_Build.dSize_Parent, Trail_Build.bApparent, Trail_Build.dp3Head, Trail_Build.dSize, dp3Eye);
}

// How far, in pixels, a drawn trail is from the trail a rebuild would draw now.
// The parent's motion, the body's phase along its orbit and the parent frame's
// turn bound how far any trail point moved; a camera move changes every point's
// tube thickness. Each point's thickness was set from its distance to the eye at
// build time, and no point's distance can have changed by more than the eye has
// moved since, so the worst point is the one that was nearest: the eye's move
// over that nearest distance bounds the thickness change. A zoom change alters
// the thickness by the change in its fraction. A trail never built, or built
// at another spread or length, has CURVE_UNBUILT_PX of drift. Metres.
static double Trail_Error (const TRAIL_BUILD& Trail_Build, const VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache, const DPOINT3& dp3Eye, double dPixelPerRad, double dTrailLength)
{
   double dError = CURVE_UNBUILT_PX;

   if (Trail_Cache.bBuilt  &&  Trail_Cache.dFactor == Trail_Build.dFactor  &&  Trail_Cache.dTrailLength == dTrailLength)
   {
      DPOINT3  dp3Origin = { Trail_Build.mParent.adElement[12], Trail_Build.mParent.adElement[13], Trail_Build.mParent.adElement[14] };
      DVECTOR3 dv3Head   = { Trail_Build.dp3Head.dX - dp3Origin.dX, Trail_Build.dp3Head.dY - dp3Origin.dY, Trail_Build.dp3Head.dZ - dp3Origin.dZ };

      DMATRIX33 dm33Basis = Mat4_Basis (Trail_Build.mParent);

      double dTurn = 0.0;
      for (int i = 0; i < 9; i++)
         dTurn = std::max (dTurn, std::fabs (dm33Basis.adElement[i] - Trail_Cache.dm33Basis.adElement[i]));

      double dShift   = dp3Eye.Distance (Trail_Cache.dp3Eye);
      double dNearWas = std::max (Trail_Cache.dEyeNear, 1.0e-6);
      double dNear    = std::max (dNearWas - dShift, 1.0e-6);

      double dMove    = dp3Origin.Distance (Trail_Cache.dp3Origin) + (dv3Head - Trail_Cache.dv3Head).Length () + dTurn * Trail_Cache.dReach;
      double dRatio   = std::max ((dNearWas + dShift) / dNearWas, dNearWas / dNear);
      double dShapePx = dMove / std::max (dNear, Trail_Cache.dReach * CURVE_NEAR_FLOOR) * dPixelPerRad;
      double dThickPx = 2.0 * dPixelPerRad * (Trail_Build.dScreenFrac * (dRatio - 1.0) + std::fabs (Trail_Build.dScreenFrac - Trail_Cache.dScreenFrac));

      dError = std::max (dShapePx, dThickPx);
   }

   return dError;
}

// The distance from dp3Point to the segment dv3A-dv3B. Metres.
static double Segment_Distance (const DPOINT3& dp3Point, const DPOINT3& dp3A, const DPOINT3& dp3B)
{
   double dABx = dp3B.dX - dp3A.dX, dABy = dp3B.dY - dp3A.dY, dABz = dp3B.dZ - dp3A.dZ;
   double dAPx = dp3Point.dX - dp3A.dX, dAPy = dp3Point.dY - dp3A.dY, dAPz = dp3Point.dZ - dp3A.dZ;
   double dLen2 = dABx * dABx + dABy * dABy + dABz * dABz;
   double dT    = (dLen2 > 0.0) ? std::min (std::max ((dAPx * dABx + dAPy * dABy + dAPz * dABz) / dLen2, 0.0), 1.0) : 0.0;

   DPOINT3 dp3Near = { dp3A.dX + dABx * dT, dp3A.dY + dABy * dT, dp3A.dZ + dABz * dT };

   return dp3Point.Distance (dp3Near);
}

// One point on a trail being built: where the orbit is at eccentric anomaly dE,
// carried through the parent's world transform. dT runs 0 at the head to 1 at
// the tail. Metres.
struct TRAIL_POINT
{
   double                        dE;
   double                        dT;
   DPOINT3                       dp3Position;
};

static TRAIL_POINT Trail_Point (const TRAIL_BUILD& Trail_Build, int64_t ttNow, double dE, double dT)
{
   TRAIL_POINT Point;
   Point.dE          = dE;
   Point.dT          = dT;
   Point.dp3Position = Trail_Build.mParent * (Trail_Build.pCelestial->OrbitTrailPoint (dE, Trail_Build.dq4Orbit).Vector () * Trail_Build.dFactor).Point ();

   return Point;
}

// Emits the segment from Point_A (already emitted) to Point_B, halving it while
// it is long against its camera distance (see TRAIL_SPLIT_RATIO). Each emitted
// point's tube radius is dScreenFrac of its own camera distance, tapered toward
// the tail.
static void Trail_Segment (const TRAIL_BUILD& Trail_Build, int64_t ttNow, const DPOINT3& dp3Eye, const TRAIL_POINT& Point_A, const TRAIL_POINT& Point_B, int nDepth, VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache, double& dEyeNear)
{
   double dLength = Point_A.dp3Position.Distance (Point_B.dp3Position);
   double dEye    = Segment_Distance (dp3Eye, Point_A.dp3Position, Point_B.dp3Position);

   if (nDepth < TRAIL_SPLIT_DEPTH  &&  Trail_Cache.aPoints.size () < TRAIL_POINT_MAX  &&  dLength > TRAIL_SPLIT_RATIO * dEye)
   {
      TRAIL_POINT Point_Mid = Trail_Point (Trail_Build, ttNow, 0.5 * (Point_A.dE + Point_B.dE), 0.5 * (Point_A.dT + Point_B.dT));

      Trail_Segment (Trail_Build, ttNow, dp3Eye, Point_A,   Point_Mid, nDepth + 1, Trail_Cache, dEyeNear);
      Trail_Segment (Trail_Build, ttNow, dp3Eye, Point_Mid, Point_B,   nDepth + 1, Trail_Cache, dEyeNear);
   }
   else
   {
      double dEyePoint = Point_B.dp3Position.Distance (dp3Eye);

      CURVE_POINT Curve_Point;
      Curve_Point.dp3Position = Point_B.dp3Position;
      Curve_Point.fRadius     = static_cast<float> (Trail_Build.dScreenFrac * dEyePoint * (1.0 - Point_B.dT));
      Trail_Cache.aPoints.push_back (Curve_Point);

      dEyeNear = std::min (dEyeNear, dEyePoint);
   }
}

// Builds a trail's points: the head on the body, then dTrailLength of the
// orbit (a share of a full turn) behind it, carried through the parent's world transform. Each point's
// tube radius is dScreenFrac of its own camera distance -- a constant on-screen
// thickness the whole length of the trail -- tapering toward the tail. Segments
// near the camera are split (see TRAIL_SPLIT_RATIO). Metres.
static void Trail_Compute (const TRAIL_BUILD& Trail_Build, int64_t ttNow, double dTrailLength, const DPOINT3& dp3Eye, VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache)
{
   DPOINT3 dp3Origin = { Trail_Build.mParent.adElement[12], Trail_Build.mParent.adElement[13], Trail_Build.mParent.adElement[14] };

   int    nTrailPoints = std::max (1, static_cast<int> (std::lround (TRAIL_SEGMENTS * dTrailLength)));
   double dReach       = Trail_Build.dp3Head.Distance (dp3Origin);

   Trail_Cache.aPoints.clear ();
   Trail_Cache.aPoints.reserve (nTrailPoints + 1);

   double dEyeNear = Trail_Build.dp3Head.Distance (dp3Eye);

   CURVE_POINT Curve_Point_Head;
   Curve_Point_Head.dp3Position = Trail_Build.dp3Head;
   Curve_Point_Head.fRadius     = static_cast<float> (Trail_Build.dScreenFrac * dEyeNear);
   Trail_Cache.aPoints.push_back (Curve_Point_Head);

   RMAP::MAP::MAP_OBJECT_CELESTIAL::ORBIT_POSITION pos;

   if (Trail_Build.pCelestial->PositionAtTick (ttNow, pos))
   {
      TRAIL_POINT Point_Prev = { pos.dE, 0.0, Trail_Build.dp3Head };

      for (int i = 1; i <= nTrailPoints; i++)
      {
         TRAIL_POINT Point_Next = Trail_Point (Trail_Build, ttNow, pos.dE - dTrailLength * TWO_PI * static_cast<double> (i) / static_cast<double> (nTrailPoints), static_cast<double> (i) / static_cast<double> (nTrailPoints));

         Trail_Segment (Trail_Build, ttNow, dp3Eye, Point_Prev, Point_Next, 0, Trail_Cache, dEyeNear);

         dReach     = std::max (dReach, Point_Next.dp3Position.Distance (dp3Origin));
         Point_Prev = Point_Next;
      }
   }

   Trail_Cache.dp3Origin    = dp3Origin;
   Trail_Cache.dv3Head      = { Trail_Build.dp3Head.dX - dp3Origin.dX, Trail_Build.dp3Head.dY - dp3Origin.dY, Trail_Build.dp3Head.dZ - dp3Origin.dZ };
   Trail_Cache.dReach       = dReach;
   Trail_Cache.dp3Eye       = dp3Eye;
   Trail_Cache.dEyeNear     = dEyeNear;
   Trail_Cache.dFactor      = Trail_Build.dFactor;
   Trail_Cache.dScreenFrac  = Trail_Build.dScreenFrac;
   Trail_Cache.dTrailLength = dTrailLength;
   Trail_Cache.bBuilt       = true;
   Trail_Cache.dm33Basis    = Mat4_Basis (Trail_Build.mParent);
}

// Decides each gathered trail's strength, rebuilds the most-drifted visible
// trails within the frame's budget (see TRAIL_BUILD_BUDGET), and emits every
// visible built trail relative to the camera, its colour scaled by its
// strength. A trail not rebuilt is re-emitted from its cache unchanged. Inside a
// body's atmosphere, or at a trail length of 0, no trail is drawn. vEye and the
// cache are world metres.
static void Trails_Build (const std::vector<TRAIL_BUILD>& aTrail_Build, VIEWPORT::COMPOSITOR_STATE& rState, int64_t ttNow, const DPOINT3& dp3Eye, const DPOINT3& dp3Submit, double dPixelPerRad, double dTrailLength, bool bAtmosphere, std::vector<CURVE_DATA>& aCurve_Data)
{
   struct TRAIL_STALE
   {
      size_t   nIx;
      double   dError;
   };

   std::vector<VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE*> apTrail_Cache (aTrail_Build.size (), nullptr);
   std::vector<double>                                   adFade (aTrail_Build.size (), 0.0);
   std::vector<TRAIL_STALE>                              aStale;

   for (size_t i = 0; i < aTrail_Build.size (); i++)
   {
      VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache = rState.m_mapTrail[aTrail_Build[i].qwKey];
      Trail_Cache.nFrame = rState.m_nFrame;
      apTrail_Cache[i]   = &Trail_Cache;

      if (!bAtmosphere  &&  dTrailLength > 0.0)
         adFade[i] = Trail_Fade (aTrail_Build[i], dp3Eye);

      if (adFade[i] > 0.0)
      {
         double dError = Trail_Error (aTrail_Build[i], Trail_Cache, dp3Eye, dPixelPerRad, dTrailLength);
         if (dError >= TRAIL_PREBUILD_PX)
            aStale.push_back ({ i, dError });
      }
   }

   size_t nBuild = std::min (aStale.size (), static_cast<size_t> (TRAIL_BUILD_BUDGET));
   std::partial_sort (aStale.begin (), aStale.begin () + nBuild, aStale.end (), [] (const TRAIL_STALE& a, const TRAIL_STALE& b) { return a.dError > b.dError; });

   for (size_t i = 0; i < nBuild; i++)
      Trail_Compute (aTrail_Build[aStale[i].nIx], ttNow, dTrailLength, dp3Eye, *apTrail_Cache[aStale[i].nIx]);

   for (size_t i = 0; i < aTrail_Build.size (); i++)
   {
      const VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache = *apTrail_Cache[i];

      if (adFade[i] > 0.0  &&  Trail_Cache.bBuilt)
      {
         CURVE_DATA Curve_Data;
         Curve_Data.qwKey    = aTrail_Build[i].qwKey;
         Curve_Data.rgbColor = aTrail_Build[i].rgbColor * static_cast<float> (adFade[i]);
         Curve_Data.aPoints.reserve (Trail_Cache.aPoints.size ());
         for (const CURVE_POINT& Point : Trail_Cache.aPoints)
         {
            CURVE_POINT Curve_Point;
            Curve_Point.dp3Position = Submit_Relative (dp3Submit, Point.dp3Position);
            Curve_Point.fRadius     = Point.fRadius;
            Curve_Data.aPoints.push_back (Curve_Point);
         }
         aCurve_Data.push_back (std::move (Curve_Data));
      }
   }
}

// The barycenter a surface orbits is the origin of the frame its nearest
// ORBITING ancestor moves in -- NOT its immediate parent (for Earth that is
// essentially the Earth centre), and not simply the nearest system (a moon may
// carry its own orbit directly under its planet's system). Climb to the first
// ancestor with an orbit and return THAT node's parent: Earth's surface -> Earth
// System (orbits) -> the solar-system root; the Moon's surface -> the Moon or its
// moon system (orbits) -> Earth's planet system. Returns null when no orbiting
// ancestor has a parent.
static NODE* Barycenter_Owner (NODE* pSurface)
{
   NODE* pOwner = nullptr;
   NODE* pWalk  = pSurface ? pSurface->Parent () : nullptr;
   bool  bFound = false;

   while (pWalk  &&  !bFound)
   {
      RMAP::MAP::MAP_OBJECT* pObj = pWalk->Map_Object ();

      if (pObj  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->HasOrbit ()  &&  !Node_IsRoot (pWalk))
      {
         pOwner = pWalk->Parent ();
         bFound = true;
      }

      pWalk = pWalk->Parent ();
   }

   return pOwner;
}

// A system's body: its first star, planet, moon or debris child, or null
// while none is streamed in.
static NODE* System_Body (NODE* pSystem)
{
   NODE* pBody = nullptr;

   for (int i = 0; i < pSystem->Node_Count ()  &&  !pBody; i++)
   {
      NODE* pChild      = pSystem->Child (i);
      int   nType_Child = Node_CelestialType (pChild);
      if (nType_Child == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
      ||  nType_Child == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
      ||  nType_Child == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
      ||  nType_Child == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
         pBody = pChild;
   }

   return pBody;
}

static const NODE* Region_Key (NODE* pNode);

// A label's name: its body's, or while the body is not streamed in, its
// system's without a trailing " System".
static std::string Label_Name (NODE* pSystem, NODE* pBody)
{
   static const std::string sSuffix = " System";

   std::string sName = pBody ? pBody->Name () : std::string ();

   if (sName.empty ())
   {
      sName = pSystem->Name ();

      if (sName.size () > sSuffix.size ()  &&  sName.compare (sName.size () - sSuffix.size (), sSuffix.size (), sSuffix) == 0)
         sName.resize (sName.size () - sSuffix.size ());
   }

   return sName;
}

// A node's bounding radius in its own frame, in metres (see Bound_Radius); 0
// when it has no bound.
static double Node_Bound (NODE* pNode)
{
   double                 dBound = 0.0;
   RMAP::MAP::MAP_OBJECT* pObj   = pNode->Map_Object ();

   if (pObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pObj->GetPOD (Pod);

      dBound = Bound_Radius (pObj, Pod);
   }

   return std::isfinite (dBound) ? dBound : 0.0;
}

// The radius a model node is gated on: its own bound, else a guess from its
// nearest ancestor that has one (see RESOURCE_GUESS_FILL), else -1.
static double Model_Radius (NODE* pNode)
{
   double dRadius = Node_Bound (pNode);

   if (dRadius <= 0.0)
   {
      NODE*  pAncestor = pNode->Parent ();
      double dBound    = 0.0;

      while (pAncestor  &&  (dBound = Node_Bound (pAncestor)) <= 0.0)
         pAncestor = pAncestor->Parent ();

      dRadius = pAncestor ? dBound * RESOURCE_GUESS_FILL / std::cbrt (static_cast<double> (std::max (1, pAncestor->Node_Count ()))) : -1.0;
   }

   return dRadius;
}

// glTF Y-up to Z-up is Rx(+90), (x, y, z) -> (x, -z, y). Its inverse cancels
// that conversion when a tileset says its content is already Z-up.
static DMATRIX44 Mat4_Gltf_ZUp_Inverse ()
{
   DMATRIX44 m = {};

   m.adElement[0]  = 1.0;
   m.adElement[6]  = -1.0;
   m.adElement[9]  = 1.0;
   m.adElement[15] = 1.0;

   return m;
}

typedef std::unordered_map<std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD> TILE_HOLD_MAP;

struct TILE_CANDIDATE
{
   std::string sUrl;
   double      dPriority;
};

struct TILE_QUERY
{
   VIEWPORT::COMPOSITOR_STATE*            pState;
   RESOURCE_MANAGER*                      pManager;
   CACHE*                                 pCache;
   TILE_HOLD_MAP*                         pmapHold;
   std::chrono::steady_clock::time_point  tpNow;
   std::vector<TILE_CANDIDATE>            aCandidate;
   const VIEWPORT::RENDERER*              pRenderer;
   const NODE*                            pNode;
};

// Every draw of a loaded tile, as Tileset_Emit submits it, is in the
// renderer's scene. A draw clipped away entirely, not drawable, or skinned, is
// not counted.
static bool Tile_OnScreen (const VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile, const VIEWPORT::RENDERER* pRenderer, const NODE* pNode)
{
   bool bShown = true;

   if (pRenderer  &&  Tile.Hold.pResource  &&  Tile.Hold.pResource->eKind == kRESOURCE_KIND_MODEL  &&  Tile.Hold.pResource->pModel)
   {
      const GLTF_RENDER_MODEL* pModel = Tile.Hold.pResource->pModel;

      if (Tile.aDrawIx.size () < pModel->aMesh.size ())
         bShown = false;

      for (size_t nMesh = 0; bShown  &&  nMesh < pModel->aMesh.size (); nMesh++)
      {
         const MESH_DATA* pSrc = &pModel->aMesh[nMesh];

         if (nMesh < Tile.aCut.size ()  &&  Tile.aCut[nMesh]  &&  Tile.aCut[nMesh]->bCut)
            pSrc = &Tile.aCut[nMesh]->Mesh;

         if (pSrc->nSkin < 0  &&  Mesh_IsDrawable (*pSrc)  &&  !pRenderer->Mesh_Shown (pNode, Tile.aDrawIx[nMesh]))
            bShown = false;
      }
   }

   return bShown;
}

// A URL this node already holds is asked again; any other is a candidate,
// started after the walk if the node has a load slot free for it.
static eTILESET_CONTENT Tile_Content (const std::string& sUrl, double dPriority, const TILESET** ppTileset, void* pUser)
{
   TILE_QUERY*             pQuery = static_cast<TILE_QUERY*> (pUser);
   TILE_HOLD_MAP::iterator it     = pQuery->pmapHold->find (sUrl);
   eTILESET_CONTENT        eKind  = kTILESET_CONTENT_PENDING;

   *ppTileset = nullptr;

   if (it != pQuery->pmapHold->end ())
   {
      VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile      = it->second;
      const RESOURCE*                        pResource = Tile.Hold.pResource ? Tile.Hold.pResource : pQuery->pManager->Want (Tile.Hold, pQuery->pCache, sUrl, kRESOURCE_READ_TILE);

      // A prefetched sibling is kept loading but is not on screen. It still
      // counts against the load slots; tiles in view take those slots first.
      if (dPriority < TILESET_SIBLING_PRIORITY)
         Tile.Hold.nFrame = pQuery->pState->m_nFrame;
      Tile.tpAsked = pQuery->tpNow;

      if (pResource  &&  pResource->eKind == kRESOURCE_KIND_MODEL)
         eKind = kTILESET_CONTENT_MODEL;
      else if (pResource  &&  pResource->eKind == kRESOURCE_KIND_TILESET  &&  pResource->pTileset != nullptr)
      {
         *ppTileset = pResource->pTileset;
         eKind = kTILESET_CONTENT_TILESET;
      }
      else if (pResource)
         eKind = kTILESET_CONTENT_OTHER;
   }
   else
      pQuery->aCandidate.push_back ({ sUrl, dPriority, });

   return eKind;
}

static bool Tile_Held (const std::string& sUrl, void* pUser)
{
   TILE_QUERY*             pQuery = static_cast<TILE_QUERY*> (pUser);
   TILE_HOLD_MAP::iterator it     = pQuery->pmapHold->find (sUrl);
   bool                    bHeld  = false;

   if (it != pQuery->pmapHold->end ()  &&  it->second.Hold.pResource != nullptr  &&  it->second.Hold.pResource->eKind == kRESOURCE_KIND_MODEL)
      bHeld = true;

   return bHeld;
}

// False only for a tile that was the selection last frame, for less than
// TILESET_SHOW_WAIT_FRAMES, and is not yet on screen.
static bool Tile_Shown (const std::string& sUrl, void* pUser)
{
   TILE_QUERY*             pQuery = static_cast<TILE_QUERY*> (pUser);
   TILE_HOLD_MAP::iterator it     = pQuery->pmapHold->find (sUrl);
   bool                    bShown = true;

   if (it != pQuery->pmapHold->end ())
   {
      const VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile   = it->second;
      const uint64_t                               nFrame = pQuery->pState->m_nFrame;

      if (Tile.nFrameDrawn != 0  &&  Tile.nFrameDrawn + 1 == nFrame  &&  nFrame - Tile.nFrameSelected <= TILESET_SHOW_WAIT_FRAMES)
         bShown = Tile_OnScreen (Tile, pQuery->pRenderer, pQuery->pNode);
   }

   return bShown;
}

// The share of the half field of view the tile frustum reaches past the
// screen on every side, so a tile starts loading before a turn brings it in:
// about 7.5 degrees at the default zoom. It narrows with the view, so a
// zoomed-in view does not select several times what it shows.
static constexpr double TILE_FRUSTUM_PAD = 0.25;

// The view frustum in world metres: four side planes through the eye and a
// near plane through it, normals pointing in.
static void Tile_Frustum (const DPOINT3& dp3Eye, const CAMERA_DATA& Camera, TILESET_FRUSTUM& Frustum)
{
   DVECTOR3 dv3Forward = Vec3_Unit (Camera.dv3Direction, { 1.0, 0.0, 0.0 });
   DVECTOR3 dv3Up      = Camera_ScreenUp (Camera.dv3Direction, Camera.dv3Up);
   DVECTOR3 dv3Right   = Vec3_Unit (dv3Forward.Cross (dv3Up), { 0.0, 1.0, 0.0 });
   double   dPad    = TILE_FRUSTUM_PAD * static_cast<double> (Camera.fFovY) * 0.5;
   double   dHalfY  = std::min (static_cast<double> (Camera.fFovY) * 0.5 + dPad, 1.5);
   double   dHalfX  = std::atan (std::tan (static_cast<double> (Camera.fFovY) * 0.5) * static_cast<double> (Camera.fAspect)) + dPad;
   double   dTanY   = std::tan (dHalfY);
   double   dTanX   = std::tan (std::min (dHalfX, 1.5));
   DVECTOR3 adv3Normal[5] =
   {
      dv3Forward * dTanX + dv3Right * -1.0,
      dv3Forward * dTanX + dv3Right,
      dv3Forward * dTanY + dv3Up * -1.0,
      dv3Forward * dTanY + dv3Up,
      dv3Forward,
   };

   Frustum.nPlane = 5;
   for (int i = 0; i < Frustum.nPlane; i++)
   {
      DVECTOR3 dv3Normal = Vec3_Unit (adv3Normal[i], dv3Forward);

      Frustum.adPlane[i][0] = dv3Normal.dX;
      Frustum.adPlane[i][1] = dv3Normal.dY;
      Frustum.adPlane[i][2] = dv3Normal.dZ;
      Frustum.adPlane[i][3] = -dv3Normal.Dot (dp3Eye.Vector ());
   }
}

static bool Url_Has_Query (const std::string& sUrl, const char* szName)
{
   UrlResolve::PARTS Parts = UrlResolve::Parse (sUrl);
   std::string       sParam;

   return Parts.bQuery  &&  UrlResolve::Query_Find (Parts.sQuery, szName, sParam);
}

static bool Url_Session_Is (const std::string& sUrl, const std::string& sSession)
{
   UrlResolve::PARTS Parts = UrlResolve::Parse (sUrl);
   std::string       sParam;
   bool              bMatch = false;

   if (Parts.bQuery  &&  UrlResolve::Query_Find (Parts.sQuery, "session", sParam))
   {
      size_t nEq = sParam.find ('=');

      bMatch = (nEq != std::string::npos  &&  sParam.compare (nEq + 1, std::string::npos, sSession) == 0);
   }

   return bMatch;
}

static bool Tileset_Has_Session (const TILESET& Tileset, const std::string& sSession)
{
   bool bFound = false;

   for (size_t nTile = 0; !bFound  &&  nTile < Tileset.aTile.size (); nTile++)
   {
      const std::vector<std::string>& aContent = Tileset.aTile[nTile].aContent;

      for (size_t nUrl = 0; !bFound  &&  nUrl < aContent.size (); nUrl++)
         bFound = Url_Session_Is (aContent[nUrl], sSession);
   }

   return bFound;
}

// A refused session (HTTP 400 on a tile URL that carries it). The tileset that
// issued the session, the one whose own URL has no session, is dropped from
// the cache and from this frame's holds so the next frame fetches a new one.
// Tiles already loaded stay. A tileset is refetched at most once a minute.
static void Session_Recover (VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, SNEEZE::ENGINE* pEngine)
{
   std::vector<std::string> aSession;

   pResource_Manager->Session_Take (aSession);

   for (const std::string& sSession : aSession)
   {
      for (auto it = rState.m_mapHold.begin (); it != rState.m_mapHold.end ();)
      {
         RESOURCE_HOLD&  Hold      = it->second;
         const RESOURCE* pResource = Hold.pResource;
         bool            bHttp     = (Hold.sUrl.compare (0, 8, "https://") == 0  ||  Hold.sUrl.compare (0, 7, "http://") == 0);
         bool            bRoot     = pResource  &&  pResource->eKind == kRESOURCE_KIND_TILESET  &&  pResource->pTileset
                                  &&  bHttp  &&  !Url_Has_Query (Hold.sUrl, "session")
                                  &&  Tileset_Has_Session (*pResource->pTileset, sSession);

         if (bRoot  &&  Hold.pCache  &&  pResource_Manager->Session_Refresh (Hold.sUrl))
         {
            pEngine->Log (IENGINE::kLOGLEVEL_Warning, "RESOURCE", "session expired; refetching " + Hold.sUrl);
            Hold.pCache->Discard (Hold.sUrl);
            pResource_Manager->Release (Hold);
            it = rState.m_mapHold.erase (it);
         }
         else
            ++it;
      }

      for (auto itNode = rState.m_mapHold_Tile.begin (); itNode != rState.m_mapHold_Tile.end ();)
      {
         for (auto it = itNode->second.begin (); it != itNode->second.end ();)
         {
            const RESOURCE* pResource = it->second.Hold.pResource;
            bool            bSession  = Url_Session_Is (it->first, sSession);
            bool            bDrop     = bSession  &&  (pResource == nullptr  ||  pResource->eKind == kRESOURCE_KIND_TILESET);

            if (bDrop)
            {
               pResource_Manager->Release (it->second.Hold);
               it = itNode->second.erase (it);
            }
            else
               ++it;
         }

         if (itNode->second.empty ())
            itNode = rState.m_mapHold_Tile.erase (itNode);
         else
            ++itNode;
      }
   }
}

// Walks a 3D Tiles tileset for this node and draws the GLBs the camera's
// distance selects. Each content URL is its own hold, asked again every frame
// it is still wanted. New loads start nearest first, while fewer than
// TILESET_LOAD_MAX of this node's are loading. A sibling just outside the
// view counts against that cap, so in-view tiles take the slots first.
static void Tileset_Emit (const MODEL_BUILD& Model_Build, const TILESET& Tileset, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, const VIEWPORT::RENDERER* pRenderer, bool bStreaming, const DPOINT3& dp3Eye, double dPixelPerRad, double dAltitude, const TILESET_FRUSTUM* pFrustum, const std::vector<CUT_PRISM>& aCut, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
{
   NODE*          pNode      = Model_Build.pNode;
   FABRIC*        pFabric    = pNode->Fabric ();
   CONTAINER*     pContainer = pFabric ? pFabric->Container () : nullptr;
   TILE_HOLD_MAP& mapHold    = rState.m_mapHold_Tile[pNode];
   TILE_QUERY     Query;
   std::vector<TILESET_DRAW> aDraw;
   double         dReach     = 0.0;
   int            nLoading   = 0;

   Query.pState   = &rState;
   Query.pManager = pResource_Manager;
   Query.pCache   = pContainer ? pContainer->Cache () : nullptr;
   Query.pmapHold = &mapHold;
   Query.tpNow    = std::chrono::steady_clock::now ();
   Query.pRenderer = pRenderer;
   Query.pNode    = pNode;

   Tileset_Select (Tileset, Model_Build.mWorld, &dp3Eye, dPixelPerRad, rState.m_dTile_Sse, Body_Occluder (pNode), dAltitude, pFrustum, Tile_Content, Tile_Held, Tile_Shown, &Query, aDraw, &dReach, bStreaming);
   if (dReach > dMaxReach)
      dMaxReach = dReach;

   for (std::pair<const std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD>& Entry : mapHold)
   {
      RESOURCE_HOLD& Hold = Entry.second.Hold;

      if (Hold.pResource == nullptr  &&  Hold.nFrame != rState.m_nFrame)
         pResource_Manager->Want (Hold, Query.pCache, Entry.first, kRESOURCE_READ_TILE);
      // A sibling asked this frame is still loading even though it does not
      // stamp nFrame. A load the selection has turned away from keeps an
      // older tpAsked and does not take a slot.
      if (Hold.pResource == nullptr  &&  !pResource_Manager->IsFailed (Hold)  &&  (Hold.nFrame == rState.m_nFrame  ||  Entry.second.tpAsked == Query.tpNow))
         nLoading++;
   }

   std::stable_sort (Query.aCandidate.begin (), Query.aCandidate.end (), [] (const TILE_CANDIDATE& a, const TILE_CANDIDATE& b) { return a.dPriority < b.dPriority; });

   for (const TILE_CANDIDATE& Candidate : Query.aCandidate)
   {
      if (nLoading < TILESET_LOAD_MAX  &&  mapHold.count (Candidate.sUrl) == 0)
      {
         VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = mapHold[Candidate.sUrl];

         pResource_Manager->Want (Tile.Hold, Query.pCache, Candidate.sUrl, kRESOURCE_READ_TILE);
         Tile.tpAsked = Query.tpNow;
         if (Candidate.dPriority < TILESET_SIBLING_PRIORITY)
            Tile.Hold.nFrame = rState.m_nFrame;
         if (Tile.Hold.pResource == nullptr)
            nLoading++;
      }
   }

   auto Emit = [&] (VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile, const DMATRIX44& mTile)
   {
      const GLTF_RENDER_MODEL* pModel = Tile.Hold.pResource->pModel;
      size_t                   nMesh  = 0;

      while (Tile.aDrawIx.size () < pModel->aMesh.size ())
      {
         Tile.aDrawIx.push_back (rState.m_nTileDraw_Next++);
         if (rState.m_nTileDraw_Next == 0)
            rState.m_nTileDraw_Next = 1;
      }

      for (const MESH_DATA& draw : pModel->aMesh)
      {
         DMATRIX44 mLocal = draw.mWorld.Double ();

         MESH_BUILD mb;
         mb.mWorld         = mTile * mLocal;
         mb.pSrc           = &draw;
         mb.pInstanceOwner = (draw.nSkin >= 0) ? nullptr : pNode;
         mb.nDrawIx        = Tile.aDrawIx[nMesh];
         mb.bTile          = true;

         if (!aCut.empty ())
         {
            uint64_t               qwCut = Cut_Key (aCut);
            std::vector<DMATRIX44> aCutRel;

            Cut_Relative (mTile, aCut, aCutRel);

            bool bRecut  = Tile.qwCut != qwCut  ||  Tile.aCut.size () != pModel->aMesh.size ()  ||  Cut_Moved (Tile.aCutRel, aCutRel);
            bool bBudget = false;

            // A tile not on screen is clipped at once, so it never uploads
            // uncut and then again cut.
            if (bRecut  &&  Tile.nFrameDrawn != 0  &&  pRenderer  &&  Tile_OnScreen (Tile, pRenderer, pNode))
            {
               if (rState.m_nFrame_Cut != rState.m_nFrame)
               {
                  rState.m_nFrame_Cut = rState.m_nFrame;
                  rState.m_nCut_Left  = TILESET_CUT_PER_FRAME;
               }
               bBudget = true;
               if (rState.m_nCut_Left == 0)
                  bRecut = false;
            }

            if (bRecut)
            {
               bool bTouched = false;

               Tile.aCut.clear ();
               Tile.aCut.resize (pModel->aMesh.size ());
               Tile.qwCut   = qwCut;
               Tile.aCutRel = aCutRel;

               for (size_t nCut = 0; nCut < pModel->aMesh.size (); nCut++)
               {
                  DMATRIX44 mLocal_Cut;
                  DMATRIX44 mWorld_Cut;

                  mLocal_Cut = pModel->aMesh[nCut].mWorld.Double ();

                  mWorld_Cut = mTile * mLocal_Cut;
                  Tile.aCut[nCut] = std::make_unique<CUT_MESH> ();
                  Cut_Mesh (pModel->aMesh[nCut], mWorld_Cut, aCut, *Tile.aCut[nCut]);
                  if (Tile.aCut[nCut]->bCut)
                     bTouched = true;
               }

               if (bBudget  &&  bTouched)
                  rState.m_nCut_Left--;
            }

            if (nMesh < Tile.aCut.size ()  &&  Tile.aCut[nMesh]  &&  Tile.aCut[nMesh]->bCut)
               mb.pSrc = &Tile.aCut[nMesh]->Mesh;
         }

         if (Mesh_IsDrawable (*mb.pSrc))
            aMesh.push_back (mb);
         nMesh++;
      }

      DPOINT3 dp3Center  = mTile * pModel->dp3Center;
      double  dMeshReach = dp3Center.Vector ().Length () + pModel->dRadius * Mat4_Scale (mTile);
      if (dMeshReach > dMaxReach)
         dMaxReach = dMeshReach;
   };

   auto Loaded = [] (const VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile)
   {
      return Tile.Hold.pResource != nullptr  &&  Tile.Hold.pResource->eKind == kRESOURCE_KIND_MODEL  &&  Tile.Hold.pResource->pModel != nullptr;
   };

   bool bPending = false;

   for (const TILESET_DRAW& Draw : aDraw)
   {
      TILE_HOLD_MAP::iterator it = mapHold.find (Draw.sUrl);

      if (it != mapHold.end ()  &&  Loaded (it->second))
      {
         VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile  = it->second;
         DMATRIX44                              mTile = Draw.bContentZUp ? (Draw.mWorld * Mat4_Gltf_ZUp_Inverse ()) : Draw.mWorld;

         Emit (Tile, mTile);
         if (Tile.nFrameDrawn == 0  ||  Tile.nFrameDrawn + 1 != rState.m_nFrame)
            Tile.nFrameSelected = rState.m_nFrame;
         if (!bPending  &&  !Tile_OnScreen (Tile, pRenderer, pNode))
            bPending = true;
         Tile.nFrameDrawn  = rState.m_nFrame;
         // Relative to the tileset node. The node turns with its parent, and a
         // world matrix saved from this frame would stay put while the Earth
         // turned, so the tile would sweep off to the west.
         Tile.mDrawn       = Model_Build.mWorld.Inverse () * Draw.mWorld;
         Tile.bDrawnZUp    = Draw.bContentZUp;
      }
   }

   // A tile the selection has just replaced stays up a few frames, so the
   // renderer can admit its replacement before the old one goes. It is
   // lowered towards the tileset origin by a fraction of its own radius, so
   // the replacement covers it instead of the two surfaces shivering against
   // each other. The whole tile is scaled about the origin so that its centre
   // moves by exactly the drop, whatever the body's size.
   const DPOINT3 dp3Origin = { Model_Build.mWorld.adElement[12], Model_Build.mWorld.adElement[13], Model_Build.mWorld.adElement[14] };
   size_t        nBytes_Linger = 0;

   uint64_t& nAllShown = rState.m_mapTile_Shown[pNode];

   if (!bPending)
      nAllShown = rState.m_nFrame;

   for (std::pair<const std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD>& Entry : mapHold)
   {
      VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = Entry.second;
      const uint64_t                         nAge = rState.m_nFrame - Tile.nFrameDrawn;
      const bool                             bLinger = nAge <= TILESET_LINGER_FRAMES  ||  (nAge <= TILESET_LINGER_STREAM_FRAMES  &&  nAllShown <= Tile.nFrameDrawn);

      if (Tile.nFrameDrawn != 0  &&  Tile.nFrameDrawn != rState.m_nFrame  &&  bLinger  &&  Loaded (Tile)  &&  Tile_OnScreen (Tile, pRenderer, pNode))
      {
         DMATRIX44 mHeld = Model_Build.mWorld * Tile.mDrawn;
         DMATRIX44 mTile = Tile.bDrawnZUp ? (mHeld * Mat4_Gltf_ZUp_Inverse ()) : mHeld;
         double    dDrop = Tile.Hold.pResource->pModel->dRadius * Mat4_Scale (mTile) * TILESET_LINGER_DROP_FRAC;

         if (dDrop < TILESET_LINGER_DROP_MIN_M)
            dDrop = TILESET_LINGER_DROP_MIN_M;
         if (dDrop > TILESET_LINGER_DROP_MAX_M)
            dDrop = TILESET_LINGER_DROP_MAX_M;

         // A tile within a couple of drops of the origin is left where it is.
         const double dReach = (mTile * Tile.Hold.pResource->pModel->dp3Center).Distance (dp3Origin);
         const double dLower = (dReach > 2.0 * dDrop) ? (1.0 - dDrop / dReach) : 1.0;

         for (int nCol = 0; nCol < 3; nCol++)
         {
            for (int nRow = 0; nRow < 3; nRow++)
               mTile.adElement[nCol * 4 + nRow] *= dLower;
         }
         mTile.adElement[12] = dp3Origin.dX + dLower * (mTile.adElement[12] - dp3Origin.dX);
         mTile.adElement[13] = dp3Origin.dY + dLower * (mTile.adElement[13] - dp3Origin.dY);
         mTile.adElement[14] = dp3Origin.dZ + dLower * (mTile.adElement[14] - dp3Origin.dZ);

         Emit (Tile, mTile);
         Tile.Hold.nFrame = rState.m_nFrame;
         nBytes_Linger   += Tile.Hold.pResource->nBytes;
      }
   }

   // A parent kept underneath its children stays asked while those children
   // are still being admitted, so a child that has not arrived can fall back
   // to it. Once the renderer has admitted the replacement, the parent is no
   // longer asked and joins the spare holds.
   if (!bStreaming  &&  !bPending)
   {
      for (std::pair<const std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD>& Entry : mapHold)
      {
         VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = Entry.second;
         bool bLinger = Tile.nFrameDrawn != 0  &&  Tile.nFrameDrawn != rState.m_nFrame  &&  rState.m_nFrame - Tile.nFrameDrawn <= TILESET_LINGER_FRAMES;

         if (Tile.Hold.nFrame == rState.m_nFrame  &&  Tile.Hold.pResource != nullptr  &&  Tile.nFrameDrawn != rState.m_nFrame  &&  !bLinger)
            Tile.Hold.nFrame = 0;
      }
   }

   // What the selection asks for this frame, lingering tiles aside, drives
   // the tile cutoff (Tile_Sse_Adjust).
   size_t nBytes_Asked = 0;

   for (std::pair<const std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD>& Entry : mapHold)
   {
      if (Entry.second.Hold.nFrame == rState.m_nFrame  &&  Entry.second.Hold.pResource != nullptr)
         nBytes_Asked += Entry.second.Hold.pResource->nBytes;
   }

   rState.m_nTile_Bytes_Select += nBytes_Asked - std::min (nBytes_Asked, nBytes_Linger);
}

// glTF 2.1 external assets of a model already in hand. A node with a bounding
// sphere is fetched only once that sphere is large enough on screen; without
// one it is fetched with the model. Packaged assets are already in the model's
// draws. Nesting stops at 8, and a URL already in the chain is skipped. A
// child's draw indices come from its slot's path in the model tree (nBase is
// the parent slot's), not from emit order, so one child arriving late never
// renumbers another's renderer instances. The top bit keeps them clear of a
// model's own indices.
// Most external assets one model node asks for in a frame, over all depths.
#define EXTERNAL_FETCH_MAX 1024

static uint32_t External_Slot (uint32_t nBase, size_t nSlot)
{
   uint32_t nHash = (nBase ^ static_cast<uint32_t> (nSlot + 1)) * 16777619u;

   nHash = (nHash ^ (nHash >> 15)) * 2246822519u;
   nHash = nHash ^ (nHash >> 13);

   return nHash | 0x80000000u;
}

static void External_Emit (NODE* pNode, const GLTF_RENDER_MODEL* pModel, const DMATRIX44& mParent, const std::string& sBase, std::vector<std::string>& aChain, int nDepth, uint32_t nBase, int& nBudget, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, const DPOINT3& dp3Eye, double dPixelPerRad, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
{
   if (pModel != nullptr  &&  pNode != nullptr  &&  nDepth < 8)
   {
      FABRIC*    pFabric    = pNode->Fabric ();
      CONTAINER* pContainer = pFabric ? pFabric->Container () : nullptr;
      CACHE*     pCache     = pContainer ? pContainer->Cache () : nullptr;

      for (size_t nSlot = 0; nSlot < pModel->aExternal.size (); nSlot++)
      {
         const GLTF_RENDER_MODEL::GLTF_EXTERNAL_DRAW& draw = pModel->aExternal[nSlot];

         if (!draw.sUrl.empty ())
         {
            const std::string sUrl  = UrlResolve::Resolve (sBase, draw.sUrl);
            bool              bCycle = false;

            for (const std::string& sSeen : aChain)
            {
               if (sSeen == sUrl)
                  bCycle = true;
            }

            if (!bCycle  &&  !sUrl.empty ())
            {
               const bool bHeld = rState.m_mapHold_External.count (pNode) != 0  &&  rState.m_mapHold_External.find (pNode)->second.count (sUrl) != 0;
               bool       bAsk  = !draw.bVolume  ||  draw.dRadius <= 0.0;

               if (!bAsk)
               {
                  DPOINT3 dp3Center = draw.dp3Center;
                  const double dMinPx = MODEL_MIN_PX * (bHeld ? PIXEL_GATE_HYSTERESIS : 1.0);

                  dp3Center = mParent * dp3Center;
                  bAsk = Sphere_Pixels (draw.dRadius * Mat4_Scale (mParent), dp3Center.Distance (dp3Eye), dPixelPerRad) >= dMinPx;
               }

               if (bAsk  &&  nBudget > 0)
               {
                  nBudget--;

                  RESOURCE_HOLD&  Hold      = rState.m_mapHold_External[pNode][sUrl];
                  const RESOURCE* pResource = pResource_Manager->Want (Hold, pCache, sUrl, kRESOURCE_READ_CONTENT);

                  Hold.nFrame = rState.m_nFrame;

                  if (pResource  &&  pResource->eKind == kRESOURCE_KIND_MODEL  &&  pResource->pModel != nullptr)
                  {
                     const GLTF_RENDER_MODEL* pChild = pResource->pModel;
                     DMATRIX44                mPlace = mParent * draw.mInstance;
                     const uint32_t           nSlotBase = External_Slot (nBase, nSlot);
                     uint32_t                 nDraw     = nSlotBase;

                     for (const MESH_DATA& src : pChild->aMesh)
                     {
                        DMATRIX44 mLocal = src.mWorld.Double ();

                        MESH_BUILD mb;

                        mb.mWorld         = mPlace * mLocal;
                        mb.pSrc           = &src;
                        mb.pInstanceOwner = pNode;
                        mb.nDrawIx        = nDraw++;
                        aMesh.push_back (mb);
                     }

                     DPOINT3 dp3Center = mPlace * pChild->dp3Center;
                     const double dReach = dp3Center.Vector ().Length () + pChild->dRadius * Mat4_Scale (mPlace);

                     if (dReach > dMaxReach)
                        dMaxReach = dReach;

                     aChain.push_back (sUrl);
                     External_Emit (pNode, pChild, mPlace, sUrl, aChain, nDepth + 1, nSlotBase, nBudget, rState, pResource_Manager, dp3Eye, dPixelPerRad, aMesh, dMaxReach);
                     aChain.pop_back ();
                  }
               }
            }
         }
      }
   }
}

// Draws a gathered model node once it is big enough: its own model, or its
// resource from the resource manager once that has been built as a model,
// with any VRMA animation retargeted onto it. A node too small to draw is not
// asked for; its holds are released at the end of the frame.
static void Model_Emit (const MODEL_BUILD& Model_Build, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, VIEWPORT* pViewport, bool bStreaming, const DPOINT3& dp3Eye, double dPixelPerRad, double dAltitude, const TILESET_FRUSTUM* pFrustum, bool bPoseReady, const std::vector<CUT_PRISM>& aCut, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
{
   NODE*           pNode     = Model_Build.pNode;
   const RESOURCE* pResource = pNode->Model_Own ();

   // A fabric hides a mesh by scaling its node to zero. The node-owned model
   // skips the size gate, so the draw has to drop it here.
   if (Mat4_Scale (Model_Build.mWorld) <= 0.0)
      return;

   if (pResource == nullptr)
   {
      DPOINT3 dp3Center = { Model_Build.mWorld.adElement[12], Model_Build.mWorld.adElement[13], Model_Build.mWorld.adElement[14] };
      double  dMinPx    = MODEL_MIN_PX * (rState.m_mapHold.count (Model_Build.qwKey) ? PIXEL_GATE_HYSTERESIS : 1.0);

      if (Model_Build.dRadiusM < 0.0  ||  Sphere_Pixels (Model_Build.dRadiusM, dp3Center.Distance (dp3Eye), dPixelPerRad) >= dMinPx)
         pResource = Resource_Want (rState, pResource_Manager, Model_Build.qwKey, pNode, pNode->Resource_Url (), kRESOURCE_READ_CONTENT);
   }

   if (pResource  &&  pResource->eKind == kRESOURCE_KIND_TILESET  &&  pResource->pTileset != nullptr)
      Tileset_Emit (Model_Build, *pResource->pTileset, rState, pResource_Manager, pViewport ? pViewport->Renderer () : nullptr, bStreaming, dp3Eye, dPixelPerRad, dAltitude, pFrustum, aCut, aMesh, dMaxReach);
   else if (pResource  &&  pResource->eKind == kRESOURCE_KIND_MODEL)
   {
      const RESOURCE*    pRetarget = nullptr;
      const std::string& sVrma     = pNode->Resource_Supplementary ("vrma");

      if (!sVrma.empty ()  &&  pNode->Fabric ())
      {
         const RESOURCE* pAnimation = Resource_Want (rState, pResource_Manager, Node_Key (pNode, 1), pNode, pNode->Fabric ()->Resolve (sVrma), kRESOURCE_READ_ANIMATION);

         if (pAnimation  &&  pAnimation->eKind == kRESOURCE_KIND_ANIMATION)
         {
            RESOURCE_HOLD& Hold = rState.m_mapHold[Node_Key (pNode, 2)];
            pRetarget   = pResource_Manager->Want_Retarget (Hold, pResource, pAnimation);
            Hold.nFrame = rState.m_nFrame;
         }
      }

      // A newly bound model has no pose yet; it is posed from the next frame
      // on, once the renderer has taken its meshes.
      if (pNode->Model_Bind (pResource, pRetarget))
         pViewport->Mesh_Notify ();
      else if (bPoseReady)
         pNode->Animation_Tick ();

      // Each draw's model-internal transform composes under this node's world
      // frame; the streams/material ride through untouched. Rigid draws use
      // the NODE's posed worlds when Animation_Tick has filled them so two
      // nodes sharing a model can tick independently.
      const GLTF_RENDER_MODEL* pModel  = pResource->pModel;
      uint32_t                 nDrawIx = 0;

      for (const MESH_DATA& draw : pModel->aMesh)
      {
         DMATRIX44 mLocal;
         if (draw.nSkin >= 0  ||  !pNode->MeshWorld (nDrawIx, mLocal))
         {
            mLocal = draw.mWorld.Double ();
         }

         MESH_BUILD mb;
         mb.mWorld          = Model_Build.mWorld * mLocal;
         mb.pSrc            = &draw;
         mb.pInstanceOwner  = pNode;
         mb.nDrawIx         = nDrawIx;
         aMesh.push_back (mb);
         nDrawIx++;
      }

      // The model's bounding sphere (center carried through the node frame,
      // radius scaled by the frame's average axis scale) extends the scene
      // reach so the clip planes enclose it like everything else.
      DPOINT3 dp3Center  = Model_Build.mWorld * pModel->dp3Center;
      double  dMeshReach = dp3Center.Vector ().Length () + pModel->dRadius * Mat4_Scale (Model_Build.mWorld);
      if (dMeshReach > dMaxReach) dMaxReach = dMeshReach;

      if (!pModel->aExternal.empty ())
      {
         std::vector<std::string> aChain;
         int                      nBudget = EXTERNAL_FETCH_MAX;

         aChain.push_back (pNode->Resource_Url ());
         External_Emit (pNode, pModel, Model_Build.mWorld, pNode->Resource_Url (), aChain, 0, 0, nBudget, rState, pResource_Manager, dp3Eye, dPixelPerRad, aMesh, dMaxReach);
      }
   }
}

static int Terrestrial_Count (NODE* pNode)
{
   int nCount = 0;

   if (pNode)
   {
      if (pNode->Map_Object ()  &&  pNode->Map_Object ()->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         nCount++;

      for (int i = 0; i < pNode->Node_Count (); i++)
         nCount += Terrestrial_Count (pNode->Child (i));

      FABRIC* pAttached = pNode->Fabric_Attachment ();

      if (pAttached  &&  pAttached->Node_Root ())
         nCount += Terrestrial_Count (pAttached->Node_Root ());
   }

   return nCount;
}

// Raises the tile cutoff while the tiles the selection asks for exceed
// TILESET_MEMORY_SELECT_MB, and eases it back toward TILESET_SSE_MAX once they
// fall under half of it (see Tileset.h).
static void Tile_Sse_Adjust (double& dSse, size_t nBytes)
{
   const size_t nBytes_Select = static_cast<size_t> (TILESET_MEMORY_SELECT_MB) * 1024 * 1024;

   if (nBytes > nBytes_Select)
   {
      dSse *= TILESET_SSE_RAISE;

      if (dSse > TILESET_SSE_CEILING)
         dSse = TILESET_SSE_CEILING;
   }
   else if (nBytes < nBytes_Select / 2  &&  dSse > TILESET_SSE_MAX)
   {
      dSse *= TILESET_SSE_EASE;

      if (dSse < TILESET_SSE_MAX)
         dSse = TILESET_SSE_MAX;
   }
}

static void Cull_Terrestrial_Adjust (double& dCull, int nNode)
{
   if (nNode > TERRESTRIAL_NODE_MAX)
   {
      dCull *= TERRESTRIAL_CULL_RAISE;

      if (dCull > TERRESTRIAL_CULL_MAX)
         dCull = TERRESTRIAL_CULL_MAX;
   }
   else if (nNode < TERRESTRIAL_NODE_MAX / 2  &&  dCull > TERRESTRIAL_LOAD_ANGULAR_RATIO)
   {
      dCull *= TERRESTRIAL_CULL_EASE;

      if (dCull < TERRESTRIAL_LOAD_ANGULAR_RATIO)
         dCull = TERRESTRIAL_LOAD_ANGULAR_RATIO;
   }
}

static void TraverseNode (NODE* pNode, const WORLD_FRAME& frame, int64_t ttNow, double dSpread, SNEEZE::ENGINE* pEngine, std::vector<SPHERE_BUILD>& aSphere, std::vector<TRAIL_BUILD>& aTrail_Build, std::vector<GUIDE_BUILD>& aGuide, std::vector<LIGHT_BUILD>& aLight, std::vector<BOX_BUILD>& aBox, std::vector<PANEL_BUILD>& aPanel, std::vector<MODEL_BUILD>& aModel, std::vector<RING_BUILD>& aRing, std::vector<BOUND_BUILD>& aBound, std::vector<FRAME_BUILD>& aFrame, std::vector<LABEL_BUILD>& aLabel, std::vector<CUT_BUILD>& aCut, double& dMaxReach, const DPOINT3& dp3EyeMetre, double dAngularRatio, double dPixelAngle, double dCull_Terrestrial, std::vector<MAP_REQUEST>& aExpand, std::vector<MAP_REQUEST>& aCollapse, bool bGuides_Body, bool bGuides_Orbit, bool bLabels_Body, std::unordered_map<uint64_t, double>& mapExtent)
{
   RMAP::MAP::MAP_OBJECT* pObj = pNode->Map_Object ();
   WORLD_FRAME wfChild = frame;
   bool        bSkipChildren = false;

   if (pObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;

      pObj->GetPOD (Pod);

      int nType = (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL) ? Pod.Type.bType : -1;

      // Universal TRS: every node, root to leaf, composes its local
      // translation/rotation/scale onto its parent's world transform. No class
      // is exempt -- celestial, terrestrial and physical all inherit identically.
      DMATRIX44 mLocal = Node_LocalTRS (pNode, ttNow, dSpread);

      wfChild.mWorld = frame.mWorld * mLocal;
      wfChild.nType  = nType;
      wfChild.dSize  = (nType >= 0) ? std::max (std::max (Pod.Bound.d3Max[0], Pod.Bound.d3Max[1]), Pod.Bound.d3Max[2]) : 0.0;

      // The frame of the node's parent: the frame the node was reached in.
      WORLD_FRAME wfParent = frame;

      // The nodes that can say which way is up (see View_Up), and the regions
      // that decide which labels show (see Labels_Build; it skips sub-objects,
      // see Node_IsRegion). A ring is a debris body but holds nothing: the eye
      // flies through it.
      {
         double dInner;
         double dOuter;
         bool   bFrame = (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL);

         switch (nType)
         {
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SUPERCLUSTER:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXYCLUSTER:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXY:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SECTOR:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_NEBULA:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARCLUSTER:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_BLACKHOLE:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_TRANSPORT:
            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE:
               bFrame = true;
               break;

            case RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS:
               bFrame = !static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Ring (dInner, dOuter);
               break;

            default:
               break;
         }

         if (bFrame)
            aFrame.push_back ({ pNode, wfChild.mWorld, (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL) ? -1 : nType, { Pod.Bound.d3Max[0], Pod.Bound.d3Max[1], Pod.Bound.d3Max[2] } });
      }

      // The spread factor this node's orbit carries, for its trail (see
      // Node_LocalTRS, which applies it to the node itself).
      double dFactor = Spread_Factor (pObj, Pod.Type.bType, wfParent.nType, dSpread);

      DPOINT3 dp3World = { wfChild.mWorld.adElement[12], wfChild.mWorld.adElement[13], wfChild.mWorld.adElement[14] };

      // Proximity-driven lazy loading (read-only detection): screen-space LOD.
      // When this node's apparent angular size (its radius over its distance from
      // the camera, both in metres) exceeds the load ratio, record a request to
      // stream its children in; when it falls under the unload ratio AND the node
      // has children, record a request to collapse them. Children of a collapsing
      // node are not descended -- their draws must not be submitted this frame
      // because Collapse (after EndFrame) will free the host buffers ANARI shares.
      // Node_Open / Node_Close happen after the walk so the tree is never mutated
      // mid-walk. Requests are idempotent -- MapSvc dedups, and non-map containers
      // no-op.
      {
         double dDist = dp3World.Distance (dp3EyeMetre);

         // Node radius in metres (see Bound_Radius), a celestial node's never
         // less than the body's own Radius().
         double dExtent = Bound_Radius (pObj, Pod);

         if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            double dRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Radius ();
            if (dRadius > dExtent)
               dExtent = dRadius;
         }

         // Gate on the node's measured size, not its declared bound, and remember
         // the largest value ever seen for it. The measurement only works while the
         // children are resident, so without the memo collapsing a node would throw
         // its true size away: the next frame would measure the declared bound
         // again, the proximity gate (angular size = extent / distance) would jump
         // by orders of magnitude and re-expand the node -- one frame on, one frame
         // off, indefinitely. A node's real size does not change, so once learned it
         // is kept.
         double dExtentGate = Node_ExtentMeasured (pNode, nType, wfChild.mWorld, dp3World, dExtent, ttNow, dSpread);

         {
            uint64_t qwExtentKey = OBJECTIX_COMPOSE (pObj->m_wClass, pNode->ObjectIx ());
            double&  dLearned    = mapExtent[qwExtentKey];

            if (dExtentGate > dLearned)
               dLearned = dExtentGate;

            dExtentGate = dLearned;
         }

         wfChild.dExtent = dExtentGate;

         // Every node's measured size anchors the scene's metre reach, so the clip
         // planes enclose the whole thing regardless of what is expanded right now.
         // Lights are excluded for the same reason as below: they illuminate the
         // scene but must not reframe it.
         if (dExtentGate > 0.0  &&  pObj->m_wClass != RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
         {
            double dNodeReach = dp3World.Vector ().Length () + dExtentGate;
            if (dNodeReach > dMaxReach)
               dMaxReach = dNodeReach;
         }

         // A STAR anchors its own system: its visible disk is its SURFACE child,
         // which only streams once the star is expanded. A star is seen by the
         // light it emits long after a ball its size would be too small to see
         // (from Pluto the Sun's disk is far under the ratio, its light is not),
         // so a star is forced always-visible (and never self-unloads) whenever
         // it is resident -- i.e. whenever its star system is expanded -- and its
         // surface is drawn no smaller than STAR_MIN_PX. A sub-container
         // (Node_IsSubContainer) is forced the same way. A star system is gated
         // by its size like any other node, and collapsing a system closes its
         // stars and sub-containers with it.
         bool bForced = (nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR)  ||  Node_IsSubContainer (pNode);

         // A celestial body shows and hides at CELESTIAL_BODY_PX of this
         // frame's pixels (dPixelAngle, radians per pixel), any other celestial
         // node at CELESTIAL_CONTAINER_ANGULAR_RATIO; terrestrial tiles use the
         // adaptive cull; every other node keeps the standard proximity
         // thresholds. dAngularRatio is PROXIMITY_LOAD_ANGULAR_RATIO threaded
         // in from the caller.
         double dLoadRatio   = dAngularRatio;
         double dUnloadRatio = PROXIMITY_UNLOAD_ANGULAR_RATIO;

         if (nType >= 0)
         {
            dLoadRatio   = Celestial_GatedAsBody (nType) ? CELESTIAL_BODY_PX * dPixelAngle : CELESTIAL_CONTAINER_ANGULAR_RATIO;
            dUnloadRatio = dLoadRatio;
         }
         else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         {
            // Surface quadtree tiles use the tab's adaptive cull, with an unload
            // band under it so a tile on the threshold stays loaded. See
            // Cull_Terrestrial_Adjust.
            dLoadRatio   = dCull_Terrestrial;
            dUnloadRatio = dCull_Terrestrial * TERRESTRIAL_UNLOAD_FRACTION;
         }

         // Visible when the eye is inside the node's radius, or the node subtends
         // more than the load ratio. Unload only when outside the radius AND under
         // the unload ratio -- any band between them is hysteresis. A node
         // with no known size never triggers (avoids cascading boundless nodes).
         bool bVisible = bForced
                      || ((dExtentGate > 0.0)  &&  (dDist <= dExtentGate  ||  (dExtentGate / dDist) > dLoadRatio));
         bool bUnload  = !bForced
                      && (dExtentGate > 0.0)  &&  (dDist > dExtentGate)  &&  ((dExtentGate / dDist) < dUnloadRatio);

         if (bVisible  ||  bUnload)
         {
            FABRIC*    pFabric    = pNode->Fabric ();
            CONTAINER* pContainer = pFabric ? pFabric->Container () : nullptr;

            // MapSvc's registry is keyed by the COMPOSED handle ((class<<N)|objectix,
            // as returned by Node_Open), but NODE::ObjectIx() reports only the raw
            // object index. Compose it here so Expand/Collapse registry lookup matches.
            if (pContainer)
            {
               uint64_t twFabricIx = pFabric->FabricIx ();
               uint64_t qwComposed = OBJECTIX_COMPOSE (pObj->m_wClass, pNode->ObjectIx ());

               // Proximity streaming is a map-service feature: only nodes the
               // fabric's map service opened (present in its registry) may stream
               // in or out. WASM-injected and static-MSF nodes are authored by
               // their fabric and must never be proximity-removed -- they stay
               // resident and visible at any camera distance.
               if (pContainer->Node_IsMapManaged (twFabricIx, qwComposed))
               {
                  if (bVisible)
                     aExpand.push_back ({ pContainer, twFabricIx, qwComposed });
                  else if (pNode->Node_Count () > 0)
                  {
                     aCollapse.push_back ({ pContainer, twFabricIx, qwComposed });

                     // The map root never collapses, so its children would stay
                     // loaded and, because an unloading node is not descended,
                     // never be asked to collapse themselves. Collapse each child too.
                     if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
                     {
                        for (int iChild = 0; iChild < pNode->Node_Count (); iChild++)
                        {
                           NODE* pChild = pNode->Child (iChild);

                           if (pChild  &&  pChild->Map_Object ()  &&  pChild->Node_Count () > 0)
                              aCollapse.push_back ({ pContainer, twFabricIx, OBJECTIX_COMPOSE (pChild->Map_Object ()->m_wClass, pChild->ObjectIx ()) });
                        }
                     }

                     bSkipChildren = true;
                  }
               }
            }
         }
      }

      // A celestial node whose children are not walked this frame (not yet
      // streamed in, or collapsing) still bounds what it holds: nothing inside
      // can be nearer the eye than its bounding sphere, so travel slows for it
      // before its bodies arrive (see View_Altitude). A surface is not one --
      // it is its body's own drawn sphere (SPHERE_BUILD) -- and neither is a
      // ring, a flat annulus the eye may fly through, which holds nothing. An
      // attachment point holds its attached fabric, walked once it arrives.
      double dRing_Inner;
      double dRing_Outer;
      bool   bChildren_Walked = !bSkipChildren  &&  (pNode->Node_Count () > 0  ||  (pNode->Fabric_Attachment ()  &&  pNode->Fabric_Attachment ()->Node_Root ()));
      if (nType >= 0  &&  nType != RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE  &&  wfChild.dSize > 0.0  &&  !bChildren_Walked
      &&  !static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Ring (dRing_Inner, dRing_Outer))
         aBound.push_back ({ dp3World, wfChild.dSize, pNode });

      // Every node's world position contributes to the scene's metre reach, so
      // the clip planes enclose the whole thing. Lights are excluded:
      // they illuminate the scene but must not reframe it (a light placed out
      // beyond the geometry would otherwise shrink everything else).
      if (pObj->m_wClass != RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         double dReach = dp3World.Vector ().Length ();
         if (dReach > dMaxReach)
            dMaxReach = dReach;
      }

      // Set when this node's resource is a ring's texture, so it is not also
      // offered as a model.
      bool bResource_Texture = false;

      if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
      {
         RMAP::MAP::MAP_OBJECT_CELESTIAL* pCelestial = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj);
         uint8_t bType = Pod.Type.bType;

         // A region's label, gated by Config.bLabels_Body: a star system up to
         // a supercluster (Node_IsRegion; never a sub-object such as a star
         // subsystem), dimmed by its apparent size (Labels_Build decides where).
         // An attached fabric's root is labelled by its attachment point.
         if (bLabels_Body  &&  bType != RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE  &&  Node_IsRegion (pNode)  &&  Region_Key (pNode) == pNode)
         {
            LABEL_BUILD Label_Build;
            Label_Build.qwKey        = Node_Key (pNode, 0) | LABEL_KEY;
            Label_Build.pNode        = pNode;
            Label_Build.sName        = pNode->Name ();
            Label_Build.pBody        = nullptr;
            Label_Build.dp3Position  = dp3World;
            Label_Build.bApparent    = false;
            Label_Build.bDepth       = true;
            Label_Build.dp3Origin    = { 0.0, 0.0, 0.0 };
            Label_Build.dSize_Parent = 0.0;
            Label_Build.dSize        = wfChild.dSize;
            aLabel.push_back (Label_Build);
         }

         // A system's guide, gated by Config.bGuides_Body: its +Z axis through
         // its origin, which the counterweight makes its barycenter, out to its
         // bound (or, without one, its measured extent).
         double dSystemReach = (wfChild.dSize > 0.0) ? wfChild.dSize : wfChild.dExtent;
         if (bGuides_Body  &&  pCelestial->IsCounterweight ()  &&  dSystemReach > 0.0)
         {
            GUIDE_BUILD Guide_Build;
            Guide_Build.qwKey         = Node_Key (pNode, 7);
            Guide_Build.dp3Center     = dp3World;
            Guide_Build.dv3AxisX      = Vec3_Unit (wfChild.mWorld.Column (0).Cartesian (), { 1.0, 0.0, 0.0 });
            Guide_Build.dv3AxisY      = Vec3_Unit (wfChild.mWorld.Column (1).Cartesian (), { 0.0, 1.0, 0.0 });
            Guide_Build.dv3AxisZ      = Vec3_Unit (wfChild.mWorld.Column (2).Cartesian (), { 0.0, 0.0, 1.0 });
            Guide_Build.dRadiusM      = dSystemReach;
            Guide_Build.dd3RadiusM    = { 0.0, 0.0, 0.0 };
            Guide_Build.dMinorM       = 0.0;
            Guide_Build.dv3BaryDir    = { 0.0, 0.0, 0.0 };
            Guide_Build.bBary         = false;
            Guide_Build.bOrbit        = false;
            Guide_Build.bSystem       = true;
            Guide_Build.dRatio        = 0.0;
            Guide_Build.dSize_Parent  = 0.0;
            Guide_Build.dp3Head       = { 0.0, 0.0, 0.0 };
            Guide_Build.dv3EquinoxDir = { 0.0, 0.0, 0.0 };
            Guide_Build.bEquinox      = false;
            aGuide.push_back (Guide_Build);
         }

         // Star systems carry no orbit trail: a galaxy view streams in thousands of
         // star systems at once, and a trail per system exhausts Filament's handle
         // pool. They are sub-pixel at galaxy scale anyway. Planet/moon/debris/
         // satellite systems -- which only appear once you are close to one star
         // system -- keep trails.
         if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
         ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
         ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM
         ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM)
         {
            // The trail lives in the parent frame and is carried through the
            // parent's full world transform, the same basis the node inherits,
            // shifted by the parent's counterweight as the node is. Only
            // gathered here; Trails_Build decides whether it is drawn and whether
            // it must be rebuilt. A fabric's root has no orbit (see Node_IsRoot).
            if (pCelestial->HasOrbit ()  &&  !Node_IsRoot (pNode))
            {
               TRAIL_BUILD Trail_Build;
               Trail_Build.qwKey          = Node_Key (pNode, 0);
               Trail_Build.pCelestial     = pCelestial;
               Trail_Build.mParent        = wfParent.mWorld * DMATRIX44::Translation (Node_Counterweight (pNode->Parent (), ttNow, dSpread));
               Trail_Build.dq4Orbit       = pCelestial->OrbitOrientation (ttNow);
               Trail_Build.dp3Head        = dp3World;
               Trail_Build.dFactor        = dFactor;
               Trail_Build.dScreenFrac    = 0.5 * dPixelAngle * ((bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM) ? TRAIL_WIDTH_PX_PLANET : TRAIL_WIDTH_PX_MOON);
               Trail_Build.dRatio         = (wfParent.dSize > 0.0) ? wfChild.dSize / wfParent.dSize : 0.0;
               Trail_Build.dSize_Parent   = (wfParent.dSize > 0.0) ? wfParent.dSize * dFactor * Mat4_Scale (wfParent.mWorld) : wfParent.dExtent;
               Trail_Build.bApparent      = (wfParent.nType != RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM);
               Trail_Build.dSize          = wfChild.dSize;
               ColorFromPropertyFloat (Pod.Properties.Celestial.fColor, Trail_Build.rgbColor);
               float fOpacity = (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM  ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM) ? TRAIL_OPACITY_MOON : (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM) ? TRAIL_OPACITY_DEBRIS : TRAIL_OPACITY_PLANET;
               Trail_Build.rgbColor = Trail_Build.rgbColor * (ORBIT_TRAIL_DIM * fOpacity);
               aTrail_Build.push_back (Trail_Build);

               // The body's label, gated by Config.bLabels_Body: a moon's or a
               // satellite's as strong as this trail, a planet's or a comet's
               // as bright as it looks large.
               if (bLabels_Body)
               {
                  NODE* pBody = System_Body (pNode);

                  LABEL_BUILD Label_Build;
                  Label_Build.qwKey        = Trail_Build.qwKey | LABEL_KEY;
                  Label_Build.pNode        = pNode;
                  Label_Build.sName        = Label_Name (pNode, pBody);
                  Label_Build.pBody        = pBody;
                  Label_Build.dp3Position  = dp3World;
                  Label_Build.bApparent    = Trail_Build.bApparent;
                  Label_Build.bDepth       = !Trail_Build.bApparent;
                  Label_Build.dp3Origin    = { Trail_Build.mParent.adElement[12], Trail_Build.mParent.adElement[13], Trail_Build.mParent.adElement[14] };
                  Label_Build.dSize_Parent = Trail_Build.dSize_Parent;
                  Label_Build.dSize        = Trail_Build.dSize;
                  aLabel.push_back (Label_Build);
               }

               // The orbit's guides, gated by Config.bGuides_Orbit, for the orbits
               // of a star system's children only (a planet with a hundred moons
               // would bury itself in lines); only the nearest is drawn (see
               // Guides_Orbit_Nearest). Taken from the trail's own ellipse,
               // frame and spread: periapsis at E = 0, apoapsis at pi, the minor
               // axis's ends at +-pi/2, and the occupied focus at the orbit
               // frame's origin.
               if (bGuides_Orbit  &&  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM)
               {
                  auto fnOrbit = [&] (double dE) { return Trail_Build.mParent * (pCelestial->OrbitTrailPoint (dE, Trail_Build.dq4Orbit).Vector () * dFactor).Point (); };

                  DPOINT3 dp3Peri   = fnOrbit (0.0);
                  DPOINT3 dp3Apo    = fnOrbit (PI);
                  DPOINT3 dp3MinorA = fnOrbit (HALF_PI);
                  DPOINT3 dp3MinorB = fnOrbit (-HALF_PI);

                  GUIDE_BUILD Guide_Build;
                  Guide_Build.qwKey         = Trail_Build.qwKey;
                  Guide_Build.dp3Center     = Trail_Build.mParent * DPOINT3 { 0.0, 0.0, 0.0 };
                  Guide_Build.dv3AxisX      = Vec3_Unit ({ dp3Peri.dX - dp3Apo.dX, dp3Peri.dY - dp3Apo.dY, dp3Peri.dZ - dp3Apo.dZ }, { 1.0, 0.0, 0.0 });
                  Guide_Build.dv3AxisY      = Vec3_Unit ({ dp3MinorA.dX - dp3MinorB.dX, dp3MinorA.dY - dp3MinorB.dY, dp3MinorA.dZ - dp3MinorB.dZ }, { 0.0, 1.0, 0.0 });
                  Guide_Build.dv3AxisZ      = Vec3_Unit (Guide_Build.dv3AxisX.Cross (Guide_Build.dv3AxisY), { 0.0, 0.0, 1.0 });
                  Guide_Build.dRadiusM      = 0.5 * dp3Peri.Distance (dp3Apo);
                  Guide_Build.dd3RadiusM    = { 0.0, 0.0, 0.0 };
                  Guide_Build.dMinorM       = 0.5 * dp3MinorA.Distance (dp3MinorB);
                  Guide_Build.dv3BaryDir    = { 0.0, 0.0, 0.0 };
                  Guide_Build.bBary         = false;
                  Guide_Build.bOrbit        = true;
                  Guide_Build.bSystem       = false;
                  Guide_Build.dRatio        = Trail_Build.dRatio;
                  Guide_Build.dSize_Parent  = Trail_Build.dSize_Parent;
                  Guide_Build.dp3Head       = Trail_Build.dp3Head;
                  Guide_Build.dv3EquinoxDir = { 0.0, 0.0, 0.0 };
                  Guide_Build.bEquinox      = false;

                  // The system's body (its star, planet, moon or debris child)
                  // spins about its own +Z. Its equinoxes fall where its equator
                  // crosses the orbit plane, along spin axis x orbit normal; an
                  // untilted body has none.
                  NODE* pBody = System_Body (pNode);

                  if (pBody)
                  {
                     DVECTOR3 dv3Spin    = Vec3_Unit ((wfChild.mWorld * Node_LocalTRS (pBody, ttNow, dSpread)).Column (2).Cartesian (), { 0.0, 0.0, 0.0 });
                     DVECTOR3 dv3Equinox = dv3Spin.Cross (Guide_Build.dv3AxisZ);

                     if (dv3Equinox.Length () > 1.0e-6)
                     {
                        Guide_Build.dv3EquinoxDir = Vec3_Unit (dv3Equinox, { 1.0, 0.0, 0.0 });
                        Guide_Build.bEquinox      = true;
                     }
                  }

                  if (Guide_Build.dRadiusM > 0.0)
                     aGuide.push_back (Guide_Build);
               }
            }
            else if (bLabels_Body  &&  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITESYSTEM)
            {
               // A satellite system with no orbit (one that holds its place,
               // such as a station turning with its planet) draws no trail, but
               // its label, gated by Config.bLabels_Body, shows as a trail
               // there would.
               DMATRIX44 mParent = wfParent.mWorld * DMATRIX44::Translation (Node_Counterweight (pNode->Parent (), ttNow, dSpread));
               NODE*     pBody   = System_Body (pNode);

               LABEL_BUILD Label_Build;
               Label_Build.qwKey        = Node_Key (pNode, 0) | LABEL_KEY;
               Label_Build.pNode        = pNode;
               Label_Build.sName        = Label_Name (pNode, pBody);
               Label_Build.pBody        = pBody;
               Label_Build.dp3Position  = dp3World;
               Label_Build.bApparent    = (wfParent.nType != RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM);
               Label_Build.bDepth       = !Label_Build.bApparent;
               Label_Build.dp3Origin    = { mParent.adElement[12], mParent.adElement[13], mParent.adElement[14] };
               Label_Build.dSize_Parent = (wfParent.dSize > 0.0) ? wfParent.dSize * dFactor * Mat4_Scale (wfParent.mWorld) : wfParent.dExtent;
               Label_Build.dSize        = wfChild.dSize;
               aLabel.push_back (Label_Build);
            }
         }
         else if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
              ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
              ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
              ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
         {
            double dRadius = pCelestial->Radius ();

            // A body's own radius extends the scene's reach, so a single body
            // centred at the origin still yields a sane reach.
            double dBodyReach = dp3World.Vector ().Length () + dRadius;
            if (dBodyReach > dMaxReach) dMaxReach = dBodyReach;

            if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR)
            {
               LIGHT_BUILD Light_Build;
               Light_Build.dp3Position = dp3World;
               // A star's point light uses 1/r^2 falloff, so a fixed intensity
               // would light its planets by the scene's arbitrary size. Its real
               // intensity is set at the flatten seam (bStar) from the camera's
               // distance to the star; fIntensity here is the reference
               // illumination knob, scaled by STAR_GAIN. Its colour is its
               // temperature's, the only thing a star's temperature decides.
               // Whether it lights at all is decided after the walk
               // (Lights_Star_Cull).
               Light_Build.fIntensity  = 0.09f;
               Light_Build.bCompensate = false;
               Light_Build.bStar       = true;
               Light_Build.pNode_Star  = pNode;
               ColorFromKelvin (Pod.Properties.Celestial.fColor, Light_Build.rgbColor);
               aLight.push_back (Light_Build);

               // A star's label, gated by Config.bLabels_Body, always shows.
               if (bLabels_Body)
               {
                  LABEL_BUILD Label_Build;
                  Label_Build.qwKey        = Node_Key (pNode, 0) | LABEL_KEY;
                  Label_Build.pNode        = pNode;
                  Label_Build.sName        = pNode->Name ();
                  Label_Build.pBody        = pNode;
                  Label_Build.dp3Position  = dp3World;
                  Label_Build.bApparent    = false;
                  Label_Build.bDepth       = false;
                  Label_Build.dp3Origin    = { 0.0, 0.0, 0.0 };
                  Label_Build.dSize_Parent = 0.0;
                  Label_Build.dSize        = 0.0;
                  aLabel.push_back (Label_Build);
               }
            }

            // A ring is drawn from its own object: the band between its inner
            // and outer radii, in its body's equatorial plane, textured by its
            // own radial strip. Until the texture arrives it draws nothing.
            RING_BUILD Ring_Build;
            if (pCelestial->Ring (Ring_Build.dInner, Ring_Build.dOuter))
            {
               Ring_Build.qwKey  = Node_Key (pNode, 0);
               Ring_Build.mWorld = wfChild.mWorld;
               Ring_Build.pNode  = pNode;
               aRing.push_back (Ring_Build);
               bResource_Texture = true;
            }
         }
         // A surface is drawn from its own object, as whatever its resource
         // is: an image wraps an ellipsoid of its own bound (see
         // Bound_Semi_Axes), and a model or a 3D Tiles tileset draws in its
         // frame (it is also gathered as a model, below). Its parent body
         // contributes only its type -- a star's surface glows, a planet's or
         // moon's is terrestrial. Only a body's surface is drawn round: a
         // satellite or transport draws through its 3D model instead. The
         // surface is gathered as soon as it is resident, since the anchor, the
         // altitude and the surface floor need it, whatever the resource turns
         // out to be, but it is drawn only once an image has arrived; without
         // one it draws nothing, a star's no differently from a planet's --
         // only a node's assigned resource gives it an appearance. Filament
         // rejects a radius-0 mesh, so a surface whose semi-axes are not all
         // finite, or whose X is not positive, is not gathered.
         else if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE
              &&  (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
              &&  std::isfinite (Pod.Bound.d3Max[0])  &&  std::isfinite (Pod.Bound.d3Max[1])  &&  std::isfinite (Pod.Bound.d3Max[2])  &&  Pod.Bound.d3Max[0] > 0.0)
         {
            bool       bStar        = (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR);
            bool       bTerrestrial = (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
                                   ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON);
            DDIAGONAL3 dd3Radius    = Bound_Semi_Axes (Pod.Bound.d3Max);
            double     dRadius      = dd3Radius.Maximum ();

            SPHERE_BUILD sphere;
            sphere.qwKey        = Node_Key (pNode, 0);
            sphere.dp3Position  = dp3World;
            sphere.dd3RadiusM   = dd3Radius;
            sphere.dRadiusM     = dRadius;
            sphere.bEmissive    = bStar;
            sphere.bRoot        = (bStar  ||  bTerrestrial);
            sphere.bTerrestrial = bTerrestrial;
            sphere.pAnchor      = pNode->Parent ();
            sphere.pNode        = pNode;
            sphere.mOrient      = Mat4_OrientOnly (wfChild.mWorld);
            ColorFromPropertyFloat (Pod.Properties.Celestial.fColor, sphere.rgbColor);

            aSphere.push_back (sphere);

            // Orientation guides, on every surface, gated by Config.bGuides_Body.
            // The curves are built at the flatten seam, where the body's size on
            // screen is known.
            if (bGuides_Body)
            {
               GUIDE_BUILD Guide_Build;
               Guide_Build.qwKey         = Node_Key (pNode, 0);
               Guide_Build.dp3Center     = dp3World;
               Guide_Build.dv3AxisX      = Vec3_Unit (wfChild.mWorld.Column (0).Cartesian (), { 1.0, 0.0, 0.0 });
               Guide_Build.dv3AxisY      = Vec3_Unit (wfChild.mWorld.Column (1).Cartesian (), { 0.0, 1.0, 0.0 });
               Guide_Build.dv3AxisZ      = Vec3_Unit (wfChild.mWorld.Column (2).Cartesian (), { 0.0, 0.0, 1.0 });
               Guide_Build.dRadiusM      = dRadius;
               Guide_Build.dd3RadiusM    = dd3Radius;
               Guide_Build.dMinorM       = 0.0;
               Guide_Build.dv3BaryDir    = { 0.0, 0.0, 0.0 };
               Guide_Build.bBary         = false;
               Guide_Build.bOrbit        = false;
               Guide_Build.bSystem       = false;
               Guide_Build.dRatio        = 0.0;
               Guide_Build.dSize_Parent  = 0.0;
               Guide_Build.dp3Head       = { 0.0, 0.0, 0.0 };
               Guide_Build.dv3EquinoxDir = { 0.0, 0.0, 0.0 };
               Guide_Build.bEquinox      = false;

               // Light-orange line toward the barycenter the body orbits -- the origin of
               // the frame its nearest orbiting ancestor moves in (Earth -> the
               // solar-system root; the Moon -> Earth's planet system). Climb the
               // body chain from the body's frame up to that owner, backing each
               // local TRS out, and point from the surface to it.
               NODE* pOwner = Barycenter_Owner (pNode);
               if (pOwner)
               {
                  DMATRIX44 mOwner = wfParent.mWorld;
                  NODE*     pWalk  = pNode->Parent ();
                  while (pWalk  &&  pWalk != pOwner)
                  {
                     mOwner = mOwner * Node_LocalTRS (pWalk, ttNow, dSpread).Inverse ();
                     pWalk  = pWalk->Parent ();
                  }

                  if (pWalk == pOwner)
                  {
                     DVECTOR3 dv3ToBary = DPOINT3 { mOwner.adElement[12], mOwner.adElement[13], mOwner.adElement[14] } - dp3World;
                     if (dv3ToBary.Length () > 1e-6)
                     {
                        Guide_Build.dv3BaryDir = Vec3_Unit (dv3ToBary, { 0.0, 0.0, 0.0 });
                        Guide_Build.bBary      = true;
                     }
                  }
               }

               aGuide.push_back (Guide_Build);
            }
         }
      }
      else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
      {
         // A panel is a textured quad, Bound.y wide and Bound.z tall (see
         // Panel_Axes). Raster size and billboard mode come from the properties
         // region (see PANEL_PROPERTIES). The document is rasterized here, on
         // the compositor thread; an unchanged canvas is cached. A panel needs
         // a positive Bound.yz and accumulated scale.
         PANEL_PROPERTIES PanelProps;
         std::memcpy (&PanelProps, &Pod.Properties, sizeof (PanelProps));

         double dBoundW = Pod.Bound.d3Max[1];
         double dBoundH = Pod.Bound.d3Max[2];
         double dScaleW = wfChild.mWorld.Column (1).Cartesian ().Length ();
         double dScaleH = wfChild.mWorld.Column (2).Cartesian ().Length ();
         bool   bSized  = false;
         double dAspect = 1.0;

         if (dBoundW > 0.0  &&  dBoundH > 0.0  &&  dScaleW > 0.0  &&  dScaleH > 0.0)
         {
            bSized  = true;
            dAspect = (dBoundW * dScaleW) / (dBoundH * dScaleH);
         }

         int   nRasterW = 0;
         int   nRasterH = 0;
         float dDensity = 1.0f;

         if (bSized)
            Panel_ResolveRaster (PanelProps.nWidth, PanelProps.nHeight, PanelProps.bDensity, dAspect, nRasterW, nRasterH, dDensity);

         bool bStale = bSized  &&  pNode->Panel_Stale (nRasterW, nRasterH);
         bool bLive  = false;
         bool bPanelDrawn = false;
         const uint8_t* pbPixels = nullptr;
         int nPanelW = 0;
         int nPanelH = 0;
         uint32_t nSerial = 0;

         if (pEngine  &&  pEngine->Ui_Context ()  &&  pEngine->Ui_Context ()->Render ())
            bLive = pEngine->Ui_Context ()->Render ()->LiveTexture_Has ();

         // Full rasters run on a RESOURCE agent. The walk draws whatever pixels
         // the panel already has and asks for a new raster when the document,
         // size, or a live camera frame needs one.
         if (bSized  &&  (bStale  ||  bLive))
            pNode->Panel_Want (pEngine, nRasterW, nRasterH, dDensity);

         pNode->Panel_Snapshot (pbPixels, nPanelW, nPanelH, nSerial);
         bPanelDrawn = (pbPixels != nullptr);

         if (bPanelDrawn)
         {
            PANEL_BUILD panel;
            panel.pbPixels   = pbPixels;
            panel.dim.nW     = nPanelW;
            panel.dim.nH     = nPanelH;
            panel.nSerial    = nSerial;
            panel.qwObjectIx = OBJECTIX_COMPOSE (pObj->m_wClass, pNode->ObjectIx ());
            panel.pNode      = pNode;
            panel.mWorld     = wfChild.mWorld;
            panel.dBoundW    = dBoundW;
            panel.dBoundH    = dBoundH;
            panel.bBillboard = PanelProps.bBillboard;
            panel.bFilter    = PanelProps.bFilter;
            aPanel.push_back (panel);
         }
      }
      else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         // A light node contributes an ANARI light at its world placement. Colour
         // comes from Properties.Light.fColor (0xRRGGBB), intensity from
         // fBrightness, and the subtype selects point / ambient / directional /
         // spot.
         LIGHT_BUILD Light_Build;
         Light_Build.dp3Position = dp3World;
         ColorFromPropertyFloat (Pod.Properties.Light.fColor, Light_Build.rgbColor);

         // A light with no authored colour (fColor unset -> bits 0 -> black)
         // defaults to white, so brightness alone yields a visible white light.
         if (Light_Build.rgbColor.fR == 0.0f  &&  Light_Build.rgbColor.fG == 0.0f  &&  Light_Build.rgbColor.fB == 0.0f)
            Light_Build.rgbColor = { 1.0f, 1.0f, 1.0f };

         Light_Build.fIntensity = Pod.Properties.Light.fBrightness;

         // A spot light aims down the node's local +X axis (identity forward in the
         // Z-up world), rotated into world space by the frame's upper-3x3 (column 0).
         // Scale in the columns cancels under normalisation. Its cone comes from the
         // authored degrees.
         {
            DVECTOR3                      dv3Aim = { wfChild.mWorld.adElement[0], wfChild.mWorld.adElement[1], wfChild.mWorld.adElement[2] };
            double dLen = dv3Aim.Length ();
            if (dLen > 0.0)
               Light_Build.dv3Direction = dv3Aim * (1.0 / dLen);
            Light_Build.fOpeningAngle = static_cast<float> (Pod.Properties.Light.fOpeningAngle * DEG_TO_RAD);
            Light_Build.fFalloffAngle = static_cast<float> (Pod.Properties.Light.fFalloffAngle * DEG_TO_RAD);
         }

         // Accumulated linear scale of this light's world frame (average of the
         // upper-3x3 column norms). A point light authored at unit scale is
         // intensity-compensated by worldScale^2 at the flatten seam so its
         // illumination is invariant to the embed scale -- author once at unit
         // scale, drop it in anywhere (everything renders 1:1, no render scale).
         Light_Build.dWorldScale = Mat4_Scale (wfChild.mWorld);

         // Light nodes are placed lights only -- point or spot. Ambient and
         // directional are scene-global properties, never nodes.
         switch (Pod.Type.bType)
         {
         case RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT:
         case RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_SPOT__DEPRECATED:
            Light_Build.eType = LIGHT_DATA::kSPOT;
            break;
         case RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_POINT:
         case RMAP::MAP::MAP_OBJECT_LIGHT::MAP_OBJECT_TYPE_LIGHT_POINT__DEPRECATED:
            Light_Build.eType = LIGHT_DATA::kPOINT;
            break;
         default:
            Light_Build.eType = LIGHT_DATA::kNONE;
            break;
         }

         // An unrecognised subtype is not a light -- drop it rather than carry a
         // kNONE entry the renderer would ignore anyway.
         if (Light_Build.eType != LIGHT_DATA::kNONE)
            aLight.push_back (Light_Build);
      }

      // A model renders regardless of the node's class -- it can sit at the
      // celestial, terrestrial, or physical level.
      if (!bResource_Texture  &&  (pNode->Model_Own ()  ||  !pNode->Resource_Url ().empty ())  &&  Mat4_Scale (wfChild.mWorld) > 0.0)
      {
         double dRadius = Model_Radius (pNode);

         MODEL_BUILD Model_Build;
         Model_Build.qwKey    = Node_Key (pNode, 0);
         Model_Build.pNode    = pNode;
         Model_Build.mWorld   = wfChild.mWorld;
         Model_Build.dRadiusM = (dRadius > 0.0) ? dRadius * Mat4_Scale (wfChild.mWorld) : -1.0;
         aModel.push_back (Model_Build);
      }

      if (pNode->Cut ().bCut)
      {
         CUT_BUILD Cut_Build;

         Cut_Build.mWorld = wfChild.mWorld;
         Cut_Build.Cut    = pNode->Cut ();
         aCut.push_back (Cut_Build);
      }
   }

   if (!bSkipChildren)
   {
      for (int i = 0; i < pNode->Node_Count (); i++)
      {
         NODE* pChild = pNode->Child (i);
         if (pChild)
            TraverseNode (pChild, wfChild, ttNow, dSpread, pEngine, aSphere, aTrail_Build, aGuide, aLight, aBox, aPanel, aModel, aRing, aBound, aFrame, aLabel, aCut, dMaxReach, dp3EyeMetre, dAngularRatio, dPixelAngle, dCull_Terrestrial, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, mapExtent);
      }

      // An attachment point spawns a child fabric; traverse it in this node's own
      // accumulated frame so the secondary fabric inherits this node's transform.
      FABRIC* pAttached = pNode->Fabric_Attachment ();

      if (pAttached  &&  pAttached->Node_Root ())
         TraverseNode (pAttached->Node_Root (), wfChild, ttNow, dSpread, pEngine, aSphere, aTrail_Build, aGuide, aLight, aBox, aPanel, aModel, aRing, aBound, aFrame, aLabel, aCut, dMaxReach, dp3EyeMetre, dAngularRatio, dPixelAngle, dCull_Terrestrial, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, mapExtent);
   }
}

// How a body looks from the eye: its surface radius over its centre distance (a
// body the eye is inside of counts as 1). Proportional to its apparent size.
static double Root_Apparent (const SPHERE_BUILD& sb, const DPOINT3& dp3Eye)
{
   return sb.dRadiusM / std::max (sb.dp3Position.Distance (dp3Eye), sb.dRadiusM);
}

// The gathered frame (see FRAME_BUILD) of the node a view key names, or null
// when this frame's walk did not reach it.
static const FRAME_BUILD* Frame_Find (const std::vector<FRAME_BUILD>& aFrameBuild, uint64_t qwKey)
{
   const FRAME_BUILD* pFound = nullptr;

   for (size_t i = 0; i < aFrameBuild.size ()  &&  pFound == nullptr; i++)
   {
      if (Node_Key (aFrameBuild[i].pNode, 0) == qwKey)
         pFound = &aFrameBuild[i];
   }

   return pFound;
}

// Feeds the view the radii of its root's body that govern travel: the
// surface floor and the speed. Root's body is Root itself when Root is a
// body, else the nearest body above it (a surface's, or a terrestrial
// object's). pRoot is Root's gathered frame, or null when the walk did not
// reach it. Called each frame and again after any change of root, so the
// next frame's travel never measures the eye against the previous root's
// surface.
//
// CELESTIAL BODY RADII -- TWO OBJECTS, TWO ELLIPSOIDS (DO NOT FORGET):
//   * The BODY object (STAR/PLANET/MOON/DEBRIS) encodes, in its own bound
//     (three semi-axes in its own frame), the ATMOSPHERE.
//   * Its child SURFACE object (type CELESTIAL_SURFACE) encodes, in ITS own
//     bound, the SURFACE.
// The atmosphere encloses the surface. These are the same true radii the
// traversal draws (a surface's ellipsoid at its own semi-axes, bounded by its
// body's atmosphere). Both are centred on the body's origin, which is not
// Root's when Root is a surface or a terrestrial object (whose origin can sit
// more than 100 km below the ground), so the view is also given the body's
// centre as an offset from Root (m_dv3RootBody) and measures from that.
//
// Only a star, planet, moon or debris body has these radii; a satellite or
// transport, or no body, leaves both 0, which disables the surface stop. A
// body with no surface child (a star, or a body whose surface has not streamed
// in) uses its own bound as its surface.

// A bound as an ellipsoid about its body's centre in its own frame (see
// Bound_Semi_Axes), and the node's world axes (unit columns).
static void Surface_Ellipsoid (const double adBound[3], const DMATRIX44* pWorld, DELLIPSOID6& de6Surface, DMATRIX33& dm33Orient)
{
   de6Surface.dp3Center = { 0.0, 0.0, 0.0 };
   de6Surface.dd3Radius = Bound_Semi_Axes (adBound);
   dm33Orient           = DMATRIX33::Identity ();

   if (pWorld  &&  de6Surface.dd3Radius.dX > 0.0)
   {
      for (int nCol = 0; nCol < 3; ++nCol)
      {
         DVECTOR3 dv3Axis = pWorld->Column (nCol).Cartesian ();

         if (dv3Axis.Length () > 0.0)
            dm33Orient.Column (nCol, dv3Axis.Unit ());
      }
   }
}

// The radius of a surface ellipsoid along a WORLD offset from its centre; 0
// when the offset or a radius is missing. Same rule as the hard floor in
// VIEW::Update.
static double Surface_Radius (const DELLIPSOID6& de6Surface, const DMATRIX33& dm33Orient, const DVECTOR3& dv3World)
{
   return de6Surface.Radius (dm33Orient.Transpose () * dv3World);
}

// How far a gathered sphere's ellipsoid reaches from its centre along a unit
// direction (its support distance), in the frame it was gathered in. Metres.
static double Sphere_Reach (const SPHERE_BUILD& sb, const DVECTOR3& dv3Direction)
{
   DMATRIX33 dm33Orient = sb.mOrient.Cartesian ();
   double    dX         = sb.dd3RadiusM.dX * dm33Orient.Column (0).Dot (dv3Direction);
   double    dY         = sb.dd3RadiusM.dY * dm33Orient.Column (1).Dot (dv3Direction);
   double    dZ         = sb.dd3RadiusM.dZ * dm33Orient.Column (2).Dot (dv3Direction);

   return std::sqrt (dX * dX + dY * dY + dZ * dZ);
}

// The body Root sits on, which the view's radii, altitude and latitude are
// measured on: Root itself or its nearest ancestor that is a body (see
// Celestial_IsBody). Null when there is none.
static NODE* Root_Body (NODE* pRoot)
{
   NODE* pBody = pRoot;

   while (pBody  &&  !Celestial_IsBody (Node_CelestialType (pBody)))
      pBody = pBody->Parent ();

   return pBody;
}

// A body's surface: its child of type surface. Null when it has none (a star,
// or a body whose surface has not streamed in).
static NODE* Body_Surface (NODE* pBody)
{
   NODE* pSurface = nullptr;

   for (int nChild = 0; pBody  &&  nChild < pBody->Node_Count ()  &&  pSurface == nullptr; ++nChild)
   {
      NODE* pChild = pBody->Child (nChild);

      if (Node_CelestialType (pChild) == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE)
         pSurface = pChild;
   }

   return pSurface;
}

static void View_Root_Radii (VIEWPORT::VIEW& View, const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD* pRoot)
{
   double      dSurfaceRadius = 0.0;                      // surface (the surface child's Radius ())
   DELLIPSOID6 de6Surface     = { { 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0 } };
   DMATRIX33   dm33Orient     = DMATRIX33::Identity ();
   DVECTOR3    dv3Body        = { 0.0, 0.0, 0.0 };
   NODE*       pBody          = Root_Body (pRoot ? pRoot->pNode : nullptr);

   RMAP::MAP::MAP_OBJECT* pRootObj = pBody ? pBody->Map_Object () : nullptr;

   if (pBody  &&  pBody != pRoot->pNode)
   {
      const FRAME_BUILD* pBody_Frame = Frame_Find (aFrameBuild, Node_Key (pBody, 0));

      if (pBody_Frame)
         dv3Body = DPOINT3 { pBody_Frame->mWorld.adElement[12], pBody_Frame->mWorld.adElement[13], pBody_Frame->mWorld.adElement[14] } - DPOINT3 { pRoot->mWorld.adElement[12], pRoot->mWorld.adElement[13], pRoot->mWorld.adElement[14] };
   }

   if (pRootObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pRootObj->GetPOD (Pod);
      uint8_t bType = Pod.Type.bType;

      if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
      ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
      ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
      ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
      {
         double             adBound[3] = { Pod.Bound.d3Max[0], Pod.Bound.d3Max[1], Pod.Bound.d3Max[2] };
         const DMATRIX44*   pOrient = nullptr;
         const FRAME_BUILD* pBody_Orient = (pRoot  &&  pBody == pRoot->pNode) ? pRoot : Frame_Find (aFrameBuild, Node_Key (pBody, 0));
         NODE*              pSurface     = Body_Surface (pBody);

         dSurfaceRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pRootObj)->Radius ();
         if (pBody_Orient)
            pOrient = &pBody_Orient->mWorld;

         if (pSurface)
         {
            RMAP::MAP::MAP_OBJECT*    pSurfaceObj    = pSurface->Map_Object ();
            RMAP::MAP::MAP_OBJECT_POD PodSurface;
            const FRAME_BUILD*        pSurface_Frame = Frame_Find (aFrameBuild, Node_Key (pSurface, 0));

            pSurfaceObj->GetPOD (PodSurface);
            dSurfaceRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pSurfaceObj)->Radius ();
            adBound[0]     = PodSurface.Bound.d3Max[0];
            adBound[1]     = PodSurface.Bound.d3Max[1];
            adBound[2]     = PodSurface.Bound.d3Max[2];
            if (pSurface_Frame)
               pOrient = &pSurface_Frame->mWorld;
         }

         Surface_Ellipsoid (adBound, pOrient, de6Surface, dm33Orient);
      }
   }

   View.m_dv3RootBody        = dv3Body;
   View.m_qwRootBody         = (pBody  &&  pRootObj) ? Node_Key (pBody, 0) : 0;
   View.m_dRootSurfaceRadius = dSurfaceRadius;
   View.m_de6RootSurface     = de6Surface;
   View.m_dm33RootSurface    = dm33Orient;
   View.m_dRootDistance      = (View.m_dv3Position - dv3Body).Length ();
}

// Which way is up, from the nodes this frame's walk gathered (FRAME_BUILD).
// A body's bound (an ellipsoid of its semi-axes in its own frame, unscaled by
// spread) is its atmosphere. Inside a body -- the smallest that holds the
// eye -- up is the +Z of the terrestrial object under it whose origin is
// nearest the eye; with none, its surface's; with no surface, the body's own
// (garbage in, garbage out). Outside every body, up is the +Z of the smallest
// star system whose bound holds the eye, else the smallest such galaxy, else
// the universe, else the world's. Planet and moon systems never set up.
// pRegion is the node whose bound holds the eye (or the universe); pSource
// is the node whose axes give up. Both null = the world's axes.
struct UP
{
   const FRAME_BUILD* pRegion = nullptr;
   const FRAME_BUILD* pSource = nullptr;
   bool               bBody   = false;
};

static bool Node_IsBelow (NODE* pNode, NODE* pAncestor)
{
   bool  bBelow = false;
   NODE* pWalk  = pNode ? pNode->Parent () : nullptr;

   while (pWalk  &&  !bBelow)
   {
      bBelow = (pWalk == pAncestor);
      pWalk  = pWalk->Parent ();
   }

   return bBelow;
}

// The eye's offset from a node's centre in units of its bound's semi-axes,
// squared: under 1 inside the bound, 1 on it. -1 when the node has no bound.
static double Frame_Sum (const FRAME_BUILD& Frame_Build, const DPOINT3& dp3Eye)
{
   double dSum = -1.0;

   if (Frame_Build.ad3Bound[0] > 0.0  &&  Frame_Build.ad3Bound[1] > 0.0  &&  Frame_Build.ad3Bound[2] > 0.0)
   {
      DVECTOR3 dv3Rel = { dp3Eye.dX - Frame_Build.mWorld.adElement[12], dp3Eye.dY - Frame_Build.mWorld.adElement[13], dp3Eye.dZ - Frame_Build.mWorld.adElement[14] };

      dSum = 0.0;

      for (int i = 0; i < 3; i++)
      {
         double d = dv3Rel.Dot (Vec3_Unit (Frame_Build.mWorld.Column (i).Cartesian (), { 0.0, 0.0, 0.0 })) / Frame_Build.ad3Bound[i];
         dSum += d * d;
      }
   }

   return dSum;
}

static bool Frame_Inside (const FRAME_BUILD& Frame_Build, const DPOINT3& dp3Eye)
{
   double dSum = Frame_Sum (Frame_Build, dp3Eye);

   return dSum >= 0.0  &&  dSum <= 1.0;
}

// Seeing a star and being lit by one are different tests. A star is a light
// source only while the eye is inside a star system that holds it: at
// interstellar range even the nearest star illuminates nothing, however
// plainly its disk shows. Every star a star system holds lights it together,
// sub-star systems included, so in Alpha Centauri all three are lights, two
// of them doing next to nothing. Decided here, from the walk's frames, and
// never during the walk, whose order says nothing about which systems hold
// the eye. Every other light is kept.
static void Lights_Star_Cull (std::vector<LIGHT_BUILD>& aLight_Build, const std::vector<FRAME_BUILD>& aFrameBuild, const DPOINT3& dp3Eye)
{
   std::vector<NODE*> apSystem;

   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
      if (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM  &&  Frame_Inside (Frame_Build, dp3Eye))
         apSystem.push_back (Frame_Build.pNode);

   size_t nKeep = 0;

   for (size_t i = 0; i < aLight_Build.size (); i++)
   {
      bool bKeep = !aLight_Build[i].bStar;

      for (NODE* pWalk = aLight_Build[i].pNode_Star; pWalk  &&  !bKeep; pWalk = pWalk->Parent ())
         bKeep = (std::find (apSystem.begin (), apSystem.end (), pWalk) != apSystem.end ());

      if (bKeep)
         aLight_Build[nKeep++] = aLight_Build[i];
   }

   aLight_Build.resize (nKeep);
}

// The smaller of two regions by their largest semi-axis. An attached fabric's
// root usually repeats its attachment point's bound, so a tie goes to the node
// below the other.
static bool Frame_Smaller (const FRAME_BUILD& Frame_Build, const FRAME_BUILD& Frame_Other)
{
   double dSize  = std::max (std::max (Frame_Build.ad3Bound[0], Frame_Build.ad3Bound[1]), Frame_Build.ad3Bound[2]);
   double dOther = std::max (std::max (Frame_Other.ad3Bound[0], Frame_Other.ad3Bound[1]), Frame_Other.ad3Bound[2]);

   return dSize < dOther * (1.0 - 1.0e-12)  ||  (dSize <= dOther * (1.0 + 1.0e-12)  &&  Node_IsBelow (Frame_Build.pNode, Frame_Other.pNode));
}

// A body's surface among the walk's frames, or null.
static const FRAME_BUILD* Frame_Surface (const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD& Body)
{
   const FRAME_BUILD* pSurface = nullptr;

   for (size_t i = 0; i < aFrameBuild.size ()  &&  pSurface == nullptr; i++)
   {
      if (aFrameBuild[i].nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE  &&  aFrameBuild[i].pNode->Parent () == Body.pNode)
         pSurface = &aFrameBuild[i];
   }

   return pSurface;
}

// The node whose axes give up inside a body (see UP): the terrestrial object
// under it whose origin is nearest the eye, else its surface, else the body.
static const FRAME_BUILD* Body_Up_Source (const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD& Body, const DPOINT3& dp3Eye)
{
   const FRAME_BUILD* pTerrestrial = nullptr;
   const FRAME_BUILD* pSurface     = Frame_Surface (aFrameBuild, Body);
   double             dNearest     = 0.0;

   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
   {
      if (Frame_Build.nType < 0  &&  Node_IsBelow (Frame_Build.pNode, Body.pNode))
      {
         double dDistance = DPOINT3 { Frame_Build.mWorld.adElement[12], Frame_Build.mWorld.adElement[13], Frame_Build.mWorld.adElement[14] }.Distance (dp3Eye);

         if (pTerrestrial == nullptr  ||  dDistance < dNearest)
         {
            pTerrestrial = &Frame_Build;
            dNearest     = dDistance;
         }
      }
   }

   return pTerrestrial ? pTerrestrial : (pSurface ? pSurface : &Body);
}

static UP View_Up (const std::vector<FRAME_BUILD>& aFrameBuild, const DPOINT3& dp3Eye)
{
   UP                 Up;
   const FRAME_BUILD* pBody       = nullptr;
   const FRAME_BUILD* pStarSystem = nullptr;
   const FRAME_BUILD* pGalaxy     = nullptr;
   const FRAME_BUILD* pUniverse   = nullptr;

   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
   {
      if (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE)
      {
         if (pUniverse == nullptr)
            pUniverse = &Frame_Build;
      }
      else if (Frame_Inside (Frame_Build, dp3Eye))
      {
         const FRAME_BUILD** ppRegion = nullptr;

         if (Celestial_IsBody (Frame_Build.nType))
            ppRegion = &pBody;
         else if (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM)
            ppRegion = &pStarSystem;
         else if (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXY)
            ppRegion = &pGalaxy;

         if (ppRegion  &&  (*ppRegion == nullptr  ||  Frame_Smaller (Frame_Build, **ppRegion)))
            *ppRegion = &Frame_Build;
      }
   }

   if (pBody)
   {
      Up.pRegion = pBody;
      Up.pSource = Body_Up_Source (aFrameBuild, *pBody, dp3Eye);
      Up.bBody   = true;
   }
   else
   {
      Up.pRegion = pStarSystem ? pStarSystem : (pGalaxy ? pGalaxy : pUniverse);
      Up.pSource = Up.pRegion;
   }

   return Up;
}

// A region's identity. An attached fabric's root and the attachment point it
// hangs from are one region (the fabric arrives after its point), so a root
// is known by its attachment point.
static const NODE* Region_Key (NODE* pNode)
{
   NODE*   pKey    = pNode;
   FABRIC* pFabric = pKey ? pKey->Fabric () : nullptr;

   while (pFabric  &&  pFabric->Node_Root () == pKey  &&  pFabric->Node_Attach ())
   {
      pKey    = pFabric->Node_Attach ();
      pFabric = pKey->Fabric ();
   }

   return pKey;
}

// The regions the camera anchors to and takes its up from (see View_Up): a
// universe, a galaxy or a star system, star subsystems included.
static bool Celestial_IsUpRegion (int nType)
{
   return nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXY
      ||  nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM;
}

// The region (Celestial_IsUpRegion) a node sits in: its nearest ancestor that
// is one, by Region_Key, past the node's own region, or null at the top. An
// attached fabric's root and its attachment point sit in the same region.
static const NODE* Anchor_Region (NODE* pNode)
{
   const NODE* pRegion = nullptr;
   const NODE* pSelf   = Region_Key (pNode);
   NODE*       pWalk   = pNode->Parent ();

   while (pWalk  &&  !pRegion)
   {
      if (Celestial_IsUpRegion (Node_CelestialType (pWalk))  &&  Region_Key (pWalk) != pSelf)
         pRegion = Region_Key (pWalk);

      pWalk = pWalk->Parent ();
   }

   return pRegion;
}

// How a region looks from the eye: its largest semi-axis over its centre
// distance, like a body (Root_Apparent).
static double Frame_Apparent (const FRAME_BUILD& Frame_Build, const DPOINT3& dp3Eye)
{
   double  dRadius   = std::max (std::max (Frame_Build.ad3Bound[0], Frame_Build.ad3Bound[1]), Frame_Build.ad3Bound[2]);
   DPOINT3 dp3Centre = { Frame_Build.mWorld.adElement[12], Frame_Build.mWorld.adElement[13], Frame_Build.mWorld.adElement[14] };

   return (dRadius > 0.0) ? dRadius / std::max (dp3Centre.Distance (dp3Eye), dRadius) : 0.0;
}

// Picks the node the camera rides with (see VIEW) when the eye is inside no
// body (inside one, the anchor is the node that says which way is up; see
// View_Up). The eye's region (pRegion, from View_Up) is the anchor unless
// something directly in it, with no other region between, looks large
// enough to take over: a drawn body (a bRoot sphere), or a region judged by
// its bound once it looks larger than PROXIMITY_LOAD_ANGULAR_RATIO. Type
// does not matter; the candidate that looks largest wins (Root_Apparent,
// Frame_Apparent). So inside a planet's system the planet keeps the eye until
// a moon outgrows it, and nothing inside a star system the eye is outside of
// takes the anchor: the system competes on its behalf. A challenger must look
// ROOT_HANDOFF times larger than the current anchor to take over, and a
// region holding the anchor keeps competing until it looks ROOT_HANDOFF times
// smaller than the ratio, so near-ties do not trade the eye back and forth.
// pRoot is the current anchor, or null. Returns pRoot when it holds, or null
// when there is nothing to anchor to. dp3Eye is metres in the walk's frame.
static NODE* View_Anchor (const std::vector<SPHERE_BUILD>& aSphereBuild, const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD* pRegion, NODE* pRoot, const DPOINT3& dp3Eye)
{
   const NODE* pRegion_Key = pRegion ? Region_Key (pRegion->pNode) : nullptr;
   const NODE* pRoot_Key   = pRoot ? Region_Key (pRoot) : nullptr;
   NODE*       pLargest    = nullptr;
   double      dLargest    = 0.0;
   double      dRoot       = -1.0;
   NODE*       pAnchor     = pRoot;

   for (const SPHERE_BUILD& sb : aSphereBuild)
   {
      if (sb.bRoot  &&  sb.pAnchor  &&  Anchor_Region (sb.pAnchor) == pRegion_Key)
      {
         double dApparent = Root_Apparent (sb, dp3Eye);

         if (sb.pAnchor == pRoot)
            dRoot = dApparent;

         if (pLargest == nullptr  ||  dApparent > dLargest)
         {
            pLargest = sb.pAnchor;
            dLargest = dApparent;
         }
      }
   }

   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
   {
      if (Celestial_IsUpRegion (Frame_Build.nType)  &&  Region_Key (Frame_Build.pNode) != pRegion_Key  &&  Anchor_Region (Frame_Build.pNode) == pRegion_Key)
      {
         double dApparent = Frame_Apparent (Frame_Build, dp3Eye);
         bool   bRoot     = (Region_Key (Frame_Build.pNode) == pRoot_Key);

         if (dApparent > (bRoot ? PROXIMITY_LOAD_ANGULAR_RATIO / ROOT_HANDOFF : PROXIMITY_LOAD_ANGULAR_RATIO))
         {
            if (bRoot)
               dRoot = std::max (dRoot, dApparent);

            if (pLargest == nullptr  ||  dApparent > dLargest)
            {
               pLargest = Frame_Build.pNode;
               dLargest = dApparent;
            }
         }
      }
   }

   if (dRoot >= 0.0)
   {
      if (pLargest  &&  Region_Key (pLargest) != pRoot_Key  &&  dLargest > ROOT_HANDOFF * dRoot)
         pAnchor = pLargest;
   }
   else if (pLargest)
      pAnchor = pLargest;
   else if (pRegion  &&  pRoot_Key != pRegion_Key)
      pAnchor = pRegion->pNode;

   return pAnchor;
}

// The order the eye's up is built in (see Up_Blend): the universe, galaxies,
// star systems (star subsystems included), then bodies. -1 for a node that
// never sets up.
static int Up_Rank (int nType)
{
   int nRank = -1;

   if (nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE)
      nRank = 0;
   else if (nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_GALAXY)
      nRank = 1;
   else if (nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STARSYSTEM)
      nRank = 2;
   else if (Celestial_IsBody (nType))
      nRank = 3;

   return nRank;
}

// Whether one region holding the eye lies outside another: a lower Up_Rank,
// or the same and larger.
static bool Up_Outside (const FRAME_BUILD& Frame_Build, const FRAME_BUILD& Frame_Other)
{
   int nRank  = Up_Rank (Frame_Build.nType);
   int nOther = Up_Rank (Frame_Other.nType);

   return nRank < nOther  ||  (nRank == nOther  &&  Frame_Smaller (Frame_Other, Frame_Build));
}

// How far the eye is through the zone just inside a region's bound
// (UP_TRANSITION_DEPTH), eased at both ends: 0 on the bound, 1 from the
// zone's inner edge in. Depth is measured along the line from the region's
// centre through the eye, from the bound to a body's surface, or to the
// centre for any other region and for a body whose surface has not arrived.
static double Up_Share (const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD& Region, const DPOINT3& dp3Eye)
{
   double dSum   = Frame_Sum (Region, dp3Eye);
   double dDepth = 1.0;

   if (dSum > 0.0)
   {
      DVECTOR3           dv3Rel    = { dp3Eye.dX - Region.mWorld.adElement[12], dp3Eye.dY - Region.mWorld.adElement[13], dp3Eye.dZ - Region.mWorld.adElement[14] };
      double             dDistance = dv3Rel.Length ();
      double             dBound    = dDistance / std::sqrt (dSum);
      double             dInner    = 0.0;
      const FRAME_BUILD* pSurface  = Celestial_IsBody (Region.nType) ? Frame_Surface (aFrameBuild, Region) : nullptr;

      if (pSurface)
      {
         DELLIPSOID6 de6Surface = { { 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0 } };
         DMATRIX33   dm33Orient = DMATRIX33::Identity ();

         Surface_Ellipsoid (pSurface->ad3Bound, &pSurface->mWorld, de6Surface, dm33Orient);
         dInner = Surface_Radius (de6Surface, dm33Orient, dv3Rel);
      }

      if (dBound > dInner)
         dDepth = (dBound - dDistance) / (dBound - dInner);
   }

   double dShare = std::max (0.0, std::min (1.0, dDepth / UP_TRANSITION_DEPTH));

   return dShare * dShare * (3.0 - 2.0 * dShare);
}

// The turn carrying dv3From dShare (0 to 1) of the way to dv3To by the
// shortest arc. Opposite directions have no shortest arc; they turn about the
// look made perpendicular to dv3From, which keeps up as far from the look as
// it can be, so the picture rolls over instead of flipping when up passes
// through the look.
static DQUAT4 Up_Turn (const DVECTOR3& dv3From, const DVECTOR3& dv3To, double dShare, const DVECTOR3& dv3Look)
{
   DVECTOR3 dv3Axis = dv3From.Cross (dv3To);
   double   dAngle  = dv3From.Angle (dv3To) * dShare;
   DQUAT4   dq4Turn = DQUAT4::Identity ();

   if (dv3Axis.Length () <= 1.0e-12)
      dv3Axis = Vec3_Unit (dv3Look - dv3From * dv3Look.Dot (dv3From), dv3From.Perpendicular ());

   if (dAngle > 0.0)
      dq4Turn = DQUAT4::Axis_Angle (dv3Axis, dAngle);

   return dq4Turn;
}

// The up frame in the walk's axes, turning smoothly across the zones just
// inside region bounds (see Up_Share). Every region holding the eye (see
// View_Up) is taken from the outside in -- the universe, galaxies, star
// systems, bodies, larger before smaller -- and each turns up from the
// walk's +Z toward its own source's +Z by its share. So on a bound up is
// still the outer region's, and past the zone it is the inner one's, both
// ways and between siblings. The frame is the innermost source's, turned by
// the shortest arc onto that up. An attached fabric's root and its
// attachment point count once (Region_Key). dv3Look is the camera's look in
// the walk's axes.
static DMATRIX33 Up_Blend (const std::vector<FRAME_BUILD>& aFrameBuild, const DPOINT3& dp3Eye, const DVECTOR3& dv3Look)
{
   std::vector<const FRAME_BUILD*> apRegion;
   bool                            bUniverse = false;

   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
   {
      int nRank = Up_Rank (Frame_Build.nType);

      if ((nRank == 0  &&  !bUniverse)  ||  (nRank > 0  &&  Frame_Inside (Frame_Build, dp3Eye)))
      {
         size_t nAt = 0;

         while (nAt < apRegion.size ()  &&  Up_Outside (*apRegion[nAt], Frame_Build))
            nAt++;

         apRegion.insert (apRegion.begin () + nAt, &Frame_Build);
         bUniverse = bUniverse  ||  (nRank == 0);
      }
   }

   DVECTOR3  dv3Up     = { 0.0, 0.0, 1.0 };
   DMATRIX33 dm33Inner = DMATRIX33::Identity ();

   for (size_t i = 0; i < apRegion.size (); i++)
   {
      if (i + 1 == apRegion.size ()  ||  Region_Key (apRegion[i]->pNode) != Region_Key (apRegion[i + 1]->pNode))
      {
         const FRAME_BUILD* pSource = Celestial_IsBody (apRegion[i]->nType) ? Body_Up_Source (aFrameBuild, *apRegion[i], dp3Eye) : apRegion[i];
         double             dShare  = (Up_Rank (apRegion[i]->nType) == 0) ? 1.0 : Up_Share (aFrameBuild, *apRegion[i], dp3Eye);

         dm33Inner = Mat4_Basis (Mat4_OrientOnly (pSource->mWorld));
         dv3Up     = Up_Turn (dv3Up, dm33Inner.Column (2), dShare, dv3Look).Rotate (dv3Up);
      }
   }

   return DMATRIX33::Rotation (Up_Turn (dm33Inner.Column (2), dv3Up, 1.0, dv3Look)) * dm33Inner;
}

// The up frame to show this frame: dm33Up, unless its up is more than
// dTurnMax (radians) from last frame's (dm33Frame), in which case up turns
// only that far toward it (as Up_Turn does) and the frame is dm33Up turned
// by the shortest arc onto that up. All in world axes.
static DMATRIX33 Up_Limit (const DMATRIX33& dm33Frame, const DMATRIX33& dm33Up, const DVECTOR3& dv3Look, double dTurnMax)
{
   DVECTOR3  dv3From  = dm33Frame.Column (2);
   DVECTOR3  dv3To    = dm33Up.Column (2);
   double    dAngle   = dv3From.Angle (dv3To);
   DMATRIX33 dm33Show = dm33Up;

   if (dAngle > dTurnMax)
   {
      DVECTOR3 dv3Up = Up_Turn (dv3From, dv3To, dTurnMax / dAngle, dv3Look).Rotate (dv3From);

      dm33Show = DMATRIX33::Rotation (Up_Turn (dv3To, dv3Up, 1.0, dv3Look)) * dm33Up;
   }

   return dm33Show;
}

// The region holding a node: its nearest ancestor that is a region
// (Node_IsRegion), by Region_Key, or null.
static const NODE* Label_Region (NODE* pNode)
{
   const NODE* pRegion = nullptr;
   NODE*       pWalk   = pNode->Parent ();

   while (pWalk  &&  !pRegion)
   {
      if (Node_IsRegion (pWalk))
         pRegion = Region_Key (pWalk);

      pWalk = pWalk->Parent ();
   }

   return pRegion;
}

// Draws sName in white Inter Light into straight-alpha pixels LABEL_HEIGHT_PX
// tall, cut to the name's own width plus a pixel each side; only the alpha
// (coverage) is used. False when nothing was drawn (no UI, or a blank name).
static bool Label_Raster (SNEEZE::ENGINE* pEngine, DEP::UI_PANEL& Ui_Panel, const std::string& sName, std::vector<uint8_t>& aPixel, DIM2& dim)
{
   bool        bResult = false;
   std::string sText;

   for (char c : sName)
   {
      if (c == '&')
         sText += "&amp;";
      else if (c == '<')
         sText += "&lt;";
      else if (c == '>')
         sText += "&gt;";
      else
         sText += c;
   }

   Ui_Panel.Source ("<rml><head><style>body { display: block; width: 100%; height: 100%; margin: 0; padding: 0 2px; font-family: Inter; font-weight: 300; font-size: " + std::to_string (LABEL_FONT_PX) + "px; line-height: " + std::to_string (LABEL_HEIGHT_PX) + "px; color: #FFFFFF; white-space: nowrap; }</style></head><body>" + sText + "</body></rml>");

   if (Ui_Panel.Render (pEngine, LABEL_RASTER_W, LABEL_HEIGHT_PX, 1.0f)  &&  Ui_Panel.Pixels ())
   {
      const uint8_t* pbPixel = Ui_Panel.Pixels ();
      int            nW      = Ui_Panel.Width ();
      int            nH      = Ui_Panel.Height ();
      int            nLeft   = nW;
      int            nRight  = -1;

      for (int y = 0; y < nH; y++)
      {
         for (int x = 0; x < nW; x++)
         {
            if (pbPixel[(static_cast<size_t> (y) * nW + x) * 4 + 3] != 0)
            {
               nLeft  = std::min (nLeft, x);
               nRight = std::max (nRight, x);
            }
         }
      }

      if (nRight >= nLeft)
      {
         nLeft  = std::max (nLeft - 1, 0);
         nRight = std::min (nRight + 1, nW - 1);

         dim.nW = nRight - nLeft + 1;
         dim.nH = nH;
         aPixel.resize (static_cast<size_t> (dim.nW) * dim.nH * 4);

         for (int y = 0; y < nH; y++)
            std::memcpy (&aPixel[static_cast<size_t> (y) * dim.nW * 4], &pbPixel[(static_cast<size_t> (y) * nW + nLeft) * 4], static_cast<size_t> (dim.nW) * 4);

         bResult = true;
      }
   }

   return bResult;
}

// Body labels (see LABEL_*), built at the flatten seam once the camera fixes
// each body's drawn size. A label is a quad its name's own size in pixels,
// edges on pixel boundaries, centred over a tick that rises from LABEL_GAP_PX
// above the top of the body's drawn disk; both sit at the body's depth, so
// nearer things hide them. A body without a sphere yet is labelled at its
// system's position, as a point. None show inside an atmosphere, like the
// trails. Names are drawn into pixels by a UI panel made only in a frame that
// needs one; a label stays cached while it is gathered.
//
// From star systems up, only what the camera's own regions hold is labelled:
// an object shows only when the nearest region holding it (a star system up
// to the universe; see Region_Key) also holds the camera, and a region that
// holds the camera is not labelled. So from inside one star system another
// shows as one label, not its stars, and from inside a galaxy another galaxy
// shows as one label, not what it holds. A region holds the camera when its
// bound does (Frame_Inside); the universe always does.
static void Labels_Build (const std::vector<LABEL_BUILD>& aLabel_Build, const std::vector<SPHERE_BUILD>& aSphereBuild, const std::vector<FRAME_BUILD>& aFrameBuild, VIEWPORT::COMPOSITOR_STATE& rState, SNEEZE::ENGINE* pEngine, const CAMERA_DATA& Camera, const DPOINT3& dp3Eye, const DPOINT3& dp3Submit, int nW, int nH, double dPixelPerRad, bool bAtmosphere, std::vector<PANEL_DATA>& aPanel_Data, std::vector<CURVE_DATA>& aCurve_Data)
{
   static std::atomic<uint32_t> s_nSerial { 0 };

   std::unordered_map<const NODE*, const SPHERE_BUILD*> umpSphere;
   for (const SPHERE_BUILD& Sphere_Build : aSphereBuild)
   {
      if (Sphere_Build.pAnchor)
         umpSphere[Sphere_Build.pAnchor] = &Sphere_Build;
   }

   std::unordered_set<const NODE*> setRegion_Eye;
   for (const FRAME_BUILD& Frame_Build : aFrameBuild)
   {
      if (Node_IsRegion (Frame_Build.pNode)  &&  (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE  ||  Frame_Inside (Frame_Build, dp3Eye)))
         setRegion_Eye.insert (Region_Key (Frame_Build.pNode));
   }

   DVECTOR3 dv3Forward = Vec3_Unit (Camera.dv3Direction, { 1.0, 0.0, 0.0 });
   DVECTOR3 dv3Up      = Camera_ScreenUp (Camera.dv3Direction, Camera.dv3Up);
   DVECTOR3 dv3Right   = dv3Forward.Cross (dv3Up);

   std::unique_ptr<DEP::UI_PANEL> pUi_Panel;
   int                            nRaster = 0;

   for (const LABEL_BUILD& Label_Build : aLabel_Build)
   {
      VIEWPORT::COMPOSITOR_STATE::LABEL_CACHE& Label_Cache = rState.m_mapLabel[Label_Build.qwKey];
      Label_Cache.nFrame = rState.m_nFrame;

      // As bright as its object looks large. A moon's or a satellite's is
      // shown whenever its trail is, so a faint trail rounds up a step. Any
      // other is shown only inside its region, so it is always inside.
      double dFade = 1.0;

      if (Label_Build.bApparent)
         dFade = Orbit_Fade (Label_Build.dp3Origin, 0.0, Label_Build.dSize_Parent, true, Label_Build.dp3Position, Label_Build.dSize, dp3Eye);
      else if (Label_Build.bDepth)
         dFade = Inside_Fade (Label_Build.dp3Position, Label_Build.dSize, dp3Eye);

      int nFade = static_cast<int> (std::ceil (dFade * LABEL_FADE_STEPS - 1.0e-9));

      const NODE* pRegion = Label_Region (Label_Build.pNode);
      if ((pRegion  &&  setRegion_Eye.count (pRegion) == 0)  ||  (Node_IsRegion (Label_Build.pNode)  &&  setRegion_Eye.count (Region_Key (Label_Build.pNode)) > 0))
         nFade = 0;

      DPOINT3             dp3Position = Label_Build.dp3Position;
      const SPHERE_BUILD* pSphere     = nullptr;

      auto itSphere = umpSphere.find (Label_Build.pBody);
      if (itSphere != umpSphere.end ())
      {
         pSphere     = itSphere->second;
         dp3Position = pSphere->dp3Position;
      }

      DVECTOR3 dv3To  = { dp3Position.dX - dp3Eye.dX, dp3Position.dY - dp3Eye.dY, dp3Position.dZ - dp3Eye.dZ };
      double   dDepth = dv3To.Dot (dv3Forward);
      double   dUp    = dv3To.Dot (dv3Up);

      // A star held at its minimum size keeps its shape.
      double dScale = 1.0;

      if (pSphere  &&  pSphere->bEmissive)
         dScale = std::max (1.0, dv3To.Length () * std::sin (0.5 * STAR_MIN_PX / dPixelPerRad) / pSphere->dRadiusM);

      // The disk's top on screen: the upper tangent to the body, taken in the
      // plane through the eye that holds the screen's up. How far the body
      // reaches toward that tangent depends on the tangent itself, so it is
      // refined from the line through the centre.
      double dPlane  = std::sqrt (dUp * dUp + dDepth * dDepth);
      double dCentre = std::atan2 (dUp, dDepth);
      double dAngle  = dCentre;

      for (int nPass = 0; nPass < LABEL_TANGENT_PASSES  &&  dAngle < TWO_PI; ++nPass)
      {
         double dReach = pSphere ? Sphere_Reach (*pSphere, dv3Up * std::cos (dAngle) - dv3Forward * std::sin (dAngle)) * dScale : 0.0;

         dAngle = (dPlane > dReach) ? dCentre + std::asin (dReach / dPlane) : TWO_PI;
      }

      bool bShow = !bAtmosphere  &&  nFade > 0  &&  dDepth > 0.0  &&  dAngle < LABEL_ANGLE_MAX;

      double dTick_X     = 0.0;
      double dTick_Base  = 0.0;
      double dLabel_Base = 0.0;

      if (bShow)
      {
         double dX = 0.5 * nW + dPixelPerRad * dv3To.Dot (dv3Right) / dDepth;
         double dY = 0.5 * nH + dPixelPerRad * std::tan (dAngle);

         dTick_X     = std::floor (dX) + 0.5;
         dTick_Base  = dY + LABEL_GAP_PX;
         dLabel_Base = std::round (dTick_Base + LABEL_TICK_PX);

         bShow = dTick_X > -0.5 * LABEL_RASTER_W  &&  dTick_X < nW + 0.5 * LABEL_RASTER_W  &&  dLabel_Base > -LABEL_HEIGHT_PX  &&  dTick_Base < nH;
      }

      if (bShow  &&  Label_Cache.sName != Label_Build.sName  &&  nRaster < LABEL_RASTER_BUDGET)
      {
         nRaster++;

         if (!pUi_Panel)
            pUi_Panel.reset (new DEP::UI_PANEL ());

         Label_Cache.aPixel.clear ();
         Label_Cache.dim   = { 0, 0 };
         Label_Raster (pEngine, *pUi_Panel, Label_Build.sName, Label_Cache.aPixel, Label_Cache.dim);
         Label_Cache.sName = Label_Build.sName;
         Label_Cache.nFade = -1;
      }

      if (bShow  &&  !Label_Cache.aPixel.empty ())
      {
         int   nGrey  = LABEL_GREY_DIM + (LABEL_GREY_FULL - LABEL_GREY_DIM) * (nFade - 1) / (LABEL_FADE_STEPS - 1);
         float fSrgb  = nGrey / 255.0f;
         float fLinear = (fSrgb <= 0.04045f) ? fSrgb / 12.92f : std::pow ((fSrgb + 0.055f) / 1.055f, 2.4f);

         if (Label_Cache.nFade != nFade)
         {
            Label_Cache.aPixel_Fade.resize (Label_Cache.aPixel.size ());
            for (size_t i = 0; i < Label_Cache.aPixel.size (); i += 4)
            {
               // Straight alpha. Halogen's unlit blend multiplies colour by
               // alpha after the sRGB conversion. Doing it here, before that
               // conversion, darkens the edges.
               Label_Cache.aPixel_Fade[i + 0] = static_cast<uint8_t> (nGrey);
               Label_Cache.aPixel_Fade[i + 1] = static_cast<uint8_t> (nGrey);
               Label_Cache.aPixel_Fade[i + 2] = static_cast<uint8_t> (nGrey);
               Label_Cache.aPixel_Fade[i + 3] = Label_Cache.aPixel[i + 3];
            }
            Label_Cache.nFade   = nFade;
            Label_Cache.nSerial = ++s_nSerial;
         }

         // A screen pixel position at the body's depth, in metres.
         double dMetre  = dDepth / dPixelPerRad;
         auto   fnPoint = [&] (double dX, double dY)
         {
            double dRight = (dX - 0.5 * nW) * dMetre;
            double dAbove = (dY - 0.5 * nH) * dMetre;

            DPOINT3 dp3Point = { dp3Eye.dX + dv3Forward.dX * dDepth + dv3Right.dX * dRight + dv3Up.dX * dAbove,
                                                   dp3Eye.dY + dv3Forward.dY * dDepth + dv3Right.dY * dRight + dv3Up.dY * dAbove,
                                                   dp3Eye.dZ + dv3Forward.dZ * dDepth + dv3Right.dZ * dRight + dv3Up.dZ * dAbove, };
            return Submit_Relative (dp3Submit, dp3Point);
         };

         double   dLabel_Left = std::round (dTick_X - 0.5 * Label_Cache.dim.nW);
         DVECTOR3 dv3AxisX    = dv3Right   * (Label_Cache.dim.nW * dMetre);
         DVECTOR3 dv3AxisY    = dv3Up      * (Label_Cache.dim.nH * dMetre);
         DVECTOR3 dv3AxisZ    = dv3Forward * -1.0;
         DPOINT3  dp3Anchor   = fnPoint (dLabel_Left + 0.5 * Label_Cache.dim.nW, dLabel_Base + 0.5 * Label_Cache.dim.nH);

         DMATRIX44 mPanel = DMATRIX33::Basis (dv3AxisX, dv3AxisY, dv3AxisZ).Homogeneous ();
         mPanel.Column (3, { dp3Anchor.dX, dp3Anchor.dY, dp3Anchor.dZ, 1.0 });

         PANEL_DATA Panel_Data;
         Panel_Data.mWorld = mPanel.Float ();
         Panel_Data.pbPixels             = Label_Cache.aPixel_Fade.data ();
         Panel_Data.dim                  = Label_Cache.dim;
         Panel_Data.nSerial              = Label_Cache.nSerial;
         Panel_Data.qwObjectIx           = Label_Build.qwKey;
         Panel_Data.bFilter              = PANEL_PROPERTIES::kLINEAR;
         aPanel_Data.push_back (Panel_Data);

         CURVE_DATA Curve_Data;
         Curve_Data.qwKey    = Label_Build.qwKey;
         Curve_Data.rgbColor = { fLinear, fLinear, fLinear };

         CURVE_POINT Curve_Point;
         Curve_Point.fRadius     = static_cast<float> (0.5 * LABEL_WIDTH_PX * dMetre);
         Curve_Point.dp3Position = fnPoint (dTick_X, dTick_Base);
         Curve_Data.aPoints.push_back (Curve_Point);
         Curve_Point.dp3Position = fnPoint (dTick_X, dLabel_Base);
         Curve_Data.aPoints.push_back (Curve_Point);
         aCurve_Data.push_back (std::move (Curve_Data));
      }
   }

   for (auto it = rState.m_mapLabel.begin (); it != rState.m_mapLabel.end ();)
   {
      if (it->second.nFrame != rState.m_nFrame)
         it = rState.m_mapLabel.erase (it);
      else
         ++it;
   }
}

// The up source's frame in WORLD axes: its rotation (the walk's frame is the
// world's). The view's own frame turns across zones (Up_Blend) and settles on
// this one.
static DMATRIX33 Up_Frame (const UP& Up)
{
   DMATRIX44 mFrame = Up.pSource ? Mat4_OrientOnly (Up.pSource->mWorld) : DMATRIX44::Identity ();

   return Mat4_Basis (mFrame);
}

// Height of the eye above the surface ellipsoid of the body pNode sits on.
// The surface child's bound is the ground; a body with no surface child uses
// its own. 0 on or under that ellipsoid, -1 when the body was not walked this
// frame. Tile selection floors its screen-space distance with this, so a tile
// the eye is inside does not refine to its leaves while the eye is still high,
// and does once the eye is on the ground.
static double Tile_Altitude (NODE* pNode, const std::vector<FRAME_BUILD>& aFrameBuild, const DPOINT3& dp3Eye)
{
   double             dAltitude  = -1.0;
   NODE*              pBody      = Body_Find (pNode);
   const FRAME_BUILD* pBodyFrame = pBody ? Frame_Find (aFrameBuild, Node_Key (pBody, 0)) : nullptr;

   if (pBodyFrame)
   {
      double           adBound[3] = { pBodyFrame->ad3Bound[0], pBodyFrame->ad3Bound[1], pBodyFrame->ad3Bound[2] };
      const DMATRIX44* pOrient    = &pBodyFrame->mWorld;
      DPOINT3          dp3Body    = { pBodyFrame->mWorld.adElement[12], pBodyFrame->mWorld.adElement[13], pBodyFrame->mWorld.adElement[14] };

      for (int nChild = 0; nChild < pBody->Node_Count (); ++nChild)
      {
         NODE*                  pChild    = pBody->Child (nChild);
         RMAP::MAP::MAP_OBJECT* pChildObj = pChild ? pChild->Map_Object () : nullptr;

         if (pChildObj  &&  pChildObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            RMAP::MAP::MAP_OBJECT_POD PodChild;

            pChildObj->GetPOD (PodChild);
            if (PodChild.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE)
            {
               const FRAME_BUILD* pSurface = Frame_Find (aFrameBuild, Node_Key (pChild, 0));

               adBound[0] = PodChild.Bound.d3Max[0];
               adBound[1] = PodChild.Bound.d3Max[1];
               adBound[2] = PodChild.Bound.d3Max[2];
               if (pSurface)
                  pOrient = &pSurface->mWorld;
               break;
            }
         }
      }

      DELLIPSOID6 de6Surface;
      DMATRIX33   dm33Orient;
      double      dEllip;

      Surface_Ellipsoid (adBound, pOrient, de6Surface, dm33Orient);
      dEllip = Surface_Radius (de6Surface, dm33Orient, dp3Eye - dp3Body);
      if (dEllip > 0.0)
         dAltitude = std::max (0.0, dp3Body.Distance (dp3Eye) - dEllip);
   }

   return dAltitude;
}

// The eye's height above the nearest surface of any star, planet or moon this
// frame walked, or above the bounding sphere of any celestial node whose
// contents have not streamed in (when the eye is outside it), never more than
// its height above the root's surface; -1 when nothing is measured yet. It sets
// the pace of free-fly travel and the wheel step (see VIEW), so approaching any
// body slows the eye whatever it is anchored to and before the body has even
// loaded, and a change of root leaves the speed alone. dp3Eye is metres in the
// frame the bodies were gathered in.
//
// Every surface is its ellipsoid (the three semi-axes), not the sphere of its
// equatorial radius. That sphere is outside the ground at higher latitudes
// (about 13 km at London, 17 km in Alaska, 5,900 km over Saturn's poles), so
// treating "inside the sphere" as the ground freezes travel while the eye is
// still in the air. The equator is the one place the two meet.
//
// pNode_Altitude is the node the height was measured above: pNode_Root
// (the surface of Root's body, else that body, else Root) for the root's
// surface, the surface of a drawn sphere, or a node whose contents have not
// streamed in. Null when nothing is measured.
static double View_Altitude (const std::vector<SPHERE_BUILD>& aSphereBuild, const std::vector<BOUND_BUILD>& aBoundBuild, const VIEWPORT::VIEW& View, const DPOINT3& dp3Eye, NODE* pNode_Root, NODE*& pNode_Altitude)
{
   DPOINT3 dp3Body   = View.m_dp3Root + View.m_dv3RootBody;
   double  dEllip    = Surface_Radius (View.m_de6RootSurface, View.m_dm33RootSurface, dp3Eye - dp3Body);
   double  dAltitude = -1.0;

   // Never negative: a negative altitude is the "not measured" mark below, and
   // an eye a hair under the ellipsoid (rounding, or riding the spin) would be
   // overwritten by the next body's height.
   if (dEllip > 0.0)
      dAltitude = std::max (0.0, dp3Body.Distance (dp3Eye) - dEllip);
   else if (View.m_dRootDistance >= 0.0)
      dAltitude = std::max (0.0, View.m_dRootDistance - View.m_dRootSurfaceRadius);

   pNode_Altitude = (dAltitude >= 0.0) ? pNode_Root : nullptr;

   for (const SPHERE_BUILD& sb : aSphereBuild)
   {
      if (sb.bRoot)
      {
         // Height above a body is above its ellipsoid; the root body's is the
         // one measured above, from the view's own eye. Root can be a
         // terrestrial object under the body, so the body is matched by its
         // own key.
         bool        bOwn      = View.m_qwRootBody != 0  &&  (sb.qwKey == View.m_qwRootBody  ||  (sb.pAnchor  &&  Node_Key (sb.pAnchor, 0) == View.m_qwRootBody));
         DELLIPSOID6 de6Sphere = { { 0.0, 0.0, 0.0 }, sb.dd3RadiusM };
         DVECTOR3    dv3Sphere = dp3Eye - sb.dp3Position;
         double      dSurface  = (bOwn  &&  dEllip > 0.0) ? dEllip : Surface_Radius (de6Sphere, sb.mOrient.Cartesian (), dv3Sphere);
         double      dHeight   = std::max (0.0, dv3Sphere.Length () - dSurface);

         if (dAltitude < 0.0  ||  dHeight < dAltitude)
         {
            dAltitude      = dHeight;
            pNode_Altitude = sb.pNode;
         }
      }
   }

   for (const BOUND_BUILD& bb : aBoundBuild)
   {
      double dHeight = bb.dp3Position.Distance (dp3Eye) - bb.dBoundM;

      if (dHeight > 0.0  &&  (dAltitude < 0.0  ||  dHeight < dAltitude))
      {
         dAltitude      = dHeight;
         pNode_Altitude = bb.pNode;
      }
   }

   return dAltitude;
}

// TEMPORARY -- one node's identity and the eye's distance from its origin, for
// the host's position diagnostic; left invalid for no node. The origin comes
// from the walk's frames, or for a node whose contents have not streamed in,
// its bound. Remove with the rest of the diag.
static void Diag_Anchor (VIEWPORT::ANCHOR& Anchor, NODE* pNode, const std::vector<FRAME_BUILD>& aFrameBuild, const std::vector<BOUND_BUILD>& aBoundBuild, const DPOINT3& dp3Eye)
{
   if (pNode)
   {
      Anchor.bValid     = true;
      Anchor.sName      = pNode->Name ();
      Anchor.sClass     = pNode->ClassName ();
      Anchor.sType      = pNode->TypeName ();
      Anchor.qwObjectIx = pNode->ObjectIx ();

      for (size_t i = 0; i < aFrameBuild.size ()  &&  Anchor.dDistance < 0.0; i++)
      {
         if (aFrameBuild[i].pNode == pNode)
            Anchor.dDistance = DPOINT3 { aFrameBuild[i].mWorld.adElement[12], aFrameBuild[i].mWorld.adElement[13], aFrameBuild[i].mWorld.adElement[14] }.Distance (dp3Eye);
      }

      for (size_t i = 0; i < aBoundBuild.size ()  &&  Anchor.dDistance < 0.0; i++)
      {
         if (aBoundBuild[i].pNode == pNode)
            Anchor.dDistance = aBoundBuild[i].dp3Position.Distance (dp3Eye);
      }
   }
}

// TEMPORARY -- the camera's turn from unrotated (+X forward, +Z top), for the
// host's position diagnostic. q and -q are the same turn, so it is always given
// with W >= 0 and the readout does not flip sign as the camera turns. Remove
// with the rest of the diag.
static DQUAT4 Diag_Rotation (const DVECTOR3& dv3Forward, const DVECTOR3& dv3Up)
{
   DQUAT4 dq4Rotation = DQUAT4::Basis (dv3Forward, dv3Up);

   if (dq4Rotation.dW < 0.0)
      dq4Rotation = { -dq4Rotation.dX, -dq4Rotation.dY, -dq4Rotation.dZ, -dq4Rotation.dW, };

   return dq4Rotation;
}

// TEMPORARY -- whether the eye has a location (latitude, longitude, altitude)
// on Root's body (pBody, from Root_Body), for the host's position diagnostic:
// Root is under a body (inside a body's atmosphere the eye rides its surface
// or a terrestrial object), or is itself a planet, moon, debris or satellite
// body. Not a star from outside: the nearest star holds the anchor across most
// of its system, where an altitude above it says nothing. Remove with the rest
// of the diag.
static bool Diag_Location (NODE* pRoot, NODE* pBody)
{
   int  nType   = Node_CelestialType (pRoot);
   bool bResult = pBody != nullptr
              &&  (pBody != pRoot
              ||   nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
              ||   nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
              ||   nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS
              ||   nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SATELLITE);

   return bResult;
}

// TEMPORARY -- the eye's geodetic position and facing on Root's body, for the
// host's position diagnostic: latitude and longitude (radians), the altitude
// above the surface along its normal, the surface's distance from the body's
// centre there, and the look's pitch above the horizontal and compass heading
// from north through east. The surface is the surface ellipsoid, any three
// radii. The surface frame is the body's: +Z the pole, +X longitude 0, +Y
// longitude 90 east (see Guide_Arcs, and DGEODETIC3 in Eclips3). On Earth the
// latitude reads like GPS; on a sphere it is the geocentric latitude, as
// DPOINT3::Geocentric gives. False when Root has no body surface. dv3Body is
// the eye's offset from the body's centre and dv3Forward the look (world
// axes). Remove with the rest of the diag.
static bool View_Geodetic (const VIEWPORT::VIEW& View, const DVECTOR3& dv3Body, const DVECTOR3& dv3Forward, VIEWPORT::POSITION& Position)
{
   bool              bResult    = false;
   const DDIAGONAL3& dd3Radius  = View.m_de6RootSurface.dd3Radius;

   if (View.m_qwRootBody != 0  &&  dd3Radius.Minimum () > 0.0)
   {
      DELLIPSOID6 de6Surface = { { 0.0, 0.0, 0.0 }, dd3Radius };
      DVECTOR3    dv3Local   = View.m_dm33RootSurface.Transpose () * dv3Body;
      double      dP         = std::sqrt (dv3Local.dX * dv3Local.dX + dv3Local.dY * dv3Local.dY);

      if (dP > 0.0  ||  dv3Local.dZ != 0.0)
      {
         DGEODETIC3 dgd3Eye = de6Surface.Geodetic (dv3Local.Point ());

         // The look against east, north and up (the normal) there.
         DVECTOR3 dv3Look  = de6Surface.Rotation (dgd3Eye).Conjugate ().Rotate (View.m_dm33RootSurface.Transpose () * dv3Forward);
         double   dHeading = std::atan2 (dv3Look.dX, dv3Look.dY);

         Position.dLatitude      = dgd3Eye.dLatitude;
         Position.dLongitude     = dgd3Eye.dLongitude;
         Position.dAltitude      = dgd3Eye.dAltitude;
         Position.dSurfaceRadius = de6Surface.Point ({ dgd3Eye.dLatitude, dgd3Eye.dLongitude, 0.0 }).Vector ().Length ();
         Position.dPitch         = std::asin (std::max (-1.0, std::min (1.0, dv3Look.dZ)));
         Position.bHeading       = dP > 0.0  &&  dv3Look.dX * dv3Look.dX + dv3Look.dY * dv3Look.dY > 1e-18;
         Position.dHeading       = (dHeading < 0.0) ? dHeading + TWO_PI : dHeading;
         bResult                 = true;
      }
   }

   return bResult;
}

// Place the free-fly eye on an absolute pose (true world metres, quaternion
// that turns +X onto the look). The eye is set against the world origin and
// the next frame re-roots it. Roll is discarded.
static void View_Pose_Apply (VIEWPORT::VIEW& View, const std::vector<FRAME_BUILD>& aFrameBuild, NODE* pSomRoot, int64_t ttNow, double dSpread, const VIEWPORT::CAMERA& Pose)
{
   View.m_qwRoot      = 0;
   View.m_dp3Root     = { 0.0, 0.0, 0.0 };
   View.m_dv3Position = Spread_Point (pSomRoot, ttNow, dSpread, Pose.dp3Position).Vector ();
   View_Root_Radii (View, aFrameBuild, nullptr);

   View.m_dm33Frame = DMATRIX33::Identity ();

   DVECTOR3 dv3Dir = Pose.dq4Rotation.Rotate (DVECTOR3 { 1.0, 0.0, 0.0 });
   if (dv3Dir.Length () > 1e-9)
      dv3Dir = dv3Dir.Unit ();

   View.m_dPhi   = static_cast<float> (std::asin (std::max (-1.0, std::min (1.0, -dv3Dir.dZ))));
   View.m_dTheta = static_cast<float> (std::atan2 (-dv3Dir.dY, -dv3Dir.dX));
}

// Rotate a vector by CAMERA.dq4Rotation (x, y, z, w). Identity forward is +X
// and identity up is +Z (Sneeze Z-up contract).
static DVECTOR3 RotateVec (const DQUAT4& q, double dX, double dY, double dZ)
{
   DVECTOR3 vOut;

   vOut.dX = (1.0 - 2.0 * (q.dY * q.dY + q.dZ * q.dZ)) * dX
           + (2.0 * (q.dX * q.dY - q.dW * q.dZ))       * dY
           + (2.0 * (q.dX * q.dZ + q.dW * q.dY))       * dZ;
   vOut.dY = (2.0 * (q.dX * q.dY + q.dW * q.dZ))       * dX
           + (1.0 - 2.0 * (q.dX * q.dX + q.dZ * q.dZ)) * dY
           + (2.0 * (q.dY * q.dZ - q.dW * q.dX))       * dZ;
   vOut.dZ = (2.0 * (q.dX * q.dZ - q.dW * q.dY))       * dX
           + (2.0 * (q.dY * q.dZ + q.dW * q.dX))       * dY
           + (1.0 - 2.0 * (q.dX * q.dX + q.dY * q.dY)) * dZ;

   return vOut;
}

static void NormalizeVec (DVECTOR3& v)
{
   double dLen = v.Length ();

   if (dLen > 1e-9)
   {
      v.dX /= dLen;
      v.dY /= dLen;
      v.dZ /= dLen;
   }
}

static void Xr_VecNorm (float a[3])
{
   float fLen = std::sqrt (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
   if (fLen > 1e-8f)
   {
      a[0] /= fLen;
      a[1] /= fLen;
      a[2] /= fLen;
   }
}

static float Xr_VecDot (const float a[3], const float b[3])
{
   float fDot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
   return fDot;
}

static void Xr_VecCross (const float a[3], const float b[3], float o[3])
{
   o[0] = a[1] * b[2] - a[2] * b[1];
   o[1] = a[2] * b[0] - a[0] * b[2];
   o[2] = a[0] * b[1] - a[1] * b[0];
}

// Tracking space is gravity-aligned Z-up. Keep the head's yaw and drop pitch
// and roll, so the fabric stays level to the physical world when the headset
// was tilted at the moment the seat was captured. Looking straight up or down
// has no horizontal forward, so yaw comes from the head's up instead.
static void Xr_SeatLevel (const float aHeadF[3], const float aHeadU[3], float aSeatFwd[3], float aSeatUp[3], float aSeatRight[3])
{
   aSeatFwd[0] = aHeadF[0];
   aSeatFwd[1] = aHeadF[1];
   aSeatFwd[2] = 0.0f;
   float fLen = std::sqrt (aSeatFwd[0] * aSeatFwd[0] + aSeatFwd[1] * aSeatFwd[1]);
   if (fLen < 1e-4f)
   {
      aSeatFwd[0] = aHeadU[0];
      aSeatFwd[1] = aHeadU[1];
      aSeatFwd[2] = 0.0f;
      fLen = std::sqrt (aSeatFwd[0] * aSeatFwd[0] + aSeatFwd[1] * aSeatFwd[1]);
   }
   if (fLen < 1e-4f)
   {
      aSeatFwd[0] = 0.0f;
      aSeatFwd[1] = 1.0f;
      aSeatFwd[2] = 0.0f;
   }
   else
   {
      aSeatFwd[0] /= fLen;
      aSeatFwd[1] /= fLen;
      aSeatFwd[2] = 0.0f;
   }

   aSeatUp[0] = 0.0f;
   aSeatUp[1] = 0.0f;
   aSeatUp[2] = 1.0f;
   Xr_VecCross (aSeatFwd, aSeatUp, aSeatRight);
   Xr_VecNorm (aSeatRight);
   Xr_VecCross (aSeatRight, aSeatFwd, aSeatUp);
   Xr_VecNorm (aSeatUp);
}

// Yaw-only rig axes in View's current local up-frame (m_dm33Frame).
// Forward follows View.m_dTheta without View.m_dPhi so a pitched desktop aim
// never tilts the physical floor against a level headset.
static void Xr_OrbitBasis (const VIEWPORT::VIEW& View, float aOrbF[3], float aOrbR[3], float aOrbU[3])
{
   double   dCosT  = std::cos (static_cast<double> (View.m_dTheta));
   double   dSinT  = std::sin (static_cast<double> (View.m_dTheta));
   DVECTOR3 dv3Fwd = View.m_dm33Frame * DVECTOR3 { -dCosT, -dSinT, 0.0 };
   DVECTOR3 dv3Rgt = View.m_dm33Frame * DVECTOR3 { -dSinT,  dCosT, 0.0 };
   DVECTOR3 dv3Up  = View.m_dm33Frame.Column (2);

   aOrbF[0] = static_cast<float> (dv3Fwd.dX);
   aOrbF[1] = static_cast<float> (dv3Fwd.dY);
   aOrbF[2] = static_cast<float> (dv3Fwd.dZ);
   Xr_VecNorm (aOrbF);

   aOrbR[0] = static_cast<float> (dv3Rgt.dX);
   aOrbR[1] = static_cast<float> (dv3Rgt.dY);
   aOrbR[2] = static_cast<float> (dv3Rgt.dZ);
   Xr_VecNorm (aOrbR);

   aOrbU[0] = static_cast<float> (dv3Up.dX);
   aOrbU[1] = static_cast<float> (dv3Up.dY);
   aOrbU[2] = static_cast<float> (dv3Up.dZ);
   Xr_VecNorm (aOrbU);
}

static void Xr_Place (const float aEye[3], const float aOrbR[3], const float aOrbU[3], const float aOrbF[3], const float aLocal[3], float aWorld[3])
{
   aWorld[0] = aEye[0] + aOrbR[0] * aLocal[0] + aOrbU[0] * aLocal[1] + aOrbF[0] * aLocal[2];
   aWorld[1] = aEye[1] + aOrbR[1] * aLocal[0] + aOrbU[1] * aLocal[1] + aOrbF[1] * aLocal[2];
   aWorld[2] = aEye[2] + aOrbR[2] * aLocal[0] + aOrbU[2] * aLocal[1] + aOrbF[2] * aLocal[2];
}

struct XR_EYE_FRAME
{
   DEP::XR_VIEW aView[2];
   CAMERA_DATA  aCam[2];
   CAMERA_DATA  HeadCam;
   int          nEyes;
   bool         bOk;
};

// Locate both OpenXR views and map them into submit-relative render space.
// dp3EyeSubmit is the rig eye already offset by Submit_Relative (dp3Submit, dp3Eye),
// keeping float32 camera coordinates near zero even at astronomical distances.
static XR_EYE_FRAME Xr_PrepareEyes (
   DEP::XR_RUNTIME* pXr,
   const CAMERA_DATA& Camera,
   const DPOINT3& dp3EyeSubmit,
   const VIEWPORT::VIEW& View,
   bool& bSeated,
   float aSeatFwd[3],
   float aSeatUp[3],
   float aSeatRight[3],
   float aSeatPos[3],
   float& fFovY)
{
   XR_EYE_FRAME Out = {};

   Out.nEyes = pXr->ViewCount ();
   if (Out.nEyes > 2)
      Out.nEyes = 2;

   bool bEyes = true;
   for (int nEye = 0; nEye < Out.nEyes; nEye++)
   {
      if (!pXr->AcquireView (nEye, Out.aView[nEye]))
         bEyes = false;
   }

   if (bEyes)
   {
      float aOrbF[3];
      float aOrbR[3];
      float aOrbU[3];
      Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);

      float aHeadPos[3] = { 0.0f, 0.0f, 0.0f };
      float aHeadF[3]   = { 0.0f, 0.0f, 0.0f };
      float aHeadU[3]   = { 0.0f, 0.0f, 0.0f };
      int   nPosN = 0;
      int   nOriN = 0;
      float fFovSum = 0.0f;
      int   nFovN = 0;

      for (int nEye = 0; nEye < Out.nEyes; nEye++)
      {
         const DEP::XR_VIEW& XrView = Out.aView[nEye];
         if (XrView.bPositionValid)
         {
            aHeadPos[0] += XrView.aPosition[0];
            aHeadPos[1] += XrView.aPosition[1];
            aHeadPos[2] += XrView.aPosition[2];
            nPosN++;
         }
         if (XrView.bOrientationValid)
         {
            aHeadF[0] += XrView.aDirection[0];
            aHeadF[1] += XrView.aDirection[1];
            aHeadF[2] += XrView.aDirection[2];
            aHeadU[0] += XrView.aUp[0];
            aHeadU[1] += XrView.aUp[1];
            aHeadU[2] += XrView.aUp[2];
            nOriN++;
         }
         if (XrView.fFovY > 0.2f)
         {
            fFovSum += XrView.fFovY;
            nFovN++;
         }
      }
      if (nPosN > 0)
      {
         aHeadPos[0] /= static_cast<float> (nPosN);
         aHeadPos[1] /= static_cast<float> (nPosN);
         aHeadPos[2] /= static_cast<float> (nPosN);
      }
      if (nOriN > 0)
      {
         aHeadF[0] /= static_cast<float> (nOriN);
         aHeadF[1] /= static_cast<float> (nOriN);
         aHeadF[2] /= static_cast<float> (nOriN);
         aHeadU[0] /= static_cast<float> (nOriN);
         aHeadU[1] /= static_cast<float> (nOriN);
         aHeadU[2] /= static_cast<float> (nOriN);
         Xr_VecNorm (aHeadF);
         Xr_VecNorm (aHeadU);
      }
      if (nFovN > 0)
         fFovY = fFovSum / static_cast<float> (nFovN);

      if (!bSeated  &&  nOriN > 0  &&  nPosN > 0)
      {
         Xr_SeatLevel (aHeadF, aHeadU, aSeatFwd, aSeatUp, aSeatRight);
         aSeatPos[0] = aHeadPos[0];
         aSeatPos[1] = aHeadPos[1];
         aSeatPos[2] = aHeadPos[2];
         bSeated = true;
      }

      CAMERA_DATA HeadCam = Camera;
      HeadCam.dp3Position  = dp3EyeSubmit;
      HeadCam.dv3Direction = { aOrbF[0], aOrbF[1], aOrbF[2] };
      HeadCam.dv3Up        = { aOrbU[0], aOrbU[1], aOrbU[2] };
      HeadCam.fFovY        = fFovY;

      if (bSeated  &&  nPosN > 0)
      {
         float aDpH[3] = {
            aHeadPos[0] - aSeatPos[0],
            aHeadPos[1] - aSeatPos[1],
            aHeadPos[2] - aSeatPos[2] };
         float dHeadR = Xr_VecDot (aSeatRight, aDpH);
         float dHeadU = Xr_VecDot (aSeatUp,    aDpH);
         float dHeadF = Xr_VecDot (aSeatFwd,   aDpH);
         HeadCam.dp3Position.dX = dp3EyeSubmit.dX + (aOrbR[0] * dHeadR + aOrbU[0] * dHeadU + aOrbF[0] * dHeadF);
         HeadCam.dp3Position.dY = dp3EyeSubmit.dY + (aOrbR[1] * dHeadR + aOrbU[1] * dHeadU + aOrbF[1] * dHeadF);
         HeadCam.dp3Position.dZ = dp3EyeSubmit.dZ + (aOrbR[2] * dHeadR + aOrbU[2] * dHeadU + aOrbF[2] * dHeadF);
      }

      if (bSeated  &&  nOriN > 0)
      {
         float dFR = Xr_VecDot (aSeatRight, aHeadF);
         float dFU = Xr_VecDot (aSeatUp,    aHeadF);
         float dFF = Xr_VecDot (aSeatFwd,   aHeadF);
         float dUR = Xr_VecDot (aSeatRight, aHeadU);
         float dUU = Xr_VecDot (aSeatUp,    aHeadU);
         float dUF = Xr_VecDot (aSeatFwd,   aHeadU);
         HeadCam.dv3Direction.dX = aOrbR[0] * dFR + aOrbU[0] * dFU + aOrbF[0] * dFF;
         HeadCam.dv3Direction.dY = aOrbR[1] * dFR + aOrbU[1] * dFU + aOrbF[1] * dFF;
         HeadCam.dv3Direction.dZ = aOrbR[2] * dFR + aOrbU[2] * dFU + aOrbF[2] * dFF;
         HeadCam.dv3Up.dX = aOrbR[0] * dUR + aOrbU[0] * dUU + aOrbF[0] * dUF;
         HeadCam.dv3Up.dY = aOrbR[1] * dUR + aOrbU[1] * dUU + aOrbF[1] * dUF;
         HeadCam.dv3Up.dZ = aOrbR[2] * dUR + aOrbU[2] * dUU + aOrbF[2] * dUF;
      }

      Out.HeadCam = HeadCam;

      for (int nEye = 0; nEye < Out.nEyes; nEye++)
      {
         const DEP::XR_VIEW& XrView = Out.aView[nEye];
         CAMERA_DATA EyeCam = HeadCam;
         EyeCam.dp3Position = dp3EyeSubmit;

         if (bSeated  &&  XrView.bPositionValid)
         {
            float aDp[3] = {
               XrView.aPosition[0] - aSeatPos[0],
               XrView.aPosition[1] - aSeatPos[1],
               XrView.aPosition[2] - aSeatPos[2] };
            float dLocalR = Xr_VecDot (aSeatRight, aDp);
            float dLocalU = Xr_VecDot (aSeatUp,    aDp);
            float dLocalF = Xr_VecDot (aSeatFwd,   aDp);
            EyeCam.dp3Position.dX = dp3EyeSubmit.dX + (aOrbR[0] * dLocalR + aOrbU[0] * dLocalU + aOrbF[0] * dLocalF);
            EyeCam.dp3Position.dY = dp3EyeSubmit.dY + (aOrbR[1] * dLocalR + aOrbU[1] * dLocalU + aOrbF[1] * dLocalF);
            EyeCam.dp3Position.dZ = dp3EyeSubmit.dZ + (aOrbR[2] * dLocalR + aOrbU[2] * dLocalU + aOrbF[2] * dLocalF);
         }

         EyeCam.fFovY   = XrView.fFovY;
         EyeCam.fAspect = XrView.fAspect;
         EyeCam.fAngleLeft  = XrView.fAngleLeft;
         EyeCam.fAngleRight = XrView.fAngleRight;
         EyeCam.fAngleUp    = XrView.fAngleUp;
         EyeCam.fAngleDown  = XrView.fAngleDown;
         EyeCam.bAsymmetricFov = true;
         Out.aCam[nEye] = EyeCam;
      }

      Out.bOk = true;
   }

   return Out;
}

struct FRUSTUM_PLANE
{
   float fA;
   float fB;
   float fC;
   float fD;
};

// Inward-facing plane through aPoint with normal aN. Inside is n·X + d >= 0.
static void Frustum_PlaneFromPointNormal (FRUSTUM_PLANE& Plane, const float aPoint[3], const float aN[3])
{
   float aUnit[3] = { aN[0], aN[1], aN[2] };
   Xr_VecNorm (aUnit);
   Plane.fA = aUnit[0];
   Plane.fB = aUnit[1];
   Plane.fC = aUnit[2];
   Plane.fD = -(aUnit[0] * aPoint[0] + aUnit[1] * aPoint[1] + aUnit[2] * aPoint[2]);
}

static void Frustum_FromCamera (const CAMERA_DATA& Camera, FRUSTUM_PLANE aPlane[6])
{
   float aF[3] = {
      static_cast<float> (Camera.dv3Direction.dX),
      static_cast<float> (Camera.dv3Direction.dY),
      static_cast<float> (Camera.dv3Direction.dZ) };
   float aUin[3] = {
      static_cast<float> (Camera.dv3Up.dX),
      static_cast<float> (Camera.dv3Up.dY),
      static_cast<float> (Camera.dv3Up.dZ) };
   Xr_VecNorm (aF);

   float aR[3];
   Xr_VecCross (aUin, aF, aR);
   float fR2 = aR[0] * aR[0] + aR[1] * aR[1] + aR[2] * aR[2];
   if (fR2 < 1e-12f)
   {
      float aAlt[3] = { 1.0f, 0.0f, 0.0f };
      Xr_VecCross (aAlt, aF, aR);
      fR2 = aR[0] * aR[0] + aR[1] * aR[1] + aR[2] * aR[2];
      if (fR2 < 1e-12f)
      {
         aAlt[0] = 0.0f;
         aAlt[1] = 1.0f;
         Xr_VecCross (aAlt, aF, aR);
      }
   }
   Xr_VecNorm (aR);
   float aU[3];
   Xr_VecCross (aF, aR, aU);
   Xr_VecNorm (aU);

   float aP[3] = {
      static_cast<float> (Camera.dp3Position.dX),
      static_cast<float> (Camera.dp3Position.dY),
      static_cast<float> (Camera.dp3Position.dZ) };

   float fNear = Camera.fNear;
   float fFar  = Camera.fFar;
   if (fNear < 1e-6f)
      fNear = 1e-6f;
   if (fFar <= fNear)
      fFar = fNear + 1.0f;

   float fTanL = 0.0f;
   float fTanR = 0.0f;
   float fTanU = 0.0f;
   float fTanD = 0.0f;
   if (Camera.bAsymmetricFov)
   {
      fTanL = std::tan (Camera.fAngleLeft);
      fTanR = std::tan (Camera.fAngleRight);
      fTanU = std::tan (Camera.fAngleUp);
      fTanD = std::tan (Camera.fAngleDown);
   }
   else
   {
      float fTanHalfV = std::tan (Camera.fFovY * 0.5f);
      float fTanHalfH = fTanHalfV * Camera.fAspect;
      fTanL = -fTanHalfH;
      fTanR =  fTanHalfH;
      fTanU =  fTanHalfV;
      fTanD = -fTanHalfV;
   }

   float aNearPt[3] = { aP[0] + aF[0] * fNear, aP[1] + aF[1] * fNear, aP[2] + aF[2] * fNear };
   float aFarPt[3]  = { aP[0] + aF[0] * fFar,  aP[1] + aF[1] * fFar,  aP[2] + aF[2] * fFar };
   float aNegF[3]   = { -aF[0], -aF[1], -aF[2] };

   float aDirL[3] = { aF[0] + aR[0] * fTanL, aF[1] + aR[1] * fTanL, aF[2] + aR[2] * fTanL };
   float aDirR[3] = { aF[0] + aR[0] * fTanR, aF[1] + aR[1] * fTanR, aF[2] + aR[2] * fTanR };
   float aDirU[3] = { aF[0] + aU[0] * fTanU, aF[1] + aU[1] * fTanU, aF[2] + aU[2] * fTanU };
   float aDirD[3] = { aF[0] + aU[0] * fTanD, aF[1] + aU[1] * fTanD, aF[2] + aU[2] * fTanD };

   float aNL[3];
   float aNR[3];
   float aNU[3];
   float aND[3];
   Xr_VecCross (aU,    aDirL, aNL);
   Xr_VecCross (aDirR, aU,    aNR);
   Xr_VecCross (aR,    aDirU, aNU);
   Xr_VecCross (aDirD, aR,    aND);

   Frustum_PlaneFromPointNormal (aPlane[0], aP,      aNL);
   Frustum_PlaneFromPointNormal (aPlane[1], aP,      aNR);
   Frustum_PlaneFromPointNormal (aPlane[2], aP,      aND);
   Frustum_PlaneFromPointNormal (aPlane[3], aP,      aNU);
   Frustum_PlaneFromPointNormal (aPlane[4], aNearPt, aF);
   Frustum_PlaneFromPointNormal (aPlane[5], aFarPt,  aNegF);
}

// Reject only when the box is entirely on the outward side of a plane.
// Boxes that straddle a plane (typical of a large mesh filling the view)
// stay visible -- clipping handles the overlap.
static bool Frustum_AabbVisible (const FRUSTUM_PLANE aPlane[6], const float aMin[3], const float aMax[3])
{
   bool bVisible = true;

   for (int nPlane = 0; nPlane < 6  &&  bVisible; nPlane++)
   {
      const FRUSTUM_PLANE& Plane = aPlane[nPlane];
      float fX = (Plane.fA >= 0.0f) ? aMax[0] : aMin[0];
      float fY = (Plane.fB >= 0.0f) ? aMax[1] : aMin[1];
      float fZ = (Plane.fC >= 0.0f) ? aMax[2] : aMin[2];
      if (Plane.fA * fX + Plane.fB * fY + Plane.fC * fZ + Plane.fD < 0.0f)
         bVisible = false;
   }

   return bVisible;
}

static bool Mesh_WorldAabb (const MESH_DATA& Mesh, float aMin[3], float aMax[3])
{
   bool bOk = false;

   if (Mesh.bBound)
   {
      aMin[0] = aMin[1] = aMin[2] =  1.0e30f;
      aMax[0] = aMax[1] = aMax[2] = -1.0e30f;

      for (int nCorner = 0; nCorner < 8; nCorner++)
      {
         float fX = (nCorner & 1) ? Mesh.aBoundMax[0] : Mesh.aBoundMin[0];
         float fY = (nCorner & 2) ? Mesh.aBoundMax[1] : Mesh.aBoundMin[1];
         float fZ = (nCorner & 4) ? Mesh.aBoundMax[2] : Mesh.aBoundMin[2];
         float fWx = Mesh.mWorld.afElement[0] * fX + Mesh.mWorld.afElement[4] * fY + Mesh.mWorld.afElement[8]  * fZ + Mesh.mWorld.afElement[12];
         float fWy = Mesh.mWorld.afElement[1] * fX + Mesh.mWorld.afElement[5] * fY + Mesh.mWorld.afElement[9]  * fZ + Mesh.mWorld.afElement[13];
         float fWz = Mesh.mWorld.afElement[2] * fX + Mesh.mWorld.afElement[6] * fY + Mesh.mWorld.afElement[10] * fZ + Mesh.mWorld.afElement[14];
         if (fWx < aMin[0]) aMin[0] = fWx;
         if (fWy < aMin[1]) aMin[1] = fWy;
         if (fWz < aMin[2]) aMin[2] = fWz;
         if (fWx > aMax[0]) aMax[0] = fWx;
         if (fWy > aMax[1]) aMax[1] = fWy;
         if (fWz > aMax[2]) aMax[2] = fWz;
      }

      bOk = true;

      float fDx = aMax[0] - aMin[0];
      float fDy = aMax[1] - aMin[1];
      float fDz = aMax[2] - aMin[2];
      float fPad = 0.01f * std::sqrt (fDx * fDx + fDy * fDy + fDz * fDz);
      if (fPad < 1.0e-4f)
         fPad = 1.0e-4f;
      aMin[0] -= fPad; aMin[1] -= fPad; aMin[2] -= fPad;
      aMax[0] += fPad; aMax[1] += fPad; aMax[2] += fPad;
   }

   return bOk;
}

// Visible in any of the cameras (stereo union). Missing AABBs stay visible.
static void Mesh_FrustumCull (std::vector<MESH_DATA>& aMesh, const CAMERA_DATA* aCamera, int nCamera)
{
   FRUSTUM_PLANE aFrustum[2][6];
   int nFrustum = 0;

   if (aCamera != nullptr)
   {
      for (int nCam = 0; nCam < nCamera  &&  nCam < 2; nCam++)
      {
         Frustum_FromCamera (aCamera[nCam], aFrustum[nFrustum]);
         nFrustum++;
      }
   }

   for (MESH_DATA& Mesh : aMesh)
   {
      bool bVisible = true;

      if (nFrustum > 0)
      {
         float aMin[3];
         float aMax[3];
         if (Mesh_WorldAabb (Mesh, aMin, aMax))
         {
            bVisible = false;
            for (int nF = 0; nF < nFrustum; nF++)
            {
               if (Frustum_AabbVisible (aFrustum[nF], aMin, aMax))
                  bVisible = true;
            }
         }
      }

      Mesh.bVisible = bVisible;
   }
}

// Phone passthrough uploads this into an ANARI image every new frame. A full
// sensor frame (and a buffer whose pointer moves each sample) makes Filament
// drop the texture handle. Keep one stable, even-sized image no wider than 640.
static void Camera_Fit (const uint8_t* pSrc, int nSrcW, int nSrcH, std::vector<uint8_t>& aDst, int& nDstW, int& nDstH)
{
   const int nMax = 640;

   nDstW = nSrcW;
   nDstH = nSrcH;
   if (nSrcW > nMax  ||  nSrcH > nMax)
   {
      if (nSrcW >= nSrcH)
      {
         nDstW = nMax;
         nDstH = std::max (1, nSrcH * nMax / nSrcW);
      }
      else
      {
         nDstH = nMax;
         nDstW = std::max (1, nSrcW * nMax / nSrcH);
      }
   }

   if (nDstW & 1)
      nDstW = std::max (2, nDstW - 1);
   if (nDstH & 1)
      nDstH = std::max (2, nDstH - 1);

   const size_t nBytes = static_cast<size_t> (nDstW) * static_cast<size_t> (nDstH) * 4u;
   if (aDst.size () != nBytes)
      aDst.assign (nBytes, 0);

   for (int nY = 0; nY < nDstH; nY++)
   {
      const int nSy = nY * nSrcH / nDstH;
      for (int nX = 0; nX < nDstW; nX++)
      {
         const int nSx = nX * nSrcW / nDstW;
         const uint8_t* pFrom = pSrc + (static_cast<size_t> (nSy) * static_cast<size_t> (nSrcW) + static_cast<size_t> (nSx)) * 4u;
         uint8_t* pTo = aDst.data () + (static_cast<size_t> (nY) * static_cast<size_t> (nDstW) + static_cast<size_t> (nX)) * 4u;
         pTo[0] = pFrom[0];
         pTo[1] = pFrom[1];
         pTo[2] = pFrom[2];
         pTo[3] = 255;
      }
   }
}

// Center crop. dKeepX / dKeepY are the fraction of the source each axis keeps.
// The crop is the window-shaped part of the lens, so the texture that fills
// the view frustum is the same rays the scene camera uses.
static void Image_Crop_Center (const uint8_t* pSrc, int nSrcW, int nSrcH, double dKeepX, double dKeepY, std::vector<uint8_t>& aDst, int& nDstW, int& nDstH)
{
   if (dKeepX < 0.05)
      dKeepX = 0.05;
   if (dKeepX > 1.0)
      dKeepX = 1.0;
   if (dKeepY < 0.05)
      dKeepY = 0.05;
   if (dKeepY > 1.0)
      dKeepY = 1.0;

   nDstW = static_cast<int> (static_cast<double> (nSrcW) * dKeepX);
   nDstH = static_cast<int> (static_cast<double> (nSrcH) * dKeepY);
   if (nDstW < 2)
      nDstW = 2;
   if (nDstH < 2)
      nDstH = 2;
   if (nDstW > nSrcW)
      nDstW = nSrcW;
   if (nDstH > nSrcH)
      nDstH = nSrcH;
   if (nDstW & 1)
      nDstW = std::max (2, nDstW - 1);
   if (nDstH & 1)
      nDstH = std::max (2, nDstH - 1);

   int nX0 = (nSrcW - nDstW) / 2;
   int nY0 = (nSrcH - nDstH) / 2;
   if (nX0 < 0)
      nX0 = 0;
   if (nY0 < 0)
      nY0 = 0;

   const size_t nBytes = static_cast<size_t> (nDstW) * static_cast<size_t> (nDstH) * 4u;
   if (aDst.size () != nBytes)
      aDst.assign (nBytes, 0);

   for (int nY = 0; nY < nDstH; nY++)
   {
      const uint8_t* pFrom = pSrc + (static_cast<size_t> (nY0 + nY) * static_cast<size_t> (nSrcW) + static_cast<size_t> (nX0)) * 4u;
      uint8_t* pTo = aDst.data () + static_cast<size_t> (nY) * static_cast<size_t> (nDstW) * 4u;
      std::memcpy (pTo, pFrom, static_cast<size_t> (nDstW) * 4u);
   }
}

void AGENT::COMPOSITOR::Execute_Render (JOB_COMPOSITOR* pJob_Compositor)
{
   VIEWPORT*           pViewport = pJob_Compositor->Viewport ();
   VIEWPORT::RENDERER* pRenderer = pViewport->Renderer ();
   IVIEWPORT*          pHost     = pViewport->Host ();

   // One simulation-clock reading per frame: the viewport's clock, which starts
   // at the wall clock and runs at the tab's time scale. Every node is placed at
   // this same instant.
   pViewport->m_ttNow = pViewport->Time ();

   int64_t             ttNow        = pViewport->m_ttNow;
   double              dSpread      = pViewport->Spread ();
   double              dTrailLength = pViewport->TrailLength ();

   int nHostW, nHostH;

   if (pRenderer  &&  pHost)
   {
      auto tpLoopStart = std::chrono::steady_clock::now ();

      pViewport->Size (nHostW, nHostH);

      DEP::XR_RUNTIME* pXr = pViewport->Engine () ? pViewport->Engine ()->XrRuntime () : nullptr;
      bool bXrSession = pXr  &&  pXr->HasSession ();
      bool bXrFrame   = false;
      bool bDoGpu     = true;
      static bool  s_bXrSeated = false;
      static float s_aXrFwd[3]   = { 0.0f, 1.0f, 0.0f };
      static float s_aXrUp[3]    = { 0.0f, 0.0f, 1.0f };
      static float s_aXrRight[3] = { 1.0f, 0.0f, 0.0f };
      static float s_aXrPos[3]   = { 0.0f, 0.0f, 0.0f };
      // Last frame's head look and up in the rig's orbit axes (right, up,
      // forward). The eyes are located only after the tiles are chosen, so the
      // tile frustum turns with the head through these, one frame behind.
      static bool  s_bXrHead         = false;
      static float s_aXrHeadFwd[3]   = { 0.0f, 0.0f, 1.0f };
      static float s_aXrHeadUp[3]    = { 0.0f, 1.0f, 0.0f };
      // Last HMD vertical FOV (radians). Xr_PrepareEyes updates this from the
      // real eye frustum; the first framed load still uses ~90° until then.
      static float s_fXrFovY     = static_cast<float> (90.0 * DEG_TO_RAD);

      // Wait before any Filament begin so a doffed/IDLE session cannot leave
      // BeginFrame unpaired, and so xrWaitFrame (not the unused activity
      // Surface) clocks the loop once the session is running.
      if (bXrSession)
      {
         if (pXr->WaitFrame ())
         {
            pXr->BeginFrame ();
            bXrFrame = true;
            bDoGpu   = pXr->ShouldRender ();
         }
         else
         {
            std::this_thread::sleep_for (std::chrono::milliseconds (16));
            bDoGpu = false;
         }
      }

      if (!bXrSession  &&  pHost->FrameSize (nHostW, nHostH))
      {
         pViewport->Resize (nHostW, nHostH);
         pRenderer->Resize (nHostW, nHostH);
      }

      VIEWPORT::INPUT Input = pViewport->Input_Consume ();
      VIEWPORT::VIEW& View = pViewport->View ();

#ifdef TEMPORARY_DIGIT_KEYS
      if (Input.nDigits || Input.nKeyEdges)
      {
         SCENE*     pScene     = pViewport->Scene ();
         FABRIC*    pFabric    = pScene ? pScene->Fabric_Primary () : nullptr;
         CONTAINER* pContainer = pFabric ? pFabric->Container () : nullptr;

         if (pContainer)
         {
            // Digits are codes 0..9. Queued edges are ASCII: uppercase letters,
            // or the unshifted character for other bare keys.
            for (int nDigit = 0; nDigit <= 9; nDigit++)
            {
               if (Input.nDigits & (1u << nDigit))
                  pContainer->Digit_Notify (pFabric->FabricIx (), (uint64_t) nDigit);
            }

            for (int i = 0; i < Input.nKeyEdges; i++)
               pContainer->Digit_Notify (pFabric->FabricIx (), Input.aKeyEdge[i]);
         }
      }
#endif

      auto tpNow = std::chrono::steady_clock::now ();
      float dDeltaSeconds = std::chrono::duration<float> (tpNow - pViewport->m_tpLastCameraUpdate).count ();
      pViewport->m_tpLastCameraUpdate = tpNow;

      if (dDeltaSeconds <= 0.0f  ||  dDeltaSeconds > 0.25f)
         dDeltaSeconds = 1.0f / 60.0f;

      // Left stick strafes on XY along the left controller's aim, mapped through
      // the same seat-to-orbit frame the headset is drawn in. Right stick X
      // snaps that orbit 45 degrees. Right stick Y moves up and down.
      if (bXrSession  &&  pXr)
      {
         pXr->Passthrough (pViewport->Passthrough ());

         float dStrafe  = 0.0f;
         float dForward = 0.0f;
         float dUp      = 0.0f;
         float dBoost   = 0.0f;
         float aTrackFwd[3] = { 0.0f, 0.0f, 0.0f };
         bool  bTrackFwd = false;
         float aHeadPos[3] = { 0.0f, 0.0f, 0.0f };
         bool  bHeadPos = false;
         float dYaw = 0.0f;
         pXr->Locomotion (dStrafe, dForward, dUp, dBoost, aTrackFwd, bTrackFwd, aHeadPos, bHeadPos, dYaw);

         float aZero[3] = { 0.0f, 0.0f, 0.0f };
         float aOrbF[3], aOrbR[3], aOrbU[3];
         Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);

         if (dYaw != 0.0f)
         {
            float aLocal[3] = { 0.0f, 0.0f, 0.0f };
            if (s_bXrSeated  &&  bHeadPos)
            {
               float aDp[3] = {
                  aHeadPos[0] - s_aXrPos[0],
                  aHeadPos[1] - s_aXrPos[1],
                  aHeadPos[2] - s_aXrPos[2] };
               aLocal[0] = Xr_VecDot (s_aXrRight, aDp);
               aLocal[1] = Xr_VecDot (s_aXrUp, aDp);
               aLocal[2] = Xr_VecDot (s_aXrFwd, aDp);
            }
            float aHead0[3];
            Xr_Place (aZero, aOrbR, aOrbU, aOrbF, aLocal, aHead0);
            View.Yaw (dYaw);
            Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);
            float aHead1[3];
            Xr_Place (aZero, aOrbR, aOrbU, aOrbF, aLocal, aHead1);
            View.m_dv3Position.dX += static_cast<double> (aHead0[0] - aHead1[0]);
            View.m_dv3Position.dY += static_cast<double> (aHead0[1] - aHead1[1]);
            View.m_dv3Position.dZ += static_cast<double> (aHead0[2] - aHead1[2]);
            Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);
         }

         float dLookX = 0.0f;
         float dLookY = 0.0f;
         if (bTrackFwd)
         {
            float aWorld[3] = { aTrackFwd[0], aTrackFwd[1], aTrackFwd[2] };
            if (s_bXrSeated)
            {
               float dR = Xr_VecDot (s_aXrRight, aTrackFwd);
               float dU = Xr_VecDot (s_aXrUp, aTrackFwd);
               float dF = Xr_VecDot (s_aXrFwd, aTrackFwd);
               aWorld[0] = aOrbR[0] * dR + aOrbU[0] * dU + aOrbF[0] * dF;
               aWorld[1] = aOrbR[1] * dR + aOrbU[1] * dU + aOrbF[1] * dF;
               aWorld[2] = aOrbR[2] * dR + aOrbU[2] * dU + aOrbF[2] * dF;
            }
            DVECTOR3 dv3LocalAim = View.m_dm33Frame.Transpose () * DVECTOR3 { aWorld[0], aWorld[1], aWorld[2] };
            dLookX = static_cast<float> (dv3LocalAim.dX);
            dLookY = static_cast<float> (dv3LocalAim.dY);
         }

         if (dStrafe != 0.0f  ||  dForward != 0.0f  ||  dUp != 0.0f)
            View.Move (dStrafe, dForward, dUp, dLookX, dLookY, dBoost, Input.dMoveScale, dDeltaSeconds);
      }

      if (pViewport->Engine ()  &&  pViewport->Engine ()->Vps ())
         pViewport->Engine ()->Vps ()->Tick (pViewport);

      // Orbit interaction releases a scene-driven pose so the user takes over.
      // Passthrough (AR) and an OpenXR session keep the tracked pose in charge:
      // touch and WASD must not steal the camera from the device or the HMD.
      if (!bXrSession  &&  !pViewport->Passthrough ()
          &&  (Input.nMouseDX != 0  ||  Input.nMouseDY != 0  ||  Input.dScrollY != 0.0f
               ||  Input.bKeyA  ||  Input.bKeyS  ||  Input.bKeyD  ||  Input.bKeyW
               ||  Input.bKeyQ  ||  Input.bKeyE
               ||  Input.bKeyLeft  ||  Input.bKeyRight  ||  Input.bKeyUp  ||  Input.bKeyDown))
         pViewport->Camera_Deactivate ();

      VIEWPORT::CAMERA CameraPose;
      bool bCamera_Active = pViewport->Camera_Active (CameraPose);

      DVECTOR3 vEye;
      DVECTOR3 vEyeMetre;
      DVECTOR3 vDir;
      DVECTOR3 vUp;

      if (bCamera_Active  &&  pViewport->Passthrough ())
      {
         DQUAT4 qPose = { CameraPose.dq4Rotation.dX, CameraPose.dq4Rotation.dY, CameraPose.dq4Rotation.dZ, CameraPose.dq4Rotation.dW };

         vEyeMetre.dX = CameraPose.dp3Position.dX;
         vEyeMetre.dY = CameraPose.dp3Position.dY;
         vEyeMetre.dZ = CameraPose.dp3Position.dZ;
         vEye    = vEyeMetre;
         vDir    = RotateVec (qPose, 1.0, 0.0, 0.0);
         vUp     = RotateVec (qPose, 0.0, 0.0, 1.0);
         NormalizeVec (vDir);

         double dDot = vUp.dX * vDir.dX + vUp.dY * vDir.dY + vUp.dZ * vDir.dZ;

         vUp.dX -= dDot * vDir.dX;
         vUp.dY -= dDot * vDir.dY;
         vUp.dZ -= dDot * vDir.dZ;
         if (vUp.Length () < 1e-9)
            vUp = { 0.0, 0.0, 1.0 };
         NormalizeVec (vUp);
      }
      else
      {
         // Eye in world metres from root + position (free-fly model).
         vEye.dX = View.m_dp3Root.dX + View.m_dv3Position.dX;
         vEye.dY = View.m_dp3Root.dY + View.m_dv3Position.dY;
         vEye.dZ = View.m_dp3Root.dZ + View.m_dv3Position.dZ;
         vDir    = View.Forward ();
         vUp     = View.m_dm33Frame.Column (2);
         vEyeMetre = { vEye.dX, vEye.dY, vEye.dZ };
      }

      // Phone AR turns look and up with the device, including roll. The eye
      // stays where the orbit already is, in render units. A metre pose would
      // be scaled again and land inside the scene.
      // The device heading is a compass bearing unrelated to the fabric, so
      // the first tracked frame records the yaw from the device look to the
      // orbit look and every frame turns by it about +Z. Pitch and roll stay
      // true to gravity; AR opens facing the content.
      // A VPS alignment replaces that yaw with the map heading and puts the
      // eye at the map position, while the look keeps following the device.
      VIEWPORT::ALIGNMENT Alignment;
      bool   bAligned = false;
      double aOrientation[4];
      // A fabric pose must not pin phone AR. The picture is the live camera;
      // the overlays have to turn with that same device look.
      if (!bXrSession  &&  pViewport->Orientation (aOrientation))
      {
         DQUAT4 qPose = { aOrientation[0], aOrientation[1], aOrientation[2], aOrientation[3] };
         DVECTOR3 vDevDir = RotateVec (qPose, 1.0, 0.0, 0.0);
         DVECTOR3 vDevUp  = RotateVec (qPose, 0.0, 0.0, 1.0);

         if (pViewport->Alignment (Alignment))
         {
            bAligned = true;
            pJob_Compositor->m_dOrientation_Yaw = Alignment.dYaw;
            pJob_Compositor->m_bOrientation_Ref = true;
            vEyeMetre = { Alignment.dp3Position.dX, Alignment.dp3Position.dY, Alignment.dp3Position.dZ };
            vEye      = vEyeMetre;
         }
         else if (!pJob_Compositor->m_bOrientation_Ref)
         {
            double dYaw = 0.0;
            if (std::hypot (vDevDir.dX, vDevDir.dY) > 1e-3  &&  std::hypot (vDir.dX, vDir.dY) > 1e-3)
               dYaw = std::atan2 (vDir.dY, vDir.dX) - std::atan2 (vDevDir.dY, vDevDir.dX);
            pJob_Compositor->m_dOrientation_Yaw = dYaw;
            pJob_Compositor->m_bOrientation_Ref = true;
         }

         double dCos = std::cos (pJob_Compositor->m_dOrientation_Yaw);
         double dSin = std::sin (pJob_Compositor->m_dOrientation_Yaw);
         vDir = { vDevDir.dX * dCos - vDevDir.dY * dSin, vDevDir.dX * dSin + vDevDir.dY * dCos, vDevDir.dZ };
         vUp  = { vDevUp.dX * dCos - vDevUp.dY * dSin, vDevUp.dX * dSin + vDevUp.dY * dCos, vDevUp.dZ };
         NormalizeVec (vDir);

         double dDot = vUp.dX * vDir.dX + vUp.dY * vDir.dY + vUp.dZ * vDir.dZ;
         vUp.dX -= dDot * vDir.dX;
         vUp.dY -= dDot * vDir.dY;
         vUp.dZ -= dDot * vDir.dZ;
         if (vUp.Length () < 1e-9)
            vUp = { 0.0, 0.0, 1.0 };
         NormalizeVec (vUp);
      }
      else
         pJob_Compositor->m_bOrientation_Ref = false;

      // Evolve the free-fly camera from this frame's input: drag turns the head,
      // the wheel and keys slide the eye. The fabric's authored pose is applied
      // once at placement. A later guest write marks a new pose active, and that
      // one is applied once below as well, so a panel can still move the camera.
      // A press that landed on a panel stays captured until release, so that
      // gesture drags the control instead of turning the head.
      bool bLook = Input.bMouseLeft  &&  !pViewport->Ray_Captured ();

      if (bXrSession  ||  pViewport->Passthrough ())
         View.Update (0, 0, 0.0f, 0.0, 0.0, false, false,
                      false, false, false, false, false, false,
                      false, false, false, false, false, Input.dMoveScale, dDeltaSeconds);
      else
         View.Update (Input.nMouseDX, Input.nMouseDY, Input.dScrollY, Input.dPointerX, Input.dPointerY, bLook, Input.bMouseRight,
                      Input.bKeyA, Input.bKeyS, Input.bKeyD, Input.bKeyW, Input.bKeyQ, Input.bKeyE,
                      Input.bKeyLeft, Input.bKeyRight, Input.bKeyUp, Input.bKeyDown, Input.bKeyShift, Input.dMoveScale, dDeltaSeconds);

      // TEMPORARY -- publish the movement diagnostic for the host's inspector.
      {
         VIEWPORT::MOVEMENT Movement;
         Movement.dAltitude       = View.m_dDiag_Altitude;
         Movement.dMoveScale      = Input.dMoveScale;
         Movement.dSpeedMps_Key   = View.m_dDiag_SpeedMps_Key;
         Movement.dSpeedMps_Shift = View.m_dDiag_SpeedMps_Shift;
         Movement.dWheelStep      = View.m_dDiag_WheelStep;
         Movement.dSpeedMps       = View.m_dDiag_SpeedMps;
         pViewport->Movement (Movement);
      }

      // Read the engine config once per frame (GetConfig locks) for the guides and
      // labels below. Read here (not per node) so the lock is taken once.
      SNEEZE::ENGINE::CONFIG Config = {};
      if (pViewport->Engine ())
         pViewport->Engine ()->GetConfig (Config);

      SCENE*  pScene       = pViewport->Scene ();
      FABRIC* pFabric_Root = pScene ? pScene->Fabric_Root () : nullptr;
      NODE*   pSomRoot     = pFabric_Root ? pFabric_Root->Node_Root () : nullptr;

      // Compositor state lives on the VIEWPORT (not this job) so it survives a
      // tab switch -- see VIEWPORT::COMPOSITOR_STATE.
      VIEWPORT::COMPOSITOR_STATE& rState = pViewport->CompositorState ();

      // Teardown / reload gate. A new SCENE object (initial load, F5, or a URL
      // navigation) is a true teardown: the tree last frame walked has been
      // freed (Fabric_Root_Destroy runs only in SCENE::~Impl). Reset the state
      // here, before anything below can reach into the torn-down tree. This
      // re-arms the one-shot camera placement and forgets the last frame's reach.
      // Learned extents are keyed only by composed OBJECTIX, which collides
      // across fabrics -- a 100-mesh Tester01 load must not leave AU-scale or
      // city-scale metres on Earth's keys. Incidental Scene_Invalidate (a body
      // streaming in) is deliberately NOT handled here (see below).
      if (pScene != rState.m_pScene_Last)
      {
         rState.m_pScene_Last = pScene;
         rState.m_dReach      = 0.0;
         rState.m_bFramed     = false;
         rState.m_mapExtent.clear ();
         rState.m_dCull_Terrestrial = TERRESTRIAL_LOAD_ANGULAR_RATIO;
         rState.m_dTile_Sse         = TILESET_SSE_MAX;
         rState.m_mapTrail.clear ();
         rState.m_mapSurface.clear ();

         // The camera's root body belonged to the freed tree.
         View.m_qwRoot = 0;

         s_bXrSeated                    = false;
         s_bXrHead                      = false;
         pJob_Compositor->m_dRenderScale = 0.0f;
         pJob_Compositor->m_bCameraHeld  = false;
         pJob_Compositor->m_bXrFramed    = false;

         // The regions the up came from are gone with the tree.
         rState.m_pUp_Region = nullptr;
         rState.m_pUp_Source = nullptr;
         rState.m_pRide_Node = nullptr;
      }

      rState.m_nFrame++;

      // The look basis is built in VIEW::Update (world axes). Far from a terrestrial
      // body it is forward-from-yaw/pitch with up = world +Z; near one it is re-based
      // onto the surface-normal frame. The camera's position is set once the eye is
      // known (see Submit_Origin).
      CAMERA_DATA Camera;
      Camera.dp3Position  = { vEye.dX, vEye.dY, vEye.dZ };
      Camera.dv3Direction = { vDir.dX, vDir.dY, vDir.dZ };
      Camera.dv3Up        = { vUp.dX,  vUp.dY,  vUp.dZ  };
      if (!bXrSession  &&  !bCamera_Active  &&  !pViewport->Passthrough ())
      {
         Camera.dv3Direction = View.m_dv3LookForward;
         Camera.dv3Up        = View.m_dv3LookUp;
      }
      else if (bXrSession  &&  s_bXrHead)
      {
         float aOrbF[3];
         float aOrbR[3];
         float aOrbU[3];
         float aZero[3] = { 0.0f, 0.0f, 0.0f };
         float aFwd[3];
         float aUp[3];

         Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);
         Xr_Place (aZero, aOrbR, aOrbU, aOrbF, s_aXrHeadFwd, aFwd);
         Xr_Place (aZero, aOrbR, aOrbU, aOrbF, s_aXrHeadUp, aUp);
         Camera.dv3Direction = { aFwd[0], aFwd[1], aFwd[2] };
         Camera.dv3Up        = { aUp[0],  aUp[1],  aUp[2]  };
      }

      int nW = pRenderer->GetWidth ();
      int nH = pRenderer->GetHeight ();

      // Desktop: the eye's focal length (EYE_FOCAL_PX) in physical pixels,
      // magnified by the tab's zoom. Quest eyes use the real HMD vertical FOV.
      // An active host pose (passthrough) supplies its own vertical FOV.
      double dFocalPx = EYE_FOCAL_PX * pViewport->DisplayScale () * pViewport->Zoom ();
      if (bXrSession)
         Camera.fFovY = s_fXrFovY;
      else if (bCamera_Active  &&  CameraPose.dFovY > 1e-4)
         Camera.fFovY = static_cast<float> (CameraPose.dFovY);
      else
         Camera.fFovY = static_cast<float> (2.0 * std::atan (0.5 * std::max (nH, 1) / dFocalPx));
      Camera.fAspect  = (nW > 0  &&  nH > 0) ? static_cast<float> (nW) / static_cast<float> (nH) : 1.0f;

      // Phone AR. The projection keeps the window aspect, so the swapchain is
      // not stretched across the display. The frustum is the window-shaped
      // crop of the lens, and the camera image is cropped to that same
      // rectangle before it is drawn on a quad that fills the frustum. The
      // picture and the overlays then share one set of rays.
      double dKeepX = 1.0;
      double dKeepY = 1.0;
      bool   bLens = false;
      if (!bXrSession  &&  pViewport->Passthrough ()  &&  pViewport->Engine ()  &&  pViewport->Engine ()->Capture ())
      {
         DEP::CAPTURE* pCapture = pViewport->Engine ()->Capture ();
         if (!pCapture->Device_IsOpen (0))
            pCapture->Device_Open (0);

         DEP::CAPTURE::INTRINSICS Lens;
         if (pCapture->Device_Intrinsics (0, Lens)  &&  Lens.nWidth > 1  &&  Lens.nHeight > 1  &&  Lens.dFy > 1.0)
         {
            double dTanY = (static_cast<double> (Lens.nHeight) * 0.5) / Lens.dFy;
            double dTanX = (Lens.dFx > 1.0) ? ((static_cast<double> (Lens.nWidth) * 0.5) / Lens.dFx) : dTanY;
            if (dTanY > 1e-6  &&  dTanX > 1e-6)
            {
               double dAspectW = (Camera.fAspect > 1e-3f) ? static_cast<double> (Camera.fAspect) : 1.0;
               double dFovTanY = dTanY;
               double dFovTanX = dTanX;
               if ((dTanX / dTanY) < dAspectW)
                  dFovTanY = dTanX / dAspectW;
               else
                  dFovTanX = dTanY * dAspectW;
               Camera.fFovY = static_cast<float> (2.0 * std::atan (dFovTanY));
               dKeepX = dFovTanX / dTanX;
               dKeepY = dFovTanY / dTanY;
               bLens = true;
            }
         }
      }

      // Pixels per radian at the centre of the view, for the body load gate,
      // the pixel gates and the curve drift measures.
      double dPixelPerRad = static_cast<double> (nH) / (2.0 * std::tan (static_cast<double> (Camera.fFovY) * 0.5));

      // Camera.fNear / fFar are set below, once the scene reach is known, so the
      // clip range can be expressed in rational world metres and the camera
      // committed there.

      pViewport->Accumulate (VIEWPORT::kACCUMULATE_INPUT, tpLoopStart);

      auto tpSceneStart = std::chrono::steady_clock::now ();

      std::vector<SPHERE_BUILD> aSphereBuild;
      std::vector<TRAIL_BUILD>  aTrail_Build;
      std::vector<GUIDE_BUILD>  aGuide_Build;
      std::vector<BOX_BUILD>    aBoxBuild;
      std::vector<LIGHT_BUILD>  aLightBuild;
      std::vector<PANEL_BUILD>  aPanelBuild;
      std::vector<MODEL_BUILD>  aModelBuild;
      std::vector<CUT_BUILD>    aCutBuild;
      std::vector<MESH_BUILD>   aMeshBuild;
      std::vector<RING_BUILD>   aRingBuild;
      std::vector<BOUND_BUILD>  aBoundBuild;
      std::vector<FRAME_BUILD>  aFrameBuild;
      std::vector<LABEL_BUILD>  aLabel_Build;

      // Proximity-driven lazy loading: nodes whose children should stream in, or
      // out, this frame (collected read-only during traversal, drained after it).
      std::vector<MAP_REQUEST> aExpand;
      std::vector<MAP_REQUEST> aCollapse;

      pScene = pViewport->Scene ();
      std::string sNavigate;
      if (pViewport->Navigate_Consume (sNavigate)  &&  pScene)
         pScene->Url (sNavigate);

      pFabric_Root = pScene ? pScene->Fabric_Root () : nullptr;
      pSomRoot = pFabric_Root ? pFabric_Root->Node_Root () : nullptr;
      SNEEZE::ENGINE* pEngine = pViewport->Engine ();

      // Config was already read once at the top of this frame (above the movement
      // diagnostic); thread its guide and label flags into the traversal.
      bool bGuides_Body  = Config.bGuides_Body;
      bool bGuides_Orbit = Config.bGuides_Orbit;
      bool bLabels_Body  = Config.bLabels_Body;

      // A standalone preview asks (once, after loading a model) that the camera
      // be re-framed to fit. Everything is 1:1 in metres, so frame the model at
      // its real metre extent (the reach measured last frame): the distance that
      // just fits a sphere of that radius at the current fovy is extent /
      // tan(fovy/2), with a small margin. The eye is placed back along the default
      // facing so it looks at the origin. One-shot; the user's subsequent
      // movement is left alone.
      //
      // A frame that places the camera takes whatever up it lands in (see
      // "Which way is up" below).
      bool bPlaced = false;

      if (pScene  &&  pScene->Frame_Consume ())
      {
         bPlaced = true;

         double dExtent = rState.m_dReach;
         if (dExtent < MIN_REACH)
            dExtent = 1.0;

         float  dTanHalfFovy = std::tan (Camera.fFovY * 0.5f);
         double dDist        = (dTanHalfFovy > 1e-4f) ? (dExtent / dTanHalfFovy * 1.15) : dExtent;

         View.m_dTheta = 0.3f;
         View.m_dPhi   = 0.4f;

         View.m_dm33Frame = DMATRIX33::Identity ();

         DVECTOR3 dv3Fwd = View.Forward ();
         View.m_qwRoot      = 0;
         View.m_dp3Root     = { 0.0, 0.0, 0.0 };
         View.m_dv3Position = { -dv3Fwd.dX * dDist, -dv3Fwd.dY * dDist, -dv3Fwd.dZ * dDist };
      }

      CAMERA_FRAME CamFrame;

      if (pScene)
         CamFrame = pScene->CameraFrame ();

      double dMaxReach = 0.0;

      // XR does not apply the fabric Camera_Active pose to the HMD (that pose is
      // often hundreds of metres out and turned the headset into a snow globe).
      // Proximity still needs that metre-space eye: map GLBs stream in from it
      // on desktop, and without it the headset sits on the first static mesh
      // while every other GLB stays below the angular-size gate.
      if (bXrSession  &&  bCamera_Active)
      {
         vEyeMetre.dX = CameraPose.dp3Position.dX;
         vEyeMetre.dY = CameraPose.dp3Position.dY;
         vEyeMetre.dZ = CameraPose.dp3Position.dZ;
      }

      // Camera position in world metres for the proximity gate: the root's centre
      // as of last frame plus the eye's offset from it. The root is moved to where
      // it stands this frame after traversal; a one-frame lag is
      // harmless for a proximity trigger.
      DPOINT3 dp3EyeMetre = View.m_dp3Root + View.m_dv3Position;

      if (pViewport->Scene_Invalidate_Consume ())
      {
         // Scene_Invalidate means only "the renderable set changed -- rebuild the
         // renderer scene." It fires constantly as bodies stream in (Branch_Add),
         // so it must NOT drop learned node extents (that would defeat the
         // proximity hysteresis and flicker Expand/Collapse every frame), the
         // camera's root, or the one-shot placement. Those reset ONLY on a true
         // teardown -- a new SCENE object -- handled at the top of the frame.
         pRenderer->InvalidateScene ();
      }

      // Pose on the CPU as soon as the model is parsed. Waiting for every
      // primitive to finish the GPU admit budget left headset avatars in the
      // bind pose for the whole upload, and a primitive that never admitted
      // never posed at all.
      const bool bPoseReady = !pViewport->Mesh_Notify_Consume ();

      // Hold the context live lock from this walk through panel submit. Node_Close
      // takes the same lock before deleting a node, so a panel (and its pixel
      // buffer) cannot be freed while this frame is still rasterizing or uploading it.
      CONTEXT* pContext_Live = pScene ? pScene->Context () : nullptr;
      std::vector<PANEL_CLICK> aClick;

      if (pContext_Live)
         pContext_Live->Live_Lock ();

      if (pSomRoot)
      {
         WORLD_FRAME rootFrame;
         if (rState.m_dCull_Terrestrial < TERRESTRIAL_LOAD_ANGULAR_RATIO)
            rState.m_dCull_Terrestrial = TERRESTRIAL_LOAD_ANGULAR_RATIO;

         TraverseNode (pSomRoot, rootFrame, ttNow, dSpread, pEngine, aSphereBuild, aTrail_Build, aGuide_Build, aLightBuild, aBoxBuild, aPanelBuild, aModelBuild, aRingBuild, aBoundBuild, aFrameBuild, aLabel_Build, aCutBuild, dMaxReach, dp3EyeMetre, PROXIMITY_LOAD_ANGULAR_RATIO, 1.0 / dPixelPerRad, rState.m_dCull_Terrestrial, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, rState.m_mapExtent);

         Cull_Terrestrial_Adjust (rState.m_dCull_Terrestrial, Terrestrial_Count (pSomRoot));
      }

      // The eye rides with its root to where that node stands this frame (the
      // view holds it as an offset from the root's origin, see VIEW). Inside a
      // body it also turns with it: when last frame's root was ridden and is
      // still the root, the eye's offset turns by how far the root has turned
      // since (its spin), and the up with it when the root is what gives the
      // up. The look follows the up, rebuilt from it, since View.Update built
      // it from the up before this turn. A root that has streamed out keeps
      // its last origin until another node takes over.
      const FRAME_BUILD* pRoot_Frame = Frame_Find (aFrameBuild, View.m_qwRoot);

      if (pRoot_Frame)
      {
         View.m_dp3Root = { pRoot_Frame->mWorld.adElement[12], pRoot_Frame->mWorld.adElement[13], pRoot_Frame->mWorld.adElement[14] };

         if (pRoot_Frame->pNode == rState.m_pRide_Node)
         {
            DMATRIX44 mTurn = Mat4_OrientOnly (pRoot_Frame->mWorld) * rState.m_dm33Ride.Inverse ().Homogeneous ();

            View.m_dv3Position = mTurn * View.m_dv3Position;

            if (rState.m_pUp_Source == pRoot_Frame->pNode)
            {
               View.m_dm33Frame      = Mat4_Basis (mTurn * View.m_dm33Frame.Homogeneous ());
               View.m_dv3LookForward = View.Forward ();
               View.m_dv3LookUp      = View.m_dm33Frame.Column (2);
            }
         }
      }

      DPOINT3 dp3Eye = View.m_dp3Root + View.m_dv3Position;
      if (bAligned)
         dp3Eye = Alignment.dp3Position;

      // Which way is up here, and the up frame in world axes (applied at the
      // end of the frame; see "Which way is up" there).
      UP        Up      = View_Up (aFrameBuild, dp3Eye);
      DMATRIX33 dm33Up  = Up_Blend (aFrameBuild, dp3Eye, View.m_dv3LookForward);

      RESOURCE_MANAGER* pResource_Manager = pEngine->Resource_Manager ();
      TILESET_FRUSTUM   Frustum;

      Tile_Frustum (dp3Eye, Camera, Frustum);

      // Models draw before the reach is taken, since they extend it.
      std::vector<CUT_PRISM> aCut;

      for (const CUT_BUILD& Cut_Build : aCutBuild)
      {
         CUT_PRISM Prism;

         Prism.mWorld = Cut_Build.mWorld;
         Prism.Cut    = Cut_Build.Cut;
         aCut.push_back (Prism);
      }

      if (rState.m_dTile_Sse < TILESET_SSE_MAX)
         rState.m_dTile_Sse = TILESET_SSE_MAX;
      rState.m_nTile_Bytes_Select = 0;

      for (const MODEL_BUILD& Model_Build : aModelBuild)
         Model_Emit (Model_Build, rState, pResource_Manager, pViewport, pRenderer->Mesh_Streaming (), dp3Eye, dPixelPerRad, Tile_Altitude (Model_Build.pNode, aFrameBuild, dp3Eye), &Frustum, bPoseReady, aCut, aMeshBuild, dMaxReach);

      Tile_Sse_Adjust (rState.m_dTile_Sse, rState.m_nTile_Bytes_Select);

      // Collapse/Expand drain after EndFrame. Collapsed meshes are omitted from
      // this frame's submit list so incremental ANARI sync releases their
      // objects (and helium copies Array2D host pixels) before Node_Close frees
      // the CPU buffers. Expanding after collapse avoids opening a child that
      // this frame's collapse is about to close.

      // One uniform per-scene render scale, applied at this single flatten seam:
      // metres (double) -> render units (float). Sized so the root-anchored
      // bounding sphere fills TARGET_EXTENT and the default camera frames it.
      // Every renderable -- celestial and physical alike -- rides this one scale.
      double dRenderScale = CameraFrame_Scale (CamFrame, dMaxReach, TARGET_EXTENT, MIN_REACH);
      pJob_Compositor->m_dRenderScale = static_cast<float> (dRenderScale);

      // The scene's reach this frame: what the walk drew, as far as it extends
      // from the walk's origin. It grows and shrinks as proximity streams
      // children in and out, and the far plane follows it. It is kept for a
      // preview re-frame, which runs before next frame's walk.
      double dReach = dMaxReach;
      rState.m_dReach = dReach;

      // Re-root onto this frame's anchor: inside a body, the node that says
      // which way is up there (so the eye rides it); otherwise the body or
      // region this frame chose (View_Anchor). The offset is re-expressed so the eye
      // itself does not move. Everything here is world metres; the camera and
      // every position are submitted relative to the submit origin
      // (Submit_Origin), so float32 keeps its precision near the camera however
      // far the eye is from the world origin.
      {
         const FRAME_BUILD* pAnchor = nullptr;

         if (Up.bBody)
            pAnchor = Up.pSource;
         else
         {
            NODE* pChosen = View_Anchor (aSphereBuild, aFrameBuild, Up.pRegion, pRoot_Frame ? pRoot_Frame->pNode : nullptr, dp3Eye);

            pAnchor = pChosen ? Frame_Find (aFrameBuild, Node_Key (pChosen, 0)) : pRoot_Frame;
         }

         if (pAnchor  &&  pAnchor != pRoot_Frame)
         {
            View.m_qwRoot      = Node_Key (pAnchor->pNode, 0);
            View.m_dp3Root     = { pAnchor->mWorld.adElement[12], pAnchor->mWorld.adElement[13], pAnchor->mWorld.adElement[14] };
            View.m_dv3Position = { dp3Eye.dX - View.m_dp3Root.dX, dp3Eye.dY - View.m_dp3Root.dY, dp3Eye.dZ - View.m_dp3Root.dZ };
            pRoot_Frame        = pAnchor;
         }
      }

      // Feed the navigation speed governor and the surface floor: Root's body
      // and the eye's distance from it.
      View_Root_Radii (View, aFrameBuild, pRoot_Frame);

      NODE* pNode_Root     = pRoot_Frame ? pRoot_Frame->pNode : nullptr;
      NODE* pNode_Body     = Root_Body (pNode_Root);
      NODE* pNode_Surface  = Body_Surface (pNode_Body);
      NODE* pNode_Location = pNode_Surface ? pNode_Surface : (pNode_Body ? pNode_Body : pNode_Root);
      NODE* pNode_Altitude = nullptr;

      View.m_dAltitude = View_Altitude (aSphereBuild, aBoundBuild, View, dp3Eye, pNode_Location, pNode_Altitude);
      DPOINT3 dp3Submit = Submit_Origin (rState, dp3Eye, View.m_dAltitude, nullptr);
      Camera.dp3Position = Submit_Relative (dp3Submit, dp3Eye);

      // TEMPORARY -- publish the anchors, the eye's location and facing, and
      // the view's state for the host's inspector. Remove with the rest of the
      // diag.
      {
         NODE*              pAnchor         = pNode_Root;
         bool               bLocation       = Diag_Location (pNode_Root, pNode_Body);
         DMATRIX33          dm33World_Local = pRoot_Frame ? Mat4_OrientOnly (pRoot_Frame->mWorld).Cartesian ().Transpose () : DMATRIX33::Identity ();
         VIEWPORT::POSITION Position;

         Diag_Anchor (Position.Anchor_Up,       Up.pSource ? Up.pSource->pNode : nullptr, aFrameBuild, aBoundBuild, dp3Eye);
         Diag_Anchor (Position.Anchor_Camera,   pAnchor,                                  aFrameBuild, aBoundBuild, dp3Eye);
         Diag_Anchor (Position.Anchor_Movement, pNode_Altitude,                           aFrameBuild, aBoundBuild, dp3Eye);
         Diag_Anchor (Position.Anchor_Location, bLocation ? pNode_Location : nullptr,     aFrameBuild, aBoundBuild, dp3Eye);

         if (bLocation)
         {
            DVECTOR3 dv3Body = View.m_dv3Position - View.m_dv3RootBody;

            Position.bLatLon = View_Geodetic (View, dv3Body, View.m_dv3LookForward, Position);

            // Any body's surface, ellipsoid or not (a satellite's, a
            // transport's), sits at the body's centre; a map service places
            // the avatar by the eye in its axes.
            const FRAME_BUILD* pSurface_Frame = pNode_Surface ? Frame_Find (aFrameBuild, Node_Key (pNode_Surface, 0)) : nullptr;

            if (pSurface_Frame)
            {
               DMATRIX33 dm33World_Surface = Mat4_OrientOnly (pSurface_Frame->mWorld).Cartesian ().Transpose ();

               Position.bEye_Location        = true;
               Position.dv3Eye_Location      = dm33World_Surface * dv3Body;
               Position.dq4Rotation_Location = Diag_Rotation (dm33World_Surface * View.m_dv3LookForward, dm33World_Surface * View.m_dv3LookUp);
            }
         }

         // Away from every surface a map service places the avatar by the eye
         // in the axes of the node that says which way is up (a star system,
         // a galaxy, the universe). Its frame is the walk's, as the eye's is.
         if (Up.pSource)
         {
            DMATRIX33 dm33Walk_Up  = Mat4_OrientOnly (Up.pSource->mWorld).Cartesian ().Transpose ();
            DMATRIX33 dm33World_Up = Up_Frame (Up).Transpose ();
            DPOINT3   dp3Up        = { Up.pSource->mWorld.adElement[12], Up.pSource->mWorld.adElement[13], Up.pSource->mWorld.adElement[14] };

            Position.dv3Eye_Up      = dm33Walk_Up * (dp3Eye - dp3Up);
            Position.dq4Rotation_Up = Diag_Rotation (dm33World_Up * View.m_dv3LookForward, dm33World_Up * View.m_dv3LookUp);
         }

         Position.dp3Eye            = dp3Eye;
         Position.dv3Forward        = View.m_dv3LookForward;
         Position.dq4Rotation       = Diag_Rotation (View.m_dv3LookForward, View.m_dv3LookUp);
         Position.dv3Eye_Local      = dm33World_Local * View.m_dv3Position;
         Position.dv3Forward_Local  = dm33World_Local * View.m_dv3LookForward;
         Position.dq4Rotation_Local = Diag_Rotation (Position.dv3Forward_Local, dm33World_Local * View.m_dv3LookUp);
         Position.dv3Up             = View.m_dm33Frame.Column (2);
         Position.dv3Up_Local       = dm33World_Local * Position.dv3Up;

         pViewport->Position (Position);
      }

      // Clip planes. Render depth is infinite-far reverse-Z in Filament no matter
      // what far is, so far only bounds culling + the shadow cascades -- set it to
      // the camera's reach across the drawn scene (eye distance from the walk's
      // origin plus the scene reach) so everything in view is
      // culled/shadowed and the cascades don't stretch across empty space. Near is
      // a small local floor for maximum reverse-Z precision.
      double dCameraReach = dp3Eye.Vector ().Length () + dReach;
      double dFarWorld    = std::max (FAR_PLANE_MIN, dCameraReach * 1.2);
      double dNearWorld   = REVERSE_Z_NEAR_M;
      Camera.fNear = static_cast<float> (dNearWorld);
      Camera.fFar  = static_cast<float> (dFarWorld);

      if (CamFrame.bBounds)
         pJob_Compositor->m_bCameraHeld = false;

      // A fabric that states its own Data.Camera Position/Rotation with Bounds
      // off seeds the OpenXR rig View once in 1:1 world metres.
      if (bXrSession  &&  !CamFrame.bBounds  &&  (CamFrame.bPosition  ||  CamFrame.bRotation))
      {
         CameraFrame_Pose (CamFrame, pViewport, 1.0, dMaxReach, MIN_REACH, pJob_Compositor->m_bCameraHeld);
         dp3Eye             = View.m_dp3Root + View.m_dv3Position;
         dp3Submit          = Submit_Origin (rState, dp3Eye, View.m_dAltitude, nullptr);
         Camera.dp3Position = Submit_Relative (dp3Submit, dp3Eye);
      }

      XR_EYE_FRAME XrEyes = {};
      if (bXrSession  &&  bDoGpu  &&  pXr)
      {
         XrEyes = Xr_PrepareEyes (pXr, Camera, Camera.dp3Position, View, s_bXrSeated, s_aXrFwd, s_aXrUp, s_aXrRight, s_aXrPos, s_fXrFovY);
         if (XrEyes.bOk)
         {
            float aOrbF[3];
            float aOrbR[3];
            float aOrbU[3];
            float aFwd[3] = { static_cast<float> (XrEyes.HeadCam.dv3Direction.dX), static_cast<float> (XrEyes.HeadCam.dv3Direction.dY), static_cast<float> (XrEyes.HeadCam.dv3Direction.dZ) };
            float aUp[3]  = { static_cast<float> (XrEyes.HeadCam.dv3Up.dX), static_cast<float> (XrEyes.HeadCam.dv3Up.dY), static_cast<float> (XrEyes.HeadCam.dv3Up.dZ) };

            Xr_OrbitBasis (View, aOrbF, aOrbR, aOrbU);
            s_aXrHeadFwd[0] = Xr_VecDot (aOrbR, aFwd);
            s_aXrHeadFwd[1] = Xr_VecDot (aOrbU, aFwd);
            s_aXrHeadFwd[2] = Xr_VecDot (aOrbF, aFwd);
            s_aXrHeadUp[0]  = Xr_VecDot (aOrbR, aUp);
            s_aXrHeadUp[1]  = Xr_VecDot (aOrbU, aUp);
            s_aXrHeadUp[2]  = Xr_VecDot (aOrbF, aUp);
            s_bXrHead       = true;

            Camera = XrEyes.HeadCam;
         }
      }

      // Camera basis in world metres, for the host to turn a screen pixel into
      // a ray that matches this frame.
      {
         DVECTOR3 dv3Forward = Vec3_Unit (Camera.dv3Direction, { 1.0, 0.0, 0.0 });
         DVECTOR3 dv3Up      = Camera_ScreenUp (Camera.dv3Direction, Camera.dv3Up);
         DVECTOR3 dv3Right   = Vec3_Unit (dv3Forward.Cross (dv3Up), { 0.0, 1.0, 0.0 });

         pViewport->Pointer_Basis (dp3Eye, dv3Forward, dv3Right, dv3Up, std::tan (static_cast<double> (Camera.fFovY) * 0.5), static_cast<double> (Camera.fAspect), nW, nH);
      }

      pRenderer->SetCamera (Camera);

      // One-shot camera placement for this scene. Gated on the primary fabric
      // being resolved (Rule 1: make no attempt to place the camera until we know
      // whether a pose was authored) and on the scene having real extent, so a
      // pose is never applied against an empty tree. The state is set here and
      // takes effect next frame; the scene is still streaming, so the 1-2 frame
      // settle (the eye is re-rooted onto its true home body as that body loads)
      // is invisible. After placement the camera is the user's. A later guest
      // write (the else branch) moves it once more, then releases it.
      VIEWPORT::CAMERA Pose;

      if (!rState.m_bFramed  &&  pViewport->IsPrimaryResolved ()  &&  dReach > MIN_REACH)
      {
         if (pViewport->Camera_Active (Pose))
         {
            // Rule 2 -- place exactly. The pose is in true world metres; mapped
            // into the spread world, the eye is set against the world origin with
            // no root, and the next frame re-roots it onto the body it rides with.
            // Look direction = pose quaternion applied to identity-forward (+X).
            // The next frame carries the look into the up there (see "Which way
            // is up" below).
            View_Pose_Apply (View, aFrameBuild, pSomRoot, ttNow, dSpread, Pose);
            pViewport->Camera_Deactivate ();
         }
         else
         {
            // Rule 1, no-pose branch -- frame the whole scene. Look toward the
            // walk's origin from a distance that fits the measured reach at the
            // current fovy, with a small margin. The eye sits back along -forward.
            float  dTanHalfFovy = std::tan (Camera.fFovY * 0.5f);
            double dDist        = (dTanHalfFovy > 1e-4f) ? (dReach / dTanHalfFovy * 1.15) : dReach;

            if (bXrSession)
               View.m_dPhi = 0.0f;

            DVECTOR3 dv3Fwd = View.Forward ();
            View.m_qwRoot      = 0;
            View.m_dp3Root     = { 0.0, 0.0, 0.0 };
            View.m_dv3Position = { -dv3Fwd.dX * dDist, -dv3Fwd.dY * dDist, -dv3Fwd.dZ * dDist };
            View_Root_Radii (View, aFrameBuild, nullptr);
         }

         rState.m_bFramed = true;
         bPlaced          = true;
      }
      else if (rState.m_bFramed  &&  pViewport->Camera_Active (Pose))
      {
         // A guest write after placement (a panel button). One shot, same as the
         // authored pose: the free-fly camera takes it on the next frame, then
         // the pose is released so the user can fly on from there.
         View_Pose_Apply (View, aFrameBuild, pSomRoot, ttNow, dSpread, Pose);
         pViewport->Camera_Deactivate ();
         bPlaced = true;
      }

      // Each non-emissive body is pixel-gated on its drawn diameter. A star is
      // never hidden: it is drawn at least STAR_MIN_PX across. A camera inside
      // any body's bound (its atmosphere) hides every trail and guide.
      bool bAtmosphere = Up.bBody;

      std::vector<SPHERE_DATA> aSphere_Data;
      aSphere_Data.reserve (aSphereBuild.size ());
      for (const auto& sb : aSphereBuild)
      {
         VIEWPORT::COMPOSITOR_STATE::SURFACE_CACHE& Surface_Cache = rState.m_mapSurface[sb.qwKey];
         Surface_Cache.nFrame = rState.m_nFrame;

         double dEye        = sb.dp3Position.Distance (dp3Eye);
         double dRadius     = sb.dRadiusM;
         double dHysteresis = Surface_Cache.bSphere ? PIXEL_GATE_HYSTERESIS : 1.0;

         if (sb.bEmissive)
         {
            dRadius               = std::max (dRadius, dEye * std::sin (0.5 * STAR_MIN_PX / dPixelPerRad));
            Surface_Cache.bSphere = true;
         }
         else
            Surface_Cache.bSphere = Sphere_Pixels (dRadius, dEye, dPixelPerRad) >= SPHERE_MIN_PX * dHysteresis;

         // No placeholders: a body is drawn only once its resource has arrived,
         // a star's surface no differently from any other. A star's temperature
         // colours the light it casts, never the body itself.
         const uint8_t* pTex       = nullptr;
         DIM2           dimTexture = { 0, 0 };

         if (Surface_Cache.bSphere)
            pTex = Resource_Texture (rState, pResource_Manager, sb.qwKey, sb.pNode, dimTexture);

         if (Surface_Cache.bSphere  &&  pTex)
         {
            // A star held at its minimum size keeps its shape.
            double dScale = dRadius / sb.dRadiusM;

            SPHERE_DATA Sphere_Data;
            Sphere_Data.qwKey           = sb.qwKey;
            Sphere_Data.dp3Position     = Submit_Relative (dp3Submit, sb.dp3Position);
            Sphere_Data.fd3Radius       = (sb.dd3RadiusM * DDIAGONAL3 { dScale, dScale, dScale }).Float ();
            Sphere_Data.bEmissive       = sb.bEmissive;
            Sphere_Data.rgbColor        = sb.rgbColor;
            Sphere_Data.pbTexturePixels = pTex;
            Sphere_Data.dimTexture      = dimTexture;

            // Narrow the body's render-frame rotation to float for the renderer's
            // instance transform.
            Sphere_Data.mOrient = sb.mOrient.Float ();

            aSphere_Data.push_back (Sphere_Data);
         }
      }

      std::vector<CURVE_DATA> aCurve_Data;
      aCurve_Data.reserve (aTrail_Build.size ());

      Trails_Build (aTrail_Build, rState, ttNow, dp3Eye, dp3Submit, dPixelPerRad, dTrailLength, bAtmosphere, aCurve_Data);

      // A body's guides are drawn once its drawn diameter passes GUIDE_MIN_PX, a
      // system's once its line's length does, an orbit's once its major axis's does and its trail's fade (Orbit_Fade) is
      // above 0, and are re-emitted as last built until they have visibly
      // drifted; an orbit's are dimmed by the same fade as its trail. The cache
      // holds them in metres in the walk's frame; each emit places them
      // relative to the camera. One orbit's guides are drawn at a time.
      Guides_Orbit_Nearest (aGuide_Build, dp3Eye);

      for (const GUIDE_BUILD& Guide_Build : aGuide_Build)
      {
         VIEWPORT::COMPOSITOR_STATE::SURFACE_CACHE& Surface_Cache = rState.m_mapSurface[Guide_Build.qwKey];
         Surface_Cache.nFrame = rState.m_nFrame;

         DPOINT3 dp3Center = Guide_Build.dp3Center;
         double  dRadius   = Guide_Build.dRadiusM;
         double  dReach    = Guide_Reach (Guide_Build);
         double  dEye      = dp3Center.Distance (dp3Eye);
         double  dFade     = Guide_Build.bOrbit ? Orbit_Fade (dp3Center, Guide_Build.dRatio, Guide_Build.dSize_Parent, false, Guide_Build.dp3Head, 0.0, dp3Eye) : 1.0;

         double dMinPx = GUIDE_MIN_PX * (Surface_Cache.bGuide ? PIXEL_GATE_HYSTERESIS : 1.0);
         Surface_Cache.bGuide = !bAtmosphere  &&  dFade > 0.0  &&  Sphere_Pixels (dRadius, dEye, dPixelPerRad) >= dMinPx;

         if (Surface_Cache.bGuide)
         {
            DVECTOR3 adv3Axis[4];
            Guide_Axes (Guide_Build, adv3Axis);

            double dNear       = Guide_Near (Guide_Build, dp3Eye, dReach);
            double dScreenFrac = 0.5 * GUIDE_WIDTH_PX / dPixelPerRad;

            if (Guide_Error (Surface_Cache, dp3Center, adv3Axis, dReach, dp3Eye, dNear, dScreenFrac, dPixelPerRad) >= GUIDE_ERROR_PX)
            {
               Surface_Cache.aGuide.clear ();
               Guides_Build (Guide_Build, dp3Eye, dScreenFrac, Surface_Cache.aGuide);

               Surface_Cache.dp3Center   = dp3Center;
               Surface_Cache.dReach      = dReach;
               Surface_Cache.dp3Eye      = dp3Eye;
               Surface_Cache.dNear       = dNear;
               Surface_Cache.dScreenFrac = dScreenFrac;
               std::copy (adv3Axis, adv3Axis + 4, Surface_Cache.adv3Axis);
            }

            for (const CURVE_DATA& Guide : Surface_Cache.aGuide)
            {
               CURVE_DATA Curve_Data;
               Curve_Data.qwKey    = Guide.qwKey;
               Curve_Data.rgbColor = Guide.rgbColor * static_cast<float> (dFade);
               Curve_Data.aPoints.reserve (Guide.aPoints.size ());
               for (const CURVE_POINT& Point : Guide.aPoints)
               {
                  CURVE_POINT Curve_Point;
                  Curve_Point.dp3Position = Submit_Relative (dp3Submit, Point.dp3Position);
                  Curve_Point.fRadius     = Point.fRadius;
                  Curve_Data.aPoints.push_back (Curve_Point);
               }
               aCurve_Data.push_back (std::move (Curve_Data));
            }
         }
         else
            Surface_Cache.aGuide.clear ();
      }

      // A ring is drawn once its outer diameter passes SPHERE_MIN_PX (and
      // until it falls under PIXEL_GATE_HYSTERESIS of that) and its texture
      // has arrived, as a lit, double-sided, alpha-blended mesh: the unit
      // annulus scaled to its outer radius in its node's frame. It joins the
      // glTF draws and is made submit-relative with them.
      for (const RING_BUILD& Ring_Build : aRingBuild)
      {
         VIEWPORT::COMPOSITOR_STATE::RING_CACHE& Ring_Cache = rState.m_mapRing[Ring_Build.qwKey];
         Ring_Cache.nFrame = rState.m_nFrame;

         DPOINT3 dp3Center = { Ring_Build.mWorld.adElement[12], Ring_Build.mWorld.adElement[13], Ring_Build.mWorld.adElement[14] };
         double dScale = Mat4_Scale (Ring_Build.mWorld);
         double dMinPx = SPHERE_MIN_PX * (rState.m_mapHold.count (Ring_Build.qwKey) ? PIXEL_GATE_HYSTERESIS : 1.0);

         const uint8_t* pTex       = nullptr;
         DIM2           dimTexture = { 0, 0 };

         if (Sphere_Pixels (Ring_Build.dOuter * dScale, dp3Center.Distance (dp3Eye), dPixelPerRad) >= dMinPx)
            pTex = Resource_Texture (rState, pResource_Manager, Ring_Build.qwKey, Ring_Build.pNode, dimTexture);

         if (pTex)
         {
            // New geometry goes into fresh buffers, so the renderer, which keys
            // geometry by its vertex pointers, never mistakes it for the old.
            float fInner = static_cast<float> (Ring_Build.dInner / Ring_Build.dOuter);
            if (Ring_Cache.Geometry.aIndices.empty ()  ||  Ring_Cache.fInner != fInner)
            {
               UV_SPHERE Geometry;
               GenerateUnitRing (Geometry, fInner, RING_SLICES);
               std::swap (Ring_Cache.Geometry, Geometry);
               Ring_Cache.fInner = fInner;
            }

            MESH_DATA& Mesh_Data = Ring_Cache.Mesh_Data;
            Mesh_Data.pfPosition      = Ring_Cache.Geometry.aPositions.data ();
            Mesh_Data.pfNormal        = Ring_Cache.Geometry.aNormals.data ();
            Mesh_Data.pfTexCoord      = Ring_Cache.Geometry.aTexCoords.data ();
            Mesh_Data.puIndex         = Ring_Cache.Geometry.aIndices.data ();
            Mesh_Data.uCount_Vertex   = static_cast<uint32_t> (Ring_Cache.Geometry.aPositions.size () / 3);
            Mesh_Data.uCount_Index    = static_cast<uint32_t> (Ring_Cache.Geometry.aIndices.size ());
            Mesh_Data.fMetallic       = 0.0f;
            Mesh_Data.fRoughness      = 1.0f;
            Mesh_Data.pbTexturePixels = pTex;
            Mesh_Data.dimTexture      = dimTexture;
            Mesh_Data.eTextureWrapS   = DEP::GLTF_TEXTURE::kCLAMP;
            Mesh_Data.eTextureWrapT   = DEP::GLTF_TEXTURE::kCLAMP;
            Mesh_Data.bDoubleSided    = true;
            Mesh_Data.eAlpha          = DEP::GLTF_MATERIAL::kBLEND;

            MESH_BUILD mb;
            mb.mWorld          = Ring_Build.mWorld * DMATRIX44::Scale ({ Ring_Build.dOuter, Ring_Build.dOuter, Ring_Build.dOuter });
            mb.pSrc            = &Mesh_Data;
            mb.pInstanceOwner  = Ring_Build.pNode;
            mb.nDrawIx         = 0;
            aMeshBuild.push_back (mb);
         }
      }

      // Forget the trails, surfaces and rings whose nodes were not traversed
      // this frame.
      for (auto it = rState.m_mapTrail.begin (); it != rState.m_mapTrail.end ();)
      {
         if (it->second.nFrame != rState.m_nFrame)
            it = rState.m_mapTrail.erase (it);
         else
            ++it;
      }

      for (auto it = rState.m_mapSurface.begin (); it != rState.m_mapSurface.end ();)
      {
         if (it->second.nFrame != rState.m_nFrame)
            it = rState.m_mapSurface.erase (it);
         else
            ++it;
      }

      for (auto it = rState.m_mapRing.begin (); it != rState.m_mapRing.end ();)
      {
         if (it->second.nFrame != rState.m_nFrame)
            it = rState.m_mapRing.erase (it);
         else
            ++it;
      }

      Lights_Star_Cull (aLightBuild, aFrameBuild, dp3Eye);

      std::vector<LIGHT_DATA> aLight;
      aLight.reserve (aLightBuild.size ());

      for (const LIGHT_BUILD& Light_Build : aLightBuild)
      {
         LIGHT_DATA Light_Data;
         Light_Data.eType = Light_Build.eType;

         bool   bPositional = (Light_Build.eType == LIGHT_DATA::kPOINT  ||  Light_Build.eType == LIGHT_DATA::kSPOT  ||  Light_Build.eType == LIGHT_DATA::kPOINT__DEPRECATED  ||  Light_Build.eType == LIGHT_DATA::kSPOT__DEPRECATED);

         // A positional light is placed submit-relative like the geometry it
         // lights. A directional/ambient light has no position.
         if (bPositional)
            Light_Data.dp3Position = Submit_Relative (dp3Submit, Light_Build.dp3Position);
         else
            Light_Data.dp3Position = Light_Build.dp3Position;

         Light_Data.dv3Direction  = Light_Build.dv3Direction;
         Light_Data.rgbColor      = Light_Build.rgbColor;

         if (Light_Build.bStar)
         {
            // The camera's distance from the star sets the light (see
            // STAR_GAIN): bodies near the camera, the only ones big enough to
            // see, are lit at E0 * (STAR_REF_AU / distance)^STAR_FALLOFF. The
            // distance changes smoothly, so the light never jumps.
            double dCam = std::min (std::max (dp3Eye.Distance (Light_Build.dp3Position), 1.0), STAR_REF_MAX);
            double dE   = Light_Build.fIntensity * STAR_GAIN * std::pow (STAR_REF_AU / dCam, STAR_FALLOFF);

            Light_Data.fIntensity = static_cast<float> (dE * dCam * dCam);
         }
         else if (bPositional  &&  Light_Build.bCompensate)
         {
            // An embed-authored point/spot light: dWorldScale^2 keeps its 1/r^2
            // invariant under the embed's world scale.
            double dFull = Light_Build.dWorldScale;
            Light_Data.fIntensity = static_cast<float> (Light_Build.fIntensity * dFull * dFull);
         }
         else
            Light_Data.fIntensity = Light_Build.fIntensity;

         Light_Data.fOpeningAngle = Light_Build.fOpeningAngle;
         Light_Data.fFalloffAngle = Light_Build.fFalloffAngle;

         // Auto-promote to a "global" (froxel-bypassing) light. A star is always
         // global; any positional light whose true distance from the CAMERA
         // exceeds the froxel-safe band is promoted so it still lights the scene
         // (the froxel grid cannot reach it).
         if (bPositional)
         {
            double dCamLight = dp3Eye.Distance (Light_Build.dp3Position);
            Light_Data.bGlobal = Light_Build.bStar  ||  (dCamLight > GLOBAL_LIGHT_PROMOTE_M);
         }

         // Reach from the light's own strength (see LIGHT_REACH_LUX), the same
         // whether the light is froxel-culled or global, so promotion changes
         // nothing on screen. A star keeps 0: Halogen derives a scene-spanning
         // radius from the intensity. Directional lights have no radius.
         if (bPositional)
         {
            if (Light_Build.bStar)
               Light_Data.fRadius = 0.0f;
            else
               Light_Data.fRadius = static_cast<float> (std::max (std::sqrt (Light_Data.fIntensity / LIGHT_REACH_LUX), LIGHT_REACH_MIN_M));
         }

         aLight.push_back (Light_Data);
      }

      std::vector<BOX_DATA> aBox_Data;
      aBox_Data.reserve (aBoxBuild.size ());
      for (const auto& bb : aBoxBuild)
      {
         DPOINT3 dp3C  = { bb.mWorld.adElement[12], bb.mWorld.adElement[13], bb.mWorld.adElement[14] };
         DPOINT3 dp3Cp = Submit_Relative (dp3Submit, dp3C);

         DMATRIX44 mSubmit = bb.mWorld;
         mSubmit.Column (3, { dp3Cp.dX, dp3Cp.dY, dp3Cp.dZ, mSubmit.adElement[15] });

         BOX_DATA Box_Data;
         Box_Data.mWorld   = mSubmit.Float ();
         Box_Data.rgbColor = bb.rgbColor;
         aBox_Data.push_back (Box_Data);
      }

      // Panel placement in the 1:1 metre frame: Bound.yz metres times the node's
      // accumulated scale, standing on the node's origin (see Panel_Axes).
      // Billboard 0 stays upright along the current up and turns to the eye; 1
      // faces the eye and rolls to the camera's screen up; 2 keeps the node's
      // rotation. The anchor is then placed submit-relative with the rest of the
      // scene, and the quad is centred half its height above it.
      DVECTOR3 dv3ScreenUp = Camera_ScreenUp (Camera.dv3Direction, Camera.dv3Up);

      std::vector<PANEL_DATA> aPanel_Data;
      aPanel_Data.reserve (aPanelBuild.size ());

      // The host's ray is world metres. Quads are placed submit-relative, so
      // move the ray origin into that frame too; its direction is kept.
      bool bRay = Input.bRay;
      DPOINT3  dp3RayO = { 0.0, 0.0, 0.0 };
      DVECTOR3 dv3RayD = { 0.0, 0.0, 0.0 };
      NODE*    pHit    = nullptr;
      uint64_t qwHit   = 0;
      int      nHitX   = 0;
      int      nHitY   = 0;
      double   dHitK   = 0.0;
      bool     bHaveHit = false;

      if (bRay)
      {
         DVECTOR3 dv3Dir = Input.dv3RayDirection;

         if (dv3Dir.Length () > 1.0e-12)
         {
            DPOINT3 dp3Origin = Input.dp3RayOrigin;
            dp3RayO = Submit_Relative (dp3Submit, dp3Origin);
            dv3RayD = Vec3_Unit (dv3Dir, { 0.0, 0.0, 0.0 });
         }
         else
            bRay = false;
      }

      for (const auto& pb : aPanelBuild)
      {
         DPOINT3  dp3WorldAnchor = { pb.mWorld.adElement[12], pb.mWorld.adElement[13], pb.mWorld.adElement[14] };
         DPOINT3  dp3Anchor = Submit_Relative (dp3Submit, dp3WorldAnchor);

         DVECTOR3 dv3AxisX;
         DVECTOR3 dv3AxisY;
         DVECTOR3 dv3AxisZ;
         Panel_Axes (pb.bBillboard, pb.mWorld, pb.dBoundW, pb.dBoundH, dp3WorldAnchor, dp3Eye, Camera.dv3Direction, dv3ScreenUp, Camera.dv3Up, dv3AxisX, dv3AxisY, dv3AxisZ);
         DPOINT3  dp3Center = dp3Anchor + dv3AxisY * 0.5;

         if (bRay  &&  pb.pNode  &&  pb.dim.nW > 0  &&  pb.dim.nH > 0)
         {
            double dK = 0.0;
            double dS = 0.0;
            double dT = 0.0;

            if (Ray_Quad (dp3RayO, dv3RayD, dp3Center, dv3AxisX, dv3AxisY, dK, dS, dT)  &&  (!bHaveHit  ||  dK < dHitK))
            {
               double dU = dS + 0.5;
               double dV = 0.5 - dT;
               int nX = static_cast<int> (dU * pb.dim.nW);
               int nY = static_cast<int> (dV * pb.dim.nH);

               if (nX < 0) nX = 0;
               if (nY < 0) nY = 0;
               if (nX >= pb.dim.nW) nX = pb.dim.nW - 1;
               if (nY >= pb.dim.nH) nY = pb.dim.nH - 1;

               bHaveHit = true;
               dHitK = dK;
               pHit = pb.pNode;
               qwHit = pb.qwObjectIx;
               nHitX = nX;
               nHitY = nY;
            }
         }

         DMATRIX44 mPanel = DMATRIX33::Basis (dv3AxisX, dv3AxisY, dv3AxisZ).Homogeneous ();
         mPanel.Column (3, { dp3Center.dX, dp3Center.dY, dp3Center.dZ, 1.0 });

         PANEL_DATA Panel_Data;
         Panel_Data.mWorld = mPanel.Float ();

         Panel_Data.pbPixels = pb.pbPixels;
         Panel_Data.dim.nW = pb.dim.nW;
         Panel_Data.dim.nH = pb.dim.nH;
         Panel_Data.nSerial = pb.nSerial;
         Panel_Data.qwObjectIx = pb.qwObjectIx;
         Panel_Data.bFilter = pb.bFilter;
         aPanel_Data.push_back (Panel_Data);
      }

      // Phone video passthrough. The window is opaque, so a transparent clear
      // shows black. Draw the live camera on a quad behind the framed scene.
      // VPS reads the same device. The image is a stable downscale (see Camera_Fit).
      if (pViewport->Passthrough ()  &&  !bXrSession  &&  pViewport->Engine ()  &&  pViewport->Engine ()->Capture ())
      {
         DEP::CAPTURE* pCapture = pViewport->Engine ()->Capture ();
         static std::vector<uint8_t> s_aCamera;
         static std::vector<uint8_t> s_aSrc;
         static int                  s_nCamW = 0;
         static int                  s_nCamH = 0;
         static uint64_t             s_nFrame = ~0ull;
         static uint32_t             s_nSerial = 1;

         if (!pCapture->Device_IsOpen (0))
            pCapture->Device_Open (0);

         int      nSrcW = 0;
         int      nSrcH = 0;
         uint64_t nFrame = 0;

         bool bGot = pCapture->Frame_Latest (0, nSrcW, nSrcH, s_aSrc, nFrame);
#if defined(__ANDROID__)
         {
            static uint32_t s_nDbg = 0;
            if ((s_nDbg++ % 30) == 0)
            {
               unsigned long long nSumSrc = 0;
               unsigned long long nSumFit = 0;
               for (size_t k = 0; k < s_aSrc.size (); k += 4093)
                  nSumSrc += s_aSrc[k];
               for (size_t k = 0; k < s_aCamera.size (); k += 1021)
                  nSumFit += s_aCamera[k];
               PTDBG ("latest got=%d frame=%llu last=%llu %dx%d serial=%u sumSrc=%llu sumFit=%llu fit=%dx%d", bGot ? 1 : 0, static_cast<unsigned long long> (nFrame), static_cast<unsigned long long> (s_nFrame), nSrcW, nSrcH, s_nSerial, nSumSrc, nSumFit, s_nCamW, s_nCamH);
            }
         }
#endif
         if (bGot
          &&  nSrcW > 1  &&  nSrcH > 1
          &&  s_aSrc.size () >= static_cast<size_t> (nSrcW) * static_cast<size_t> (nSrcH) * 4u
          &&  nFrame != s_nFrame)
         {
            int nFitW = 0;
            int nFitH = 0;
            int nCropW = nSrcW;
            int nCropH = nSrcH;
            const uint8_t* pFit = s_aSrc.data ();
            static std::vector<uint8_t> s_aCrop;
            if (bLens  &&  (dKeepX < 0.999  ||  dKeepY < 0.999))
            {
               Image_Crop_Center (s_aSrc.data (), nSrcW, nSrcH, dKeepX, dKeepY, s_aCrop, nCropW, nCropH);
               pFit = s_aCrop.data ();
            }
            Camera_Fit (pFit, nCropW, nCropH, s_aCamera, nFitW, nFitH);
            s_nCamW  = nFitW;
            s_nCamH  = nFitH;
            s_nFrame = nFrame;
            s_nSerial++;
         }

         if (s_nCamW > 1  &&  s_nCamH > 1  &&  !s_aCamera.empty ())
         {
            DVECTOR3 vLook;
            vLook.dX = Camera.dv3Direction.dX;
            vLook.dY = Camera.dv3Direction.dY;
            vLook.dZ = Camera.dv3Direction.dZ;
            double dLook = vLook.Length ();
            if (dLook < 1e-9)
            {
               vLook = { 1.0, 0.0, 0.0 };
               dLook = 1.0;
            }
            vLook.dX /= dLook;
            vLook.dY /= dLook;
            vLook.dZ /= dLook;

            // The quad is a depth-tested scene object, so it has to sit behind
            // all content. A near quad (tens of units) covers any fabric whose
            // render units are metres (Camera Scale 1) and whose content lies
            // hundreds of metres out. Park it just inside the far plane; the
            // quad grows with distance, so it subtends the same frustum.
            double dDist = static_cast<double> (Camera.fFar) * 0.9;
            DVECTOR3 vAnchor = { Camera.dp3Position.dX + vLook.dX * dDist, Camera.dp3Position.dY + vLook.dY * dDist, Camera.dp3Position.dZ + vLook.dZ * dDist };
            DVECTOR3 vNormal = { Camera.dp3Position.dX - vAnchor.dX, Camera.dp3Position.dY - vAnchor.dY, Camera.dp3Position.dZ - vAnchor.dZ };
            double dNLen = vNormal.Length ();
            if (dNLen < 1e-9)
            {
               vNormal = { -1.0, 0.0, 0.0 };
               dNLen = 1.0;
            }
            vNormal.dX /= dNLen;
            vNormal.dY /= dNLen;
            vNormal.dZ /= dNLen;

            // Right = camera up x normal, so a roll of the phone rolls the
            // picture. A world-up cross locks the snapshot to the horizon.
            DVECTOR3 vRight;
            vRight.dX = Camera.dv3Up.dY * vNormal.dZ - Camera.dv3Up.dZ * vNormal.dY;
            vRight.dY = Camera.dv3Up.dZ * vNormal.dX - Camera.dv3Up.dX * vNormal.dZ;
            vRight.dZ = Camera.dv3Up.dX * vNormal.dY - Camera.dv3Up.dY * vNormal.dX;
            double dRLen = vRight.Length ();
            if (dRLen < 1e-9)
            {
               vRight = { -vNormal.dY, vNormal.dX, 0.0 };
               dRLen = vRight.Length ();
               if (dRLen < 1e-9)
               {
                  vRight = { 1.0, 0.0, 0.0 };
                  dRLen = 1.0;
               }
            }
            vRight.dX /= dRLen;
            vRight.dY /= dRLen;
            vRight.dZ /= dRLen;

            DVECTOR3 vCamUp;
            vCamUp.dX = vNormal.dY * vRight.dZ - vNormal.dZ * vRight.dY;
            vCamUp.dY = vNormal.dZ * vRight.dX - vNormal.dX * vRight.dZ;
            vCamUp.dZ = vNormal.dX * vRight.dY - vNormal.dY * vRight.dX;

            double dFov = (Camera.fFovY > 1e-3f) ? static_cast<double> (Camera.fFovY) : 1.0;
            double dHeight = 2.0 * dDist * std::tan (dFov * 0.5);
            double dAspect = (Camera.fAspect > 1e-3f) ? static_cast<double> (Camera.fAspect) : 1.0;
            double dWidth = dHeight * dAspect;

            PANEL_DATA Cam;
            Cam.mWorld.afElement[0]  = static_cast<float> (vRight.dX * dWidth);
            Cam.mWorld.afElement[1]  = static_cast<float> (vRight.dY * dWidth);
            Cam.mWorld.afElement[2]  = static_cast<float> (vRight.dZ * dWidth);
            Cam.mWorld.afElement[3]  = 0.0f;
            Cam.mWorld.afElement[4]  = static_cast<float> (vCamUp.dX * dHeight);
            Cam.mWorld.afElement[5]  = static_cast<float> (vCamUp.dY * dHeight);
            Cam.mWorld.afElement[6]  = static_cast<float> (vCamUp.dZ * dHeight);
            Cam.mWorld.afElement[7]  = 0.0f;
            Cam.mWorld.afElement[8]  = static_cast<float> (vNormal.dX);
            Cam.mWorld.afElement[9]  = static_cast<float> (vNormal.dY);
            Cam.mWorld.afElement[10] = static_cast<float> (vNormal.dZ);
            Cam.mWorld.afElement[11] = 0.0f;
            Cam.mWorld.afElement[12] = static_cast<float> (vAnchor.dX);
            Cam.mWorld.afElement[13] = static_cast<float> (vAnchor.dY);
            Cam.mWorld.afElement[14] = static_cast<float> (vAnchor.dZ);
            Cam.mWorld.afElement[15] = 1.0f;
            Cam.pbPixels = s_aCamera.data ();
            Cam.dim.nW = s_nCamW;
            Cam.dim.nH = s_nCamH;
            Cam.nSerial = s_nSerial;
            Cam.qwObjectIx = ~0ull;
            Cam.bFilter = PANEL_PROPERTIES::kNEAREST;
            aPanel_Data.insert (aPanel_Data.begin (), Cam);
         }
      }

      // Body labels join the submitted panels and curves, but not aPanelBuild,
      // so a ray never stops on one.
      Labels_Build (aLabel_Build, aSphereBuild, aFrameBuild, rState, pEngine, Camera, dp3Eye, dp3Submit, nW, nH, dPixelPerRad, bAtmosphere, aPanel_Data, aCurve_Data);

      if (bRay)
      {
         uint64_t qwPrev = pViewport->Ray_Panel ();

         if (qwPrev != 0  &&  qwPrev != qwHit)
         {
            bool bRelease = Input.bRayUp  &&  !bHaveHit;

            for (const auto& pb : aPanelBuild)
            {
               if (pb.qwObjectIx == qwPrev  &&  pb.pNode)
                  pb.pNode->Pointer (-1, -1, false, bRelease);
            }
         }

         if (pHit)
         {
            std::string sId = pHit->Pointer (nHitX, nHitY, Input.bRayDown, Input.bRayUp);
            FABRIC* pFabric = pHit->Fabric ();
            CONTAINER* pContainer = pFabric ? pFabric->Container () : nullptr;

            if (pContainer  &&  !sId.empty ())
            {
               PANEL_CLICK Click;
               Click.pContainer = pContainer;
               Click.twFabricIx = pFabric->FabricIx ();
               Click.sId = sId;
               aClick.push_back (Click);
            }
         }

         pViewport->Ray_Panel (bHaveHit ? qwHit : 0);

         if (Input.bRayDown)
            pViewport->Ray_Captured (bHaveHit);

         if (Input.bRayUp)
            pViewport->Ray_Captured (false);
      }
      else if (Input.bRayUp)
      {
         // A dropped ray still ends the gesture, so a held panel capture does
         // not keep the camera from turning after release.
         pViewport->Ray_Captured (false);
      }

      // glTF/GLB draws are placed in real metres from traversal, then their
      // origin is made submit-relative here. Vertex streams
      // and the material (with any decoded base-color texture) are copied through
      // from the node-owned source unchanged. Skinned draws overlay the NODE's
      // live bone palette so two instances of a cached URL can pose independently
      // without rewriting rest-pose vertices. Rigid animated draws already carry
      // the NODE's posed mWorld from traversal.
      std::vector<MESH_DATA> aMesh_Data;
      aMesh_Data.reserve (aMeshBuild.size ());
      for (const auto& mb : aMeshBuild)
      {
         MESH_DATA mesh = *mb.pSrc;
         mesh.pInstanceOwner = mb.pInstanceOwner;
         mesh.nDrawIx        = mb.nDrawIx;
         mesh.bTile          = mb.bTile;
         if (mesh.nSkin >= 0)
         {
            const NODE* pOwner = static_cast<const NODE*> (mb.pInstanceOwner);
            uint32_t nBone = 0;
            const float* pfPalette = pOwner ? pOwner->BonePalette (static_cast<uint32_t> (mesh.nSkin), nBone) : nullptr;
            if (pfPalette  &&  nBone > 0)
            {
               mesh.pfBoneMatrix = pfPalette;
               mesh.uCount_Bone  = nBone;
            }
         }

         DPOINT3 dp3C  = { mb.mWorld.adElement[12], mb.mWorld.adElement[13], mb.mWorld.adElement[14] };
         DPOINT3 dp3Cp = Submit_Relative (dp3Submit, dp3C);

         DMATRIX44 mSubmit = mb.mWorld;
         mSubmit.Column (3, { dp3Cp.dX, dp3Cp.dY, dp3Cp.dZ, mSubmit.adElement[15] });
         mesh.mWorld = mSubmit.Float ();

         aMesh_Data.push_back (mesh);
      }

      CAMERA_DATA aCullCam[2];
      int nCullCam = 1;
      aCullCam[0] = Camera;
      if (XrEyes.bOk  &&  XrEyes.nEyes > 0)
      {
         nCullCam = XrEyes.nEyes;
         for (int nEye = 0; nEye < nCullCam; nEye++)
            aCullCam[nEye] = XrEyes.aCam[nEye];
      }
      Mesh_FrustumCull (aMesh_Data, aCullCam, nCullCam);

      pRenderer->SetLights (aLight);

      // Scene-global ambient + directional ("sun") are properties of the scene,
      // set by the primary fabric -- passed on their own channel, never as
      // placed LIGHT_DATA. Absent scene => both default off.
      //
      // The ambient intensity is the tab's (seeded from the fabric, adjusted by
      // the Settings slider), mapped onto the renderer's useful range; the
      // colour stays the fabric-authored one.
      SCENE_LIGHT Ambient     = pScene ? pScene->Ambient ()     : SCENE_LIGHT {};
      SCENE_LIGHT Directional = pScene ? pScene->Directional () : SCENE_LIGHT {};

      Ambient.fIntensity = pViewport->Ambient () * AMBIENT_RADIANCE_MAX;

      pRenderer->SetSceneLighting (Ambient, Directional);

      pViewport->Accumulate (VIEWPORT::kACCUMULATE_SCENE, tpSceneStart);

      RGBA rgbaBackground;
      bool bBackground = (pScene  &&  pScene->Background_Consume (rgbaBackground));

      if (pViewport->Passthrough ())
      {
         pRenderer->SetBackground (0.0f, 0.0f, 0.0f, 0.0f);
      }
      else if (bBackground)
         pRenderer->SetBackground (rgbaBackground.fR, rgbaBackground.fG, rgbaBackground.fB, rgbaBackground.fA);

      double dLoadElapsed = 0.0;
      if (pFabric_Root)
         dLoadElapsed = static_cast<double> (DEP::Performance_Now (pFabric_Root->Performance_Origin_Steady ())) / 10000000.0;
      pRenderer->LoadElapsed (dLoadElapsed);

      if (bDoGpu)
      {
         pRenderer->BeginFrame ();
         pRenderer->BoundingBoxOverlay (false);
         pRenderer->SubmitSpheres (aSphere_Data);
         pRenderer->SubmitCurves (aCurve_Data);
         pRenderer->SubmitBoxes (aBox_Data);
         pRenderer->SubmitPanels (aPanel_Data);
         pRenderer->SubmitMeshes (aMesh_Data);

         if (bXrSession)
         {
            if (XrEyes.bOk)
            {
               for (int nEye = 0; nEye < XrEyes.nEyes; nEye++)
               {
                  const DEP::XR_VIEW& XrView = XrEyes.aView[nEye];
                  pRenderer->BindExternalImage (XrView.nImage, XrView.nWidth, XrView.nHeight, XrView.nVkFormat, nEye + 1 == XrEyes.nEyes);
                  pRenderer->SetCamera (XrEyes.aCam[nEye]);
                  pRenderer->EndFrame ();
               }
            }

            for (int nEye = 0; nEye < XrEyes.nEyes; nEye++)
               pXr->ReleaseView (nEye);
            pXr->EndFrame ();
         }
         else
            pRenderer->EndFrame ();
      }
      else if (bXrFrame)
         pXr->EndFrame ();

      DEP::UI_PANEL::Retire ();

      // A tile fetch that carried a session and was refused (HTTP 400). Drop the
      // tileset that issued it so the next frame fetches a new session. Tiles
      // already drawn stay.
      if (pResource_Manager)
         Session_Recover (rState, pResource_Manager, pEngine);

      // The renderer has copied what it draws, so the resources this frame did
      // not ask for are released now, and the manager frees what has gone
      // unused long enough.
      for (auto it = rState.m_mapHold.begin (); it != rState.m_mapHold.end ();)
      {
         if (it->second.nFrame != rState.m_nFrame)
         {
            pResource_Manager->Release (it->second);
            it = rState.m_mapHold.erase (it);
         }
         else
            ++it;
      }

      // A tile still loading that the selection no longer wants finishes if
      // it is asked for again soon, and is let go otherwise. Loaded tiles not
      // drawn this frame are kept up to TILESET_HOLD_SPARE per node, so
      // turning or stepping back draws them without opening the file again.
      // Spare holds are also released, oldest first, while the tile models
      // this viewport holds exceed TILESET_MEMORY_MAX_MB.
      std::chrono::steady_clock::time_point tpTile_Now = std::chrono::steady_clock::now ();
      std::vector<std::pair<std::chrono::steady_clock::time_point, std::string>> aSpare;
      std::unordered_set<const SNEEZE::RESOURCE*>                                setTile;
      size_t                                                                     nBytes_Tile = 0;

      for (auto itNode = rState.m_mapHold_Tile.begin (); itNode != rState.m_mapHold_Tile.end ();)
      {
         aSpare.clear ();

         for (auto it = itNode->second.begin (); it != itNode->second.end ();)
         {
            VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = it->second;

            if (Tile.Hold.nFrame == rState.m_nFrame)
               ++it;
            else if (Tile.Hold.pResource != nullptr)
            {
               aSpare.push_back ({ Tile.tpAsked, it->first });
               ++it;
            }
            else if (tpTile_Now - Tile.tpAsked >= std::chrono::seconds (TILESET_HOLD_KEEP_SEC)  ||  pResource_Manager->IsFailed (Tile.Hold))
            {
               pResource_Manager->Release (Tile.Hold);
               it = itNode->second.erase (it);
            }
            else
               ++it;
         }

         if (aSpare.size () > TILESET_HOLD_SPARE)
         {
            size_t nDrop = aSpare.size () - TILESET_HOLD_SPARE;

            std::nth_element (aSpare.begin (), aSpare.begin () + static_cast<std::ptrdiff_t> (nDrop), aSpare.end ());
            for (size_t i = 0; i < nDrop; i++)
            {
               auto it = itNode->second.find (aSpare[i].second);

               pResource_Manager->Release (it->second.Hold);
               itNode->second.erase (it);
            }
         }

         if (itNode->second.empty ())
            itNode = rState.m_mapHold_Tile.erase (itNode);
         else
            ++itNode;
      }

      for (auto it = rState.m_mapTile_Shown.begin (); it != rState.m_mapTile_Shown.end ();)
      {
         if (rState.m_mapHold_Tile.count (it->first) == 0)
            it = rState.m_mapTile_Shown.erase (it);
         else
            ++it;
      }

      nBytes_Tile = 0;
      setTile.clear ();
      for (auto& NodeHold : rState.m_mapHold_Tile)
      {
         for (auto& Entry : NodeHold.second)
         {
            if (Entry.second.Hold.pResource != nullptr  &&  setTile.insert (Entry.second.Hold.pResource).second)
               nBytes_Tile += Entry.second.Hold.pResource->nBytes;
         }
      }

      while (nBytes_Tile > static_cast<size_t> (TILESET_MEMORY_MAX_MB) * 1024 * 1024)
      {
         const NODE* pNode_Old  = nullptr;
         std::string sUrl_Old;
         std::chrono::steady_clock::time_point tpOld = tpTile_Now;
         bool        bFound = false;

         for (auto& NodeHold : rState.m_mapHold_Tile)
         {
            for (auto& Entry : NodeHold.second)
            {
               VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = Entry.second;

               if (Tile.Hold.nFrame != rState.m_nFrame  &&  Tile.Hold.pResource != nullptr  &&  (!bFound  ||  Tile.tpAsked < tpOld))
               {
                  pNode_Old = NodeHold.first;
                  sUrl_Old  = Entry.first;
                  tpOld     = Tile.tpAsked;
                  bFound    = true;
               }
            }
         }

         if (bFound)
         {
            auto itNode = rState.m_mapHold_Tile.find (pNode_Old);
            auto it     = itNode->second.find (sUrl_Old);

            pResource_Manager->Release (it->second.Hold);
            itNode->second.erase (it);
            if (itNode->second.empty ())
               rState.m_mapHold_Tile.erase (itNode);

            nBytes_Tile = 0;
            setTile.clear ();
            for (auto& NodeHold : rState.m_mapHold_Tile)
            {
               for (auto& Entry : NodeHold.second)
               {
                  if (Entry.second.Hold.pResource != nullptr  &&  setTile.insert (Entry.second.Hold.pResource).second)
                     nBytes_Tile += Entry.second.Hold.pResource->nBytes;
               }
            }
         }
         else
            nBytes_Tile = 0;
      }

      for (auto itNode = rState.m_mapHold_External.begin (); itNode != rState.m_mapHold_External.end ();)
      {
         for (auto it = itNode->second.begin (); it != itNode->second.end ();)
         {
            if (it->second.nFrame != rState.m_nFrame)
            {
               pResource_Manager->Release (it->second);
               it = itNode->second.erase (it);
            }
            else
               ++it;
         }

         if (itNode->second.empty ())
            itNode = rState.m_mapHold_External.erase (itNode);
         else
            ++itNode;
      }

      pResource_Manager->Frame_End ();

      // Which way is up (see View_Up and Up_Blend). Up turns across the zone
      // just inside a region's bound -- a body's, a star system's or a
      // galaxy's, either way -- while the look stays where it is in the
      // world: the body turns under the head, and travel never stops. That
      // turn is held to UP_TURN_RATE_MAX while the eye travels, and while it
      // is still follows only the target's own motion (Up_Limit). Within one
      // body a new source (the nearest terrestrial object changed) snaps up
      // at once, tilting the look with the ground by the shortest arc. A
      // placement takes whatever up it lands in on the next frame.
      if (bPlaced)
      {
         rState.m_pUp_Region = nullptr;
         rState.m_pUp_Source = nullptr;
      }
      else
      {
         const NODE* pRegion   = Up.pRegion ? Region_Key (Up.pRegion->pNode) : nullptr;
         const NODE* pSource   = Up.pSource ? Up.pSource->pNode : nullptr;
         bool        bKeepLook = !(Up.bBody  &&  pRegion == rState.m_pUp_Region  &&  pSource != rState.m_pUp_Source);
         double      dTurnMax  = (View.m_dTravelSeconds > 0.0) ? UP_TURN_RATE_MAX * View.m_dTravelSeconds : rState.m_dv3Up_Target.Angle (dm33Up.Column (2));

         View.Frame ((bKeepLook  &&  rState.m_pUp_Source) ? Up_Limit (View.m_dm33Frame, dm33Up, View.m_dv3LookForward, dTurnMax) : dm33Up, bKeepLook);

         rState.m_pUp_Region   = pRegion;
         rState.m_pUp_Source   = pSource;
         rState.m_dv3Up_Target = dm33Up.Column (2);
      }

      // Inside a body the eye rides its root (see the walk above): record the
      // root's rotation now, so the next frame can measure how far it has
      // turned.
      rState.m_pRide_Node = (Up.bBody  &&  !bPlaced  &&  pRoot_Frame) ? pRoot_Frame->pNode : nullptr;

      if (rState.m_pRide_Node)
         rState.m_dm33Ride = Mat4_Basis (Mat4_OrientOnly (pRoot_Frame->mWorld));

      if (pContext_Live)
         pContext_Live->Live_Unlock ();

      // The guest may close and reopen the panel. That takes the live lock,
      // so it runs only after this frame has released it.
      for (const PANEL_CLICK& Click : aClick)
      {
         if (Click.pContainer)
            Click.pContainer->Pointer_Notify (Click.twFabricIx, Click.sId);
      }

      for (const MAP_REQUEST& Collapse : aCollapse)
      {
         if (Collapse.pContainer)
            Collapse.pContainer->Node_Collapse (Collapse.twFabricIx, Collapse.qwComposed);
      }

      for (const MAP_REQUEST& Expand : aExpand)
      {
         if (Expand.pContainer)
            Expand.pContainer->Node_Expand (Expand.twFabricIx, Expand.qwComposed);
      }

      pViewport->Accumulate (VIEWPORT::kACCUMULATE_SUBMIT, pRenderer->GetLastSubmitSeconds ());
      pViewport->Accumulate (VIEWPORT::kACCUMULATE_RENDER, pRenderer->GetLastRenderSeconds ());

      // Native-swapchain Halogen no longer flushAndWait (that hung the
      // compositor after a large glTF upload / GPU TDR). Filament's frame
      // skipper then makes beginFrame return immediately while the GPU is
      // busy, and this job would spin at tens of thousands of FPS - the frame
      // times read 0.0 ms and the frame count is nonsense. Cap to 60 Hz so
      // camera dt and the frame timings stay meaningful. When beginFrame does present,
      // FIFO vsync still applies on top of this floor.
      auto   tpLoopEnd  = std::chrono::steady_clock::now ();
      double dElapsed   = std::chrono::duration<double> (tpLoopEnd - tpLoopStart).count ();
      double dFrameMin  = (bXrSession) ? 0.0 : (1.0 / 60.0);

      pRenderer->DisplayElapsed (dElapsed);

      if (dElapsed < dFrameMin)
      {
         int64_t nSleepNs = static_cast<int64_t> ((dFrameMin - dElapsed) * 1000000000.0);

         if (nSleepNs > 0)
            std::this_thread::sleep_for (std::chrono::nanoseconds (nSleepNs));
      }

      pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_PRESENT);
   }
   else pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_RENDER);
}

void AGENT::COMPOSITOR::Execute_Present (JOB_COMPOSITOR* pJob_Compositor)
{
   VIEWPORT*           pViewport = pJob_Compositor->Viewport ();
   VIEWPORT::RENDERER* pRenderer = pViewport->Renderer ();
   IVIEWPORT*          pHost     = pViewport->Host ();

   auto tpPublishStart = std::chrono::steady_clock::now ();

   if (pRenderer  &&  !pRenderer->IsRenderingToNativeSurface ())
   {
      const uint32_t* puPixels = pRenderer->GetFrameBuffer ();

      if (puPixels)
      {
         pViewport->FrameBuffer_Write (puPixels, pRenderer->GetWidth (), pRenderer->GetHeight ());

         if (pHost)
         {
            int nFbW, nFbH;
            const uint32_t* puFB = pViewport->FrameBuffer_Capture (nFbW, nFbH);

            if (puFB != nullptr)
               pHost->OnFrameReady (puFB, nFbW, nFbH);

            pViewport->FrameBuffer_Release ();
         }
      }
   }

   pViewport->Accumulate (VIEWPORT::kACCUMULATE_PUBLISH, tpPublishStart);
   pViewport->Diagnostics (pRenderer  &&  pRenderer->LastPresented ());

   pJob_Compositor->m_nLastFrame = ++s_nGlobalFrameSeq;

   pJob_Compositor->Return (JOB_COMPOSITOR::kSTATE_RENDER);
}
