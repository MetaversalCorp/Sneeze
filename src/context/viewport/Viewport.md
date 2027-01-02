# Viewport — Rendering and Camera

The viewport module owns the rendering pipeline and camera controls for each
context. Each CONTEXT owns one VIEWPORT; the VIEWPORT only renders when an
IVIEWPORT host is attached (enabling headless contexts for inactive tabs).

## Architecture

```
VIEWPORT (Viewport.cpp, pImpl)
├── RENDERER (abstract, declared in Viewport.h)
│   └── RENDERER::ANARI (AnariRenderer.h/cpp — Halogen/Filament backend)
├── VIEW (free-fly camera state, declared in include/Viewport.h)
├── INPUT (accumulated mouse/key state, declared in include/Viewport.h)
├── UV_SPHERE (unit sphere / box / ring generators, UVSphere.cpp)
├── GLTF_RENDER_MODEL + Gltf_Render_Model_Build / Acquire / Publish / Release (glTF→renderer bridge, GltfMesh.cpp)
└── JOB_COMPOSITOR (pool-cycle job, managed by CONTROL)
```

All source lives in `src/context/viewport/` — no subdirectories.

## VIEWPORT

Owned by CONTEXT. pImpl pattern.

- `Renderer_Initialize()` — deferred, called from compositor agent 0 thread
  (Filament thread affinity). Creates `RENDERER::ANARI`.
- `Renderer_Shutdown()` — called from compositor agent 0 via Execute_Destroy.
- `Activate(IVIEWPORT*)` — creates JOB_COMPOSITOR, posts to POOL_CYCLE.
- `Deactivate()` — cancels compositor job, blocks until renderer shutdown.
- Input: `Input_Mouse()` / `Input_Key()` (accumulated under `m_mxInput`). The
  HUD is asked for the mouse first; what it takes never reaches the scene, and
  `Ray_From_Pointer` gives no ray meanwhile. `INPUT::bRayLeave` tells the
  compositor once that no scene panel is under the pointer any more.
- Typing: `Input_Keystroke (KEYSTROKE)` (`include/Typing.h`) goes to the HUD
  first, then to the scene panel whose field has the focus, and returns whether
  either took it. `Field ()` is the text field with the focus and where it is in
  the window, `IsKeyboard ()` whether there is one (the host then sends the scene
  no keys), and `Cursor ()` the shape the mouse cursor should have. The
  compositor reports the scene's own field and cursor each frame with
  `Field_Panel` and `Cursor_Panel` (see `Control.md`, "Panels").
- Framebuffer: `FrameBuffer_Write()` / `FrameBuffer_Capture()` /
  `FrameBuffer_Release()` (producer-consumer with mutex).
- Timing: `Accumulate()` tracks per-section durations; `Diagnostics()`
  publishes the rates and averages once per second (the TEMPORARY
  `RENDERING` snapshot).
- Scene invalidation: `Scene_Invalidate()` (set, called from any thread) /
  `Scene_Invalidate_Consume()` (test-and-clear, called by the compositor) carry
  a request to fully rebuild the renderer scene across threads (atomic flag).
- Compositor state: `CompositorState()` returns the viewport's
  `COMPOSITOR_STATE` (declared in the private `Viewport.h`): the last frame's
  scene reach, the one-shot placement flag, learned node extents, the last
  `SCENE*` seen, a frame counter, and the trail cache (`TRAIL_CACHE` per orbit
  trail) and surface cache (`SURFACE_CACHE` per celestial surface or system: pixel-gate
  latches and built guides), plus the ring cache (`RING_CACHE` per ring: its
  unit annulus and mesh draw). The trail and surface caches hold world metres. It lives here, not
  on JOB_COMPOSITOR, because the job is destroyed and recreated on every
  `Deactivate`/`Activate` (a tab switch) and the viewport is not. The compositor resets it when the `SCENE*` changes (see
  Control.md).
- HUD: `Hud (HUD*)` / `Hud ()`, what is drawn over the scene while
  `ENGINE::CONFIG::bHud` is on, or while the host has something open in it. The
  host owns it, hands it over before
  `Activate`, and keeps it until the context has closed; none by default. Handing
  it over closes whatever is open in it (see `src/hud/Hud.md`).
- Desktop: `Desktop (DESKTOP*)`, where the renderer goes when the viewport is done
  with it. Handed over before `Activate`; none by default (see "DESKTOP").
  `Renderer_Initialize` takes the renderer the desktop keeps, if it has one for
  this window, before making one; `Renderer_Shutdown` gives it to the desktop
  instead of deleting it.
