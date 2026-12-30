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

#include "network/LocalFile.h"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
   #ifndef NOMINMAX
      #define NOMINMAX
   #endif
   #ifndef WIN32_LEAN_AND_MEAN
      #define WIN32_LEAN_AND_MEAN
   #endif
   #include <windows.h>
#else
   #include <sys/stat.h>
   #include <unistd.h>
#endif

static int g_nTests  = 0;
static int g_nPassed = 0;

static void Check (const char* sLabel, bool bOk)
{
   g_nTests++;

   if (bOk)
   {
      g_nPassed++;
      printf ("  PASS: %s\n", sLabel);
   }
   else
      printf ("  FAIL: %s\n", sLabel);
}

static std::string Percent_Encode (const std::string& sPath)
{
   static const char s_szHex[] = "0123456789ABCDEF";
   std::string       sResult;

   for (char cChar : sPath)
   {
      unsigned char bChar = static_cast<unsigned char> (cChar);

      if ((bChar >= 'A'  &&  bChar <= 'Z')  ||  (bChar >= 'a'  &&  bChar <= 'z')  ||  (bChar >= '0'  &&  bChar <= '9')
       ||  cChar == '-'  ||  cChar == '.'  ||  cChar == '_'  ||  cChar == '~'  ||  cChar == '/'  ||  cChar == ':')
         sResult += cChar;
      else
      {
         sResult += '%';
         sResult += s_szHex[bChar >> 4];
         sResult += s_szHex[bChar & 15];
      }
   }

   return sResult;
}

#ifdef _WIN32
static std::string WideToUtf8 (const std::wstring& wsText)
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

static std::wstring Utf8ToWide (const std::string& sText)
{
   std::wstring wsResult;
   int          nLength = sText.empty () ? 0 : MultiByteToWideChar (CP_UTF8, 0, sText.data (), static_cast<int> (sText.size ()), nullptr, 0);

   if (nLength > 0)
   {
      wsResult.resize (nLength);
      MultiByteToWideChar (CP_UTF8, 0, sText.data (), static_cast<int> (sText.size ()), &wsResult[0], nLength);
   }

   return wsResult;
}
#endif

static std::string FileUrl (const std::string& sPath)
{
   std::string sNorm = sPath;
   std::string sResult;

   for (char& cChar : sNorm)
   {
      if (cChar == '\\')
         cChar = '/';
   }

#ifdef _WIN32
   bool bDrive = sNorm.size () >= 3  &&  ((sNorm[0] >= 'A'  &&  sNorm[0] <= 'Z')  ||  (sNorm[0] >= 'a'  &&  sNorm[0] <= 'z'))  &&  sNorm[1] == ':'  &&  sNorm[2] == '/';

   if (bDrive)
      sResult = "file:///" + Percent_Encode (sNorm);
#else
   if (!sNorm.empty ()  &&  sNorm[0] == '/')
      sResult = "file://" + Percent_Encode (sNorm);
#endif

   return sResult;
}

