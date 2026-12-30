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

#include "ui/Ui_File.h"
#include "network/LocalFile.h"
#include "scene/UrlResolve.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/FileInterface.h>

#include <cstring>
#include <unordered_map>

using namespace SNEEZE;
using namespace SNEEZE::DEP;

namespace
{
   struct FILE_MEM
   {
      std::vector<uint8_t> aData;
      size_t               nPos = 0;
   };

   class UI_FILE : public Rml::FileInterface
   {
   public:
      Rml::FileHandle Open (const Rml::String& sPath) override
      {
         Rml::FileHandle hFile = 0;

         if (!m_bBound  &&  m_pFile_Prev)
            hFile = m_pFile_Prev->Open (sPath);
         else if (m_bBound)
         {
            std::vector<uint8_t> aData;

            if (Ui_File_Read (sPath, aData))
            {
               FILE_MEM* pMem = new FILE_MEM ();

               pMem->aData = std::move (aData);
               hFile       = m_hFile_Next++;
               m_umpFile.emplace (hFile, pMem);
            }
         }

         return hFile;
      }

      void Close (Rml::FileHandle hFile) override
      {
         auto it = m_umpFile.find (hFile);

         if (it != m_umpFile.end ())
         {
            delete it->second;
            m_umpFile.erase (it);
         }
         else if (!m_bBound  &&  m_pFile_Prev)
            m_pFile_Prev->Close (hFile);
      }

      size_t Read (void* pBuffer, size_t nSize, Rml::FileHandle hFile) override
      {
         size_t nRead = 0;
         auto   it    = m_umpFile.find (hFile);

         if (it != m_umpFile.end ())
         {
            FILE_MEM& Mem    = *it->second;
            size_t    nLeft  = (Mem.nPos < Mem.aData.size ()) ? (Mem.aData.size () - Mem.nPos) : 0;

            nRead = (nSize < nLeft) ? nSize : nLeft;

            if (nRead > 0  &&  pBuffer)
            {
               memcpy (pBuffer, Mem.aData.data () + Mem.nPos, nRead);
               Mem.nPos += nRead;
            }
         }
         else if (!m_bBound  &&  m_pFile_Prev)
            nRead = m_pFile_Prev->Read (pBuffer, nSize, hFile);

         return nRead;
      }

      bool Seek (Rml::FileHandle hFile, long nOffset, int nOrigin) override
      {
         bool bResult = false;
         auto it      = m_umpFile.find (hFile);

         if (it != m_umpFile.end ())
         {
            FILE_MEM& Mem   = *it->second;
            long      nBase = 0;

            if (nOrigin == SEEK_CUR)
               nBase = static_cast<long> (Mem.nPos);
            else if (nOrigin == SEEK_END)
               nBase = static_cast<long> (Mem.aData.size ());

            if (nBase + nOffset >= 0)
            {
               Mem.nPos = static_cast<size_t> (nBase + nOffset);
               bResult  = true;
            }
         }
         else if (!m_bBound  &&  m_pFile_Prev)
            bResult = m_pFile_Prev->Seek (hFile, nOffset, nOrigin);

         return bResult;
      }

      size_t Tell (Rml::FileHandle hFile) override
      {
         size_t nPos = 0;
         auto   it   = m_umpFile.find (hFile);

         if (it != m_umpFile.end ())
            nPos = it->second->nPos;
         else if (!m_bBound  &&  m_pFile_Prev)
            nPos = m_pFile_Prev->Tell (hFile);

         return nPos;
      }

      Rml::FileInterface* m_pFile_Prev  = nullptr;
      const LOCAL_SCOPE*  m_pLocal_Scope = nullptr;
      std::string         m_sUrl_Fabric;
      bool                m_bBound      = false;
      Rml::FileHandle     m_hFile_Next  = 1;
      std::unordered_map<Rml::FileHandle, FILE_MEM*> m_umpFile;
   };

   UI_FILE s_UiFile;

   bool IsAlpha (char cChar)
   {
      return (cChar >= 'a'  &&  cChar <= 'z')  ||  (cChar >= 'A'  &&  cChar <= 'Z');
   }

   std::string Percent_Encode (const std::string& sPath)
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

   std::string Url_From_Path (const std::string& sPath)
   {
      std::string sResult;
      std::string sNorm = sPath;

      for (char& cChar : sNorm)
      {
         if (cChar == '\\')
            cChar = '/';
      }

      bool bDrive = sNorm.size () >= 3  &&  IsAlpha (sNorm[0])  &&  sNorm[1] == ':'  &&  sNorm[2] == '/';
      bool bShare = sNorm.size () >= 2  &&  sNorm[0] == '/'  &&  sNorm[1] == '/';

      if (bDrive)
         sResult = "file:///" + Percent_Encode (sNorm);
      else if (bShare)
         sResult = "file:" + Percent_Encode (sNorm);

      return sResult;
   }

   std::string Url_From_Source (const std::string& sSource, const std::string& sUrl_Fabric)
   {
      std::string sUrl = sSource;

      if (!UrlResolve::IsFile (sSource))
      {
         std::string sFromPath = Url_From_Path (sSource);

         if (!sFromPath.empty ())
            sUrl = sFromPath;
         else
            sUrl = UrlResolve::Resolve (sUrl_Fabric, sSource);
      }

      return sUrl;
   }
}

void SNEEZE::DEP::Ui_File_Install ()
{
   if (s_UiFile.m_pFile_Prev == nullptr)
   {
      s_UiFile.m_pFile_Prev = Rml::GetFileInterface ();
      Rml::SetFileInterface (&s_UiFile);
   }
}

void SNEEZE::DEP::Ui_File_Uninstall ()
{
   if (s_UiFile.m_pFile_Prev)
   {
      Rml::SetFileInterface (s_UiFile.m_pFile_Prev);
      s_UiFile.m_pFile_Prev = nullptr;
   }

   Ui_File_Unbind ();
}

void SNEEZE::DEP::Ui_File_Bind (const std::string& sUrl_Fabric, const LOCAL_SCOPE* pLocal_Scope)
{
   s_UiFile.m_sUrl_Fabric  = sUrl_Fabric;
   s_UiFile.m_pLocal_Scope = pLocal_Scope;
   s_UiFile.m_bBound       = true;
}

void SNEEZE::DEP::Ui_File_Unbind ()
{
   s_UiFile.m_sUrl_Fabric.clear ();
   s_UiFile.m_pLocal_Scope = nullptr;
   s_UiFile.m_bBound       = false;
}

bool SNEEZE::DEP::Ui_File_Read (const std::string& sSource, std::vector<uint8_t>& aData)
{
   bool bResult = false;

   aData.clear ();

   if (s_UiFile.m_bBound  &&  s_UiFile.m_pLocal_Scope)
   {
      std::string sUrl = Url_From_Source (sSource, s_UiFile.m_sUrl_Fabric);

      if (UrlResolve::IsFile (sUrl)  &&  s_UiFile.m_pLocal_Scope->Allows (sUrl))
         bResult = s_UiFile.m_pLocal_Scope->Read (sUrl, 0, aData);
   }

   return bResult;
}
