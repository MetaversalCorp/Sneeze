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

#include "RmcObject.h"
#include "CameraFrame.h"
#include "context/viewport/Viewport.h"

using namespace SNEEZE;
using namespace ECLIPS3;

// Default brightness for an authored "Directional" that omits fBrightness.
#define SCENE_DEFAULT_BRIGHTNESS 0.5f

// Default ambient intensity, on the viewport's [AMBIENT_MIN, AMBIENT_MAX] scale:
// used when an authored "Ambient" omits fBrightness, and for the whole-scene
// fallback when a fabric authors no global light at all (so a scene is never
// dark by accident).
#define SCENE_DEFAULT_AMBIENT 1.0f

// Default zoom, on the viewport's [ZOOM_MIN, ZOOM_MAX] scale: about 60 degrees
// across 1080 pixels at a display scale of 1.
#define SCENE_DEFAULT_ZOOM 0.35f

// Defaults for the "Celestial" presentation values a fabric omits.
#define SCENE_DEFAULT_SPREAD       1.0f
#define SCENE_DEFAULT_TIMESCALE    1.0f
#define SCENE_DEFAULT_TRAILLENGTH  (1.0f / 3.0f)

// Default colour ("RRGGBB" hex) for a scene-global light whose "rgbColor" is
// omitted -- neutral white, so an unlit-colour light does not tint the scene.
#define SCENE_DEFAULT_LIGHT_COLOR "FFFFFF"

// JSON keys for the primary fabric's "Primary" presentation block. Keys that
// share a spelling across sub-objects (dq4Rotation, fBrightness, rgbColor) are kept
// as separate constants per context, so each can change independently later.
#define PRIMARY_KEY_BLOCK                            "Primary"
#define PRIMARY_KEY_CAMERA                           "Camera"
#define PRIMARY_KEY_CAMERA_POSITION                  "dp3Position"
#define PRIMARY_KEY_CAMERA_ROTATION                  "dq4Rotation"
#define PRIMARY_KEY_CAMERA_ZOOM                      "fZoom"
#define PRIMARY_KEY_BACKGROUND                       "rgbBackground"
#define PRIMARY_KEY_AMBIENT                          "Ambient"
#define PRIMARY_KEY_AMBIENT_BRIGHTNESS               "fBrightness"
#define PRIMARY_KEY_AMBIENT_COLOR                    "rgbColor"
#define PRIMARY_KEY_DIRECTIONAL                      "Directional"
#define PRIMARY_KEY_DIRECTIONAL_BRIGHTNESS           "fBrightness"
#define PRIMARY_KEY_DIRECTIONAL_COLOR                "rgbColor"
#define PRIMARY_KEY_DIRECTIONAL_ROTATION             "dq4Rotation"
#define PRIMARY_KEY_CELESTIAL                        "Celestial"
#define PRIMARY_KEY_CELESTIAL_SPREAD                 "fSpread"
#define PRIMARY_KEY_CELESTIAL_TIMESCALE              "fTimeScale"
#define PRIMARY_KEY_CELESTIAL_TRAILLENGTH            "fTrailLength"
#define PRIMARY_KEY_CELESTIAL_TTNOW                  "ttNow"
#define PRIMARY_KEY_CELESTIAL_SNOW                   "sNow"

// The "fabric couldn't load" error page: a single panel node injected via
// Branch_Add when a PRIMARY fabric fails to fetch/parse/open. The node JSON
// keys mirror the SOM node schema (kept as their own constants per the
// per-context key convention); the page is sized in metres (Bound.yz),
// viewed from ERROR_PAGE_DISTANCE metres, and carries a constant RML document.
#define ERROR_KEY_TYPE          "sType"
#define ERROR_KEY_NAME          "wsName"
#define ERROR_KEY_BOUND         "dd3Bound"

#define ERROR_PAGE_TYPE         "panel"
#define ERROR_PAGE_NAME         "Error"
#define ERROR_PAGE_WIDTH        1.6
#define ERROR_PAGE_HEIGHT       0.9
#define ERROR_PAGE_DISTANCE     1.6
#define ERROR_PAGE_BG_R         0.06f
#define ERROR_PAGE_BG_G         0.07f
#define ERROR_PAGE_BG_B         0.09f

#define ERROR_PAGE_DOCUMENT \
   "<rml>" \
   "<head><style>" \
   "body { display: block; width: 100%; height: 100%; font-family: Inter; color: #e9eef6; }" \
   "#card {" \
   "   display: block; position: absolute; left: 8%; top: 8%; width: 84%; height: 84%;" \
   "   box-sizing: border-box;" \
   "   padding: 36px 36px;" \
   "   overflow: hidden;" \
   "   background-color: rgba(20, 22, 28, 232);" \
   "   border-width: 1px; border-color: rgba(255, 120, 120, 60);" \
   "   border-radius: 18px;" \
   "}" \
   ".title { display: block; font-size: 26px; font-weight: 600; color: #ff8a8a; margin: 0 0 18px 0; }" \
   ".body  { display: block; font-size: 16px; color: #c4ccd8; }" \
   "</style></head>" \
   "<body>" \
   "<div id='card'>" \
   "<span class='title'>This fabric couldn't load</span>" \
   "<span class='body'>The metaverse browser was unable to load this location. It may be offline, moved, or not a valid fabric.</span>" \
   "</div>" \
   "</body>" \
   "</rml>"

// Parses an "RRGGBB" hex colour (optionally 0x- or #-prefixed) into an RGB
// triple in [0,1]. Malformed input yields black.
static void HexColor (const std::string& sHex, RGB& rgb)
{
   std::string sBody = sHex;

   if (sBody.rfind ("0x", 0) == 0  ||  sBody.rfind ("0X", 0) == 0)
      sBody = sBody.substr (2);
   else if (!sBody.empty ()  &&  sBody[0] == '#')
      sBody = sBody.substr (1);

   uint32_t nColor = static_cast<uint32_t> (strtoul (sBody.c_str (), nullptr, 16));

   rgb.fR = ((nColor >> 16) & 0xFF) / 255.0f;
   rgb.fG = ((nColor >>  8) & 0xFF) / 255.0f;
   rgb.fB = ( nColor        & 0xFF) / 255.0f;
}

