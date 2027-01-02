# Scene — Scene Object Model (SOM)

The `scene` module implements the browser's internal scene graph. The SOM is a
hierarchically owned graph of FABRICs and NODEs. Content providers (MSF files,
WASM modules) populate it; the compositor and renderer read from it.

SCENE is owned by CONTEXT (not VIEWPORT) — it represents the tab's spatial
state, independent of whether a viewport is active.

## Architecture

```
SCENE (owned by CONTEXT)
 ├── root FABRIC (structural root — root container, no MSF)
 │    └── root NODE (in the root container)
 │         └── primary attach NODE ──► primary FABRIC
 │                                      └── root NODE
 │                                           ├── child NODEs (from MSF/WASM)
 │                                           └── ...
 ├── m_pNode_Primary  (primary attachment node — owned by SCENE)
 └── m_umpFabric      (scene-global fabric map, keyed by twFabricIx)

CONTAINER (one per MSF identity)
 └── m_umpNode        (per-container node handle table, keyed by composed OBJECTIX qwComposed)
     m_apMap_Object   (per-container map-object backing store)
     m_twObjectIx_Next (per-container index allocator)
```

**Node identity is per-container, not scene-global.** The node handle table
lives on CONTAINER (not SCENE), because the same MSF loaded into multiple
fabrics under one container shares one node namespace, and different containers
must not collide. A fabric reaches its node operations through
`pFabric->Container()`.

FABRICs own trees of NODEs. NODEs are structural — all 3D properties
(position, scale, color, bounding volume) live on the referenced MAP_OBJECT.

## Fabric Loading Flow

SCENE orchestrates the full lifecycle of fabric creation:

1. A NODE recognizes it's an attachment point (bSubtype == 255) and calls
   `SCENE::Fabric_Spawn(pNode, sUrl)`, which starts the async MSF fetch.
2. SCENE fetches the MSF file via the root container's network cache
   (all MSF fetches share a single cache — deduplication is automatic).
3. On success, SCENE parses the MSF, verifies signature and chain.
4. SCENE calls `CONTEXT::Container_Open(pMsf)` to get or create the
   CONTAINER for this MSF's identity.
5. SCENE assigns a scene-global `twFabricIx` and creates the FABRIC,
   passing it the index, parsed MSF, and CONTAINER at construction.
6. FABRIC::Initialize() kicks off WASM module fetches using its own
   CONTAINER.

Symmetric teardown (reverse of creation order):

1. NODE calls `SCENE::Fabric_Close(pFabric)` during destruction.
2. SCENE deletes the FABRIC (cascade deletes child nodes and WASM instances),
   erases the fabric from the map.
3. SCENE calls `CONTEXT::Container_Close(pContainer)`.
4. SCENE deletes the MSF.

## SCENE

Root container for the SOM. Owned by CONTEXT. Uses pimpl pattern.
`Initialize(sUrl)` creates the structural root fabric (a plain FABRIC with the
synthetic root container and no MSF), then builds its root node and the primary
attachment node directly. SCENE holds the primary node as `m_pNode_Primary`.

```cpp
SCENE* pScene = pContext->Scene ();
FABRIC* pRoot = pScene->Fabric_Root ();
FABRIC* pPrimary = pScene->Fabric_Primary ();
ENGINE* pEngine = pScene->Engine ();
NETWORK* pNetwork = pScene->Network ();

// Fabric management
pScene->Fabric_Spawn (pNode, sUrl);      // async — triggers MSF fetch
pScene->Fabric_Close (pFabric);          // sync — deletes fabric + closes container
FABRIC* pF = pScene->Fabric_Find (42);   // lookup by scene-global index

// Navigation
pScene->Url (sUrl);                       // swap the root fabric to a new URL
pScene->Reload (bReset);                  // reload the current root fabric URL
const std::string& sUrl = pScene->Fabric_Root ()->Url (); // current URL
```

`Url(sUrl)` tears down the existing root fabric, resets the scene-global fabric
index, and rebuilds the root fabric from the new URL. `Reload(bReset)` re-issues
`Url()` with the root fabric's current URL (`bReset` requests a cache reset).
Because a scene swap replaces all geometry, `Url()` calls
`VIEWPORT::Scene_Invalidate()` so the renderer rebuilds rather than updating
stale objects (see `Viewport.md`). The scene's URL is not stored on SCENE — it
is read from the root FABRIC, which records its URL at `Initialize()`.

### Backdrop (background colour)

SCENE owns the page background colour and hands it to the renderer through the
compositor. `Background(const RGBA&)` stores the colour and trips a single atomic
changed-flag; the compositor test-and-clears it once per build via
`Background_Consume(RGBA&)` and pushes to `RENDERER::SetBackground` only on change
(including scene swaps), never every frame. `Background()` (no-arg accessor)
returns the current colour. `Fabric_Root_Create` resets the backdrop to black at
the start of every load, so a fresh page always begins from a known colour that
the primary fabric may then override.

### Primary Presentation

Only the **primary** fabric drives page-wide presentation. When
`OnMsfReady` opens a fabric on the primary attachment node
(`pNode_Attach == m_pNode_Primary`), SCENE calls `Primary_Apply(pMsf)`, which
reads an optional `"Primary"` block from the MSF payload:

- `Primary.Camera.dp3Position` (3-element array) and
  `Primary.Camera.dq4Rotation` (4-element quaternion) set the viewport's
  initial camera pose via `VIEWPORT::Camera`; a camera with neither sets no
  pose. The opening URL's query (`Position`/`Rotation`, see `CameraFrame.h`)
  overrides them. The browser never reads a camera from `Data`, which belongs
  to the fabric's modules.
- `Primary.Camera.fZoom` (float) seeds the tab's zoom (`VIEWPORT::Zoom`, 1 =
  the world the size the eye sees it).
- `Primary.rgbBackground` (an `"RRGGBB"` hex string) sets the backdrop via
  `Background()`.
- `Primary.Ambient` and `Primary.Directional` (objects with `fBrightness` and
  `rgbColor` (`"RRGGBB"`), and, for the directional, a `dq4Rotation` 4-element
  quaternion) set the
  scene-global ambient and directional ("sun") light via `Ambient()` /
  `Directional()`. The directional is aimed exactly like a spot node: its
  `dq4Rotation` rotates the identity forward (+X) to give the direction the light
  travels (absent a rotation it defaults to +X). These are scene properties, not
  nodes, so a local object cannot alter global illumination. When neither is
  authored the scene defaults the ambient to white at the default ambient
  intensity (below); an authored ambient without `fBrightness` gets the same
  default, and an authored directional without one gets
  `SCENE_DEFAULT_BRIGHTNESS = 0.5`.
- `Primary.Celestial.fSpread`, `Primary.Celestial.fTimeScale` and
  `Primary.Celestial.fTrailLength` (floats) seed the tab's celestial spread,
  time scale and orbit-trail length.

