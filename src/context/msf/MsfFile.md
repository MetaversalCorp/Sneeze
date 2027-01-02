# MSF — Metaverse Spatial Fabric File

The `msf` module provides signing and verification of `.msf` files using
RFC 7515 JWS compact serialization, plus plain JSON (unsigned) MSF support.

`MSF` is the single class for the full lifecycle: parsing, signing, verification,
certificate management, and typed payload access. `MSF::CHAIN` handles X.509
chain validation. Both are in the `SNEEZE` namespace.

Public header: `include/Msf.h`.

## Reading and Verifying

```cpp
#include <Msf.h>

SNEEZE::MSF msf;
msf.TrustedCert_Add (sCaPem);

// Parse — always populates all fields, even if invalid
msf.Parse (sJwsOrJson, sUrl);

// Verify (optional — parsed data is available either way)
msf.Signature_Verify ();
msf.Chain_Verify ();

// Read results
msf.Algorithm ();            // "RS256"
msf.Fingerprint ();          // SHA-256 of leaf cert's SPKI
msf.Organization ();         // from cert subject
msf.OrganizationHash ();     // truncated SHA-256 of organization
msf.IsSignatureValid ();
msf.IsChainTrusted ();
msf.IsChainExpired ();

// Inspect payload
msf.Container ();            // container name
msf.Application_Name ();     // what the fabric calls itself, for people
msf.Service_Names ();         // vector<string> (the declared service names)
msf.Service_Has ("Map");      // bool
msf.Service ("Map");         // nlohmann::json (the named service's whole object)
msf.Modules ();              // vector<MODULE>
msf.Payload ();              // const nlohmann::json& — the raw payload, by reference (no copy)
msf.Successor ();            // successor fingerprint
```

### Parse accepts both JWS and plain JSON

`Parse(sInput, sUrl)` detects the format:
- **JWS compact serialization** (signed) — splits header.payload.signature,
  decodes certificates, extracts fingerprint. The certificate identity is used
  only when the signature is valid. An invalid signature opens the fabric as
  unsigned, with the same synthetic identity plain JSON gets, so a copied
  certificate opens none of its owner's storage.
- **Plain JSON** (unsigned) — parses directly, generates a synthetic fingerprint
  from SHA-256 of the URL + content (100% untrustworthy, unique per file)

`Container()` must be a string that is a single folder name: at most 128
characters, no `/ \ : * ? " < > |`, no leading or trailing space, no trailing
dot, and not a DOS device name. `IsContainerValid()` is that check. An empty
name is allowed.

The `sUrl` parameter is always required.

## Composing and Signing

```cpp
SNEEZE::MSF msf;
msf.Container ("poker-table");
msf.Service_Add ("Map", nlohmann::json {{"sNamespace", "com.example.game"}, {"sService", "websocket"}, {"sConnect", "wss://rt.example.com/game"}});
msf.Module_Add ("https://cdn.example.com/game.wasm", "sha256-a1b2c3...");
msf.Cert_Add (sLeafPem);
msf.Cert_Add (sCaPem);

std::string sJws = msf.Sign (sPrivateKeyPem, "RS256");
```

## Application

`Application` is an optional block in the payload in which a fabric says what it is:

```json
"Application": { "sName": "Solar System", "sIcon": "icon.png", "sLogo": "logo.png" }
```

| Method | Key | Meaning |
|--------|-----|---------|
| `Application_Name ()` | `sName` | The name shown to people. It can change. |
| `Application_Icon ()` | `sIcon` | The URL of a square icon, shown beside the name, resolved against the fabric's own. Empty when a fabric from the network names a local file. |
| `Application_Logo ()` | `sLogo` | The URL of a logo of any shape, resolved the same way. It has the name in it, so it is shown in place of the icon and the name where there is room for it. |

Every key is optional. One that is missing, or is not text, is empty. A fabric
with a logo is shown by its logo, one with an icon by its icon and name, and one
with neither by its name. None of them
says which fabric it is: that is the owner's fingerprint and the container, which
fabrics that serve one purpose share.

## Services

