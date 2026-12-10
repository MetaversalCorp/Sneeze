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
#include "scene/UrlResolve.h"
#include "Container.h"
#include "Context.h"
#include "Scene.h"
#include "context/viewport/Viewport.h"
#include "resource/Tileset.h"
#include "scene/RmcObject.h"
#include "wasm/Chrono.h"
#include "ui/Ui_Panel.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <unordered_set>
#include <utility>

using namespace SNEEZE;

// ===========================================================================
// JOB_COMPOSITOR
// ===========================================================================

JOB_COMPOSITOR::JOB_COMPOSITOR (VIEWPORT* pViewport) :
   m_pViewport    (pViewport),
   m_eState       (kSTATE_CREATE),
   m_bBusy        (false),
   m_bCancelled   (false),
   m_nLastFrame   (0)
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
// leave the outer planets black; a power of 0.4 still darkens them (Jupiter about
// half of Earth, Saturn two fifths, Pluto under a quarter). Bodies far from the
// camera get the true 1/r^2 from there, but they are small. This is the single
// brightness dial for sun-lit bodies.
static constexpr double STAR_GAIN           = 10.0;
static constexpr double STAR_REF_AU         = 1.495978707e11;   // metres; E = E0 at this camera distance
static constexpr double STAR_FALLOFF        = 0.4;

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

// A body takes the camera from its root only once it looks this many times larger
// (see View_Root).
static constexpr double ROOT_HANDOFF        = 1.25;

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

// Orbit trails are a visual aid, not scene geometry, so their tube radius is a
// fraction of each point's distance from the camera -- a constant on-screen
// thickness at any scale.
static constexpr double TRAIL_SCREEN_PLANET = 0.0010;    // tube radius as a fraction of camera distance
static constexpr double TRAIL_SCREEN_MOON   = 0.0005;
static constexpr float  ORBIT_TRAIL_DIM     = 0.4f;      // orbit-trail colour dim factor

// Orbit-trail intensity per orbiting system type, the SolarSystem app's
// unselected-trail opacities. Against black, opacity is a colour multiplier.
static constexpr float  TRAIL_OPACITY_PLANET = 0.45f;
static constexpr float  TRAIL_OPACITY_MOON   = 0.20f;
static constexpr float  TRAIL_OPACITY_DEBRIS = 0.25f;

// Trail visibility. M is the parent system's bound and Q the orbiting system's
// bound over M -- both read from the two nodes, nothing else. A trail starts to
// appear when the camera comes within M * (1 + lead) of the parent system's
// centre and brightens linearly to full strength at M. Q spans six decades in
// practice (the Moon in Earth's system 4e-3, Ganymede in Jupiter's 7e-5, a 5 km
// rock in Jupiter's 1e-7), so the lead is logarithmic in Q: 1 at
// TRAIL_RATIO_REF (the Moon's lead), falling by 1 / TRAIL_RATIO_DECADES per
// decade below it, clamped to [TRAIL_LEAD_MIN, 1] so even the smallest trail
// fades in rather than popping on at M. The fade is quantized to
// TRAIL_FADE_STEPS levels, because each level is a new colour.
static constexpr double TRAIL_RATIO_REF     = 0.004;
static constexpr double TRAIL_RATIO_DECADES = 5.0;
static constexpr double TRAIL_LEAD_MIN      = 0.1;
static constexpr double TRAIL_FADE_STEPS    = 32.0;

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
// body's rings sit GUIDE_SURFACE_LIFT x the drawn radius and its axes reach
// GUIDE_AXIS_EXTEND x it. Each line's points are halved toward its origin and
// toward the eye, and each ring's toward the eye, GUIDE_HALVINGS times. Curve
// colours are linear, not sRGB.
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
// index sets. A label shows as strongly as its orbit trail, in
// LABEL_FADE_STEPS steps: text and tick are grey, from LABEL_GREY_DIM (the
// first step) to LABEL_GREY_FULL (sRGB byte values). At most
// LABEL_RASTER_BUDGET names are drawn into pixels a frame.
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

// A star is drawn only once its surface has arrived, and is never hidden: its
// sphere is drawn at least STAR_MIN_PX across, so it shrinks with distance down
// to a small dot and holds there. Tunable.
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
static constexpr double DEFAULT_FOVY_DEG    = 60.0;      // base vertical field of view, degrees
static constexpr int    REFERENCE_HEIGHT_PX = 1080;      // viewport height the base FOV assumes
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

// --- Double-precision 4x4 transforms (column-major, translation in d[12..14]) ---

static MAT4 Mat4_Identity ()
{
   MAT4 m = {};
   m.d[0] = m.d[5] = m.d[10] = m.d[15] = 1.0;
   return m;
}

static MAT4 Mat4_Multiply (const MAT4& a, const MAT4& b)
{
   MAT4 c = {};

   for (int j = 0; j < 4; j++)
   {
      for (int i = 0; i < 4; i++)
      {
         double dSum = 0.0;
         for (int k = 0; k < 4; k++)
            dSum += a.d[k * 4 + i] * b.d[j * 4 + k];
         c.d[j * 4 + i] = dSum;
      }
   }

   return c;
}

// Affine inverse of a column-major TRS matrix (last row 0,0,0,1). Singular
// input yields identity so a degenerate parent scale cannot collapse the walk.
static MAT4 Mat4_Inverse (const MAT4& m)
{
   MAT4 mInverse = Mat4_Identity ();

   double dA00 = m.d[0];
   double dA01 = m.d[4];
   double dA02 = m.d[8];
   double dA10 = m.d[1];
   double dA11 = m.d[5];
   double dA12 = m.d[9];
   double dA20 = m.d[2];
   double dA21 = m.d[6];
   double dA22 = m.d[10];

   double dDet =
      dA00 * (dA11 * dA22 - dA12 * dA21) -
      dA01 * (dA10 * dA22 - dA12 * dA20) +
      dA02 * (dA10 * dA21 - dA11 * dA20);

   if (dDet > 1e-30  ||  dDet < -1e-30)
   {
      double dInvDet = 1.0 / dDet;

      mInverse.d[0]  = (dA11 * dA22 - dA12 * dA21) * dInvDet;
      mInverse.d[1]  = (dA12 * dA20 - dA10 * dA22) * dInvDet;
      mInverse.d[2]  = (dA10 * dA21 - dA11 * dA20) * dInvDet;
      mInverse.d[4]  = (dA02 * dA21 - dA01 * dA22) * dInvDet;
      mInverse.d[5]  = (dA00 * dA22 - dA02 * dA20) * dInvDet;
      mInverse.d[6]  = (dA01 * dA20 - dA00 * dA21) * dInvDet;
      mInverse.d[8]  = (dA01 * dA12 - dA02 * dA11) * dInvDet;
      mInverse.d[9]  = (dA02 * dA10 - dA00 * dA12) * dInvDet;
      mInverse.d[10] = (dA00 * dA11 - dA01 * dA10) * dInvDet;

      double dTranslateX = m.d[12];
      double dTranslateY = m.d[13];
      double dTranslateZ = m.d[14];

      mInverse.d[12] = -(mInverse.d[0] * dTranslateX + mInverse.d[4] * dTranslateY + mInverse.d[8]  * dTranslateZ);
      mInverse.d[13] = -(mInverse.d[1] * dTranslateX + mInverse.d[5] * dTranslateY + mInverse.d[9]  * dTranslateZ);
      mInverse.d[14] = -(mInverse.d[2] * dTranslateX + mInverse.d[6] * dTranslateY + mInverse.d[10] * dTranslateZ);
   }

   return mInverse;
}

static MAT4 Mat4_FromTRS (const RMAP::MAP::MAP_OBJECT::VEC3& vTranslate, const RMAP::MAP::MAP_OBJECT::QUAT& qRotate, const RMAP::MAP::MAP_OBJECT::VEC3& vScale)
{
   double r00 = 1.0 - 2.0 * (qRotate.dY * qRotate.dY + qRotate.dZ * qRotate.dZ);
   double r01 =       2.0 * (qRotate.dX * qRotate.dY - qRotate.dW * qRotate.dZ);
   double r02 =       2.0 * (qRotate.dX * qRotate.dZ + qRotate.dW * qRotate.dY);
   double r10 =       2.0 * (qRotate.dX * qRotate.dY + qRotate.dW * qRotate.dZ);
   double r11 = 1.0 - 2.0 * (qRotate.dX * qRotate.dX + qRotate.dZ * qRotate.dZ);
   double r12 =       2.0 * (qRotate.dY * qRotate.dZ - qRotate.dW * qRotate.dX);
   double r20 =       2.0 * (qRotate.dX * qRotate.dZ - qRotate.dW * qRotate.dY);
   double r21 =       2.0 * (qRotate.dY * qRotate.dZ + qRotate.dW * qRotate.dX);
   double r22 = 1.0 - 2.0 * (qRotate.dX * qRotate.dX + qRotate.dY * qRotate.dY);

   MAT4 m = {};
   m.d[0]  = r00 * vScale.dX;  m.d[1]  = r10 * vScale.dX;  m.d[2]  = r20 * vScale.dX;  m.d[3]  = 0.0;
   m.d[4]  = r01 * vScale.dY;  m.d[5]  = r11 * vScale.dY;  m.d[6]  = r21 * vScale.dY;  m.d[7]  = 0.0;
   m.d[8]  = r02 * vScale.dZ;  m.d[9]  = r12 * vScale.dZ;  m.d[10] = r22 * vScale.dZ;  m.d[11] = 0.0;
   m.d[12] = vTranslate.dX;    m.d[13] = vTranslate.dY;    m.d[14] = vTranslate.dZ;    m.d[15] = 1.0;
   return m;
}

// Transform a point (w = 1) by a column-major MAT4.
static RMAP::MAP::MAP_OBJECT::VEC3 Mat4_Point (const MAT4& m, const RMAP::MAP::MAP_OBJECT::VEC3& v)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vOut;
   vOut.dX = m.d[0] * v.dX + m.d[4] * v.dY + m.d[8]  * v.dZ + m.d[12];
   vOut.dY = m.d[1] * v.dX + m.d[5] * v.dY + m.d[9]  * v.dZ + m.d[13];
   vOut.dZ = m.d[2] * v.dX + m.d[6] * v.dY + m.d[10] * v.dZ + m.d[14];
   return vOut;
}

// Transform a direction by a matrix's linear part (upper-3x3, no translation).
static RMAP::MAP::MAP_OBJECT::VEC3 Mat4_Dir (const MAT4& m, const RMAP::MAP::MAP_OBJECT::VEC3& v)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vOut;
   vOut.dX = m.d[0] * v.dX + m.d[4] * v.dY + m.d[8]  * v.dZ;
   vOut.dY = m.d[1] * v.dX + m.d[5] * v.dY + m.d[9]  * v.dZ;
   vOut.dZ = m.d[2] * v.dX + m.d[6] * v.dY + m.d[10] * v.dZ;
   return vOut;
}

// The frame's average axis scale: the mean length of its three basis columns.
static double Mat4_Scale (const MAT4& m)
{
   double dCol0 = std::sqrt (m.d[0] * m.d[0] + m.d[1] * m.d[1] + m.d[2]  * m.d[2]);
   double dCol1 = std::sqrt (m.d[4] * m.d[4] + m.d[5] * m.d[5] + m.d[6]  * m.d[6]);
   double dCol2 = std::sqrt (m.d[8] * m.d[8] + m.d[9] * m.d[9] + m.d[10] * m.d[10]);
   return (dCol0 + dCol1 + dCol2) / 3.0;
}

static RMAP::MAP::MAP_OBJECT::VEC3 Mat4_Column (const MAT4& m, int nCol)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vColumn;
   vColumn.dX = m.d[nCol * 4 + 0];
   vColumn.dY = m.d[nCol * 4 + 1];
   vColumn.dZ = m.d[nCol * 4 + 2];
   return vColumn;
}

static double Vec3_Dot (const RMAP::MAP::MAP_OBJECT::VEC3& a, const RMAP::MAP::MAP_OBJECT::VEC3& b)
{
   return a.dX * b.dX + a.dY * b.dY + a.dZ * b.dZ;
}

static RMAP::MAP::MAP_OBJECT::VEC3 Vec3_Cross (const RMAP::MAP::MAP_OBJECT::VEC3& a, const RMAP::MAP::MAP_OBJECT::VEC3& b)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vCross;
   vCross.dX = a.dY * b.dZ - a.dZ * b.dY;
   vCross.dY = a.dZ * b.dX - a.dX * b.dZ;
   vCross.dZ = a.dX * b.dY - a.dY * b.dX;
   return vCross;
}

static double Vec3_Distance (const RMAP::MAP::MAP_OBJECT::VEC3& a, const RMAP::MAP::MAP_OBJECT::VEC3& b)
{
   double dX = a.dX - b.dX;
   double dY = a.dY - b.dY;
   double dZ = a.dZ - b.dZ;
   return std::sqrt (dX * dX + dY * dY + dZ * dZ);
}

// The frame's rotation: its upper 3x3 with the frame's scale divided out.
static void Mat4_Basis (const MAT4& m, double adBasis[9])
{
   double dScale = Mat4_Scale (m);
   double dInv   = (dScale > 1.0e-300) ? 1.0 / dScale : 0.0;

   for (int j = 0; j < 3; j++)
   {
      for (int i = 0; i < 3; i++)
         adBasis[j * 3 + i] = m.d[j * 4 + i] * dInv;
   }
}

// The inverse of Mat4_Basis: a rotation as a MAT4 with no translation.
static MAT4 Mat4_FromBasis (const double adBasis[9])
{
   MAT4 m = Mat4_Identity ();

   for (int j = 0; j < 3; j++)
   {
      for (int i = 0; i < 3; i++)
         m.d[j * 4 + i] = adBasis[j * 3 + i];
   }

   return m;
}

// Ray against the panel quad. The quad is anchor + s * vAxisX + t * vAxisY
// with s and t in [-0.5, 0.5] (the axes are the full width and height, and
// the anchor is the centre). Accepts either face. dK is the ray distance.
static bool Ray_Quad (const RMAP::MAP::MAP_OBJECT::VEC3& vOrigin, const RMAP::MAP::MAP_OBJECT::VEC3& vDir, const RMAP::MAP::MAP_OBJECT::VEC3& vAnchor, const RMAP::MAP::MAP_OBJECT::VEC3& vAxisX, const RMAP::MAP::MAP_OBJECT::VEC3& vAxisY, double& dK, double& dS, double& dT)
{
   bool bHit = false;
   double dXX = Vec3_Dot (vAxisX, vAxisX);
   double dYY = Vec3_Dot (vAxisY, vAxisY);

   if (dXX > 1.0e-18  &&  dYY > 1.0e-18)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vNormal = Vec3_Cross (vAxisX, vAxisY);
      double dDen = Vec3_Dot (vDir, vNormal);

      if (std::fabs (dDen) > 1.0e-12)
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vOff;
         vOff.dX = vAnchor.dX - vOrigin.dX;
         vOff.dY = vAnchor.dY - vOrigin.dY;
         vOff.dZ = vAnchor.dZ - vOrigin.dZ;
         dK = Vec3_Dot (vOff, vNormal) / dDen;

         if (dK > 1.0e-6)
         {
            RMAP::MAP::MAP_OBJECT::VEC3 vRel;
            vRel.dX = vOrigin.dX + vDir.dX * dK - vAnchor.dX;
            vRel.dY = vOrigin.dY + vDir.dY * dK - vAnchor.dY;
            vRel.dZ = vOrigin.dZ + vDir.dZ * dK - vAnchor.dZ;
            dS = Vec3_Dot (vRel, vAxisX) / dXX;
            dT = Vec3_Dot (vRel, vAxisY) / dYY;
            bHit = (dS >= -0.5  &&  dS <= 0.5  &&  dT >= -0.5  &&  dT <= 0.5);
         }
      }
   }

   return bHit;
}

static RMAP::MAP::MAP_OBJECT::VEC3 Vec3_Unit (const RMAP::MAP::MAP_OBJECT::VEC3& v, const RMAP::MAP::MAP_OBJECT::VEC3& vFallback)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vUnit = vFallback;
   double dLen = v.Length ();
   if (dLen > 1.0e-9)
   {
      vUnit.dX = v.dX / dLen;
      vUnit.dY = v.dY / dLen;
      vUnit.dZ = v.dZ / dLen;
   }
   return vUnit;
}

// Orthonormal screen up for the camera, matching Filament's lookTo: right is
// forward x up-hint, screen up is right x forward. When the hint is parallel
// to the view, the hint is cycled so the basis still exists.
static RMAP::MAP::MAP_OBJECT::VEC3 Camera_ScreenUp (const RMAP::MAP::MAP_OBJECT::VEC3& vDirection, const RMAP::MAP::MAP_OBJECT::VEC3& vUpHint)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vForward = Vec3_Unit (vDirection, { 1.0, 0.0, 0.0 });
   RMAP::MAP::MAP_OBJECT::VEC3 vHint    = vUpHint;
   RMAP::MAP::MAP_OBJECT::VEC3 vHintUnit = Vec3_Unit (vHint, { 0.0, 0.0, 1.0 });

   if (std::fabs (Vec3_Dot (vForward, vHintUnit)) > 0.999)
   {
      vHint.dX = vUpHint.dZ;
      vHint.dY = vUpHint.dX;
      vHint.dZ = vUpHint.dY;
   }

   RMAP::MAP::MAP_OBJECT::VEC3 vRight = Vec3_Unit (Vec3_Cross (vForward, vHint), { 0.0, 1.0, 0.0 });
   return Vec3_Cross (vRight, vForward);
}

// FOV-mode panel height is this fraction of the scene reach, in metres.
static constexpr double PANEL_FOV_HEIGHT = 0.26;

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

// Quad axes in metres. Column 0 is the panel's right (full width), column 1
// its up (full height), column 2 a unit normal. Node size is Bound.xy metres
// times the world-matrix column lengths (accumulated scale). dFovHeight is the
// FOV-mode height in metres; FOV size ignores the node's scale. Billboard modes
// replace the node's rotation; kOFF keeps it.
static void Panel_Axes (uint8_t bScale, uint8_t bBillboard, const MAT4& mWorld, double dBoundW, double dBoundH, double dFovHeight, const RMAP::MAP::MAP_OBJECT::VEC3& vAnchor, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, const RMAP::MAP::MAP_OBJECT::VEC3& vScreenUp, RMAP::MAP::MAP_OBJECT::VEC3& vAxisX, RMAP::MAP::MAP_OBJECT::VEC3& vAxisY, RMAP::MAP::MAP_OBJECT::VEC3& vAxisZ)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vCol0 = Mat4_Column (mWorld, 0);
   RMAP::MAP::MAP_OBJECT::VEC3 vCol1 = Mat4_Column (mWorld, 1);

   bool bNode = (bScale == PANEL_PROPERTIES::kNODE);
   double dWidth  = 0.0;
   double dHeight = 0.0;

   if (bNode)
   {
      dWidth  = dBoundW * vCol0.Length ();
      dHeight = dBoundH * vCol1.Length ();
   }
   else
   {
      double dAspect = (dBoundH > 0.0) ? (dBoundW / dBoundH) : 1.0;
      dHeight = dFovHeight;
      dWidth  = dHeight * dAspect;
   }

   if (bBillboard == PANEL_PROPERTIES::kOFF)
   {
      if (bNode)
      {
         vAxisX = vCol0 * dBoundW;
         vAxisY = vCol1 * dBoundH;
      }
      else
      {
         vAxisX = Vec3_Unit (vCol0, { 1.0, 0.0, 0.0 }) * dWidth;
         vAxisY = Vec3_Unit (vCol1, { 0.0, 1.0, 0.0 }) * dHeight;
      }

      RMAP::MAP::MAP_OBJECT::VEC3 vCol2 = Mat4_Column (mWorld, 2);
      RMAP::MAP::MAP_OBJECT::VEC3 vFallback = Vec3_Cross (Vec3_Unit (vAxisX, { 1.0, 0.0, 0.0 }), Vec3_Unit (vAxisY, { 0.0, 1.0, 0.0 }));
      vAxisZ = Vec3_Unit (vCol2, Vec3_Unit (vFallback, { 0.0, 0.0, 1.0 }));
   }
   else
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vToEye;
      vToEye.dX = vEye.dX - vAnchor.dX;
      vToEye.dY = vEye.dY - vAnchor.dY;
      vToEye.dZ = vEye.dZ - vAnchor.dZ;

      RMAP::MAP::MAP_OBJECT::VEC3 vNormal = Vec3_Unit (vToEye, { 1.0, 0.0, 0.0 });
      bool bPlaced = false;

      if (bBillboard == PANEL_PROPERTIES::kCAMERA)
      {
         double dAlong = Vec3_Dot (vScreenUp, vNormal);
         RMAP::MAP::MAP_OBJECT::VEC3 vPlane;
         vPlane.dX = vScreenUp.dX - vNormal.dX * dAlong;
         vPlane.dY = vScreenUp.dY - vNormal.dY * dAlong;
         vPlane.dZ = vScreenUp.dZ - vNormal.dZ * dAlong;

         if (vPlane.Length () > 1.0e-6)
         {
            RMAP::MAP::MAP_OBJECT::VEC3 vUp    = Vec3_Unit (vPlane, { 0.0, 0.0, 1.0 });
            RMAP::MAP::MAP_OBJECT::VEC3 vRight = Vec3_Unit (Vec3_Cross (vUp, vNormal), { 1.0, 0.0, 0.0 });
            vUp = Vec3_Cross (vNormal, vRight);
            vAxisX = vRight * dWidth;
            vAxisY = vUp * dHeight;
            vAxisZ = vNormal;
            bPlaced = true;
         }
      }

      if (!bPlaced)
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vRightRaw;
         vRightRaw.dX = -vNormal.dY;
         vRightRaw.dY =  vNormal.dX;
         vRightRaw.dZ =  0.0;
         RMAP::MAP::MAP_OBJECT::VEC3 vRight = Vec3_Unit (vRightRaw, { 1.0, 0.0, 0.0 });
         RMAP::MAP::MAP_OBJECT::VEC3 vUp    = Vec3_Cross (vNormal, vRight);
         vAxisX = vRight * dWidth;
         vAxisY = vUp * dHeight;
         vAxisZ = vNormal;
      }
   }
}

