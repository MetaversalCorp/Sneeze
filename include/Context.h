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

#ifndef SNEEZE_CONTEXT_H
#define SNEEZE_CONTEXT_H

namespace SNEEZE
{
   class CONSOLE;
   class MSF;
   class NETWORK;
   class STORAGE;
   class SCENE;
   class VIEWPORT;
   class FABRIC;
   class LOCAL_SCOPE;

   class CONTEXT
   {
   public:

      enum eSESSION
      {
         kSESSION_PERSISTENT,
         kSESSION_TRANSITORY,
      };

      CONTEXT (ENGINE* pEngine, ICONTEXT* pHost, eSESSION kSession, bool bReset, const std::string& sPath_Permanent, const std::string& sPath_Temporary);

      CONTEXT & operator= (CONTEXT const  & rhs)   = delete;
      CONTEXT & operator= (CONTEXT       && rhs)   = delete;
      CONTEXT             (CONTEXT const  & other) = delete;
      CONTEXT             (CONTEXT       && other) = delete;
      ~CONTEXT            ();

      bool Initialize (const std::string& sUrl);

      void  Logout ();
      void  Clear  ();
      void  Reset  ();
      
      // Accessors
      ICONTEXT*           Host            () const;
      ENGINE*             Engine          () const;
      CONSOLE*            Console         () const;
      NETWORK*            Network         () const;
      STORAGE*            Storage         () const;
      DEP::WASM_RUNTIME*  Wasm_Runtime    () const;
      VIEWPORT*           Viewport        () const;
      SCENE*              Scene           () const;

      const std::string&  Path_Permanent  () const;
      const std::string&  Path_Temporary  () const;

      const std::string&  Key_Reset       () const;

      // Internal functions
      CONTAINER*          Container_Open  (MSF* pMsf);
      void                Container_Close (CONTAINER* pContainer);

      // The folder this context may read local files from. Null unless the
      // context was opened from a file:// URL.
      const LOCAL_SCOPE*  Local_Scope     () const;

      // Serializes the compositor's use of live nodes with Node_Close. One frame
      // walks every container in the context, so the lock lives here rather than
      // on a single container. Recursive: a node's destructor closes its children.
      void                Live_Lock ();
      void                Live_Unlock ();

   private:
      class Impl;
      Impl* m_pImpl;
   };
}

#endif // SNEEZE_CONTEXT_H