What the user has set for this primary comes first. The scene asks the host for it
with `ICONTEXT::OnPrimaryOpened`, which fills in a `USER_DEFAULT`; each of the five
values (ambient, zoom, spread, time scale, and trail length) has its own flag there.
A value the user has not set is the fabric's, and one the fabric does not author is
the built-in default: ambient `SCENE_DEFAULT_AMBIENT = 1.0` (the top of the
viewport's ambient scale), zoom `SCENE_DEFAULT_ZOOM = 0.35` (about 60 degrees
across 1080 pixels at a display scale of 1), spread and time scale 1, trail length
1/3.
- `Primary.Celestial.ttNow` (integer, ticks since J2000.0 TT) or
  `Primary.Celestial.sNow` (ISO-8601 UTC string, e.g. `"2027-01-01T00:00:00Z"`)
  is the instant the simulation clock starts at. `ttNow` wins if both are
  given; a malformed `sNow` logs a warning. With neither, the clock starts at
  the wall clock.

After reading the block, `Primary_Apply` records which of the five
presentation values the fabric authors, its start time and the two scene
lights as resolved (`PRESENTATION`; a fabric that authors only the
directional authors an ambient of 0), seeds the tab's viewport with the
resolved ambient intensity, zoom, spread, time scale and trail length, seats
the lights and restarts its simulation clock at the fabric's start time or the
wall clock (`Presentation_Apply`; `Viewport.md` "Presentation values"), so
every load starts from those values whatever the sliders were left at.
`SCENE::Presentation_Reset ()` runs `Presentation_Apply` again from what was
recorded, with nothing of the user's, and leaves the camera alone; the host calls it
when the user resets what was set for this primary, after forgetting it. The error
page records only the default zoom it forces.

All keys are optional; a fabric with no `"Primary"` block keeps the default
camera, the black backdrop, the default white ambient, and the default zoom,
spread, time scale and trail length. Non-primary (attached child) fabrics never touch
presentation.

### Object Identity — OBJECTIX

An object handle is an `OBJECTIX`: a single `uint64_t` (`qwComposed`) that packs
two fields. The upper 16 bits are a `MAP_OBJECT_CLASS` discriminator; the low 48
bits are the object index. Two accessors split it: `ObjectIx()` returns the low
48 bits, `Class()` returns the upper 16 cast to `MAP_OBJECT_CLASS`. Compose the
two with the `OBJECTIX_COMPOSE(eClass, twObjectIx)` macro (in `Map_Object.h`)
rather than writing opaque 64-bit literals.

`OBJECT_HEAD` carries two OBJECTIX values — `Self` and `Parent` — so every node
knows both its own class+index and its parent's. An object's class lives only in
`Self.Class()`; it is never stored anywhere else (see MAP_OBJECT below).

### Node Handle Table (owned by CONTAINER)

**CONTAINER** owns the node handle table (`m_umpNode`) and the map-object
backing store (`m_apMap_Object`). **The table is keyed by the full composed
`OBJECTIX` (`qwComposed` — class + index), not the bare index.** Parent lookups
therefore carry the class as well. The 48-bit index portion is allocated
per-container from `m_twObjectIx_Next`, or honored as supplied when an RMCOBJECT
carries an explicit non-identity index; the class is taken from the RMCOBJECT's
`Head.Self.Class()` and re-composed with the assigned index for the key.

The four node operations are public methods on **CONTAINER**:

| Method | Description |
|--------|-------------|
| `Node_Root(twFabricIx, pRMCObject)` | Create a fabric's root node (fabric must not already have one). Resolves the fabric via `Context()->Scene()->Fabric_Find`. Returns the composed handle. |
| `Node_Open(twParentIx, pRMCObject)` | Add a child node under the node whose composed handle is `twParentIx`. Returns the composed handle. |
| `Node_Close(twObjectIx)` | Remove the node with composed handle `twObjectIx`, cascading to its children and map object |
| `Node_Find(twObjectIx)` | Resolve a composed handle to a `NODE*` |

`Node_Create` (private to CONTAINER) reads `Head.Self.Class()`, `switch`es on it
to construct the matching derived `MAP_OBJECT` (ROOT / CELESTIAL / TERRESTRIAL /
PHYSICAL), re-stamps `Head.Self` with the composed handle, and stores the node
under that key. The handle it returns (and that `NODE::ObjectIx()` later reports)
is the composed value, so callers round-trip it unchanged through `Node_Find` /
`Node_Close`.

These are the entry points the WASM host functions call to build a fabric's
branch in WASM-managed mode; the host obtains the CONTAINER from the WASM
environment (`Container(pEnv)`) and calls `pContainer->Node_*`. The table does
not itself enforce container ownership, and nothing else checks it yet (see
Access Control below). SCENE's `Fabric_Root_Create`
also drives the root fabric's nodes through `m_pFabric_Root->Container()`.

### Search

The browser answers no search itself: the fabrics the user is in do, through their
modules. `SCENE::Search ()` is the query in hand (`SEARCH`, `Search.h`). `Search.md`
has the whole design, the reasons for it, and what is still open.

- **Who answers.** A module registers its fabric (SEARCH in `Wasm.md`), and the
  compositor says each frame whether the eye is inside the bound of each
  registered fabric's root (`FABRIC::Inside`). It is always inside the
  primary. A fabric the user has entered can be picked, the primary always is, and
  walking out unpicks it. `FABRIC::SEARCH_STATE` holds all of it.
- **Asking.** The HUD's `search.` events come to `Hud_Event`. Typing is sent
  once it has paused for 150 ms, and Enter at once, to every picked fabric, each
  time with a new query index. A query is over when another replaces it, and the
  fabrics still working on it are told (`SEARCH_CANCEL`).
- **Answering.** A fabric gives any number of groups, up to `GROUP_MAX`, and then
  says it is done. One that has not after 15 s is taken to be. A group is
  `{ sType, bPending, Item }`, and an item `{ sTitle, sNote, sText, sIcon, sData, Location, Action }`,
  an action `{ sId, sLabel, sIcon }`; anything else is dropped. `sType` is
  `place`, `suggestion`, `answer`, `live`, `general`, or `people`. `sData` is the
  module's own, handed back with an action. `bPending` says that more of that type
  is on its way, until a group of that type without it, or the fabric is done.
- **Showing.** `Search_Update`, once a frame, sends what is due and makes the
  HUD's `search` content: `sQuery`, `bEnter`, `bAsking`, `Fabric`
  (`{ sFabric, sName, sPlaceholder, bPick, bFixed }`, outermost first), and `Group`
  (`{ sFabric, sType, bPending, Item }`), ordered by type and then from the innermost
  fabric outward. After Enter, what is on its way has a group of its own there,
  with `bPending` and no items, after any results it adds to. The results before stay for up to a second while the new ones
  are on their way.

The name shown is the MSF's `Application.sName`, or else the container's
(`FABRIC::Name`).

### Co-presence

The clock and the compass are the browser's. Bringing people together is a
fabric's, so a fabric says that it does, as it does for search, and gets part of the
quick menu for it. `SCENE::Copresence ()` (`COPRESENCE`,
`Copresence.h`) is those that have.

- **Registering.** A module registers its fabric (COPRESENCE in `Wasm.md`) with a
  layout: the controls for the quick menu, and the windows they open. `PANEL`
  (`Panel.h`) copies only what it knows, refuses the whole of one with a mistake
  in it, and puts `guest.<twFabricIx>.` before each name. Registering again replaces
  the layout and keeps the values.
