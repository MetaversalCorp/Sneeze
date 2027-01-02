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

#include "Control.h"
#include "network/LocalFile.h"
#include <fstream>
#include <filesystem>

#include <curl/curl.h>
#include <openssl/evp.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

using namespace SNEEZE;

void JOB_FETCH::Result (const FETCH_RESULT& result)
{
   m_ResultComplete = result;
}

void JOB_FETCH::Complete_Deliver ()
{
   OnFetch_Complete (m_ResultComplete);
}

JOB_FETCH::JOB_FETCH (bool bFetch, const std::string& sUrl, const std::string& sPath_Temp, const std::string& sPath_Data, const std::string& sHash, const REQUEST& Request) :
   m_bFetch         (bFetch),
   m_sUrl           (sUrl),
   m_sPath_Temp     (sPath_Temp),
   m_sPath_Data     (sPath_Data),
   m_sHash          (sHash),
   m_Request        (Request),
   m_ResultComplete {}
{
}

JOB_FETCH::JOB_FETCH (bool bFetch) :
   m_bFetch (bFetch)
{

}

const std::string&                                    JOB_FETCH::Url ()            const { return m_sUrl; }
const std::string&                                    JOB_FETCH::Path_Temp ()      const { return m_sPath_Temp; }
const std::string&                                    JOB_FETCH::Path_Data ()      const { return m_sPath_Data; }
const std::string&                                    JOB_FETCH::Hash ()           const { return m_sHash; }
const REQUEST&                                        JOB_FETCH::Request ()        const { return m_Request; }
const std::unordered_map<std::string, std::string>&   JOB_FETCH::RequestHeaders () const { return m_Request.umsHeader; }

// ===========================================================================
// Static helpers -- encoding
// ===========================================================================

static bool IsAscii (const std::string& sIn)
{
   for (unsigned char c : sIn)
      if (c >= 0x80)
         return false;
   return true;
}

static bool IsValidUtf8 (const std::string& sIn)
{
   size_t i = 0;
   while (i < sIn.size ())
   {
      unsigned char c = static_cast<unsigned char> (sIn[i]);
      size_t n;
      if      (c < 0x80)            { ++i; continue; }
      else if ((c & 0xE0) == 0xC0)  n = 2;
      else if ((c & 0xF0) == 0xE0)  n = 3;
      else if ((c & 0xF8) == 0xF0)  n = 4;
      else                          return false;

      if (i + n > sIn.size ())
         return false;
      for (size_t k = 1; k < n; ++k)
         if ((static_cast<unsigned char> (sIn[i + k]) & 0xC0) != 0x80)
            return false;
      i += n;
   }
   return true;
}

static std::string ToUtf8 (const std::string& sIn)
{
   if (IsAscii (sIn) || IsValidUtf8 (sIn))
      return sIn;

   std::string sOut;
   sOut.reserve (sIn.size () * 2);
   for (unsigned char c : sIn)
   {
      if (c < 0x80) sOut.push_back (static_cast<char> (c));
      else
      {
         sOut.push_back (static_cast<char> (0xC0 | (c >> 6)));
         sOut.push_back (static_cast<char> (0x80 | (c & 0x3F)));
      }
   }
   return sOut;
}

// ===========================================================================
// Static helpers -- curl callbacks
// ===========================================================================

// A guest-issued request carries a byte ceiling. Curl has no option for one,
// so the write callback counts what lands and short-writes once the ceiling is
// crossed, which curl reports as CURLE_WRITE_ERROR.

struct WRITE_DATA
{
   std::ofstream* pStream;
   uint64_t       nSizeMax;
   uint64_t       nWritten;
   bool           bOverflow;
};

static size_t WriteCallback (char* pData, size_t nSize, size_t nMembers, void* pUserData)
{
   auto*  pWrite = static_cast<WRITE_DATA*> (pUserData);
   size_t nBytes = nSize * nMembers;

   if (pWrite->nSizeMax > 0  &&  pWrite->nWritten + nBytes > pWrite->nSizeMax)
   {
      pWrite->bOverflow = true;

      nBytes = 0;
   }
   else
   {
      pWrite->pStream->write (pData, nBytes);

      pWrite->nWritten += nBytes;
   }

   return nBytes;
}