// The world-space direction an object faces at rotation q: the identity forward
// (+X, per the Z-up identity contract) rotated by q -- i.e. column 0 of q's
// rotation matrix. A directional light is aimed exactly like a spot node, so its
// travel vector is derived from an authored quaternion the same way.
static DVECTOR3 ForwardFromQuat (const DQUAT4& dq4Rotation)
{
   DVECTOR3 dv3Forward;

   dv3Forward.dX = 1.0 - 2.0 * (dq4Rotation.dY * dq4Rotation.dY + dq4Rotation.dZ * dq4Rotation.dZ);
   dv3Forward.dY =       2.0 * (dq4Rotation.dX * dq4Rotation.dY + dq4Rotation.dW * dq4Rotation.dZ);
   dv3Forward.dZ =       2.0 * (dq4Rotation.dX * dq4Rotation.dZ - dq4Rotation.dW * dq4Rotation.dY);

   return dv3Forward;
}

// ---------------------------------------------------------------------------
// MSF_FETCH - file-local helper that handles the async MSF file fetch.
// Delegates to SCENE::Impl's callback methods.
// ---------------------------------------------------------------------------

class MSF_FETCH : public IFILE
{
public:
   MSF_FETCH (SCENE* pScene, NODE* pNode_Attach) :
      m_bCancel      (false),
      m_pScene       (pScene),
      m_pNode_Attach (pNode_Attach),
      m_pFile        (nullptr)
   {
   }

   bool Initialize (CONTAINER* pContainer, const std::string& sUrl)
   {
      m_pFile = pContainer->Cache ()->File_Open (sUrl, this);

      return (m_pFile != nullptr);
   }

   ~MSF_FETCH ()
   {
      if (m_pFile)
      {
         m_pFile->Close ();
         m_pFile = nullptr;
      }
   }

   void OnFileReady  (SNEEZE::FILE* pFile) override;
   void OnFileFailed (SNEEZE::FILE* pFile) override;

   void Release ()
   {
      if (m_pFile)
      {
         m_pFile->Close ();
         m_pFile = nullptr;
      }
   }

   std::atomic<bool> m_bCancel;
   SCENE*            m_pScene;
   NODE*             m_pNode_Attach;
   SNEEZE::FILE*     m_pFile;
};

// ---------------------------------------------------------------------------
// SCENE::Impl
// ---------------------------------------------------------------------------

class SCENE::Impl
{
public:
   // The tab's presentation values the primary fabric authors, each with a
   // flag telling whether it does, the clock's start time when it gives one,
   // and the two scene lights as its load resolved them.
   struct PRESENTATION
   {
      bool        bAmbient     = false;
      float       fAmbient     = 0.0f;
      bool        bZoom        = false;
      float       fZoom        = 0.0f;
      bool        bSpread      = false;
      float       fSpread      = 0.0f;
      bool        bTimeScale   = false;
      float       fTimeScale   = 0.0f;
      bool        bTrailLength = false;
      float       fTrailLength = 0.0f;
      bool        bNow         = false;
      int64_t     ttNow        = 0;
      SCENE_LIGHT Scene_Light_Ambient;        // its intensity is the viewport's ambient
      SCENE_LIGHT Scene_Light_Directional;
   };

   Impl (SCENE* pScene, CONTEXT* pContext) :
      m_pScene            (pScene),
      m_pContext          (pContext),
      m_pFabric_Root      (nullptr),
      m_pNode_Primary     (nullptr),
      m_twFabricIx_Next   (0),
      m_rgbaBackground    ({ 0.0f, 0.0f, 0.0f, 1.0f }),
      m_bBackdrop_Changed (false),
      m_bFrame_Request    (false)
   {
   }

   bool Initialize (const std::string& sUrl)
   {
      return Fabric_Root_Create (sUrl);
   }

   ~Impl ()
   {
      Fabric_Root_Destroy ();
   }

// -----------------------------------------------------------------------
// Root fabric lifecycle
// -----------------------------------------------------------------------

   bool Fabric_Root_Create (const std::string& sUrl)
   {
      bool bResult = false;

      uint64_t twObjectIx;

      // Each fresh load starts from the default backdrop -- black; the primary
      // fabric overrides it afterwards.
      Background ({ 0.0f, 0.0f, 0.0f, 1.0f });

      if ((m_pFabric_Root = Fabric_Open (nullptr, nullptr, sUrl)) != nullptr)
      {
         CONTAINER* pContainer = m_pFabric_Root->Container ();
         RMAP::MAP::MAP_OBJECT_POD Pod = {};
         RMAP::MAP::MAP_OBJECT* pMap_Object = RMAP::MAP::MAP_OBJECT::Create (RMAP::MAP::MAP_OBJECT_CLASS_ROOT, OBJECTIX_IDENTITY, Pod);

         MO_Init (pMap_Object, false);

         if ((twObjectIx = pContainer->Node_Root (m_pFabric_Root->FabricIx (), pMap_Object)) != OBJECTIX_ERROR)
         {
            uint64_t qwComposed_Parent = OBJECTIX_COMPOSE (pMap_Object->m_wClass, twObjectIx);

            pMap_Object = RMAP::MAP::MAP_OBJECT::Create (RMAP::MAP::MAP_OBJECT_CLASS_ROOT, OBJECTIX_IDENTITY, Pod);

            MO_Init (pMap_Object, true);

            pMap_Object->m_POD.Type.bSubtype = 255;
            strncpy (pMap_Object->m_POD.Resource.sReference, sUrl.c_str (), sizeof (pMap_Object->m_POD.Resource.sReference) - 1);

            if ((twObjectIx = pContainer->Node_Open (qwComposed_Parent, pMap_Object)) != OBJECTIX_ERROR)
            {
               m_pNode_Primary = pContainer->Node_Find (twObjectIx);

               bResult = true;
            }
            else
            {
               delete pMap_Object;
            }
         }
         else
         {
            m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", "Failed to Create Node_Root: " + sUrl);
            delete pMap_Object;
         }
      }

      return bResult;
   }

   bool Url (const std::string& sUrl)
   {
      bool bResult = false;

      m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "SCENE", "Navigate " + sUrl);