`Services` is a **name-keyed JSON object** in the payload (not an array): each key is a service name and its value is a free-form object carrying whatever fields the fabric author chose (a map service, for example, uses `sNamespace`, `sService`, `sConnect`, `bAuth`, `sRootUrl`, `wClass`, `twObjectIx`). The engine does not impose a fixed shape, so the API hands back whole service objects rather than a fixed struct:

| Method | Returns | Meaning |
|--------|---------|---------|
| `Service_Add (sName, service)` | `void` | Add/replace the named service (value is any `nlohmann::json` object). |
| `Service_Remove (sName)` | `bool` | Remove the named service; `true` if it existed. |
| `Service_Has (sName)` | `bool` | Whether a service is declared under that name. |
| `Service (sName)` | `nlohmann::json` | The named service's whole object (null if absent). |
| `Service_Names ()` | `vector<string>` | The declared service names. |

Guest WASM modules read the same objects on demand, by name, through the SDK's `SERVICES` subsystem (`pFabric.Services ().Get ("Map")`), which returns the service's whole JSON as text - the host serves it from this payload block.

## Nested Types

### MSF::MODULE

| Field | Type | Description |
|-------|------|-------------|
| `sUrl` | `string` | Download URL |
| `sHash` | `string` | SHA-256 hex digest |

### MSF::CERT

| Field | Type | Description |
|-------|------|-------------|
| `sSubject` | `string` | Certificate subject |
| `sIssuer` | `string` | Certificate issuer |
| `sOrganization` | `string` | Organization from subject |
| `sSerial` | `string` | Serial number (hex) |
| `sNotBefore/After` | `string` | Validity dates |
| `sKeyType` | `string` | "RSA", "EC", or "unknown" |
| `nKeyBits` | `int` | Key size in bits |
| `bIsCA` | `bool` | CA or leaf |

### MSF::CHAIN

X.509 chain validation via BoringSSL's `X509_STORE`. Loads the OS root
certificate store automatically. Computes the leaf certificate's SPKI
fingerprint (SHA-256).

Static utilities (no MSF instance needed):
- `Cert_DecodeDerBase64()` / `Cert_DecodePem()` — parse cert metadata
- `Fingerprint_Compute()` — SHA-256 of SPKI from base64 DER
- `PublicKey_Extract()` — extract public key as PEM
- `Pem_ToDerBase64()` — convert PEM to base64 DER
- `String_Hash()` — SHA-256 of arbitrary string

## Supported Algorithms

RS256, RS384, RS512, ES256, ES384, ES512.

## Older formats

`Msf_Convert (jPayload, jOut, Report)` (declared in `Msf.h`) brings a payload
up to the current format and returns true if anything changed:

- every node tree in the older format (an object with a `Head.Self`) is
  rewritten in the current node format;
- a current-format node's `Orbit`/`Spin` `dtxPeriod`/`dtxOrigin` become
  `dttxPeriod`/`dttxOrigin`;
- `Services` as an array becomes an object (`{}`);
- `Primary.Camera` `Position`/`Rotation` become `dp3Position`/`dq4Rotation`;
- `Primary.Ambient` `fColor` becomes `rgbColor`, and `Primary.Directional`
  `Rotation`/`fColor` become `dq4Rotation`/`rgbColor` (colours as `"RRGGBB"`).

`MSF_CONVERT_REPORT` counts the trees, nodes and other keys converted and lists
anything worth a look (`MSF_CONVERT_NOTE`: what, how many, the first node or
key). SCENE runs it on every loaded payload (`OnMsfReady`, after verification),
and the apps' `--convert-msf` writes the result to a file. It is temporary,
removed on or after March 31, 2027.

## Files

| File | Contents |
|------|----------|
| `include/Msf.h` | MSF class, MODULE, CERT, CHAIN; `Msf_Convert` |
| `MsfFile.cpp` | MSF implementation (parse, sign, verify, payload access) |
| `Chain.cpp` | CHAIN implementation (X509_STORE, fingerprint, cert utilities) |
| `MsfConvert.cpp` | Temporary: `Msf_Convert`, which brings an older payload up to the current format |