// TEMPORARY -- format a number with thousands separators (e.g. 1,233,432.5) for
// the MOVE diagnostic. MSVC's printf has no grouping flag, so group by hand.
// Remove with the rest of the diag.
static std::string CommaGroup (double dValue, int nDecimals)
{
   char szRaw[64];
   std::snprintf (szRaw, sizeof (szRaw), "%.*f", nDecimals, dValue);

   std::string sRaw (szRaw);
   bool        bNeg = (!sRaw.empty ()  &&  sRaw[0] == '-');
   if (bNeg)
      sRaw.erase (sRaw.begin ());

   std::string::size_type nDot  = sRaw.find ('.');
   std::string            sInt  = (nDot == std::string::npos) ? sRaw : sRaw.substr (0, nDot);
   std::string            sFrac = (nDot == std::string::npos) ? ""   : sRaw.substr (nDot);

   std::string sGrouped;
   int         nCount = 0;
   for (std::string::size_type i = sInt.size (); i > 0; --i)
   {
      sGrouped.insert (sGrouped.begin (), sInt[i - 1]);
      if (++nCount % 3 == 0  &&  i > 1)
         sGrouped.insert (sGrouped.begin (), ',');
   }

   std::string sResult = (bNeg ? "-" : "") + sGrouped + sFrac;
   return sResult;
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
// the frame vEye is in (null for the world frame); a new frame always snaps.
static constexpr double SUBMIT_ORIGIN_SNAP  = 100.0;
static constexpr double SUBMIT_ORIGIN_MIN_M = 1.0;   // altitude floor, metres

static RMAP::MAP::MAP_OBJECT::VEC3 Submit_Origin (VIEWPORT::COMPOSITOR_STATE& rState, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dAltitude, const NODE* pFrame)
{
   double dSnap = SUBMIT_ORIGIN_SNAP * std::max (dAltitude, SUBMIT_ORIGIN_MIN_M);

   if (!rState.m_bOrigin_Submit  ||  rState.m_pOrigin_Frame != pFrame  ||  !(Vec3_Distance (vEye, rState.m_vOrigin_Submit) <= dSnap))
   {
      rState.m_vOrigin_Submit = vEye;
      rState.m_pOrigin_Frame  = pFrame;
      rState.m_bOrigin_Submit = true;
   }

   return rState.m_vOrigin_Submit;
}

// Re-express a point relative to the submit origin, in double.
static RMAP::MAP::MAP_OBJECT::VEC3 Submit_Relative (const RMAP::MAP::MAP_OBJECT::VEC3& vSubmit, const RMAP::MAP::MAP_OBJECT::VEC3& vPoint)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vRel = { vPoint.dX - vSubmit.dX, vPoint.dY - vSubmit.dY, vPoint.dZ - vSubmit.dZ };

   return vRel;
}

// A scene with real, non-zero content: the reach (largest node distance from the
// world origin, in metres) exceeds this floor. Used to gate framing and clip
// planes -- there is no render scale.
static constexpr double MIN_REACH     = 1e-6;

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
// detail. Kept >= PROXIMITY_UNLOAD_ANGULAR_RATIO so the hysteresis band is valid.
static constexpr double TERRESTRIAL_LOAD_ANGULAR_RATIO = 0.05;

// Drawable leaf bodies (star / planet / moon / debris) get their own appear /
// persist thresholds on their true radius. The system thresholds above would
// load a body's surface only once it is a large disc and drop it while still
// plainly visible, so a body instead loads and unloads at (nearly) the SAME
// distance, while it is still a dot of a pixel or two (Earth loads ~7 million
// km out). The two ratios are kept very close on purpose: the thin gap is just
// enough hysteresis to stop per-frame Expand/Collapse flicker at the boundary
// (in absolute terms the band is still ~900 thousand km wide for Earth, far
// wider than any camera jitter). Tune to taste: a larger load ratio appears
// nearer/later; a smaller unload ratio persists slightly farther. Keep
// LOAD >= UNLOAD.
static constexpr double BODY_LOAD_ANGULAR_RATIO   = 0.0009;   // appear  (~0.10 deg disc, a small dot)
static constexpr double BODY_UNLOAD_ANGULAR_RATIO = 0.0008;   // vanish  (~0.09 deg disc, just beyond appear)

// Body-bearing SYSTEM nodes (planet / moon / debris systems) are the direct
// parents of drawable bodies: a planet's body node only exists while its planet
// system is expanded, and collapsing the system erases the body. With the default
// system band (0.15 load / 0.01 unload) the parent expands ~15x nearer than it
// collapses, so a planet pops in already huge but lingers out to a tiny dot --
// a glaring load/unload asymmetry. These systems therefore get a NEAR-SYMMETRIC
// band so the body appears and disappears at essentially the same distance. UNLOAD
// matches the default (where a planet reads as a small dot); LOAD sits just above
// it -- the thin gap is hysteresis only. (Their own-bound is the satellite-orbit
// radius, not the body; the body's own BODY_* thresholds still gate when its
// surface streams once the system is resident.)
static constexpr double BODY_SYSTEM_LOAD_ANGULAR_RATIO   = 0.011;   // expand (parent reveals its body)
static constexpr double BODY_SYSTEM_UNLOAD_ANGULAR_RATIO = 0.01;    // collapse (same distance, minus hysteresis)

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
   MAT4                          mWorld  = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0 } };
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
   MAT4  mWorld;                 // metres
   RGB   rgbColor;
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
   RMAP::MAP::MAP_OBJECT::VEC3   vPosition;             // metres
   double                        dRadiusM;             // the surface's own radius, metres
   bool                          bEmissive;
   bool                          bRoot;                // body may carry the camera (see View_Root)
   bool                          bTerrestrial;         // body is a planet or moon
   NODE*                         pAnchor = nullptr;    // the body node the camera anchors to (see View_Root)
   NODE*                         pNode   = nullptr;    // the surface node, whose resource is its texture
   RGB                           rgbColor;
   MAT4                          mOrient = Mat4_Identity ();   // body orientation (rotation only); ties the texture to the body
};

// The bounding sphere of a celestial node whose contents are not resident this
// frame (see TraverseNode). Metres.
struct BOUND_BUILD
{
   RMAP::MAP::MAP_OBJECT::VEC3   vPosition;
   double                        dBoundM;
};

// A node that can say which way is up (see View_Up): the universe, a galaxy, a
// star system, a body, a body's surface, or a terrestrial object; or another
// region (a supercluster down to a black hole), which only decides which
// labels show (see Labels_Build).
struct FRAME_BUILD
{
   NODE*                         pNode;
   MAT4                          mWorld;               // the node's frame, metres
   int                           nType;                // celestial type; -1 = terrestrial
   double                        ad3Bound[3];          // its bound's semi-axes in its own frame, metres
};

// One orbit trail gathered during traversal. Only what decides whether the trail
// is drawn and whether it must be rebuilt is gathered here; the points are
// computed later, and only for the trails that need it (see Trails_Build).
struct TRAIL_BUILD
{
   uint64_t                           qwKey;          // Node_Key of the system node
   RMAP::MAP::MAP_OBJECT_CELESTIAL*   pCelestial;     // the orbiting system; valid while the live lock is held
   MAT4                               mParent;        // parent frame the orbit lives in, counterweight included, metres
   RMAP::MAP::MAP_OBJECT::QUAT        qOrbit;         // the orbit plane's orientation at ttNow, in the parent frame
   RMAP::MAP::MAP_OBJECT::VEC3        vHead;          // the system's world position, metres
   double                             dFactor;        // spread factor on the orbit points
   double                             dScreenFrac;    // tube radius as a fraction of camera distance
   double                             dRatio;         // the system's bound over its parent system's bound (both as authored)
   double                             dSize_Parent;   // the parent system's bound as drawn (spread factor applied), metres
   RGB                                rgbColor;
};

// One label gathered during traversal (see Labels_Build): an orbiting
// system's body, faded like the system's trail, or a star or a region (a star
// system up to a supercluster), not faded. Labels_Build applies the region
// rule to all of them.
struct LABEL_BUILD
{
   uint64_t                      qwKey;          // Node_Key of pNode, slot 0, with LABEL_KEY
   NODE*                         pNode;          // the orbiting system, star or region; valid while the live lock is held
   std::string                   sName;          // UTF-8
   const NODE*                   pBody;          // the body, once streamed in; its drawn sphere places the label
   RMAP::MAP::MAP_OBJECT::VEC3   vPosition;      // pNode's world position, metres, while the body has no sphere
   bool                          bFade;          // fades with its orbit trail
   RMAP::MAP::MAP_OBJECT::VEC3   vOrigin;        // fade only: as Orbit_Fade
   double                        dRatio;         // fade only: as TRAIL_BUILD
   double                        dSize_Parent;   // fade only: as TRAIL_BUILD
};

struct GUIDE_BUILD
{
   uint64_t                      qwKey;                // Node_Key of the surface or orbiting system node, slot 0, or of a system's +Z line, slot 7; each guide adds its own slot
   RMAP::MAP::MAP_OBJECT::VEC3   vCenter;              // a body's centre, an orbit's occupied focus, or a system's barycenter, metres
   RMAP::MAP::MAP_OBJECT::VEC3   vAxisX;               // body or system axes, or the orbit plane's (+X toward periapsis), world, unit
   RMAP::MAP::MAP_OBJECT::VEC3   vAxisY;
   RMAP::MAP::MAP_OBJECT::VEC3   vAxisZ;
   double                        dRadiusM;             // true body radius, the orbit's semi-major axis as drawn, or the system's bound, metres
   double                        dMinorM;              // the orbit's semi-minor axis as drawn, metres (orbit only)
   RMAP::MAP::MAP_OBJECT::VEC3   vBaryDir;             // toward the barycenter, world, unit
   bool                          bBary;
   bool                          bOrbit;               // an orbit's guides, not a body's
   bool                          bSystem;              // a system's +Z line through its barycenter, not a body's guides
   double                        dRatio;               // orbit only: as TRAIL_BUILD, for the orbit's fade
   double                        dSize_Parent;         // orbit only: as TRAIL_BUILD, for the orbit's fade
   RMAP::MAP::MAP_OBJECT::VEC3   vHead;                // orbit only: the orbiting system's world position, metres
   RMAP::MAP::MAP_OBJECT::VEC3   vEquinoxDir;          // orbit only: along the equinox line, in the orbit plane, world, unit
   bool                          bEquinox;             // orbit only: the orbiting body's spin axis is tilted to the orbit, so it has seasons
};

struct LIGHT_BUILD
{
   RMAP::MAP::MAP_OBJECT::VEC3   vPosition     = { 0.0, 0.0, 0.0 };      // metres (point / spot world position)
   RMAP::MAP::MAP_OBJECT::VEC3   vDirection    = { 1.0, 0.0, 0.0 };      // spot aim (world, unit); identity forward = +X
   RGB                           rgbColor      = { 1.0f, 1.0f, 0.95f };  // defaults match a warm star key light
   float                         fIntensity    = 4.0f;
   double                        dWorldScale   = 1.0;                    // accumulated linear scale at the light's node frame
   bool                          bCompensate   = true;                   // apply worldScale^2 falloff invariance to a point/spot light
   bool                          bStar         = false;                  // engine-generated star light: always global; intensity from the camera's distance (see flatten)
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
   MAT4                          mWorld;        // node world transform, metres
   double                        dBoundW;       // Bound.Max.x, metres
   double                        dBoundH;       // Bound.Max.y, metres
   uint8_t                       bScale;        // PANEL_PROPERTIES::eSCALE
   uint8_t                       bBillboard;    // PANEL_PROPERTIES::eBILLBOARD
   uint8_t                       bFilter;       // PANEL_PROPERTIES::eFILTER
};

struct PANEL_CLICK
{
   CONTAINER*  pContainer;
   uint64_t    twFabricIx;
   std::string sId;
};

// One glTF/GLB draw. mWorld is the draw's full world transform in metres
// (node world * the model-internal draw transform); pSrc borrows the model's
// MESH_DATA for its vertex streams and material, which are copied through
// unchanged at the flatten seam (only m16 is rescaled).
struct MESH_BUILD
{
   MAT4             mWorld;           // metres
   const MESH_DATA* pSrc;
   const void*      pInstanceOwner;   // NODE* that placed this draw
   uint32_t         nDrawIx;
};

// A node that may draw a model, gathered during traversal: one with a model
// of its own, or a resource that is not a body's or ring's texture. Whether
// it is big enough to ask for, and so to draw, is decided after the walk (see
// Model_Emit). dRadiusM is its bound in metres, guessed when it has none, or
// -1 when nothing above it has one either (always asked for).
struct MODEL_BUILD
{
   uint64_t         qwKey;            // Node_Key of the node
   NODE*            pNode;
   MAT4             mWorld;           // metres
   double           dRadiusM;
};

// One planetary ring gathered during traversal (see MAP_OBJECT_CELESTIAL::Ring).
// mWorld is the ring node's world frame in metres, whose XY plane is its
// body's equator; the texture is the ring's own radial strip, its node's
// resource. Built into a mesh at the flatten seam.
struct RING_BUILD
{
   uint64_t         qwKey;
   MAT4             mWorld;           // metres
   double           dInner;           // metres
   double           dOuter;           // metres
   NODE*            pNode;            // the ring node
};

// A node's declared bound does not necessarily enclose its own subtree. The map's
// "Earth" node declares a 1 m cube (Bound.d3Max = 1,1,1) while its eight continent
// children sit 3,165 km out and are 8,018 km across. Gating on the declared bound
// alone therefore treats Earth as a one-metre object: it unloads from any realistic
// viewing distance, and the only frames that keep it alive are ones where a
// mis-scaled camera happens to fall inside that 1 m sphere.
//
// Measuring the children that are already resident gives the gate a size that
// reflects what the node actually draws. Only the immediate children are walked --
// enough to recover Earth's true 11,183 km reach, and it keeps the cost proportional
// to the fan-out of the node being tested rather than to the whole subtree.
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

// The shift a system node applies to each of its children so that its origin is
// its barycentre (see MAP_OBJECT_CELESTIAL::Counterweight), added to a child's
// position after spread. Map balances the children's true positions; spread
// pulls the massive child systems in by their factor, so the shift is scaled by
// the same factor to keep the drawn origin their balance point. The factor is
// that of the first massive child system: in every system so far all of them
// share one. Zero under anything that is not such a system.
static RMAP::MAP::MAP_OBJECT::VEC3 Node_Counterweight (NODE* pNode, int64_t ttNow, double dSpread)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vShift = { 0.0, 0.0, 0.0 };
   RMAP::MAP::MAP_OBJECT*      pObj   = pNode ? pNode->Map_Object () : nullptr;

   if (pObj  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->IsCounterweight ())
   {
      static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Counterweight (ttNow, static_cast<uint32_t> (pNode->Node_Count ()), [pNode] (uint32_t n) -> const RMAP::MAP::MAP_OBJECT*
      {
         NODE* pChild = pNode->Child (static_cast<int> (n));

         return pChild ? pChild->Map_Object () : nullptr;
      }, vShift);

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

      vShift = vShift * dFactor;
   }

   return vShift;
}