      Fabric_Root_Destroy ();

      if (Fabric_Root_Create (sUrl))
      {
         Frame_Request ();

         VIEWPORT* pViewport = m_pContext->Viewport ();
         if (pViewport)
         {
            pViewport->Camera_Deactivate ();

            VIEWPORT::VIEW& View = pViewport->View ();
            View.m_qwRoot      = 0;
            View.m_dp3Root     = { 0.0, 0.0, 0.0 };
            View.m_dv3Position = { 4.40, 1.36, 1.95 };
            View.m_dTheta      = 0.3f;
            View.m_dPhi        = 0.4f;

            pViewport->Scene_Invalidate ();
         }

         bResult = true;
      }

      return bResult;
   }

   void Fabric_Root_Destroy ()
   {
      // Mark in-flight MSF fetches before the nodes they captured are freed.
      // A second navigation otherwise delivers the first fetch onto a dead node
      // and the scene after that no longer loads. The fetch thread deletes the
      // fetch; this thread only flags it. The lock is dropped before Fabric_Close
      // so a fetch callback holding the asset lock can finish OnMsfReady.
      {
         std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

         Msf_Fetch_Cancel (nullptr);
         m_pNode_Primary = nullptr;
      }

      if (m_pFabric_Root)
      {
         m_pFabric_Root = Fabric_Close (m_pFabric_Root);
      }

      // Deleting the root fabric triggers a cascade: deleting its nodes will
      // recursively delete all child nodes. When a node is an attachment
      // point, the fabric attached to it will also be deleted. By the time
      // the root fabric is fully deleted, all descendant fabrics (including
      // the primary) should have been deleted as well.

      if (!m_umpFabric.empty ())
         m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", "Leaked " + std::to_string (m_umpFabric.size ()) + " fabric(s)");
      m_umpFabric.clear ();

      m_twFabricIx_Next = 0;
   }

// -----------------------------------------------------------------------
// MSF loaded - open container, create fabric, begin WASM fetches
// -----------------------------------------------------------------------

   void Fabric_Spawn (NODE* pNode_Attach, const std::string& sUrl)
   {
      // we're going to need a way to cancel this, and 
      // we're going to need to return a value

      if (!sUrl.empty ())
      {
         MSF_FETCH* pMsf_Fetch = new MSF_FETCH (m_pScene, pNode_Attach);

         {
            std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

            Msf_Fetch_Track (pMsf_Fetch);
         }

         if (!pMsf_Fetch->Initialize (m_pFabric_Root->Container (), sUrl))
         {
            {
               std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

               Msf_Fetch_Untrack (pMsf_Fetch);
            }

            delete pMsf_Fetch;

            m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", "Failed to start MSF fetch for " + sUrl);
         }
      }
   }

   void Fabric_Spawn_Cancel (NODE* pNode_Attach)
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

      Msf_Fetch_Cancel (pNode_Attach);
   }