static size_t HeaderCallback (char* pData, size_t nSize, size_t nMembers, void* pUserData)
{
   const size_t bytes = nSize * nMembers;
   auto* pmHeaders = static_cast<std::unordered_map<std::string, std::string>*> (pUserData);

   std::string sLine (pData, bytes);

   while (!sLine.empty ()  &&  (sLine.back () == '\r'  ||  sLine.back () == '\n'))
   {
      sLine.pop_back ();
   }

   // A status line begins a new reply. What came before it was a redirect's.
   if (sLine.compare (0, 5, "HTTP/") == 0)
      pmHeaders->clear ();

   const auto pos = sLine.find (':');
   if (pos != std::string::npos)
   {
      std::string sName = sLine.substr (0, pos);
      std::string sValue = sLine.substr (pos + 1);

      std::transform (sName.begin (), sName.end (), sName.begin (), [](unsigned char c) { return std::tolower (c); });

      size_t nStart  = sValue.find_first_not_of (" \t");
      size_t nEnd    = sValue.find_last_not_of (" \t");

      if (nStart == std::string::npos)
      {
         sValue.clear ();
      }
      else
      {
         sValue = sValue.substr (nStart, nEnd - nStart + 1);
      }

      (*pmHeaders)[sName] = sValue;
   }

   return bytes;
}

static int64_t Header_Date (const std::unordered_map<std::string, std::string>& umsHeader, const std::string& sName)
{
   auto   it    = umsHeader.find (sName);
   time_t tDate = (it != umsHeader.end ()) ? curl_getdate (it->second.c_str (), nullptr) : -1;

   return (tDate != -1) ? static_cast<int64_t> (tDate) * 1000 : 0;
}

// Default transfer budget when the caller does not set one.
#define TIMEOUT_MILLI 300000L

// ---------------------------------------------------------------------------
// Verb_Apply -- express the request's verb and body as curl options.
//
// GET is the untouched default so an engine asset fetch issues exactly the
// request it always has. A body is referenced, not copied, so it must outlive
// curl_easy_perform -- it lives on the job, which does.
// ---------------------------------------------------------------------------

static void Verb_Apply (CURL* pCurl, const REQUEST& Request)
{
   switch (Request.eVerb)
   {
      case kREQUEST_VERB_POST:   curl_easy_setopt (pCurl, CURLOPT_POST, 1L);                        break;
      case kREQUEST_VERB_PUT:    curl_easy_setopt (pCurl, CURLOPT_CUSTOMREQUEST, "PUT");            break;
      case kREQUEST_VERB_PATCH:  curl_easy_setopt (pCurl, CURLOPT_CUSTOMREQUEST, "PATCH");          break;
      case kREQUEST_VERB_DELETE: curl_easy_setopt (pCurl, CURLOPT_CUSTOMREQUEST, "DELETE");         break;
      case kREQUEST_VERB_HEAD:   curl_easy_setopt (pCurl, CURLOPT_NOBODY, 1L);                      break;
      case kREQUEST_VERB_GET:
      default:                                                                                     break;
   }

   if (Request.eVerb != kREQUEST_VERB_GET  &&  Request.eVerb != kREQUEST_VERB_HEAD)
   {
      curl_easy_setopt (pCurl, CURLOPT_POSTFIELDS, Request.aBody.empty () ? "" : reinterpret_cast<const char*> (Request.aBody.data ()));
      curl_easy_setopt (pCurl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t> (Request.aBody.size ()));
   }
}

struct PROGRESS_DATA
{
   JOB_FETCH* pJob_Fetch;
   uint64_t   nSizeMax;
};

