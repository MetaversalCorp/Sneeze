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

#include "Storage.h"

using namespace SNEEZE;

// JSON keys for a UNIT's on-disk ".meta" sidecar. The size/timestamp/count keys
// are both read (Meta_Load) and written (Meta_Save); the identity keys are
// write-only. One constant per key keeps the load and save paths aligned.
#define UNIT_META_KEY_FINGERPRINT       "sFingerprint"
#define UNIT_META_KEY_ORGANIZATION      "sOrganization"
#define UNIT_META_KEY_ORGANIZATION_HASH "sOrganizationHash"
#define UNIT_META_KEY_CONTAINER         "sContainer"
#define UNIT_META_KEY_PERSONA_HASH      "sPersonaHash"
#define UNIT_META_KEY_TRUST             "eTrust"
#define UNIT_META_KEY_SCOPE             "eScope"
#define UNIT_META_KEY_SIZE_BYTES        "nSizeBytes"
#define UNIT_META_KEY_CREATED_AT        "sCreatedAt"
#define UNIT_META_KEY_LAST_ACCESSED_AT  "sLastAccessedAt"
#define UNIT_META_KEY_ACCESS_COUNT      "nAccessCount"

#define UNIT_INDEX_MAX                  65535         // the largest array index a path may name
#define UNIT_DEPTH_MAX                  64            // levels in a path, and in a value set at one
#define UNIT_LOG_MAX                    (256 * 1024)  // bytes of changelog before it is folded into the document

// ===========================================================================
// Helpers
// ===========================================================================

class UNIT::Impl
{
public:
   Impl (UNIT* pUnit, ISTORAGE_IMPL* pIStorage_Impl, eSILO_SCOPE eScope, const std::string& sPathname) :
      m_pUnit          (pUnit),
      m_pIStorage_Impl (pIStorage_Impl),
      m_eScope         (eScope),
      m_sPathname      (sPathname),
      m_bLoaded        (false),
      m_bDirty         (false),
      m_bProtect       (false),
      m_bLog_Partial   (false),
      m_nCount_Open    (0),
      m_nCount_Load    (0),
      m_nSize_Log      (0),
      m_nSizeBytes     (0),
      m_nAccessCount   (0)
   {
      std::string sPathname_Meta = m_sPathname + ".meta";

      std::ifstream file (sPathname_Meta);
      if (file.is_open ())
      {
         try
         {
            nlohmann::json jMeta = nlohmann::json::parse (file);
            m_nSizeBytes      = jMeta.value (UNIT_META_KEY_SIZE_BYTES, static_cast<uint64_t> (0));
            m_sCreatedAt      = jMeta.value (UNIT_META_KEY_CREATED_AT, "");
            m_sLastAccessedAt = jMeta.value (UNIT_META_KEY_LAST_ACCESSED_AT, "");
            m_nAccessCount    = jMeta.value (UNIT_META_KEY_ACCESS_COUNT, static_cast<uint32_t> (0));
         }
         catch (...) {}
      }
   }

public:
   // ---------------------------------------------------------------------------
   // JSON paths
   //
   // Dot notation and array brackets: "game.poker.table[5].card-color". An empty
   // path is the whole document.
   // ---------------------------------------------------------------------------

   struct SEGMENT
   {
      bool                       bIndex;
      size_t                     nIndex;
      std::string                sKey;
   };

   static bool Path_Index (const std::string& sIndex, size_t& nIndex)
   {
      bool bResult = !sIndex.empty ()  &&  sIndex.size () <= 5  &&  sIndex.find_first_not_of ("0123456789") == std::string::npos;

      if (bResult)
      {
         nIndex  = std::stoul (sIndex);
         bResult = (nIndex <= UNIT_INDEX_MAX);
      }

      return bResult;
   }

   static bool Path_Parse (const std::string& sPath, std::vector<SEGMENT>& aSegment)
   {
      bool   bResult = true;
      size_t nPos    = 0;

      while (nPos < sPath.size ()  &&  bResult)
      {
         if (sPath[nPos] == '.')
         {
            nPos++;
         }
         else if (sPath[nPos] == '[')
         {
            SEGMENT Segment { true, 0, "" };
            size_t  nEnd = sPath.find (']', nPos);

            bResult = nEnd != std::string::npos  &&  Path_Index (sPath.substr (nPos + 1, nEnd - nPos - 1), Segment.nIndex);
            nPos    = nEnd + 1;

            aSegment.push_back (Segment);
         }
         else
         {
            size_t nEnd = std::min (sPath.find_first_of (".[", nPos), sPath.size ());

            aSegment.push_back (SEGMENT { false, 0, sPath.substr (nPos, nEnd - nPos) });
            nPos = nEnd;
         }

         if (aSegment.size () > UNIT_DEPTH_MAX)
            bResult = false;
      }

      return bResult;
   }