// -----------------------------------------------------------------------
// In-flight MSF fetches - every method below runs under m_mxScene
// -----------------------------------------------------------------------

   void Msf_Fetch_Track (MSF_FETCH* pMsf_Fetch)
   {
      m_apMsf_Fetch.push_back (pMsf_Fetch);
   }

   void Msf_Fetch_Untrack (MSF_FETCH* pMsf_Fetch)
   {
      auto it = std::find (m_apMsf_Fetch.begin (), m_apMsf_Fetch.end (), pMsf_Fetch);

      if (it != m_apMsf_Fetch.end ())
         m_apMsf_Fetch.erase (it);
   }

   // A completion applies only while its own fetch is still tracked. Matched by
   // the fetch itself, not its node: the fetch is alive for the whole callback
   // so no newer fetch can share its address, whereas a freed node's address
   // can be reused by a node created since.
   bool Msf_Fetch_Claim (IFILE* pListener)
   {
      bool bResult = false;

      auto it = std::find (m_apMsf_Fetch.begin (), m_apMsf_Fetch.end (), pListener);

      if (it != m_apMsf_Fetch.end ())
      {
         bResult = !(*it)->m_bCancel.load ();

         m_apMsf_Fetch.erase (it);
      }

      return bResult;
   }

   // nullptr cancels every fetch (navigation, scene teardown); a node cancels
   // its own before it is freed. The fetch thread deletes the fetch when its
   // file completes, so this thread only flags and forgets it.
   void Msf_Fetch_Cancel (NODE* pNode_Attach)
   {
      auto it = m_apMsf_Fetch.begin ();

      while (it != m_apMsf_Fetch.end ())
      {
         if (pNode_Attach == nullptr  ||  (*it)->m_pNode_Attach == pNode_Attach)
         {
            (*it)->m_bCancel.store (true);

            it = m_apMsf_Fetch.erase (it);
         }
         else ++it;
      }
   }

   // One presentation value from a "Primary" sub-block: bValue tells whether
   // the block carries a number under pszKey.
   static void Presentation_Read (const nlohmann::json& jBlock, const char* pszKey, bool& bValue, float& fValue)
   {
      bValue = jBlock.contains (pszKey)  &&  jBlock[pszKey].is_number ();

      if (bValue)
         fValue = jBlock[pszKey].get<float> ();
   }

   static float Presentation_Value (bool bFabric, float fFabric, bool bUser, float fUser, float fBuiltIn)
   {
      return bFabric ? fFabric : (bUser ? fUser : fBuiltIn);
   }

   // Seeds the tab's viewport with its ambient intensity, zoom, spread, time
   // scale and trail length, seats the scene's ambient and directional
   // lights, and restarts its clock at the fabric's start time, else the wall
   // clock. Each value comes from the primary fabric (m_Presentation), else
   // the user's saved default (ENGINE::CONFIG::Default), else the built-in
   // SCENE_DEFAULT_*.
   void Presentation_Apply ()
   {
      ENGINE::CONFIG Config;
      PRESENTATION   Presentation;
      VIEWPORT*      pViewport = m_pContext->Viewport ();

      m_pContext->Engine ()->GetConfig (Config);

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxScene);

         Presentation = m_Presentation;
      }

      pViewport->Ambient     (Presentation_Value (Presentation.bAmbient,     Presentation.fAmbient,     Config.Default.bAmbient,     Config.Default.fAmbient,     SCENE_DEFAULT_AMBIENT));
      pViewport->Zoom        (Presentation_Value (Presentation.bZoom,        Presentation.fZoom,        Config.Default.bZoom,        Config.Default.fZoom,        SCENE_DEFAULT_ZOOM));
      pViewport->Spread      (Presentation_Value (Presentation.bSpread,      Presentation.fSpread,      Config.Default.bSpread,      Config.Default.fSpread,      SCENE_DEFAULT_SPREAD));
      pViewport->TimeScale   (Presentation_Value (Presentation.bTimeScale,   Presentation.fTimeScale,   Config.Default.bTimeScale,   Config.Default.fTimeScale,   SCENE_DEFAULT_TIMESCALE));
      pViewport->TrailLength (Presentation_Value (Presentation.bTrailLength, Presentation.fTrailLength, Config.Default.bTrailLength, Config.Default.fTrailLength, SCENE_DEFAULT_TRAILLENGTH));

      Presentation.Scene_Light_Ambient.fIntensity = pViewport->Ambient ();

      Ambient     (Presentation.Scene_Light_Ambient);
      Directional (Presentation.Scene_Light_Directional);

      if (Presentation.bNow)
         pViewport->Time (Presentation.ttNow);
      else
         pViewport->Time_Reset ();
   }

   // Applies the primary fabric's "Primary" presentation block: the initial
   // camera pose (absolute world position metres + orientation quaternion), the
   // background colour ("RRGGBB" hex), the two scene-global lights (ambient
   // and the directional "sun"), and the celestial presentation values (spread,
   // time scale, trail length, start time). Every key is optional. Global
   // lighting always resolves, even absent a "Primary" block: with ambient and
   // directional now scene properties rather than nodes, a fabric commonly
   // carries no lights and leans on this setup, so if neither is authored the
   // scene is seeded with the default white ambient and is never dark by
   // accident. A fabric that authors either (even to zero brightness) takes
   // full ownership of its lighting.
   // The tab's viewport is re-seeded with the ambient intensity, zoom, spread,
   // time scale and trail length on every load (see Presentation_Apply), and
   // its clock restarts at the wall clock (or the fabric's start time).
   void Primary_Apply (MSF* pMsf, const std::string& sUrl)
   {
      const nlohmann::json& jPayload = pMsf->Payload ();

      PRESENTATION Presentation;               // lights by struct default: white, brightness 0, +X (identity forward)

      bool  bAmbient     = false;
      bool  bDirectional = false;

      if (jPayload.is_object ()  &&  jPayload.contains (PRIMARY_KEY_BLOCK)  &&  jPayload[PRIMARY_KEY_BLOCK].is_object ())
      {
         const nlohmann::json& jPrimary = jPayload[PRIMARY_KEY_BLOCK];

         if (jPrimary.contains (PRIMARY_KEY_CAMERA)  &&  jPrimary[PRIMARY_KEY_CAMERA].is_object ())
         {
            const nlohmann::json& jCamera = jPrimary[PRIMARY_KEY_CAMERA];
            VIEWPORT::CAMERA Camera;
            bool             bPose = false;

            if (jCamera.contains (PRIMARY_KEY_CAMERA_POSITION)  &&  jCamera[PRIMARY_KEY_CAMERA_POSITION].is_array ())
            {
               double* apdPosition[3] = { &Camera.dp3Position.dX, &Camera.dp3Position.dY, &Camera.dp3Position.dZ };

               for (int i = 0; i < 3  &&  i < static_cast<int> (jCamera[PRIMARY_KEY_CAMERA_POSITION].size ()); ++i)
                  *apdPosition[i] = jCamera[PRIMARY_KEY_CAMERA_POSITION][i].get<double> ();

               bPose = true;
            }

            if (jCamera.contains (PRIMARY_KEY_CAMERA_ROTATION)  &&  jCamera[PRIMARY_KEY_CAMERA_ROTATION].is_array ())
            {
               double* apdRotation[4] = { &Camera.dq4Rotation.dX, &Camera.dq4Rotation.dY, &Camera.dq4Rotation.dZ, &Camera.dq4Rotation.dW };

               for (int i = 0; i < 4  &&  i < static_cast<int> (jCamera[PRIMARY_KEY_CAMERA_ROTATION].size ()); ++i)
                  *apdRotation[i] = jCamera[PRIMARY_KEY_CAMERA_ROTATION][i].get<double> ();

               bPose = true;
            }

            if (bPose)
               m_pContext->Viewport ()->Camera (Camera);

            Presentation_Read (jCamera, PRIMARY_KEY_CAMERA_ZOOM, Presentation.bZoom, Presentation.fZoom);
         }

         if (jPrimary.contains (PRIMARY_KEY_BACKGROUND)  &&  jPrimary[PRIMARY_KEY_BACKGROUND].is_string ())
         {
            std::string  sHex   = jPrimary[PRIMARY_KEY_BACKGROUND].get<std::string> ();
            uint32_t     nColor = static_cast<uint32_t> (strtoul (sHex.c_str (), nullptr, 16));

            float fR = ((nColor >> 16) & 0xFF) / 255.0f;
            float fG = ((nColor >>  8) & 0xFF) / 255.0f;
            float fB = ( nColor        & 0xFF) / 255.0f;

            Background ({ fR, fG, fB, 1.0f });
         }

         if (jPrimary.contains (PRIMARY_KEY_AMBIENT)  &&  jPrimary[PRIMARY_KEY_AMBIENT].is_object ())
         {
            const nlohmann::json& jAmbient = jPrimary[PRIMARY_KEY_AMBIENT];

            Presentation_Read (jAmbient, PRIMARY_KEY_AMBIENT_BRIGHTNESS, Presentation.bAmbient, Presentation.fAmbient);
            HexColor (jAmbient.value (PRIMARY_KEY_AMBIENT_COLOR, std::string (SCENE_DEFAULT_LIGHT_COLOR)), Presentation.Scene_Light_Ambient.rgbColor);

            bAmbient = true;
         }

         if (jPrimary.contains (PRIMARY_KEY_DIRECTIONAL)  &&  jPrimary[PRIMARY_KEY_DIRECTIONAL].is_object ())
         {
            const nlohmann::json& jDirectional = jPrimary[PRIMARY_KEY_DIRECTIONAL];

            Presentation.Scene_Light_Directional.fIntensity = jDirectional.value (PRIMARY_KEY_DIRECTIONAL_BRIGHTNESS, SCENE_DEFAULT_BRIGHTNESS);
            HexColor (jDirectional.value (PRIMARY_KEY_DIRECTIONAL_COLOR, std::string (SCENE_DEFAULT_LIGHT_COLOR)), Presentation.Scene_Light_Directional.rgbColor);

            // Aimed like a spot node: an authored quaternion rotates the identity
            // forward (+X) to give the direction the light travels. Absent a
            // rotation, the struct default (identity => +X) stands.
            if (jDirectional.contains (PRIMARY_KEY_DIRECTIONAL_ROTATION)  &&  jDirectional[PRIMARY_KEY_DIRECTIONAL_ROTATION].is_array ())
            {
               const nlohmann::json& jRotation = jDirectional[PRIMARY_KEY_DIRECTIONAL_ROTATION];
               if (jRotation.size () >= 4)
               {
                  DQUAT4 dq4Rotation = { jRotation[0].get<double> (), jRotation[1].get<double> (), jRotation[2].get<double> (), jRotation[3].get<double> () };
                  Presentation.Scene_Light_Directional.dv3Direction = ForwardFromQuat (dq4Rotation);
               }
            }

            bDirectional = true;
         }

         if (jPrimary.contains (PRIMARY_KEY_CELESTIAL)  &&  jPrimary[PRIMARY_KEY_CELESTIAL].is_object ())
         {
            const nlohmann::json& jCelestial = jPrimary[PRIMARY_KEY_CELESTIAL];

            Presentation_Read (jCelestial, PRIMARY_KEY_CELESTIAL_SPREAD,      Presentation.bSpread,      Presentation.fSpread);
            Presentation_Read (jCelestial, PRIMARY_KEY_CELESTIAL_TIMESCALE,   Presentation.bTimeScale,   Presentation.fTimeScale);
            Presentation_Read (jCelestial, PRIMARY_KEY_CELESTIAL_TRAILLENGTH, Presentation.bTrailLength, Presentation.fTrailLength);

            // The clock's start: ttNow (an integer, ticks since J2000.0 TT) or
            // sNow (an ISO-8601 UTC string); ttNow wins if both are given, and
            // with neither the clock starts at the wall clock.
            if (jCelestial.contains (PRIMARY_KEY_CELESTIAL_TTNOW)  &&  jCelestial[PRIMARY_KEY_CELESTIAL_TTNOW].is_number_integer ())
            {
               Presentation.ttNow = jCelestial[PRIMARY_KEY_CELESTIAL_TTNOW].get<int64_t> ();
               Presentation.bNow  = true;
            }
            else if (jCelestial.contains (PRIMARY_KEY_CELESTIAL_SNOW)  &&  jCelestial[PRIMARY_KEY_CELESTIAL_SNOW].is_string ())
            {
               Presentation.bNow = VIEWPORT::Time_Parse (jCelestial[PRIMARY_KEY_CELESTIAL_SNOW].get<std::string> (), Presentation.ttNow);

               if (!Presentation.bNow)
                  m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "SCENE", "Primary.Celestial.sNow is not an ISO-8601 UTC time (e.g. 2027-01-01T00:00:00Z); using the wall clock");
            }
         }
      }

      // A fabric that authors only the directional owns its lighting: its
      // ambient is off.
      if (bDirectional  &&  !bAmbient)
      {
         Presentation.bAmbient = true;
         Presentation.fAmbient = 0.0f;
      }

      CAMERA_FRAME Frame;

      CameraFrame_Read (Frame, jPayload.dump (), sUrl);

      {
         std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
         m_CameraFrame = Frame;
      }

      {
         std::lock_guard<std::recursive_mutex> guard (m_mxScene);

         m_Presentation = Presentation;
      }

      Presentation_Apply ();

      if (Frame.bPosition  ||  Frame.bRotation)
      {
         std::string sMsg = "Camera frame";

         if (Frame.bPosition)
            sMsg += " position";

         if (Frame.bRotation)
            sMsg += " rotation";

         m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "SCENE", sMsg);
      }

      if (VIEWPORT* pViewport = m_pContext->Viewport ())
      {
         CameraFrame_Bind (Frame, pViewport);
         pViewport->Scene_Invalidate ();

         // Open the camera-placement gate: the primary presentation block has
         // been applied (a pose was set above iff the fabric authored one), so
         // the compositor may now place or frame the camera for this scene.
         pViewport->Primary_Resolved ();
      }
   }

   void OnMsfReady (NODE* pNode_Attach, FILE* pFile)
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

      // Navigation and node teardown cancel in-flight fetches under this lock
      // before freeing the node, so a claimed fetch's node is alive until this
      // returns. A subsidiary attaches to its own node, not the primary.
      if (!Msf_Fetch_Claim (pFile->Listener ()))
         return;

      const std::string& sUrl = pFile->Url();

      FABRIC* pFabric;
      std::string sFail;

      std::vector<uint8_t> aData;

      pFile->ReadData (aData);

      if (!aData.empty ())
      {
         std::string sMsf (aData.begin (), aData.end ());

         MSF* pMsf = new MSF (m_pContext->Engine ());

         if (pMsf->Parse (sMsf, sUrl))
         {
            // SCHEDULED FOR DELETION ON OR AFTER MARCH 31, 2027 (see the top of
            // msf/MsfConvert.cpp): Report, jPayload, the Msf_Convert call and its warning below.
            MSF_CONVERT_REPORT     Report = {};
            nlohmann::ordered_json jPayload;
            bool                   bOlder;

            pMsf->Signature_Verify ();
            pMsf->Chain_Verify ();

            if ((bOlder = Msf_Convert (nlohmann::ordered_json (pMsf->Payload ()), jPayload, Report)))
               pMsf->Payload (nlohmann::json (jPayload));

            if ((pFabric = Fabric_Open (pNode_Attach, pMsf, sUrl)) != nullptr)
            {
               std::string sMsg = "Loaded MSF: " + pFabric->Container ()->Identity ()->DisplayName () + " (trust: " + std::to_string (pFabric->Container ()->Identity ()->eTrust) + ")";
               m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "SCENE", sMsg);
               m_pFabric_Root->Container ()->Stream ()->Info (sMsg, true);

               if (bOlder)
                  pFabric->Container ()->Stream ()->Warn ("This fabric is in an older format (" + std::to_string (Report.nNode) + " nodes, " + std::to_string (Report.nKey) + " other keys, " + std::to_string (Report.aNote.size ()) + " conversion notes). Rewrite it with --convert-msf.");

               // Only the primary fabric drives page-wide presentation (initial camera pose, background colour).
               if (pNode_Attach == m_pNode_Primary)
                  Primary_Apply (pMsf, sUrl);
            }
            else
            {
               std::string sErr = "Failed to open fabric " + sUrl;
               m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", sErr);
               m_pFabric_Root->Container ()->Stream ()->Error (sErr, true);

               delete pMsf;

               sFail = sErr;
            }
         }
         else
         {
            std::string sErr = "Failed to parse MSF from " + sUrl;
            m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", sErr);
            m_pFabric_Root->Container ()->Stream ()->Error (sErr, true);

            delete pMsf;

            sFail = sErr;
         }
      }
      else
      {
         std::string sErr = "MSF was empty for " + sUrl;
         m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", sErr);
         m_pFabric_Root->Container ()->Stream ()->Error (sErr, true);

         sFail = sErr;
      }

      if (!sFail.empty ())
         MsfError (pNode_Attach, pFile, sFail);
   }

   void OnMsfFailed (NODE* pNode_Attach, FILE* pFile)
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);

      if (!Msf_Fetch_Claim (pFile->Listener ()))
         return;

      const std::string& sUrl = pFile->Url();

      std::string sErr = "Failed to fetch MSF from " + sUrl;
      m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Error, "SCENE", sErr);
      m_pFabric_Root->Container ()->Stream ()->Error (sErr, true);

      MsfError (pNode_Attach, pFile, sErr);
   }

   void MsfError (NODE* pNode_Attach, FILE* pFile, const std::string& sError)
   {
      // Only a failed PRIMARY load turns into an error page: a failed subsidiary
      // fabric leaves the rest of the scene intact and is reported to the console only.

      if (pNode_Attach == m_pNode_Primary)
      {
         const std::string& sUrl = pFile->Url ();

         // normally we would call the Host, but for now, just add a placeholder page to test
         FABRIC* pFabric_Error = Fabric_Open (m_pNode_Primary, nullptr, sUrl);

         if (pFabric_Error)
         {
            // make a json tree: one 16:9 panel node, the fabric's root, standing
            // on the origin. With no twObjectIx, the container assigns the next
            // free index.
            nlohmann::json jBranch;
            jBranch[ERROR_KEY_TYPE]  = ERROR_PAGE_TYPE;
            jBranch[ERROR_KEY_NAME]  = ERROR_PAGE_NAME;
            jBranch[ERROR_KEY_BOUND] = { 0.0, ERROR_PAGE_WIDTH, ERROR_PAGE_HEIGHT };

            uint64_t twPanelIx = pFabric_Error->Container ()->Branch_Add (pFabric_Error->FabricIx (), jBranch);

            // Branch_Add builds the panel with the engine's default document, so
            // point it at the constant error document instead.
            NODE* pNode = pFabric_Error->Container ()->Node_Find (twPanelIx);

            if (pNode)
               pNode->Source (ERROR_PAGE_DOCUMENT);

         //   Background ({ ERROR_PAGE_BG_R, ERROR_PAGE_BG_G, ERROR_PAGE_BG_B, 1.0f });

            // No fabric resolved, so no Primary_Apply: seat the eye level with
            // the page's centre, looking at its front, at the zoom the page is
            // sized for, and open the camera placement gate as Primary_Apply
            // would.
            if (VIEWPORT* pViewport = m_pContext->Viewport ())
            {
               VIEWPORT::CAMERA Camera;

               Camera.dp3Position = { -ERROR_PAGE_DISTANCE, 0.0, 0.5 * ERROR_PAGE_HEIGHT };

               {
                  std::lock_guard<std::recursive_mutex> guard (m_mxScene);

                  m_Presentation       = PRESENTATION ();
                  m_Presentation.bZoom = true;
                  m_Presentation.fZoom = SCENE_DEFAULT_ZOOM;
               }

               pViewport->Camera (Camera);
               pViewport->Zoom (SCENE_DEFAULT_ZOOM);
               pViewport->Scene_Invalidate ();
               pViewport->Primary_Resolved ();
            }
         }
      }
   }

   // -----------------------------------------------------------------------