static int ProgressCallback (void* pClientData, curl_off_t nDownloadTotal, curl_off_t, curl_off_t, curl_off_t)
{
   auto* pProgress = static_cast<PROGRESS_DATA*> (pClientData);
   int   nResult   = 0;

   // An announced length over the ceiling fails before a byte of body is spent.
   // A server that lies about the length is still caught by the write callback.
   if (pProgress->pJob_Fetch->IsCancelled ())
      nResult = 1;
   else if (pProgress->nSizeMax > 0  &&  nDownloadTotal > 0  &&  static_cast<uint64_t> (nDownloadTotal) > pProgress->nSizeMax)
      nResult = 1;

   return nResult;
}

// ===========================================================================
// Static helpers -- hash verification
// ===========================================================================

static bool ParseSriHash (const std::string& sSri, std::string& sAlgo, std::string& sDigest)
{
   bool bResult = false;

   auto nDash = sSri.find ('-');
   if (nDash != std::string::npos  &&  nDash > 0  &&  nDash < sSri.size () - 1)
   {
      sAlgo   = sSri.substr (0, nDash);
      sDigest = sSri.substr (nDash + 1);
      bResult = (sAlgo == "sha256"  ||  sAlgo == "sha384"  ||  sAlgo == "sha512");
   }

   return bResult;
}

static const EVP_MD* GetEvpMd (const std::string& sAlgo)
{
   const EVP_MD* pMd = nullptr;
   if (sAlgo == "sha256")
      pMd = EVP_sha256 ();
   else if (sAlgo == "sha384")
      pMd = EVP_sha384 ();
   else if (sAlgo == "sha512")
      pMd = EVP_sha512 ();

   return pMd;
}

static std::string ComputeFileHash (const std::string& sFilePath, const std::string& sAlgo)
{
   std::string sResult;

   const EVP_MD* pMd = GetEvpMd (sAlgo);
   if (pMd)
   {
      std::ifstream file (sFilePath, std::ios::binary);
      if (file.is_open ())
      {
         EVP_MD_CTX* pCtx = EVP_MD_CTX_new ();
         if (pCtx)
         {
            EVP_DigestInit_ex (pCtx, pMd, nullptr);

            char aBuffer[8192];
            while (file.read (aBuffer, sizeof (aBuffer))  ||  file.gcount () > 0)
            {
               EVP_DigestUpdate (pCtx, aBuffer, static_cast<size_t> (file.gcount ()));
               if (file.eof ())
                  break;
            }

            unsigned char aDigest[EVP_MAX_MD_SIZE];
            unsigned int nDigestLen = 0;
            EVP_DigestFinal_ex (pCtx, aDigest, &nDigestLen);
            EVP_MD_CTX_free (pCtx);

            std::string sHex;
            sHex.reserve (nDigestLen * 2);
            for (unsigned int i = 0; i < nDigestLen; i++)
            {
               char szByte[3];
               std::sprintf (szByte, "%02x", aDigest[i]);
               sHex += szByte;
            }

            sResult = sHex;
         }
      }
   }

   return sResult;
}

static bool VerifyHash (const std::string& sFilePath, const std::string& sHash)
{
   bool bResult = true;

   if (!sHash.empty ())
   {
      bResult = false;
      std::string sAlgo, sExpected;
      if (ParseSriHash (sHash, sAlgo, sExpected))
      {
         std::string sActual = ComputeFileHash (sFilePath, sAlgo);
         bResult = (sActual == sExpected);
      }
   }

   return bResult;
}

// ===========================================================================
// AGENT::FETCH
// ===========================================================================

AGENT::FETCH::FETCH (POOL* pPool, int nAgentIz)
   : AGENT (pPool, nAgentIz)
{
}

AGENT::FETCH::~FETCH ()
{
   Join ();
}

void AGENT::FETCH::Main ()
{
   Ready ();
   Wait ([this] { return Job (); });
}

// ---------------------------------------------------------------------------
// Job -- grab and process jobs until empty, then return IsShutdown.
//
// Owns: IsCancelled checks, Result(), calling Complete (completion + delete).
// Execute does only the download -- Job handles the lifecycle.
// ---------------------------------------------------------------------------

