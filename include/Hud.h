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

#ifndef SNEEZE_HUD_H
#define SNEEZE_HUD_H

#include "Typing.h"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>

namespace SNEEZE
{
   class ENGINE;

   namespace DEP
   {
      struct UI_PICTURE;
   }

   // ------------------------------------------------------------------------
   // IHUD -- the host's side of a HUD.
   // ------------------------------------------------------------------------

   class IHUD
   {
   public:
      virtual ~IHUD () = default;

      // There is something for HUD::Event_Take. Called on the compositor thread,
      // so the host only wakes its own thread here.
      virtual void OnHudEvent () = 0;
   };

   // ------------------------------------------------------------------------
   // HUD -- what a tab shows over its scene.
   //
   // The host creates one for each tab and hands it to the tab's viewport
   // (VIEWPORT::Hud) before activating it. It outlives the viewport, so what it
   // holds survives a reload. A viewport that is given none draws none. Delete
   // it once the context has closed and before the engine.
   //
   // Any thread can call it, except where noted. Only Update runs RmlUi, and
   // only when the RmlUi lock is free; everything else works from the last
   // picture Update published.
   //
   // DISPLAY is the HUD as one renderer draws it: it lives and dies with the
   // renderer, on the compositor thread, and reads the HUD it shows.
   // ------------------------------------------------------------------------

   class HUD
   {
   public:
      class CONTENT;
      class DISPLAY;
      class SKIN;

      static constexpr float ZOOM_MIN   = 0.5f;
      static constexpr float ZOOM_MAX   = 2.0f;
      static constexpr float EXTENT_MIN = 0.2f;
      static constexpr float EXTENT_MAX = 1.0f;

      // Something the user did to what the host put in the HUD: the element's
      // name, and its new value when it has one.
      struct EVENT
      {
         std::string    sId;
         nlohmann::json jValue;
      };

      explicit HUD (ENGINE* pEngine, IHUD* pHost = nullptr);
      ~HUD ();

      HUD & operator=(HUD const  & rhs)   = delete;
      HUD & operator=(HUD       && rhs)   = delete;
      HUD            (HUD const  & other) = delete;
      HUD            (HUD       && other) = delete;

      // --- The host's content ---
      //
      // Content gives one piece of what the HUD shows, by name: a window
      // ("window.<name>"), or the times in the quick menu ("time"), in place of
      // what it had, or, added to what it had, the values controls show ("value")
      // and the parts of the drawer ("drawer"). Two more are the compositor's:
      // what a search has found ("search"), and the fabric that brings people
      // together here ("copresence"). It is taken up on the next Update. Hud.md
      // has what each of them holds.
      void Content (const std::string& sName, const nlohmann::json& jContent);

      // The oldest event not yet taken. False when there is none.
      bool Event_Take (EVENT& Event);

      // Opens a window by name ("details" in the drawer, and not as a window), or
      // the drawer with the URL ready to be typed over. While the HUD is off, that
      // alone is shown, until it is closed.
      void Window_Open  (const std::string& sWindow);
      void Address_Open ();

      // Brings out the main menu, or puts it away, as its button does. Nothing
      // while the HUD is off.
      void Menu_Toggle  ();

      // What the user did in the search box and in what a fabric put here, oldest
      // first. It is for the scene's fabrics, and the compositor's to take, so the
      // host never sees it.
      bool Scene_Take (EVENT& Event);

      // --- The user's settings ---
      //
      // Kept in ENGINE::CONFIG, so they are the same in every tab.

      // The size of everything 2D, on top of the display's own scale.
      void  Zoom (float fZoom);
      float Zoom () const;

      // The HUD's rectangle, as shares of the window's width and height. It is
      // always centered.
      void  Extent (float fExtentX, float fExtentY);
      float ExtentX () const;
      float ExtentY () const;

      // Seconds since the HUD was created.
      double Elapsed () const;

      // Closes everything that is open. What the user has set stays.
      void Close_All ();

      // --- Input ---

      // The mouse as it is now, nX and nY in window pixels, and the wheel's
      // notches since the last call. True when the HUD takes it, so the scene
      // must not: the pointer is on something the HUD draws, or a button that
      // went down there is still held. A button that went down on the scene
      // stays the scene's until it is let go.
      bool Input_Mouse (int nX, int nY, float fScrollY, bool bLeft, bool bRight);

      // True when the HUD takes it: a field in it has the focus, or it is Escape
      // and something is open that Escape closes.
      bool Input_Keystroke (const KEYSTROKE& Keystroke);

      // The field in the HUD that has the keyboard. While there is one the keys
      // are the HUD's, and the scene must not have them.
      FIELD Field () const;
      bool  IsKeyboard () const;

      // For as long as the HUD has the pointer.
      eCURSOR Cursor () const;

      // --- Compositor thread ---

      // Each frame, for a window of this size in pixels. bShow false hides the
      // HUD, which then takes no input, except for what the host has opened in
      // it. True when there is something to draw.
      bool Update (bool bShow, int nWidth, int nHeight, float fDisplayScale);

      // How far what the HUD has along an edge is from the window's top or bottom,
      // pixels, whether or not the HUD is on.
      float Inset (int nHeight, float fDisplayScale) const;

      // Whether the made-up content is shown.
      bool IsSample () const;

      // The last picture published, or null before the first.
      std::shared_ptr<const DEP::UI_PICTURE> Picture () const;

      // Where the solid object is on screen, so the pointer can be on it: x and y
      // of each corner of a convex outline, in window pixels.
      void Solid (const std::vector<float>& afOutline);

   private:
      class Impl;
      Impl* m_pImpl;
   };
}

#endif // SNEEZE_HUD_H