// Internal Fabric management
// -----------------------------------------------------------------------

   FABRIC* Fabric_Open (NODE* pNode_Attach, MSF* pMsf, const std::string& sUrl)
   {
      FABRIC* pFabric = nullptr;

      CONTAINER* pContainer;
      uint64_t   twFabricIx;

      if ((pContainer = m_pContext->Container_Open (pMsf)) != nullptr)
      {
         {
            std::lock_guard<std::recursive_mutex> guard (m_mxScene);

            twFabricIx = ++m_twFabricIx_Next;

            pFabric = new FABRIC (m_pScene, pContainer, twFabricIx, pNode_Attach, pMsf);

            m_umpFabric[twFabricIx] = pFabric;
         }

         if (pFabric->Initialize (sUrl))
         {
            m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Info, "SCENE", "Fabric Opened " + sUrl);
         }
         else pFabric = Fabric_Close (pFabric);
      }

      return pFabric;
   }

   FABRIC* Fabric_Close (FABRIC* pFabric)
   {
      MSF*       pMsf       = pFabric->Msf       ();
      CONTAINER* pContainer = pFabric->Container ();
      uint64_t   twFabricIx = pFabric->FabricIx  ();

      // Erase under the lock, then delete outside it. The destructor closes
      // this fabric's WASM instances, and that takes the store lock. A timer
      // or network delivery holds the store lock across the guest call, and
      // the guest re-enters Fabric_Find, which takes m_mxScene. Deleting
      // while m_mxScene is held inverts those two locks and hangs navigation.
      {
         std::lock_guard<std::recursive_mutex> guard (m_mxScene);

         m_umpFabric.erase (twFabricIx);
      }

      delete pFabric;

      m_pContext->Container_Close (pContainer);

      delete pMsf;

      return nullptr;
   }

   FABRIC* Fabric_Find (uint64_t twFabricIx) const
   {
      // A lock counter of sorts will probably be needed to make sure the fabric is not deleted while we're using it.

      std::lock_guard<std::recursive_mutex> guard (m_mxScene);

      FABRIC* pFabric = nullptr;

      auto it = m_umpFabric.find (twFabricIx);
      if (it != m_umpFabric.end ())
         pFabric = it->second;

      return pFabric;
   }