bool AGENT::FETCH::Job ()
{
   bool bResult, bJob;
   JOB_FETCH* pJob_Fetch = nullptr;
   auto* pPool_Queue = static_cast<POOL_QUEUE<JOB_FETCH*>*> (m_pPool);

   while (true)
   {
      bResult = IsShutdown ();
      bJob    = pPool_Queue->Grab (pJob_Fetch);

      m_bBusy.store (bJob, std::memory_order_release);

      if (bJob)  // flush out all jobs before shutdown
      {
         if (!pJob_Fetch->IsCancelled ())
         {
            Execute (pJob_Fetch);
         }

         pJob_Fetch->Complete ();
      }
      else break;
   }

   return bResult;
}

// ---------------------------------------------------------------------------
// Execute -- the blocking curl download. Reads params from the JOB_FETCH.
// Stores results via JOB_FETCH::Result(). Does NOT call Complete() -- Job
// does that once after return.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Execute_Local -- a file:// read, done here and never by curl. The job's
// scope decides what may be read. The answer carries the status HTTP would
// have given, so a caller written for the web reads it the same way.
// ---------------------------------------------------------------------------

void AGENT::FETCH::Execute_Local (JOB_FETCH* pJob_Fetch, FETCH_RESULT& result)
{
   const REQUEST&     Request = pJob_Fetch->Request ();
   const LOCAL_SCOPE* pScope  = pJob_Fetch->Local_Scope ();

   if (pScope == nullptr)
      result.sError = "Local file access refused";
   else if (Request.eVerb != kREQUEST_VERB_GET  &&  Request.eVerb != kREQUEST_VERB_HEAD)
      result.sError = "Local files are read-only";
   else
   {
      std::error_code ec;

      std::filesystem::create_directories (std::filesystem::path (pJob_Fetch->Path_Temp ()).parent_path (), ec);

      std::ofstream out (pJob_Fetch->Path_Temp (), std::ios::binary);

      if (!out.is_open ())
         result.sError = "Failed to open temp file";
      else
      {
         FN_LOCAL_SINK fnSink;
         uint64_t      nSize = 0;

         if (Request.eVerb == kREQUEST_VERB_GET)
         {
            fnSink = [&out, pJob_Fetch] (const uint8_t* pData, size_t nChunk)
            {
               out.write (reinterpret_cast<const char*> (pData), static_cast<std::streamsize> (nChunk));

               return out.good ()  &&  !pJob_Fetch->IsCancelled ();
            };
         }

         eLOCAL_READ eRead = pScope->Read (pJob_Fetch->Url (), Request.nSizeMax, fnSink, nSize, result.sError);

         out.close ();

         if (pJob_Fetch->IsCancelled ())
            result.sError.clear ();
         else if (eRead == kLOCAL_READ_MISSING)
         {
            // A missing file answers 404, as a server would.
            result.nHttpStatus = 404;
            result.sError.clear ();

            if (Request.bAnyStatus)
            {
               std::filesystem::rename (pJob_Fetch->Path_Temp (), pJob_Fetch->Path_Data (), ec);
               result.bSuccess = !ec;
            }
         }
         else if (eRead == kLOCAL_READ_OK)
         {
            result.nHttpStatus = 200;

            if (!VerifyHash (pJob_Fetch->Path_Temp (), pJob_Fetch->Hash ()))
               result.sError = "Hash mismatch";
            else
            {
               std::filesystem::rename (pJob_Fetch->Path_Temp (), pJob_Fetch->Path_Data (), ec);

               if (ec)
                  result.sError = "Failed to store local file: " + ec.message ();
               else
               {
                  std::string sType = LOCAL_SCOPE::ContentType (pJob_Fetch->Url ());

                  if (!sType.empty ())
                     result.mapRspHeaders["content-type"] = sType;

                  result.mapRspHeaders["content-length"] = std::to_string (nSize);
                  result.nSizeBytes = fnSink ? nSize : 0;
                  result.bSuccess   = true;
               }
            }
         }
      }
   }

   if (!result.bSuccess  &&  !pJob_Fetch->IsCancelled ())
      Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Fetch failed for " + pJob_Fetch->Url () + " (" + (result.sError.empty () ? "HTTP " + std::to_string (result.nHttpStatus) : result.sError) + ")");
}

