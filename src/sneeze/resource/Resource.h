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

#ifndef SNEEZE_RESOURCE_H
#define SNEEZE_RESOURCE_H

#include "Types.h"
#include "gltf/Gltf.h"

#include <chrono>
#include <string>
#include <vector>

// How long an unused resource is kept for reuse, and how much memory unused
// resources may take before the oldest are freed early.
#define RESOURCE_RETAIN_SEC      60
#define RESOURCE_MEMORY_MAX_MB   1024

// How long a failed load waits before it is tried again.
#define RESOURCE_RETRY_SEC       30

// After a session-bearing tile fetch is refused, the tileset that issued the
// session is fetched again at most this often. A root tileset request is the
// billed call, so a session that is refused again must not refetch every frame.
#define SESSION_REFRESH_SEC      60

namespace SNEEZE
{
   class ENGINE;
   class CACHE;
   class RESOURCE_LOAD;
   struct GLTF_RENDER_MODEL;
   struct TILESET;

   // How a file is read: by its content (a 3D Tiles tileset JSON becomes a
   // tileset, a glTF/GLB or the GLB inside a b3dm becomes a model, anything
   // else a texture), as 3D Tiles content (the same, but every glTF material
   // is lit), as a VRMA animation, or as bytes (a file another resource
   // names, such as a glTF's .bin or image).
   enum eRESOURCE_READ
   {
      kRESOURCE_READ_CONTENT,
      kRESOURCE_READ_TILE,
      kRESOURCE_READ_ANIMATION,
      kRESOURCE_READ_BYTES,
   };

   enum eRESOURCE_KIND
   {
      kRESOURCE_KIND_TEXTURE,                // decoded RGBA8 image
      kRESOURCE_KIND_MODEL,                  // glTF/GLB render model
      kRESOURCE_KIND_TILESET,                // parsed 3D Tiles tileset (see Tileset.h)
      kRESOURCE_KIND_ANIMATION,              // a parsed VRMA file (the source of a retarget)
      kRESOURCE_KIND_RETARGET,               // a VRMA animation retargeted onto one model
      kRESOURCE_KIND_BYTES,                  // a file's bytes, unparsed
   };

   // ---------------------------------------------------------------------------
   // RESOURCE -- one built, immutable, in-memory resource. Created and freed
   // only by RESOURCE_MANAGER; everyone else reads it through a const pointer
   // obtained from a hold, valid while the hold has it.
   // ---------------------------------------------------------------------------

   struct RESOURCE
   {
      eRESOURCE_KIND                         eKind              = kRESOURCE_KIND_TEXTURE;
      uint64_t                               qwSerial           = 0;           // engine-wide, never reused

      uint8_t*                               pbPixel            = nullptr;     // TEXTURE
      DIM2                                   dim                = { 0, 0 };    // TEXTURE
      GLTF_RENDER_MODEL*                     pModel             = nullptr;     // MODEL
      TILESET*                               pTileset           = nullptr;     // TILESET
      std::vector<uint8_t>*                  paBytes            = nullptr;     // BYTES
      DEP::GLTF_MODEL*                       pGltf              = nullptr;     // ANIMATION
      DEP::GLTF_ANIMATION*                   pAnimation         = nullptr;     // RETARGET, once built
      uint64_t                               qwSerial_Model     = 0;           // RETARGET source model
      uint64_t                               qwSerial_Animation = 0;           // RETARGET source animation

      // Manager bookkeeping, under the manager's lock.
      std::string                            sKey;                             // reuse index key; empty when never reused
      bool                                   bReady             = true;        // false while a RETARGET builds, or after it failed
      int                                    nRef               = 0;
      size_t                                 nBytes             = 0;           // memory estimate
      std::chrono::steady_clock::time_point  tpRelease;                        // when nRef last fell to 0
   };

   // ---------------------------------------------------------------------------
   // RESOURCE_HOLD -- one user's claim on one resource (the compositor keeps one
   // per node and slot). Holds the resource (one reference) once it is built,
   // and until then the load it waits on.
   // ---------------------------------------------------------------------------

   struct RESOURCE_HOLD
   {
      RESOURCE_LOAD*                         pLoad              = nullptr;
      RESOURCE*                              pResource          = nullptr;
      CACHE*                                 pCache             = nullptr;     // what was asked for
      std::string                            sUrl;
      eRESOURCE_READ                         eRead              = kRESOURCE_READ_CONTENT;
      bool                                   bLocal             = false;       // the asker may read local files
      uint64_t                               nFrame             = 0;           // the holder's last frame that asked
   };

   // ---------------------------------------------------------------------------
   // RESOURCE_MANAGER -- engine singleton that turns resource files into
   // in-memory resources and keeps them while they are used.
   //
   // A caller asks for a resource every frame it wants it (Want). The first ask
   // starts a load and returns nothing; later asks return nothing until the
   // resource is built, then return it. A load opens the file through the
   // asker's container cache, reads it and closes it at once, then builds the
   // resource on a RESOURCE agent. Concurrent asks for the same cache, URL and
   // read join one load. A file whose asset index, creation time and size match
   // an existing resource reuses that resource instead of building another.
   //
   // A resource no hold has is kept RESOURCE_RETAIN_SEC for reuse, or less when
   // unused resources pass RESOURCE_MEMORY_MAX_MB. Resources are freed only in
   // Frame_End (on the compositor thread, between frames) and at shutdown.
   //
   // Want, Want_Retarget, Release and Frame_End belong to the compositor thread.
   // Own, Own_Release and Cache_Close may be called from any thread. The
   // manager's lock is never held while calling into the network.
   // ---------------------------------------------------------------------------

   class RESOURCE_MANAGER
   {
   public:
      explicit RESOURCE_MANAGER (ENGINE* pEngine);
      ~RESOURCE_MANAGER ();

      bool               Initialize    ();

      // bLocal lets a file:// URL be read (see CACHE::File_Open). The files a
      // resource names inherit it only when that resource is local itself.
      const RESOURCE*    Want          (RESOURCE_HOLD& Hold, CACHE* pCache, const std::string& sUrl, eRESOURCE_READ eRead, bool bLocal = false);
      const RESOURCE*    Want_Retarget (RESOURCE_HOLD& Hold, const RESOURCE* pModel, const RESOURCE* pAnimation);
      void               Release       (RESOURCE_HOLD& Hold);
      void               Frame_End     ();

      // True while the load this hold waits on has failed (a later Want tries
      // it again once RESOURCE_RETRY_SEC has passed).
      bool               IsFailed      (const RESOURCE_HOLD& Hold);

      // A tile URL carrying this session was refused (HTTP 400). The compositor
      // reads the pending sessions once a frame and refetches the tileset that
      // issued them. Safe from a fetch-completion thread.
      void               Session_Fail  (const std::string& sSession);
      void               Session_Take  (std::vector<std::string>& aSession);

      // True when sUrl has not been refetched in the last SESSION_REFRESH_SEC.
      // The call records the refetch.
      bool               Session_Refresh (const std::string& sUrl);

      // A model built outside the manager (a preview, or bytes handed to a node).
      // Returns it as a resource the caller holds one reference to.
      const RESOURCE*    Own           (GLTF_RENDER_MODEL* pModel);
      void               Own_Release   (const RESOURCE* pResource);

      // Cancels the loads that use pCache and returns once none of them can
      // touch it again. Called before the cache closes.
      void               Cache_Close   (CACHE* pCache);

      class Impl;

   private:
      Impl*              m_pImpl;
   };
}

#endif // SNEEZE_RESOURCE_H
