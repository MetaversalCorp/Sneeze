# Network — Resource Fetching, Caching, and WebSockets

The `network` module provides handle-based, type-agnostic resource fetching and
caching. HTTP and HTTPS files persist on disk across restarts. Files with a
cryptographic hash are additionally integrity-verified. A `file://` URL is never
cached: each open reads the file again, and only a caller that was granted local
access (`CACHE::File_Open` with `bLocal`) can read it, and only inside the
context's folder (`LOCAL_SCOPE`).

It also owns the engine's **WebSocket** support (`SOCKET`), which shares nothing
with the fetch machinery beyond living on the same singleton — see
[WebSockets](#websockets) at the end.

The fetch side is split into two tiers, mirroring `STORAGE`/`SILO` and
`CONSOLE`/`STREAM`:

- **NETWORK** — an engine-owned singleton (one per `ENGINE`, constructed with
  `ENGINE*`). Owns the deduplicated **asset** tier (one `ASSET` per cached URL,
  now shared across every context) and the background fetch machinery.
- **CACHE** — a per-container handle opened from `NETWORK::Cache_Open()`. Owns
  the **file** tier (the `FILE` handles for one container) and forwards asset
  operations to its `NETWORK`.

Each `CONTAINER` opens exactly one `CACHE` for its lifetime; reach it via
`CONTAINER::Cache()`.

## Architecture

```
NETWORK (engine singleton, constructor takes ENGINE*)
 ├── m_umpAsset: pathname -> ASSET*      (active assets with FILE handles)
 ├── m_apCache: vector<CACHE*>           (open per-container handles)
 ├── m_nAssetIx_Next / m_nAssetIx_Reserve (monotonic asset counter + reserve ceiling)
 ├── m_umsReset: key -> ISO timestamp    (per-primary-container clears)
 ├── m_sTime_Stale                       (global stale floor, always a real timestamp)
 ├── network_reset.json                  (counter + global floor + reset map)
 ├── m_apSocket: vector<SOCKET*>         (open WebSockets, all containers)
 ├── m_pSocket_Hub                       (asio/websocketpp io thread, created on first socket)
 ├── m_mxNetwork_Reset  (recursive, mutable) (m_umsReset + m_sTime_Stale + counter + file)
 ├── m_mxNetwork_Cache  (recursive)      (m_apCache registry)
 ├── m_mxNetwork_Asset  (recursive)      (m_umpAsset)
 └── m_mxNetwork_Socket (recursive)      (m_apSocket + hub creation)

CACHE (per-container handle, ctor takes INETWORK_IMPL* + CONTAINER*)
 ├── m_pINetwork_Impl                    (forwards Asset_Open/Close, Path)
 ├── m_pContainer                        (identity for disk paths; resolves Host via Context)
 ├── m_apFile: vector<FILE*>             (this container's FILE handles)
 ├── m_nNextFileIx                       (monotonic file counter)
 ├── m_bCacheEnabled                     (stamped onto each new FILE)
 └── m_mxCache (recursive_mutex)

ASSET (internal, pImpl, one per URL — owned by NETWORK)
 ├── STATE lifecycle: IDLE -> FETCHING -> VALIDATING -> READY / FAILED
 ├── m_nCount_Open (structural)
 ├── m_nCount_Attach (active listeners, triggers fetch)
 ├── m_pAsset_Fetch (IJOB*, current fetch job)
 └── Meta sidecar (.meta) per asset

FILE (per-caller handle, pImpl — owned by CACHE)
 ├── ICACHE_IMPL* m_pICache_Impl         (its single owner — cache + forwarders)
 ├── IFILE* listener
 ├── Snapshot fields (three phases: Initial, Progress, Final)
 ├── m_bPending_Close / m_bPending_Clear (dual-flag deletion)
 └── Path computation (persona/fp/container/diskkey fan-out)
```

`FILE` reaches everything through `ICACHE_IMPL`: its file lifecycle
(`File_Clear`/`File_Close`/`File_Reset`) is implemented by `CACHE`, while asset
operations and the permanent cache path are forwarded by `CACHE` to `NETWORK`.
The host (`ICONTEXT`) is no longer forwarded by `NETWORK`; `CACHE` resolves it
itself via `m_pContainer->Context()->Host()`, since one engine-wide `NETWORK`
serves many contexts.

All public types (`eASSET_STATE`, `eASSET_EXT`, `FILE`, `IFILE`, `IENUM_FILE`,
`CACHE`, `NETWORK`) are peers in the `SNEEZE` namespace.

## Usage

### Basic Fetch

```cpp
class MY_LISTENER : public SNEEZE::IFILE
{
   void OnFileReady (SNEEZE::FILE* pFile) override { /* use pFile->ReadData() */ }
   void OnFileFailed (SNEEZE::FILE* pFile) override { /* handle failure */ }
};

MY_LISTENER listener;
SNEEZE::CACHE* pCache = pContainer->Cache ();
SNEEZE::FILE* pFile = pCache->File_Open (sUrl, &listener);
// ... later:
pFile->Close ();
```

### Hash-Verified Fetch

```cpp
SNEEZE::FILE* pFile = pCache->File_Open (sUrl, sSriHash, 0, &listener);
```

### Passive Open (no fetch)

```cpp
SNEEZE::FILE* pFile = pCache->File_Open (sUrl, nullptr);   // null listener
// Returns valid handle in IDLE state; no fetch triggered
```

## Container Lifecycle

- **NETWORK::Cache_Open (pContainer)** — creates a `CACHE`, registers it in
  `m_apCache`, calls `CACHE::Initialize()` (registered-before-init, mirroring
  `STORAGE::Silo_Open`), fires `OnNetworkCacheCreated`, and returns it. Called
  by `CONTAINER::Open()`.
- **NETWORK::Cache_Close (pContainer, pCache)** — fires `OnNetworkCacheDeleted`
  (routed via `pContainer->Context()->Host()`), unregisters and deletes the
  `CACHE` (which deletes its remaining `FILE`s). Called by `CONTAINER::Close()`.
  The container is passed explicitly because `NETWORK` no longer stores one.
- **NETWORK::Cache_Enum (IENUM_CACHE*)** — enumerates every registered `CACHE`.
  Now engine-wide (spans all contexts), so a per-context inspector must filter.
- A leaked `CACHE` (container never closed it) is reaped by `~NETWORK`, which
  deletes all registered caches directly (no host callback — the owning contexts
  are already gone) before draining the asset map.

## File Lifecycle

- **CACHE::File_Open** — creates FILE, finds-or-creates ASSET (via NETWORK).
  With listener: implicit Attach triggers fetch. Without: passive open.
  A `file://` URL is granted the context's `LOCAL_SCOPE` only when the caller
  passes `bLocal` and the path is inside that folder. Any other local open still
  gets a handle, and the fetch then fails. Local files use a unique disk key,
  live in the transitory tree, and are read by `AGENT::FETCH::Execute_Local`,
  never by curl. Writes (POST and the other non-GET/HEAD verbs) are refused.
- **FILE::Close** — sets pending-close, calls Detach immediately. FILE stays in
  the cache's history for the inspector until also pending-clear.
- **FILE::Clear** — inspector dismissal toggle. Fires OnNetworkFileDeleted.
- **FILE::Reset** — marks ASSET for destruction on last detach.
- **File deleted** only when BOTH `m_bPending_Close` AND `m_bPending_Clear`.
- **CACHE::Clear** — sweeps one cache's files, clearing each.
- **NETWORK::Reset (sKey)** — stamps the current time against a primary-container
  key in `m_umsReset` and persists. This is the context-wide "clear cache"
  recorded durably; see *Clearing the Cache* below. A blanket network-wide clear
  was removed in the singleton migration — it no longer makes sense when one
  `NETWORK` serves every context. `CONTEXT::Logout` is currently a no-op for the
  same reason.

## Clearing the Cache — Why It Is Hard in a Multi-Origin Browser

"Clear the cache and reload" is one of the most familiar commands in a web browser, and in that world it is conceptually simple. A web browser is **single-origin**: a tab shows one web site at a time, that site is the origin, and clearing the cache means throwing away the files belonging to that one origin and fetching them fresh. There is never any ambiguity about *what* you are clearing, because there is only ever one thing it could be.

A metaverse browser does not work that way. It is **multi-origin** by nature. When you open a context (the metaverse equivalent of a tab), it loads a single **primary fabric** — but that fabric is just the starting point. The primary fabric's container can load other containers, those containers can load still more, and as you move through the world the browser continuously loads and unloads containers. A single context might, over the course of a long session lasting hours or even days, have touched hundreds of different containers from
dozens of different organizations. The context is not "a site." It is a living, changing **collection of containers** — the ones it has already visited, the ones currently in the scene, and the ones it may yet encounter.

This is what makes "clear the cache of this context" genuinely ambiguous. It is the equivalent of standing in a web browser tab that has, over a week, displayed a hundred different web sites, and saying "clear the cache on this tab." Which sites? Everything it has ever shown? Only what is on screen right now? Everything it might show in the future? The command, as stated, does not say — and in a metaverse browser there is no single origin to fall back on.

### Where the command comes from

Two things can ask for a cache clear, and **neither of them names a specific container**:

1. A **URL-level** request — the metaverse analog of "clear cache and hard reload," issued when a context loads or reloads.
2. The **Inspector** — a developer pressing a "clear cache" button.

Both are aimed at a *context*. So the design has to answer the ambiguity on the user's behalf: given a context-wide request, what does the browser actually clear?

### The resolution: clear the whole context, key the record to the primary fabric's container

Two questions are easy to conflate here, and they have different answers: *what does the clear affect*, and *where is the fact that it happened recorded*. Keeping them separate is the key to the whole design.

**What the clear affects: the whole context.** A clear request is context-wide. It does not single out one container — it marks every cached file the context relies on as stale, so the entire context refetches as it continues to run and load containers. This matches what the user means: when they say "clear the cache and reload," they are talking about the experience in front of them — the whole scene — not one fabric buried within it.

**Where it is recorded: under the key of the primary fabric's container.** The browser still needs a durable, stable place to write down the simple fact "this context's cache was cleared at time T." The natural anchor is the context's **primary fabric's container** — the one fabric that defines the context and persists across reloads. (The distinction matters: it is the *container*, the concrete identity-bearing runtime instance of the fabric, not the fabric definition in the abstract.) The record is not physically written inside that container's own folder; it is held centrally (see *How it works in code* below) under the container's **key**. The primary fabric's container is therefore the **home of the record, not the limit of the clear**.

This still borrows the web browser's intuition. In a web browser, clearing the cache "on a tab" is a durable statement keyed to the **site currently occupying that tab**: it outlives the tab, and reopening that site later still sees the clear. The metaverse analog keys that durable statement to the primary fabric's container — the stable identity of what the context is "on" — while letting the clear itself sweep the context as a whole.

### Making the clear durable

A clear that only affects the live, in-memory copy would evaporate the moment the fabric reloads — reload the same fabric and its stale files would come right back. To make the clear *stick*, the record is persisted to disk, keyed by the primary fabric's container. Because the key is stable, the clear survives a reload of that fabric in the same context, and it is still in effect if the same fabric is loaded again later, even in a brand-new context. When a context loads a primary fabric's container, the network layer resolves that container's key against the stored record and applies it.

### One timestamp per primary container

The record does not need to be elaborate. Earlier designs imagined a structured set of cache rules; the simplification is to reduce it to **a single timestamp** per primary container key. The meaning is simply: *any cached file created before this moment is stale and must be refetched.* Clearing the cache is nothing more than stamping that timestamp with the current time. From then on, whenever the context requests a cached file, the network layer compares the file's `createdAt` against the stamp — the file survives iff `createdAt >= stamp` — and serves from disk or refetches accordingly. A reset request arriving when a context initializes simply re-stamps.

### How it works in code

The whole mechanism lives in `network_reset.json`, a single file directly under the engine's cache root (it is **not** scattered per container). It carries three things:

- **A map of primary-container key → stale timestamp.** One entry per container that has been explicitly cleared. A key with no entry has never been cleared.
- **A global stale floor (`m_sTime_Stale`).** A single timestamp applied to *every* key. It is always a real timestamp, never empty.
- **The monotonic asset-index counter (`nAssetIx_Next`).** This is *unrelated to staleness* — it is the durable fetch identity persisted per asset as `nMetaIx`. It rides in the same file because it is correlated state, and it is written reserve-ahead (a ceiling `RESERVE_BLOCK` indices ahead) so a crash skips at most one block while disk writes stay rare.

The effective stale time for a request is the **later** of the global floor and the key's own entry (the most aggressive clear wins). Staleness is wall-clock time, not the asset index: the asset's `createdAt` is compared directly against that resolved timestamp.

`CACHE::Discard (sUrl)` drops one cached GET, the disk files and an idle in-memory asset, so the next open fetches it. A fetch of that URL already in flight is left to finish. Other URLs stay. The resource manager uses this when a tile link that carries a `session` comes back HTTP 400: the tileset document that issued the session (its own URL has no `session`) is discarded and fetched again.

Because the currency is a timestamp, **losing or corrupting `network_reset.json` is not fatal.** A failed load sets the global floor to "now," which makes every asset created in a prior session stale — an implicit, whole-cache clear that requires no tree traversal and deletes no files; surviving files simply refetch on next access. The very first run (no file yet) takes the same path and sets the baseline floor; since no cached file can predate the first run, that floor excludes nothing real. The floor is then persisted like any other state, so the implicit clear is itself durable across the next clean load.

### Two contexts that share a primary fabric share the clear

Because the record is keyed by the primary fabric's container — one durable entry — any context whose primary fabric is *that same container* resolves *that same entry*. The direct and intended consequence: if two contexts (two tabs) are running the same primary fabric and you clear the cache in one of them, the other is cleared too. They resolve the same key, so the stale timestamp they apply is identical.

This is, once again, exactly the web-browser intuition. If you have the same site open in two tabs and clear its cache, you expect both tabs to be affected; and after closing the site and reopening it in a fresh tab, you expect the clear to still be in effect, because clearing a site's cache is a durable statement about *that site*, not about one transient tab. Sharing the record is precisely what makes that behavior fall out naturally.

### The flip side: contexts with *different* primaries do not share the clear

The opposite case is just as important, and it is a deliberate decision rather than an accident. Suppose two contexts (tabs) are running at once. In context A, you clear the cache. One of the subsidiary containers loaded inside A's scene happens to be the **primary** fabric of context B.

When you clear in A, A stamps the timestamp under **its own** primary fabric's container key, and that clear lifts into A's running network layer — so A's live copy of that shared subsidiary is treated as cleared. But A does **not** stamp the entry under that subsidiary's *own* key. Therefore context B — where that very fabric is the primary — resolves **no durable clear**. Its cache is untouched.

This is exactly the web-consistent answer, and it is correct: you cleared the fabric *you* were standing in, along with your live view of what it had loaded — you did not reach across and clear someone else's primary site just because it happened to be embedded in yours. It is a deliberate scoping decision, not an oversight.

## How Long a Cached Reply Lasts

The engine's own files (fabrics, modules, textures, models) are used from the cache until it is cleared. A WASM module's `GET` is a question as often as it is a file, so it follows the server instead: `REQUEST::bExpire`, which `WASM_NETWORK` sets, uses a cached reply again only for as long as the reply's own headers allow.

- `Cache-Control: max-age` counts from when the reply arrived, less its `Age`. `no-store` and `no-cache` mean not at all. `Expires` is read when there is no `max-age`. A reply with none of these is not used again.
- The moment it ends is kept with the asset as `sFreshUntil`, in the same form as `sCreatedAt`. A sidecar without it counts as expired.
- A request that carries a hash ignores all this, since bytes that match a hash cannot go stale.

**An error is never used again, whoever asks.** A module's request keeps a 404 or a 429 with its body (`bAnyStatus`), but the next open of that URL asks the server.

An expired reply is dropped when something asks for it again, not before. `FILE::Attach` does not fetch, so the inspector can still read one. A file that was closed on an earlier fetch keeps the status and times it got, and is not told about later ones.

## Request Deduplication

Multiple callers opening the same URL share a single ASSET — even across different `CACHE`s and now across different contexts, because assets are keyed by disk pathname in the single engine-wide `NETWORK`. Each caller gets its own FILE handle. All listeners are notified when the fetch resolves. (This global dedup is also what eliminates two tabs writing the same on-disk cache file concurrently.)

## Disk Storage

```
<PermanentPath>/<persona>/<fp[0:2]>/<fp[2:24]>/<container>/Network/<dk[0:2]>/
    ├── <dk[2:]>.data    (cached payload)
    ├── <dk[2:]>.meta    (sidecar metadata JSON)
    └── <dk[2:]>.temp    (in-flight download)
```

The identity prefix `<persona>/<fp[0:2]>/<fp[2:24]>/<container>` is owned by
`CONTAINER` (`CONTAINER::Path_Permanent_All()`); subsystems append only their own
segment. The `Network` folder is the `CACHE`'s segment.

Disk key is truncated SHA-1 of URL (24 hex chars). First 2 chars form a
fan-out directory.

`CACHE` exposes the container-level path helpers (parallel to `SILO` and
`FILE`): `CACHE::Path()` returns the container's cache root
(`<container>/Network`, i.e. `CONTAINER::Path_Permanent_All()` + `"Network"`).
`FILE` builds on `CACHE::Path()` via `ICACHE_IMPL::Path()`; assets never
re-derive the identity prefix. `CACHE::DisplayName()` returns the container's
display name. The `Network` directory is created once at `CACHE::Initialize()`;
each `ASSET` creates its own `<dk[0:2]>` leaf at open. `network_reset.json` lives
directly under the engine cache root (`<sPath_Root>/network_reset.json`, passed to
`NETWORK::Initialize`) — a single engine-wide file holding the asset-index counter,
the global stale floor, and the per-primary-container reset map (see *Clearing the
Cache*). It is never scattered per container.

## SRI Hash Format

`algorithm-hexdigest` — supports `sha256`, `sha384`, `sha512`.

## Concurrency

Fetches are dispatched as `JOB_FETCH` jobs via `NETWORK::Queue_Post_Fetch` ->
`ENGINE` -> `CONTROL` -> `POOL_QUEUE`. 16 `AGENT::FETCH` workers perform
blocking curl downloads for `http` and `https` only (`CURLOPT_PROTOCOLS_STR`).
A `file://` job is read on the same workers by `Execute_Local`.

All FILE notifications (OnFileReady/OnFileFailed) are asynchronous — even for
cached files, delivered via notify-only JOB_FETCH jobs to prevent re-entrancy.
A cached asset stays READY between opens, so the next open does not reload
the sidecar.

## Notifications (ICONTEXT)

```cpp
OnNetworkCacheCreated (CACHE*)
OnNetworkCacheDeleted (CACHE*)

OnNetworkFileCreated (FILE*)    // returns bool (host-decides pattern)
OnNetworkFileChanged (FILE*)
OnNetworkFileDeleted (FILE*)
```

## Thread Safety

`NETWORK` carries three independent locks rather than one. They guard unrelated
state (the reset record, the cache registry, the asset map), are never needed
together, and replaced a single coarse `m_mxNetwork` so cache work and asset work
no longer serialize against each other.

- `NETWORK::m_mxNetwork_Reset` — `m_umsReset`, `m_sTime_Stale`, the asset-index
  counter, and `network_reset.json`; locked by every `Reset_*` and by
  `Asset_Index`. `mutable` (const `Reset_Stale` locks it), recursive
  (`Reset`/`Asset_Index` call `Reset_Save`).
- `NETWORK::m_mxNetwork_Cache` — the cache registry `m_apCache`; locked by every
  `Cache_*`. Recursive (`~NETWORK` holds it across `Cache_Close`).
- `NETWORK::m_mxNetwork_Asset` — the asset map `m_umpAsset`; locked by
  `Asset_Open` / `Asset_Close`.
- `NETWORK::m_mxNetwork_Socket` — the socket list `m_apSocket` and the lazy hub
  creation; locked by every `Socket_*`. Independent of the three above and never
  co-held with them (see [WebSockets](#websockets)).
- `CACHE::m_mxCache` — one cache's file list `m_apFile` (recursive, per cache).
- `ASSET::m_mxAsset` — one asset's state (recursive, per asset).
- `FILE::m_mxFile` — one file's state (recursive, per file).
- `FILE::m_bGuarded` — atomic bool, deadlock avoidance during fetch completion
  (see below).

### Lock Ordering

Cross-lock nesting follows one order, outermost-first:

`NETWORK::m_mxNetwork_Cache (registry) -> CACHE::m_mxCache (files) -> NETWORK::m_mxNetwork_Asset (map) -> ASSET::m_mxAsset`, with `NETWORK::m_mxNetwork_Reset` taken last and never co-held with `ASSET::m_mxAsset`.

- **Cache teardown** (`Cache_Close`, `~NETWORK`) holds the registry lock and
  deletes a `CACHE`, taking that cache's `CACHE::m_mxCache`. `~CACHE` deletes its
  `FILE`s, which re-enter `Asset_Close`; the recursive locks permit the same
  thread to nest.
- **File open/close** (`CACHE::File_Open`, `File_Close`, `Clear`, `~CACHE`)
  holds a cache's `CACHE::m_mxCache`, then drives `Asset_Open` / `Asset_Close`
  under `NETWORK::m_mxNetwork_Asset`, then the per-asset `ASSET::m_mxAsset`.
- **Reset comes last and stands alone**: `Asset_Open` stamps the index via
  `Asset_Index` (`NETWORK::m_mxNetwork_Asset` -> `NETWORK::m_mxNetwork_Reset`).
  The staleness lookup is resolved *before* the asset lock is taken — `FILE::Attach`
  calls `ICACHE_IMPL::Reset_Stale` (which locks `m_mxNetwork_Reset` and releases
  it) and passes the resulting timestamp string into `ASSET::Attach`. So the reset
  lock is never held together with `ASSET::m_mxAsset`.

Splitting the old single `m_mxNetwork` removed two inversions: the
cache-registry vs asset-map conflict (one lock, taken in both orders by
`Cache_Close` and `File_Close`) and the reset vs asset conflict (`Reset_Stale` is
resolved before the asset lock and shares no lock with the asset map).

### Fetch Completion and the Guard Flag

`ASSET::Impl::Fetch_Complete` runs on an `AGENT::FETCH` worker thread. It holds
the asset's `ASSET::m_mxAsset` while snapshotting and notifying every attached
FILE. A listener callback (`OnFileReady` / `OnFileFailed`) typically calls
`pFile->Close()`, which flows through `CACHE::Impl::File_Close`. If both
pending flags are set (`m_bPending_Close` and `m_bPending_Clear`), `File_Close`
acquires that cache's `CACHE::m_mxCache` to drop the cache's ownership of the
file. Taking `m_mxCache` while `m_mxAsset` is still held deadlocks against a
thread that holds `m_mxCache` and is waiting on `m_mxAsset` (for example
`File_Open` -> `Asset_Open`).

A per-FILE atomic guard (`m_bGuarded`) defers that close until the asset lock
is released:

1. While `m_mxAsset` is held, `Fetch_Complete` copies `m_apFile` and calls
   `Retain()` on each FILE, then arms `Guard(true)`.

2. A listener `Close()` during the callback reaches `Close_Guarded`. The guard
   is still set, so the exchange clears it and the close returns without
   `Pending_Close` and without taking `m_mxCache`. `Fetch_Complete` sees the
   cleared guard and records the FILE in `apDelete`.

3. After `m_mxAsset` is released, `Fetch_Complete` calls `Close()` on each
   recorded FILE. That close takes the locks in an order that does not invert
   with `File_Open`. It then drops the fetch job's asset open count
   (`Detach(nullptr)` and `Asset_Close(nullptr)`) and `Release()`s every pin.

The cache list owns one reference (`m_nRef` starts at 1). `Retain` / `Release`
adjust it only while `m_mxAsset` is held (or `m_mxFile`, before an asset is
attached). `File_Close`, `File_Clear`, `Clear`, and `~CACHE` drop the cache
reference instead of deleting the FILE, and they drop `m_mxCache` before
`Release`. The FILE, including `m_mxFile`, is destroyed only when the count
reaches 0. A cache teardown on the callback thread, or a cross-thread close
that arrives before the deferred `Close`, therefore cannot free an object
`Fetch_Complete` still uses. `Release` unlocks before the delete, so the
FILE destructor can take `m_mxAsset` and run `Asset_Close` without unlocking
a mutex the delete just destroyed. The destructor calls the network's
`Asset_Close` directly, since a pin can outlive the FILE's cache.

A pin protects the fetch worker, not a second closer. A thread waiting in
`Close_Guarded` for `m_mxAsset` holds no reference, so a FILE must have one
closer. A listener whose owner can be destroyed on another thread leaves the
close to that owner, as `WASM_FETCH` leaves it to its `FABRIC`.

### Notify-Only Fetch Completion

When a FILE attaches to an ASSET that is already READY or FAILED, a notify-only
`ASSET_FETCH` job is posted to the fetch pool instead of delivering the callback
synchronously. This prevents re-entrancy during `File_Open` / `Initialize`.

The asset stays READY or FAILED while that job is in flight. Each attaching
FILE is queued, and one notify job delivers the queue: SnapshotFinal,
Notify_Changed, and the listener callback for those files only, each pinned as
in `Fetch_Complete`. A FILE that attaches while the job is running joins the
same queue. A real fetch that finishes clears the queue, because its completion
already notified every open file.

A READY asset stays in memory after its last FILE closes. The sidecar is
written when the asset is destroyed, or when `Reset` marks it. The next open
of that URL reuses the loaded meta and does not read the sidecar again. A
FAILED asset is reset and dropped when its last FILE closes, so the next open
tries the fetch again.

## WebSockets

A `SOCKET` is a live conversation, not a resource. It has no `ASSET` behind it,
nothing it carries is cached or written to disk, and it is not inspectable yet.
That makes it a much shorter story than the fetch tier above: `NETWORK` owns a
flat list of open sockets and one io thread they share.

```
NETWORK
 ├── m_apSocket: vector<SOCKET*>   (every open socket, all containers)
 ├── m_pSocket_Hub                 (created on the first Socket_Open)
 └── m_mxNetwork_Socket            (recursive; guards both of the above)

SOCKET (per-caller handle, pImpl)
 ├── m_pHub / m_pContainer / m_pListener
 ├── m_bState: CONNECTING -> OPEN -> CLOSING -> CLOSED
 ├── m_sUrl / m_sProtocol / m_sError
 └── Impl : ISOCKET_LINK           (how the hub calls back)

SOCKET_HUB (internal, one per NETWORK)
 ├── asio::io_context + work guard + one std::thread
 ├── websocketpp client (TLS)   for wss://
 ├── websocketpp client (plain) for ws://
 └── m_apEntry: vector<shared_ptr<ENTRY>>  (one per live connection, keyed by ISOCKET_LINK*)
```

### Opening and closing

`NETWORK::Socket_Open (pContainer, sUrl, sProtocol, pListener)` returns a
`CONNECTING` socket, or null if the URL is not `ws://` or `wss://`. Connecting is
asynchronous: the handshake settles later and the listener hears
`OnSocketOpened` or `OnSocketFailed`. `sProtocol` is the comma-separated
subprotocol list to offer, or empty to offer none.

The **hub is created lazily** on the first `Socket_Open`, so a session that never
opens a socket never starts an io thread.

Two calls end a socket and they are not the same one, which mirrors the browser:

- `SOCKET::Close (wCode, sReason)` runs the closing handshake. `OnSocketClosed`
  still arrives, so a caller learns the close completed the same way it would if
  the server had initiated it. The socket stays readable.
  The `wCode` it reports is the code the **peer** sent, and `bClean` says whether
  the handshake actually completed -- the browser's `CloseEvent.wasClean`. A peer
  that vanishes without a close frame reports 1006 and not clean, whether it
  vanished before the connection opened or long after.
- `NETWORK::Socket_Close (pSocket)` retires the handle: it closes the socket if
  it is still up, detaches it from the hub, and destroys it. The pointer is dead
  once this returns.

### Threading

Every `ISOCKET` callback arrives on the hub's io thread, never on the thread that
opened the socket, and the `pData` a message carries is valid only for the
duration of the call. An implementation hands the news off; it does not work in
place.

`ISOCKET_LINK` is the inside half of that: `SOCKET::Impl` implements it, and the
hub calls it with the connection's own lock held. **A link callback must not call
back into the hub or its own `SOCKET`** — `SOCKET::Impl` releases `m_mxSocket`
before it calls the `ISOCKET` listener for exactly this reason. `m_mxNetwork_Socket`
is independent of the three fetch locks and never co-held with them.

`SOCKET_HUB::Detach` is the load-bearing guarantee for teardown: once it returns,
no callback for that link is running or ever will, so the `SOCKET` behind it is
safe to destroy. Connections are held as `shared_ptr<ENTRY>` and the websocketpp
handlers capture `weak_ptr`, so a detached connection winding down in the io
thread cannot resurrect a dead link.

### Limits

A frame in either direction is capped at `kSOCKET_FRAME_MAX` (16 MB), the same
ceiling a guest request gets. A conversation that needs more than that per
message wants a fetch, not a socket.

TLS uses BoringSSL through asio, verifying against the same embedded Mozilla CA
bundle curl uses (`g_szCaCertPem`), with hostname verification on. BoringSSL has
no OS trust store to fall back on, so that bundle is not optional: both builds
generate it at build time from `cacert.pem` via `tools/GenCaCert/gencacert.py`
(CMake calls the script while configuring; the MSVC project runs it from a
`GenCaCert` pre-build target into `msvc/generated/`).

## Socket.IO

A `SOCKETIO` is a live Socket.IO conversation, not a WebSocket and not a
resource. It has no `ASSET` behind it. `NETWORK` owns a flat list of open
connections; each one owns its own `sio::client` (official socket.io-client-cpp)
and that client's io thread. There is no shared hub.

```
NETWORK
 ├── m_apSocketIO: vector<SOCKETIO*>
 └── m_mxNetwork_SocketIO

SOCKETIO (per-caller handle, pImpl)
 ├── m_pClient: sio::client
 ├── m_eState: CONNECTING -> OPEN -> CLOSING -> CLOSED
 └── m_sUrl / m_sError
```

`NETWORK::SocketIO_Open (pContainer, sUrl, pListener)` returns a `CONNECTING`
connection, or null if the URL is not `http://`, `https://`, `ws://`, or
`wss://`. Reconnection is off, so Failed / Closed is final the way a SOCKET
close is.

Two calls end a connection and they are not the same one:

- `SOCKETIO::Close ()` is Socket.IO `disconnect`. `OnSocketIOClosed` still
  arrives. The handle stays readable.
- `NETWORK::SocketIO_Close (pSocketIO)` retires the handle: it disconnects if
  still up (`sync_close`), then destroys it. The pointer is dead once this
  returns.

`ISOCKETIO` callbacks arrive on the client's io thread. `pData` is valid only
for the duration of the call. Built-in `connect` / `disconnect` /
`connect_error` stay off `OnSocketIOEvent`; they are Opened / Closed / Failed.
An ack is `OnSocketIOAck`. Failed is always followed by Closed with code 1006.

A payload in either direction is capped at `kSOCKETIO_PAYLOAD_MAX` (16 MB).

## Files

| File | Contents |
|------|----------|
| `include/Network.h` | Public header — eASSET_STATE, FILE, IFILE, IENUM_FILE, CACHE, eSOCKET_STATE, ISOCKET, IENUM_SOCKET, SOCKET, eSOCKETIO_STATE, ISOCKETIO, IENUM_SOCKETIO, SOCKETIO, NETWORK |
| `Network.cpp` | NETWORK + Impl (asset tier, Cache_Open/Close/Enum, Socket_Open/Close/Enum, SocketIO_Open/Close/Enum, reset/staleness, fetch queue) |
| `Cache.cpp` | CACHE + Impl (file tier — File_Open/Close/Clear/Reset/Enum; forwards assets) |
| `Asset.cpp` | ASSET + Impl + ASSET_FETCH (fetch lifecycle, FetchComplete) |
| `File.cpp` | FILE + Impl (snapshots, path computation, dual-flag deletion) |
| `LocalFile.h/.cpp` | LOCAL_SCOPE: the folder a context opened from a local file may read |
| `Socket.cpp` | SOCKET + Impl (state machine) and SOCKET_HUB + Impl (asio io thread, websocketpp endpoints, TLS) |
| `SocketIO.cpp` | SOCKETIO + Impl (sio::client, emit / emit-with-ack, on_any) |
| `Network.h` | Private header — INETWORK_IMPL, ICACHE_IMPL (the FILE's single owner), ISOCKET_LINK, SOCKET_HUB, ASSET |
