# WASM — WebAssembly Sandbox

The `wasm` module provides the sandboxed execution environment for WebAssembly
modules loaded from MSF fabric payloads. It manages the Wasmtime engine,
isolated stores, compiled instances, and host function bindings.

## Architecture

```
WASM_RUNTIME (owns wasm_engine_t)
 ├── WASM_TIMERS (one engine-wide timer service, shared by every store)
 ├── WASM_STORE (one per container identity)
 │    ├── WASM_INSTANCE (url + sha256)
 │    └── WASM_INSTANCE (url + sha256)
 └── WASM_STORE (another container)
```

## WASM_RUNTIME

Top-level manager. Owns the shared Wasmtime engine and all active stores.

```cpp
DEP::WASM_RUNTIME runtime;
runtime.Initialize ();

auto* pStore = runtime.Store_Open ();
// ... add instances ...
runtime.Store_Close (pStore);
```

## WASM_STORE

Isolated execution context identified by (persona hash, fingerprint, container
name). Multiple fabrics from the same organization and container share one store.

`Fabric_AddRef()` / `Fabric_ReleaseRef()` track fabric usage. When refcount
reaches zero, the store is eligible for destruction.

## WASM_INSTANCE

A single compiled WASM module within a store. Identity is URL + SHA-256.

Lifecycle:
1. **Compile** (engine, bytes, size)
2. **Open** (fabricIx, params) — refcount 0->1 fires Initialize, then Open
3. **Close** (fabricIx) — Close, then refcount 1->0 fires Finalize

## Host Functions — the single-`Call` ABI

Every guest -> host request crosses **one** Wasmtime import:

```
Call (i32 nPacketOffset, i32 nPacketSize) -> i64        module "Sneeze"
```

The guest packs a request into its own linear memory (an 8-byte
`SNEEZE_ABI_PACKET_HEADER` — `wType`, `wMethod`, `dwSize` — followed by a
method-specific payload) and passes its offset and size. `Call` reads the
header, routes on `(wType, wMethod)` to the owning subsystem, and returns an
`i64` (a created object index, a `0/1` status, a boolean, or the byte size an
out-buffer needs). This replaces the former ~30 named imports (`Console.Log`,
`Scene.Node_Root`, …): a module compiled once keeps loading as the engine grows
new methods, because a new method is a new **number**, never a new symbol.

The full contract — the `wType`/`wMethod` registry and every payload's field
layout — lives in **`sdk/include/sneeze_abi.h`**, which the host includes and
every language SDK mirrors.

The host also looks up a small set of guest **exports** for the reverse
direction and for memory handshakes:

| Export | Signature | Used by |
|--------|-----------|---------|
| `Alloc` | `(i32 nSize) -> i32` | host writes into guest memory (Open snapshot, events) |
| `Free` | `(i32 nOffset, i32 nSize)` | release an `Alloc` block |
| `Notify` | `(i32 nPacketOffset, i32 nPacketSize) -> i64` | host -> guest events (first user: `TIMER_FIRED`) |

### Subsystems and methods

Routed today (existing engine bodies, reached through `Call`). `wType` numbers
are the permanent registry from `sneeze_abi.h`:

- **DATA** (`wType` 1) — `Has`/`Get`, read-only reads of the fabric's config
  `Data` tree (the immutable analog of STORAGE, no scope).
- **CONSOLE** (`wType` 2) — `Log`/`Debug`/`Info`/`Warn`/`Error`/`Assert`/
  `Group`/`GroupCollapsed`/`GroupEnd`/`Count`/`CountReset`/`Time`/`TimeEnd`/
  `TimeLog`. Forwarded to the container's `STREAM` (`CONTAINER::Stream()`).
- **STORAGE** (`wType` 3) — `Has`/`Get`/`Set`/`Remove`. Forwarded to the
  container's `SILO` (`CONTAINER::Silo()`). Each call carries a scope selector
  (org/container × permanent/temporary) and a dot-notation path. An **empty
  path** (`""`) addresses the scope's root document (Get returns the whole
  document, Set replaces it, Remove clears it, Has reports the always-present
  root). `Get` returns the **full byte size** of the value (truncation when it
  exceeds the supplied buffer; pass length 0 to query the size).
