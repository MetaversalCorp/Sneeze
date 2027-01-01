# Storage — Persistent JSON Document Store

The `storage` module provides persistent, per-persona, per-organization JSON
document storage — analogous to `localStorage`/`sessionStorage` in a web
browser but with native JSON documents instead of flat key-value pairs.

## Architecture

```
STORAGE (engine singleton, constructor takes ENGINE*)
 ├── m_umpUnit: pathname -> UNIT*      (one per JSON file, shared across SILOs)
 ├── m_apSilo: vector<SILO*>          (one per Silo_Open call)
 ├── m_mxStorage_Silo (recursive_mutex)
 └── m_mxStorage_Unit (recursive_mutex)

UNIT (one per JSON file on disk)
 ├── nlohmann::json document (in-memory cache)
 ├── .meta sidecar, .log changelog (JSONL write-ahead)
 ├── m_apSilo: vector<SILO*>          (the SILOs holding this UNIT; change fan-out)
 ├── m_nCount_Open (lifetime) / m_nCount_Load (cache)
 └── m_mxUnit (recursive_mutex)

SILO (groups four UNITs for a container)
 ├── CONTAINER* m_pContainer          (null in a silo with no container)
 ├── m_asPath indexed by eSILO_SCOPE [4]
 ├── UNIT* indexed by eSILO_SCOPE [4]
 ├── m_nCount_Attach
 └── Path-based API: Get/Set/Remove/Has/Json
```

All public types (`eSILO_SCOPE`, `SILO`, `IENUM_SILO`, `STORAGE`) are peers
in the `SNEEZE` namespace.

## Usage

```cpp
SILO* pSilo = pContext->Storage ()->Silo_Open (pContainer);
pSilo->Attach ();

pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name", "Dean");
pSilo->Set (kSILO_SCOPE_PERMANENT_CONTAINER, "player.chips", 5000);
auto jName = pSilo->Get (kSILO_SCOPE_PERMANENT_CONTAINER, "player.name");
bool bHas  = pSilo->Has (kSILO_SCOPE_PERMANENT_CONTAINER, "player.chips");
pSilo->Remove (kSILO_SCOPE_PERMANENT_CONTAINER, "player.chips");

// Organization storage (shared with other containers from same org)
pSilo->Set (kSILO_SCOPE_PERMANENT_ORG, "org.theme", "dark");

// Bulk JSON
std::string sJson = pSilo->Json (kSILO_SCOPE_PERMANENT_CONTAINER);
pSilo->Json (kSILO_SCOPE_TEMPORARY_CONTAINER, "{\"session\": {\"start\": 12345}}");

pSilo->Detach ();
pContext->Storage ()->Silo_Close (pContainer, pSilo);
```

## Silos With No Container

The engine and the host application each keep what they remember in a silo of
their own, which belongs to no container:

```cpp
SILO* pSilo = pEngine->Storage ()->Silo_Open (sPath_Permanent, sPath_Temporary, ENGINE::sUSER_DEFAULT);
pSilo->Attach ();

pSilo->Set (kSILO_SCOPE_PERMANENT_DEVICE, "window.x", 100);
pSilo->Set (kSILO_SCOPE_PERMANENT_USER,   "homepage", sUrl);

pSilo->Detach ();
pEngine->Storage ()->Silo_Close (pSilo);
```

The caller names the two folders. The device's units, shared by every user, sit in
`Storage` in each, and the user's units in `<user>/Storage`, just as a container's
folder sits inside its organization's. A user's name is 12 hex digits, zeros until
there are identities. The scopes are the same four under other names (`_DEVICE` for
`_ORG`, `_USER` for `_CONTAINER`).

Such a silo has a null `Container ()`, is named for its user, sends no
notifications, and is left out of `Silo_Enum`. Everything else, from paths to the
changelog, is the same.

