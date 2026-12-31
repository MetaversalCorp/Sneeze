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

#include "LocalFile.h"
#include "context/scene/UrlResolve.h"

#include <cstdlib>

#ifdef _WIN32
   #ifndef NOMINMAX
      #define NOMINMAX
   #endif
   #ifndef WIN32_LEAN_AND_MEAN
      #define WIN32_LEAN_AND_MEAN
   #endif
   #include <windows.h>
#else
   #include <cerrno>
   #include <fcntl.h>
   #include <sys/stat.h>
   #include <unistd.h>
#endif

using namespace SNEEZE;

#define LOCAL_CHUNK_BYTES   65536

namespace
{
   // A decoded file:// path: the root it hangs from and the segments below it.
   struct LOCAL_PATH
   {
      std::string                sRoot;
      std::vector<std::string>   asSegment;
   };

   bool IsAlpha (char cChar)
   {
      return (cChar >= 'a'  &&  cChar <= 'z')  ||  (cChar >= 'A'  &&  cChar <= 'Z');
   }

   bool IsDigit (char cChar)
   {
      return cChar >= '0'  &&  cChar <= '9';
   }

   std::string Lower (std::string sText)
   {
      for (char& cChar : sText)
      {
         if (cChar >= 'A'  &&  cChar <= 'Z')
            cChar = static_cast<char> (cChar - 'A' + 'a');
      }

      return sText;
   }

   int HexValue (char cChar)
   {
      int nValue = -1;

      if (IsDigit (cChar))
         nValue = cChar - '0';
      else if (cChar >= 'a'  &&  cChar <= 'f')
         nValue = cChar - 'a' + 10;
      else if (cChar >= 'A'  &&  cChar <= 'F')
         nValue = cChar - 'A' + 10;

      return nValue;
   }

   // One path segment, percent-decoded. A segment may not smuggle in a
   // separator or a control character.
   bool Segment_Decode (const std::string& sIn, std::string& sOut)
   {
      bool bResult = true;

      sOut.clear ();

      for (size_t nIz = 0; bResult  &&  nIz < sIn.size (); nIz++)
      {
         unsigned char bChar = static_cast<unsigned char> (sIn[nIz]);

         if (bChar == '%')
         {
            int nHigh = (nIz + 2 < sIn.size ()) ? HexValue (sIn[nIz + 1]) : -1;
            int nLow  = (nIz + 2 < sIn.size ()) ? HexValue (sIn[nIz + 2]) : -1;

            bResult = (nHigh >= 0  &&  nLow >= 0);
            bChar   = bResult ? static_cast<unsigned char> ((nHigh << 4) | nLow) : 0;
            nIz    += 2;
         }

         if (bResult)
            bResult = (bChar >= 0x20  &&  bChar != 0x7F  &&  bChar != '/');

         if (bResult)
            sOut += static_cast<char> (bChar);
      }

      return bResult;
   }

#ifdef _WIN32
   std::wstring Wide (const std::string& sText)
   {
      std::wstring wsResult;
      int          nLength = sText.empty () ? 0 : MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, sText.data (), static_cast<int> (sText.size ()), nullptr, 0);