- **Focus.** One fabric has it at a time: of those the user is inside, the
  outermost, and of several as far out, the one that opened first. Both the one
  losing it and the one gaining it are told (`COPRESENCE_FOCUS`).
- **Showing.** `Copresence_Update`, once a frame, settles the focus and makes the
  HUD's `copresence` content when it has changed: the focused fabric's panel, its
  name, and the connection's status.
- **Status.** What holds the connection to the service that carries everyone says how
  it is (`COPRESENCE::Status`): closed, opening, or open. It is open only once the
  user has entered, since until then nobody hears them. Nothing in the engine carries
  voices yet, so it stays closed.
- **Changes.** The HUD's `guest.` events come to `Hud_Event`, and go to the module
  as `COPRESENCE_EVENT`, and so does each of its windows opening or closing. The
  module saves what it wants kept.
- **Sound.** A module can say how everyone else is heard (`COPRESENCE_SOUND`): numbers
  by name, which mean what the service carrying the fabric's voices says they do. Only
  the focused fabric's count (`COPRESENCE::Sound`), and `Sound_Serial` changes when
  they do. Each has a `twSoundIx`, and once the service has answered, or has failed
  to, `Sound_Result` has the module told which it was and whether it was taken
  (`COPRESENCE_SOUND_RESULT`). One replaced before it was sent is never answered. A
  choice with `bConfirm` is for this: it changes only when the module says.
  With nothing to carry voices yet, none is answered.

## FABRIC

A spatial fabric branch. Constructor takes `SCENE*`, `CONTAINER*`,
`uint64_t` (fabric index), `NODE*` (attach point), and `MSF*` (parsed manifest).
pImpl pattern. The constructor links the fabric to its attachment node and
parent fabric. `Initialize()` begins loading WASM modules declared in the
MSF payload.

FABRIC does not fetch MSF files, open containers, or manage its own lifecycle
— SCENE handles all of that. FABRIC focuses on its internal state: WASM module
management, node tree ownership, and child fabric linkage.

| Accessor | Description |
|----------|-------------|
| `Scene()` | Owning SCENE |
| `Fabric_Parent()` | Parent fabric in the hierarchy |
| `Node_Root()` | Root NODE of this fabric's subtree |
| `Node_Attach()` | Attachment point in the parent fabric |
| `Container()` | Associated CONTAINER (provided at construction) |
| `Msf()` | Parsed MSF object (non-owning — SCENE creates and deletes) |
| `Url()` | Source URL |
| `FabricIx()` | Scene-global fabric index |
| `Resolve()` | Reference resolved against `Url()`. Empty when the result is a `file://` URL this fabric may not read |
| `IsLocal()` | True when this fabric may read local files: the context was opened from a local file, this fabric was loaded from one in that folder, and so was every fabric above it |

The root fabric is an ordinary FABRIC, distinguished only by having no MSF and
the synthetic root container. SCENE (not the fabric) builds and owns its root
node and primary attachment node; `SCENE::Fabric_Primary()` reaches the primary
fabric through the primary node's `Fabric_Attachment()`.

## NODE

Structural graph element. Constructor takes `FABRIC*` + `NODE*` parent. pImpl
pattern. Two-step construction: constructor links into tree, `Initialize(MAP_OBJECT*)`
assigns the 3D payload.

When a MAP_OBJECT with bSubtype == 255 (attachment point) is initialized, NODE
delegates to `SCENE::Fabric_Spawn()` to begin the async fabric loading process.
The root fabric's one attachment spawns from the root fabric's whole URL, which
may be longer than the 128-byte `sReference` field. A child attachment uses
`FABRIC::Resolve`; a refused local URL is logged and not spawned.
On destruction, NODE closes its child nodes through its owning fabric's
CONTAINER (`m_pFabric->Container()->Node_Close(...)`) and calls
`SCENE::Fabric_Close()` for any attached fabric.

An attachment point uses `bSubtype == 255` (not `bType`) precisely so the node
can still carry a meaningful celestial `bType` (e.g. `PLANETSYSTEM`) — the
attachment point holds the orbit data and renders an orbit trail, while also
spawning the child fabric. This lets the same system be either an attachment
(orbiting its parent) or a standalone primary fabric (at the origin).

A node never opens its resource. When its MAP_OBJECT carries a non-empty
`Resource.sReference`, the node records it resolved against its fabric
(`Resource_Url`, fixed at construction) and nothing more. A local URL the
fabric may not read leaves `Resource_Url` empty. The compositor asks
the engine's `RESOURCE_MANAGER` for it once the node is big enough to draw,
through the node's container cache, and the manager decides what it is **by
content** (a 3D Tiles tileset JSON becomes a tileset the compositor walks by
camera distance, a GLB, VRM, glTF JSON, or b3dm becomes a `GLTF_RENDER_MODEL`,
anything else an RGBA8 texture). See `src/sneeze/resource/Resource.md`. A
`bSubtype == 255` resource is the exception: it is an attachment-point URL
routed to `SCENE::Fabric_Spawn` at `Initialize`, and `Resource_Url` is empty.
An `action:` reference is a logic volume and also leaves `Resource_Url`
empty.

Optional extra files sit in fabric JSON as `Resource.aSupplementary`, an array
of key/value pairs that do **not** enter the 128-byte `sReference` wire field.
Each element is `{ "sKey": "vrma", "sReference": "idle.vrma" }` (an older
fabric's single-key `{ "vrma": "idle.vrma" }` is converted to this form when it
is loaded). `CONTAINER::Branch_Add` stores
them on the NODE (`Resource_Supplementary(sKey)` / setter). Values are fabric-
relative URLs, same rules as `sReference`. Once the primary resource has been
built as a glTF/VRM model, the compositor asks the resource manager for a
`"vrma"` entry and for its retarget onto that model's humanoid
(`Gltf_Vrma_Retarget`), and binds both to the node (`Model_Bind`);
`Animation_Tick` then loops the retargeted clip instead of embedded clip 0.
Expressions and lookAt tracks are not applied.

```cpp
NODE* pNode = new NODE (pFabric, pParentNode, qwComposed);
pNode->Initialize (pMapObject);

// Iteration
for (int i = 0; i < pParent->Node_Count (); ++i)
{
   NODE* pChild = pParent->Child (i);
}
```