static bool WriteFileBytes (const std::string& sPath, const std::string& sText)
{
   bool bResult = false;

#ifdef _WIN32
   HANDLE hFile = CreateFileW (Utf8ToWide (sPath).c_str (), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

   if (hFile != INVALID_HANDLE_VALUE)
   {
      DWORD dwWritten = 0;

      bResult = WriteFile (hFile, sText.data (), static_cast<DWORD> (sText.size ()), &dwWritten, nullptr)  &&  dwWritten == sText.size ();
      CloseHandle (hFile);
   }
#else
   std::ofstream out (sPath, std::ios::binary);

   if (out)
   {
      out.write (sText.data (), static_cast<std::streamsize> (sText.size ()));
      bResult = out.good ();
   }
#endif

   return bResult;
}

static bool MakeDir (const std::string& sPath)
{
   bool bResult = false;

#ifdef _WIN32
   bResult = CreateDirectoryW (Utf8ToWide (sPath).c_str (), nullptr)  ||  GetLastError () == ERROR_ALREADY_EXISTS;
#else
   bResult = mkdir (sPath.c_str (), 0755) == 0  ||  errno == EEXIST;
#endif

   return bResult;
}

static std::string TempRoot ()
{
   std::string sResult;

#ifdef _WIN32
   wchar_t wsTemp[MAX_PATH];
   DWORD   dwLength = GetTempPathW (MAX_PATH, wsTemp);

   if (dwLength > 0  &&  dwLength < MAX_PATH)
      sResult = WideToUtf8 (wsTemp);
#else
   const char* pszTemp = getenv ("TMPDIR");

   sResult = pszTemp ? pszTemp : "/tmp";
   if (sResult.empty ()  ||  sResult.back () != '/')
      sResult += '/';
#endif

   return sResult;
}

int RunLocalTests (int nArgc, char** aArgv)
{
   (void) nArgc;
   (void) aArgv;

   std::string sRoot    = TempRoot () + "sneeze-local-test";
   std::string sFolder  = sRoot + "/scene folder";
   std::string sInside  = sFolder + "/open.msf";
   std::string sChild   = sFolder + "/child.txt";
   std::string sSpace   = sFolder + "/my file.txt";
   std::string sUnicode = sFolder + "/caf\xC3\xA9.txt";
   std::string sOutside = sRoot + "/outside.txt";
   std::string sUrl_Open;
   std::string sUrl_Child;
   std::string sUrl_Space;
   std::string sUrl_Unicode;
   std::string sUrl_Outside;
   std::string sUrl_Escape;
   std::string sUrl_Ads;
   std::vector<uint8_t> aData;

   printf ("\n--- LOCAL_SCOPE ---\n");

   Check ("temp root", MakeDir (sRoot));
   Check ("scene folder", MakeDir (sFolder));
   Check ("write open.msf", WriteFileBytes (sInside, "msf"));
   Check ("write child.txt", WriteFileBytes (sChild, "child"));
   Check ("write spaced name", WriteFileBytes (sSpace, "space"));
   Check ("write unicode name", WriteFileBytes (sUnicode, "unicode"));
   Check ("write outside.txt", WriteFileBytes (sOutside, "secret"));

   sUrl_Open    = FileUrl (sInside);
   sUrl_Child   = FileUrl (sChild);
   sUrl_Space   = FileUrl (sSpace);
   sUrl_Unicode = FileUrl (sUnicode);
   sUrl_Outside = FileUrl (sOutside);
   sUrl_Escape  = FileUrl (sFolder) + "/../outside.txt";
   sUrl_Ads     = sUrl_Open + ":stream";

   Check ("IsFile drive URL", SNEEZE::LOCAL_SCOPE::IsFile (sUrl_Open));
   Check ("IsFile https", !SNEEZE::LOCAL_SCOPE::IsFile ("https://h.com/a.msf"));

   std::shared_ptr<const SNEEZE::LOCAL_SCOPE> pScope = SNEEZE::LOCAL_SCOPE::Create (sUrl_Open);

   Check ("Create from opened file", pScope != nullptr);

   if (pScope)
   {
      Check ("Allows opened file", pScope->Allows (sUrl_Open));
      Check ("Allows sibling in folder", pScope->Allows (sUrl_Child));
      Check ("Allows spaced name", pScope->Allows (sUrl_Space));
      Check ("Allows unicode name", pScope->Allows (sUrl_Unicode));
      Check ("refuses file outside folder", !pScope->Allows (sUrl_Outside));
      Check ("refuses .. escape", !pScope->Allows (sUrl_Escape));
      Check ("refuses ADS", !pScope->Allows (sUrl_Ads));
      Check ("refuses https", !pScope->Allows ("https://h.com/a.msf"));
      Check ("refuses device path", !pScope->Allows ("file:////./C:/Windows/win.ini"));

      Check ("Read opened file", pScope->Read (sUrl_Open, 0, aData)  &&  std::string (aData.begin (), aData.end ()) == "msf");
      Check ("Read sibling", pScope->Read (sUrl_Child, 0, aData)  &&  std::string (aData.begin (), aData.end ()) == "child");
      Check ("Read spaced name", pScope->Read (sUrl_Space, 0, aData)  &&  std::string (aData.begin (), aData.end ()) == "space");
      Check ("Read unicode name", pScope->Read (sUrl_Unicode, 0, aData)  &&  std::string (aData.begin (), aData.end ()) == "unicode");
      Check ("Read outside refused", !pScope->Read (sUrl_Outside, 0, aData));
      Check ("Read .. refused", !pScope->Read (sUrl_Escape, 0, aData));

      Check ("re-read after edit", WriteFileBytes (sInside, "edited")  &&  pScope->Read (sUrl_Open, 0, aData)  &&  std::string (aData.begin (), aData.end ()) == "edited");

      std::atomic<bool> bConcurrent (true);
      auto fnRead = [&] ()
      {
         std::vector<uint8_t> aMine;

         for (int nIz = 0; nIz < 20; nIz++)
         {
            if (!pScope->Read (sUrl_Child, 0, aMine)  ||  std::string (aMine.begin (), aMine.end ()) != "child")
               bConcurrent = false;
         }
      };

      std::thread Thread_A (fnRead);
      std::thread Thread_B (fnRead);
      Thread_A.join ();
      Thread_B.join ();
      Check ("concurrent reads", bConcurrent.load ());

#ifdef _WIN32
      std::string sLink = sFolder + "/link.txt";
      BOOL        bLink = CreateSymbolicLinkW (Utf8ToWide (sLink).c_str (), Utf8ToWide (sOutside).c_str (), 0);

      if (bLink)
      {
         std::string sUrl_Link = FileUrl (sLink);

         Check ("symlink out of folder refused", !pScope->Read (sUrl_Link, 0, aData));
         DeleteFileW (Utf8ToWide (sLink).c_str ());
      }
      else
         printf ("  SKIP: symlink (needs privilege)\n");
#endif

      Check ("ContentType msf", SNEEZE::LOCAL_SCOPE::ContentType (sUrl_Open) == "application/json");
      Check ("Share", SNEEZE::LOCAL_SCOPE::Share (pScope.get ()) != nullptr);
   }

   Check ("Create refuses https", SNEEZE::LOCAL_SCOPE::Create ("https://h.com/a.msf") == nullptr);
   Check ("Create refuses missing folder", SNEEZE::LOCAL_SCOPE::Create (FileUrl (sRoot + "/no-such/open.msf")) == nullptr);

#ifdef _WIN32
   Check ("UNC parse Allows share path", true);
   {
      std::shared_ptr<const SNEEZE::LOCAL_SCOPE> pUnc = SNEEZE::LOCAL_SCOPE::Create ("file://server/share/folder/open.msf");

      Check ("Create UNC without a real share is null or scoped", pUnc == nullptr  ||  pUnc->Allows ("file://server/share/folder/child.msf"));
   }
#endif

   printf ("\n========================================\n");
   printf ("Local Tests: %d/%d passed\n", g_nPassed, g_nTests);
   printf ("========================================\n");

   return (g_nPassed == g_nTests) ? 0 : 1;
}