- Primary gate: `Primary_Resolved()` (set once by SCENE after the primary
  fabric's presentation block and camera overrides are applied) /
  `IsPrimaryResolved()` (read every frame). The compositor seeds no camera pose
  until it is set.

## DESKTOP

Public class, `include/Viewport.h`, pImpl (`Desktop.cpp`). What a tab draws on: its
window's surface, and the renderer made for it, kept from one viewport to the next.

The host makes one for each tab and hands it to each of the tab's viewports. When
a URL change closes the context, `VIEWPORT::Renderer_Shutdown` gives the renderer
to the desktop (`Renderer_Keep`), which has it let go of the scene
(`RENDERER::Scene_Release`) without drawing. The window holds the last picture,
the HUD in it, until the next context's viewport takes the renderer
(`Renderer_Take`) and draws. What the old scene retired is released by the new
scene's first frames.

A renderer belongs to the window it was made for. `Renderer_Take` for any other
window destroys it and returns none.

`Release ()` destroys the renderer the desktop keeps, and blocks until it is done:
it posts a `JOB_COMPOSITOR` made for the desktop, so that happens on compositor
agent 0. The host calls it for a tab going out of sight, and before the window
goes away. The destructor does the same, so a desktop is deleted before the window,
the HUD, and the engine.

## RENDERER (abstract)

Declared in `Viewport.h` (private header). Virtual interface for all backends.

### Frame Lifecycle

```
SetCamera (CAMERA_DATA)
SetLights (vector<LIGHT_DATA>)
SetSceneLighting (SCENE_LIGHT Ambient, SCENE_LIGHT Directional)
BeginFrame ()
SubmitSpheres (vector<SPHERE_DATA>)
SubmitCurves (vector<CURVE_DATA>)
SubmitBoxes (vector<BOX_DATA>)
SubmitPanels (vector<PANEL_DATA>)
SubmitMeshes (vector<MESH_DATA>)
Hud (HUD*)
EndFrame ()
```

After `EndFrame()`, framebuffer is available via `GetFrameBuffer()`.

`Hud (HUD*)` names what is drawn over the scene, or nullptr for nothing. The
compositor sets it every frame. See `src/hud/Hud.md`.

### Native Surface Rendering

If `SetNativeWindow(hwnd)` is called before `Initialize()`, Filament creates a
Vulkan swapchain on the platform window (zero CPU copies, 60 FPS). The
framebuffer publish path is skipped entirely.

### Data Types

| Type | Purpose |
|------|---------|
| `SPHERE_DATA` | Position, `fd3Radius` (semi-axes along `mOrient`'s axes; an untextured sphere takes the largest), color, optional texture pixels, emissive flag, `mOrient` (body rotation the textured ellipsoid follows; identity by default) |
| `CURVE_POINT` | Vertex with position and radius |
| `CURVE_DATA` | Polyline (vector of CURVE_POINTs) with color |
| `STARFIELD_POINT` | One point in the batched star field: submit-relative position, radius, color. Compiled only when `STARFIELD` is defined (nothing defines it), together with `SubmitStarfield` |
| `BOX_DATA` | Column-major world transform (`mWorld`) + color |
| `PANEL_DATA` | Column-major world transform (`mWorld`, size baked in) + straight-alpha RGBA8 pixels + width/height + `nSerial` (engine-wide unique raster generation) + `qwObjectIx` (emitting node's composed OBJECTIX — the panel's identity across frames) |
| `MESH_DATA` | One drawable glTF surface: column-major `mWorld`, borrowed vertex streams (position/normal/TEXCOORD_0/TEXCOORD_1/tangent/COLOR_0 + uint32 indices), `eTopology` (`kTRIANGLES` or `kLINES`), metallic-roughness PBR factors, optional decoded RGBA8 maps (base color, emissive, ORM, normal, occlusion) with wrap/filter/texCoord/`KHR_texture_transform`, `bUnlit` (forced for lines), `bDoubleSided`, `eAlpha` / `fAlphaCutoff` (glTF MASK/BLEND), `nSkin` / `nNode` |
| `GLTF_RENDER_MODEL` | A loaded glTF prepared for rendering — owns the source `DEP::GLTF_MODEL`, the decoded textures, the flattened `aMesh` draw list, and a model-space bounding sphere (`dp3Center`, `dRadius`) |
| `CAMERA_DATA` | Eye, look direction, up, FOV, aspect, near/far |
| `LIGHT_DATA` | One placed (point/spot) light: `eType` (`kPOINT`/`kSPOT`), `dp3Position` (world position, `DPOINT3`), `dv3Direction` (spot aim, unit `DVECTOR3`), `rgbColor` (`RGB`), `fIntensity`, spot cone (`fOpeningAngle`, `fFalloffAngle`, radians), `fRadius` (influence radius, metres; 0 lets the device pick) and `bGlobal` (bypass froxel culling) |
| `SCENE_LIGHT` | Scene-global ambient or directional light (declared in `Scene.h`): `rgbColor` (`RGB`), `fIntensity` (ambient radiance / directional irradiance), `dv3Direction` (`DVECTOR3`, directional only) |
| `UV_SPHERE` | Generated mesh: positions, normals, texcoords, indices |

### Lighting

Lighting arrives on two channels. `SetLights(vector<LIGHT_DATA>)` supplies the
frame's **placed** lights (point and spot). The compositor fills that vector from
two sources — `STAR` celestial nodes (one point light each) and explicit
`MAP_OBJECT_LIGHT` nodes (colour, intensity, and subtype flattened per light; see
`Control.md` "Lighting"). `SetSceneLighting(SCENE_LIGHT Ambient, SCENE_LIGHT
Directional)` supplies the **scene-global** ambient + directional ("sun"),
authored in the primary fabric's `"Primary"` block (see `Scene.md` `SCENE_LIGHT`)
— never placed objects, so a local light node cannot change global illumination.

The ambient intensity the compositor uses is the tab's, not the fabric's: see
"Presentation values" below. The fabric-authored ambient colour is kept, and the
directional light is unaffected.

### Presentation values (per tab)

Each viewport carries the tab's presentation values, readable and writable from
any thread (one mutex) and read by the compositor every frame:

| Accessor | Range | Meaning |
|---|---|---|
| `Ambient (float)` / `Ambient ()` | [`AMBIENT_MIN`, `AMBIENT_MAX`] = [0, 1] | Scene ambient intensity; the compositor maps 1 to the renderer's useful maximum (`Control.md` "Lighting"). |
| `Zoom (float)` / `Zoom ()` | [`ZOOM_MIN`, `ZOOM_MAX`] = [0.1, 10] | Magnification; 1 shows the world the size the eye sees it, under 1 is wider, over 1 narrower (`Control.md` "Field of view"). |
| `Spread (float)` / `Spread ()` | [`SPREAD_MIN`, `SPREAD_MAX`] = [0.1, 1] | Celestial spread; pulls celestial systems toward their parents (`Control.md` "Celestial spread"). |
| `TimeScale (float)` / `TimeScale ()` | any finite value | Simulated seconds per real second; 0 freezes, negative runs backward. |
| `TrailLength (float)` / `TrailLength ()` | [`TRAIL_LENGTH_MIN`, `TRAIL_LENGTH_MAX`] = [0, 1] | Share of a full orbit each orbit trail covers; 0 draws no trails (`Control.md` "Orbit trails"). |
| `Compass (bool)` / `Compass ()` | off until the host turns it on | A compass in the scene (`Control.md` "Compass"). No fabric sets it. |
| `Time_Reset ()` / `Time (int64_t)` / `Time ()` | | The simulation clock in ticks (1/64 s of TT since J2000.0, the timeline the celestial data is stated on). `Time_Reset` sets it to the wall clock, converting UTC to TT with a table of the leap seconds since 2000; `Time (ttNow)` sets it to a given instant; `Time ()` advances it from there by the elapsed real time times the time scale. |
| `Time_Parse (sTime, ttTime)` / `Time_Format (ttTime)` | static | ISO-8601 UTC (`"2027-01-01T00:00:00Z"`, optional fraction, trailing `Z` required) to and from clock ticks, through the same leap-second table. `Time_Format` writes whole seconds. |

The setters clamp to the range and ignore non-finite values. Changing the time
scale rebases the clock at the current simulated time, so the clock never jumps.
`SCENE::Primary_Apply` seeds all of them but the compass on every primary-fabric load: each is what
the user has set for that primary, else what the fabric authors (the ambient from
the resolved `Primary.Ambient`, the zoom from `Primary.Camera`, spread, time scale
and trail length from `Primary.Celestial`), else the built-in one; and the clock is
reset (`Scene.md`). A host's sliders read them when shown and write them on change. The compositor copies `Time ()` into the public `m_ttNow` once per
frame so every reader in that frame sees the same instant.

`DisplayScale (float)` / `DisplayScale ()` is the display's physical pixels per
logical pixel (the OS display scale, 1 at 96 DPI), set by the host before
`Activate`, so the first frames have it, and each frame after that, for the
display the view is on; it is not seeded or saved. Together with the
zoom it sets the field of view.

In `BuildScene` the ANARI backend switches on each placed light's `eType`:

- `kPOINT` -> `"point"` (`position`, `color`, `intensity`, `global`, plus `falloff` when `fRadius > 0`)
- `kSPOT` -> `"spot"` (`position`, `direction`, `color`, `intensity`, `openingAngle`, `falloffAngle`, `global`, plus `falloff` when `fRadius > 0`)

Halogen sizes a point/spot light's shadow-map far plane from `falloff`, and a
`global` light skips Filament's froxel culling and lights every fragment.
`UpdateScene()` re-commits every placed light each frame (position, intensity,
colour, radius, `global`, spot aim and cone) and re-seats the world's light
array, so a light that moves or changes intensity without a count change still
reaches Filament.

and handles the two scene-global lights directly: ambient feeds the renderer's own
ambient term (`ambientColor`, `ambientRadiance`), not a separate ANARI light
object; directional builds one `"directional"` light (`direction`, `color`,
`irradiance`). Either scene-global light with `fIntensity <= 0` is omitted.
When `ambientRadiance > 0`, Halogen builds Filament IBL from that ambient: 1-band
SH irradiance from `ambientColor`, plus a filtered 32x32 studio cubemap (Sneeze
Z-up, `dir.z` as up) so metals get specular reflections. When ambient is 0, IBL is
a black 1x1 cubemap at intensity 0 (Filament's default specular fallback is not used).

Scene lighting is authoritative: there is no fallback. An empty light vector with
zero ambient/directional intensity simply means the scene is unlit — a primary
fabric that wants light authors an ambient or directional in its `"Primary"`
block, and when neither is authored the scene defaults to a full-intensity white
ambient (see `Scene.md`). The scene rebuilds when the placed-light **count**
changes (`m_bSceneDirty` set in `SetLights`) or when either scene-global light
changes (set in `SetSceneLighting`).

### Panels

`SubmitPanels(vector<PANEL_DATA>)` carries in-scene UI panels (see `Ui_Context.md`
and `Scene.md` `MAP_OBJECT_PANEL`). Each `PANEL_DATA` is just a column-major world
transform (`mWorld`, size baked in) plus a straight-alpha RGBA8 pixel buffer, its
dimensions, `nSerial`, `qwObjectIx`, and `bFilter` — the renderer stays UI-agnostic, treating a panel like a textured box.

`qwObjectIx` is the panel's **identity**: the composed OBJECTIX of the node that
emitted it, which outlives any one `UI_PANEL` and any one pixel buffer. The
renderer matches incoming panels to retained entries by this value, never by
`pbPixels`. A pixel-buffer address is not an identity — a destroyed panel's
buffer is handed straight back out to the next panel of the same size, so an
address can name two unrelated rasters within seconds.

`nSerial` is the raster generation, unique engine-wide across every panel (see
`Ui_Panel.cpp`), so two different rasters can never carry the same value. This
matters because a panel node that is torn down and rebuilt produces a brand new
`UI_PANEL`: a per-panel counter would restart and make the new raster
indistinguishable from the old one.

The ANARI backend builds one instance per panel from a **shared unit quad** (XY
plane, `+Z` normal, `attribute0` UVs, double-sided so a panel turned away is not
culled; V is flipped vs. position so the top-down UI canvas reads upright). The
panel pixels become an `image2D` array feeding a sampler (`wrapMode`
clampToEdge). `bFilter` (`PANEL_PROPERTIES::eFILTER`) picks the filter:
`kMIPMAP` (the default) is `filter` linear with mipmaps, `kNEAREST` is
`filter` nearest, and `kLINEAR` is `filter` linear with Halogen's `mipmap`
extension set false (one level, `LINEAR` minification). Any other value is
treated as `kMIPMAP`. The sampler's `colorSpace` is `sRGB`, because RmlUi
writes sRGB-encoded colour. The
material is the
**unlit** Halogen extension in `"blend"` mode (`color` = the sampler), so the
panel shows its true RGBA, lighting-independent, with per-texel alpha. Panel
instance transforms are committed in `UpdateScene`. When either `nSerial` or the
pixel pointer differs from what the entry holds (a live `camera://` raster, a
canvas rewrite behind a stable pointer, or a rebuilt panel node delivering a
fresh buffer), `UpdateScene` ping-pongs two `image2D`s of the same size and sets
the live one on the existing linearly filtered sampler (helium skips
`commitParameters` unless a parameter changed). Halogen `Texture::setImage`s
the same Filament texture and skips mip generation on reuse. The
material is never re-committed. Halogen
`Instance::commitParameters` applies transforms with Filament `setTransform` on the
existing entities. The world's instance array is not rebound on a
transform-only or image-only update.

`SyncPanels` creates and retires entries; panels never cause a whole-scene
rebuild. A sync is triggered when the panel **count** changes, when identity
disagrees **by position** (so a reordered traversal is caught, since
`UpdateScene` pairs entries to panels by index), or when a panel's raster
**dimensions** or **filter** change. A size change cannot be refreshed in place —
the ping-pong needs both `image2D`s at one size — and the filter is fixed when
the sampler is built, so `SyncPanels` retires that entry and creates it afresh. A new pixel buffer at an unchanged size needs no sync at
all; `UpdateScene` simply re-uploads into the existing entry.

### Meshes (glTF/GLB)

`SubmitMeshes(vector<MESH_DATA>)` carries the geometry of loaded glTF/GLB models.
Each `MESH_DATA` is one placed draw: a column-major world transform plus
**borrowed** pointers to flat vertex streams (position, optional normal/texcoord/COLOR_0,
uint32 indices, optional `JOINTS_0` / `WEIGHTS_0`). `eTopology` `kLINES` is a
1px line list (`LINES`, or `LINE_STRIP` / `LINE_LOOP` already expanded to pairs)
drawn with Halogen's `line` geometry and forced unlit. An optional per-instance bone
palette (`pfBoneMatrix`, 16 floats per bone, cap 255), metallic-roughness PBR
factors, optional decoded RGBA8 base-color, emissive, metallic-roughness, normal, and occlusion textures (each with
glTF `wrapS`/`wrapT`, default REPEAT, plus mag filter and a Filament `KHR_texture_transform` UV matrix), `nTextureTexCoord` / `nEmissiveTexCoord` (0 or 1), `bUnlit` (`KHR_materials_unlit` without MToon), `bDoubleSided` (glTF `doubleSided`, default false), `eAlpha` (`kOPAQUE` / `kMASK` / `kBLEND`) with `fAlphaCutoff` for MASK, and a stable instance
identity (`pInstanceOwner` = the scene `NODE*`, `nDrawIx` = slot in that node's
`GLTF_RENDER_MODEL::aMesh`). The caller owns the backing storage for the
lifetime of the submission (same contract as `PANEL_DATA`). `Mesh_IsDrawable`
says which draws the renderer draws: any with positions except a rigid draw
whose vertices all sit on one point, which shows nothing and whose empty box
Filament refuses (streamed 3D tiles carry them). The compositor uses the same
test for the tile draws it submits and waits on.

Planetary rings use the same path: the compositor's ring cache (`RING_CACHE`)
owns a unit annulus from `GenerateUnitRing` (`UVSphere.cpp`: outer radius 1,
inner radius `fInner`, +Z normals, u = 0 at the inner edge and 1 at the outer)
and a `MESH_DATA` borrowing it, with the ring node as `pInstanceOwner` and
`nDrawIx` 0. New geometry goes into fresh buffers, so the renderer's
vertex-pointer key sees the change.

The producer of that backing storage is the **glTF→renderer bridge**
(`GltfMesh.cpp`): `Gltf_Render_Model_Build(DEP::GLTF_MODEL, matPlacement, out)`
takes a CPU `DEP::GLTF_MODEL` (from `deps/gltf`, see `Gltf.md`) and fills a
`GLTF_RENDER_MODEL`. It walks the default scene's node hierarchy, composing each
node's local transform under `matPlacement` and baking the result into every
**rigid** `MESH_DATA::mWorld`; decodes each used texture (base color, emissive, metallic-roughness, normal, occlusion) to RGBA8 via
`IMAGE::Decode`; **does not bake factors into the maps** -- Halogen multiplies `baseColorFactor` / `emissiveFactor` / metallic / roughness in the shader, and albedo/emissive upload as Filament `SRGB8_A8`; an
authored emissive map that fails to decode is not replaced by the raw factor
(Sketchfab often authors `emissiveFactor [1,1,1]` with a nearly-black map);
**promotes OPAQUE and binary-alpha BLEND
materials to MASK** when the albedo PNG has both near-zero and near-one
alpha (UniVRM often leaves cutout decals marked OPAQUE; 3ds Max antenna /
foliage cards often author BLEND -- BLEND with a large mid-alpha band stays
BLEND); **drops BLEND draws whose albedo is fully transparent** (every texel
alpha 0, or `baseColorFactor` alpha 0 -- Sketchfab dummy hulls); **drops
`KHR_materials_transmission` draws whose `transmissionFactor` is >= 0.9**
(clear glass/crystal, typically an OPAQUE white PBR plate with no refraction
shader); **draws partial transmission as BLEND** with opacity scaled by
`(1 - transmissionFactor)`; **flips UV V in place only on unlit primitives** (`physicallyBased.mat` is compiled with `flipUV` false, matching gltfio; unlit keeps Filament's default flip);
**merges same-material primitives within each mesh** (compatible
attribute sets only -- same normals/UVs/TEXCOORD_1/tangents/joints presence) into one concatenated
surface so kit-style glTFs issue one draw per material in that mesh, not one
per source primitive. Before that, indexed primitives in one mesh that read
identical vertex streams with materials that draw alike (same index, or
value-equal) become one draw over one copy of the vertices, their index lists
joined; and computes a world-space AABB from each primitive's
8-corner bounds (`dp3Center`/`dRadius`) so the compositor can frame the model.
**Skinned** primitives (`JOINTS_0` / `WEIGHTS_0` plus a node `nSkin`) keep
rest-pose positions and normals. Before palettes are packed, `VRMC_node_constraint`
records on the CPU model are evaluated in model space: aim constraints rotate the
destination so `nAxis` points at `nSource` (this changes bind pose); rotation and
roll copy a delta from rest and are a no-op at bind. Bind-pose palettes (`jointGlobal x inverseBind`)
are packed into `aBonePalette` (one vector per skin, 16 floats per bone). Authored
rest local transforms are packed into `aRest` (one matrix per node, composed from
TRS). The
skinned mesh node's own transform is ignored (glTF); `mWorld` is only the Y-up
conversion so GPU skinning runs in model space and the instance transform then
converts to Sneeze world. `Gltf_Render_Model_Pose` samples a clip at time
`dTime` from authored rest TRS (LINEAR / STEP / CUBICSPLINE on translation,
rotation, and scale), re-applies `VRMC_node_constraint` against `aRest` (two
passes: globals then every constraint), and writes packed palettes without
mutating `render.model` or `render.aMesh`. When the caller passes `pMeshWorld`,
each rigid draw (`nSkin < 0`) gets `mConvert * posedGlobal[nNode]`; skinned
draws keep their rest `mWorld` (Y-up convert only). `mConvert` is the
placement times Rx(+90) used at build. The node tree used while posing is a
caller-owned workspace: children are copied when its size disagrees with the
model, then only TRS is reset each tick. The 4-argument overloads allocate a
scratch tree (tests). A morphed draw keeps the rest streams and packed
target-major deltas; default or node weights sit on the draw, and the NODE
copies them (`NODE::MorphWeight`) so two instances can change a face
independently. A pose change writes a new palette, morph weights, and/or
rigid worlds (`NODE::BonePalette` / `NODE::MorphWeight` / `NODE::MeshWorld` /
`NODE::Animation_Tick`) and the compositor overlays those onto the submitted
`MESH_DATA`; vertex buffers are not rewritten for a weight or palette change. Within-mesh merge runs on the CPU model **before**
emit so two nodes that instance the same rigid mesh still share vertex
pointers. After emit, skinned same-material primitives from different meshes
are concatenated (they already share joint space) so a VRM split into many
meshes does not issue one Filament renderable per mesh-split. Rigid draws on
different meshes are not merged. The `GLTF_RENDER_MODEL` owns the source
model, decoded textures, rest transforms, bind palettes, and any concatenated
skinned streams; its `aMesh` entries borrow into that storage, so the model
must outlive any frame that submits its meshes.

A built model belongs to the `RESOURCE_MANAGER` (see
`src/sneeze/resource/Resource.md`), which shares one CPU model across nodes
whose files match (same URL, asset index, creation time and size). The
compositor binds it to each node that draws it (`NODE::Model_Bind`). Each node
copies `aBonePalette` at bind so two instances of the same model can pose
independently, and keeps a working `GLTF_NODE` tree plus posed rigid
`MeshWorld` slots for pose (TRS reset each tick, children copied once).
`NODE::Animation_Tick` loops clip 0 of that node's model (internal clock, dt
clamped to 0.25 s) into the node's palettes and rigid worlds, or the bound
retargeted VRMA clip; it is a no-op when
the model has no clip, and the compositor skips it while unique GPU geometry is
still streaming in so pose CPU does not share those hitchy first frames. The compositor calls it before emitting `aMesh`, stamps
`pInstanceOwner` + `nDrawIx` so two nodes sharing CPU buffers still get two
placed identities, substitutes the node's live palette for skinned draws, and
substitutes `NODE::MeshWorld` for rigid draws.

The ANARI backend uploads **one** `"triangle"` geometry and **one**
material/surface/group per unique primitive (keyed by vertex
pointers + counts, including joints/weights, then texture pointer + PBR factors
+ `bUnlit` + `bDoubleSided` + `eAlpha`). Unlit draws (`KHR_materials_unlit` without MToon) use Halogen `"unlit"`
(`color` = sampler or vec4). MToon and everything else use `"physicallyBased"`
(`baseColor` / metallic / roughness / emissive / metallicRoughness / normal / occlusion;
`baseColor` and `emissive` are samplers when those maps are present, with `baseColorFactor`
/ `emissiveFactor` kept as uniforms; albedo and emissive samplers set `colorSpace` `"sRGB"`,
ORM/normal/occlusion stay `"linear"`; wrap is ANARI `wrapMode1` /
`wrapMode2` from the glTF sampler, REPEAT when the texture omits one; `inAttribute` is
`attribute0` or `attribute1`; `inTransform` carries the Filament `KHR_texture_transform`
matrix). MASK sets Halogen `alphaMode`
`"mask"` and `alphaCutoff`; BLEND sets `"blend"`. `doubleSided` true disables
back-face culling and enables two-sided lighting. VRM face/hair decals are usually
MASK cutouts -- without that, the PNG's black RGB in transparent texels draws
as solid black. After decode, an OPAQUE or binary-alpha BLEND material whose albedo PNG has both
near-zero and near-one alpha is promoted to MASK (UniVRM often leaves
`alphaMode` OPAQUE on cutouts; Sketchfab-style antenna cards often author
BLEND). Soft-alpha BLEND (a large mid-alpha band) is left as BLEND. A BLEND
material whose albedo is fully transparent (every texel alpha 0, or
`baseColorFactor` alpha 0) is not emitted -- Sketchfab-style dummy hulls
author white RGB with alpha 0, and drawing them as Filament `transparent`
adds lighting instead of discarding the overlay. A clear
`KHR_materials_transmission` primitive (`transmissionFactor` >= 0.9) is not
emitted: Halogen has no transmissive shader, so that plate would draw opaque
white. Soft-alpha glass and partial transmission (drawn as BLEND) still
draw. Halogen
honors ANARI `doubleSided` by disabling back-face culling and enabling
two-sided lighting.
Skinned geometry sets vendor `vertex.joint` (`ANARI_UINT32_VEC4`) and
`vertex.weight` (`ANARI_FLOAT32_VEC4`). Each placed node shares **one**
`bone.matrix` array per skin (`pInstanceOwner` + `nSkin`, cap 255 bones), so
clothing/face/hair draws of the same skeleton upload one palette. Those same
draws also share **one** `ANARIInstance`: `SyncMeshes` clusters skinned
submit entries by owner+skin, borrows each unique surface from `mapGroup`, and
puts them in one multi-surface group. Rigid draws stay one instance per
primitive. Halogen advertises skinning as `HALOGEN_GEOMETRY_SKINNING` and
applies palettes with Filament `setBones`. `World::finalize` creates one
Filament entity per surface. Adding copies rebinds the world instance array;
when that list only grew, Halogen appends entities for the new copies and
leaves the existing crowd in the scene. Group-surface growth on a kept
instance (the first VRM filling in unique draws) also appends Filament
entities. A shrink or reorder still rebuilds. Halogen flushes Filament's command stream during
skinned creates and sizes the engine command arena for crowds
(`minCommandBufferSizeMB` 32, `driverHandleArenaSizeMB` 64). A transform-only
instance commit does not re-upload palettes. `UpdateScene` memcmp's each unique
palette, maps that array once, then unset/sets `bone.matrix` on the one
instance per skeleton so Halogen calls `setBones`. Morphed draws keep their
own instance and a `morph.weight` array keyed by `pInstanceOwner` and draw
index; a weight change maps that array and commits the instance so Halogen
calls `setMorphWeights`. Without `HALOGEN_GEOMETRY_MORPHING` the renderer
bakes the rest mesh on the CPU at first upload; that bake is per instance
and is rebuilt when those weights change. Placement uses the same
instance commit (`setTransform`). Neither path rebinds the world's instance
array. Base-color textures are
uploaded once per unique CPU pixel pointer (`mapTexture`) and held by the shared
group. New unique geometry is **admitted** at least four uploads per frame while any unique
mesh is still pending (`nAdmitGeometry` starts at 4, matching the texture cap).
While the last frame stayed inside the time budget the budget climbs by 2, up to
32. A slow frame halves it, and it does not fall below 4. A rigid copy of
geometry already on the GPU uses that same budget. Skinned copies stay at
**one instance per create frame**. After a skinned create, `EndFrame` skips
`anariRenderFrame` and presents on the next tick so Filament does not stack
`Builder.skinning` work until presents drop to 1 Hz. A skipped present stays
present-only until one lands. Rigid geometry and texture creates present on
the same frame. Unique texture uploads track the geometry cap. While unique
geometry or copies are still streaming, the compositor **skips `Animation_Tick`**
(nodes keep the bind-pose palettes and rest rigid worlds copied at attach); pose starts on the first
frame after `Mesh_Streaming()` is false. `VIEWPORT::Mesh_Notify` (fetch thread, when
a node publishes a model) covers the first of those frames before the
renderer has counted pending unique meshes.
`SyncMeshes` matches by instance identity (owner+skin for skinned batches,
owner+`nDrawIx` for rigid). The first copy of a skeleton grows as unique
geometry uploads; further copies wait until every surface is already
resident, then create one complete instance. Draws not yet admitted stay off
the GPU until a later frame if they are still submitted. Growing a skinned
group patches that group's surface list in place (no new instance, no world
rebind). `EndFrame` ages retired ANARI objects two presented frames before
`anariRelease`. Albedo maps
larger than 1024 on a side are box-filtered down at CPU build so GPU copies
are 4-16x smaller. Mesh instance
transforms are patched each frame in `UpdateScene` by
that same identity key (one hash lookup per resident instance, not a scan of
the submit list), not by vertex pointer -- instance commit only, no world
rebind. A whole-scene rebuild (first build or `InvalidateScene`) goes
through `BuildScene`, which uses the same capped `SyncMeshes` for meshes.

## RENDERER::ANARI

Concrete ANARI backend. Constructor takes library name (e.g. `"halogen"`).
Scene retention: ANARI objects are created once via `BuildScene()` (first frame
or after `InvalidateScene()`) and kept up to date incrementally. When there is
no geometry, `BuildScene()` clears the world's `"instance"` and `"surface"`
parameters so a transition to an empty scene leaves nothing on screen. Timing
exposed via `GetLastSubmitSeconds()` / `GetLastRenderSeconds()`, and the GPU's
time for the newest frame it has finished via `GetLastGpuSeconds()` (Halogen's
`"duration"` frame property; 0 until there is one).

`Hud_Update ()`, called by `EndFrame` before the commits, puts the HUD in the
frame or takes it out. The renderer makes a `HUD::DISPLAY` the first time a HUD
is asked for and keeps it, out of the frame, while none is. The scene's own
objects are not involved.

### Keyed sync of spheres and curves

`SPHERE_DATA` and `CURVE_DATA` carry `qwKey`, their identity across frames. The
compositor derives it from the emitting node (`Node_Key`: the node's address
times eight plus a slot, so a surface's seven guide curves and a system's trail
and axis get distinct keys; each guide has a fixed slot, so the barycenter line coming
and going does not shift the others). Every frame `SyncDrawables` matches the
submitted data to entries by key: a new key creates one entry, a vanished key
retires one, a kept key is updated in place. Nothing about a change in count
or texture rebuilds the scene.

- **Textured sphere** -- the shared unit UV sphere carrying the texture as
  vertex colours, placed by its own instance (transform = radius x
  orientation + position). A move commits only the instance transform. The
  texture is equirectangular in geodetic latitude and longitude: each vertex
  takes the colour at those of the ellipsoid's normal at its point, so the
  colours are baked for a texture on a shape (its Y and Z semi-axes over its
  X, the `SPHERE_COLOR_CACHE` key), and a change of shape recreates the entry.
- **Untextured sphere** -- an ANARI `"sphere"` geometry on a direct world
  surface; a move re-commits its geometry.
- A sphere's texture pixels and its colour are sRGB-encoded and are decoded to
  linear before they reach the material, as a model's base colour is by its
  sampler.
- **Curve** -- `"curve"` geometry plus an `"unlit"` material (its colour,
  untouched by any light) on a direct world surface. It is re-tessellated only when its
  points differ from the last commit (compared field by field; `CURVE_POINT`
  has padding, so a byte compare never matches). A colour change swaps in a
  fresh material.
- A sphere whose texture, emissive flag or colour changes is recreated on its
  own.

Untextured spheres and curves are **direct world surfaces**
(the world's `"surface"` array, no instance). Halogen re-adds direct surfaces
to its scene on every world finalize and a surface whose geometry is
re-uploaded rebuilds only its own renderable, so membership changes and
re-uploads never touch other objects. The world's instance array holds the
textured spheres, boxes, panels and meshes; Halogen diffs it by identity, so
adding or dropping one instance creates or destroys only that instance's
entities.

Destructor: `ReleaseScene()` only queues an empty world. Filament drops
Renderables on `anariRenderFrame`, so teardown renders that empty frame
(`ANARI_WAIT`) and `DrainRetired()` before releasing the native surface and
device. Skipping that flush after a heavy mesh fabric leaves the HWND's
swapchain alive; the next context's `nativeSurface` on the same window comes
up blank.

### Scene Invalidation

`UpdateScene()` refreshes box, panel and mesh transforms, bone palettes, and
placed lights. When a mesh transform or a light changed, it re-seats the same
world instance / light array handle (unset then set) so the next world commit
finalizes the change. It does not notice box, panel or mesh content changes
(colors, materials) when the structure is unchanged.

The batched star field is switched off: it is compiled only when `STARFIELD`
is defined, nothing defines it, and the compositor submits no points. It is
kept for reference until stars in space return with the shader work. It is
one `"sphere"` geometry holding every impostor point, one
`"unlit"` material and one direct world surface, so thousands of points cost a
constant handful of handles. Halogen honours only a scalar radius on sphere
geometry, so the batch uses the largest submitted `fRadius`. `SyncDrawables`
creates the field when it appears and retires it when it disappears; a change
in the point count or the points themselves is a re-upload, made only when
the points differ from the last commit.
When the whole scene is swapped (e.g. `SCENE::Url()` loads a different fabric),
the renderer must rebuild from scratch instead of updating stale objects.

`RENDERER::InvalidateScene()` (virtual on the abstract base) sets a dirty flag;
the next `EndFrame()` releases and rebuilds the scene, then clears the flag.
The flag is delivered across threads: SCENE (UI thread) calls
`VIEWPORT::Scene_Invalidate()`, the compositor agent reads it via
`VIEWPORT::Scene_Invalidate_Consume()` before traversal and forwards to
`InvalidateScene()`. Learned node extents survive an invalidate; they reset only
when the viewport's `SCENE*` changes (see Control.md).

## VIEW (Free-fly Camera)

Struct declared in `include/Viewport.h`. Each VIEWPORT owns one VIEW.

```cpp
VIEWPORT::VIEW& view = pViewport->View ();
```

The camera is a free-fly model. Its state is an eye position plus a facing:

- `m_dv3Position` -- the eye offset from Root (the root node: the node the eye
  rides with, see Control.md "Camera root") in WORLD axes, metres. The eye in
  world metres is `m_dp3Root + m_dv3Position`.
- `m_qwRoot` / `m_dp3Root` -- the root node's identity key (0 = none) and its
  origin in world metres as of the last frame. The compositor keeps both
  current (see Control.md "Camera root").
- `m_dm33Frame` -- the up frame in WORLD axes: unit columns X, Y, Z (Z is up),
  set by the compositor each frame from the regions holding the eye, turning
  across the zone just inside each region's bound (see Control.md "Which way
  is up"). Identity until then.
- `m_dTheta` / `m_dPhi` -- yaw (azimuth about the up frame's +Z) and pitch
  from its XY plane. The look direction derives from these; the eye never
  derives from a pivot + distance.
- `m_dv3RootBody` (the centre of Root's body as an offset from Root, world
  axes), `m_dRootDistance` (the eye's distance from it), `m_dRootSurfaceRadius`
  (the surface's `Radius ()`, its X semi-axis) --
  fed by the compositor each frame. The hard floor stops on the surface
  ellipsoid `m_de6RootSurface` (in the surface's local frame) in `m_dm33RootSurface`
  (those axes in world), along the ray from the body centre through the eye.
  Root's body is Root when Root is a body, else the nearest body above it;
  `m_qwRootBody` is its view key.
- `m_dAltitude` -- the eye's height above the nearest star, planet or moon
  surface, or above the bounding sphere of a celestial node whose contents have
  not streamed in (never more than above Root's surface), fed by the compositor
  each frame (`View_Altitude`); it governs key travel speed and the wheel step.
  Every surface is its ellipsoid, so the sphere of its largest semi-axis does
  not count as the ground. Never negative once measured; -1 until then.
- `m_dv3LookForward` / `m_dv3LookUp` -- the final look basis in world axes, written by
  `Update()`. The compositor builds the camera from these.
- `m_dTravelSeconds` -- how long the eye travelled this frame, written by
  `Update()`: the frame's time while a key moves it, plus a tenth of a second
  per wheel notch (`NAV_TURBO_NOTCHES`, a steady spin); 0 while it is still.
  The compositor turns up only while the eye travels (see Control.md "Which
  way is up").

| Input | Action |
|-------|--------|
| Left drag | Turn the head in place (yaw/pitch), no positional change |
| Scroll wheel | Glide the eye forward/back along the ray through the pointer (the view centre while dragging), so the point under the pointer stays under it |
| W / S | Move forward / back along the facing ray |
| A / D | Strafe left / right |
| E / Q | Rise / descend along up |
| Left / Right arrows | Turn the head left / right in place |
| Up / Down arrows | Tilt the head up / down in place |
| Shift + keys | Turbo: the keys travel as fast as a steady spin of the wheel, and the arrows turn faster |

`Update()` evolves this state from one frame of input. Each wheel notch covers
`SCROLL_FRACTION` (`0.10`) of the travel altitude below (at least `SCROLL_MIN_M`,
`10` m, so the wheel can lift off a surface). Key travel is a speed of `NAV_SURFACE_CRAWL_MPS + NAV_SPEED_SLOPE * dMoveScale * altitude` metres per
second (`2.0` and `0.06615`; `dMoveScale` is the host's speed setting, 1.0 at
its default); with Shift held it is at least `NAV_TURBO_NOTCHES`
(`10`) wheel notches a second, one altitude per second whatever the move
scale. Altitude is `m_dAltitude`, the height above the
nearest body's surface or unloaded system's bounding sphere, so travel is fast in the gulfs between bodies and eases
to a crawl at any surface, whatever the eye is anchored to. A
hard floor stops the eye on the surface ellipsoid of Root's body, keeping the
step's full length as travel along the surface. Forward and right come from
yaw and pitch in the up frame; E and Q move along its +Z.
`MOUSE_SENSITIVITY` is `0.002`. The arrows turn yaw and pitch at
`KEY_TURN_RATE` (30 degrees a second), `KEY_TURN_RATE_SHIFT` (180) with
Shift; pitch stops short of straight up and down as it does for a drag.

`Frame (dm33Frame, bKeepLook)` sets the up frame. With `bKeepLook` the look keeps
pointing where it was in the world (every frame, as the up turns across a
region's zone); without it the look turns by the shortest arc that carries the
old up onto the new, as someone standing on the ground tilts with it (used
when the nearest terrestrial object changes). Yaw and pitch are re-derived in
the new frame, pitch held short of the poles. `Forward ()` is the look in world
axes.

The compositor consumes this state: the eye in world metres
(`m_dp3Root + m_dv3Position`) is the camera position, the camera and every position
are submitted relative to a submit origin near the eye (see `Control.md`), and
the facing goes to the camera as is. A
change of root re-expresses the offset against the new root, so the eye does not
move and the hand-off is invisible. The initial placement (authored pose, else a
whole-scene frame) happens once, after the primary fabric resolves
(`IsPrimaryResolved()`); thereafter the state is the user's and is never
overridden, except that inside a body the eye rides its spin and the up follows
the ground (see `Control.md` "Which way is up").

## INPUT

POD struct accumulating raw input state per viewport: mouse deltas, scroll,
the pointer's offset from the view centre (`dPointerX`/`dPointerY`, converted
from its pixel with the camera basis the compositor last published),
button state, key state. Written by the host application via `Input_Mouse()` / `Input_Key()`.
Consumed by `Input_Consume()` (resets accumulated deltas). Protected by
`m_mxInput` (std::mutex).

## UV_SPHERE

`GenerateUVSphere(nStacks, nSlices)` produces a UV_SPHERE struct with
positions, normals, texcoords, and indices for a unit sphere. Used by the
ANARI renderer for textured planet rendering. Longitude is offset by pi so the
texture's center column (u = 0.5, Greenwich in an equirectangular map) lands on
local +X, the body's prime meridian.

## Files

| File | Contents |
|------|----------|
| `Viewport.cpp` | VIEWPORT::Impl (activate/deactivate, input, framebuffer, timing) |
| `Desktop.cpp` | DESKTOP: the renderer kept between viewports |
| `Viewport.h` | Private header — RENDERER base, SPHERE_DATA, CURVE_DATA, BOX_DATA, PANEL_DATA, MESH_DATA, GLTF_RENDER_MODEL, Gltf_Render_Model_Build / Pose / Acquire / Publish / Release, CAMERA_DATA, UV_SPHERE |
| `AnariRenderer.h` | RENDERER::ANARI declaration |
| `AnariRenderer.cpp` | ANARI implementation (device, scene retention, native surface, shared mesh geometry/group, shared per-node-per-skin bone array + per-draw instance, sphere/box/curve/panel entries) |
| `GltfMesh.cpp` | glTF->renderer bridge: `Gltf_Render_Model_Build` (hierarchy flatten, unlit-only UV V-flip, same-material primitive merge, transmission skip / BLEND fallback, bind-pose constraints, rest-transform cache, GPU-skin palettes, decoded maps without factor bake, AABB-corner bounds), `Gltf_Render_Model_Pose` (workspace TRS reset, clip sample, two constraint passes, packed palettes and rigid worlds), `Gltf_Vrma_Retarget` (VRMA humanoid clip onto a dest VRM), and the URL cache |
| `UVSphere.cpp` | Unit mesh generators: GenerateUVSphere, GenerateUnitBox, GenerateUnitRing (planetary-ring annulus) |
