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
   class HUD;
   class DESKTOP;
   class ICONTEXT;
   class IVIEWPORT;

   namespace DEP
   {
      class WASM_RUNTIME;
      class UI_CONTEXT;
      class CAPTURE;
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
#include "Hud.h"
#include "Viewport.h"
#include "Persona.h"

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
   // USER_DEFAULT -- the presentation values the user has set for one primary
   // fabric. They come before what the fabric authors. A value whose flag is
   // false has not been set: it is the fabric's, else the engine's built-in
   // default.
   // ------------------------------------------------------------------------

   struct USER_DEFAULT
   {
      bool  bAmbient     = false;
      float fAmbient     = 0.0f;
      bool  bZoom        = false;
      float fZoom        = 0.0f;
      bool  bSpread      = false;
      float fSpread      = 0.0f;
      bool  bTimeScale   = false;
      float fTimeScale   = 0.0f;
      bool  bTrailLength = false;
      float fTrailLength = 0.0f;
   };

   // ------------------------------------------------------------------------
   // ICONTEXT -- per-context session interface.
   // Passed to ENGINE::Context_Open(). What the primary fabric is, and the
   // inspector's callbacks.
   // ------------------------------------------------------------------------

   class ICONTEXT
   {
   public:
      virtual ~ICONTEXT () = default;

      // The context's primary fabric has loaded, and nothing of it is shown yet.
      // The host fills in User with what the user has set for it. The fabric is
      // null when it could not be loaded. Called on a network thread: the host
      // copies what it needs, and calls nothing that waits.
      virtual void OnPrimaryOpened        (FABRIC*, const std::string& sUrl, USER_DEFAULT& User) {}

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
   };

   // ------------------------------------------------------------------------
   // ENGINE
   // ------------------------------------------------------------------------

   class ENGINE
   {
   public:
      // What the user has chosen for the HUD, whichever skin it has. An item that
      // is not always shown waits for the main menu.
      struct HUD_CHOICE
      {
         float                         fZoom        = 1.0f;    // HUD::ZOOM_MIN to ZOOM_MAX
         float                         fExtentX     = 1.0f;    // HUD::EXTENT_MIN to EXTENT_MAX
         float                         fExtentY     = 1.0f;
         bool                          bColumn      = false;   // True = The taskbar is a column, False = A nub that opens into one
         std::string                   sDialog      = "auto";  // How a window arranges its pages: auto, tabs, tiles, or list
         bool                          bShow_Search  = true;   // True = Always shown, False = Only with the main menu
         bool                          bShow_Quick   = true;
         bool                          bShow_Drawer  = true;
         bool                          bShow_Taskbar = true;
         bool                          bShow_Notices = true;   // True = Shown while the main menu is closed, False = Never
         bool                          bSample       = false;  // True = Made-up content stands in for what fabrics will supply, False = None of it
      };

      // The user's settings for the engine. The engine keeps them in its own
      // storage: Initialize reads them, and SetConfig saves what changed.
      struct CONFIG
      {
         bool                          bGuides_Body  = false;  // True = Draw body guides (axes, equator, meridians, barycenter line) around bodies, False = Hides them
         bool                          bGuides_Orbit = false;  // True = Draw orbit guides (major and minor axes, focus +Y, normal) for a star system's children, False = Hides them
         bool                          bLabels_Body  = true;   // True = Draw each body's name over a short tick above it, False = Hides them
         bool                          bHud          = true;   // True = Draw the HUD over the scene of each viewport that has one, False = Hides it, except for what the host opens in it
         float                         fMoveScale    = 1.0f;   // Key travel multiplier. The host passes it to each viewport (VIEWPORT::Input_MoveScale)
         HUD_CHOICE                    Hud;
      };

   public:
      static constexpr const char* sFOLDER_PERSISTENT = "Persistent";
      static constexpr const char* sFOLDER_TRANSITORY = "Transitory";

      // The one user there is until there are identities: the name of the user's
      // folder in the engine's folder and in the host application's. A user's name
      // is 12 hex digits, as a persona's is in the cache, but the two are not the
      // same: one user can have many personas.
      static constexpr const char* sUSER_DEFAULT      = "000000000000";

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
      // engine-side calls are safe. Ui_TryLock never waits: false means another
      // thread has it, and true is ended by Ui_Unlock like Ui_Lock.
      static void Ui_Lock    ();
      static bool Ui_TryLock ();
      static void Ui_Unlock  ();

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

      //
      // Path_Session is this run's own folder. It is deleted at shutdown, or at
      // the next startup after a crash, so the host application's temporary
      // storage can go in it.

      const std::string&       Path_Persistent () const;
      const std::string&       Path_Session () const;

      // --- Subsystems ---

      persona::PERSONA*        Persona () const;
      DEP::WASM_RUNTIME*       Wasm_Runtime () const;
      DEP::UI_CONTEXT*         Ui_Context () const;
      DEP::CAPTURE*            Capture () const;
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