| Accessor | Description |
|----------|-------------|
| `ObjectIx()` | Composed object handle (class in upper 16 bits, 48-bit index in low bits) |
| `Map_Object()` | Associated MAP_OBJECT |
| `Fabric()` | Owning FABRIC |
| `Parent()` | Parent NODE |
| `Child(n)` | Nth child |
| `Node_Count()` | Number of children |
| `IsPrivate()` | Cross-container visibility |
| `Fabric_Attachment()` | Child FABRIC attached at this node (getter) |
| `Fabric_Add(pFabric)` | Attach a child fabric and relay to owning fabric |
| `Fabric_Remove(pFabric)` | Detach a child fabric and relay to owning fabric |
| `Resource_Url()` | `Resource.sReference` resolved against the fabric; empty for an attachment point, an `action:` reference, or none |
| `Model_Own()` | A model the node holds itself (WASM `Model` bytes or a preview), drawn instead of its resource; setter takes a `GLTF_RENDER_MODEL*` (null clears) and hands it to the resource manager |
| `Model_Bind(pModel, pRetarget)` | Compositor only: the model resource drawn this frame and its VRMA retarget (or null). Compared by resource serial; a change resets palettes, pose and clock. True when the model changed. |
| `Model(pData, nSize)` | Parse a glTF/GLB held in memory into the node's own model; false when it yields nothing drawable |
| `Resource_Supplementary(sKey)` | Extra resource URL from fabric `Resource.aSupplementary` (empty if that key was not authored); setter records one pair |
| `Cut()` | Fabric `Cut` block stored on the node (`bCut` false when none); setter records one |
| `BonePalette(nSkin, nBone)` | Per-instance bone palette (16 floats/bone, column-major). Copied from the shared model at bind so two nodes can pose independently. Setter drives GPU skinning without rewriting rest-pose vertices. |
| `MorphWeight(nDrawIx, nWeight)` | Per-draw morph weights, copied from the shared model at bind so two nodes can pose a face independently. Setter drives GPU morphing without rewriting rest-pose vertices. |
| `MorphName(nDrawIx, nTarget)` | Morph target name from the file (`extras.targetNames`), or empty when that draw has no such name. |
| `MorphTarget_Find(nDrawIx, sName)` | Index of the named morph target on that draw, or -1 when the name is missing. |
| `MeshWorld(nDrawIx, mWorld)` | Per-instance rigid draw world (column-major, same space as `MESH_DATA::mWorld`). Filled by `Animation_Tick` so two nodes sharing a model can tick independently. False when that draw has not been posed yet. |
| `Animation_Tick()` | Loop clip 0 of the bound model, or the bound retargeted VRMA clip, into the node's palettes and rigid worlds using a persistent node-tree workspace. No-op when the model has no clip. The compositor skips this while unique GPU meshes are still uploading. |

## CONTAINER

CONTAINER is the runtime identity of an MSF provider. `Open()` and `Close()`
take no arguments and manage the refcount for console stream, storage silo,
and WASM store lifecycle. Fabric indexing is scene-global, owned by SCENE.
The **node handle table is owned by CONTAINER** (see "Node Handle Table" above):
`Node_Root` / `Node_Open` / `Node_Close` / `Node_Find` are public CONTAINER
methods, backed by `m_umpNode`, `m_apMap_Object`, and `m_twObjectIx_Next`.

`CONTEXT::Container_Open(MSF*)` derives the CID from the MSF (or creates a
synthetic root CID when MSF is null). `CONTEXT::Container_Close(CONTAINER*)`
decrements the refcount and deletes the container when it reaches zero.

## MAP_OBJECT

Base class for 3D domain objects. Constructed from an `OBJECT_HEAD`, which it
stores in `m_Head`; the rest of the wire payload (`m_Name`, `m_Type`,
`m_Resource`, `m_Transform`, `m_Orbit`, `m_Bound`, `m_Properties`) is copied in
by `Node_Create` after construction. These members mirror the RMCOBJECT
wire-format sub-structs byte-for-byte.

`m_Name` is a fixed 48-unit UTF-16 buffer. Both sources that populate a name from
UTF-8 text — RMCOBJECT deserialization from JSON (`RmcObject.cpp`) and the
`NODE.Name` ABI mutator (`HostFunctions.cpp`) — route through the shared free
function `SNEEZE::Name_Set (MAP_OBJECT_NAME&, const std::string&)`
(`RmcObject.cpp`), which decodes UTF-8, keeps BMP code points (non-BMP and
malformed bytes become U+FFFD), clamps to 47 units, and always NUL-terminates.

The object's **class is derived, never stored as its own field**:
`MAP_OBJECT::Class()` returns `m_Head.Self.Class()` (the upper 16 bits of the
self OBJECTIX). Spatial properties are read through accessors that consult the
sub-structs — e.g. `Position()`/`Rotation()` from `m_Transform` and `m_Orbit`,
`Radius()` from `m_Bound`, and the `ColorToU32()` family from `m_Properties`.

**Class-tagged sub-structs.** `m_Orbit` (`MAP_OBJECT_ORBIT`) and `m_Properties`
(`MAP_OBJECT_PROPERTIES`) are fixed-size regions whose interpretation depends on
the node's class. Each is a union with a per-class member (`.Celestial`,
`.Light`) over the same bytes, so the wire size never changes. Orbit is used only
by celestial objects. Properties' celestial member holds `fMass`/`fGravity`/
`fColor`/`fBrightness`/`fReflectivity`; its light member keeps `fColor`/
`fBrightness` at the same offsets (so `ColorToU32()` works for any class) and
repurposes the leading 8 bytes as a spot's `fOpeningAngle`/`fFalloffAngle`. A
panel node uses the same 32 bytes as `PANEL_PROPERTIES` (`RmcObject.h`): the
engine reads that layout, it is not a member of Map's union. Read each region
through the member the node's class owns.

`MAP_OBJECT_TYPE` is the 8-byte wire sub-struct: `bType` (the celestial type —
see below), `bSubtype` (the object subtype), `bFiction`, and 5 reserved bytes.
`bSubtype == 255` marks an MSF attachment point, leaving `bType` free to carry
the node's celestial type (so an attachment point can also be a `PLANETSYSTEM`
with orbit data).

### Visual Appearance (texture + render model)

Neither a MAP_OBJECT nor a NODE holds its resource's texture or model. The
compositor asks the `RESOURCE_MANAGER` for them each frame it draws the node
and uses what comes back for that frame only (see `Control.md`). A ring takes
its resource as a texture. A body's surface draws whatever its resource is: an
image wraps its sphere, a model or a 3D Tiles tileset draws in its frame. Any
other node takes its resource as a model or a tileset. `NODE::Model` copies
the glTF/GLB bytes and builds the render model on a RESOURCE agent, so the
wasm thread is not held for the parse. It returns once the build is posted.
A parse failure is logged then, and the node keeps the model it already had.
The compositor draws the new model only after the build publishes it. A
node's own model (`Model_Own`) is wrapped as a manager resource too,
so it is drawn and animated the same way.

The animation state lives on the **NODE**. `Model_Bind` names the model drawn
this frame and its retargeted VRMA clip; when the model changes, skinned models
copy `aBonePalette` onto the NODE (`BonePalette` get/set) and keep a working
node tree for pose, and rigid clips write per-draw worlds onto the NODE
(`MeshWorld`). A pose change updates that copy and the compositor overlays it
onto the submitted draw so Halogen can `setBones` or patch instance transforms
without rebuilding vertex buffers. `NODE::Animation_Tick` (called by the
compositor after `Model_Bind`, except while unique GPU meshes are still
uploading) loops clip 0 of a glTF/VRM model, or the retargeted VRMA clip, into
that copy from an internal clock. `GLTF_RENDER_MODEL` is defined in
`Viewport.h` (see `Viewport.md`).

A model can sit at **any** class level — celestial, terrestrial, or physical —
because the compositor reads it from the node, independent of class (see
`Control.md`).

### Derived Types

The derived class is chosen by `Node_Create` switching on `Head.Self.Class()`,
and must agree with the class packed into the handle:

| Type | Class | Notes |
|------|-------|-------|
| `MAP_OBJECT_ROOT` | `MAP_OBJECT_CLASS_ROOT` (70) | Used by the scene's built-in root fabric (its root and primary nodes) |
| `MAP_OBJECT_CELESTIAL` | `MAP_OBJECT_CLASS_CELESTIAL` (71) | Orbital bodies and frames |
| `MAP_OBJECT_TERRESTRIAL` | `MAP_OBJECT_CLASS_TERRESTRIAL` (72) | — |
| `MAP_OBJECT_PHYSICAL` | `MAP_OBJECT_CLASS_PHYSICAL` (73) | — |
| `MAP_OBJECT_PANEL` | `MAP_OBJECT_CLASS_PANEL` (74) | In-scene RmlUi panel (textured quad) |
| `MAP_OBJECT_LIGHT` | `MAP_OBJECT_CLASS_LIGHT` (75) | Scene light node (ambient / directional / point / spot) |

Every derived constructor takes an `OBJECT_HEAD` and forwards it to the base.

### MAP_OBJECT_CELESTIAL

A celestial object computes its own transform at a tick (`Position` / `Rotation`,
ticks of 1/64 s of TT since J2000.0), following the exported data's contract.
Map's geometry is Eclips3's: `Position` returns a `DPOINT3`, `Rotation` and
`OrbitOrientation` a `DQUAT4`, `Scale` a `DDIAGONAL3`; the POD's raw arrays
stay raw, since their meaning depends on the class.
As a local transform (world = parent * local):

| Kind | Types | Position | Rotation |
|---|---|---|---|
| System | `PLANETSYSTEM`, `MOONSYSTEM`, `DEBRISSYSTEM`, `SATELLITESYSTEM` | its orbit at the tick, `O (t) * ellipse`; with a spin (`dttxPeriod` set, `dA` = `dB` = 0), `Transform.Position` turned by the spin; `Transform.Position` as a plain offset when `dttxPeriod` is 0 | identity: the orbit's turning is not passed to the children; with a spin, the spin, as a surface's, so the children turn with it |
| Body | `STAR`, `PLANET`, `MOON`, `DEBRIS`, `SATELLITE` | none (the body sits at its system's origin) | `P (w, t) * Q0`: `Transform.Rotation` turned about the rate vector `w` in `Transform.Position` |
| Surface | `SURFACE` | none | the spin, `2 pi frac ((dttxOrigin + t) / dttxPeriod)` about +Z (negative period = retrograde) |
| Anything else | up to `STARSYSTEM`, `TRANSPORT` | `Transform.Position`, or an orbit in the `Transform.Rotation` plane when `dA` and `dttxPeriod` are set | `Transform.Rotation` |

`OrbitOrientation (t)` is the orbit plane `O (t) = F * Rz (node) * Rx (inc) *
Rz (arg)`: F turns +Z onto the node axis (`fBrightness`, `fReflectivity`, or +Z
when both are 0), the three angles start at the Z-X-Z split of `conj (F) * Q0`
and advance by a system's element rates (`Transform.Position`, rad/tick).
`PositionAtTick` solves Kepler's equation in whole ticks, so the phase stays
exact at any date. `OrbitTrailPoint (E, dq4Orbit)` gives a trail point at
eccentric anomaly E. `HasOrbit` is true for a non-body, non-surface with `dA`
and `dttxPeriod` set; `HasSpin` for a system with `dttxPeriod` set and `dA` and
`dB` 0 (Elysium System spins with Earth Surface to stay above Los Angeles).

`Counterweight (t, nChild, fnChild, dv3Shift)` puts a system's origin at its
barycentre (star systems and the four system types; `IsCounterweight`): orbital
elements are primary-centric, so every child is shifted by `-sum (m_i r_i) / M`
over the massive child systems (unspread positions), with M the system's own
`fMass` or else its children's sum. The compositor reaches the children through
`fnChild`; the result is cached per (tick, child count) under a mutex.

`Ring (dInner, dOuter)` is true for a `DEBRIS` body whose subtype is ring (1),
whatever its parent: a flat annulus in its own XY plane from `Orbit.dB` (inner)
to `Orbit.dA` (outer), in metres, textured by its own resource, a radial strip
with u = 0 at the inner edge.

A fabric's node tree is read by `MOCelestial_FromJson` (`RmcObject.cpp`). The
node format and every key are defined by the MSF node-tree spec (SneezeDoc
`spec/msf-node-tree.md`). The fields that mean different things by type are
written under keys that say what they hold, and the reader packs them into the
shared Map fields above:

| Fabric key | Written for | Map field |
|---|---|---|
| `dp3Position` `[x, y, z]` | a real offset: a system without an orbit, a spin, a star system, anything not celestial | `Transform.Position` |
| `dq4Rotation` `[x, y, z, w]` | the object's fixed rotation in its parent's axes: an orbit's orientation at J2000.0, a body's natural tilt | `Transform.Rotation` |
| `Orbit` `{ dA, dB, dttxPeriod, dttxOrigin }` | a system's orbit | `Orbit` |
| `Orbit.d3Precession` `[x, y, z]` | the orbit's node, inclination and argument-of-periapsis rates, rad/tick | `Transform.Position` |
| `Orbit.dv3Axis` `[x, y, z]` | the pole the orbit precesses about; omitted for +Z | `fBrightness`, `fReflectivity` (x, y) |
| `dv3Precession` `[x, y, z]` | a body's axial precession, an angular velocity in rad/tick | `Transform.Position` |
| `Spin` `{ dttxPeriod, dttxOrigin }` | a spin (a surface, or anything else that turns in place) | `Orbit.dttxPeriod`, `Orbit.dttxOrigin` |
| `Ring` `{ dInner, dOuter }` | a ring, metres | `Orbit.dB`, `Orbit.dA` |
| `dd3Bound` `[x, y, z]` | any node | `Bound.d3Max` |
| `Cut` `{ aRing, aRing_Inner, dMin, dMax }` | the node that carries the replacement mesh | stored on the NODE, not in the map object |
| `fTemperature` | a star, kelvin | `fColor` (the integer in its bits) |
| `rgbColor` `"RRGGBB"` | anything but a star | `fColor` (the integer in its bits) |

The type decides which keys are read, so nothing is overwritten by accident:
- `Transform.Position` takes `dv3Precession` on a body (star, planet, moon,
  debris, satellite), `Orbit.d3Precession` on a node whose `Orbit` is read, and
  `dp3Position` on anything else.
- `Orbit` is read unless the node is a surface that also has a `Spin`; `Spin` is
  read only when `Orbit` is not. `Ring` is read after both and replaces `dA` and
  `dB`.
- `fTemperature` is read only on a star, `rgbColor` only on anything else.
- `Orbit.dv3Axis` is taken only if it is a unit vector (within 1e-6) with z of 0
  or more, and it replaces `fBrightness` and `fReflectivity`.
- Every array must have exactly its count of numbers, or it is ignored.

A bound means one of two things. A **celestial** bound is three semi-axes about
the node's origin (a body's is its atmosphere, a surface's the surface
ellipsoid), and so is a **cylindrical or geodetic mantle**'s, which carries its
body's radii. Any other **terrestrial or physical** bound is a box standing on
the node's origin: the origin sits at the bottom of the box, in the middle of
X and Y, so the box reaches from -x/2 to +x/2, -y/2 to +y/2, and 0 to z in the
node's own frame. x and y are full widths and z is the full height.

