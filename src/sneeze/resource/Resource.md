# Resource - Resource Manager (RESOURCE_MANAGER, RESOURCE, RESOURCE_HOLD)

The resource manager turns the files nodes refer to (`Resource.sReference`,
and a `"vrma"` supplementary) into in-memory resources the compositor draws: a
decoded texture, a glTF/GLB render model, a 3D Tiles tileset, a parsed VRMA
animation, or a VRMA animation retargeted onto one model. It is an engine singleton
(`ENGINE::Resource_Manager ()`), shared by every context.

Nothing else opens resource files. A node only carries its resolved URL
(`NODE::Resource_Url`); the compositor decides, each frame, which nodes are big
enough to draw and asks the manager for theirs (see "Resources" in
`src/sneeze/control/Control.md`).

## Asking

```cpp
RESOURCE_HOLD&  Hold      = rState.m_mapHold[Node_Key (pNode, 0)];
const RESOURCE* pResource = pResource_Manager->Want (Hold, pCache, sUrl, kRESOURCE_READ_CONTENT);
```

- `Want (Hold, pCache, sUrl, eRead, bLocal)` is called every frame the resource is
  wanted. It returns null until the resource is built, then the resource. The
  caller carries on either way; nothing stands in for a resource that is not
  ready. `pCache` is the asking node's container cache, so the file resolves
  under that container's identity (persona, organization, namespace). `bLocal`
  is true only when the asking fabric may read local files and `sUrl` is
  `file://`. The files a resource names inherit that grant only when the
  resource itself is local.
- `eRead` says how the file is read: `kRESOURCE_READ_CONTENT` decides by
  content. A 3D Tiles tileset JSON (a `root` tile with a `boundingVolume`)
  becomes a `kRESOURCE_KIND_TILESET`. glTF/GLB/VRM bytes, and the GLB inside a
  b3dm, become a `kRESOURCE_KIND_MODEL`. Anything else is decoded by stb_image
  into a `kRESOURCE_KIND_TEXTURE`, RGBA8.
  `kRESOURCE_READ_TILE` reads 3D Tiles content the same way, but builds
  every glTF material lit (`KHR_materials_unlit` is ignored), so the scene's
  lights shade it. A tile whose placed centre is more than 100 km from the
  origin then has its vertex normals replaced by the direction from the origin
  through each vertex (`Gltf_Tile_Normals`), so facet normals and skirt walls
  do not shade as separate triangles.
  `kRESOURCE_READ_ANIMATION` parses a VRMA file (`kRESOURCE_KIND_ANIMATION`).
  `kRESOURCE_READ_BYTES` keeps the file's bytes (`kRESOURCE_KIND_BYTES`,
  `paBytes`); the manager uses it for the files a glTF names.
- `Want_Retarget (Hold, pModel, pAnimation)` returns the animation retargeted
  onto the model (`Gltf_Vrma_Retarget`, `kRESOURCE_KIND_RETARGET`), built once
  per (model, animation) pair, null until built or when the retarget fails.
- `Release (Hold)` gives the hold up. The compositor releases each hold the
  first frame it does not ask for it (after `EndFrame`; a loaded 3D Tiles
  content hold a few seconds later, see `Control.md`), and all of them on
  `VIEWPORT::Deactivate`.
- `Frame_End ()` frees what has gone unused long enough. Resources are freed
  only here (compositor thread, between frames) and at shutdown, so a frame
  that drew a resource is never left holding freed memory.

A `RESOURCE_HOLD` is one user's claim: the load it waits on, then the resource
(one reference). A `RESOURCE` is immutable once built and read through a const
pointer, valid while the hold has it. `qwSerial` is engine-wide and never
reused; `NODE::Model_Bind` compares serials, so a model freed while its node
was not drawn is never mistaken for one built later at the same address.

## Loading

The first ask creates a load and posts a `JOB_RESOURCE` to the RESOURCE agent
pool (pool 6, 4 agents):

1. **Open.** The agent opens the file through the cache (`CACHE::File_Open`).
2. **Read.** In the file's ready callback the manager reads its metadata. If a
   resource built from an identical file exists (same read, URL, asset index,
   creation time and size), the load takes that resource and the file is not
   read. Otherwise it reads the bytes. Either way the file is closed at once;
   the manager never keeps a file open past its callback.
3. **Build.** The bytes are parsed and built on a RESOURCE agent, off the
   compositor and off the network threads. glTF models are built with
   `Gltf_Render_Model_Build`; a tileset JSON is parsed with `Tileset_Load`.
   A glTF URL ending in `#scene=N` builds that scene instead of the default.
   Build failures are logged (`GLTF`, `TILESET`, `RESOURCE`).

Asks for the same cache, URL and read that arrive while a load is in progress
join it. A finished load is no longer joined: a later ask opens the file again
and reuses the resource if the file matches, so a changed file (a refetch after
a reset, a different cached copy) builds a new resource. Resources are never
shared by URL alone.

A failed load is tried again after `RESOURCE_RETRY_SEC` (30); `IsFailed (Hold)`
tells a caller its hold is waiting on a failed load. A load whose cache closed
is tried again at once, through whatever cache is asked for next.

A failed fetch whose URL carries a `session` parameter and whose HTTP status
is 400 is a dead session. The manager records the session. Once a frame the
compositor drops the tileset whose own URL has no `session` and whose tile
links carry that one, and discards that URL from the cache so the next ask
fetches a new document. Tiles already loaded stay. The same tileset URL is
refetched at most once every `SESSION_REFRESH_SEC` (60).