   // Null when there is nothing at the path. Never changes the document.

   const nlohmann::json* Path_Find (const std::vector<SEGMENT>& aSegment, size_t nCount) const
   {
      const nlohmann::json* pjValue = &m_jData;

      for (size_t i = 0; i < nCount  &&  pjValue; i++)
      {
         const SEGMENT& Segment = aSegment[i];

         if (Segment.bIndex)
            pjValue = (pjValue->is_array ()  &&  Segment.nIndex < pjValue->size ()) ? &(*pjValue)[Segment.nIndex] : nullptr;
         else
            pjValue = (pjValue->is_object ()  &&  pjValue->contains (Segment.sKey)) ? &(*pjValue)[Segment.sKey] : nullptr;
      }

      return pjValue;
   }

   void Apply_Set (const std::vector<SEGMENT>& aSegment, const nlohmann::json& jValue)
   {
      nlohmann::json* pjValue = &m_jData;

      for (size_t i = 0; i < aSegment.size (); i++)
      {
         const SEGMENT& Segment = aSegment[i];

         if (Segment.bIndex)
         {
            if (!pjValue->is_array ())
               *pjValue = nlohmann::json::array ();

            while (pjValue->size () <= Segment.nIndex)
               pjValue->push_back ((i + 1 < aSegment.size ()) ? nlohmann::json::object () : nlohmann::json ());

            pjValue = &(*pjValue)[Segment.nIndex];
         }
         else
         {
            if (!pjValue->is_object ())
               *pjValue = nlohmann::json::object ();

            pjValue = &(*pjValue)[Segment.sKey];
         }
      }

      *pjValue = jValue;
   }

   void Apply_Remove (const std::vector<SEGMENT>& aSegment)
   {
      if (aSegment.empty ())
      {
         m_jData = nlohmann::json::object ();
      }
      else if (Path_Find (aSegment, aSegment.size ()))
      {
         nlohmann::json* pjParent = const_cast<nlohmann::json*> (Path_Find (aSegment, aSegment.size () - 1));
         const SEGMENT&  Segment  = aSegment.back ();

         if (Segment.bIndex)
            pjParent->erase (Segment.nIndex);
         else
            pjParent->erase (Segment.sKey);
      }
   }

   // Copying and writing a document recurse once per level, so a value with too
   // many levels could overflow the stack.

   static bool IsDeep (const nlohmann::json& jValue, size_t nLevel)
   {
      bool bDeep = false;

      if (jValue.is_structured ())
      {
         bDeep = (nLevel == 0);

         for (auto it = jValue.begin (); it != jValue.end ()  &&  !bDeep; ++it)
            bDeep = IsDeep (*it, nLevel - 1);
      }

      return bDeep;
   }

   // Text that is not valid UTF-8 has its bad bytes replaced, where dump alone
   // would throw.

   static std::string Text (const nlohmann::json& jValue, int nIndent = -1)
   {
      return jValue.dump (nIndent, ' ', false, nlohmann::json::error_handler_t::replace);
   }

   void Warn (const std::string& sMessage) const
   {
      m_pIStorage_Impl->Log (IENGINE::kLOGLEVEL_Warning, "STORAGE", sMessage + " (" + m_sPathname + ")");
   }

   // ---------------------------------------------------------------------------
   // JSONL Changelog - crash durability
   // ---------------------------------------------------------------------------

   // A write that fails, or a crash during one, can leave part of a line behind.
   // The next entry then starts on a new line, so that it can still be read.

   void Log_Append (const nlohmann::json& jEntry)
   {
      std::string   sLine = (m_bLog_Partial ? "\n" : "") + Text (jEntry) + "\n";
      std::ofstream file (m_sPathname + ".log", std::ios::app);

      file << sLine;
      file.close ();

      m_bLog_Partial = file.fail ();
      m_nSize_Log   += sLine.size ();

      if (m_bLog_Partial)
         Warn ("A change could not be written to the .log, and would be lost in a crash");
   }