// -----------------------------------------------------------------------
// Backdrop (background colour)
//
// Set once and left until changed: Background() stores the value and trips a
// single changed-flag; the compositor test-and-clears it via Background_Consume()
// and pushes to the renderer only on change (including scene swaps), never
// every frame.
// -----------------------------------------------------------------------

   RGBA Background () const
   {
      return m_rgbaBackground;
   }

   void Background (const RGBA& rgbaBackground)
   {
      m_rgbaBackground = rgbaBackground;

      m_bBackdrop_Changed.store (true);
   }

   bool Background_Consume (RGBA& rgbaBackground)
   {
      bool bChanged = m_bBackdrop_Changed.exchange (false);

      if (bChanged)
         rgbaBackground = m_rgbaBackground;

      return bChanged;
   }

// -----------------------------------------------------------------------
// One-shot camera auto-frame request
//
// Set by a standalone preview (Gltf_Preview) so the compositor re-frames its
// orbit camera to fit the freshly-loaded model on the next pass. The
// compositor test-and-clears it; user camera interaction afterward is
// untouched. Distance can only be computed compositor-side (it needs the
// per-frame fovy, which scales with viewport height), so the flag defers the
// framing there rather than guessing a distance here.
// -----------------------------------------------------------------------

   void Frame_Request ()
   {
      m_bFrame_Request.store (true);
   }

   bool Frame_Consume ()
   {
      return m_bFrame_Request.exchange (false);
   }