void AGENT::FETCH::Execute (JOB_FETCH* pJob_Fetch)
{
   if (pJob_Fetch->IsFetch ())
   {
      FETCH_RESULT result = {};
      result.bSuccess    = false;
      result.nSizeBytes  = 0;
      result.nHttpStatus = 0;

      if (!pJob_Fetch->IsCancelled ()  &&  LOCAL_SCOPE::IsFile (pJob_Fetch->Url ()))
      {
         Execute_Local (pJob_Fetch, result);
      }
      else if (!pJob_Fetch->IsCancelled ())
      {
         std::filesystem::create_directories (std::filesystem::path (pJob_Fetch->Path_Temp ()).parent_path ());

         CURL* pCurl = curl_easy_init ();

         if (pCurl)
         {
            std::ofstream out (pJob_Fetch->Path_Temp (), std::ios::binary);

            if (out.is_open ())
            {
               struct curl_slist* slist1 = NULL;
               const REQUEST&     Request = pJob_Fetch->Request ();

               result.mapReqHeaders = pJob_Fetch->RequestHeaders ();
               for (auto const& x : result.mapReqHeaders)
               {
                  std::string sBuffer = x.first + ": " + x.second;

                  slist1 = curl_slist_append (slist1, sBuffer.c_str ());
               }

               if (slist1 != NULL)
                  curl_easy_setopt (pCurl, CURLOPT_HTTPHEADER, slist1);

               WRITE_DATA write = { &out, Request.nSizeMax, 0, false };

               curl_easy_setopt (pCurl, CURLOPT_URL, pJob_Fetch->Url ().c_str ());

               // curl speaks HTTP and HTTPS only, on the first request and on
               // every redirect. Local files go through Execute_Local.
#ifdef CURLOPT_PROTOCOLS_STR
               curl_easy_setopt (pCurl, CURLOPT_PROTOCOLS_STR, "http,https");
               curl_easy_setopt (pCurl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
               curl_easy_setopt (pCurl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
               curl_easy_setopt (pCurl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
               curl_easy_setopt (pCurl, CURLOPT_WRITEFUNCTION, WriteCallback);
               curl_easy_setopt (pCurl, CURLOPT_WRITEDATA, &write);

               curl_easy_setopt (pCurl, CURLOPT_HEADERFUNCTION, HeaderCallback);
               curl_easy_setopt (pCurl, CURLOPT_HEADERDATA, &result.mapRspHeaders);

               Verb_Apply (pCurl, Request);

               curl_easy_setopt (pCurl, CURLOPT_FOLLOWLOCATION, 1L);
               curl_easy_setopt (pCurl, CURLOPT_TIMEOUT_MS, Request.nTimeout_Milli > 0 ? Request.nTimeout_Milli : TIMEOUT_MILLI);

               // A hung DNS lookup or TCP connect must not consume the full
               // 300s transfer budget -- cap it so a stalled connection fails
               // fast and retryably instead of freezing the fetch for minutes.
               curl_easy_setopt (pCurl, CURLOPT_CONNECTTIMEOUT, 15L);

               // Abort a mid-transfer stall: if throughput stays under 1 byte/sec
               // for 30s the connection is dead -- bail rather than ride the 300s
               // ceiling. Genuinely slow-but-progressing downloads are unaffected.
               curl_easy_setopt (pCurl, CURLOPT_LOW_SPEED_LIMIT, 1L);
               curl_easy_setopt (pCurl, CURLOPT_LOW_SPEED_TIME, 30L);

               PROGRESS_DATA progress = { pJob_Fetch, Request.nSizeMax };
               curl_easy_setopt (pCurl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
               curl_easy_setopt (pCurl, CURLOPT_XFERINFODATA, &progress);
               curl_easy_setopt (pCurl, CURLOPT_NOPROGRESS, 0L);

               // Win32 Schannel and iOS Secure Transport use the OS trust store.
               // macOS desktop curl links BoringSSL (same as Linux/Android) and
               // needs the embedded Mozilla CA bundle.
#if !defined(_WIN32) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
               extern const char*        const g_szCaCertPem;
               extern const unsigned long       g_nCaCertPemLen;
               curl_blob caBlob;
               caBlob.data  = const_cast<void*> (static_cast<const void*> (g_szCaCertPem));
               caBlob.len   = g_nCaCertPemLen;
               caBlob.flags = CURL_BLOB_NOCOPY;
               curl_easy_setopt (pCurl, CURLOPT_CAINFO_BLOB, &caBlob);
#endif

               CURLcode nCode = curl_easy_perform (pCurl);

               out.close ();

               long nHttpCode = 0;
               if (nCode == CURLE_OK  ||  write.bOverflow)
                  curl_easy_getinfo (pCurl, CURLINFO_RESPONSE_CODE, &nHttpCode);
               result.nHttpStatus = nHttpCode;
               result.utExpires   = Header_Date (result.mapRspHeaders, "expires");
               result.utDate      = Header_Date (result.mapRspHeaders, "date");

               // XHR treats any answered request as complete, so a caller that
               // asked for that keeps a non-2xx body and status.
               bool bStatusOk = (nHttpCode >= 200  &&  nHttpCode < 300)  ||  (Request.bAnyStatus  &&  nHttpCode > 0);

               if (pJob_Fetch->IsCancelled ())
               {
               }
               else if (write.bOverflow  ||  (nCode == CURLE_ABORTED_BY_CALLBACK  &&  Request.nSizeMax > 0))
               {
                  result.sError = "Response exceeded the " + std::to_string (Request.nSizeMax) + " byte limit";
               }
               else if (nCode == CURLE_ABORTED_BY_CALLBACK)
               {
               }
               else if (nCode != CURLE_OK  ||  !bStatusOk)
               {
                  std::string sErr = "Fetch failed for " + pJob_Fetch->Url () + " (HTTP " + std::to_string (nHttpCode) + ")";
                  if (nCode != CURLE_OK)
                  {
                     sErr += " curl=" + std::to_string (nCode) + " (" + curl_easy_strerror (nCode) + ")";

                     result.sError = curl_easy_strerror (nCode);
                  }
                  Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", sErr);
               }
               else
               {
                  char* pszIPAddress = NULL;

                  if (curl_easy_getinfo (pCurl, CURLINFO_PRIMARY_IP, &pszIPAddress) == CURLE_OK && pszIPAddress)
                  {
                     result.sRemoteAddress = pszIPAddress;
                  }
                  else result.sRemoteAddress.clear ();

                  if (VerifyHash (pJob_Fetch->Path_Temp (), pJob_Fetch->Hash ()))
                  {
                     std::error_code ec;
                     std::filesystem::rename (pJob_Fetch->Path_Temp (), pJob_Fetch->Path_Data (), ec);
                     if (!ec)
                     {
                        auto nFsSize = std::filesystem::file_size (pJob_Fetch->Path_Data (), ec);
                        if (!ec)
                        {
                           result.nSizeBytes = static_cast<uint64_t> (nFsSize);
                           result.bSuccess = true;
                        }
                     }
                     else Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Failed to rename " + pJob_Fetch->Path_Temp () + " -> " + pJob_Fetch->Path_Data () + ": " + ec.message ());
                  }
                  else Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Hash mismatch for " + pJob_Fetch->Url ());
               }
            }
            else Engine ()->Log (IENGINE::kLOGLEVEL_Error, "NETWORK", "Failed to open temp file: " + pJob_Fetch->Path_Temp ());

            curl_easy_cleanup (pCurl);
         }
         else Engine ()->Log (IENGINE::kLOGLEVEL_Warning, "NETWORK", "Curl failed to initialize");
      }

      if (!result.bSuccess)
      {
         std::error_code ec;
         std::filesystem::remove (pJob_Fetch->Path_Temp (), ec);
      }

      pJob_Fetch->Result (result);
   }
}