- **FABRIC** (`wType` 7) — node-tree construction on the fabric's container.
  `Node_Map_Service`/`Node_Map_Service_Ex` hand the whole fabric to a
  browser-managed map service (the `Ex` form names a `Services[name]` entry the
  host reads itself); `Node_Map_Data`/`Node_Root`/`Node_Open`/`Node_Close` build
  the tree guest-side. Routed by `Dispatch_Fabric`, which forwards to
  `CONTAINER::Node_Root`/`Node_Open`/`Node_Close`/`Branch_Add` and `Map_Service_Land`.
- **SCENE** (`wType` 6) - scene-global state. It has no methods yet; the six
  `Ambient`/`Directional`/`Background` get/set calls are staged as methods 5-10
  (not implemented yet, below). Methods 1-4 are retired (see "Retired methods").
- **SERVICES** (`wType` 12) — `Has`/`Get`, read-only reads of the fabric's declared
  `Services` block keyed by service **name** (the name-keyed sibling of DATA). `Get`
  returns the named service's whole JSON object as text, for the guest to parse and
  optionally feed into `FABRIC::Node_Map_Service`.
- **NODE** (`wType` 8) - property writes and the matching reads on a live
  `MAP_OBJECT` found by object index. Writes, methods 1-9: `Position`/`Rotation`/
  `Scale`/`Scale_Axes`/`Bound`/`Name`/`Resource`/`Panel`/`Model` (the SDKs'
  `Position_Set` and the other `_Set` names). Reads (methods 10-17): the SDKs'
  `Position`/`Rotation`/`Scale`/`Scale_Axes`/`Bound`/`Name`/`Resource`/`Panel`.
  A read returns the stored value through the same out-buffer contract as
  `DATA` `Get` (full byte size; `nOutLen == 0` queries it). The `Scale` read is
  `d3Scale[0]`, the uniform factor the `Scale` write puts on every axis. The
  `Name` read is UTF-8 decoded from the object's UTF-16 name. `Model` has no
  read: the bytes are consumed into the render model and are not kept.
- **CHRONO** (`wType` 9) - the wall clock and all calendar logic, built on
  Eclips3's `Chrono.h`. `Wt`/`Ut`/`Tt`/`Mt` read the clock on one of the four
  time scales (`wt` Windows ticks, `ut` Unix ms, `tt` TT ticks since J2000.0,
  `mt` metaversal time), each rounded to the nearest unit. `Now`, `Moment`
  (from a value on any scale), `Set` (from calendar fields in a zone) and
  `Parse` fill a `SNEEZE_ABI_MOMENT` the guest caches and reads locally: the
  instant on all four scales plus three `SNEEZE_ABI_CALENDARTIME` breakdowns
  (`cvtUtc`, `cvtLocal`, `mvtMtc`). UTC, LOCAL and MTC are zones (how an
  instant is displayed); `mt` is the storage form. A civil fraction is in
  100 ns, so a moment taken from `wt` keeps its exact tick. `Set` fields roll
  over like JavaScript `Date`'s. `Format` writes ISO-8601 or a strftime spec
  for UTC/LOCAL and the mt text for MTC. Global - needs neither the store nor
  the container.