// nType is pNode's own celestial type (its children's parent type), or -1.
static double Node_ExtentMeasured (NODE* pNode, int nType, const MAT4& mWorld, const RMAP::MAP::MAP_OBJECT::VEC3& vWorld, double dExtentOwn, int64_t ttNow, double dSpread)
{
   double                      dExtent = dExtentOwn;
   RMAP::MAP::MAP_OBJECT::VEC3 vShift  = Node_Counterweight (pNode, ttNow, dSpread);

   for (int i = 0; i < pNode->Node_Count (); i++)
   {
      NODE*                  pChild    = pNode->Child (i);
      RMAP::MAP::MAP_OBJECT* pChildObj = pChild ? pChild->Map_Object () : nullptr;

      if (pChildObj)
      {
         RMAP::MAP::MAP_OBJECT_POD ChildPod;
         pChildObj->GetPOD (ChildPod);

         RMAP::MAP::MAP_OBJECT::VEC3 vPosition;
         RMAP::MAP::MAP_OBJECT::QUAT qRotation;
         RMAP::MAP::MAP_OBJECT::VEC3 vScale;

         pChildObj->Position (ttNow, vPosition);
         pChildObj->Rotation (ttNow, qRotation);
         pChildObj->Scale (vScale);

         vPosition = vPosition * Spread_Factor (pChildObj, ChildPod.Type.bType, nType, dSpread) + vShift;

         MAT4 mChild = Mat4_Multiply (mWorld, Mat4_FromTRS (vPosition, qRotation, vScale));

         double dOffsetX = mChild.d[12] - vWorld.dX;
         double dOffsetY = mChild.d[13] - vWorld.dY;
         double dOffsetZ = mChild.d[14] - vWorld.dZ;
         double dOffset  = std::sqrt (dOffsetX * dOffsetX + dOffsetY * dOffsetY + dOffsetZ * dOffsetZ);

         double dChildX     = ChildPod.Bound.d3Max[0];
         double dChildY     = ChildPod.Bound.d3Max[1];
         double dChildZ     = ChildPod.Bound.d3Max[2];
         double dChildExtent = 0.5 * std::sqrt (dChildX * dChildX + dChildY * dChildY + dChildZ * dChildZ);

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

// A node's own local transform (metres). The object computes its own position and
// rotation at ttNow (MAP_OBJECT_CELESTIAL folds in the orbit, spin and precession),
// so this single helper is the authoritative placement of a node relative to its
// parent: every walk and every frame transform places a node with it. The spread
// slider pulls orbits in (see Spread_Factor), then the parent system's
// counterweight is added (see Node_Counterweight); everything else stays 1:1
// (metres). The parent's type is read from the node's own parent, not from the
// walk.
static MAT4 Node_LocalTRS (NODE* pNode, int64_t ttNow, double dSpread)
{
   MAT4 mLocal = Mat4_Identity ();

   RMAP::MAP::MAP_OBJECT* pObj = pNode ? pNode->Map_Object () : nullptr;

   if (pObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pObj->GetPOD (Pod);

      RMAP::MAP::MAP_OBJECT::VEC3 vPosition = { 0.0, 0.0, 0.0 };
      RMAP::MAP::MAP_OBJECT::QUAT qRotation = { 0.0, 0.0, 0.0, 1.0 };
      RMAP::MAP::MAP_OBJECT::VEC3 vScale    = { 1.0, 1.0, 1.0 };

      pObj->Position (ttNow, vPosition);
      pObj->Rotation (ttNow, qRotation);
      pObj->Scale (vScale);

      vPosition = vPosition * Spread_Factor (pObj, Pod.Type.bType, Node_CelestialType (pNode->Parent ()), dSpread) + Node_Counterweight (pNode->Parent (), ttNow, dSpread);

      mLocal = Mat4_FromTRS (vPosition, qRotation, vScale);
   }

   return mLocal;
}

// Walks the tree carrying each node's world transform twice -- at true distances
// and at the viewport's spread -- and keeps the pair for the smallest celestial
// node whose bounding sphere, at true distances, contains vPoint. Nodes without a
// map object pass their parent's frames through.
static void Spread_Point_Container (NODE* pNode, const MAT4& mTrue, const MAT4& mSpread, int64_t ttNow, double dSpread, const RMAP::MAP::MAP_OBJECT::VEC3& vPoint, MAT4& mTrue_Container, MAT4& mSpread_Container, double& dContainer)
{
   if (pNode)
   {
      MAT4                   mTrue_Node   = mTrue;
      MAT4                   mSpread_Node = mSpread;
      RMAP::MAP::MAP_OBJECT* pObj         = pNode->Map_Object ();

      if (pObj)
      {
         mTrue_Node   = Mat4_Multiply (mTrue,   Node_LocalTRS (pNode, ttNow, 1.0));
         mSpread_Node = Mat4_Multiply (mSpread, Node_LocalTRS (pNode, ttNow, dSpread));

         if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            RMAP::MAP::MAP_OBJECT_POD Pod;
            pObj->GetPOD (Pod);

            double dRadius = std::max (std::max (std::max (Pod.Bound.d3Max[0], Pod.Bound.d3Max[1]), Pod.Bound.d3Max[2]), static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Radius ());
            double dDx     = mTrue_Node.d[12] - vPoint.dX;
            double dDy     = mTrue_Node.d[13] - vPoint.dY;
            double dDz     = mTrue_Node.d[14] - vPoint.dZ;
            double dDist   = std::sqrt (dDx * dDx + dDy * dDy + dDz * dDz);

            if (dRadius > 0.0  &&  dDist <= dRadius  &&  (dContainer < 0.0  ||  dRadius < dContainer))
            {
               mTrue_Container   = mTrue_Node;
               mSpread_Container = mSpread_Node;
               dContainer        = dRadius;
            }
         }
      }

      for (int i = 0; i < pNode->Node_Count (); i++)
         Spread_Point_Container (pNode->Child (i), mTrue_Node, mSpread_Node, ttNow, dSpread, vPoint, mTrue_Container, mSpread_Container, dContainer);

      FABRIC* pAttached = pNode->Fabric_Attachment ();
      if (pAttached  &&  pAttached->Node_Root ())
         Spread_Point_Container (pAttached->Node_Root (), mTrue_Node, mSpread_Node, ttNow, dSpread, vPoint, mTrue_Container, mSpread_Container, dContainer);
   }
}

// Maps a point authored in true world metres (a fabric's camera pose) into the
// spread world the walk draws. Spread moves nodes, not the space inside them, so
// the point keeps its true offset from the smallest celestial node that contains
// it: a universe pose 1.5 AU from the Sun stays 1.5 AU from the Solar System
// however far spread has pulled that system in. A point no node contains is
// used as is. The identity at spread 1.
static RMAP::MAP::MAP_OBJECT::VEC3 Spread_Point (NODE* pSomRoot, int64_t ttNow, double dSpread, const RMAP::MAP::MAP_OBJECT::VEC3& vPoint)
{
   MAT4   mTrue_Container   = Mat4_Identity ();
   MAT4   mSpread_Container = Mat4_Identity ();
   double dContainer        = -1.0;

   Spread_Point_Container (pSomRoot, Mat4_Identity (), Mat4_Identity (), ttNow, dSpread, vPoint, mTrue_Container, mSpread_Container, dContainer);

   return Mat4_Point (mSpread_Container, Mat4_Point (Mat4_Inverse (mTrue_Container), vPoint));
}

// Strips scale and translation from a world transform, leaving the pure
// rotation (unit basis columns). A textured body's surface texture is mapped to
// the unit sphere's local axes; feeding the renderer this rotation orients that
// texture by the body's own frame instead of the render-space axes.
static MAT4 Mat4_OrientOnly (const MAT4& m)
{
   MAT4 mOrient = Mat4_Identity ();

   double dLenX = std::sqrt (m.d[0] * m.d[0]  +  m.d[1] * m.d[1]  +  m.d[2]  * m.d[2]);
   double dLenY = std::sqrt (m.d[4] * m.d[4]  +  m.d[5] * m.d[5]  +  m.d[6]  * m.d[6]);
   double dLenZ = std::sqrt (m.d[8] * m.d[8]  +  m.d[9] * m.d[9]  +  m.d[10] * m.d[10]);

   if (dLenX > 1.0e-12  &&  dLenY > 1.0e-12  &&  dLenZ > 1.0e-12)
   {
      mOrient.d[0] = m.d[0] / dLenX;   mOrient.d[1] = m.d[1] / dLenX;   mOrient.d[2]  = m.d[2]  / dLenX;
      mOrient.d[4] = m.d[4] / dLenY;   mOrient.d[5] = m.d[5] / dLenY;   mOrient.d[6]  = m.d[6]  / dLenY;
      mOrient.d[8] = m.d[8] / dLenZ;   mOrient.d[9] = m.d[9] / dLenZ;   mOrient.d[10] = m.d[10] / dLenZ;
   }

   return mOrient;
}

// One straight guide, from vOrigin + vDir * dFrom to vOrigin + vDir * dTo.
struct GUIDE_LINE
{
   RMAP::MAP::MAP_OBJECT::VEC3   vOrigin;
   RMAP::MAP::MAP_OBJECT::VEC3   vDir;
   double                        dFrom;
   double                        dTo;
   RGB                           rgbColor;
};

// One guide ring, vCenter + dRadius (cos t vA + sin t vB) for t from dStart to
// dEnd, drawn with at least nSeg even steps, at key slot qwSlot.
struct GUIDE_ARC
{
   RMAP::MAP::MAP_OBJECT::VEC3   vCenter;
   RMAP::MAP::MAP_OBJECT::VEC3   vA;
   RMAP::MAP::MAP_OBJECT::VEC3   vB;
   double                        dRadius;
   double                        dStart;
   double                        dEnd;
   int                           nSeg;
   RGB                           rgbColor;
   uint64_t                      qwSlot;
};

// A body's lines are its three axes (X red, Y green, Z blue) and, with bBary,
// a light-orange line toward the barycenter it orbits, each from its centre out to
// GUIDE_AXIS_EXTEND x its drawn radius.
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
   const RMAP::MAP::MAP_OBJECT::VEC3& vFocus = Guide_Build.vCenter;
   const RMAP::MAP::MAP_OBJECT::VEC3& vX     = Guide_Build.vAxisX;
   double                             dA     = Guide_Build.dRadiusM;
   double                             dB     = Guide_Build.dMinorM;
   double                             dC     = std::sqrt (std::max (0.0, dA * dA - dB * dB));
   double                             dP     = dB * dB / dA;
   double                             dE     = dC / dA;
   int                                nLine  = 4;

   RMAP::MAP::MAP_OBJECT::VEC3 vEllipse = { vFocus.dX - vX.dX * dC, vFocus.dY - vX.dY * dC, vFocus.dZ - vX.dZ * dC };

   if (Guide_Build.bSystem)
   {
      aLine[0] = { vFocus, Guide_Build.vAxisZ, -dA, dA, GUIDE_RGB_SYSTEM_Z };
      nLine = 1;
   }
   else if (!Guide_Build.bOrbit)
   {
      double dAxisEnd = dA * GUIDE_SURFACE_LIFT * GUIDE_AXIS_EXTEND;

      aLine[0] = { vFocus, vX,                 0.0, dAxisEnd, GUIDE_RGB_X };
      aLine[1] = { vFocus, Guide_Build.vAxisY, 0.0, dAxisEnd, GUIDE_RGB_Y };
      aLine[2] = { vFocus, Guide_Build.vAxisZ, 0.0, dAxisEnd, GUIDE_RGB_Z };
      nLine = 3;

      if (Guide_Build.bBary)
      {
         aLine[3] = { vFocus, Guide_Build.vBaryDir, 0.0, dAxisEnd, GUIDE_RGB_BARYCENTER };
         nLine = 4;
      }
   }
   else
   {
      aLine[0] = { vFocus,   vX,                 -(dA + dC), dA - dC, GUIDE_RGB_ORBIT_X };
      aLine[1] = { vFocus,   Guide_Build.vAxisY, -dP,        dP,      GUIDE_RGB_ORBIT_Y };
      aLine[2] = { vEllipse, Guide_Build.vAxisY, -dB,        dB,      GUIDE_RGB_ORBIT_MINOR };
      aLine[3] = { vFocus,   Guide_Build.vAxisZ, -dA,        dA,      GUIDE_RGB_ORBIT_Z };
   }

   if (Guide_Build.bOrbit  &&  Guide_Build.bEquinox)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vEquinox  = Guide_Build.vEquinoxDir;
      RMAP::MAP::MAP_OBJECT::VEC3 vSolstice = Vec3_Cross (Guide_Build.vAxisZ, vEquinox);
      double                      dCosEq    = Vec3_Dot (vEquinox, vX);
      double                      dCosSol   = Vec3_Dot (vSolstice, vX);

      aLine[4] = { vFocus, vEquinox,  -dP / (1.0 - dE * dCosEq),  dP / (1.0 + dE * dCosEq),  GUIDE_RGB_EQUINOX };
      aLine[5] = { vFocus, vSolstice, -dP / (1.0 - dE * dCosSol), dP / (1.0 + dE * dCosSol), GUIDE_RGB_SOLSTICE };
      nLine = 6;
   }

   return nLine;
}

// Where along a guide line the point nearest vEye lies.
static double Guide_Line_Foot (const GUIDE_LINE& Line, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   double dFoot = (vEye.dX - Line.vOrigin.dX) * Line.vDir.dX + (vEye.dY - Line.vOrigin.dY) * Line.vDir.dY + (vEye.dZ - Line.vOrigin.dZ) * Line.vDir.dZ;

   return std::max (Line.dFrom, std::min (Line.dTo, dFoot));
}

static RMAP::MAP::MAP_OBJECT::VEC3 Guide_Line_Point (const GUIDE_LINE& Line, double dS)
{
   return { Line.vOrigin.dX + Line.vDir.dX * dS, Line.vOrigin.dY + Line.vDir.dY * dS, Line.vOrigin.dZ + Line.vDir.dZ * dS };
}

// Each point's tube radius follows its own distance from the eye and the tube
// interpolates between points, so a long span next to the eye would swell into
// a wedge. A line's points are its ends, its origin and its point nearest the
// eye, with the spacing halved toward the origin and toward that point
// GUIDE_HALVINGS times, which keeps every span short next to its distance.
static std::vector<RMAP::MAP::MAP_OBJECT::VEC3> Guide_Line_Points (const GUIDE_LINE& Line, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   double dLength = std::max (std::fabs (Line.dFrom), std::fabs (Line.dTo));
   double dFoot   = Guide_Line_Foot (Line, vEye);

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

   std::vector<RMAP::MAP::MAP_OBJECT::VEC3> aPt;
   aPt.reserve (adS.size ());
   for (double dS : adS)
      aPt.push_back (Guide_Line_Point (Line, dS));

   return aPt;
}

// A body's rings: its equator over the full turn in (X, Y), and its two
// half-meridians over a half turn each in (X, Z), longitude 0 running pole ->
// +X -> pole (cyan) and longitude 180 pole -> -X -> pole (magenta), all just
// above the drawn radius. Returns the count: 3 for a body, 0 otherwise.
static int Guide_Arcs (const GUIDE_BUILD& Guide_Build, GUIDE_ARC aArc[3])
{
   int nArc = 0;

   if (!Guide_Build.bOrbit  &&  !Guide_Build.bSystem)
   {
      const RMAP::MAP::MAP_OBJECT::VEC3& vCenter = Guide_Build.vCenter;
      const RMAP::MAP::MAP_OBJECT::VEC3& vX      = Guide_Build.vAxisX;
      const RMAP::MAP::MAP_OBJECT::VEC3& vY      = Guide_Build.vAxisY;
      const RMAP::MAP::MAP_OBJECT::VEC3& vZ      = Guide_Build.vAxisZ;
      double                             dRadius = Guide_Build.dRadiusM * GUIDE_SURFACE_LIFT;
      double                             dHalfPi = TWO_PI * 0.25;

      aArc[0] = { vCenter, vX, vY, dRadius, 0.0,      TWO_PI,                 GUIDE_SEGMENTS,     GUIDE_RGB_EQUATOR,      5 };
      aArc[1] = { vCenter, vX, vZ, dRadius, -dHalfPi, dHalfPi,                GUIDE_SEGMENTS / 2, GUIDE_RGB_MERIDIAN_0,   6 };
      aArc[2] = { vCenter, vX, vZ, dRadius, dHalfPi,  dHalfPi + TWO_PI * 0.5, GUIDE_SEGMENTS / 2, GUIDE_RGB_MERIDIAN_180, 7 };
      nArc = 3;
   }

   return nArc;
}

// Where along a guide ring the point nearest vEye lies: the eye's own angle
// about the ring's centre, or, past either end, the nearer end.
static double Guide_Arc_Foot (const GUIDE_ARC& Arc, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vToEye = { vEye.dX - Arc.vCenter.dX, vEye.dY - Arc.vCenter.dY, vEye.dZ - Arc.vCenter.dZ };

   double dT = std::fmod (std::atan2 (Vec3_Dot (vToEye, Arc.vB), Vec3_Dot (vToEye, Arc.vA)) - Arc.dStart, TWO_PI);
   if (dT < 0.0)
      dT += TWO_PI;
   dT += Arc.dStart;

   if (dT > Arc.dEnd)
      dT = (dT - Arc.dEnd < Arc.dStart + TWO_PI - dT) ? Arc.dEnd : Arc.dStart;

   return dT;
}

static RMAP::MAP::MAP_OBJECT::VEC3 Guide_Arc_Point (const GUIDE_ARC& Arc, double dT)
{
   double dCos = std::cos (dT) * Arc.dRadius;
   double dSin = std::sin (dT) * Arc.dRadius;

   return { Arc.vCenter.dX + Arc.vA.dX * dCos + Arc.vB.dX * dSin, Arc.vCenter.dY + Arc.vA.dY * dCos + Arc.vB.dY * dSin, Arc.vCenter.dZ + Arc.vA.dZ * dCos + Arc.vB.dZ * dSin };
}

