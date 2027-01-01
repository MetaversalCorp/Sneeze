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

#ifndef SNEEZE_STORAGE_STORAGE_H
#define SNEEZE_STORAGE_STORAGE_H

namespace SNEEZE
{
   class ENGINE;
   class CONTAINER;
   class UNIT;
   class ISTORAGE_IMPL;

   // ---------------------------------------------------------------------------
   // eSILO_SCOPE - selects one of the four storage units within a SILO.
   // ---------------------------------------------------------------------------

   enum eSILO_SCOPE
   {
      kSILO_SCOPE_PERMANENT_ORG       = 0,
      kSILO_SCOPE_PERMANENT_CONTAINER = 1,
      kSILO_SCOPE_TEMPORARY_ORG       = 2,
      kSILO_SCOPE_TEMPORARY_CONTAINER = 3,
      kSILO_SCOPE_COUNT               = 4,

      // The same four in a silo that has no container.

      kSILO_SCOPE_PERMANENT_DEVICE    = kSILO_SCOPE_PERMANENT_ORG,
      kSILO_SCOPE_PERMANENT_USER      = kSILO_SCOPE_PERMANENT_CONTAINER,
      kSILO_SCOPE_TEMPORARY_DEVICE    = kSILO_SCOPE_TEMPORARY_ORG,
      kSILO_SCOPE_TEMPORARY_USER      = kSILO_SCOPE_TEMPORARY_CONTAINER,
   };

   // ---------------------------------------------------------------------------
   // SILO - groups four UNITs.
   //
   // A container's silo is the handle passed to both WASM host functions and the
   // inspector. A silo with no container holds what the engine or the host
   // application itself remembers: two units for the device, shared by all of
   // its users, and two for one user.
   // ---------------------------------------------------------------------------

   class SILO
   {
   public:
      SILO (ISTORAGE_IMPL* pIStorage_Impl, CONTAINER* pContainer);
      SILO (ISTORAGE_IMPL* pIStorage_Impl, const std::string& sPath_Permanent, const std::string& sPath_Temporary, const std::string& sUser);
      ~SILO ();

      void Initialize ();

      // --- Identity ---
      //
      // With no container, Container is null and DisplayName is the user.

      std::string DisplayName () const;
      CONTAINER*  Container   () const;

      // --- Path-based API ---
      //
      // Get and Has never change the document. Set and Remove ignore a path that
      // cannot be read: an array index that is not a number or is too large, or
      // too many levels.

      nlohmann::json  Get    (eSILO_SCOPE eScope, const std::string& sPath) const;
      void            Set    (eSILO_SCOPE eScope, const std::string& sPath, const nlohmann::json& jValue);
      void            Remove (eSILO_SCOPE eScope, const std::string& sPath);
      bool            Has    (eSILO_SCOPE eScope, const std::string& sPath) const;

      // --- Bulk ---

      std::string     Json (eSILO_SCOPE eScope) const;
      void            Json (eSILO_SCOPE eScope, const std::string& sJson);

      // --- Reference counting (WASM + inspector attachments) ---

      void     Attach ();
      void     Detach ();

      // --- Paths ---

      std::string Path     (eSILO_SCOPE eScope) const;
      std::string Filename (eSILO_SCOPE eScope, const std::string& sExt = "") const;
      std::string Pathname (eSILO_SCOPE eScope, const std::string& sExt = "") const;

   private:
      class Impl;
      Impl* m_pImpl;
   };

   // ---------------------------------------------------------------------------
   // IENUM_SILO - enumeration callback interface.
   //
   // Implement to receive SILO pointers during Silo_Enum().
   // ---------------------------------------------------------------------------

   class IENUM_SILO
   {
   public:
      virtual ~IENUM_SILO () {}
      virtual void OnSilo (SILO* pSilo) = 0;
   };

   // ---------------------------------------------------------------------------
   // STORAGE - persistent per-persona/per-org/per-container JSON document store.
   //
   // Analogous to localStorage/sessionStorage in a web browser. Each container
   // gets four independent JSON document stores (organization permanent/temporary,
   // container permanent/temporary). Data is stored as JSON files on disk.
   //
   // Consumers:
   //   1. WASM modules - scoped to their own four storage units
   //   2. Inspector - omniscient, browsable, request/release pattern
   //   3. The engine and the host application - each a silo of its own, with no
   //      container
   //
   // Caching: UNITs are loaded on demand and evicted when no longer referenced.
   // Crash durability: JSONL changelog appended on every mutation.
   // ---------------------------------------------------------------------------

   class STORAGE
   {
   public:

      // -----------------------------------------------------------------------
      // STORAGE public API
      // -----------------------------------------------------------------------

      explicit STORAGE (ENGINE* pEngine);
      ~STORAGE ();

      bool Initialize ();

      // --- Container lifecycle ---

      SILO*   Silo_Open  (CONTAINER* pContainer);
      void    Silo_Close (CONTAINER* pContainer, SILO* pSilo);

      // Containers' silos only.
      void    Silo_Enum  (IENUM_SILO* pEnum);

      // --- Without a container ---
      //
      // The device's units are in a Storage folder in each of the two folders
      // given, and the user's in sUser/Storage in each. Nothing is told when the
      // silo opens, changes, or closes.

      SILO*   Silo_Open  (const std::string& sPath_Permanent, const std::string& sPath_Temporary, const std::string& sUser);
      void    Silo_Close (SILO* pSilo);

   private:
      class Impl;
      Impl* m_pImpl;

   };
}
#endif // SNEEZE_STORAGE_STORAGE_H