   void Log_Replay ()
   {
      std::string     sPathname_Log = m_sPathname + ".log";
      std::ifstream   file (sPathname_Log);
      std::error_code ec;

      if (file.is_open ())
      {
         std::string sLine;

         while (std::getline (file, sLine))
         {
            try
            {
               nlohmann::json       jEntry = nlohmann::json::parse (sLine);
               std::string          sOp    = jEntry.at (0).get<std::string> ();
               std::vector<SEGMENT> aSegment;

               if (Path_Parse (jEntry.at (1).get<std::string> (), aSegment))
               {
                  if (sOp == "Set")
                     Apply_Set (aSegment, jEntry.at (2));
                  else if (sOp == "Remove")
                     Apply_Remove (aSegment);
               }
            }
            catch (...) {}
         }

         m_bDirty       = true;
         m_bLog_Partial = true;
      }
      else if (std::filesystem::exists (sPathname_Log, ec))
      {
         m_bProtect     = true;
         m_bLog_Partial = true;

         Warn ("The .log cannot be opened, and nothing will be saved until it can");
      }
   }

   void Log_Delete ()
   {
      std::error_code ec;
      std::filesystem::remove (m_sPathname + ".log", ec);
   }

   void Open (SILO* pSilo)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (m_nCount_Open == 0)
      {
         std::error_code ec;
         std::filesystem::create_directories (std::filesystem::path (m_sPathname).parent_path (), ec);
      }

      m_apSilo.push_back (pSilo);

      m_nCount_Open++;

