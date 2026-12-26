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

#ifndef SNEEZE_SNEEZE_H
#define SNEEZE_SNEEZE_H

#include <nlohmann/json.hpp>
#include <vector>
#include <string>
#include <mutex>

namespace SNEEZE
{
   class ENGINE;
   class CONTEXT;
   class JOB_FETCH;
   class JOB_RESOURCE;
   class JOB_COMPOSITOR;
   class RESOURCE_MANAGER;
   class ICONTEXT;
   class IVIEWPORT;

   namespace DEP
   {
      class WASM_RUNTIME;
      class UI_CONTEXT;
      class CAPTURE;
      class XR_RUNTIME;
   }
}

#include <Map/Map_Object.h>
#include "Container.h"
#include "Context.h"
#include "Msf.h"
#include "Console.h"
#include "Network.h"
#include "Storage.h"
#include "Scene.h"
#include "Viewport.h"
#include "Persona.h"
#include "XrTracking.h"

namespace SNEEZE
{
   // ------------------------------------------------------------------------
   // IENGINE -- interface between the host application and the engine.
   // Engine-level only: logging, data paths, renderer selection.
   // ------------------------------------------------------------------------

   class IENGINE
   {
   public:
      enum eLOGLEVEL
      {
         kLOGLEVEL_Trace,
         kLOGLEVEL_Info,
         kLOGLEVEL_Warning,
         kLOGLEVEL_Error
      };

   public:
      virtual ~IENGINE () = default;

      // Accessors
      virtual std::string const& sAppDataPath ()       const& = 0;
      virtual std::string const& sRenderer ()          const& = 0;

      // Methods
      virtual void Log (eLOGLEVEL Level, const std::string& sModule, const std::string& sMessage) = 0;
   };

   // ------------------------------------------------------------------------
   // ICONTEXT -- per-context session interface.
   // Passed to ENGINE::Context_Open(). Inspector callbacks only.
   // ------------------------------------------------------------------------

   class ICONTEXT
   {
   public:
      virtual ~ICONTEXT () = default;

      virtual void OnContainerCreated     (CONTAINER*) {}
      virtual void OnContainerDeleted     (CONTAINER*) {}

      virtual void OnNetworkCacheCreated  (CACHE*) {}
      virtual void OnNetworkCacheDeleted  (CACHE*) {}

      virtual bool OnNetworkFileCreated   (FILE*) { return true; }
      virtual void OnNetworkFileChanged   (FILE*) {}
      virtual void OnNetworkFileDeleted   (FILE*) {}

      virtual void OnStorageSiloCreated   (SILO*) {}
      virtual void OnStorageSiloDeleted   (SILO*) {}

      virtual void OnStorageUnitCreated   (SILO*, eSILO_SCOPE eScope) {}
      virtual void OnStorageUnitChanged   (SILO*, eSILO_SCOPE eScope, const std::string&) {}
      virtual void OnStorageUnitDeleted   (SILO*, eSILO_SCOPE eScope) {}

      virtual void OnConsoleEntryCreated  (std::shared_ptr<const ENTRY>) {}
      virtual void OnConsoleEntryDeleted  (std::shared_ptr<const ENTRY>) {}
   };

   // ------------------------------------------------------------------------
   // IVIEWPORT -- per-viewport rendering interface.
   // Passed to VIEWPORT::Activate(). Rendering and camera callbacks.
   // ------------------------------------------------------------------------

   class IVIEWPORT
   {
   public:
      virtual ~IVIEWPORT () = default;

      virtual void* FrameWindow () = 0;
      virtual bool  FrameSize (int& nWidth, int& nHeight) = 0;

      virtual void  OnFrameReady (const uint32_t* pFB, int nFbW, int nFbH) = 0;

      // Vertical field of view (radians) the host presents the frame with, e.g.
      // an XR eye frustum. Return false to keep the height-scaled default.
      virtual bool  FrameFovY (float& fFovY) { (void) fFovY; return false; }

      // Frustum width / height. Return false to use the framebuffer pixel aspect.
      virtual bool  FrameAspect (float& fAspect) { (void) fAspect; return false; }

      // The eye crossed a boundary into a region whose up differs (bHalted
      // true): movement has stopped, and the host tells the user their
      // orientation will change from sFrom to sTo, then calls
      // VIEWPORT::Reorient on their click. bHalted false means the halt ended
      // without a click (the eye is back in the region it came from), so any
      // message still waiting can be dropped. Compositor thread.
      virtual void  OnReorient (bool bHalted, const std::string& sFrom, const std::string& sTo) {}
   };

   // ------------------------------------------------------------------------
   // ENGINE
   // ------------------------------------------------------------------------

   class ENGINE
   {
   public:
      // The user's preferred presentation values, used when a primary fabric
      // does not author its own. A value whose flag is false falls back to the
      // engine's built-in default.
      struct USER_DEFAULT
      {
         bool                          bAmbient     = false;
         float                         fAmbient     = 0.0f;
         bool                          bSpread      = false;
         float                         fSpread      = 0.0f;
         bool                          bTimeScale   = false;
         float                         fTimeScale   = 0.0f;
         bool                          bTrailLength = false;
         float                         fTrailLength = 0.0f;
      };

