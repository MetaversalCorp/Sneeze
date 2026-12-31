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

#ifndef SNEEZE_NETWORK_LOCALFILE_H
#define SNEEZE_NETWORK_LOCALFILE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace SNEEZE
{
   enum eLOCAL_READ
   {
      kLOCAL_READ_OK,
      kLOCAL_READ_REFUSED,       // outside the scope, or not a path the engine reads
      kLOCAL_READ_MISSING,       // inside the scope, but there is no such file
      kLOCAL_READ_OVERFLOW,      // larger than the caller's ceiling
      kLOCAL_READ_FAILED,        // could not be read, or the sink stopped it
   };

   // Receives a local file's bytes in order. False stops the read.
   typedef std::function<bool (const uint8_t* pData, size_t nSize)> FN_LOCAL_SINK;

   // ---------------------------------------------------------------------------
   // LOCAL_SCOPE -- the part of the disk one context may read.
   //
   // A context opened from a file:// URL gets one scope: the folder holding
   // that file and everything beneath it. Every other context has none, and a
   // file:// URL opened without a scope is refused (see CACHE::File_Open).
   //
   // A path is percent-decoded and its dot segments collapsed before it is
   // compared, and nothing outside the folder is touched. The file is then
   // opened and the place the open handle really is, after every link, is
   // compared again. Reads only. Immutable once made, so any thread may use it.
   //
   // Windows reads file:///C:/folder/file and file://server/share/file; other
   // platforms read file:///folder/file. A query or fragment is ignored.
   // ---------------------------------------------------------------------------

   class LOCAL_SCOPE : public std::enable_shared_from_this<LOCAL_SCOPE>
   {
   public:
      // True when sUrl's scheme is "file", in any case.
      static bool IsFile (const std::string& sUrl);

      // The scope of a context opened from sUrl. Null when sUrl is not a
      // file:// URL this platform reads or its folder does not exist.
      static std::shared_ptr<const LOCAL_SCOPE> Create (const std::string& sUrl);

      // The media type a file's extension suggests, or empty.
      static std::string ContentType (const std::string& sUrl);

      // True when sUrl names a file inside the folder, judged by its path
      // alone. Touches nothing on disk.
      bool Allows (const std::string& sUrl) const;

      // Reads the file sUrl names. nSizeMax 0 is no ceiling. An empty fnSink
      // only checks the file and reports its size.
      eLOCAL_READ Read (const std::string& sUrl, uint64_t nSizeMax, const FN_LOCAL_SINK& fnSink, uint64_t& nSize, std::string& sError) const;

      // Read into memory.
      bool Read (const std::string& sUrl, uint64_t nSizeMax, std::vector<uint8_t>& aData) const;

      // A hold that may outlive the context (a queued fetch). Null for null.
      static std::shared_ptr<const LOCAL_SCOPE> Share (const LOCAL_SCOPE* pScope);

   private:
      LOCAL_SCOPE () {}

      std::string                m_sRoot;          // "C:" or "\\server" on Windows, empty elsewhere
      std::vector<std::string>   m_asFolder;       // the folder's decoded segments, as the URL gave them
      std::vector<std::string>   m_asFile;         // the opened file's decoded segments
      std::string                m_sFolder_Real;   // the folder after every link
      std::string                m_sFile_Real;     // the opened file after every link
   };
}

#endif // SNEEZE_NETWORK_LOCALFILE_H