A load every hold has left is dropped before its next step: it is not opened,
its file is not read, and its bytes are not built. A step already under way
finishes, and a resource it builds waits in retention like any other. A later
ask starts a new load.

## External files

A glTF may name its buffers (`.bin`) and images by URI. A glTF 2.1 external
asset (another glTF) is not one of these: the model loads without it, and the
compositor asks for the uri itself. A packaged child whose alias names a uri
file does add that uri here, as a buffer. When the build of a
glTF finds such names (`DEP::GLTF::External_List`), it builds nothing yet. The
load keeps the file's bytes, enters `kSTATE_DEPS`, and holds one
`kRESOURCE_READ_BYTES` load per named file, each opened through the same
cache as the glTF itself, so the files resolve under the node's container
identity and are cached, deduplicated and retained like any other resource (two
glTFs naming one `.bin` read it once). Each name is percent-encoded and
resolved against the glTF's own URL (`UrlResolve`). A remote glTF that names a
`file://` dependency is refused, and the load fails. A 3D Tiles tileset drops
the same kind of content URL.

The next ask for the glTF (the holder asks every frame it wants it) checks
those holds. Once every file is in, the build is posted again with their bytes
(`DEP::GLTF_EXTERNAL_MAP`) and the holds are released when it finishes. A
buffer whose load failed fails the glTF; an image whose load failed only
leaves its texture empty. A glTF nobody asks for any more is dropped with its
holds.

## 3D Tiles

A tileset is not one model. `Tileset_Load` (`Tileset.h`) reads an OGC 3D Tiles
1.0 or 1.1 tileset JSON, or a 2.0 tileset glTF, into a `TILESET`: each `TILE`
keeps its transform, geometric error, refine mode, resolved content URLs, and
children. Content URIs are resolved against the tileset file. A 1.1 `box` or
`sphere` is in the tile's local Z-up frame. A `region` is WGS84 and is stored
as an ECEF sphere (`bAbsolute`), which the tile transform does not move.
`asset.gltfUpAxis` `"Z"` is recorded so the compositor can cancel the glTF
loader's Y-up conversion; the default, and 3D Tiles 1.1, is Y-up content in a
Z-up tileset. A 2.0 tileset is a glTF 2.1 document (JSON or GLB) with
`3DTILES_tileset` on the document and on every node. Tiles are the node tree:
`boundingVolume` is a box or sphere shape, `externalAsset` is the content, and
`geometricError` and `refine` sit on the node extension. The document is Y-up;
every tile transform and volume centre is turned to Z-up on load. Implicit
tiling (`3DTILES_implicit_tiling`) is flagged, not walked. Its geometric error is metres and
is not scaled by the tile transform. The tileset extension's own
`geometricError` hides the whole tree while its screen-space error is at or
under the selection's cutoff (`TILESET_SSE_MAX`, or more while memory is
short). That error's distance is the greater of the gap to the root volume
and, when known, the eye's altitude above the body. `EXT_geospatial_crs` and `EXT_georeference` are refused. Any other
required extension is refused. `b3dm` is unwrapped (`Tileset_B3dm`) to the GLB
it contains. `RTC_CENTER` is in the tile's Z-up space, applied after the GLB's
Y-up conversion, so it becomes the loader's placement translation unchanged.
`i3dm`, `pnts`, `cmpt`, and implicit tiling are not walked.

Which of those URLs to draw is decided each frame by the compositor
(`Tileset_Select`, see "3D Tiles" in `Control.md`), not here. The manager only
turns one URL into one resource, the same way it turns a GLB into a model.

## Keeping and freeing

A resource no hold has is kept for reuse for `RESOURCE_RETAIN_SEC` (60). When
the unused resources' estimated memory passes `RESOURCE_MEMORY_MAX_MB` (1024),
the longest-unused are freed early. All three are `#define`s in `Resource.h`.

## Models a node holds itself

`Own (pModel)` wraps a model built outside the manager (the model a
`NODE::Model` build publishes, or a preview) as a resource with one reference;
`Own_Release` gives it up and it is freed at the next `Frame_End`. The node
keeps it as `NODE::Model_Own` and the compositor draws and animates it the same
way as a loaded model.

## Closing a cache

`CONTAINER` calls `Cache_Close (pCache)` before its cache closes. It cancels
the loads using that cache, closes the files they still have open, and waits
until no thread is using one of their files. Like the container's own
completion wait, it must not run on a thread whose fetch completion holds the
lock of an asset one of these loads is opening.

## Threading

`Want`, `Want_Retarget`, `Release` and `Frame_End` belong to the compositor
thread. `Own`, `Own_Release` and `Cache_Close` may be called from any thread.
The manager's lock is a leaf: it is never held while calling into the network
(`File_Open`, `ReadData`, `Close`) or the engine log. At shutdown the engine
deletes the manager first (CONTROL is still running); it closes the files it
has open and waits for its jobs, which see the shutdown and do nothing.

## Files

| File | Contents |
|------|----------|
| `Resource.h` | RESOURCE, RESOURCE_HOLD, RESOURCE_MANAGER, the tuning `#define`s |
| `Resource.cpp` | RESOURCE_MANAGER::Impl, RESOURCE_LOAD (the file listener), the open/build/retarget jobs |
| `Tileset.h` | TILESET, TILE, TILESET_DRAW, `Tileset_Load`, `Tileset_Select`, `Tileset_Volume`, `Tileset_B3dm` |
| `Tileset.cpp` | tileset JSON parse, screen-space-error selection, b3dm unwrap |
| `../control/AgentResource.cpp` | AGENT::RESOURCE, which runs the jobs |