      if (pSilo->Container ())
         pSilo->Container ()->Context ()->Host ()->OnStorageUnitCreated (pSilo, m_eScope);
   }

   uint32_t Close (SILO* pSilo)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (pSilo->Container ())
         pSilo->Container ()->Context ()->Host ()->OnStorageUnitDeleted (pSilo, m_eScope);

      m_nCount_Open--;

      auto it = std::find (m_apSilo.begin (), m_apSilo.end (), pSilo);
      if (it != m_apSilo.end ())
         m_apSilo.erase (it);

      return m_nCount_Open;
   }

   void Attach ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (++m_nCount_Load == 1)
         Load ();
   }

   void Detach (CONTAINER* pContainer)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (m_nCount_Load > 0  &&  --m_nCount_Load == 0)
      {
         Evict ();

         Meta_Save (pContainer);
      }
   }

   // A document that opens but cannot be read is set aside under another name, so
   // that saving does not destroy it. If that fails, or the document cannot be
   // opened at all, nothing is saved over it, and changes stay in the .log.

   void Load ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (!m_bLoaded)
      {
         std::string     sPathname_Json = m_sPathname + ".json";
         std::error_code ec;

         m_jData    = nlohmann::json::object ();
         m_bProtect = false;

         if (std::filesystem::exists (sPathname_Json, ec))
         {
            std::ifstream file (sPathname_Json);

            if (file.is_open ())
            {
               try
               {
                  m_jData = nlohmann::json::parse (file);
               }
               catch (...)
               {
                  file.close ();

                  m_jData = nlohmann::json::object ();

                  std::filesystem::rename (sPathname_Json, sPathname_Json + ".damaged", ec);

                  m_bProtect = static_cast<bool> (ec);

                  Warn (m_bProtect ? "Document cannot be read, and nothing will be saved over it" : "Document cannot be read, and has been set aside as .json.damaged");
               }
            }
            else
            {
               m_bProtect = true;

               Warn ("Document cannot be opened, and nothing will be saved over it");
            }
         }

         Log_Replay ();

         if (m_sCreatedAt.empty ())
            m_sCreatedAt = NowIso8601 ();

         m_bLoaded = true;

         if (m_bDirty)
            Save ();
      }
   }

   // The changelog goes only once the document that includes it is on disk.

   void Save ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (m_bLoaded)
      {
         m_nSize_Log = 0;

         if (!m_bProtect)
         {
            std::string     sPathname_Json      = m_sPathname + ".json";
            std::string     sPathname_Json_Temp = sPathname_Json + ".temp";
            std::string     sJson               = Text (m_jData, 2);
            std::error_code ec;

            std::filesystem::create_directories (std::filesystem::path (sPathname_Json).parent_path (), ec);

            std::ofstream file (sPathname_Json_Temp, std::ios::trunc);
            file << sJson;
            file.close ();

            bool bSaved = !file.fail ();

            if (bSaved)
            {
               std::filesystem::rename (sPathname_Json_Temp, sPathname_Json, ec);

               bSaved = !ec;
            }

            if (bSaved)
            {
               uintmax_t nSize = std::filesystem::file_size (sPathname_Json, ec);

               if (!ec)
                  m_nSizeBytes = static_cast<uint64_t> (nSize);

               m_bDirty       = false;
               m_bLog_Partial = false;

               Log_Delete ();
            }
            else Warn ("Document could not be saved, and its changes stay in the .log");
         }
      }
   }

   void Evict ()
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      if (m_bDirty)
         Save ();

      m_jData   = nlohmann::json ();
      m_bLoaded = false;
      m_bDirty  = false;
   }

   void TouchAccess ()
   {
      m_sLastAccessedAt = NowIso8601 ();
      m_nAccessCount++;
   }

   void Meta_Save (CONTAINER* pContainer)
   {
      std::string sPathname_Meta      = m_sPathname + ".meta";
      std::string sPathname_Meta_Temp = sPathname_Meta + ".temp";

      nlohmann::json jMeta;

      if (pContainer)
      {
         const CONTAINER::CID* pCID = pContainer->Identity ();

         jMeta[UNIT_META_KEY_FINGERPRINT]       = pCID->sFingerprint;
         jMeta[UNIT_META_KEY_ORGANIZATION]      = pCID->sOrganization;
         jMeta[UNIT_META_KEY_ORGANIZATION_HASH] = pCID->sOrganizationHash;
         jMeta[UNIT_META_KEY_CONTAINER]         = pCID->sContainer;
         jMeta[UNIT_META_KEY_PERSONA_HASH]      = pCID->sPersonaHash;
         jMeta[UNIT_META_KEY_TRUST]             = static_cast<int> (pCID->eTrust);
      }

      jMeta[UNIT_META_KEY_SCOPE]             = static_cast<int> (m_eScope);
      jMeta[UNIT_META_KEY_SIZE_BYTES]        = m_nSizeBytes;
      jMeta[UNIT_META_KEY_CREATED_AT]        = m_sCreatedAt;
      jMeta[UNIT_META_KEY_LAST_ACCESSED_AT]  = m_sLastAccessedAt;
      jMeta[UNIT_META_KEY_ACCESS_COUNT]      = m_nAccessCount;

      std::error_code ec;
      std::filesystem::create_directories (std::filesystem::path (sPathname_Meta).parent_path (), ec);

      std::ofstream file (sPathname_Meta_Temp, std::ios::trunc);
      if (file.is_open ())
      {
         file << Text (jMeta, 2);
         file.close ();

         std::filesystem::rename (sPathname_Meta_Temp, sPathname_Meta, ec);
      }
   }

   // ---------------------------------------------------------------------------
   // JSON access
   // ---------------------------------------------------------------------------

   // Records a change already made to the document, and tells every silo that
   // holds it. A silo can stay attached for as long as the engine runs, so a long
   // changelog is folded into the document here rather than left to Detach.

   void Changed (const std::string& sPath, const nlohmann::json& jEntry)
   {
      m_bDirty = true;
      TouchAccess ();
      Log_Append (jEntry);

      if (m_nSize_Log > UNIT_LOG_MAX)
         Save ();

      for (SILO* pSilo : m_apSilo)
      {
         if (pSilo->Container ())
            pSilo->Container ()->Context ()->Host ()->OnStorageUnitChanged (pSilo, m_eScope, sPath);
      }
   }

   nlohmann::json Get (const std::string& sPath) const
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      nlohmann::json       jResult;
      std::vector<SEGMENT> aSegment;

      if (Path_Parse (sPath, aSegment))
      {
         const nlohmann::json* pjValue = Path_Find (aSegment, aSegment.size ());

         if (pjValue)
            jResult = *pjValue;
      }

      return jResult;
   }

   void Set (const std::string& sPath, const nlohmann::json& jValue)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      std::vector<SEGMENT> aSegment;

      if (!Path_Parse (sPath, aSegment))
         Warn ("Set ignored: bad path " + sPath);
      else if (IsDeep (jValue, UNIT_DEPTH_MAX))
         Warn ("Set ignored: too many levels in the value for " + sPath);
      else
      {
         Apply_Set (aSegment, jValue);

         Changed (sPath, nlohmann::json::array ({ "Set", sPath, jValue }));
      }
   }

   void Remove (const std::string& sPath)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      std::vector<SEGMENT> aSegment;

      if (!Path_Parse (sPath, aSegment))
         Warn ("Remove ignored: bad path " + sPath);
      else if (Path_Find (aSegment, aSegment.size ()))
      {
         Apply_Remove (aSegment);

         // A crash between saving the document and deleting the .log replays the
         // .log on a document that already has its changes. Removing an array
         // entry twice would remove two, so what is left of the array is logged.

         if (!aSegment.empty ()  &&  aSegment.back ().bIndex)
            Changed (sPath, nlohmann::json::array ({ "Set", sPath.substr (0, sPath.rfind ('[')), *Path_Find (aSegment, aSegment.size () - 1) }));
         else
            Changed (sPath, nlohmann::json::array ({ "Remove", sPath }));
      }
   }

   bool Has (const std::string& sPath) const
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      std::vector<SEGMENT> aSegment;

      return Path_Parse (sPath, aSegment)  &&  Path_Find (aSegment, aSegment.size ());
   }

   std::string Json () const
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      return Text (m_jData, 2);
   }

   void Json (const std::string& sJson)
   {
      std::lock_guard<std::recursive_mutex> guard (m_mxUnit);

      nlohmann::json jData = nlohmann::json::parse (sJson, nullptr, false);

      if (jData.is_discarded ())
         Warn ("Document ignored: the text cannot be read");
      else if (IsDeep (jData, UNIT_DEPTH_MAX))
         Warn ("Document ignored: too many levels");
      else
      {
         m_jData = std::move (jData);

         Changed ("", nlohmann::json::array ({ "Set", "", m_jData }));
      }
   }

   UNIT*                         m_pUnit;
   ISTORAGE_IMPL*                m_pIStorage_Impl;
   eSILO_SCOPE                   m_eScope;
   std::string                   m_sPathname;

   nlohmann::json                m_jData;
   bool                          m_bLoaded;
   bool                          m_bDirty;
   bool                          m_bProtect;
   bool                          m_bLog_Partial;
   uint32_t                      m_nCount_Open;
   uint32_t                      m_nCount_Load;
   size_t                        m_nSize_Log;
   std::vector<SILO*>            m_apSilo;

   // Meta sidecar fields
   uint64_t                      m_nSizeBytes;
   std::string                   m_sCreatedAt;
   std::string                   m_sLastAccessedAt;
   uint32_t                      m_nAccessCount;

   mutable std::recursive_mutex  m_mxUnit;
};

