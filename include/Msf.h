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

#ifndef SNEEZE_MSF_H
#define SNEEZE_MSF_H

namespace SNEEZE
{
   class MSF
   {
   public:
      // --- Nested types ---

      struct MODULE
      {
         std::string sUrl;
         std::string sHash;
      };

      struct CERT
      {
         std::string sSubject;
         std::string sIssuer;
         std::string sOrganization;
         std::string sSerial;
         std::string sNotBefore;
         std::string sNotAfter;
         std::string sKeyType;
         int         nKeyBits;
         bool        bIsCA;
      };

      class CHAIN
      {
      public:
         CHAIN ();
         ~CHAIN ();

         CHAIN (const CHAIN&) = delete;
         CHAIN& operator= (const CHAIN&) = delete;
         CHAIN (CHAIN&&) = delete;
         CHAIN& operator= (CHAIN&&) = delete;

         bool Validate (const std::vector<std::string>& aX5cEntries, std::string& sError);

         std::string LeafFingerprint () const;

         const std::vector<CERT>& Certs () const;

         void TrustedCert_Add (const std::string& sPem);

         static CERT        Cert_DecodeDerBase64 (const std::string& sB64, bool bIsCA);
         static CERT        Cert_DecodePem       (const std::string& sPem, bool bIsCA);
         static std::string Fingerprint_Compute  (const std::string& sB64Der);
         static std::string PublicKey_Extract    (const std::string& sB64Der);
         static std::string Pem_ToDerBase64      (const std::string& sPem);
         static std::string String_Hash          (const std::string& sInput);

      private:
         void TrustStore_Load ();

         struct IMPL;
         IMPL*              m_pImpl;
         std::vector<CERT>  m_aCertInfos;
      };

      // --- Lifecycle ---

      explicit MSF (ENGINE* pEngine = nullptr);
      ~MSF ();

      MSF (const MSF&) = delete;
      MSF& operator= (const MSF&) = delete;
      MSF (MSF&&) = delete;
      MSF& operator= (MSF&&) = delete;

      // --- Parse & Export ---

      bool        Parse (const std::string& sJws, const std::string& sUrl);
      std::string Sign  (const std::string& sPrivateKeyPem,
                         const std::string& sAlgorithm = "RS256");

      // --- Verification ---

      bool Signature_Verify ();
      bool Chain_Verify ();

      // --- Trust store ---

      void TrustedCert_Add (const std::string& sPem);

      // --- Certificate chain ---

      void                      Cert_Add    (const std::string& sPem);
      bool                      Cert_Remove (int nIndex);
      const std::vector<CERT>&  Certs       () const;
      int                       Cert_Count  () const;

      // --- Payload (bulk) ---

      void                  Payload (const nlohmann::json& payload);
      const nlohmann::json& Payload () const;

      // --- Payload (typed fields) ---

      void        Container  (const std::string& sContainer);
      std::string Container  () const;

      // True when the container name can be one folder on disk. An absent or
      // empty name is valid.
      bool        IsContainerValid () const;
      void        Successor  (const std::string& sSuccessor);
      std::string Successor  () const;

      // --- Application (what the fabric says about itself; every key is optional) ---
      //
      // All are for people, and can change. The icon is square. The logo is of any
      // shape and has the name in it, so it is shown in place of both. Each is a
      // URL, already resolved against the fabric's own, and empty when a fabric
      // from the network names a local file.

      std::string Application_Name () const;
      std::string Application_Icon () const;
      std::string Application_Logo () const;

      // --- Services (a name-keyed object; each service carries arbitrary fields) ---

      void                       Service_Add    (const std::string& sName, const nlohmann::json& service);
      bool                       Service_Remove (const std::string& sName);
      bool                       Service_Has    (const std::string& sName) const;
      nlohmann::json             Service        (const std::string& sName) const;
      std::vector<std::string>   Service_Names  () const;

      // --- Modules ---

      void                  Module_Add    (const std::string& sUrl, const std::string& sHash);
      bool                  Module_Remove (const std::string& sUrl);
      std::vector<MODULE>   Modules       () const;

      // --- Status ---

      bool        IsSignatureValid    () const;
      bool        IsChainTrusted      () const;
      bool        IsChainExpired      () const;

      std::string Algorithm           () const;
      std::string Fingerprint         () const;
      std::string Organization        () const;
      std::string OrganizationHash    () const;

      // The identity of a document whose signature proves nothing: hashes of
      // where it came from and what it holds, the same ones plain JSON gets.
      std::string Fingerprint_Unsigned      () const;
      std::string OrganizationHash_Unsigned () const;
      std::string DisplayOrganization () const;
      std::string SignatureError      () const;
      std::string ChainError          () const;

   private:
      std::string Application_Text (const char* szKey) const;
      std::string Application_Url  (const char* szKey) const;

      nlohmann::json             m_pJson_Payload;
      std::string                m_sUrl;
      std::string                m_sAlgorithm;
      std::string                m_sFingerprint;
      std::string                m_sOrganization;
      std::string                m_sOrganizationHash;
      std::string                m_sRawJws;
      std::string                m_sFingerprint_Unsigned;
      std::string                m_sOrganizationHash_Unsigned;
      std::string                m_sSignatureError;
      std::string                m_sChainError;
      bool                       m_bSignatureValid;
      bool                       m_bChainTrusted;
      bool                       m_bChainExpired;
      bool                       m_bParsed;

      std::vector<std::string>   m_aX5cEntries;
      std::vector<CERT>          m_aCertInfos;
      std::vector<std::string>   m_aCertsPem;

      CHAIN                      m_certChain;
      ENGINE*                    m_pEngine;
   };

   // ---------------------------------------------------------------------------
   // SCHEDULED FOR DELETION ON OR AFTER MARCH 31, 2027, with everything listed
   // at the top of src/context/msf/MsfConvert.cpp.
   //
   // Msf_Convert -- brings a fabric document (an MSF payload) up to the current
   // format:
   //   - every node tree in the older node format (Head.Self, Type, Transform,
   //     Properties, aChildren) is rewritten in the current one (SneezeDoc
   //     spec/msf-node-tree.md, Appendix A);
   //   - a Services list becomes an object;
   //   - Primary.Camera Position / Rotation become dp3Position / dq4Rotation,
   //     Primary.Directional Rotation becomes dq4Rotation, and the fColor of
   //     Primary.Ambient and Primary.Directional becomes rgbColor ("RRGGBB").
   // The engine passes every fabric it loads through it, so the readers know
   // only the current format, and the apps' --convert-msf writes its output.
   //
   // Each note is something dropped or guessed, with how many nodes or keys it
   // affected and the first of them; a note already in aNote is counted again
   // rather than added. Returns true when anything changed; jOut is the
   // document either way.
   // ---------------------------------------------------------------------------

   struct MSF_CONVERT_NOTE
   {
      std::string        sText;
      size_t             nCount;
      std::string        sLabel;
   };

   struct MSF_CONVERT_REPORT
   {
      size_t                          nTree;     // older node trees rewritten
      size_t                          nNode;     // nodes in them
      size_t                          nKey;      // other keys rewritten
      std::vector<MSF_CONVERT_NOTE>   aNote;
   };

   bool Msf_Convert (const nlohmann::ordered_json& jPayload, nlohmann::ordered_json& jOut, MSF_CONVERT_REPORT& Report);
}
#endif // SNEEZE_MSF_H
