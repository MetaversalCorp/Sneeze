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

#ifndef SNEEZE_UI_FILE_H
#define SNEEZE_UI_FILE_H

#include <cstdint>
#include <string>
#include <vector>

namespace SNEEZE
{
   class LOCAL_SCOPE;

   namespace DEP
   {
      // Wraps RmlUi's process-global file interface. While no panel is bound,
      // every open is passed through, so the host can still load fonts and
      // chrome. While a panel is bound, disk reads go through that panel's
      // local scope, or are refused.
      void Ui_File_Install   ();
      void Ui_File_Uninstall ();
      void Ui_File_Bind      (const std::string& sUrl_Fabric, const LOCAL_SCOPE* pLocal_Scope);
      void Ui_File_Unbind    ();
      bool Ui_File_Read      (const std::string& sSource, std::vector<uint8_t>& aData);
   }
}

#endif