// A ring's points: nSeg even steps, plus its point nearest the eye with the
// spacing halved toward it GUIDE_HALVINGS times, for the same reason as a
// line's (Guide_Line_Points).
static std::vector<RMAP::MAP::MAP_OBJECT::VEC3> Guide_Arc_Points (const GUIDE_ARC& Arc, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   double dSpan = (Arc.dEnd - Arc.dStart) / static_cast<double> (Arc.nSeg);
   double dFoot = Guide_Arc_Foot (Arc, vEye);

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

   std::vector<RMAP::MAP::MAP_OBJECT::VEC3> aPt;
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
// flatten seam: vEye and the emitted curves are world metres (the cache keeps
// them there; the emit makes them submit-relative), and the rings hug the same
// radius the sphere emit draws. A body's axes run from the centre out past the
// surface; their inner half is occluded by the body, like each ring's far arc.
static void Guides_Build (const GUIDE_BUILD& Guide_Build, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dScreenFrac, std::vector<CURVE_DATA>& aCurve_Data)
{
   auto fnPush = [&] (const std::vector<RMAP::MAP::MAP_OBJECT::VEC3>& aPt, const RGB& rgb, uint64_t qwSlot)
   {
      CURVE_DATA Curve_Data;
      Curve_Data.qwKey    = Guide_Build.qwKey + qwSlot;
      Curve_Data.rgbColor = rgb;
      Curve_Data.aPoints.reserve (aPt.size ());
      for (const RMAP::MAP::MAP_OBJECT::VEC3& vPt : aPt)
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vToEye = { vPt.dX - vEye.dX, vPt.dY - vEye.dY, vPt.dZ - vEye.dZ };
         CURVE_POINT Curve_Point;
         Curve_Point.vPosition = vPt;
         Curve_Point.fRadius   = static_cast<float> (dScreenFrac * vToEye.Length ());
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
      fnPush (Guide_Line_Points (aLine[n], vEye), aLine[n].rgbColor, Guide_Build.bSystem ? 0 : static_cast<uint64_t> (n + 1));

   GUIDE_ARC aArc[3];
   int       nArc = Guide_Arcs (Guide_Build, aArc);

   for (int n = 0; n < nArc; n++)
      fnPush (Guide_Arc_Points (aArc[n], vEye), aArc[n].rgbColor, aArc[n].qwSlot);
}

// A body's drawn diameter in pixels; from inside, the body spans a half turn.
static double Sphere_Pixels (double dRadius, double dEye, double dPixelPerRad)
{
   double dAngle = TWO_PI * 0.5;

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
static void Guide_Axes (const GUIDE_BUILD& Guide_Build, double adAxis[12])
{
   const RMAP::MAP::MAP_OBJECT::VEC3* avAxis[4] = { &Guide_Build.vAxisX, &Guide_Build.vAxisY, &Guide_Build.vAxisZ, Guide_Build.bOrbit ? &Guide_Build.vEquinoxDir : &Guide_Build.vBaryDir };
   bool                               bFourth   = Guide_Build.bOrbit ? Guide_Build.bEquinox : Guide_Build.bBary;

   for (int i = 0; i < 4; i++)
   {
      bool bAxis = (i < 3  ||  bFourth);
      adAxis[i * 3 + 0] = bAxis ? avAxis[i]->dX : 0.0;
      adAxis[i * 3 + 1] = bAxis ? avAxis[i]->dY : 0.0;
      adAxis[i * 3 + 2] = bAxis ? avAxis[i]->dZ : 0.0;
   }
}

// How far a body's, orbit's or system's guides reach from their centre: a
// body's axes run GUIDE_AXIS_EXTEND x its radius; an orbit's lines reach no
// farther from the focus than apoapsis, a + c; a system's line, its bound.
// Metres.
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
static double Guide_Near (const GUIDE_BUILD& Guide_Build, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dReach)
{
   GUIDE_LINE aLine[6];
   int        nLine = Guide_Lines (Guide_Build, aLine);
   GUIDE_ARC  aArc[3];
   int        nArc  = Guide_Arcs (Guide_Build, aArc);
   double     dNear = Vec3_Distance (vEye, Guide_Build.vCenter) + dReach;

   for (int n = 0; n < nLine; n++)
      dNear = std::min (dNear, Vec3_Distance (vEye, Guide_Line_Point (aLine[n], Guide_Line_Foot (aLine[n], vEye))));
   for (int n = 0; n < nArc; n++)
      dNear = std::min (dNear, Vec3_Distance (vEye, Guide_Arc_Point (aArc[n], Guide_Arc_Foot (aArc[n], vEye))));

   return std::max (dNear, dReach * std::ldexp (1.0, -GUIDE_HALVINGS));
}

// Keeps one orbit's guides, the orbit whose system is nearest the eye, and
// drops every other orbit's; a body's guides are all kept. Every orbit shares
// its star as a focus, so all of them at once is a starburst; this stands in
// for selecting an orbit. Metres.
static void Guides_Orbit_Nearest (std::vector<GUIDE_BUILD>& aGuide_Build, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   const GUIDE_BUILD* pNearest = nullptr;
   double             dNearest = 0.0;

   for (const GUIDE_BUILD& Guide_Build : aGuide_Build)
   {
      if (Guide_Build.bOrbit)
      {
         double dEye = Vec3_Distance (Guide_Build.vHead, vEye);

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
// point; it also moves where the guides pack their points. dNear is the
// guides' nearest distance to the eye (Guide_Near). Metres.
static double Guide_Error (const VIEWPORT::COMPOSITOR_STATE::SURFACE_CACHE& Surface_Cache, const RMAP::MAP::MAP_OBJECT::VEC3& vCenter, const double adAxis[12], double dReach, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dNear, double dScreenFrac, double dPixelPerRad)
{
   double dError = CURVE_UNBUILT_PX;

   if (!Surface_Cache.aGuide.empty ()  &&  dNear > 0.0)
   {
      double dTurn = 0.0;
      for (int i = 0; i < 12; i++)
         dTurn = std::max (dTurn, std::fabs (adAxis[i] - Surface_Cache.adAxis[i]));

      double dMove    = Vec3_Distance (vCenter, Surface_Cache.vCenter) + dTurn * dReach + std::fabs (dReach - Surface_Cache.dReach);
      double dShapePx = dMove / dNear * dPixelPerRad;
      double dThickPx = 2.0 * dScreenFrac * dPixelPerRad * Vec3_Distance (vEye, Surface_Cache.vEye) / dNear;

      dError = std::max (dShapePx, dThickPx);
   }

   return dError;
}

// An orbit's strength, 0 (not drawn) to 1, from the camera's distance to the
// parent system's centre vOrigin (see TRAIL_FADE_*); dRatio and dSize_Parent
// as TRAIL_BUILD. Its trail and its guides share it. Metres.
static double Orbit_Fade (const RMAP::MAP::MAP_OBJECT::VEC3& vOrigin, double dRatio, double dSize_Parent, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   double dLead  = TRAIL_LEAD_MIN;
   double dFade  = 0.0;
   double dEye   = Vec3_Distance (vEye, vOrigin);
   double dFull  = dSize_Parent;

   if (dRatio > 0.0)
      dLead = std::min (std::max (1.0 + std::log10 (dRatio / TRAIL_RATIO_REF) / TRAIL_RATIO_DECADES, TRAIL_LEAD_MIN), 1.0);

   double dStart = dFull * (1.0 + dLead);

   if (dEye <= dFull)
      dFade = 1.0;
   else if (dEye < dStart)
      dFade = (dStart - dEye) / (dStart - dFull);

   return std::round (dFade * TRAIL_FADE_STEPS) / TRAIL_FADE_STEPS;
}

static double Trail_Fade (const TRAIL_BUILD& Trail_Build, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vOrigin = { Trail_Build.mParent.d[12], Trail_Build.mParent.d[13], Trail_Build.mParent.d[14] };

   return Orbit_Fade (vOrigin, Trail_Build.dRatio, Trail_Build.dSize_Parent, vEye);
}

// How far, in pixels, a drawn trail is from the trail a rebuild would draw now.
// The parent's motion, the body's phase along its orbit and the parent frame's
// turn bound how far any trail point moved; a camera move changes every point's
// tube thickness. Each point's thickness was set from its distance to the eye at
// build time, and no point's distance can have changed by more than the eye has
// moved since, so the worst point is the one that was nearest: the eye's move
// over that nearest distance bounds the thickness change. A trail never built,
// or built at another spread or length, has CURVE_UNBUILT_PX of drift. Metres.
static double Trail_Error (const TRAIL_BUILD& Trail_Build, const VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dPixelPerRad, double dTrailLength)
{
   double dError = CURVE_UNBUILT_PX;

   if (Trail_Cache.bBuilt  &&  Trail_Cache.dFactor == Trail_Build.dFactor  &&  Trail_Cache.dTrailLength == dTrailLength)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vOrigin = { Trail_Build.mParent.d[12], Trail_Build.mParent.d[13], Trail_Build.mParent.d[14] };
      RMAP::MAP::MAP_OBJECT::VEC3 vHead   = { Trail_Build.vHead.dX - vOrigin.dX, Trail_Build.vHead.dY - vOrigin.dY, Trail_Build.vHead.dZ - vOrigin.dZ };

      double adBasis[9];
      Mat4_Basis (Trail_Build.mParent, adBasis);

      double dTurn = 0.0;
      for (int i = 0; i < 9; i++)
         dTurn = std::max (dTurn, std::fabs (adBasis[i] - Trail_Cache.adBasis[i]));

      double dShift   = Vec3_Distance (vEye, Trail_Cache.vEye);
      double dNearWas = std::max (Trail_Cache.dEyeNear, 1.0e-6);
      double dNear    = std::max (dNearWas - dShift, 1.0e-6);

      double dMove    = Vec3_Distance (vOrigin, Trail_Cache.vOrigin) + Vec3_Distance (vHead, Trail_Cache.vHead) + dTurn * Trail_Cache.dReach;
      double dRatio   = std::max ((dNearWas + dShift) / dNearWas, dNearWas / dNear);
      double dShapePx = dMove / std::max (dNear, Trail_Cache.dReach * CURVE_NEAR_FLOOR) * dPixelPerRad;
      double dThickPx = 2.0 * Trail_Build.dScreenFrac * dPixelPerRad * (dRatio - 1.0);

      dError = std::max (dShapePx, dThickPx);
   }

   return dError;
}

// The distance from vPoint to the segment vA-vB. Metres.
static double Segment_Distance (const RMAP::MAP::MAP_OBJECT::VEC3& vPoint, const RMAP::MAP::MAP_OBJECT::VEC3& vA, const RMAP::MAP::MAP_OBJECT::VEC3& vB)
{
   double dABx = vB.dX - vA.dX, dABy = vB.dY - vA.dY, dABz = vB.dZ - vA.dZ;
   double dAPx = vPoint.dX - vA.dX, dAPy = vPoint.dY - vA.dY, dAPz = vPoint.dZ - vA.dZ;
   double dLen2 = dABx * dABx + dABy * dABy + dABz * dABz;
   double dT    = (dLen2 > 0.0) ? std::min (std::max ((dAPx * dABx + dAPy * dABy + dAPz * dABz) / dLen2, 0.0), 1.0) : 0.0;

   RMAP::MAP::MAP_OBJECT::VEC3 vNear = { vA.dX + dABx * dT, vA.dY + dABy * dT, vA.dZ + dABz * dT };

   return Vec3_Distance (vPoint, vNear);
}

// One point on a trail being built: where the orbit is at eccentric anomaly dE,
// carried through the parent's world transform. dT runs 0 at the head to 1 at
// the tail. Metres.
struct TRAIL_POINT
{
   double                        dE;
   double                        dT;
   RMAP::MAP::MAP_OBJECT::VEC3   vPosition;
};

static TRAIL_POINT Trail_Point (const TRAIL_BUILD& Trail_Build, int64_t ttNow, double dE, double dT)
{
   TRAIL_POINT Point;
   Point.dE        = dE;
   Point.dT        = dT;
   Point.vPosition = Mat4_Point (Trail_Build.mParent, Trail_Build.pCelestial->OrbitTrailPoint (dE, Trail_Build.qOrbit) * Trail_Build.dFactor);

   return Point;
}

// Emits the segment from Point_A (already emitted) to Point_B, halving it while
// it is long against its camera distance (see TRAIL_SPLIT_RATIO). Each emitted
// point's tube radius is dScreenFrac of its own camera distance, tapered toward
// the tail.
static void Trail_Segment (const TRAIL_BUILD& Trail_Build, int64_t ttNow, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, const TRAIL_POINT& Point_A, const TRAIL_POINT& Point_B, int nDepth, VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache, double& dEyeNear)
{
   double dLength = Vec3_Distance (Point_A.vPosition, Point_B.vPosition);
   double dEye    = Segment_Distance (vEye, Point_A.vPosition, Point_B.vPosition);

   if (nDepth < TRAIL_SPLIT_DEPTH  &&  Trail_Cache.aPoints.size () < TRAIL_POINT_MAX  &&  dLength > TRAIL_SPLIT_RATIO * dEye)
   {
      TRAIL_POINT Point_Mid = Trail_Point (Trail_Build, ttNow, 0.5 * (Point_A.dE + Point_B.dE), 0.5 * (Point_A.dT + Point_B.dT));

      Trail_Segment (Trail_Build, ttNow, vEye, Point_A,   Point_Mid, nDepth + 1, Trail_Cache, dEyeNear);
      Trail_Segment (Trail_Build, ttNow, vEye, Point_Mid, Point_B,   nDepth + 1, Trail_Cache, dEyeNear);
   }
   else
   {
      double dEyePoint = Vec3_Distance (Point_B.vPosition, vEye);

      CURVE_POINT Curve_Point;
      Curve_Point.vPosition = Point_B.vPosition;
      Curve_Point.fRadius   = static_cast<float> (Trail_Build.dScreenFrac * dEyePoint * (1.0 - Point_B.dT));
      Trail_Cache.aPoints.push_back (Curve_Point);

      dEyeNear = std::min (dEyeNear, dEyePoint);
   }
}

// Builds a trail's points: the head on the body, then dTrailLength of the
// orbit (a share of a full turn) behind it, carried through the parent's world transform. Each point's
// tube radius is dScreenFrac of its own camera distance -- a constant on-screen
// thickness the whole length of the trail -- tapering toward the tail. Segments
// near the camera are split (see TRAIL_SPLIT_RATIO). Metres.
static void Trail_Compute (const TRAIL_BUILD& Trail_Build, int64_t ttNow, double dTrailLength, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, VIEWPORT::COMPOSITOR_STATE::TRAIL_CACHE& Trail_Cache)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vOrigin = { Trail_Build.mParent.d[12], Trail_Build.mParent.d[13], Trail_Build.mParent.d[14] };

   int    nTrailPoints = std::max (1, static_cast<int> (std::lround (TRAIL_SEGMENTS * dTrailLength)));
   double dReach       = Vec3_Distance (Trail_Build.vHead, vOrigin);

   Trail_Cache.aPoints.clear ();
   Trail_Cache.aPoints.reserve (nTrailPoints + 1);

   double dEyeNear = Vec3_Distance (Trail_Build.vHead, vEye);

   CURVE_POINT Curve_Point_Head;
   Curve_Point_Head.vPosition = Trail_Build.vHead;
   Curve_Point_Head.fRadius   = static_cast<float> (Trail_Build.dScreenFrac * dEyeNear);
   Trail_Cache.aPoints.push_back (Curve_Point_Head);

   RMAP::MAP::MAP_OBJECT_CELESTIAL::ORBIT_POSITION pos;

   if (Trail_Build.pCelestial->PositionAtTick (ttNow, pos))
   {
      TRAIL_POINT Point_Prev = { pos.dE, 0.0, Trail_Build.vHead };

      for (int i = 1; i <= nTrailPoints; i++)
      {
         TRAIL_POINT Point_Next = Trail_Point (Trail_Build, ttNow, pos.dE - dTrailLength * TWO_PI * static_cast<double> (i) / static_cast<double> (nTrailPoints), static_cast<double> (i) / static_cast<double> (nTrailPoints));

         Trail_Segment (Trail_Build, ttNow, vEye, Point_Prev, Point_Next, 0, Trail_Cache, dEyeNear);

         dReach     = std::max (dReach, Vec3_Distance (Point_Next.vPosition, vOrigin));
         Point_Prev = Point_Next;
      }
   }

   Trail_Cache.vOrigin      = vOrigin;
   Trail_Cache.vHead        = { Trail_Build.vHead.dX - vOrigin.dX, Trail_Build.vHead.dY - vOrigin.dY, Trail_Build.vHead.dZ - vOrigin.dZ };
   Trail_Cache.dReach       = dReach;
   Trail_Cache.vEye         = vEye;
   Trail_Cache.dEyeNear     = dEyeNear;
   Trail_Cache.dFactor      = Trail_Build.dFactor;
   Trail_Cache.dTrailLength = dTrailLength;
   Trail_Cache.bBuilt       = true;
   Mat4_Basis (Trail_Build.mParent, Trail_Cache.adBasis);
}

// Decides each gathered trail's strength, rebuilds the most-drifted visible
// trails within the frame's budget (see TRAIL_BUILD_BUDGET), and emits every
// visible built trail relative to the camera, its colour scaled by its
// strength. A trail not rebuilt is re-emitted from its cache unchanged. Inside a
// body's atmosphere, or at a trail length of 0, no trail is drawn. vEye and the
// cache are world metres.
static void Trails_Build (const std::vector<TRAIL_BUILD>& aTrail_Build, VIEWPORT::COMPOSITOR_STATE& rState, int64_t ttNow, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, const RMAP::MAP::MAP_OBJECT::VEC3& vSubmit, double dPixelPerRad, double dTrailLength, bool bAtmosphere, std::vector<CURVE_DATA>& aCurve_Data)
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
         adFade[i] = Trail_Fade (aTrail_Build[i], vEye);

      if (adFade[i] > 0.0)
      {
         double dError = Trail_Error (aTrail_Build[i], Trail_Cache, vEye, dPixelPerRad, dTrailLength);
         if (dError >= TRAIL_PREBUILD_PX)
            aStale.push_back ({ i, dError });
      }
   }

   size_t nBuild = std::min (aStale.size (), static_cast<size_t> (TRAIL_BUILD_BUDGET));
   std::partial_sort (aStale.begin (), aStale.begin () + nBuild, aStale.end (), [] (const TRAIL_STALE& a, const TRAIL_STALE& b) { return a.dError > b.dError; });

   for (size_t i = 0; i < nBuild; i++)
      Trail_Compute (aTrail_Build[aStale[i].nIx], ttNow, dTrailLength, vEye, *apTrail_Cache[aStale[i].nIx]);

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
            Curve_Point.vPosition = Submit_Relative (vSubmit, Point.vPosition);
            Curve_Point.fRadius   = Point.fRadius;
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

      if (pObj  &&  pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL  &&  static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->HasOrbit ())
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

// A node's bounding radius in its own frame, in metres; 0 when it has no
// bound. A celestial bound is a set of semi-axes (the largest is the radius);
// any other is a box's extent (half its diagonal is the radius).
static double Node_Bound (NODE* pNode)
{
   double                 dBound = 0.0;
   RMAP::MAP::MAP_OBJECT* pObj   = pNode->Map_Object ();

   if (pObj)
   {
      RMAP::MAP::MAP_OBJECT_POD Pod;
      pObj->GetPOD (Pod);

      const double* d3Max = Pod.Bound.d3Max;

      if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         dBound = std::max (std::max (d3Max[0], d3Max[1]), d3Max[2]);
      else
         dBound = 0.5 * std::sqrt (d3Max[0] * d3Max[0] + d3Max[1] * d3Max[1] + d3Max[2] * d3Max[2]);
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
static MAT4 Mat4_Gltf_ZUp_Inverse ()
{
   MAT4 m = {};

   m.d[0]  = 1.0;
   m.d[6]  = -1.0;
   m.d[9]  = 1.0;
   m.d[15] = 1.0;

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
};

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
      const RESOURCE*                        pResource = Tile.Hold.pResource ? Tile.Hold.pResource : pQuery->pManager->Want (Tile.Hold, pQuery->pCache, sUrl, kRESOURCE_READ_CONTENT);

      Tile.Hold.nFrame = pQuery->pState->m_nFrame;
      Tile.tpAsked     = pQuery->tpNow;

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

// The view frustum in world metres: four side planes through the eye and a
// near plane through it, normals pointing in.
static void Tile_Frustum (const RMAP::MAP::MAP_OBJECT::VEC3& vEye, const CAMERA_DATA& Camera, TILESET_FRUSTUM& Frustum)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vForward = Vec3_Unit (Camera.vDirection, { 1.0, 0.0, 0.0 });
   RMAP::MAP::MAP_OBJECT::VEC3 vUp      = Camera_ScreenUp (Camera.vDirection, Camera.vUp);
   RMAP::MAP::MAP_OBJECT::VEC3 vRight   = Vec3_Unit (Vec3_Cross (vForward, vUp), { 0.0, 1.0, 0.0 });
   double                      dTanY    = std::tan (static_cast<double> (Camera.fFovY) * 0.5);
   double                      dTanX    = dTanY * static_cast<double> (Camera.fAspect);
   RMAP::MAP::MAP_OBJECT::VEC3 avNormal[5] =
   {
      vForward * dTanX + vRight * -1.0,
      vForward * dTanX + vRight,
      vForward * dTanY + vUp * -1.0,
      vForward * dTanY + vUp,
      vForward,
   };

   Frustum.nPlane = 5;
   for (int i = 0; i < Frustum.nPlane; i++)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vNormal = Vec3_Unit (avNormal[i], vForward);

      Frustum.adPlane[i][0] = vNormal.dX;
      Frustum.adPlane[i][1] = vNormal.dY;
      Frustum.adPlane[i][2] = vNormal.dZ;
      Frustum.adPlane[i][3] = -Vec3_Dot (vNormal, vEye);
   }
}

// Walks a 3D Tiles tileset for this node and draws the GLBs the camera's
// distance selects. Each content URL is its own hold, asked again every frame
// it is still wanted. New loads start nearest first, while fewer than
// TILESET_LOAD_MAX of this node's are loading.
static void Tileset_Emit (const MODEL_BUILD& Model_Build, const TILESET& Tileset, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dPixelPerRad, const TILESET_FRUSTUM* pFrustum, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
{
   NODE*          pNode      = Model_Build.pNode;
   FABRIC*        pFabric    = pNode->Fabric ();
   CONTAINER*     pContainer = pFabric ? pFabric->Container () : nullptr;
   TILE_HOLD_MAP& mapHold    = rState.m_mapHold_Tile[pNode];
   TILE_QUERY     Query;
   std::vector<TILESET_DRAW> aDraw;
   double         adEye[3]   = { vEye.dX, vEye.dY, vEye.dZ, };
   double         dReach     = 0.0;
   int            nLoading   = 0;

   Query.pState   = &rState;
   Query.pManager = pResource_Manager;
   Query.pCache   = pContainer ? pContainer->Cache () : nullptr;
   Query.pmapHold = &mapHold;
   Query.tpNow    = std::chrono::steady_clock::now ();

   Tileset_Select (Tileset, Model_Build.mWorld, adEye, dPixelPerRad, pFrustum, Tile_Content, Tile_Held, &Query, aDraw, &dReach);
   if (dReach > dMaxReach)
      dMaxReach = dReach;

   for (std::pair<const std::string, VIEWPORT::COMPOSITOR_STATE::TILE_HOLD>& Entry : mapHold)
   {
      if (Entry.second.Hold.nFrame == rState.m_nFrame  &&  Entry.second.Hold.pResource == nullptr  &&  !pResource_Manager->IsFailed (Entry.second.Hold))
         nLoading++;
   }

   std::stable_sort (Query.aCandidate.begin (), Query.aCandidate.end (), [] (const TILE_CANDIDATE& a, const TILE_CANDIDATE& b) { return a.dPriority < b.dPriority; });

   for (const TILE_CANDIDATE& Candidate : Query.aCandidate)
   {
      if (nLoading < TILESET_LOAD_MAX  &&  mapHold.count (Candidate.sUrl) == 0)
      {
         VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = mapHold[Candidate.sUrl];

         pResource_Manager->Want (Tile.Hold, Query.pCache, Candidate.sUrl, kRESOURCE_READ_CONTENT);
         Tile.Hold.nFrame = rState.m_nFrame;
         Tile.tpAsked     = Query.tpNow;
         if (Tile.Hold.pResource == nullptr)
            nLoading++;
      }
   }

   for (const TILESET_DRAW& Draw : aDraw)
   {
      TILE_HOLD_MAP::iterator it = mapHold.find (Draw.sUrl);

      if (it != mapHold.end ()  &&  it->second.Hold.pResource != nullptr  &&  it->second.Hold.pResource->eKind == kRESOURCE_KIND_MODEL  &&  it->second.Hold.pResource->pModel != nullptr)
      {
         VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile   = it->second;
         const GLTF_RENDER_MODEL*               pModel = Tile.Hold.pResource->pModel;
         MAT4                                   mTile  = Draw.bContentZUp ? Mat4_Multiply (Draw.mWorld, Mat4_Gltf_ZUp_Inverse ()) : Draw.mWorld;
         size_t                                 nMesh  = 0;

         while (Tile.aDrawIx.size () < pModel->aMesh.size ())
         {
            Tile.aDrawIx.push_back (rState.m_nTileDraw_Next++);
            if (rState.m_nTileDraw_Next == 0)
               rState.m_nTileDraw_Next = 1;
         }

         for (const MESH_DATA& draw : pModel->aMesh)
         {
            MAT4 mLocal;

            for (int j = 0; j < 16; j++)
               mLocal.d[j] = draw.mWorld.f[j];

            MESH_BUILD mb;
            mb.mWorld         = Mat4_Multiply (mTile, mLocal);
            mb.pSrc           = &draw;
            mb.pInstanceOwner = (draw.nSkin >= 0) ? nullptr : pNode;
            mb.nDrawIx        = Tile.aDrawIx[nMesh];
            aMesh.push_back (mb);
            nMesh++;
         }

         RMAP::MAP::MAP_OBJECT::VEC3 vCenter    = Mat4_Point (mTile, pModel->vCenter);
         double                      dMeshReach = vCenter.Length () + pModel->dRadius * Mat4_Scale (mTile);
         if (dMeshReach > dMaxReach)
            dMaxReach = dMeshReach;
      }
   }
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

static void External_Emit (NODE* pNode, const GLTF_RENDER_MODEL* pModel, const MAT4& mParent, const std::string& sBase, std::vector<std::string>& aChain, int nDepth, uint32_t nBase, int& nBudget, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dPixelPerRad, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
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
                  RMAP::MAP::MAP_OBJECT::VEC3 vCenter = { draw.aCenter[0], draw.aCenter[1], draw.aCenter[2] };
                  const double dMinPx = MODEL_MIN_PX * (bHeld ? PIXEL_GATE_HYSTERESIS : 1.0);

                  vCenter = Mat4_Point (mParent, vCenter);
                  bAsk = Sphere_Pixels (draw.dRadius * Mat4_Scale (mParent), Vec3_Distance (vCenter, vEye), dPixelPerRad) >= dMinPx;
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
                     MAT4                     mPlace = Mat4_Multiply (mParent, draw.mInstance);
                     const uint32_t           nSlotBase = External_Slot (nBase, nSlot);
                     uint32_t                 nDraw     = nSlotBase;

                     for (const MESH_DATA& src : pChild->aMesh)
                     {
                        MAT4 mLocal;

                        for (int n = 0; n < 16; n++)
                           mLocal.d[n] = src.mWorld.f[n];

                        MESH_BUILD mb;

                        mb.mWorld         = Mat4_Multiply (mPlace, mLocal);
                        mb.pSrc           = &src;
                        mb.pInstanceOwner = pNode;
                        mb.nDrawIx        = nDraw++;
                        aMesh.push_back (mb);
                     }

                     RMAP::MAP::MAP_OBJECT::VEC3 vCenter = Mat4_Point (mPlace, pChild->vCenter);
                     const double dReach = vCenter.Length () + pChild->dRadius * Mat4_Scale (mPlace);

                     if (dReach > dMaxReach)
                        dMaxReach = dReach;

                     aChain.push_back (sUrl);
                     External_Emit (pNode, pChild, mPlace, sUrl, aChain, nDepth + 1, nSlotBase, nBudget, rState, pResource_Manager, vEye, dPixelPerRad, aMesh, dMaxReach);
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
static void Model_Emit (const MODEL_BUILD& Model_Build, VIEWPORT::COMPOSITOR_STATE& rState, RESOURCE_MANAGER* pResource_Manager, VIEWPORT* pViewport, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, double dPixelPerRad, const TILESET_FRUSTUM* pFrustum, bool bPoseReady, std::vector<MESH_BUILD>& aMesh, double& dMaxReach)
{
   NODE*           pNode     = Model_Build.pNode;
   const RESOURCE* pResource = pNode->Model_Own ();

   if (pResource == nullptr)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vCenter = { Model_Build.mWorld.d[12], Model_Build.mWorld.d[13], Model_Build.mWorld.d[14] };
      double                      dMinPx  = MODEL_MIN_PX * (rState.m_mapHold.count (Model_Build.qwKey) ? PIXEL_GATE_HYSTERESIS : 1.0);

      if (Model_Build.dRadiusM < 0.0  ||  Sphere_Pixels (Model_Build.dRadiusM, Vec3_Distance (vCenter, vEye), dPixelPerRad) >= dMinPx)
         pResource = Resource_Want (rState, pResource_Manager, Model_Build.qwKey, pNode, pNode->Resource_Url (), kRESOURCE_READ_CONTENT);
   }

   if (pResource  &&  pResource->eKind == kRESOURCE_KIND_TILESET  &&  pResource->pTileset != nullptr)
      Tileset_Emit (Model_Build, *pResource->pTileset, rState, pResource_Manager, vEye, dPixelPerRad, pFrustum, aMesh, dMaxReach);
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
         MAT4 mLocal;
         if (draw.nSkin >= 0  ||  !pNode->MeshWorld (nDrawIx, mLocal))
         {
            for (int j = 0; j < 16; j++)
               mLocal.d[j] = draw.mWorld.f[j];
         }

         MESH_BUILD mb;
         mb.mWorld          = Mat4_Multiply (Model_Build.mWorld, mLocal);
         mb.pSrc            = &draw;
         mb.pInstanceOwner  = pNode;
         mb.nDrawIx         = nDrawIx;
         aMesh.push_back (mb);
         nDrawIx++;
      }

      // The model's bounding sphere (center carried through the node frame,
      // radius scaled by the frame's average axis scale) extends the scene
      // reach so the clip planes enclose it like everything else.
      RMAP::MAP::MAP_OBJECT::VEC3 vCenter    = Mat4_Point (Model_Build.mWorld, pModel->vCenter);
      double                      dMeshReach = vCenter.Length () + pModel->dRadius * Mat4_Scale (Model_Build.mWorld);
      if (dMeshReach > dMaxReach) dMaxReach = dMeshReach;

      if (!pModel->aExternal.empty ())
      {
         std::vector<std::string> aChain;
         int                      nBudget = EXTERNAL_FETCH_MAX;

         aChain.push_back (pNode->Resource_Url ());
         External_Emit (pNode, pModel, Model_Build.mWorld, pNode->Resource_Url (), aChain, 0, 0, nBudget, rState, pResource_Manager, vEye, dPixelPerRad, aMesh, dMaxReach);
      }
   }
}

static void TraverseNode (NODE* pNode, const WORLD_FRAME& frame, int64_t ttNow, double dSpread, SNEEZE::ENGINE* pEngine, std::vector<SPHERE_BUILD>& aSphere, std::vector<TRAIL_BUILD>& aTrail_Build, std::vector<GUIDE_BUILD>& aGuide, std::vector<LIGHT_BUILD>& aLight, std::vector<BOX_BUILD>& aBox, std::vector<PANEL_BUILD>& aPanel, std::vector<MODEL_BUILD>& aModel, std::vector<RING_BUILD>& aRing, std::vector<BOUND_BUILD>& aBound, std::vector<FRAME_BUILD>& aFrame, std::vector<LABEL_BUILD>& aLabel, double& dMaxReach, const RMAP::MAP::MAP_OBJECT::VEC3& vEyeMetre, double dAngularRatio, std::vector<std::pair<CONTAINER*, uint64_t>>& aExpand, std::vector<std::pair<CONTAINER*, uint64_t>>& aCollapse, bool bGuides_Body, bool bGuides_Orbit, bool bLabels_Body, std::unordered_map<uint64_t, double>& mapExtent)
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
      MAT4 mLocal = Node_LocalTRS (pNode, ttNow, dSpread);

      wfChild.mWorld = Mat4_Multiply (frame.mWorld, mLocal);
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
               bFrame = !static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Ring (static_cast<uint8_t> (wfParent.nType), dInner, dOuter);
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

      RMAP::MAP::MAP_OBJECT::VEC3 vWorld = { wfChild.mWorld.d[12], wfChild.mWorld.d[13], wfChild.mWorld.d[14] };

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
         double dEyeX = vWorld.dX - vEyeMetre.dX;
         double dEyeY = vWorld.dY - vEyeMetre.dY;
         double dEyeZ = vWorld.dZ - vEyeMetre.dZ;
         double dDist = std::sqrt (dEyeX * dEyeX + dEyeY * dEyeY + dEyeZ * dEyeZ);

         // Node radius in metres. Bound.d3Max carries the node's extents; celestial
         // bodies instead carry their size in Radius(). Take the larger so both
         // geometry-bearing and celestial nodes get a meaningful size.
         double dExtX   = Pod.Bound.d3Max[0];
         double dExtY   = Pod.Bound.d3Max[1];
         double dExtZ   = Pod.Bound.d3Max[2];
         double dExtent = 0.5 * std::sqrt (dExtX * dExtX + dExtY * dExtY + dExtZ * dExtZ);

         if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
         {
            double dRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Radius ();
            if (dRadius > dExtent)
               dExtent = dRadius;
         }

         // Gate on the node's measured size, not its declared bound, and remember
         // the largest value ever seen for it. The measurement only works while the
         // children are resident, so without the memo collapsing a node would throw
         // its true size away: the next frame would measure the 1 m declared bound
         // again, the proximity gate (angular size = extent / distance) would jump
         // by orders of magnitude and re-expand the node -- one frame on, one frame
         // off, indefinitely. A node's real size does not change, so once learned it
         // is kept.
         double dExtentGate = Node_ExtentMeasured (pNode, nType, wfChild.mWorld, vWorld, dExtent, ttNow, dSpread);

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
            double dNodeReach = vWorld.Length () + dExtentGate;
            if (dNodeReach > dMaxReach)
               dMaxReach = dNodeReach;
         }

         // A STAR anchors its own system: its visible disk is its SURFACE child,
         // which only streams once the star is expanded. Gating that on angular
         // size fails -- a star's radius over any in-system viewing distance sits
         // far below the load ratio (the Sun must be within ~6.7 solar radii,
         // ~0.03 AU, before it crosses 0.15), so the disk would never appear. So a
         // star is forced always-visible (and never self-unloads) whenever it is
         // resident -- i.e. whenever its parent system is expanded enough to have
         // streamed it in. Flying away collapses the whole system (the parent
         // unloads and Node_Closes the star with it), so this never pins a star
         // resident forever.
         bool bIsStar = (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL
                     &&  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR);

         // Drawable leaf bodies (star / planet / moon / debris) and the systems
         // that hold them use the dedicated BODY_* thresholds; every other node
         // keeps the standard proximity thresholds. dAngularRatio is
         // PROXIMITY_LOAD_ANGULAR_RATIO threaded in from the caller.
         double dLoadRatio   = dAngularRatio;
         double dUnloadRatio = PROXIMITY_UNLOAD_ANGULAR_RATIO;

         if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL
         && (Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
         ||  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
         ||  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
         ||  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS))
         {
            dLoadRatio   = BODY_LOAD_ANGULAR_RATIO;
            dUnloadRatio = BODY_UNLOAD_ANGULAR_RATIO;
         }
         else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL
              && (Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
              ||  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
              ||  Pod.Type.bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM))
         {
            dLoadRatio   = BODY_SYSTEM_LOAD_ANGULAR_RATIO;
            dUnloadRatio = BODY_SYSTEM_UNLOAD_ANGULAR_RATIO;
         }
         else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_TERRESTRIAL)
         {
            // Surface quadtree tiles expand from much farther than system nodes
            // so county / town / street tiers populate at normal zoom instead of
            // bottoming out at county. See TERRESTRIAL_LOAD_ANGULAR_RATIO.
            dLoadRatio = TERRESTRIAL_LOAD_ANGULAR_RATIO;
         }

         // Visible when the eye is inside the node's radius, or the node subtends
         // more than the load ratio. Unload only when outside the radius AND under
         // the (lower) unload ratio -- the band between them is hysteresis. A node
         // with no known size never triggers (avoids cascading boundless nodes).
         bool bVisible = bIsStar
                      || ((dExtentGate > 0.0)  &&  (dDist <= dExtentGate  ||  (dExtentGate / dDist) > dLoadRatio));
         bool bUnload  = !bIsStar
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
               uint64_t qwComposed = OBJECTIX_COMPOSE (pObj->m_wClass, pNode->ObjectIx ());

               // Proximity streaming is a map-service feature: only nodes the map
               // service opened (present in its registry) may stream in or out.
               // WASM-injected and static-MSF nodes are authored by their fabric
               // and must never be proximity-removed -- they stay resident and
               // visible at any camera distance.
               if (pContainer->Node_IsMapManaged (qwComposed))
               {
                  if (bVisible)
                     aExpand.push_back ({ pContainer, qwComposed });
                  else if (pNode->Node_Count () > 0)
                  {
                     aCollapse.push_back ({ pContainer, qwComposed });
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
      &&  !static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj)->Ring (static_cast<uint8_t> (wfParent.nType), dRing_Inner, dRing_Outer))
         aBound.push_back ({ vWorld, wfChild.dSize });

      // Every node's world position contributes to the scene's metre reach, so
      // the clip planes enclose the whole thing. Lights are excluded:
      // they illuminate the scene but must not reframe it (a light placed out
      // beyond the geometry would otherwise shrink everything else).
      if (pObj->m_wClass != RMAP::MAP::MAP_OBJECT_CLASS_LIGHT)
      {
         double dReach = vWorld.Length ();
         if (dReach > dMaxReach)
            dMaxReach = dReach;
      }

      // Set when this node's resource is a sphere's or ring's texture, so it is
      // not also offered as a model.
      bool bResource_Texture = false;

      if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_CELESTIAL)
      {
         RMAP::MAP::MAP_OBJECT_CELESTIAL* pCelestial = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pObj);
         uint8_t bType = Pod.Type.bType;

         // A region's label, gated by Config.bLabels_Body: a star system up to
         // a supercluster (Node_IsRegion; never a sub-object such as a star
         // subsystem), always shown (Labels_Build decides where). An attached
         // fabric's root is labelled by its attachment point.
         if (bLabels_Body  &&  bType != RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE  &&  Node_IsRegion (pNode)  &&  Region_Key (pNode) == pNode)
         {
            LABEL_BUILD Label_Build;
            Label_Build.qwKey        = Node_Key (pNode, 0) | LABEL_KEY;
            Label_Build.pNode        = pNode;
            Label_Build.sName        = pNode->Name ();
            Label_Build.pBody        = nullptr;
            Label_Build.vPosition    = vWorld;
            Label_Build.bFade        = false;
            Label_Build.vOrigin      = { 0.0, 0.0, 0.0 };
            Label_Build.dRatio       = 0.0;
            Label_Build.dSize_Parent = 0.0;
            aLabel.push_back (Label_Build);
         }

         // A system's guide, gated by Config.bGuides_Body: its +Z axis through
         // its origin, which the counterweight makes its barycenter, out to its
         // bound (or, without one, its measured extent).
         double dSystemReach = (wfChild.dSize > 0.0) ? wfChild.dSize : wfChild.dExtent;
         if (bGuides_Body  &&  pCelestial->IsCounterweight ()  &&  dSystemReach > 0.0)
         {
            GUIDE_BUILD Guide_Build;
            Guide_Build.qwKey        = Node_Key (pNode, 7);
            Guide_Build.vCenter      = vWorld;
            Guide_Build.vAxisX       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 0), { 1.0, 0.0, 0.0 });
            Guide_Build.vAxisY       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 1), { 0.0, 1.0, 0.0 });
            Guide_Build.vAxisZ       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 2), { 0.0, 0.0, 1.0 });
            Guide_Build.dRadiusM     = dSystemReach;
            Guide_Build.dMinorM      = 0.0;
            Guide_Build.vBaryDir     = { 0.0, 0.0, 0.0 };
            Guide_Build.bBary        = false;
            Guide_Build.bOrbit       = false;
            Guide_Build.bSystem      = true;
            Guide_Build.dRatio       = 0.0;
            Guide_Build.dSize_Parent = 0.0;
            Guide_Build.vHead        = { 0.0, 0.0, 0.0 };
            Guide_Build.vEquinoxDir  = { 0.0, 0.0, 0.0 };
            Guide_Build.bEquinox     = false;
            aGuide.push_back (Guide_Build);
         }

         // Star systems carry no orbit trail: a galaxy view streams in thousands of
         // star systems at once, and a trail per system exhausts Filament's handle
         // pool. They are sub-pixel at galaxy scale anyway. Planet/moon/debris
         // systems -- which only appear once you are close to one star system --
         // keep trails.
         if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANETSYSTEM
         ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM
         ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM)
         {
            // The trail lives in the parent frame and is carried through the
            // parent's full world transform, the same basis the node inherits,
            // shifted by the parent's counterweight as the node is. Only
            // gathered here; Trails_Build decides whether it is drawn and whether
            // it must be rebuilt.
            if (pCelestial->HasOrbit ())
            {
               TRAIL_BUILD Trail_Build;
               Trail_Build.qwKey          = Node_Key (pNode, 0);
               Trail_Build.pCelestial     = pCelestial;
               Trail_Build.mParent        = Mat4_Multiply (wfParent.mWorld, Mat4_FromTRS (Node_Counterweight (pNode->Parent (), ttNow, dSpread), { 0.0, 0.0, 0.0, 1.0 }, { 1.0, 1.0, 1.0 }));
               Trail_Build.qOrbit         = pCelestial->OrbitOrientation (ttNow);
               Trail_Build.vHead          = vWorld;
               Trail_Build.dFactor        = dFactor;
               Trail_Build.dScreenFrac    = (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM  ||  bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM) ? TRAIL_SCREEN_MOON : TRAIL_SCREEN_PLANET;
               Trail_Build.dRatio         = (wfParent.dSize > 0.0) ? wfChild.dSize / wfParent.dSize : 0.0;
               Trail_Build.dSize_Parent   = (wfParent.dSize > 0.0) ? wfParent.dSize * dFactor * Mat4_Scale (wfParent.mWorld) : wfParent.dExtent;
               ColorFromPropertyFloat (Pod.Properties.Celestial.fColor, Trail_Build.rgbColor);
               float fOpacity = (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOONSYSTEM) ? TRAIL_OPACITY_MOON : (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRISSYSTEM) ? TRAIL_OPACITY_DEBRIS : TRAIL_OPACITY_PLANET;
               Trail_Build.rgbColor = Trail_Build.rgbColor * (ORBIT_TRAIL_DIM * fOpacity);
               aTrail_Build.push_back (Trail_Build);

               // The body's label, gated by Config.bLabels_Body, shown as
               // strongly as this trail.
               if (bLabels_Body)
               {
                  NODE* pBody = System_Body (pNode);

                  LABEL_BUILD Label_Build;
                  Label_Build.qwKey        = Trail_Build.qwKey | LABEL_KEY;
                  Label_Build.pNode        = pNode;
                  Label_Build.sName        = Label_Name (pNode, pBody);
                  Label_Build.pBody        = pBody;
                  Label_Build.vPosition    = vWorld;
                  Label_Build.bFade        = true;
                  Label_Build.vOrigin      = { Trail_Build.mParent.d[12], Trail_Build.mParent.d[13], Trail_Build.mParent.d[14] };
                  Label_Build.dRatio       = Trail_Build.dRatio;
                  Label_Build.dSize_Parent = Trail_Build.dSize_Parent;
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
                  auto fnOrbit = [&] (double dE) { return Mat4_Point (Trail_Build.mParent, pCelestial->OrbitTrailPoint (dE, Trail_Build.qOrbit) * dFactor); };

                  RMAP::MAP::MAP_OBJECT::VEC3 vPeri   = fnOrbit (0.0);
                  RMAP::MAP::MAP_OBJECT::VEC3 vApo    = fnOrbit (TWO_PI * 0.5);
                  RMAP::MAP::MAP_OBJECT::VEC3 vMinorA = fnOrbit (TWO_PI * 0.25);
                  RMAP::MAP::MAP_OBJECT::VEC3 vMinorB = fnOrbit (-TWO_PI * 0.25);

                  GUIDE_BUILD Guide_Build;
                  Guide_Build.qwKey        = Trail_Build.qwKey;
                  Guide_Build.vCenter      = Mat4_Point (Trail_Build.mParent, { 0.0, 0.0, 0.0 });
                  Guide_Build.vAxisX       = Vec3_Unit ({ vPeri.dX - vApo.dX, vPeri.dY - vApo.dY, vPeri.dZ - vApo.dZ }, { 1.0, 0.0, 0.0 });
                  Guide_Build.vAxisY       = Vec3_Unit ({ vMinorA.dX - vMinorB.dX, vMinorA.dY - vMinorB.dY, vMinorA.dZ - vMinorB.dZ }, { 0.0, 1.0, 0.0 });
                  Guide_Build.vAxisZ       = Vec3_Unit (Vec3_Cross (Guide_Build.vAxisX, Guide_Build.vAxisY), { 0.0, 0.0, 1.0 });
                  Guide_Build.dRadiusM     = 0.5 * Vec3_Distance (vPeri, vApo);
                  Guide_Build.dMinorM      = 0.5 * Vec3_Distance (vMinorA, vMinorB);
                  Guide_Build.vBaryDir     = { 0.0, 0.0, 0.0 };
                  Guide_Build.bBary        = false;
                  Guide_Build.bOrbit       = true;
                  Guide_Build.bSystem      = false;
                  Guide_Build.dRatio       = Trail_Build.dRatio;
                  Guide_Build.dSize_Parent = Trail_Build.dSize_Parent;
                  Guide_Build.vHead        = Trail_Build.vHead;
                  Guide_Build.vEquinoxDir  = { 0.0, 0.0, 0.0 };
                  Guide_Build.bEquinox     = false;

                  // The system's body (its star, planet, moon or debris child)
                  // spins about its own +Z. Its equinoxes fall where its equator
                  // crosses the orbit plane, along spin axis x orbit normal; an
                  // untilted body has none.
                  NODE* pBody = System_Body (pNode);

                  if (pBody)
                  {
                     RMAP::MAP::MAP_OBJECT::VEC3 vSpin    = Vec3_Unit (Mat4_Column (Mat4_Multiply (wfChild.mWorld, Node_LocalTRS (pBody, ttNow, dSpread)), 2), { 0.0, 0.0, 0.0 });
                     RMAP::MAP::MAP_OBJECT::VEC3 vEquinox = Vec3_Cross (vSpin, Guide_Build.vAxisZ);

                     if (vEquinox.Length () > 1.0e-6)
                     {
                        Guide_Build.vEquinoxDir = Vec3_Unit (vEquinox, { 1.0, 0.0, 0.0 });
                        Guide_Build.bEquinox    = true;
                     }
                  }

                  if (Guide_Build.dRadiusM > 0.0)
                     aGuide.push_back (Guide_Build);
               }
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
            double dBodyReach = vWorld.Length () + dRadius;
            if (dBodyReach > dMaxReach) dMaxReach = dBodyReach;

            if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR)
            {
               LIGHT_BUILD Light_Build;
               Light_Build.vPosition = vWorld;
               // A star's point light uses 1/r^2 falloff, so a fixed intensity
               // would light its planets by the scene's arbitrary size. Its real
               // intensity is set at the flatten seam (bStar) from the camera's
               // distance to the star; fIntensity here is the reference
               // illumination knob, scaled by STAR_GAIN. Its colour is its
               // temperature's.
               Light_Build.fIntensity  = 0.09f;
               Light_Build.bCompensate = false;
               Light_Build.bStar       = true;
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
                  Label_Build.vPosition    = vWorld;
                  Label_Build.bFade        = false;
                  Label_Build.vOrigin      = { 0.0, 0.0, 0.0 };
                  Label_Build.dRatio       = 0.0;
                  Label_Build.dSize_Parent = 0.0;
                  aLabel.push_back (Label_Build);
               }
            }

            // A ring is drawn from its own object: the band between its inner
            // and outer radii, in its body's equatorial plane, textured by its
            // own radial strip. Until the texture arrives it draws nothing.
            RING_BUILD Ring_Build;
            if (pCelestial->Ring (static_cast<uint8_t> (wfParent.nType), Ring_Build.dInner, Ring_Build.dOuter))
            {
               Ring_Build.qwKey  = Node_Key (pNode, 0);
               Ring_Build.mWorld = wfChild.mWorld;
               Ring_Build.pNode  = pNode;
               aRing.push_back (Ring_Build);
               bResource_Texture = true;
            }
         }
         // A surface is drawn from its own object: its own bound is the radius
         // its texture wraps. Its parent body contributes only its type -- a
         // star's surface glows, a planet's or moon's is terrestrial. Only a
         // body's surface is a sphere: a satellite or transport is not
         // spherical, and draws through its 3D model instead. The sphere is
         // gathered as soon as the surface is resident, since the anchor, the
         // altitude and the surface floor need it, but a planet's or moon's is
         // drawn only once its texture has arrived; without one it draws
         // nothing. A star's surface is drawn at once: until it has a texture,
         // in its star's colour (see ColorFromKelvin), the one thing a surface
         // takes from its body's appearance. Filament rejects a radius-0 mesh,
         // so a surface without a finite, positive radius is not gathered.
         else if (bType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE
              &&  (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON
               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_DEBRIS)
              &&  std::isfinite (pCelestial->Radius ())  &&  pCelestial->Radius () > 0.0)
         {
            bool   bStar        = (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_STAR);
            bool   bTerrestrial = (wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_PLANET
                               ||  wfParent.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_MOON);
            double dRadius      = pCelestial->Radius ();

            SPHERE_BUILD sphere;
            sphere.qwKey        = Node_Key (pNode, 0);
            sphere.vPosition    = vWorld;
            sphere.dRadiusM     = dRadius;
            sphere.bEmissive    = bStar;
            sphere.bRoot        = (bStar  ||  bTerrestrial);
            sphere.bTerrestrial = bTerrestrial;
            sphere.pAnchor      = pNode->Parent ();
            sphere.pNode        = pNode;
            sphere.mOrient      = Mat4_OrientOnly (wfChild.mWorld);
            ColorFromPropertyFloat (Pod.Properties.Celestial.fColor, sphere.rgbColor);

            // The colour shows only while the sphere has no texture.
            RMAP::MAP::MAP_OBJECT* pBody = pNode->Parent () ? pNode->Parent ()->Map_Object () : nullptr;
            if (bStar  &&  pBody)
            {
               RMAP::MAP::MAP_OBJECT_POD Pod_Body;
               pBody->GetPOD (Pod_Body);
               ColorFromKelvin (Pod_Body.Properties.Celestial.fColor, sphere.rgbColor);
            }

            aSphere.push_back (sphere);
            bResource_Texture = true;

            // Orientation guides, on every surface, gated by Config.bGuides_Body.
            // The curves are built at the flatten seam, where the body's size on
            // screen is known.
            if (bGuides_Body)
            {
               GUIDE_BUILD Guide_Build;
               Guide_Build.qwKey        = Node_Key (pNode, 0);
               Guide_Build.vCenter      = vWorld;
               Guide_Build.vAxisX       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 0), { 1.0, 0.0, 0.0 });
               Guide_Build.vAxisY       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 1), { 0.0, 1.0, 0.0 });
               Guide_Build.vAxisZ       = Vec3_Unit (Mat4_Column (wfChild.mWorld, 2), { 0.0, 0.0, 1.0 });
               Guide_Build.dRadiusM     = dRadius;
               Guide_Build.dMinorM      = 0.0;
               Guide_Build.vBaryDir     = { 0.0, 0.0, 0.0 };
               Guide_Build.bBary        = false;
               Guide_Build.bOrbit       = false;
               Guide_Build.bSystem      = false;
               Guide_Build.dRatio       = 0.0;
               Guide_Build.dSize_Parent = 0.0;
               Guide_Build.vHead        = { 0.0, 0.0, 0.0 };
               Guide_Build.vEquinoxDir  = { 0.0, 0.0, 0.0 };
               Guide_Build.bEquinox     = false;

               // Light-orange line toward the barycenter the body orbits -- the origin of
               // the frame its nearest orbiting ancestor moves in (Earth -> the
               // solar-system root; the Moon -> Earth's planet system). Climb the
               // body chain from the body's frame up to that owner, backing each
               // local TRS out, and point from the surface to it.
               NODE* pOwner = Barycenter_Owner (pNode);
               if (pOwner)
               {
                  MAT4  mOwner = wfParent.mWorld;
                  NODE* pWalk  = pNode->Parent ();
                  while (pWalk  &&  pWalk != pOwner)
                  {
                     mOwner = Mat4_Multiply (mOwner, Mat4_Inverse (Node_LocalTRS (pWalk, ttNow, dSpread)));
                     pWalk  = pWalk->Parent ();
                  }

                  if (pWalk == pOwner)
                  {
                     RMAP::MAP::MAP_OBJECT::VEC3 vToBary = { mOwner.d[12] - vWorld.dX, mOwner.d[13] - vWorld.dY, mOwner.d[14] - vWorld.dZ };
                     if (vToBary.Length () > 1e-6)
                     {
                        Guide_Build.vBaryDir = Vec3_Unit (vToBary, { 0.0, 0.0, 0.0 });
                        Guide_Build.bBary    = true;
                     }
                  }
               }

               aGuide.push_back (Guide_Build);
            }
         }
      }
      else if (pObj->m_wClass == RMAP::MAP::MAP_OBJECT_CLASS_PANEL)
      {
         // A panel is a textured quad. Raster size, scale mode, and billboard
         // mode come from the properties region (see PANEL_PROPERTIES). The
         // document is rasterized here, on the compositor thread; an unchanged
         // canvas is cached. FOV panels need Bound.xy for their aspect. Node-
         // scale panels also need a positive accumulated scale.
         PANEL_PROPERTIES PanelProps;
         std::memcpy (&PanelProps, &Pod.Properties, sizeof (PanelProps));

         double dBoundW = Pod.Bound.d3Max[0];
         double dBoundH = Pod.Bound.d3Max[1];
         double dScaleX = Mat4_Column (wfChild.mWorld, 0).Length ();
         double dScaleY = Mat4_Column (wfChild.mWorld, 1).Length ();
         bool   bNode   = (PanelProps.bScale == PANEL_PROPERTIES::kNODE);
         bool   bSized  = false;
         double dAspect = 1.0;

         if (bNode)
         {
            if (dBoundW > 0.0  &&  dBoundH > 0.0  &&  dScaleX > 0.0  &&  dScaleY > 0.0)
            {
               bSized  = true;
               dAspect = (dBoundW * dScaleX) / (dBoundH * dScaleY);
            }
         }
         else if (dBoundW > 0.0  &&  dBoundH > 0.0)
         {
            bSized  = true;
            dAspect = dBoundW / dBoundH;
         }

         int   nRasterW = 0;
         int   nRasterH = 0;
         float dDensity = 1.0f;

         if (bSized)
            Panel_ResolveRaster (PanelProps.nWidth, PanelProps.nHeight, PanelProps.bDensity, dAspect, nRasterW, nRasterH, dDensity);

         if (bSized  &&  pNode->Render (pEngine, nRasterW, nRasterH, dDensity)  &&  pNode->Pixels ())
         {
            PANEL_BUILD panel;
            panel.pbPixels   = pNode->Pixels ();
            panel.dim.nW     = pNode->Width ();
            panel.dim.nH     = pNode->Height ();
            panel.nSerial    = pNode->Serial ();
            panel.qwObjectIx = OBJECTIX_COMPOSE (pObj->m_wClass, pNode->ObjectIx ());
            panel.pNode      = pNode;
            panel.mWorld     = wfChild.mWorld;
            panel.dBoundW    = dBoundW;
            panel.dBoundH    = dBoundH;
            panel.bScale     = PanelProps.bScale;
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
         Light_Build.vPosition = vWorld;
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
            RMAP::MAP::MAP_OBJECT::VEC3   vAim = { wfChild.mWorld.d[0], wfChild.mWorld.d[1], wfChild.mWorld.d[2] };
            double dLen = vAim.Length ();
            if (dLen > 0.0)
               Light_Build.vDirection = vAim * (1.0 / dLen);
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
      if (!bResource_Texture  &&  (pNode->Model_Own ()  ||  !pNode->Resource_Url ().empty ()))
      {
         double dRadius = Model_Radius (pNode);

         MODEL_BUILD Model_Build;
         Model_Build.qwKey    = Node_Key (pNode, 0);
         Model_Build.pNode    = pNode;
         Model_Build.mWorld   = wfChild.mWorld;
         Model_Build.dRadiusM = (dRadius > 0.0) ? dRadius * Mat4_Scale (wfChild.mWorld) : -1.0;
         aModel.push_back (Model_Build);
      }
   }

   if (!bSkipChildren)
   {
      for (int i = 0; i < pNode->Node_Count (); i++)
      {
         NODE* pChild = pNode->Child (i);
         if (pChild)
            TraverseNode (pChild, wfChild, ttNow, dSpread, pEngine, aSphere, aTrail_Build, aGuide, aLight, aBox, aPanel, aModel, aRing, aBound, aFrame, aLabel, dMaxReach, vEyeMetre, dAngularRatio, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, mapExtent);
      }

      // An attachment point spawns a child fabric; traverse it in this node's own
      // accumulated frame so the secondary fabric inherits this node's transform.
      FABRIC* pAttached = pNode->Fabric_Attachment ();

      if (pAttached  &&  pAttached->Node_Root ())
         TraverseNode (pAttached->Node_Root (), wfChild, ttNow, dSpread, pEngine, aSphere, aTrail_Build, aGuide, aLight, aBox, aPanel, aModel, aRing, aBound, aFrame, aLabel, dMaxReach, vEyeMetre, dAngularRatio, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, mapExtent);
   }
}