- **PERFORMANCE** (`wType` 10) - `Now`/`Origin`. Monotonic high-resolution clock
  (100 ns since the fabric's origin); `Origin` fills a `SNEEZE_ABI_MOMENT` with
  the wall time that origin corresponds to.
- **TIMER** (`wType` 11) — `Set`/`Clear` (guest -> host). Arms/disarms entries on
  the engine timer service (see below); `TIMER_FIRED` is the reverse `Notify`.
- **NETWORK** (`wType` 4) — two contiguous method blocks, both routed by
  `Dispatch_Network` and both backed by `WASM_NETWORK` (see below). **REQUEST**
  (methods 1-29) is an XHR-shaped HTTP exchange: `Request_Open`, header/timeout
  configuration, `Send`, then the response getters once `REQUEST_COMPLETED`
  arrives. The request URL is resolved against the calling fabric
  (`FABRIC::Resolve`). A local URL the fabric may not read is refused, and
  `Request_Open` returns 0. A granted local GET answers HTTP 200. Writes to a
  local file are refused. **SOCKET** (methods 30-59) is a browser-shaped WebSocket:
  `Socket_Open`, `Send_Text`/`Send_Binary`, `Recv`, `Close`, `Free`, plus the four
  `SOCKET_OPENED`/`RECEIVED`/`FAILED`/`CLOSED` reverse notifies.
- **SEARCH** (`wType` 13) - how a fabric answers the browser's search box.
  `Register` (with the placeholder for the empty box, its only argument: the name and icon
  shown are the MSF's `Application`) and `Unregister`, then `Result` and `Done`,
  which answer the query they name. `Result` carries one group as JSON; a malformed
  one is refused with a warning in the System Console, and one for a query that is
  over is refused quietly. `SEARCH_QUERY`/`CANCEL`/`ACTION` are the reverse
  notifies. See "Search" in `Scene.md`.
- **COPRESENCE** (`wType` 14) - a fabric that brings people together. `Register`
  takes its whole part of the quick menu as JSON, `Value` sets some of the controls
  in it, `Sound` says how everyone else is heard, and `Unregister` ends it. JSON that is not right is refused with a warning
  in the System Console. `COPRESENCE_FOCUS`/`EVENT`/`SOUND_RESULT` are the reverse notifies. See
  "Co-presence" in `Scene.md`.

**VIEWPORT** (`wType` 5) camera reads and writes are implemented.
`Position_Get` / `Rotation_Get` return the live eye in world metres and the
quaternion that turns identity +X onto the look direction (the basis published
last frame). `Position_Set` / `Rotation_Set` write the absolute pose and mark
it active. The compositor applies that pose once on the next frame, then
releases it, so a panel can move the free-fly camera and the user can fly
on from there. A second write in the same turn keeps the half already stored. `Pointer` (method 5) is host-to-guest only: the id of the
panel element that was clicked.

Registered numbers reserved but **not yet implemented** (they fall through to a
`0` result until their host bodies land): the SCENE globals
(`Ambient`/`Directional`/`Background`).

**Retired methods.** A retired method has no name in `sneeze_abi.h` and no call
in any SDK, so a module rebuilt against the current SDK cannot reach it, but
the host still answers it so a module compiled before it was retired keeps
working. Its number is never reused. The host's names for them are the
`kRETIRED_METHOD_*` values and the `RETIRED_*` structs in `Chrono.h`:

- SCENE 1-4, the node calls now on FABRIC: `Dispatch_Scene` maps each to its
  FABRIC method, forwards to `Dispatch_Fabric`, and logs a warning to the
  System Console naming the replacement.
- CHRONO 3-7 (`Now`, `Moment`, `Set`, `Parse`, `Format`) and PERFORMANCE 2
  (`Origin`), which filled the older 44-byte MOMENT (`RETIRED_MOMENT`: `wt`,
  `ut`, two 12-byte civil breakdowns, a zone). The `Retired_*` functions in
  `Chrono.cpp` keep their behaviour. CHRONO 1 and 2 (`Wt`, `Ut`) kept their
  numbers and meaning.

The `Call` callback receives the store pointer as its env, giving it the calling
container (one store per container; the packet's `twFabricIx` selects the fabric
within it) for storage scoping and — later — access control.

**Payload validation (`PAYLOAD`).** Each dispatcher decodes its payload through a
`PAYLOAD` cursor rather than raw pointer arithmetic. Every scalar read
(`U64`/`I32`/`F64`) is bounds-checked against the header's declared `dwSize`; a
read that would overrun poisons the cursor (and every subsequent read) instead of
touching out-of-bounds memory. A method is acted on only when `PAYLOAD::Exact()`
holds — no read overran **and** the cursor consumed the payload exactly — so an
under- or over-sized packet (including a zero-length one) is rejected without
side effects. `TIMER_SET` also accepts `ExactOrAlign()`: wasm32 pads an `i32`
that follows a `u64` so a packed 28-byte SET and an aligned 32-byte SET are
both valid (leftover must be fewer than 8 bytes). Variable-length content (strings, `SNEEZE_ABI_MAPOBJECT` /
`SNEEZE_ABI_MAP_SERVICE` blobs) is not in the payload itself; it is passed as
`(offset, len)` pairs and copied separately through the bounds-checked
`ReadWasm*` helpers, so the fixed-size payload is still fully validated by
`Exact()`.

String/byte I/O helpers move data across the WASM boundary:

- `ReadWasmString()` / `ReadWasmBytes()` — copy data out of WASM linear memory.
- `WriteWasmString()` — copy a UTF-8 string into WASM linear memory and return
  the full size the string requires (so callers can detect truncation and
  re-query with a larger buffer).
- `WriteWasmBytes()` — copy a raw struct (a filled `SNEEZE_ABI_MOMENT`) into
  WASM linear memory; same size/truncation contract as `WriteWasmString`.

## TIMER service (`WASM_TIMERS`) and the Notify path

`WASM_TIMERS` is the one engine-wide timer service, owned by `WASM_RUNTIME` and
reached via `Wasm_Runtime()->Timers()`. It is the only home for timer state:
the queue, the due math, and the store-teardown drain. The control module owns
only the metronome cadence.

**Arming (guest thread, inside a `Call`).** `Dispatch_Timer` routes
`TIMER_SET` to `Arm(store, twFabricIx, eUnit, nValue, qwParam, bRepeat)` and
`TIMER_CLEAR` to `Clear(store, twTimerIx)`. `eUnit` is `TICK` (1/64 s),
`MS`, or `HZ` (period = 1/`nValue` s). `Arm` returns a nonzero `twTimerIx`
(`0` on an invalid unit/value); the entry is keyed by **(store, id)** — the
store, not one instance, is the timer's home.

**Firing (TIMER agent pool).** The Control metronome signals the TIMER pool once
per wake (~1000 Hz); its agents drive `Claim` -> `WASM_STORE::Notify_Timer` ->
`Complete`. `Claim` hands each agent a distinct due entry and marks it in
flight, skipping any store that already has a fire in flight (single-flight per
store), so agents run in parallel across stores and never park on each other's
store lock; a skipped entry is claimed once its store's fire completes. `Notify_Timer` builds the `TIMER_FIRED` packet (header +
`twFabricIx`, `twTimerIx`, `qwParam`) and delivers it to every active instance
in the store via `WASM_INSTANCE::Notify_Guest` (the `Alloc`/write/`Notify`/`Free`
handshake, mirroring the Open snapshot push) — all under the store lock, so a
timer fire never enters a store's wasmtime context alongside an
`Instance_Open`/`Close`. `Complete` reschedules a repeat one period on (clamped
so a slow fire never bursts) or drops a one-shot.

A TIMER agent and a NETWORK agent can still meet on one store's lock: each pool
is single-flight on its own, and the store lock serializes the two.

**Teardown.** `WASM_RUNTIME::Store_Close` calls `WASM_TIMERS::Store_Close(store)`
before deleting the store: it cancels the store's entries and blocks until any
in-flight fire finishes, so no timer agent can touch a freed store. (At engine
shutdown the TIMER agents are already joined — CONTROL is destroyed before
WASM_RUNTIME — so leftover stores are dropped without a drain.)

**Testing.** The `--chrono` suite (`tests/ChronoTest.cpp`) exercises the host
side directly, without a WASM store: the `Chrono.*` clock/civil fills behind
CHRONO/PERFORMANCE, and the `WASM_TIMERS` scheduler (arm/claim/complete/clear
one-shot and repeat across TICK/MS/HZ, plus the store-close drain) using opaque
store keys. The end-to-end guest round-trip through `Notify_Guest` is covered
by a guest module rather than this host suite.

## NETWORK service (`WASM_NETWORK`)

`WASM_NETWORK` is the guest's side of the network, owned by `WASM_RUNTIME` and
reached via `Wasm_Runtime()->Network()`. It holds three handle tables — requests,
sockets, and Socket.IO — and one event queue that feeds the **NETWORK agent pool**
(`src/sneeze/control/AgentNetwork.cpp`), which drains it exactly the way the TIMER
pool drains timers: `Claim` -> `WASM_STORE::Notify_Network` -> `Complete`.
`Claim` takes the oldest event whose store has no delivery in flight and records
that store in `m_apStore_InFlight` until `Complete`, so one store's events are
delivered one at a time, in the order they were queued.

**Why the queue exists.** A fetch completes on a FETCH agent while the asset lock
is held; a socket reports on the network's io thread. Calling into wasmtime from
either place would enter a store from an arbitrary thread with a lock held. So
both directions only *enqueue*; a NETWORK agent does the delivery, taking the
store lock properly.

`m_mxNetwork` (the table lock) is therefore a **leaf lock** — never held while
calling into a `FILE`, a `CACHE`, a `SOCKET`, a `SOCKETIO`, or a store's wasmtime
context. Locks nest asset-then-table, never the reverse.

**Requests are snapshotted, not read live.** Status, headers, and body are copied
into the entry by `Request_Complete` on the FETCH agent, where the asset lock is
legitimately held and the data is known to be there. Every guest read afterwards
is a plain table read. XHR works the same way — `responseText` is a materialized
value, not a live view of a disk file. `WASM_NETWORK` never owns a `FILE`: the
`CACHE` does, and keeps it after close so the inspector can still read it. A `GET`
is answered from the cache only for as long as the server allowed, and an error
never is (`Network.md`, "How Long a Cached Reply Lasts").

**Sockets carry a receive queue.** A socket reports many times over its life, so
each `SOCKET_ENTRY` holds a `std::vector<MESSAGE>` the guest drains with `Recv`.
`Recv` pops the head only when the supplied capacity can hold the whole message,
so a guest can ask the head's size with capacity 0 and then ask again with a
buffer that fits — a message is never half-delivered and lost. The queue is
bounded (`SOCKET_QUEUE_MAX`): a guest that stops draining eventually overflows it,
after which messages are dropped and the entry's error text says so, rather than
letting a chatty server exhaust memory.

The two listeners differ in lifetime, and the reason is worth knowing. The request
`LISTENER` is **self-deleting** — a `FILE` calls exactly one of
`OnFileReady`/`OnFileFailed` per fetch, so the listener retires in that call.
`SOCKET_LISTENER` is **not**: it lives as long as its entry. What makes deleting it
safe is `NETWORK::Socket_Close`, which promises no callback is running or ever will
once it returns — so the socket is always closed first and the listener deleted
second.

**Socket.IO carries two queues.** Events from `on_any` go on the event queue
(`Recv_Event` peeks the name, `Recv` pops the payload). Acks from `Emit_*_Ex`
go on the ack queue (`Recv_Ack` after `IO_ACKED`). Both are bounded the same
way as the socket receive queue (`SOCKETIO_QUEUE_MAX`). The guest ABI still
says `IO_*`; the engine object is `SOCKETIO`. `SOCKETIO_LISTENER` has the same
lifetime as `SOCKET_LISTENER`: `NETWORK::SocketIO_Close` is what makes deleting
it safe.

**Teardown.** `Fabric_Close` drops everything one fabric opened; `Store_Close`
drops everything in a store and blocks until no delivery to that store is in
flight, so
`WASM_RUNTIME` can then delete the store. It runs *before* the container closes its
`CACHE`, so the FILEs are still valid. Sockets are retired the same way: the entry
is removed first, so a callback from a socket being detached finds nothing to
enqueue.

**Search and co-presence travel the same way.** `Search` queues a query, a
cancellation, or an action for a fabric's store as one more kind of event, and
`Copresence` a change of focus or of a control, so the compositor never enters a
guest. `WASM_STORE::Notify_Search` and `Notify_Copresence` deliver them.

**Testing.** The `--network` suite (`tests/NetworkTest.cpp`) covers the guest layer
directly against live endpoints: handle validation and store scoping, GET, POST,
non-2xx, abort, the size cap, and store teardown for requests; and for sockets, a
refused connection, handle scoping, and a full `wss://` echo round trip including
the query-first `Recv` and the `Close`-then-`Free` split.

## Dependencies

- **Wasmtime** v43.0.0 — C API for WASM compilation and execution.

## Files

| File | Contents |
|------|----------|
| `Wasm.h` | WASM_RUNTIME, WASM_TIMERS, WASM_NETWORK, WASM_STORE, WASM_INSTANCE declarations |
| `Wasm_Runtime.cpp` | WASM_RUNTIME implementation (owns the timer and network services) |
| `Wasm_Timers.cpp` | WASM_TIMERS — timer queue, Arm/Clear, Claim/Complete, store-close drain |
| `Wasm_Network.cpp` | WASM_NETWORK — request + socket + Socket.IO handle tables, event queue, Claim/Complete, teardown |
| `Wasm_Store.cpp` | WASM_STORE implementation (incl. `Notify_Timer`, `Notify_Network`, `Notify_Search`, `Notify_Copresence`) |
| `Wasm_Instance.cpp` | WASM_INSTANCE implementation (incl. `Notify_Guest`) |
| `Chrono.h/.cpp` | Host wall/monotonic clocks + civil logic backing CHRONO/PERFORMANCE |
| `HostFunctions.h` | The `Call` entry point + `ReadWasmString` declarations |
| `HostFunctions.cpp` | `Call` dispatcher + per-subsystem routing to engine bodies |
| `sneeze_abi.h` (SneezeSDK) | Canonical ABI contract (shared with guest SDKs) |