// -----------------------------------------------------------------------
// Scene-global lighting (ambient + primary directional)
//
// Authored once by the primary fabric and left until changed. Unlike the
// backdrop these are read fresh each frame by the compositor (the light list
// is rebuilt every frame), so no changed-flag is needed. Guarded by m_mxScene
// against the compositor reading mid-write.
// -----------------------------------------------------------------------

   void Ambient (const SCENE_LIGHT& Scene_Light)
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
      m_Scene_Light_Ambient = Scene_Light;
   }

   SCENE_LIGHT Ambient () const
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
      return m_Scene_Light_Ambient;
   }

   void Directional (const SCENE_LIGHT& Scene_Light)
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
      m_Scene_Light_Directional = Scene_Light;
   }

   SCENE_LIGHT Directional () const
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
      return m_Scene_Light_Directional;
   }

   CAMERA_FRAME CameraFrame () const
   {
      std::lock_guard<std::recursive_mutex> Lock (m_mxScene);
      return m_CameraFrame;
   }

// -----------------------------------------------------------------------
// Standalone glTF/GLB preview
//
// Builds a render model straight from raw bytes (same pipeline the resource
// manager uses -- DEP::GLTF::Load + Gltf_Render_Model_Build) and hands it to
// the primary node as its own model, which the compositor draws like any
// other. Meant for a context opened with an empty URL: the primary node has no resource reference, so it never spawns a
// fabric and this model is the only thing in the scene. The compositor
// auto-frames the scene's real metre bounding sphere, so the default
// orbit frames a single centred model. Seeds a soft ambient fill plus a
// directional key light (a fabric-less scene authors none) so the PBR model
// is not black, and a neutral dark backdrop.
// -----------------------------------------------------------------------

   bool Gltf_Preview (const uint8_t* pData, size_t nLen)
   {
      bool bResult = false;

      RMAP::MAP::MAP_OBJECT* pMapObject = m_pNode_Primary ? m_pNode_Primary->Map_Object () : nullptr;

      if (pData  &&  nLen > 0  &&  pMapObject)
      {
         DEP::GLTF_MODEL model;
         std::string     sError;

         if (DEP::GLTF::Load (pData, nLen, model, sError))
         {
            DMATRIX44 matPlacement = { { 1.0, 0.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  0.0, 0.0, 0.0, 1.0 } };

            GLTF_RENDER_MODEL* pModel = new GLTF_RENDER_MODEL ();

            if (Gltf_Render_Model_Build (std::move (model), matPlacement, *pModel))
            {
               // The node takes it; a prior preview is released.
               m_pNode_Primary->Model_Own (pModel);

               // Low ambient fill so the model's shadowed faces (legs,
               // underside) fall darker, giving a near-white asset enough
               // shading contrast to read against a near-white backdrop; the
               // directional key still lifts the camera-facing side.
               SCENE_LIGHT Ambient_Light;
               Ambient_Light.fIntensity = 0.15f;
               Ambient_Light.rgbColor   = { 1.0f, 1.0f, 1.0f };

               SCENE_LIGHT Directional_Light;
               Directional_Light.fIntensity = 3.0f;
               Directional_Light.rgbColor   = { 1.0f, 1.0f, 1.0f };
               // Travels down-forward toward the origin from the default orbit
               // eye's octant (+X,+Y,+Z), lighting the camera-facing side.
               Directional_Light.dv3Direction = { -0.5, -0.5, -0.707 };

               Ambient     (Ambient_Light);
               Directional (Directional_Light);

               // Light backdrop for the preview. Filament's tonemapper caps a
               // neutral clear below 1.0 and adds a warm shift (red/green ride
               // higher than blue), so a flat grey reads as cream. Feeding a
               // cool-biased HDR clear (lower red, higher blue) counteracts that
               // shift; the magnitude is scaled up (same hue balance) to drive
               // the backdrop as close to white as possible while staying below
               // the level that floods post-processing and washes the model out.
               Background ({ 22.0f, 28.0f, 40.0f, 1.0f });

               // Re-frame the orbit camera to fit this model on the next pass.
               // The default orbit distance suits a sparse origin-centred scene
               // (e.g. the solar system), but a solid model fills its whole
               // metre bounding sphere, so the camera must pull back to frame it.
               Frame_Request ();

               // Force the renderer to rebuild its scene on the next compositor
               // pass so the freshly-attached model is picked up (and any prior
               // preview's geometry dropped) rather than waiting on an
               // input-driven change.
               if (m_pContext->Viewport ())
                  m_pContext->Viewport ()->Scene_Invalidate ();

               bResult = true;
            }
            else
            {
               delete pModel;
               m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "SCENE",
                  "GLB preview produced no drawable primitives (" + std::to_string (nLen) + " bytes)");
            }
         }
         else
         {
            m_pContext->Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "SCENE", "GLB preview parse failed: " + sError);
         }
      }

      return bResult;
   }