// ===========================================================================
// UNIT
// ===========================================================================

UNIT::UNIT (ISTORAGE_IMPL* pIStorage_Impl, eSILO_SCOPE eScope, const std::string& sPathname) :
   m_pImpl (new Impl (this, pIStorage_Impl, eScope, sPathname))
{
}

UNIT::~UNIT ()
{
   delete m_pImpl;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

bool                    UNIT::IsLoaded       () const { return m_pImpl->m_bLoaded; }
bool                    UNIT::IsDirty        () const { return m_pImpl->m_bDirty; }
SNEEZE::eSILO_SCOPE     UNIT::GetScope       () const { return m_pImpl->m_eScope; }
const std::string&      UNIT::Pathname       () const { return m_pImpl->m_sPathname; }
uint64_t                UNIT::SizeBytes      () const { return m_pImpl->m_nSizeBytes; }
const std::string&      UNIT::CreatedTime    () const { return m_pImpl->m_sCreatedAt; }
const std::string&      UNIT::LastAccessTime () const { return m_pImpl->m_sLastAccessedAt; }
uint32_t                UNIT::AccessCount    () const { return m_pImpl->m_nAccessCount; }

// ---------------------------------------------------------------------------
// Methods
// ---------------------------------------------------------------------------

void           UNIT::Open       (SILO* pSilo)                                             {        m_pImpl->Open  (pSilo); }
uint32_t       UNIT::Close      (SILO* pSilo)                                             { return m_pImpl->Close (pSilo); }

void           UNIT::Attach     ()                                                        {        m_pImpl->Attach      (); }
void           UNIT::Detach     (CONTAINER* pContainer)                                   {        m_pImpl->Detach      (pContainer); }

void           UNIT::Load       ()                                                        {        m_pImpl->Load        (); }
void           UNIT::Save       ()                                                        {        m_pImpl->Save        (); }
void           UNIT::Evict      ()                                                        {        m_pImpl->Evict       (); }

void           UNIT::TouchAccess ()                                                       {        m_pImpl->TouchAccess (); }
void           UNIT::Meta_Save  (CONTAINER* pContainer)                                   {        m_pImpl->Meta_Save   (pContainer); }

nlohmann::json UNIT::Get        (const std::string& sPath)                          const { return m_pImpl->Get         (sPath); }
void           UNIT::Set        (const std::string& sPath, const nlohmann::json& j)       {        m_pImpl->Set         (sPath, j); }
void           UNIT::Remove     (const std::string& sPath)                                {        m_pImpl->Remove      (sPath); }
bool           UNIT::Has        (const std::string& sPath)                          const { return m_pImpl->Has         (sPath); }
std::string    UNIT::Json       ()                                                  const { return m_pImpl->Json        (); }
void           UNIT::Json       (const std::string& sJson)                                {        m_pImpl->Json        (sJson); }