The engine's own folder is `sAppDataPath/Sneeze/Engine`, beside the cache and not
part of it (see `Sneeze.md`, "Settings"), and its temporary one is `Engine` in the
session folder. A host application puts its temporary folder in the session folder
too (`ENGINE::Path_Session ()`), under a name of its own, so it is cleaned up with
it; the silo must be closed before the engine is deleted.

## Scope Enum

```cpp
enum eSILO_SCOPE
{
   kSILO_SCOPE_PERMANENT_ORG       = 0,   // shared across org, survives restarts
   kSILO_SCOPE_PERMANENT_CONTAINER = 1,   // private to container, survives restarts
   kSILO_SCOPE_TEMPORARY_ORG       = 2,   // shared across org, wiped on session end
   kSILO_SCOPE_TEMPORARY_CONTAINER = 3,   // private to container, wiped on session end

   // The same four in a silo with no container
   kSILO_SCOPE_PERMANENT_DEVICE, kSILO_SCOPE_PERMANENT_USER,
   kSILO_SCOPE_TEMPORARY_DEVICE, kSILO_SCOPE_TEMPORARY_USER,
};
```

## Path Navigation

Dot notation for objects, brackets for arrays:

| Path | Meaning |
|------|---------|
| `player.name` | `root["player"]["name"]` |
| `game.scores[0]` | `root["game"]["scores"][0]` |
| `game.poker.table[5].color` | Deep nested access |

Intermediate objects auto-created on `Set()`. Array indices auto-extend. `Get()`
and `Has()` never change the document, and `Remove()` of a missing path creates
nothing.

A path that cannot be read is ignored: `Set()` and `Remove()` log a warning, `Get()`
returns null, and `Has()` returns false. That is an index that is not a number or is
over `UNIT_INDEX_MAX` (65535), a bracket left open, or more than `UNIT_DEPTH_MAX`
(64) levels. A value with more levels than that is ignored too, as is bulk `Json()`
text with more levels or that is not JSON. Text that is not valid UTF-8 has its bad
bytes replaced when it is written.

An **empty path** (`""`) addresses the root document itself: `Get("")` returns
the whole document, `Set("", v)` replaces it, `Remove("")` clears it to `{}`,
and `Has("")` is always true (the root is always present). The bulk `Json()`
accessors are the same operation with string I/O and remain for callers that
want the raw JSON text.

## Two-Counter Ownership

- **m_nCount_Open** — how many SILOs reference this UNIT (lifetime in map)
- **m_nCount_Load** — how many consumers have JSON data loaded (cache state)

Attach increments load count (calls Load on 0->1). Detach decrements (saves +
evicts on 1->0). Org UNITs shared across containers via m_nCount_Open.

A SILO counts its own attachments too (`m_nCount_Attach`), since its container and
the inspector can both be attached to it. It attaches its four units with the first
and detaches them with the last. Closing a silo lets go of any that are left.

## Crash Durability — JSONL Changelog

Every mutation appends a JSONL line to a `.log` sidecar (`["Set","path","value"]`).
On clean save, the `.json` is written and `.log` deleted. On crash recovery,
`.log` is replayed on top of the last `.json`.

- The `.log` is deleted only once the `.json` that includes it is on disk. If the
  save fails, the `.log` stays and is replayed at the next load.
- A `.log` that passes `UNIT_LOG_MAX` (256 KB) is folded into the `.json` at once,
  since a silo can stay attached for as long as the engine runs.
- A `.json` that opens but cannot be read is renamed to `.json.damaged` and the
  document starts empty. If the rename fails, or the `.json` or `.log` exists but
  cannot be opened, nothing is saved over the original, and changes stay in the
  `.log` until a later load.
- Removing an array entry is logged as a `Set` of what is left of the array, so a
  `.log` can be replayed on a document that already has its changes.
- A line that could not be written is warned about, and the next one starts on a new
  line, so half a line never spoils another.

## Disk Layout