// How a body looks from the eye: its surface radius over its centre distance (a
// body the eye is inside of counts as 1). Proportional to its apparent size.
static double Root_Apparent (const SPHERE_BUILD& sb, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   return sb.dRadiusM / std::max (Vec3_Distance (sb.vPosition, vEye), sb.dRadiusM);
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
// CELESTIAL BODY RADII -- TWO OBJECTS, TWO BOUNDING SPHERES (DO NOT FORGET):
//   * The BODY object (STAR/PLANET/MOON/DEBRIS) encodes, in its own bounding
//     box (largest Bound.Max semi-axis), the ATMOSPHERE.
//   * Its child SURFACE object (type CELESTIAL_SURFACE) encodes, in ITS own
//     bounding sphere (its Radius()), the SURFACE.
// The atmosphere sphere encloses the surface sphere. These are the same true
// radii the traversal draws (a surface's sphere at its own radius, bounded by
// its body's atmosphere). Both are centred on the body's origin, which is not
// Root's when Root is a surface or a terrestrial object (whose origin can sit
// more than 100 km below the ground), so the view is also given the body's
// centre as an offset from Root (m_vRootBody) and measures from that.
//
// Only a body drawn as a sphere (star/planet/moon/debris) has these radii; a
// satellite or transport, or no body, leaves both 0, which disables the
// surface stop. A body with no surface child (a star, or a body whose surface
// has not streamed in) uses its own radius as its surface.
static void View_Root_Radii (VIEWPORT::VIEW& View, const std::vector<FRAME_BUILD>& aFrameBuild, const FRAME_BUILD* pRoot)
{
   double                      dRootRadius    = 0.0;   // atmosphere (body bounding sphere)
   double                      dSurfaceRadius = 0.0;   // surface (surface-child bounding sphere)
   RMAP::MAP::MAP_OBJECT::VEC3 vBody          = { 0.0, 0.0, 0.0 };
   NODE*                       pBody          = pRoot ? pRoot->pNode : nullptr;

   while (pBody  &&  !Celestial_IsBody (Node_CelestialType (pBody)))
      pBody = pBody->Parent ();

   RMAP::MAP::MAP_OBJECT* pRootObj = pBody ? pBody->Map_Object () : nullptr;

   if (pBody  &&  pBody != pRoot->pNode)
   {
      const FRAME_BUILD* pBody_Frame = Frame_Find (aFrameBuild, Node_Key (pBody, 0));

      if (pBody_Frame)
         vBody = { pBody_Frame->mWorld.d[12] - pRoot->mWorld.d[12], pBody_Frame->mWorld.d[13] - pRoot->mWorld.d[13], pBody_Frame->mWorld.d[14] - pRoot->mWorld.d[14] };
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
         dSurfaceRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pRootObj)->Radius ();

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
                  dSurfaceRadius = static_cast<RMAP::MAP::MAP_OBJECT_CELESTIAL*> (pChildObj)->Radius ();
                  break;
               }
            }
         }

         dRootRadius = std::max (std::max (std::max (Pod.Bound.d3Max[0], Pod.Bound.d3Max[1]), Pod.Bound.d3Max[2]), dSurfaceRadius);
      }
   }

   View.m_vRootBody          = vBody;
   View.m_dRootRadius        = dRootRadius;
   View.m_dRootSurfaceRadius = dSurfaceRadius;
   View.m_dRootDistance      = Vec3_Distance (View.m_vPosition, vBody);
}