      struct CONFIG
      {
         bool                          bGuides_Body;   // True = Draw body guides (axes, equator, meridians, barycenter line) around bodies, False = Hides them
         bool                          bGuides_Orbit;  // True = Draw orbit guides (major and minor axes, focus +Y, normal) for a star system's children, False = Hides them
         bool                          bLabels_Body;   // True = Draw each body's name over a short tick above it, False = Hides them
         USER_DEFAULT                  Default;
      };

   public:
      static constexpr const char* sFOLDER_PERSISTENT = "Persistent";
      static constexpr const char* sFOLDER_TRANSITORY = "Transitory";

      // Constructors, assignments, and destructor
      explicit ENGINE (IENGINE* pHost);

      ENGINE & operator=(ENGINE const  & rhs)   = delete;
      ENGINE & operator=(ENGINE       && rhs)   = delete;
      ENGINE            (ENGINE const  & other) = delete;
      ENGINE            (ENGINE       && other) = delete;
      ~ENGINE           ();

      // --- RmlUi global serialization ---
      //
      // RmlUi's core state (contexts, the render-manager registry, and the
      // FreeType font engine) is a single process-global shared by the engine's
      // compositor-thread panels (UI_PANEL) and the host application's UI-thread
      // chrome windows. It is not thread-safe. Every global RmlUi operation --
      // panel Update/Render and context create/remove on the compositor thread,
      // and the host's context create/remove + Update/Render + ReleaseRenderManagers
      // on the UI thread -- must bracket itself with these. Recursive, so nested
      // engine-side calls are safe.
      static void Ui_Lock   ();
      static void Ui_Unlock ();

      // RAII bracket around Ui_Lock / Ui_Unlock.
      class UI_GUARD
      {
      public:
         UI_GUARD  ()                            { ENGINE::Ui_Lock   (); }
         ~UI_GUARD ()                            { ENGINE::Ui_Unlock (); }
         UI_GUARD  (const UI_GUARD&)             = delete;
         UI_GUARD& operator= (const UI_GUARD&)   = delete;
      };

      IENGINE* Host () const;

      bool Initialize ();
      bool Initialize (const CONFIG& Config);

      void SetConfig (const CONFIG& Config);
      void GetConfig (CONFIG& Config);

         // --- Context management ---

      CONTEXT*                      Context_Open    (ICONTEXT* pHost, const std::string& sUrl = "", CONTEXT::eSESSION kSession = CONTEXT::kSESSION_PERSISTENT, bool bReset = false);
      bool                          Context_Close   (CONTEXT* pContext);

      // --- Shared services ---

      void                          Log (IENGINE::eLOGLEVEL Level, const std::string& sModule, const std::string& sMessage);

      // --- Persona ---

      void Login (const std::string& sFirst, const std::string& sSecond);
      void Logout ();
      void ChangePersona (const std::string& sFirst, const std::string& sSecond);

      // --- Paths ---

      const std::string&       Path_Persistent () const;
      const std::string&       Path_Session () const;

      // --- Subsystems ---

      persona::PERSONA*        Persona () const;
      DEP::WASM_RUNTIME*       Wasm_Runtime () const;
      DEP::UI_CONTEXT*         Ui_Context () const;
      DEP::CAPTURE*            Capture () const;
      DEP::XR_RUNTIME*         Xr () const;

      // OpenXR face/body (Galaxy XR / fixtures). Safe when no runtime — fixtures still work.
      XR_CAPABILITIES          XrCapabilities () const;
      bool                     XrPollFace (XR_FACE_STATE& outFace) const;
      bool                     XrPollBody (XR_BODY_STATE& outBody) const;
      void                     XrInjectFaceFixture (const XR_FACE_STATE& face);
      void                     XrInjectBodyFixture (const XR_BODY_STATE& body);
      void                     XrClearFixtures ();
      bool                     XrInjectTrackingPayloadJson (const std::string& json);
      void                     XrSetAvatarBindId (const std::string& sId);
      std::string              XrAvatarBindId () const;

      // Android Galaxy XR session (in-engine; requires GLES binding from host).
      bool                     XrBeginAndroidSession (void* pJavaVM, void* pActivity, void* pNativeWindow);
      void                     XrEndAndroidSession ();
      bool                     XrPumpAndroidTracking ();

      /** Apply cached OpenXR face/body to scene node matching XrAvatarBindId (by NODE::Name). */
      void                     XrApplyTrackingToBoundAvatar (VIEWPORT* pViewport);

      /** Latest WebXR expression weights JSON for the bound avatar (empty if none). */
      std::string              XrBoundAvatarMorphWeightsJson () const;

      NETWORK*                 Network () const;
      STORAGE*                 Storage () const;
      CONSOLE*                 Console () const;
      RESOURCE_MANAGER*        Resource_Manager () const;
      void                     Queue_Post_Fetch      (JOB_FETCH* pJob_Fetch);
      void                     Queue_Post_Resource   (JOB_RESOURCE* pJob_Resource);
      void                     Queue_Post_Compositor (JOB_COMPOSITOR* pJob_Compositor);

   private:
      class Impl;
      Impl* m_pImpl;
   };
}

#endif // SNEEZE_SNEEZE_H
