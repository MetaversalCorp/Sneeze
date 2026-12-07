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

#include "CameraFrame.h"
#include "UrlResolve.h"
#include "Viewport.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <string>

using namespace SNEEZE;

namespace
{

   std::string Trim (const std::string& sIn)
   {
      size_t nBegin = 0;
      size_t nEnd   = sIn.length ();

      while (nBegin < nEnd  &&  (sIn[nBegin] == ' '  ||  sIn[nBegin] == '\t'))
         nBegin++;

      while (nEnd > nBegin  &&  (sIn[nEnd - 1] == ' '  ||  sIn[nEnd - 1] == '\t'))
         nEnd--;

      return sIn.substr (nBegin, nEnd - nBegin);
   }

   std::string Lower (const std::string& sIn)
   {
      std::string sOut = sIn;

      for (char& c : sOut)
      {
         if (c >= 'A'  &&  c <= 'Z')
            c = static_cast<char> (c - 'A' + 'a');
      }

      return sOut;
   }

   // nCount numbers separated by commas. The last number consumes the rest of
   // the string, so a trailing comma or an extra field fails.
   bool ParseDoubles (const std::string& sIn, double* aOut, int nCount)
   {
      bool   bOk    = (nCount > 0  &&  aOut != nullptr);
      size_t nStart = 0;

      for (int i = 0; bOk  &&  i < nCount; i++)
      {
         size_t nComma = sIn.find (',', nStart);
         bool   bLast  = (i == nCount - 1);
         size_t nEnd   = (!bLast  &&  nComma != std::string::npos) ? nComma : sIn.length ();

         if (!bLast  &&  nComma == std::string::npos)
            bOk = false;
         else if (bLast  &&  nComma != std::string::npos)
            bOk = false;
         else
         {
            std::string sPart = Trim (sIn.substr (nStart, nEnd - nStart));
            char*       pEnd  = nullptr;
            double      dValue = std::strtod (sPart.c_str (), &pEnd);

            if (sPart.empty ()  ||  pEnd == sPart.c_str ()  ||  *pEnd != '\0')
               bOk = false;
            else
               aOut[i] = dValue;

            nStart = nEnd + 1;
         }
      }

      return bOk;
   }

   void ApplyVector (CAMERA_FRAME& Frame, const nlohmann::json& jValue, int nCount, bool bPosition)
   {
      double aValue[4] = { 0.0, 0.0, 0.0, 1.0 };
      bool   bOk       = false;

      if (jValue.is_array ()  &&  static_cast<int> (jValue.size ()) == nCount)
      {
         bOk = true;

         for (int i = 0; bOk  &&  i < nCount; i++)
         {
            if (!jValue[i].is_number ())
               bOk = false;
            else
               aValue[i] = jValue[i].get<double> ();
         }
      }
      else if (jValue.is_string ())
         bOk = ParseDoubles (jValue.get<std::string> (), aValue, nCount);

      if (bOk  &&  bPosition)
      {
         Frame.bPosition    = true;
         Frame.aPosition[0] = aValue[0];
         Frame.aPosition[1] = aValue[1];
         Frame.aPosition[2] = aValue[2];
      }
      else if (bOk)
      {
         Frame.bRotation    = true;
         Frame.aRotation[0] = aValue[0];
         Frame.aRotation[1] = aValue[1];
         Frame.aRotation[2] = aValue[2];
         Frame.aRotation[3] = aValue[3];
      }
   }

   void ApplyKey (CAMERA_FRAME& Frame, const std::string& sNameIn, const nlohmann::json& jValue)
   {
      std::string sName = Lower (Trim (sNameIn));

      if (sName == "position")
         ApplyVector (Frame, jValue, 3, true);
      else if (sName == "rotation")
         ApplyVector (Frame, jValue, 4, false);
   }

   void ApplyObject (CAMERA_FRAME& Frame, const nlohmann::json& jObject)
   {
      if (jObject.is_object ())
      {
         for (auto it = jObject.begin (); it != jObject.end (); ++it)
            ApplyKey (Frame, it.key (), it.value ());
      }
   }

   void ApplyQuery (CAMERA_FRAME& Frame, const std::string& sQuery)
   {
      size_t nStart = 0;

      while (nStart <= sQuery.length ())
      {
         size_t      nAmp   = sQuery.find ('&', nStart);
         size_t      nEnd   = (nAmp == std::string::npos) ? sQuery.length () : nAmp;
         std::string sToken = sQuery.substr (nStart, nEnd - nStart);
         size_t      nEq    = sToken.find ('=');

         if (nEq != std::string::npos  &&  nEq > 0)
         {
            std::string sName  = sToken.substr (0, nEq);
            std::string sValue = sToken.substr (nEq + 1);

            if (!Trim (sName).empty ()  &&  !Trim (sValue).empty ())
               ApplyKey (Frame, sName, nlohmann::json (sValue));
         }

         if (nAmp == std::string::npos)
            nStart = sQuery.length () + 1;
         else
            nStart = nEnd + 1;
      }
   }

   const nlohmann::json* FindObject (const nlohmann::json& jObject, const char* sName)
   {
      const nlohmann::json* pFound = nullptr;

      if (jObject.is_object ())
      {
         for (auto it = jObject.begin (); pFound == nullptr  &&  it != jObject.end (); ++it)
         {
            if (Lower (it.key ()) == sName  &&  it.value ().is_object ())
               pFound = &it.value ();
         }
      }

      return pFound;
   }
}

void SNEEZE::CameraFrame_Read (CAMERA_FRAME& Frame, const std::string& sPayload, const std::string& sUrl)
{
   nlohmann::json jPayload = nlohmann::json::object ();
   bool           bParsed  = false;

   if (!sPayload.empty ())
   {
      try
      {
         jPayload = nlohmann::json::parse (sPayload);
         bParsed  = true;
      }
      catch (const nlohmann::json::exception&)
      {
      }
   }

   if (bParsed)
   {
      const nlohmann::json* pData   = FindObject (jPayload, "data");
      const nlohmann::json* pCamera = pData ? FindObject (*pData, "camera") : nullptr;

      if (pCamera)
         ApplyObject (Frame, *pCamera);
   }

   UrlResolve::PARTS Parts = UrlResolve::Parse (sUrl);

   if (Parts.bQuery)
      ApplyQuery (Frame, Parts.sQuery);
}

void SNEEZE::CameraFrame_Bind (const CAMERA_FRAME& Frame, VIEWPORT* pViewport)
{
   if (pViewport  &&  (Frame.bPosition  ||  Frame.bRotation))
   {
      VIEWPORT::CAMERA Camera = pViewport->Camera ();

      if (Frame.bPosition)
      {
         Camera.aPosition[0] = Frame.aPosition[0];
         Camera.aPosition[1] = Frame.aPosition[1];
         Camera.aPosition[2] = Frame.aPosition[2];
      }

      if (Frame.bRotation)
      {
         Camera.aRotation[0] = Frame.aRotation[0];
         Camera.aRotation[1] = Frame.aRotation[1];
         Camera.aRotation[2] = Frame.aRotation[2];
         Camera.aRotation[3] = Frame.aRotation[3];
      }

      pViewport->Camera (Camera);
   }
}