The type is `sType` (a name, spec section 4.1) and the subtype `sSubtype` (a
name, section 4.4). A celestial surface and a terrestrial mantle share their
subtypes (`eSUBTYPE_COORD` in `RmcObject.h`), the kind of coordinates their
subsurfaces follow: none (0, not written), `cartesian` (1), `cylindrical` (2)
and `geodetic` (3, an ellipsoid). They are a hint the subsurfaces need not
keep; only a mantle's also says how its bound is read. A nestable type whose
subtype is not written takes its depth in a run of nodes of the same class and
type (the parent's subtype plus one); debris types are not nested.
`sAttachment` (a fabric's URL) makes the node an
attachment point: subtype 255, with the URL as `Resource.sReference`.
`twObjectIx`, when absent, asks the container for the next index
(`OBJECTIX_IDENTITY`). The children are in `aChild`.

`Cut` is optional and lives on the node that owns the replacement mesh. `aRing`
is three or more `[x, y]` points in that node's local frame, metres, and the
clip treats the ring as convex. `aRing_Inner` is an optional array of rings that
stay uncut. `dMin` and `dMax` are the local +Z band. `CONTAINER::Branch_Add`
reads the block with `Cut_FromJson` and stores it on the NODE (`Cut()` /
setter). The compositor clips overlapping 3D Tiles draws against that prism;
the node's own mesh is not clipped. An older fabric converted on load drops
`Cut`, so a cut is authored in the current node format.

**Older fabrics.** A fabric in an older format (node trees whose nodes have a
`Head`, `Services` as an array, or the older `Primary` keys) is still read:
`OnMsfReady` converts the whole payload with `Msf_Convert`
(`../msf/MsfConvert.cpp`, declared in `Msf.h`) before the fabric opens, and
posts one warning to the fabric's System Console asking for the file to be
rewritten with the apps' `--convert-msf`, which calls the same function.
`Msf_Convert` is temporary, removed once older fabrics are gone.

The celestial type is `m_POD.Type.bType`, valued from
`MAP_OBJECT_CELESTIAL::eTYPE` (STARSYSTEM 9, STAR 10, PLANETSYSTEM 11, PLANET 12,
MOONSYSTEM 13, MOON 14, DEBRISSYSTEM 15, DEBRIS 16, SATELLITESYSTEM 17,
SATELLITE 18, TRANSPORT 19, SURFACE 20).

### MAP_OBJECT_LIGHT

A scene light node. It carries no geometry — the compositor reads it during
traversal and emits an ANARI light at the node's world placement. A light reads
the class-tagged `Properties.Light` member (see the class-tagged Properties note
below): the **colour** is packed into `Properties.Light.fColor` as `0xRRGGBB`, the
**intensity** into `Properties.Light.fBrightness`, and — for a spot — the cone into
`fOpeningAngle` / `fFalloffAngle` (degrees). The **kind** is the node's
`Type.bType`, valued from `MAP_OBJECT_TYPE_TYPE_LIGHT_*`. In a fabric's node
tree, `sType` `"point-light"` or `"spot-light"` gives 1 or 2, and the light's
keys are `rgbColor`, `fBrightness`, `fAngleOpening` and `fAngleFalloff`.

A light node is a **placed** light only — point or spot. Ambient and directional
lighting are scene-global properties set via the primary fabric, never nodes. The
values mirror `LIGHT_DATA::eTYPE`; `3`/`4` remain accepted because older content
(the wire, older fabrics before conversion) carries point/spot there.

| Subtype | Value | ANARI light | Uses |
|---------|-------|-------------|------|
| `MAP_OBJECT_TYPE_TYPE_LIGHT_POINT` | 1 | `"point"` | Position from the node's world transform; `1/r²` falloff |
| `MAP_OBJECT_TYPE_TYPE_LIGHT_SPOT` | 2 | `"spot"` | Position + aim down the node's local +X (rotated by its transform); cone from `fOpeningAngle`/`fFalloffAngle` |
| `MAP_OBJECT_TYPE_TYPE_LIGHT_POINT__DEPRECATED` | 3 | `"point"` | Legacy point value; treated as point |
| `MAP_OBJECT_TYPE_TYPE_LIGHT_SPOT__DEPRECATED` | 4 | `"spot"` | Legacy spot value; treated as spot |

A point (or spot) light authored at unit scale keeps its illumination invariant
when the node is embedded (and scaled) inside another fabric and again when the
whole scene is fitted to the render volume — the compositor multiplies its
intensity by `(worldScale · renderScale)²` at the flatten seam (see `Control.md`
"Lighting"). Ambient and directional lights have no falloff and pass through
unscaled. Author a light once at unit scale and drop it in anywhere.

### MAP_OBJECT_PANEL

An in-scene UI panel: an RmlUi RML+CSS document rasterized to a textured quad.
It owns a `DEP::UI_PANEL` (see `Ui_Context.md`) and exposes
`Source(const std::string&)` (sets the panel's RML+CSS document; if never set, a
built-in default document is used; an identical source is ignored),
`Panel_Want(ENGINE*, w, h, dDensity)` (posts a RESOURCE job that calls
`Render`), plus `Pixels()/Width()/Height()/Serial()`. The compositor asks for a
raster when the panel is stale and draws the pixels already published, then
hands those pixels to the renderer as an unlit, alpha-blended quad. `Serial()` returns an engine-wide unique raster
generation, taken afresh each time the pixel buffer is rewritten, so the renderer
can re-upload a live canvas whose pointer stays put. It is unique across *all*
panels, not just within one: tearing down and rebuilding a panel node builds a
new `UI_PANEL`, and a per-panel counter would restart and make that new raster
look like one already uploaded.

The compositor passes the pointer and the keyboard to a panel through its node:
`NODE::Pointer`, `Keystroke`, `Blur`, `Field` and `Cursor`.

WASM modules create a panel node in one call via the `Scene` host function
`Node_Panel(twParentIx, objPtr, objLen, srcPtr, srcLen) -> twObjectIx`: it reads
an `RMCOBJECT` (forcing its class to `MAP_OBJECT_CLASS_PANEL`), creates the child
node under `twParentIx`, then sets the panel's source from the second
pointer/length pair. The source string is passed separately because RML+CSS far
exceeds the 128-byte `Resource.sReference` wire field. In a fabric's node tree a
panel is `sType` `"panel"`, usually with no `twObjectIx` (the container assigns
the next index).

A panel follows the bounds rule. Its front faces local `+X` (an unrotated panel
is read from its `+X` side), its right is local `+Y` and its up local `+Z`. It
is `Bound.y` wide and `Bound.z` tall, in metres times the accumulated
world-matrix column lengths (this node's scale composed with its ancestors), and
`Bound.x` is its thickness, which may be `0`. The quad lies in the plane `X = 0`
and stands on the node's origin: the origin is the middle of its bottom edge.
`Bound.y` and `Bound.z` must be > 0, and so must the scale on those axes. Like
any bounded node, a panel extends the scene reach (`dMaxReach`, see
`Control.md`).

The 32-byte `Properties` region is `PANEL_PROPERTIES`. Zero is the default for
every field. In a fabric's node tree the panel's keys sit on the node:
`nWidth`, `nHeight` and `bDensity` are numbers; `sBillboard` (`"world"` 0,
`"camera"` 1, `"off"` 2) and `sFilter` (`"mipmap"` 0, `"nearest"` 1,
`"linear"` 2) are names. Byte 4 is reserved and ignored. The fields:

| Field | Meaning |
|-------|---------|
| `nWidth`, `nHeight` | Raster size in CSS pixels. `0` on an axis follows the quad aspect. Both `0` uses a reference height of 512 and a width of `512 * aspect`. One axis set: the other follows aspect. Both set is exact, and the image stretches when that aspect differs from the quad. Each axis is capped at 4096, and `bDensity` is lowered until the raster (CSS size times density) also fits in 4096 on each axis. |
| `bDensity` | `0` or `1` is 1x. `2`..`4` multiplies the raster and sets RmlUi's dp ratio. CSS `dp` keeps its layout and gains texels. CSS `px` is one texture pixel, so a `px` document does not get larger type from density; raise `nHeight` and the font size together, or author fonts in `dp`. |
| `bBillboard` | `0` (default) stays upright: its up is held along the current up (the same up the camera uses: a body's surface or nearest terrestrial object inside its atmosphere, otherwise the star system, galaxy, or universe), and it turns only about that up, front toward the eye. With the eye straight above or below, it faces against the camera's level look. `1` turns about its origin until the normal from its centre meets the eye, with its up along the camera's screen up (the view-plane up, not the current up). `2` turns billboarding off and honors the node's world rotation. |
| `bFilter` | `0` (default) samples linearly across a mip chain, so a panel drawn smaller than its raster reads from a lower mip (steady glyphs while moving and at a distance). `1` is nearest, with no mips (texel-exact, blocky when enlarged, aliased when small). `2` samples linearly from the full-size level only (crisp at about one texel per screen pixel, swims when small); it uses Halogen's `mipmap` sampler extension, and other devices keep mipmaps. Other values are treated as `0`. A change on a live node rebuilds the panel's renderer entry. |

The compositor draws the renderer's unit quad (`[-0.5, 0.5]` in its XY, `+Z`
its normal) with its X column the panel's right times the width, its Y column
the panel's up times the height, and its centre half the height above the
origin, submit-relative with the rest of the scene.

## Fabric Ownership Modes

A fabric's scene branch can be populated by one of two mutually exclusive
authorities. This choice is per-fabric and is determined by the WASM code
at runtime.

### Mode A: WASM-Managed

The WASM code builds the scene graph directly through host function calls.
It calls `Node_Root` to establish the root node, then `Node_Open` to add
children. The WASM module is the sole authority over the fabric's branch —
it creates, modifies, and deletes nodes as it sees fit.

### Mode B: Map-Managed

The WASM code instructs the browser to connect to a map service (using
connection info from the MSF payload) and delegates scene population to
the browser. The browser manages the root node and all map objects on the
fabric's behalf. The WASM code does not directly create or modify nodes
in the branch — if it wants something changed, it sends a request to the
map service, which pushes the change back through the browser. The root object
keeps its place in its parent from the database, but a fabric's root is drawn
at the fabric's origin with no rotation (see "Fabric roots" in `Control.md`).

Each map-managed fabric has its own `MAPSVC`, opened when its module connects
(`CONTAINER::MapSvc_Open`; a second connect from the same fabric is ignored)
and closed with the fabric (`MapSvc_Close`, after its root node closes).
Several fabrics in one container each keep their own service. The container
still keys every node by class plus object index, so two map services in one
container must never serve the same node.

**Proximity-driven lazy loading.** `MAPSVC` (`MapSvc.cpp`) does not load the
whole map tree up front. The root's first tier always loads (so the view is
never empty), but deeper tiers stream in only as the camera nears them. The
compositor detects proximity read-only during traversal and calls
`CONTAINER::Node_Expand(fabric, handle)` after the walk (see `Control.md`);
the container forwards to that fabric's `MAPSVC::Expand`.

The mechanism hinges on the RMAP `MODEL_OBJECT` state machine
(`EMPTY → PARTIAL → FULL → RECOVERED`). A node reached via `Child_Enum` is only
**PARTIAL** — it has its own data (transform, etc.) but its *children are not
fetched*. To get the next tier, the node's model must be **subscribed** via
`LnG::Model_Open` (exactly what the root does in `ReadyStateEx`), which drives
it toward `RECOVERED` where its children become enumerable. Simply calling
`Child_Enum` on a PARTIAL stub returns nothing — that was why an early version
loaded only one tier.

`MapSvc` keeps a registry (`m_mpRMObject`, keyed by the composed OBJECTIX
handle each `Node_Open` returns) of every node it has opened; each `ITEM` holds
the child stub (`pRMXObject`, used to create the node and to know its
class/objectix) and, once expanded, the subscription handle (`pRMXSub`) from
`Model_Open`. A reverse index (`pRMXSub → handle`) lets `onReadyState` resolve a
ready subscription back to its node. `Expand(handle)` subscribes the node
(`Model_Open` + `Attach`) and records `pRMXSub`; when that subscription reaches
its ready state, `onReadyState` calls `LoadChildren(pRMXSub)`, which enumerates
the now-present children and `Node_Open`s each one (registering them so they can
be expanded in turn). Re-running is safe because `Node_Create` dedups by
identity (a repeat `Node_Open` returns `OBJECTIX_ERROR`), so partial→recovered
re-notifications never duplicate nodes. `bChildrenLoaded` / `pRMXSub != null`
make the compositor's per-frame `Expand` idempotent.

This is **load-only** — nodes are never closed as the camera recedes
(streaming-out is future work); subscription handles stay open until teardown,
where `~MAPSVC` detaches and `Model_Close`s each. The registry maps are guarded
by `m_mxRegistry` (recursive_mutex) because `Expand` runs on the compositor
thread while `onReadyState` and the `Child_Enum` callback run on RMAP threads;
lock ordering is always registry-then-container.

### Why Mutually Exclusive

In a web browser, the DOM is passive. JavaScript is the only writer, so
there is never a conflict between the page's source data and runtime
mutations. In a metaverse browser, a map service is an *active,
authoritative source*. It pushes updates, tracks server-side state, and
expects its objects to exist. If WASM code deletes or mutates a map-managed
object behind the service's back, the next update from the service targets
a node that no longer exists — or worse, one whose state has diverged from
the server's model. Two writers on the same branch is a conflict by
definition.

The rule is: **the entity that creates owns the mutations.** Map-managed
branches are read-only from WASM's perspective. WASM-managed branches have
no map service involved.

### The Duplicate Index Problem

When the same MSF is loaded into two fabrics that share the same container
(same organizational identity), both fabrics run the same WASM modules.
In WASM-managed mode, the node handle table (`m_umpNode`) is per-container
and shared across every fabric in that container.

If the MSF describes a template — say a poker table with 8 seats — each
fabric instantiates that template. The WASM module sends the same objects
with the same template indices both times. But the container's handle map
cannot hold two different nodes under the same key.

Moving the table from scene-global to per-container narrowed the collision
scope (two unrelated containers no longer collide) but did not eliminate it
for the same-MSF-twice-in-one-container case.

In map-managed mode, this problem does not arise: the browser controls
the indexing and assigns unique handles per fabric. In WASM-managed mode,
a solution is needed — possible approaches include namespacing indices by
fabric (composite key of `twFabricIx` + `twObjectIx`) or having the
container assign globally unique handles that are returned to the WASM
module. This is an open design question.

### MSF as Configuration

The MSF file is not an instruction set that the browser acts on
autonomously. Services and connection info are listed in the MSF payload,
but the browser does not initiate connections on its own. The MSF is a
configuration file for the WASM modules — they read it, decide what to do,
and issue explicit API calls to the browser (e.g., "connect to this map
service" or "create this node"). The browser is the execution environment;
the WASM code is the driver.

## Threading

SCENE uses `m_mxScene` (recursive_mutex) to protect the fabric map
(`m_umpFabric` / `m_twFabricIx_Next`). The guard is held for the map insert
in `Fabric_Open`, the map erase in `Fabric_Close`, `Fabric_Find`, and the
fabric-creation block in `OnMsfReady`. `Fabric_Close` drops the guard before
deleting the fabric. The destructor closes the fabric's WASM instances and
takes the store lock, while a timer or network delivery holds that lock
across a guest call that re-enters `Fabric_Find`.

CONTAINER uses `m_mxContainer` (recursive_mutex) to protect its node handle
table (`m_umpNode` / `m_apMap_Object` / `m_twObjectIx_Next`). The guard is held
during the `Node_Root` / `Node_Open` / `Node_Close` operations.

`SEARCH` has a lock of its own, taken under `m_mxScene` by the compositor and alone
by a guest's `Result` or `Done`. Under it only the WASM network service's leaf lock
is taken, to queue a query.

MSF fetches route through the NETWORK fetch pool. The lock ordering contract
between `m_mxNetwork` and `m_mxAsset` (documented in `Network.md`) governs
all fetch completion callbacks, including those triggered by SCENE's
`MSF_FETCH` listener.

## Known Limitations

These bound when `Url()` / `Reload()` are safe to call:

- **In-flight MSF fetches are not cancelled.** A `MSF_FETCH` started by an
  attachment node holds a raw pointer to that node. A spawning node does not
  own or cancel its `MSF_FETCH` the way it owns its texture fetch, so if the
  node is destroyed before the fetch completes — which `Url()` / `Reload()` do,
  since they tear down the whole tree — the completion callback runs against a
  freed node. `Url()` / `Reload()` are therefore unsafe while a fabric MSF is
  still loading.
- **Teardown is not synchronized with compositor traversal.** `Url()` /
  `Reload()` wipe the fabric/node tree on the calling thread while the
  compositor may be traversing it on its agent thread. There is no shared read
  guard yet, so navigating during active rendering can crash.
- **Renderer rebuild is coarse.** `VIEWPORT::Scene_Invalidate()` forces a full
  renderer rebuild and is called only on navigation. Structural changes the
  renderer cannot self-detect (same object counts, different content) are not
  signalled incrementally. The intended design is a scene revision counter the
  compositor reads under the same read guard that fixes traversal safety, so
  rebuild-detection and traversal-safety become one mechanism.
- **Proximity expansion can mutate during traversal.** Map-managed lazy loading
  (`MAPSVC::Expand`) opens child nodes on proximity. When a node's map model is
  ready, the `Node_Open` runs on the compositor thread *after* traversal, which
  is safe for the current frame. When a model becomes ready later, `onReadyState`
  runs `Node_Open` on an RMAP thread and can overlap a future frame's traversal —
  the same missing-read-guard hazard as teardown above. Load-only avoids the
  worse delete-during-traversal race; the scene revision counter / read guard is
  the intended fix.

## Access Control

`AccessControl.h` declares `CanRead` / `CanWrite` for a node and
`CanReadFabric` / `CanWriteFabric` for a fabric, but nothing calls them yet. As
written, a null owner (a browser internal) always passes; writing needs the
fabric's container to be the requester; reading is open, except that only the
fabric's own container may read a node marked private (`NODE::Private`).
Nothing marks a node private.

The CONTAINER node handle table (`Node_Root` / `Node_Open` / `Node_Close`) does
not check ownership; it trusts its caller. The host functions send a module's
node operations to its own store's container, but find a fabric by the index
the module passes anywhere in the scene (`SCENE::Fabric_Find`).

## Files

| File | Contents |
|------|----------|
| `Scene.cpp` | SCENE + Impl (pimpl, fabric map, root fabric + primary node, MSF_FETCH, Fabric_Spawn/Open/Close/Find, Url/Reload). `Fabric_Root_Create` drives the root node/primary attach node through `m_pFabric_Root->Container()`. |
| `Fabric.cpp` | FABRIC + Impl (WASM module lifecycle, node linkage, child fabrics; closes its root node via `Container()->Node_Close`) |
| `Search.h/cpp` | SEARCH: the query in hand, who was asked, and what they answered |
| `Copresence.h/cpp` | COPRESENCE: the fabrics that bring people together, and which has the focus |
| `Panel.h/cpp` | PANEL: a fabric's menu and windows, checked, and what they are set to |
| `Node.cpp` | NODE + Impl (tree ops; records the resolved `Resource_Url` and binds models the compositor hands it, never opening a file; delegates fabric ops to SCENE; closes child nodes via `Container()->Node_Close`) |
| `../Container.cpp` | CONTAINER + Impl - owns the per-container node handle table and the `Node_Root/Open/Close/Find` + private `Node_Create` operations; `Branch_Add` walks a fabric's node tree (`aChild`) |
| `RmcObject.h/cpp` | Fabric node (MSF node-tree format) -> RMCOBJECT POD (`MOCelestial_FromJson`), with the type, subtype and panel-choice name tables (`Node_Type`, `Node_Subtype`, `Node_Type_Name`, `Node_Subtype_Name`, `Node_IsBody`, `Node_IsNestable`); optional `Resource.aSupplementary` pairs; optional `Cut` (`Cut_FromJson`) |
| `Map_Object.h` | MAP_OBJECT hierarchy, ORBIT_POSITION struct, MAP_OBJECT_CLASS enum, celestial type enum, OBJECTIX (+ OBJECTIX_COMPOSE), RMCOBJECT wire structs |
| `Map_Object.cpp` | MAP_OBJECT methods (incl. texture accessors), SolveKepler, QuatMultiply, RotateByQuat |
| `MapSvc.h/cpp` | MAPSVC + Impl — map-managed fabric driver: connects to the map service, opens the root model, and streams node tiers via `Node_Open`. Proximity-driven lazy loading (`Expand`, registry `m_mpRMObject` keyed by composed handle + `RMX -> handle` reverse index, `onReadyState` deferred expansion). Load-only. Registry guarded by `m_mxRegistry`. |
| `AccessControl.h/cpp` | CanRead/CanWrite/CanReadFabric/CanWriteFabric (not yet called) |