public:
   SCENE*                                m_pScene;
   CONTEXT*                              m_pContext;
   mutable std::recursive_mutex          m_mxScene;

   FABRIC*                               m_pFabric_Root;
   NODE*                                 m_pNode_Primary;

   uint64_t                              m_twFabricIx_Next;
   std::unordered_map<uint64_t, FABRIC*> m_umpFabric;
   std::vector<MSF_FETCH*>               m_apMsf_Fetch;

   RGBA                                  m_rgbaBackground;
   std::atomic<bool>                     m_bBackdrop_Changed;
   std::atomic<bool>                     m_bFrame_Request;

   SCENE_LIGHT                           m_Scene_Light_Ambient;
   SCENE_LIGHT                           m_Scene_Light_Directional;
   CAMERA_FRAME                          m_CameraFrame;
   PRESENTATION                          m_Presentation;          // guarded by m_mxScene
};


// ---------------------------------------------------------------------------
// SCENE
// ---------------------------------------------------------------------------

SCENE::SCENE (CONTEXT* pContext) :
   m_pImpl (new Impl (this, pContext))
{
}

bool SCENE::Initialize (const std::string& sUrl)
{
   return m_pImpl->Initialize (sUrl);
}

bool SCENE::Url (const std::string& sUrl)
{
   return m_pImpl->Url (sUrl);
}

SCENE::~SCENE ()
{
   delete m_pImpl;
   m_pImpl = nullptr;
}

// -----------------------------------------------------------------------
// Accessors
// -----------------------------------------------------------------------

SNEEZE::ENGINE*  SCENE::Engine         () const { return m_pImpl->m_pContext->Engine (); }
SNEEZE::CONTEXT* SCENE::Context        () const { return m_pImpl->m_pContext; }
SNEEZE::NETWORK* SCENE::Network        () const { return m_pImpl->m_pContext->Network (); }
FABRIC*          SCENE::Fabric_Root    () const { return m_pImpl->m_pFabric_Root; }
FABRIC*          SCENE::Fabric_Primary () const { return m_pImpl->m_pNode_Primary ? m_pImpl->m_pNode_Primary->Fabric_Attachment () : nullptr; }

// -----------------------------------------------------------------------
// Internal functions
// -----------------------------------------------------------------------

// A cancelled fetch can outlive its scene, so it must not touch m_pScene. The
// authoritative check is the claim under m_mxScene; this one only skips a dead
// scene.
void MSF_FETCH::OnFileReady (SNEEZE::FILE* pFile)
{
   if (!m_bCancel.load ())
      m_pScene->OnMsfReady (m_pNode_Attach, pFile);
   delete this;
}

void MSF_FETCH::OnFileFailed (SNEEZE::FILE* pFile)
{
   if (!m_bCancel.load ())
      m_pScene->OnMsfFailed (m_pNode_Attach, pFile);
   delete this;
}

void    SCENE::OnMsfReady   (NODE* pNode_Attach, SNEEZE::FILE* pFile)     {        m_pImpl->OnMsfReady   (pNode_Attach, pFile); }
void    SCENE::OnMsfFailed  (NODE* pNode_Attach, SNEEZE::FILE* pFile)     {        m_pImpl->OnMsfFailed  (pNode_Attach, pFile); }

// -----------------------------------------------------------------------
// Scene Internal functions
// -----------------------------------------------------------------------

RGBA     SCENE::Background         () const                                              { return m_pImpl->Background (); }
void     SCENE::Background         (const RGBA& rgbaBackground)                          {        m_pImpl->Background (rgbaBackground); }
bool     SCENE::Background_Consume (RGBA& rgbaBackground)                                { return m_pImpl->Background_Consume (rgbaBackground); }
bool     SCENE::Frame_Consume      ()                                                    { return m_pImpl->Frame_Consume (); }

void        SCENE::Ambient         (const SCENE_LIGHT& Light)                            {        m_pImpl->Ambient (Light); }
void        SCENE::Directional     (const SCENE_LIGHT& Light)                            {        m_pImpl->Directional (Light); }
SCENE_LIGHT SCENE::Ambient         () const                                              { return m_pImpl->Ambient (); }
SCENE_LIGHT SCENE::Directional     () const                                              { return m_pImpl->Directional (); }
CAMERA_FRAME SCENE::CameraFrame    () const                                              { return m_pImpl->CameraFrame (); }
bool        SCENE::Gltf_Preview     (const uint8_t* pData, size_t nLen)                   { return m_pImpl->Gltf_Preview (pData, nLen); }
void        SCENE::Presentation_Reset ()                                                  {        m_pImpl->Presentation_Apply (); }
void        SCENE::Fabric_Spawn    (NODE* pNode_Attach, const std::string& sUrl)         {        m_pImpl->Fabric_Spawn (pNode_Attach, sUrl); }
void        SCENE::Fabric_Spawn_Cancel (NODE* pNode_Attach)                              {        m_pImpl->Fabric_Spawn_Cancel (pNode_Attach); }
FABRIC*     SCENE::Fabric_Close    (FABRIC* pFabric)                                     { return m_pImpl->Fabric_Close (pFabric); }
FABRIC*     SCENE::Fabric_Find     (uint64_t twFabricIx)                           const { return m_pImpl->Fabric_Find  (twFabricIx); }