Organization-scoped data lives at the fingerprint (org) tier — shared by every
container under that identity. Company-scoped data lives under the container.

```
Org scope   (CONTAINER::Path_*_Org + "Storage"):
<PermanentPath>/<persona>/<fp-2>/<fp-22>/Storage/
    ├── organization.json          (org permanent)
    ├── organization.meta
    └── organization.log
<TemporaryPath>/<persona>/<fp-2>/<fp-22>/Storage/
    └── organization.json          (org temporary)

Company scope (CONTAINER::Path_* + "Storage"):
<PermanentPath>/<persona>/<fp-2>/<fp-22>/<container>/Storage/
    ├── container.json             (container permanent)
    ├── container.meta
    └── container.log
<TemporaryPath>/<persona>/<fp-2>/<fp-22>/<container>/Storage/
    └── container.json             (container temporary)

No container (the folders given to Silo_Open; .meta and .log as above):
<sPath_Permanent>/Storage/device.json
<sPath_Permanent>/<user>/Storage/user.json
<sPath_Temporary>/Storage/device.json
<sPath_Temporary>/<user>/Storage/user.json
```

`SILO` builds these from `CONTAINER`'s path accessors and appends only the
`Storage` segment; the identity prefix is owned by `CONTAINER`, never re-derived
in `SILO`. Each scope's leaf directory is created by `UNIT::Open` on first open
(the `UNIT` owns its own directory, parallel to how `ASSET` owns its cache dir).

## Notifications (ICONTEXT)

Two tiers, mirroring `NETWORK` (`Cache` handle tier + `File` leaf tier):

```cpp
// Handle tier — fired by STORAGE in Silo_Open / Silo_Close
OnStorageSiloCreated (SILO*)
OnStorageSiloDeleted (SILO*)

// Leaf tier — fired by UNIT (Unit.cpp)
OnStorageUnitCreated (SILO*, eSILO_SCOPE)
OnStorageUnitChanged (SILO*, eSILO_SCOPE, const std::string& sPath)
OnStorageUnitDeleted (SILO*, eSILO_SCOPE)
```

Because one `STORAGE` serves every context, the host is self-resolved through the
silo's container: `pSilo->Container()->Context()->Host()`. `Silo_Close` takes
`(CONTAINER*, SILO*)` so the silo-deleted callback can be routed.

**Cross-context fan-out.** A `UNIT` is deduplicated engine-wide by pathname, so two
contexts holding the same org/company file share one `UNIT`. `UNIT::Open(pSilo)` /
`Close(pSilo)` track the holding silos in `m_apSilo` and fire
`OnStorageUnit{Created,Deleted}` for that one silo. A mutation (`Set`/`Remove`/the
`Json` setter) calls `UNIT::Notify_Changed`, which loops `m_apSilo` and fires
`OnStorageUnitChanged` to **every** holding silo — so all contexts sharing the
`UNIT` are notified, not just the writer's. The `Json` setter passes an empty path.
This is the structural analog of `ASSET` driving `FILE::Notify_Changed`, except a
`UNIT` is both the shared object and the leaf, so it drives its own fan-out.

## Thread Safety

- `STORAGE` — `m_mxStorage_Silo` + `m_mxStorage_Unit` (recursive_mutex; silo registry vs unit registry)
- `UNIT` — `m_mxUnit` (recursive_mutex per unit)
- `SILO` — `m_mxSilo` (mutex)

## Files

| File | Contents |
|------|----------|
| `include/Storage.h` | Public header — eSILO_SCOPE, SILO, IENUM_SILO, STORAGE |
| `Storage.cpp` | STORAGE + Impl (Silo_Open/Close/Enum, Unit_Open/Close, paths) |
| `Unit.cpp` | UNIT + Impl (JSON access, path navigation, changelog, meta) |
| `Silo.cpp` | SILO (path-based API, Attach/Detach, scope routing) |
| `Storage.h` | Private header — UNIT, ISTORAGE_IMPL |