      if (nLength > 0)
      {
         wsResult.resize (nLength);
         MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, sText.data (), static_cast<int> (sText.size ()), &wsResult[0], nLength);
      }

      return wsResult;
   }

   std::string Narrow (const std::wstring& wsText)
   {
      std::string sResult;
      int         nLength = wsText.empty () ? 0 : WideCharToMultiByte (CP_UTF8, 0, wsText.data (), static_cast<int> (wsText.size ()), nullptr, 0, nullptr, nullptr);

      if (nLength > 0)
      {
         sResult.resize (nLength);
         WideCharToMultiByte (CP_UTF8, 0, wsText.data (), static_cast<int> (wsText.size ()), &sResult[0], nLength, nullptr, nullptr);
      }

      return sResult;
   }

   bool IsDrive (const std::string& sSegment)
   {
      return sSegment.size () == 2  &&  IsAlpha (sSegment[0])  &&  sSegment[1] == ':';
   }

   // A server name and nothing else: no port, user, or device namespace.
   bool IsServer (const std::string& sServer)
   {
      bool bResult = !sServer.empty ()  &&  sServer.find_first_not_of ('.') != std::string::npos;

      for (char cChar : sServer)
         bResult = bResult  &&  (IsAlpha (cChar)  ||  IsDigit (cChar)  ||  cChar == '-'  ||  cChar == '.'  ||  cChar == '_'  ||  cChar == '@');

      return bResult;
   }

   // Names Windows reads as something other than the file they spell: streams,
   // wildcards, trailing dots and spaces, and the DOS devices.
   bool Segment_IsPlain (const std::string& sSegment)
   {
      bool bResult = !sSegment.empty ()  &&  sSegment.find_first_of ("\\:*?\"<>|") == std::string::npos
                  &&  sSegment.back () != '.'  &&  sSegment.back () != ' '  &&  !Wide (sSegment).empty ();

      if (bResult)
      {
         std::string sStem = Lower (sSegment.substr (0, sSegment.find ('.')));

         while (!sStem.empty ()  &&  sStem.back () == ' ')
            sStem.pop_back ();

         if (sStem == "con"  ||  sStem == "prn"  ||  sStem == "aux"  ||  sStem == "nul"  ||  sStem == "conin$"  ||  sStem == "conout$")
            bResult = false;
         else if (sStem.compare (0, 3, "com") == 0  ||  sStem.compare (0, 3, "lpt") == 0)
         {
            std::string sNumber = sStem.substr (3);

            // One digit, or a superscript one, two or three.
            if ((sNumber.size () == 1  &&  IsDigit (sNumber[0]))  ||  sNumber == "\xC2\xB9"  ||  sNumber == "\xC2\xB2"  ||  sNumber == "\xC2\xB3")
               bResult = false;
         }
      }

      return bResult;
   }

   bool Same (const std::string& sLeft, const std::string& sRight)
   {
      bool bResult = (sLeft == sRight);

      if (!bResult)
      {
         std::wstring wsLeft  = Wide (sLeft);
         std::wstring wsRight = Wide (sRight);

         bResult = !wsLeft.empty ()  &&  !wsRight.empty ()
                &&  CompareStringOrdinal (wsLeft.c_str (), static_cast<int> (wsLeft.size ()), wsRight.c_str (), static_cast<int> (wsRight.size ()), TRUE) == CSTR_EQUAL;
      }

      return bResult;
   }

   const char cSEPARATOR = '\\';

   // The extended-length form, so long paths open and Windows takes each name
   // as written.
   std::wstring Native (const std::string& sRoot, const std::vector<std::string>& asSegment)
   {
      std::string sPath = IsDrive (sRoot) ? "\\\\?\\" + sRoot : "\\\\?\\UNC\\" + sRoot.substr (2);

      for (const std::string& sSegment : asSegment)
         sPath += "\\" + sSegment;

      if (asSegment.empty ())
         sPath += "\\";

      return Wide (sPath);
   }

   // Where an open handle really is, after every link and junction.
   std::string Real (HANDLE hFile)
   {
      std::string sResult;
      DWORD       dwLength = GetFinalPathNameByHandleW (hFile, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);

      if (dwLength > 0)
      {
         std::wstring wsPath (dwLength, L'\0');

         dwLength = GetFinalPathNameByHandleW (hFile, &wsPath[0], dwLength, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);

         if (dwLength > 0  &&  dwLength < wsPath.size ())
         {
            wsPath.resize (dwLength);
            sResult = Narrow (wsPath);
         }
      }

      return sResult;
   }

   std::string Real (const std::string& sRoot, const std::vector<std::string>& asSegment, bool bFolder)
   {
      std::string sResult;
      HANDLE      hFile = CreateFileW (Native (sRoot, asSegment).c_str (), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);

      if (hFile != INVALID_HANDLE_VALUE)
      {
         BY_HANDLE_FILE_INFORMATION Information;

         if (GetFileType (hFile) == FILE_TYPE_DISK  &&  GetFileInformationByHandle (hFile, &Information)  &&  ((Information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == bFolder)
            sResult = Real (hFile);

         CloseHandle (hFile);
      }

      return sResult;
   }
#else
   bool Segment_IsPlain (const std::string& sSegment)
   {
      return !sSegment.empty ();
   }

   bool Same (const std::string& sLeft, const std::string& sRight)
   {
      return sLeft == sRight;
   }

   const char cSEPARATOR = '/';

   std::string Native (const std::string& sRoot, const std::vector<std::string>& asSegment)
   {
      std::string sPath = sRoot;

      for (const std::string& sSegment : asSegment)
         sPath += "/" + sSegment;

      return sPath.empty () ? std::string ("/") : sPath;
   }

   std::string Real (const std::string& sPath)
   {
      std::string sResult;
      char*       pszReal = realpath (sPath.c_str (), nullptr);

      if (pszReal)
      {
         sResult = pszReal;
         free (pszReal);
      }

      return sResult;
   }

   std::string Real (const std::string& sRoot, const std::vector<std::string>& asSegment, bool bFolder)
   {
      std::string sResult = Real (Native (sRoot, asSegment));
      struct stat Status;

      if (!sResult.empty ()  &&  (stat (sResult.c_str (), &Status) != 0  ||  (bFolder ? !S_ISDIR (Status.st_mode) : !S_ISREG (Status.st_mode))))
         sResult.clear ();

      return sResult;
   }
#endif

   // Decodes sUrl into the path of one file.
   bool Path_Parse (const std::string& sUrl, LOCAL_PATH& Path)
   {
      UrlResolve::PARTS Parts   = UrlResolve::Parse (sUrl);
      bool              bResult = Parts.bScheme  &&  Lower (Parts.sScheme) == "file"  &&  !Parts.sPath.empty ()  &&  Parts.sPath[0] == '/';
      bool              bLocal  = Parts.sAuthority.empty ()  ||  Lower (Parts.sAuthority) == "localhost";
      size_t            nFixed  = 0;     // leading segments ".." may not climb out of

      Path = LOCAL_PATH ();

#ifdef _WIN32
      if (bResult  &&  !bLocal)
      {
         if (IsDrive (Parts.sAuthority))
            Path.sRoot = Parts.sAuthority;
         else if (IsServer (Parts.sAuthority))
         {
            Path.sRoot = "\\\\" + Parts.sAuthority;
            nFixed     = 1;
         }
         else bResult = false;
      }
#else
      bResult = bResult  &&  bLocal;
#endif

      size_t nStart = 1;

      while (bResult  &&  nStart <= Parts.sPath.size ())
      {
         size_t      nSlash = Parts.sPath.find ('/', nStart);
         bool        bLast  = (nSlash == std::string::npos);
         std::string sSegment;

         bResult = Segment_Decode (Parts.sPath.substr (nStart, bLast ? std::string::npos : nSlash - nStart), sSegment);

         // A path that ends in a separator or a dot segment names a folder.
         if (bResult  &&  bLast  &&  (sSegment.empty ()  ||  sSegment == "."  ||  sSegment == ".."))
            bResult = false;

         if (bResult)
         {
#ifdef _WIN32
            if (Path.sRoot.empty ())
            {
               bResult    = IsDrive (sSegment)  &&  !bLast;
               Path.sRoot = sSegment;
            }
            else
#endif
            if (sSegment == "..")
            {
               bResult = (Path.asSegment.size () > nFixed);

               if (bResult)
                  Path.asSegment.pop_back ();
            }
            else if (!sSegment.empty ()  &&  sSegment != ".")
            {
               bResult = Segment_IsPlain (sSegment);

               if (bResult)
                  Path.asSegment.push_back (sSegment);
            }
         }

         nStart = bLast ? Parts.sPath.size () + 1 : nSlash + 1;
      }

      return bResult  &&  Path.asSegment.size () > nFixed;
   }

   bool Inside (const std::string& sFolder, const std::string& sPath)
   {
      std::string sPrefix = sFolder;

      if (sPrefix.empty ()  ||  sPrefix.back () != cSEPARATOR)
         sPrefix += cSEPARATOR;

      return !sFolder.empty ()  &&  sPath.size () > sPrefix.size ()  &&  Same (sPath.substr (0, sPrefix.size ()), sPrefix);
   }
}

bool LOCAL_SCOPE::IsFile (const std::string& sUrl)
{
   return UrlResolve::IsFile (sUrl);
}

std::shared_ptr<const LOCAL_SCOPE> LOCAL_SCOPE::Create (const std::string& sUrl)
{
   std::shared_ptr<const LOCAL_SCOPE> pResult;
   LOCAL_PATH                         Path;

   if (IsFile (sUrl)  &&  Path_Parse (sUrl, Path))
   {
      std::vector<std::string> asFolder (Path.asSegment.begin (), Path.asSegment.end () - 1);
      std::string              sFolder = Real (Path.sRoot, asFolder, true);

      if (!sFolder.empty ())
      {
         std::shared_ptr<LOCAL_SCOPE> pScope (new LOCAL_SCOPE ());

         pScope->m_sRoot        = Path.sRoot;
         pScope->m_asFolder     = asFolder;
         pScope->m_asFile       = Path.asSegment;
         pScope->m_sFolder_Real = sFolder;
         pScope->m_sFile_Real   = Real (Path.sRoot, Path.asSegment, false);

         pResult = pScope;
      }
   }

   return pResult;
}

std::shared_ptr<const LOCAL_SCOPE> LOCAL_SCOPE::Share (const LOCAL_SCOPE* pScope)
{
   return pScope ? pScope->shared_from_this () : std::shared_ptr<const LOCAL_SCOPE> ();
}

std::string LOCAL_SCOPE::ContentType (const std::string& sUrl)
{
   static const char* const aaszType[][2] =
   {
      { "msf",  "application/json"         },
      { "json", "application/json"         },
      { "wasm", "application/wasm"         },
      { "gltf", "model/gltf+json"          },
      { "glb",  "model/gltf-binary"        },
      { "png",  "image/png"                },
      { "jpg",  "image/jpeg"               },
      { "jpeg", "image/jpeg"               },
      { "webp", "image/webp"               },
      { "gif",  "image/gif"                },
      { "bmp",  "image/bmp"                },
      { "txt",  "text/plain"               },
      { "css",  "text/css"                 },
      { "rcss", "text/css"                 },
      { "rml",  "text/xml"                 },
      { "xml",  "text/xml"                 },
      { "html", "text/html"                },
      { "bin",  "application/octet-stream" },
   };

   std::string sResult;
   std::string sPath = UrlResolve::Parse (sUrl).sPath;
   size_t      nDot  = sPath.find_last_of ("./");

   if (nDot != std::string::npos  &&  sPath[nDot] == '.')
   {
      std::string sExtension = Lower (sPath.substr (nDot + 1));

      for (const auto& aszType : aaszType)
      {
         if (sExtension == aszType[0])
            sResult = aszType[1];
      }
   }

   return sResult;
}

bool LOCAL_SCOPE::Allows (const std::string& sUrl) const
{
   LOCAL_PATH Path;
   bool       bResult = Path_Parse (sUrl, Path)  &&  Same (Path.sRoot, m_sRoot)  &&  Path.asSegment.size () > m_asFolder.size ();

   for (size_t nIz = 0; bResult  &&  nIz < m_asFolder.size (); nIz++)
      bResult = Same (Path.asSegment[nIz], m_asFolder[nIz]);

   return bResult;
}

eLOCAL_READ LOCAL_SCOPE::Read (const std::string& sUrl, uint64_t nSizeMax, const FN_LOCAL_SINK& fnSink, uint64_t& nSize, std::string& sError) const
{
   eLOCAL_READ eResult = kLOCAL_READ_REFUSED;
   LOCAL_PATH  Path;

   nSize = 0;
   sError.clear ();

   if (Allows (sUrl)  &&  Path_Parse (sUrl, Path))
   {
      // The file the user opened may itself be a link out of its folder.
      bool bOpened = (Path.asSegment.size () == m_asFile.size ()  &&  Same (Path.asSegment.back (), m_asFile.back ()));

      auto IsInside = [this, bOpened] (const std::string& sReal)
      {
         return Inside (m_sFolder_Real, sReal)  ||  (bOpened  &&  !sReal.empty ()  &&  sReal == m_sFile_Real);
      };

      std::vector<uint8_t> aChunk (LOCAL_CHUNK_BYTES);
      uint64_t             nLength = 0;

#ifdef _WIN32
      HANDLE hFile = CreateFileW (Native (Path.sRoot, Path.asSegment).c_str (), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

      if (hFile == INVALID_HANDLE_VALUE)
      {
         DWORD dwError = GetLastError ();

         eResult = (dwError == ERROR_FILE_NOT_FOUND  ||  dwError == ERROR_PATH_NOT_FOUND) ? kLOCAL_READ_MISSING : kLOCAL_READ_FAILED;
      }
      else
      {
         LARGE_INTEGER Size;

         if (GetFileType (hFile) != FILE_TYPE_DISK  ||  !IsInside (Real (hFile)))
            eResult = kLOCAL_READ_REFUSED;
         else if (!GetFileSizeEx (hFile, &Size))
            eResult = kLOCAL_READ_FAILED;
         else
         {
            nLength = static_cast<uint64_t> (Size.QuadPart);
            eResult = (nSizeMax > 0  &&  nLength > nSizeMax) ? kLOCAL_READ_OVERFLOW : kLOCAL_READ_OK;
         }

         bool bMore = (eResult == kLOCAL_READ_OK  &&  fnSink);

         while (bMore)
         {
            DWORD dwRead = 0;

            if (!ReadFile (hFile, aChunk.data (), static_cast<DWORD> (aChunk.size ()), &dwRead, nullptr))
               eResult = kLOCAL_READ_FAILED;
            else if (dwRead > 0)
            {
               nSize += dwRead;

               if (nSizeMax > 0  &&  nSize > nSizeMax)
                  eResult = kLOCAL_READ_OVERFLOW;
               else if (!fnSink (aChunk.data (), dwRead))
                  eResult = kLOCAL_READ_FAILED;
            }

            bMore = (eResult == kLOCAL_READ_OK  &&  dwRead > 0);
         }

         CloseHandle (hFile);
      }
#else
      std::string sReal = Real (Native (Path.sRoot, Path.asSegment));

      if (sReal.empty ())
         eResult = (errno == ENOENT  ||  errno == ENOTDIR) ? kLOCAL_READ_MISSING : kLOCAL_READ_FAILED;
      else if (IsInside (sReal))
      {
         // O_NONBLOCK keeps a pipe swapped in since the lookup from hanging the open.
         int         nFile = open (sReal.c_str (), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
         struct stat Status;
         struct stat Status_Now;

         if (nFile < 0)
            eResult = (errno == ENOENT) ? kLOCAL_READ_MISSING : kLOCAL_READ_FAILED;
         else
         {
            // The path is looked up again, so a folder swapped for a link
            // between the lookup and the open is caught.
            if (fstat (nFile, &Status) != 0  ||  !S_ISREG (Status.st_mode))
               eResult = kLOCAL_READ_FAILED;
            else if (Real (sReal) != sReal  ||  lstat (sReal.c_str (), &Status_Now) != 0  ||  Status_Now.st_dev != Status.st_dev  ||  Status_Now.st_ino != Status.st_ino)
               eResult = kLOCAL_READ_REFUSED;
            else
            {
               nLength = static_cast<uint64_t> (Status.st_size);
               eResult = (nSizeMax > 0  &&  nLength > nSizeMax) ? kLOCAL_READ_OVERFLOW : kLOCAL_READ_OK;
            }

            bool bMore = (eResult == kLOCAL_READ_OK  &&  fnSink);

            while (bMore)
            {
               ssize_t nRead = read (nFile, aChunk.data (), aChunk.size ());

               if (nRead < 0  &&  errno != EINTR)
                  eResult = kLOCAL_READ_FAILED;
               else if (nRead > 0)
               {
                  nSize += static_cast<uint64_t> (nRead);

                  if (nSizeMax > 0  &&  nSize > nSizeMax)
                     eResult = kLOCAL_READ_OVERFLOW;
                  else if (!fnSink (aChunk.data (), static_cast<size_t> (nRead)))
                     eResult = kLOCAL_READ_FAILED;
               }

               bMore = (eResult == kLOCAL_READ_OK  &&  nRead != 0);
            }

            close (nFile);
         }
      }
#endif

      if (eResult == kLOCAL_READ_OK  &&  !fnSink)
         nSize = nLength;
   }

   switch (eResult)
   {
      case kLOCAL_READ_REFUSED:  sError = "Local file access refused";                                          break;
      case kLOCAL_READ_MISSING:  sError = "Local file not found";                                               break;
      case kLOCAL_READ_OVERFLOW: sError = "Response exceeded the " + std::to_string (nSizeMax) + " byte limit"; break;
      case kLOCAL_READ_FAILED:   sError = "Could not read local file";                                          break;
      default:                                                                                                  break;
   }

   if (eResult != kLOCAL_READ_OK)
      nSize = 0;

   return eResult;
}

bool LOCAL_SCOPE::Read (const std::string& sUrl, uint64_t nSizeMax, std::vector<uint8_t>& aData) const
{
   uint64_t    nSize = 0;
   std::string sError;

   aData.clear ();

   bool bResult = Read (sUrl, nSizeMax, [&aData] (const uint8_t* pData, size_t nChunk) { aData.insert (aData.end (), pData, pData + nChunk); return true; }, nSize, sError) == kLOCAL_READ_OK;

   if (!bResult)
      aData.clear ();

   return bResult;
}