// Picks the body the camera rides with (see VIEW) from this frame's root
// candidates (bRoot spheres) when the eye is inside no body (inside one, the
// anchor is the node that says which way is up; see View_Up). pRoot is the
// current root's sphere, or null when the current root was not drawn this
// frame. The anchor is the star, planet or moon that looks largest from the
// eye (Root_Apparent). Inside a planet's system the planet keeps the eye until
// a moon outgrows it, so the camera is not handed from moon to orbiting moon.
// A challenger must look ROOT_HANDOFF times larger than the current root to
// take over, so two bodies of similar apparent size do not trade the eye back
// and forth. Returns pRoot when the root holds. vEye is metres in the walk's
// frame.
static const SPHERE_BUILD* View_Root (const std::vector<SPHERE_BUILD>& aSphereBuild, const SPHERE_BUILD* pRoot, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   const SPHERE_BUILD* pLargest = nullptr;
   double              dLargest = 0.0;
   const SPHERE_BUILD* pAnchor  = pRoot;

   for (const SPHERE_BUILD& sb : aSphereBuild)
   {
      if (sb.bRoot  &&  sb.pAnchor)
      {
         double dApparent = Root_Apparent (sb, vEye);

         if (pLargest == nullptr  ||  dApparent > dLargest)
         {
            pLargest = &sb;
            dLargest = dApparent;
         }
      }
   }

   if (pLargest  &&  pLargest != pRoot  &&  (pRoot == nullptr  ||  dLargest > ROOT_HANDOFF * Root_Apparent (*pRoot, vEye)))
      pAnchor = pLargest;

   return pAnchor;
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

static bool Frame_Inside (const FRAME_BUILD& Frame_Build, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   bool bInside = false;

   if (Frame_Build.ad3Bound[0] > 0.0  &&  Frame_Build.ad3Bound[1] > 0.0  &&  Frame_Build.ad3Bound[2] > 0.0)
   {
      RMAP::MAP::MAP_OBJECT::VEC3 vRel = { vEye.dX - Frame_Build.mWorld.d[12], vEye.dY - Frame_Build.mWorld.d[13], vEye.dZ - Frame_Build.mWorld.d[14] };
      double                      dSum = 0.0;

      for (int i = 0; i < 3; i++)
      {
         double d = Vec3_Dot (vRel, Vec3_Unit (Mat4_Column (Frame_Build.mWorld, i), { 0.0, 0.0, 0.0 })) / Frame_Build.ad3Bound[i];
         dSum += d * d;
      }

      bInside = (dSum <= 1.0);
   }

   return bInside;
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

static UP View_Up (const std::vector<FRAME_BUILD>& aFrameBuild, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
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
      else if (Frame_Inside (Frame_Build, vEye))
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
      const FRAME_BUILD* pTerrestrial = nullptr;
      const FRAME_BUILD* pSurface     = nullptr;
      double             dNearest     = 0.0;

      for (const FRAME_BUILD& Frame_Build : aFrameBuild)
      {
         if (Frame_Build.nType < 0  &&  Node_IsBelow (Frame_Build.pNode, pBody->pNode))
         {
            double dDistance = Vec3_Distance ({ Frame_Build.mWorld.d[12], Frame_Build.mWorld.d[13], Frame_Build.mWorld.d[14] }, vEye);

            if (pTerrestrial == nullptr  ||  dDistance < dNearest)
            {
               pTerrestrial = &Frame_Build;
               dNearest     = dDistance;
            }
         }
         else if (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_SURFACE  &&  Frame_Build.pNode->Parent () == pBody->pNode)
            pSurface = &Frame_Build;
      }

      Up.pRegion = pBody;
      Up.pSource = pTerrestrial ? pTerrestrial : (pSurface ? pSurface : pBody);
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

// The region's name for the host's message.
static std::string Region_Name (const UP& Up)
{
   std::string sName = "open space";

   if (Up.pRegion)
   {
      sName = Up.pRegion->pNode->Name ();

      if (sName.empty ())
         sName = Up.pRegion->pNode->TypeName ();

      if (Up.bBody)
         sName = "the surface of " + sName;
   }

   return sName;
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
static void Labels_Build (const std::vector<LABEL_BUILD>& aLabel_Build, const std::vector<SPHERE_BUILD>& aSphereBuild, const std::vector<FRAME_BUILD>& aFrameBuild, VIEWPORT::COMPOSITOR_STATE& rState, SNEEZE::ENGINE* pEngine, const CAMERA_DATA& Camera, const RMAP::MAP::MAP_OBJECT::VEC3& vEye, const RMAP::MAP::MAP_OBJECT::VEC3& vSubmit, int nW, int nH, double dPixelPerRad, bool bAtmosphere, std::vector<PANEL_DATA>& aPanel_Data, std::vector<CURVE_DATA>& aCurve_Data)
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
      if (Node_IsRegion (Frame_Build.pNode)  &&  (Frame_Build.nType == RMAP::MAP::MAP_OBJECT_CELESTIAL::MAP_OBJECT_TYPE_CELESTIAL_UNIVERSE  ||  Frame_Inside (Frame_Build, vEye)))
         setRegion_Eye.insert (Region_Key (Frame_Build.pNode));
   }

   RMAP::MAP::MAP_OBJECT::VEC3 vForward = Vec3_Unit (Camera.vDirection, { 1.0, 0.0, 0.0 });
   RMAP::MAP::MAP_OBJECT::VEC3 vUp      = Camera_ScreenUp (Camera.vDirection, Camera.vUp);
   RMAP::MAP::MAP_OBJECT::VEC3 vRight   = Vec3_Cross (vForward, vUp);

   std::unique_ptr<DEP::UI_PANEL> pUi_Panel;
   int                            nRaster = 0;

   for (const LABEL_BUILD& Label_Build : aLabel_Build)
   {
      VIEWPORT::COMPOSITOR_STATE::LABEL_CACHE& Label_Cache = rState.m_mapLabel[Label_Build.qwKey];
      Label_Cache.nFrame = rState.m_nFrame;

      // Shown whenever its trail is, so a faint trail rounds up a step.
      double dFade = Label_Build.bFade ? Orbit_Fade (Label_Build.vOrigin, Label_Build.dRatio, Label_Build.dSize_Parent, vEye) : 1.0;
      int    nFade = static_cast<int> (std::ceil (dFade * LABEL_FADE_STEPS - 1.0e-9));

      const NODE* pRegion = Label_Region (Label_Build.pNode);
      if ((pRegion  &&  setRegion_Eye.count (pRegion) == 0)  ||  (Node_IsRegion (Label_Build.pNode)  &&  setRegion_Eye.count (Region_Key (Label_Build.pNode)) > 0))
         nFade = 0;

      RMAP::MAP::MAP_OBJECT::VEC3 vPosition = Label_Build.vPosition;
      double                      dRadius   = 0.0;
      bool                        bEmissive = false;

      auto itSphere = umpSphere.find (Label_Build.pBody);
      if (itSphere != umpSphere.end ())
      {
         vPosition = itSphere->second->vPosition;
         dRadius   = itSphere->second->dRadiusM;
         bEmissive = itSphere->second->bEmissive;
      }

      RMAP::MAP::MAP_OBJECT::VEC3 vTo    = { vPosition.dX - vEye.dX, vPosition.dY - vEye.dY, vPosition.dZ - vEye.dZ };
      double                      dDepth = Vec3_Dot (vTo, vForward);
      double                      dUp    = Vec3_Dot (vTo, vUp);

      if (bEmissive)
         dRadius = std::max (dRadius, vTo.Length () * std::sin (0.5 * STAR_MIN_PX / dPixelPerRad));

      // The disk's top on screen: the upper tangent to the body, taken in the
      // plane through the eye that holds the screen's up.
      double dPlane = std::sqrt (dUp * dUp + dDepth * dDepth);
      double dAngle = (dPlane > dRadius) ? std::atan2 (dUp, dDepth) + std::asin (dRadius / dPlane) : TWO_PI;

      bool bShow = !bAtmosphere  &&  nFade > 0  &&  dDepth > 0.0  &&  dAngle < LABEL_ANGLE_MAX;

      double dTick_X     = 0.0;
      double dTick_Base  = 0.0;
      double dLabel_Base = 0.0;

      if (bShow)
      {
         double dX = 0.5 * nW + dPixelPerRad * Vec3_Dot (vTo, vRight) / dDepth;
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

            RMAP::MAP::MAP_OBJECT::VEC3 vPoint = { vEye.dX + vForward.dX * dDepth + vRight.dX * dRight + vUp.dX * dAbove,
                                                   vEye.dY + vForward.dY * dDepth + vRight.dY * dRight + vUp.dY * dAbove,
                                                   vEye.dZ + vForward.dZ * dDepth + vRight.dZ * dRight + vUp.dZ * dAbove, };
            return Submit_Relative (vSubmit, vPoint);
         };

         double                      dLabel_Left = std::round (dTick_X - 0.5 * Label_Cache.dim.nW);
         RMAP::MAP::MAP_OBJECT::VEC3 vAxisX      = vRight   * (Label_Cache.dim.nW * dMetre);
         RMAP::MAP::MAP_OBJECT::VEC3 vAxisY      = vUp      * (Label_Cache.dim.nH * dMetre);
         RMAP::MAP::MAP_OBJECT::VEC3 vAxisZ      = vForward * -1.0;
         RMAP::MAP::MAP_OBJECT::VEC3 vAnchor     = fnPoint (dLabel_Left + 0.5 * Label_Cache.dim.nW, dLabel_Base + 0.5 * Label_Cache.dim.nH);

         PANEL_DATA Panel_Data;
         Panel_Data.mWorld.f[0]  = static_cast<float> (vAxisX.dX);
         Panel_Data.mWorld.f[1]  = static_cast<float> (vAxisX.dY);
         Panel_Data.mWorld.f[2]  = static_cast<float> (vAxisX.dZ);
         Panel_Data.mWorld.f[3]  = 0.0f;
         Panel_Data.mWorld.f[4]  = static_cast<float> (vAxisY.dX);
         Panel_Data.mWorld.f[5]  = static_cast<float> (vAxisY.dY);
         Panel_Data.mWorld.f[6]  = static_cast<float> (vAxisY.dZ);
         Panel_Data.mWorld.f[7]  = 0.0f;
         Panel_Data.mWorld.f[8]  = static_cast<float> (vAxisZ.dX);
         Panel_Data.mWorld.f[9]  = static_cast<float> (vAxisZ.dY);
         Panel_Data.mWorld.f[10] = static_cast<float> (vAxisZ.dZ);
         Panel_Data.mWorld.f[11] = 0.0f;
         Panel_Data.mWorld.f[12] = static_cast<float> (vAnchor.dX);
         Panel_Data.mWorld.f[13] = static_cast<float> (vAnchor.dY);
         Panel_Data.mWorld.f[14] = static_cast<float> (vAnchor.dZ);
         Panel_Data.mWorld.f[15] = 1.0f;
         Panel_Data.pbPixels     = Label_Cache.aPixel_Fade.data ();
         Panel_Data.dim          = Label_Cache.dim;
         Panel_Data.nSerial      = Label_Cache.nSerial;
         Panel_Data.qwObjectIx   = Label_Build.qwKey;
         Panel_Data.bFilter      = PANEL_PROPERTIES::kLINEAR;
         aPanel_Data.push_back (Panel_Data);

         CURVE_DATA Curve_Data;
         Curve_Data.qwKey    = Label_Build.qwKey;
         Curve_Data.rgbColor = { fLinear, fLinear, fLinear };

         CURVE_POINT Curve_Point;
         Curve_Point.fRadius   = static_cast<float> (0.5 * LABEL_WIDTH_PX * dMetre);
         Curve_Point.vPosition = fnPoint (dTick_X, dTick_Base);
         Curve_Data.aPoints.push_back (Curve_Point);
         Curve_Point.vPosition = fnPoint (dTick_X, dLabel_Base);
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

// The up frame in WORLD axes (see VIEW::m_adFrame): the source's rotation
// (the walk's frame is the world's).
static void Up_Frame (const UP& Up, double adFrame[9])
{
   MAT4 mFrame = Up.pSource ? Mat4_OrientOnly (Up.pSource->mWorld) : Mat4_Identity ();

   Mat4_Basis (mFrame, adFrame);
}

// The eye's height above the nearest surface of any star, planet or moon this
// frame walked, or above the bounding sphere of any celestial node whose
// contents have not streamed in (when the eye is outside it), never more than
// its height above the root's surface; -1 when nothing is measured yet. It sets
// the pace of free-fly travel and the wheel step (see VIEW), so approaching any
// body slows the eye whatever it is anchored to and before the body has even
// loaded, and a change of root leaves the speed alone. vEye is metres in the
// frame the bodies were gathered in.
static double View_Altitude (const std::vector<SPHERE_BUILD>& aSphereBuild, const std::vector<BOUND_BUILD>& aBoundBuild, const VIEWPORT::VIEW& View, const RMAP::MAP::MAP_OBJECT::VEC3& vEye)
{
   double dAltitude = (View.m_dRootDistance >= 0.0) ? std::max (0.0, View.m_dRootDistance - View.m_dRootSurfaceRadius) : -1.0;

   for (const SPHERE_BUILD& sb : aSphereBuild)
   {
      if (sb.bRoot)
      {
         double dHeight = std::max (0.0, Vec3_Distance (sb.vPosition, vEye) - sb.dRadiusM);

         if (dAltitude < 0.0  ||  dHeight < dAltitude)
            dAltitude = dHeight;
      }
   }

   for (const BOUND_BUILD& bb : aBoundBuild)
   {
      double dHeight = Vec3_Distance (bb.vPosition, vEye) - bb.dBoundM;

      if (dHeight > 0.0  &&  (dAltitude < 0.0  ||  dHeight < dAltitude))
         dAltitude = dHeight;
   }

   return dAltitude;
}

// Place the free-fly eye on an absolute pose (true world metres, quaternion
// that turns +X onto the look). The eye is set against the world origin and
// the next frame re-roots it. Roll is discarded.
static void View_Pose_Apply (VIEWPORT::VIEW& View, const std::vector<FRAME_BUILD>& aFrameBuild, NODE* pSomRoot, int64_t ttNow, double dSpread, const VIEWPORT::CAMERA& Pose)
{
   RMAP::MAP::MAP_OBJECT::VEC3 vPosTrue = { Pose.aPosition[0], Pose.aPosition[1], Pose.aPosition[2] };

   View.m_qwRoot    = 0;
   View.m_vRoot     = { 0.0, 0.0, 0.0 };
   View.m_vPosition = Spread_Point (pSomRoot, ttNow, dSpread, vPosTrue);
   View_Root_Radii (View, aFrameBuild, nullptr);

   Mat4_Basis (Mat4_Identity (), View.m_adFrame);
   RMAP::MAP::MAP_OBJECT::QUAT qPose = { Pose.aRotation[0], Pose.aRotation[1], Pose.aRotation[2], Pose.aRotation[3] };
   RMAP::MAP::MAP_OBJECT::VEC3 vT;
   vT.dX = 2.0 * (qPose.dY * 0.0 - qPose.dZ * 0.0);
   vT.dY = 2.0 * (qPose.dZ * 1.0 - qPose.dX * 0.0);
   vT.dZ = 2.0 * (qPose.dX * 0.0 - qPose.dY * 1.0);

   RMAP::MAP::MAP_OBJECT::VEC3 vDir;
   vDir.dX = 1.0 + qPose.dW * vT.dX + (qPose.dY * vT.dZ - qPose.dZ * vT.dY);
   vDir.dY = 0.0 + qPose.dW * vT.dY + (qPose.dZ * vT.dX - qPose.dX * vT.dZ);
   vDir.dZ = 0.0 + qPose.dW * vT.dZ + (qPose.dX * vT.dY - qPose.dY * vT.dX);

   double dLen = vDir.Length ();
   if (dLen > 1e-9) { vDir.dX /= dLen; vDir.dY /= dLen; vDir.dZ /= dLen; }

   View.m_dPhi   = static_cast<float> (std::asin (std::max (-1.0, std::min (1.0, -vDir.dZ))));
   View.m_dTheta = static_cast<float> (std::atan2 (-vDir.dY, -vDir.dX));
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

      if (pHost->FrameSize (nHostW, nHostH))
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

      // Evolve the free-fly camera from this frame's input: drag turns the head,
      // the wheel and keys slide the eye. The fabric's authored pose is applied
      // once at placement. A later guest write marks a new pose active, and that
      // one is applied once below as well, so a panel can still move the camera.
      // A press that landed on a panel stays captured until release, so that
      // gesture drags the control instead of turning the head.
      bool bLook = Input.bMouseLeft  &&  !pViewport->Ray_Captured ();

      View.Update (Input.nMouseDX, Input.nMouseDY, Input.dScrollY, Input.dPointerX, Input.dPointerY, bLook, Input.bMouseRight,
                   Input.bKeyA, Input.bKeyS, Input.bKeyD, Input.bKeyW,
                   Input.bKeySpace, Input.bKeyCtrl, Input.bKeyShift, Input.dMoveScale, dDeltaSeconds);

      // Read the engine config once per frame (GetConfig locks). bMovement gates the
      // TEMPORARY movement diagnostic just below. Read here (not per node) so the
      // lock is taken once.
      SNEEZE::ENGINE::CONFIG Config = {};
      if (pViewport->Engine ())
         pViewport->Engine ()->GetConfig (Config);

      // TEMPORARY movement-speed diagnostic -- logs the live travel speed while a
      // movement input is held, throttled to 4 Hz, so the curve can be tuned by
      // feel. Remove once the movement curve is settled.
      if (View.m_bDiag_Moving && Config.bMovement)
      {
         static std::chrono::steady_clock::time_point s_tpDiag = std::chrono::steady_clock::now ();
         auto tpDiagNow = std::chrono::steady_clock::now ();

         if (std::chrono::duration<double> (tpDiagNow - s_tpDiag).count () >= 0.25)
         {
            s_tpDiag = tpDiagNow;

            char szMove[256];
            std::snprintf (szMove, sizeof (szMove),
               "speed %s km/s, alt-surface %s km, alt-planet %s km, rootdist %s km, scale %s",
               CommaGroup (View.m_dDiag_SpeedMps   / 1000.0, 4).c_str (),
               CommaGroup (View.m_dDiag_AltSurface / 1000.0, 4).c_str (),
               CommaGroup (View.m_dDiag_AltPlanet  / 1000.0, 4).c_str (),
               CommaGroup (View.m_dDiag_RootDist   / 1000.0, 4).c_str (),
               CommaGroup (Input.dMoveScale,                2).c_str ());

            pViewport->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "MOVE", std::string (szMove));
         }
      }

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
         rState.m_mapTrail.clear ();
         rState.m_mapSurface.clear ();

         // The camera's root body belonged to the freed tree.
         View.m_qwRoot = 0;

         // The regions the up came from are gone with the tree.
         rState.m_bUp_Known   = false;
         rState.m_bUp_Settled = false;
         rState.m_pUp_Region  = nullptr;
         rState.m_pUp_Source  = nullptr;
         rState.m_pUp_Pending = nullptr;
         rState.m_pRide_Node  = nullptr;

         if (View.m_bHalted)
         {
            View.m_bHalted = false;
            pHost->OnReorient (false, std::string (), std::string ());
         }
      }

      rState.m_nFrame++;

      // The look basis is built in VIEW::Update (world axes). Far from a terrestrial
      // body it is forward-from-yaw/pitch with up = world +Z; near one it is re-based
      // onto the surface-normal frame. The camera's position is set once the eye is
      // known (see Submit_Origin).
      CAMERA_DATA Camera;
      Camera.vDirection = View.m_vLookForward;
      Camera.vUp        = View.m_vLookUp;

      int nW = pRenderer->GetWidth ();
      int nH = pRenderer->GetHeight ();

#if (1)
      float dBaseFovY = static_cast<float> (DEFAULT_FOVY_DEG * DEG_TO_RAD);
      int   nRefH     = REFERENCE_HEIGHT_PX;
      Camera.fFovY    = 2.0f * std::atan (std::tan (dBaseFovY * 0.5f) * static_cast<float> (nH) / static_cast<float> (nRefH));
#else
      Camera.fFovY    = static_cast<float> (DEFAULT_FOVY_DEG * DEG_TO_RAD);
#endif
      Camera.fAspect  = (nW > 0  &&  nH > 0) ? static_cast<float> (nW) / static_cast<float> (nH) : 1.0f;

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
      std::vector<MESH_BUILD>   aMeshBuild;
      std::vector<RING_BUILD>   aRingBuild;
      std::vector<BOUND_BUILD>  aBoundBuild;
      std::vector<FRAME_BUILD>  aFrameBuild;
      std::vector<LABEL_BUILD>  aLabel_Build;

      // Proximity-driven lazy loading: nodes whose children should stream in, or
      // out, this frame (collected read-only during traversal, drained after it).
      std::vector<std::pair<CONTAINER*, uint64_t>> aExpand;
      std::vector<std::pair<CONTAINER*, uint64_t>> aCollapse;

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

         Mat4_Basis (Mat4_Identity (), View.m_adFrame);

         RMAP::MAP::MAP_OBJECT::VEC3 vFwd = View.Forward ();
         View.m_qwRoot    = 0;
         View.m_vRoot     = { 0.0, 0.0, 0.0 };
         View.m_vPosition = { -vFwd.dX * dDist, -vFwd.dY * dDist, -vFwd.dZ * dDist };
      }

      double dMaxReach = 0.0;

      // Camera position in world metres for the proximity gate: the root's centre
      // as of last frame plus the eye's offset from it. The root is moved to where
      // it stands this frame after traversal; a one-frame lag is
      // harmless for a proximity trigger.
      RMAP::MAP::MAP_OBJECT::VEC3 vEyeMetre = View.m_vRoot + View.m_vPosition;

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

      const bool bPoseReady = !pViewport->Mesh_Notify_Consume ()  &&  !pRenderer->Mesh_Streaming ();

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
         TraverseNode (pSomRoot, rootFrame, ttNow, dSpread, pEngine, aSphereBuild, aTrail_Build, aGuide_Build, aLightBuild, aBoxBuild, aPanelBuild, aModelBuild, aRingBuild, aBoundBuild, aFrameBuild, aLabel_Build, dMaxReach, vEyeMetre, PROXIMITY_LOAD_ANGULAR_RATIO, aExpand, aCollapse, bGuides_Body, bGuides_Orbit, bLabels_Body, rState.m_mapExtent);
      }

      // The eye rides with its root to where that node stands this frame (the
      // view holds it as an offset from the root's origin, see VIEW). Inside a
      // body it also turns with it: when last frame's root was ridden and is
      // still the root, the eye's offset turns by how far the root has turned
      // since (its spin), and the up with it when the root is what gives the
      // up. A root that has streamed out keeps its last origin until another
      // node takes over.
      const FRAME_BUILD* pRoot_Frame = Frame_Find (aFrameBuild, View.m_qwRoot);

      if (pRoot_Frame)
      {
         View.m_vRoot = { pRoot_Frame->mWorld.d[12], pRoot_Frame->mWorld.d[13], pRoot_Frame->mWorld.d[14] };

         if (pRoot_Frame->pNode == rState.m_pRide_Node)
         {
            MAT4 mTurn = Mat4_Multiply (Mat4_OrientOnly (pRoot_Frame->mWorld), Mat4_Inverse (Mat4_FromBasis (rState.m_adRide)));

            View.m_vPosition = Mat4_Dir (mTurn, View.m_vPosition);

            if (!View.m_bHalted  &&  rState.m_pUp_Source == pRoot_Frame->pNode)
               Mat4_Basis (Mat4_Multiply (mTurn, Mat4_FromBasis (View.m_adFrame)), View.m_adFrame);
         }
      }

      RMAP::MAP::MAP_OBJECT::VEC3 vEye = View.m_vRoot + View.m_vPosition;

      // Which way is up here, and that up in world axes (applied at the end of
      // the frame; see "Which way is up" there).
      UP     Up = View_Up (aFrameBuild, vEye);
      double adUp[9];
      Up_Frame (Up, adUp);

      // Pixels per radian at the centre of the view, for the pixel gates and the
      // curve drift measures.
      double dPixelPerRad = static_cast<double> (nH) / (2.0 * std::tan (static_cast<double> (Camera.fFovY) * 0.5));

      RESOURCE_MANAGER* pResource_Manager = pEngine->Resource_Manager ();
      TILESET_FRUSTUM   Frustum;

      Tile_Frustum (vEye, Camera, Frustum);

      // Models draw before the reach is taken, since they extend it.
      for (const MODEL_BUILD& Model_Build : aModelBuild)
         Model_Emit (Model_Build, rState, pResource_Manager, pViewport, vEye, dPixelPerRad, &Frustum, bPoseReady, aMeshBuild, dMaxReach);

      // Collapse/Expand drain after EndFrame. Collapsed meshes are omitted from
      // this frame's submit list so incremental ANARI sync releases their
      // objects (and helium copies Array2D host pixels) before Node_Close frees
      // the CPU buffers. Expanding after collapse avoids opening a child that
      // this frame's collapse is about to close.

      // The scene's reach this frame: what the walk drew, as far as it extends
      // from the walk's origin. It grows and shrinks as proximity streams
      // children in and out, and the far plane follows it. It is kept for a
      // preview re-frame, which runs before next frame's walk.
      double dReach = dMaxReach;
      rState.m_dReach = dReach;

      // Re-root onto this frame's anchor: inside a body, the node that says
      // which way is up there (so the eye rides it); otherwise the body this
      // frame's bodies chose (View_Root). The offset is re-expressed so the eye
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
            const SPHERE_BUILD* pRoot = nullptr;

            for (const SPHERE_BUILD& sb : aSphereBuild)
            {
               if (sb.bRoot  &&  sb.pAnchor  &&  Node_Key (sb.pAnchor, 0) == View.m_qwRoot)
                  pRoot = &sb;
            }

            const SPHERE_BUILD* pChosen = View_Root (aSphereBuild, pRoot, vEye);

            pAnchor = (pChosen  &&  pChosen->pAnchor) ? Frame_Find (aFrameBuild, Node_Key (pChosen->pAnchor, 0)) : pRoot_Frame;
         }

         if (pAnchor  &&  pAnchor != pRoot_Frame)
         {
            View.m_qwRoot    = Node_Key (pAnchor->pNode, 0);
            View.m_vRoot     = { pAnchor->mWorld.d[12], pAnchor->mWorld.d[13], pAnchor->mWorld.d[14] };
            View.m_vPosition = { vEye.dX - View.m_vRoot.dX, vEye.dY - View.m_vRoot.dY, vEye.dZ - View.m_vRoot.dZ };
            pRoot_Frame      = pAnchor;
         }
      }

      // Feed the navigation speed governor and the surface floor: Root's body
      // and the eye's distance from it.
      View_Root_Radii (View, aFrameBuild, pRoot_Frame);
      View.m_dAltitude = View_Altitude (aSphereBuild, aBoundBuild, View, vEye);
      RMAP::MAP::MAP_OBJECT::VEC3 vSubmit = Submit_Origin (rState, vEye, View.m_dAltitude, nullptr);
      Camera.vPosition = Submit_Relative (vSubmit, vEye);

      // TEMPORARY -- log when the camera's anchor (its root body) changes, so
      // re-rooting can be observed while tuning. Remove with the rest of the diag.
      {
         static uint64_t s_qwAnchor_Last = 0;
         if (View.m_qwRoot != s_qwAnchor_Last)
         {
            s_qwAnchor_Last = View.m_qwRoot;

            NODE* pAnchor = pRoot_Frame ? pRoot_Frame->pNode : nullptr;

            if (pAnchor)
            {
               char szAnchor[256];
               std::snprintf (szAnchor, sizeof (szAnchor),
                  "anchored to '%s' (%s/%s, objectIx %llu) | radius %.0f m",
                  pAnchor->Name ().c_str (),
                  pAnchor->ClassName ().c_str (),
                  pAnchor->TypeName ().c_str (),
                  (unsigned long long) pAnchor->ObjectIx (),
                  View.m_dRootRadius);
               pViewport->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "ANCHOR", std::string (szAnchor));
            }
            else
            {
               pViewport->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "ANCHOR", "detached (open space / map origin)");
            }
         }
      }

      // Camera basis in world metres, for the host to turn a screen pixel into
      // a ray that matches this frame.
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vForward = Vec3_Unit (Camera.vDirection, { 1.0, 0.0, 0.0 });
         RMAP::MAP::MAP_OBJECT::VEC3 vUp      = Camera_ScreenUp (Camera.vDirection, Camera.vUp);
         RMAP::MAP::MAP_OBJECT::VEC3 vRight   = Vec3_Unit (Vec3_Cross (vForward, vUp), { 0.0, 1.0, 0.0 });

         pViewport->Pointer_Basis (
            vEye.dX, vEye.dY, vEye.dZ,
            vForward.dX, vForward.dY, vForward.dZ,
            vRight.dX, vRight.dY, vRight.dZ,
            vUp.dX, vUp.dY, vUp.dZ,
            std::tan (static_cast<double> (Camera.fFovY) * 0.5),
            static_cast<double> (Camera.fAspect),
            nW, nH);
      }

      // Clip planes. Render depth is infinite-far reverse-Z in Filament no matter
      // what far is, so far only bounds culling + the shadow cascades -- set it to
      // the camera's reach across the drawn scene (eye distance from the walk's
      // origin plus the scene reach) so everything in view is
      // culled/shadowed and the cascades don't stretch across empty space. Near is
      // a small local floor for maximum reverse-Z precision.
      double dCameraReach = vEye.Length () + dReach;
      double dFarWorld    = std::max (FAR_PLANE_MIN, dCameraReach * 1.2);
      double dNearWorld   = REVERSE_Z_NEAR_M;
      Camera.fNear = static_cast<float> (dNearWorld);
      Camera.fFar  = static_cast<float> (dFarWorld);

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

            RMAP::MAP::MAP_OBJECT::VEC3 vFwd = View.Forward ();
            View.m_qwRoot    = 0;
            View.m_vRoot     = { 0.0, 0.0, 0.0 };
            View.m_vPosition = { -vFwd.dX * dDist, -vFwd.dY * dDist, -vFwd.dZ * dDist };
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

      // DISABLED -- camera-pose capture. Re-enable (uncomment the block below) to
      // dump a paste-ready fabric "Camera" block (true-world Position + Rotation
      // quaternion) while flying: rebuild, fly to the spot, copy the last CAMPOSE
      // line from the log, paste it over the fabric's Camera block. Prints only when
      // the pose changes, throttled to ~5x/sec, so the last line is the resting pose.
      // %.17g is required -- 9 sig figs drops ~1e13 m off an astronomical-scale X.
      /*
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vEyeTrue_Log = View.m_vRoot + View.m_vPosition;

         // Inverse of the load-time pose seed: q = Rz(theta+pi) * Ry(phi), so
         // q applied to identity-forward (+X) reproduces the look direction and
         // the engine re-extracts the same theta/phi. Theta and phi here are
         // the look's in world axes, not the view's (which are in its up frame).
         RMAP::MAP::MAP_OBJECT::VEC3 vLook_Log = View.Forward ();
         const double dPi_Log     = 3.14159265358979323846;
         double       dHalfYaw    = (std::atan2 (-vLook_Log.dY, -vLook_Log.dX) + dPi_Log) * 0.5;
         double       dHalfPitch  = std::asin (std::max (-1.0, std::min (1.0, -vLook_Log.dZ))) * 0.5;
         double       dSinY       = std::sin (dHalfYaw),   dCosY = std::cos (dHalfYaw);
         double       dSinP_Log   = std::sin (dHalfPitch), dCosP_Log = std::cos (dHalfPitch);
         double       dQX         = -dSinY * dSinP_Log;
         double       dQY         =  dCosY * dSinP_Log;
         double       dQZ         =  dSinY * dCosP_Log;
         double       dQW         =  dCosY * dCosP_Log;

         static double                           s_dLogX = 1e300, s_dLogY = 0.0, s_dLogZ = 0.0, s_dLogT = 0.0, s_dLogP = 0.0;
         static std::chrono::steady_clock::time_point s_tpLog;
         auto                                    tpLog_Now = std::chrono::steady_clock::now ();
         bool bMoved = std::abs (vEyeTrue_Log.dX - s_dLogX) > 1.0
                    ||  std::abs (vEyeTrue_Log.dY - s_dLogY) > 1.0
                    ||  std::abs (vEyeTrue_Log.dZ - s_dLogZ) > 1.0
                    ||  std::abs ((double) View.m_dTheta - s_dLogT) > 1e-4
                    ||  std::abs ((double) View.m_dPhi   - s_dLogP) > 1e-4;
         bool bDue   = std::chrono::duration<double> (tpLog_Now - s_tpLog).count () >= 0.2;
         if (bMoved  &&  bDue)
         {
            s_dLogX = vEyeTrue_Log.dX; s_dLogY = vEyeTrue_Log.dY; s_dLogZ = vEyeTrue_Log.dZ;
            s_dLogT = View.m_dTheta;   s_dLogP = View.m_dPhi;
            s_tpLog = tpLog_Now;

            char szPose_Log[512];
            std::snprintf (szPose_Log, sizeof (szPose_Log),
               "\"Camera\":\n{\n   \"Position\": [%.17g, %.17g, %.17g],\n   \"Rotation\": [%.17g, %.17g, %.17g, %.17g]\n}",
               vEyeTrue_Log.dX, vEyeTrue_Log.dY, vEyeTrue_Log.dZ, dQX, dQY, dQZ, dQW);
            pViewport->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "CAMPOSE", std::string (szPose_Log));
         }
      }
      */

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

         double dEye        = Vec3_Distance (sb.vPosition, vEye);
         double dRadius     = sb.dRadiusM;
         double dHysteresis = Surface_Cache.bSphere ? PIXEL_GATE_HYSTERESIS : 1.0;

         if (sb.bEmissive)
         {
            dRadius               = std::max (dRadius, dEye * std::sin (0.5 * STAR_MIN_PX / dPixelPerRad));
            Surface_Cache.bSphere = true;
         }
         else
            Surface_Cache.bSphere = Sphere_Pixels (dRadius, dEye, dPixelPerRad) >= SPHERE_MIN_PX * dHysteresis;

         // No placeholders: a body is drawn only once its resource has arrived.
         // A star is the one exception, because its colour comes from its
         // temperature, not from a resource.
         const uint8_t* pTex       = nullptr;
         DIM2           dimTexture = { 0, 0 };

         if (Surface_Cache.bSphere)
            pTex = Resource_Texture (rState, pResource_Manager, sb.qwKey, sb.pNode, dimTexture);

         if (Surface_Cache.bSphere  &&  (pTex  ||  sb.bEmissive))
         {
            SPHERE_DATA Sphere_Data;
            Sphere_Data.qwKey           = sb.qwKey;
            Sphere_Data.vPosition       = Submit_Relative (vSubmit, sb.vPosition);
            Sphere_Data.fRadius         = static_cast<float> (dRadius);
            Sphere_Data.bEmissive       = sb.bEmissive;
            Sphere_Data.rgbColor        = sb.rgbColor;
            Sphere_Data.pbTexturePixels = pTex;
            Sphere_Data.dimTexture      = dimTexture;

            // Narrow the body's render-frame rotation to float for the renderer's
            // instance transform.
            for (int i = 0; i < 16; i++)
               Sphere_Data.mOrient.f[i] = static_cast<float> (sb.mOrient.d[i]);

            aSphere_Data.push_back (Sphere_Data);
         }
      }

      std::vector<CURVE_DATA> aCurve_Data;
      aCurve_Data.reserve (aTrail_Build.size ());

      Trails_Build (aTrail_Build, rState, ttNow, vEye, vSubmit, dPixelPerRad, dTrailLength, bAtmosphere, aCurve_Data);

      // A body's guides are drawn once its drawn diameter passes GUIDE_MIN_PX, a
      // system's once its line's length does, an orbit's once its major axis's does and its trail's fade (Orbit_Fade) is
      // above 0, and are re-emitted as last built until they have visibly
      // drifted; an orbit's are dimmed by the same fade as its trail. The cache
      // holds them in metres in the walk's frame; each emit places them
      // relative to the camera. One orbit's guides are drawn at a time.
      Guides_Orbit_Nearest (aGuide_Build, vEye);

      for (const GUIDE_BUILD& Guide_Build : aGuide_Build)
      {
         VIEWPORT::COMPOSITOR_STATE::SURFACE_CACHE& Surface_Cache = rState.m_mapSurface[Guide_Build.qwKey];
         Surface_Cache.nFrame = rState.m_nFrame;

         RMAP::MAP::MAP_OBJECT::VEC3 vCenter = Guide_Build.vCenter;
         double                      dRadius = Guide_Build.dRadiusM;
         double                      dReach  = Guide_Reach (Guide_Build);
         double                      dEye    = Vec3_Distance (vCenter, vEye);
         double                      dFade   = Guide_Build.bOrbit ? Orbit_Fade (vCenter, Guide_Build.dRatio, Guide_Build.dSize_Parent, vEye) : 1.0;

         double dMinPx = GUIDE_MIN_PX * (Surface_Cache.bGuide ? PIXEL_GATE_HYSTERESIS : 1.0);
         Surface_Cache.bGuide = !bAtmosphere  &&  dFade > 0.0  &&  Sphere_Pixels (dRadius, dEye, dPixelPerRad) >= dMinPx;

         if (Surface_Cache.bGuide)
         {
            double adAxis[12];
            Guide_Axes (Guide_Build, adAxis);

            double dNear       = Guide_Near (Guide_Build, vEye, dReach);
            double dScreenFrac = 0.5 * GUIDE_WIDTH_PX / dPixelPerRad;

            if (Guide_Error (Surface_Cache, vCenter, adAxis, dReach, vEye, dNear, dScreenFrac, dPixelPerRad) >= GUIDE_ERROR_PX)
            {
               Surface_Cache.aGuide.clear ();
               Guides_Build (Guide_Build, vEye, dScreenFrac, Surface_Cache.aGuide);

               Surface_Cache.vCenter = vCenter;
               Surface_Cache.dReach  = dReach;
               Surface_Cache.vEye    = vEye;
               Surface_Cache.dNear   = dNear;
               std::memcpy (Surface_Cache.adAxis, adAxis, sizeof (adAxis));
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
                  Curve_Point.vPosition = Submit_Relative (vSubmit, Point.vPosition);
                  Curve_Point.fRadius   = Point.fRadius;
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

         RMAP::MAP::MAP_OBJECT::VEC3 vCenter = { Ring_Build.mWorld.d[12], Ring_Build.mWorld.d[13], Ring_Build.mWorld.d[14] };
         double dScale = Mat4_Scale (Ring_Build.mWorld);
         double dMinPx = SPHERE_MIN_PX * (rState.m_mapHold.count (Ring_Build.qwKey) ? PIXEL_GATE_HYSTERESIS : 1.0);

         const uint8_t* pTex       = nullptr;
         DIM2           dimTexture = { 0, 0 };

         if (Sphere_Pixels (Ring_Build.dOuter * dScale, Vec3_Distance (vCenter, vEye), dPixelPerRad) >= dMinPx)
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
            mb.mWorld          = Mat4_Multiply (Ring_Build.mWorld, Mat4_FromTRS ({ 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0, 1.0 }, { Ring_Build.dOuter, Ring_Build.dOuter, Ring_Build.dOuter }));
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
            Light_Data.vPosition = Submit_Relative (vSubmit, Light_Build.vPosition);
         else
            Light_Data.vPosition = Light_Build.vPosition;

         Light_Data.vDirection  = Light_Build.vDirection;
         Light_Data.rgbColor    = Light_Build.rgbColor;

         if (Light_Build.bStar)
         {
            // The camera's distance from the star sets the light (see
            // STAR_GAIN): bodies near the camera, the only ones big enough to
            // see, are lit at E0 * (STAR_REF_AU / distance)^STAR_FALLOFF. The
            // distance changes smoothly, so the light never jumps.
            double dCam = std::min (std::max (Vec3_Distance (vEye, Light_Build.vPosition), 1.0), STAR_REF_MAX);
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
            double dCamLight = Vec3_Distance (vEye, Light_Build.vPosition);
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
         RMAP::MAP::MAP_OBJECT::VEC3 vC  = { bb.mWorld.d[12], bb.mWorld.d[13], bb.mWorld.d[14] };
         RMAP::MAP::MAP_OBJECT::VEC3 vCp = Submit_Relative (vSubmit, vC);

         BOX_DATA Box_Data;
         for (int j = 0; j < 12; j++)
            Box_Data.mWorld.f[j] = static_cast<float> (bb.mWorld.d[j]);
         Box_Data.mWorld.f[12] = static_cast<float> (vCp.dX);
         Box_Data.mWorld.f[13] = static_cast<float> (vCp.dY);
         Box_Data.mWorld.f[14] = static_cast<float> (vCp.dZ);
         Box_Data.mWorld.f[15] = static_cast<float> (bb.mWorld.d[15]);
         Box_Data.rgbColor = bb.rgbColor;
         aBox_Data.push_back (Box_Data);
      }

      // Panel placement in the 1:1 metre frame. FOV mode (the default) keeps a
      // constant fraction of the drawn scene: height is PANEL_FOV_HEIGHT times
      // this frame's reach. Node-scale mode uses Bound.xy metres times the node's
      // accumulated scale. Billboard 0 aims at the eye with world up; 1 aims at
      // the eye and rolls to the camera's screen up; 2 keeps the node's rotation.
      // The anchor is then placed submit-relative with the rest of the scene.
      RMAP::MAP::MAP_OBJECT::VEC3 vScreenUp = Camera_ScreenUp (Camera.vDirection, Camera.vUp);

      std::vector<PANEL_DATA> aPanel_Data;
      aPanel_Data.reserve (aPanelBuild.size ());

      // The host's ray is world metres. Quads are placed submit-relative, so
      // move the ray origin into that frame too; its direction is kept.
      bool bRay = Input.bRay;
      RMAP::MAP::MAP_OBJECT::VEC3 vRayO = { 0.0, 0.0, 0.0 };
      RMAP::MAP::MAP_OBJECT::VEC3 vRayD = { 0.0, 0.0, 0.0 };
      NODE*    pHit    = nullptr;
      uint64_t qwHit   = 0;
      int      nHitX   = 0;
      int      nHitY   = 0;
      double   dHitK   = 0.0;
      bool     bHaveHit = false;

      if (bRay)
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vDir = { Input.aRayDirection[0], Input.aRayDirection[1], Input.aRayDirection[2] };

         if (vDir.Length () > 1.0e-12)
         {
            RMAP::MAP::MAP_OBJECT::VEC3 vOrigin = { Input.aRayOrigin[0], Input.aRayOrigin[1], Input.aRayOrigin[2] };
            vRayO = Submit_Relative (vSubmit, vOrigin);
            vRayD = Vec3_Unit (vDir, { 0.0, 0.0, 0.0 });
         }
         else
            bRay = false;
      }

      for (const auto& pb : aPanelBuild)
      {
         RMAP::MAP::MAP_OBJECT::VEC3 vWorldAnchor = { pb.mWorld.d[12], pb.mWorld.d[13], pb.mWorld.d[14] };
         RMAP::MAP::MAP_OBJECT::VEC3 vAnchor = Submit_Relative (vSubmit, vWorldAnchor);

         RMAP::MAP::MAP_OBJECT::VEC3 vAxisX;
         RMAP::MAP::MAP_OBJECT::VEC3 vAxisY;
         RMAP::MAP::MAP_OBJECT::VEC3 vAxisZ;
         Panel_Axes (pb.bScale, pb.bBillboard, pb.mWorld, pb.dBoundW, pb.dBoundH, PANEL_FOV_HEIGHT * dReach, vWorldAnchor, vEye, vScreenUp, vAxisX, vAxisY, vAxisZ);
         if (bRay  &&  pb.pNode  &&  pb.dim.nW > 0  &&  pb.dim.nH > 0)
         {
            double dK = 0.0;
            double dS = 0.0;
            double dT = 0.0;

            if (Ray_Quad (vRayO, vRayD, vAnchor, vAxisX, vAxisY, dK, dS, dT)  &&  (!bHaveHit  ||  dK < dHitK))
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

         PANEL_DATA Panel_Data;
         Panel_Data.mWorld.f[0]  = static_cast<float> (vAxisX.dX);
         Panel_Data.mWorld.f[1]  = static_cast<float> (vAxisX.dY);
         Panel_Data.mWorld.f[2]  = static_cast<float> (vAxisX.dZ);
         Panel_Data.mWorld.f[3]  = 0.0f;
         Panel_Data.mWorld.f[4]  = static_cast<float> (vAxisY.dX);
         Panel_Data.mWorld.f[5]  = static_cast<float> (vAxisY.dY);
         Panel_Data.mWorld.f[6]  = static_cast<float> (vAxisY.dZ);
         Panel_Data.mWorld.f[7]  = 0.0f;
         Panel_Data.mWorld.f[8]  = static_cast<float> (vAxisZ.dX);
         Panel_Data.mWorld.f[9]  = static_cast<float> (vAxisZ.dY);
         Panel_Data.mWorld.f[10] = static_cast<float> (vAxisZ.dZ);
         Panel_Data.mWorld.f[11] = 0.0f;
         Panel_Data.mWorld.f[12] = static_cast<float> (vAnchor.dX);
         Panel_Data.mWorld.f[13] = static_cast<float> (vAnchor.dY);
         Panel_Data.mWorld.f[14] = static_cast<float> (vAnchor.dZ);
         Panel_Data.mWorld.f[15] = 1.0f;

         Panel_Data.pbPixels = pb.pbPixels;
         Panel_Data.dim.nW = pb.dim.nW;
         Panel_Data.dim.nH = pb.dim.nH;
         Panel_Data.nSerial = pb.nSerial;
         Panel_Data.qwObjectIx = pb.qwObjectIx;
         Panel_Data.bFilter = pb.bFilter;
         aPanel_Data.push_back (Panel_Data);
      }

      // Body labels join the submitted panels and curves, but not aPanelBuild,
      // so a ray never stops on one.
      Labels_Build (aLabel_Build, aSphereBuild, aFrameBuild, rState, pEngine, Camera, vEye, vSubmit, nW, nH, dPixelPerRad, bAtmosphere, aPanel_Data, aCurve_Data);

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

         RMAP::MAP::MAP_OBJECT::VEC3 vC  = { mb.mWorld.d[12], mb.mWorld.d[13], mb.mWorld.d[14] };
         RMAP::MAP::MAP_OBJECT::VEC3 vCp = Submit_Relative (vSubmit, vC);

         for (int j = 0; j < 12; j++)
            mesh.mWorld.f[j] = static_cast<float> (mb.mWorld.d[j]);
         mesh.mWorld.f[12] = static_cast<float> (vCp.dX);
         mesh.mWorld.f[13] = static_cast<float> (vCp.dY);
         mesh.mWorld.f[14] = static_cast<float> (vCp.dZ);
         mesh.mWorld.f[15] = static_cast<float> (mb.mWorld.d[15]);

         aMesh_Data.push_back (mesh);
      }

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
      if (pScene  &&  pScene->Background_Consume (rgbaBackground))
         pRenderer->SetBackground (rgbaBackground.fR, rgbaBackground.fG, rgbaBackground.fB, rgbaBackground.fA);

      double dLoadElapsed = 0.0;
      if (pFabric_Root)
         dLoadElapsed = static_cast<double> (DEP::Performance_Now (pFabric_Root->Performance_Origin_Steady ())) / 10000000.0;
      pRenderer->LoadElapsed (dLoadElapsed);

      pRenderer->BeginFrame ();
      pRenderer->SubmitSpheres (aSphere_Data);
      pRenderer->SubmitCurves (aCurve_Data);
      pRenderer->SubmitBoxes (aBox_Data);
      pRenderer->SubmitPanels (aPanel_Data);
      pRenderer->SubmitMeshes (aMesh_Data);
      pRenderer->EndFrame ();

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

      // A tile still loading that the selection no longer wants is let go at
      // once (its load is dropped); a loaded one is kept a while, so turning
      // or stepping back draws it without opening the file again.
      std::chrono::steady_clock::time_point tpTile_Now = std::chrono::steady_clock::now ();

      for (auto itNode = rState.m_mapHold_Tile.begin (); itNode != rState.m_mapHold_Tile.end ();)
      {
         for (auto it = itNode->second.begin (); it != itNode->second.end ();)
         {
            VIEWPORT::COMPOSITOR_STATE::TILE_HOLD& Tile = it->second;

            if (Tile.Hold.nFrame != rState.m_nFrame  &&  (Tile.Hold.pResource == nullptr  ||  tpTile_Now - Tile.tpAsked >= std::chrono::seconds (TILESET_HOLD_KEEP_SEC)))
            {
               pResource_Manager->Release (Tile.Hold);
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

      // Which way is up (see View_Up). Crossing into a region whose up differs
      // -- a body's bound, a star system's or a galaxy's, either way, even
      // straight back -- halts the view: the wheel and keys do nothing and the
      // host tells the user their orientation will change. Until they click
      // (VIEWPORT::Reorient) the old up stays; on the click the camera turns by
      // the shortest arc from the old up to the new, so the look keeps its
      // angle to up. Within one region a new source (the nearest terrestrial
      // object changed) snaps up at once, tilting the look with the ground in
      // the same way. A placement takes whatever up it lands in, and so does
      // any change before the user first moves, with the look kept where it
      // was: that is the scene streaming in, not a crossing.
      {
         const NODE* pRegion   = Up.pRegion ? Region_Key (Up.pRegion->pNode) : nullptr;
         const NODE* pSource   = Up.pSource ? Up.pSource->pNode : nullptr;
         bool        bAccept   = pViewport->Reorient_Consume ()  &&  View.m_bHalted;
         bool        bMove     = Input.bKeyA  ||  Input.bKeyS  ||  Input.bKeyD  ||  Input.bKeyW  ||  Input.bKeySpace  ||  Input.bKeyCtrl  ||  Input.dScrollY != 0.0f;

         if (bMove  &&  !View.m_bHalted)
            rState.m_bUp_Settled = true;

         if (bPlaced)
         {
            rState.m_bUp_Known   = false;
            rState.m_bUp_Settled = false;

            if (View.m_bHalted)
            {
               View.m_bHalted = false;
               pHost->OnReorient (false, std::string (), std::string ());
            }
         }
         else if (!rState.m_bUp_Known  ||  bAccept  ||  (pRegion != rState.m_pUp_Region  &&  !rState.m_bUp_Settled))
         {
            View.Frame (adUp, !bAccept);
            View.m_bHalted        = false;
            rState.m_bUp_Known    = true;
            rState.m_pUp_Region   = pRegion;
            rState.m_pUp_Source   = pSource;
            rState.m_pUp_Pending  = nullptr;
            rState.m_sUp_Region   = Region_Name (Up);
         }
         else if (pRegion == rState.m_pUp_Region)
         {
            if (View.m_bHalted)
            {
               View.m_bHalted       = false;
               rState.m_pUp_Pending = nullptr;
               pHost->OnReorient (false, std::string (), std::string ());
            }

            if (pSource != rState.m_pUp_Source)
            {
               View.Frame (adUp, false);
               rState.m_pUp_Source = pSource;
            }
            else
            {
               for (int i = 0; i < 9; i++)
                  View.m_adFrame[i] = adUp[i];
            }
         }
         else if (!View.m_bHalted  ||  pRegion != rState.m_pUp_Pending)
         {
            View.m_bHalted       = true;
            rState.m_pUp_Pending = pRegion;
            pHost->OnReorient (true, rState.m_sUp_Region, Region_Name (Up));
         }
      }

      // Inside a body the eye rides its root (see the walk above): record the
      // root's rotation now, so the next frame can measure how far it has
      // turned.
      rState.m_pRide_Node = (Up.bBody  &&  !bPlaced  &&  pRoot_Frame) ? pRoot_Frame->pNode : nullptr;

      if (rState.m_pRide_Node)
         Mat4_Basis (Mat4_OrientOnly (pRoot_Frame->mWorld), rState.m_adRide);

      if (pContext_Live)
         pContext_Live->Live_Unlock ();

      // The guest may close and reopen the panel. That takes the live lock,
      // so it runs only after this frame has released it.
      for (const PANEL_CLICK& Click : aClick)
      {
         if (Click.pContainer)
            Click.pContainer->Pointer_Notify (Click.twFabricIx, Click.sId);
      }

      for (auto& Collapse : aCollapse)
      {
         if (Collapse.first)
            Collapse.first->Node_Collapse (Collapse.second);
      }

      for (auto& Expand : aExpand)
      {
         if (Expand.first)
            Expand.first->Node_Expand (Expand.second);
      }

      pViewport->Accumulate (VIEWPORT::kACCUMULATE_SUBMIT, pRenderer->GetLastSubmitSeconds ());
      pViewport->Accumulate (VIEWPORT::kACCUMULATE_RENDER, pRenderer->GetLastRenderSeconds ());

      // Native-swapchain Halogen no longer flushAndWait (that hung the
      // compositor after a large glTF upload / GPU TDR). Filament's frame
      // skipper then makes beginFrame return immediately while the GPU is
      // busy, and this job would spin at tens of thousands of FPS - the FPS
      // log shows 0.0 ms and a nonsense frame count. Cap to 60 Hz so camera
      // dt and the trace line stay meaningful. When beginFrame does present,
      // FIFO vsync still applies on top of this floor.
      auto   tpLoopEnd  = std::chrono::steady_clock::now ();
      double dElapsed   = std::chrono::duration<double> (tpLoopEnd - tpLoopStart).count ();
      double dFrameMin  = 1.0 / 60.0;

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
