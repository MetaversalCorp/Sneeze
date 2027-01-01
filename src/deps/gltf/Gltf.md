# glTF — Model Loading (fastgltf wrapper)

The `gltf` module is the engine's dependency wrapper around
[fastgltf](https://github.com/spnda/fastgltf). It parses a glTF or GLB blob held
in memory into a renderer-agnostic CPU model (`GLTF_MODEL`). It is a pure loader:
it does not touch ANARI, Filament, or any renderer type — per Jonathan Hale's
guidance, glTF loading belongs in the engine framework (Sneeze), not in the
rendering-engine abstraction (ANARI). The renderer-ready flattening of a
`GLTF_MODEL` into draw calls lives one layer up, in `viewport/GltfMesh.cpp` (see
`Viewport.md`).

All source lives in `src/deps/gltf/`. Public to the rest of Sneeze via
`gltf/Gltf.h`; everything is in namespace `SNEEZE::DEP`.

## GLTF

```cpp
DEP::GLTF_MODEL model;
std::string     sError;

if (DEP::GLTF::Load (pData, nLen, model, sError))
{
   // model is a faithful CPU image of the asset's default scene
}
```

`GLTF::Load(pData, nLen, model, sError, pExternal)` is a **static** parse entry
point — it takes a byte buffer (binary GLB, VRM 1.0 `.vrm`, or glTF JSON) and
fills `model`. On failure it leaves `model` empty, sets `sError`, and returns
false.

A glTF may name its buffers (`.bin`) and images by URI instead of embedding
them. The loader does no I/O: `GLTF::External_List(pData, nLen, aExternal,
sError)` returns each external file once (`GLTF_EXTERNAL::sUri`, percent-decoded,
and whether it is a buffer or an image; an image no texture uses is left out),
the caller reads them, and `Load` takes their bytes in `pExternal` (a
`GLTF_EXTERNAL_MAP`, `sUri` to a `const std::vector<uint8_t>*`). A buffer that
is missing, or shorter than the glTF declares, fails the load; a missing image
leaves its texture empty. Without `pExternal`, a glTF with an external buffer
fails with an error naming it. The resource manager is the caller that reads
them (see `Resource.md`, "External files"), through the node's own cache.
fastgltf auto-detects the container from the bytes. A VRM 1.0 file is a GLB
with extra `VRMC_*` extensions (humanoid, MToon, spring bones). Those names
are often listed in `extensionsRequired`; fastgltf does not implement them and
would otherwise reject the file. `Load` drops only the VRM/VRMC names from
`extensionsRequired` so the ordinary glTF mesh, skin, and **embedded** images
still parse. The instance methods (`GLTF(ENGINE*)`, `Initialize()`)
exist for symmetry with the other dependency wrappers; parsing itself needs no
engine state.

`Load` reads only the **default scene**, flattens the mesh/material/texture
tables it references, records skins (`JOINTS_0` / `WEIGHTS_0` plus inverse-bind
matrices, including when those attributes are Draco-compressed), records
glTF `animations` as node TRS clips (`GLTF_CHANNEL` translation / rotation /
scale; LINEAR, STEP, and CUBICSPLINE; morph-weight channels are skipped), and
records the scene's root node indices. `Load`'s `nScene` selects which
scene (below 0 means the asset's default scene, and an index past the scenes
fails the load). Every scene is kept in `aScene`, and its cameras are kept in
`aCamera` with the node that carries one (`nCamera`); a camera is not applied
to the view. Each `GLTF_NODE` keeps authored rest TRS
(`dp3Translation`, `dq4Rotation` xyzw, `dd3Scale`) alongside the composed local
`transform`. Geometry is converted to flat, renderer-ready
streams. Triangles, triangle strips and fans (the last two become a triangle
list, winding kept) and the three line modes are mapped; points are skipped.
A mesh's morph targets are stored as deltas, including when every weight is
zero, so a later face change can still move them. `extras.targetNames` is
kept on the mesh and on each primitive. They are applied on the GPU when the
device advertises `HALOGEN_GEOMETRY_MORPHING`, at the node's weights when it
has any and at the mesh's default weights otherwise. `Morph_Bake` still
applies position, normal, tangent xyz, texcoord and color on the CPU for a
device without that extension. A primitive that still has targets is not
merged with another. Morph weight animation is not loaded. A triangle
primitive with no `NORMAL` gets flat normals, as glTF requires, generated at
load (which splits its vertices and its morph deltas per triangle). Tangents
are not generated.
Image bytes are kept **encoded** (the renderer
decodes albedo, emissive, metallic-roughness, normal, and occlusion maps to RGBA8 via `SNEEZE::IMAGE::Decode` (maps larger
than 1024 on a side are then box-filtered down), so the loader
pulls in no image codec). Skinned primitives keep 4 joint indices and 4
weights per vertex. The loader does not pose: `Gltf_Render_Model_Build` packs
bind-pose bone palettes, concatenates same-material primitives within each
mesh and skinned same-material primitives across meshes, and leaves rest-pose
vertices in place.
`Gltf_Render_Model_Pose` samples a clip into a caller-owned node workspace (and
re-applies `VRMC_node_constraint` in two passes against the model's `aRest`)
into live palettes and, when asked, per-draw rigid worlds. Halogen GPU skinning
(`HALOGEN_GEOMETRY_SKINNING`) applies palettes per instance. Rigid TRS clips
(no skins) pose the same way: the shared `aMesh` rest transforms stay, and the
caller keeps posed worlds. `VRMC_vrm` / `VRMC_vrm_animation` / VRM 0 `humanoid`
bone maps fill `GLTF_MODEL::aHumanoid`. A separate `.vrma` is loaded as its
own `GLTF_MODEL`; `Gltf_Vrma_Retarget` copies clip 0 onto the destination
humanoid (spec rest-pose rotation sandwich, hips translation scaled by rest
hips height). Expressions and lookAt are not applied.

Extensions enabled on the parser so REQUIRED files are not rejected:
`KHR_mesh_quantization`, `KHR_materials_emissive_strength`,
`KHR_materials_clearcoat`, `KHR_materials_transmission`,
`KHR_texture_transform`, `KHR_materials_unlit`,
`KHR_texture_basisu`, `EXT_texture_webp`, `EXT_meshopt_compression`, and
`KHR_draco_mesh_compression`, and `KHR_accessor_float64` (with the parser's
`AllowDouble` option), so DOUBLE accessors load and narrow to float.
`KHR_node_visibility` is read from the JSON (fastgltf 0.9.0 does not know it)
into `GLTF_NODE::bVisible`; it is removed from `extensionsRequired` like the
VRM names, and a hidden node hides its whole subtree in
`Gltf_Render_Model_Build`.

glTF 2.1 files load. A GLB version 2 is handed to fastgltf unchanged. A GLB
version 3 (64-bit lengths, 8-byte chunk alignment, a chunk encoding that must
be 0) is checked and repacked to version 2 when it is one JSON chunk plus at
most one BIN chunk and every chunk fits in 32 bits; a larger file, a second
BIN chunk, a non-plain encoding, or any other chunk type fails. The JSON chunk
does not have to be first in version 3. In version 2 it does. `minVersion`
above 2.1 fails the load. `minVersion` 2.1 is rewritten to 2.0 for the
fastgltf call only. `asset.version` 2.1 is left as written.

`files` and `externalAssets` are read from the JSON. A node `externalAsset`
is an index into `externalAssets`, and that entry's `file` must be
`model/gltf+json` or `model/gltf-binary`. A `bufferView` file is packaged:
`File_Slice` returns a pointer into the GLB or into the supplied external
buffer, and the render build instances that child (one built model, shared
vertex pointers, the node's transform on each instance). A uri file is not
fetched with the parent's buffers. The compositor asks for it, and only once
its bounding sphere is at least a pixel on screen when the node has one.
More than 256 external assets fails the load. A packaged child's own URIs
must match an alias on its file; a miss fails the parent. An alias to a uri
file is fetched like a buffer. Nesting stops at 8. A URL that repeats in the
chain is not asked for again. Child animation clips are not played.

A node's `boundingVolume` (box, sphere, capsule, or cylinder) is reduced to
one sphere in the node's local space and stored on `GLTF_NODE`. A plane, a
mesh shape, or an unknown type leaves the node without a volume, so the
guess used before a model has a measured bound is unchanged. The sphere is
only the pre-load size test. Once a mesh is in memory, drawing and the far
plane use the mesh bounds.

`node.visible` and `KHR_node_visibility` both set `GLTF_NODE::bVisible`. A
hidden node hides its subtree. Indexed attributes may start at any set
number and skip numbers: the two texcoord slots take `TEXCOORD_0` and
`TEXCOORD_1` when present, else the next unused higher sets (slot 1 first); the
color stream takes the lowest `COLOR_n`. Morph target deltas still read sets 0
and 1 of `TEXCOORD` and `COLOR_0` only. `uid` values and `thumbnails` are
ignored. Multiple scenes still work: `Load` draws the default scene (or
`nScene`). HALF_FLOAT, INT64 and UINT64 accessors, `buffer.chunk`, and more
than one BIN chunk in a version 3 file are not supported. VRM 1.0 (`VRMC_vrm`, `VRMC_materials_mtoon`,
`VRMC_springBone`, `VRMC_node_constraint`, ...) is accepted by stripping those
names from `extensionsRequired`. After the ordinary glTF tables are mapped,
`Load` re-reads the JSON for VRM extras: `VRMC_materials_mtoon` marks a
dielectric (`dMetallic` 0, `dRoughness` 1, `bUnlit` false) and copies
`shadeColorFactor` into `shadeColor`; `KHR_materials_unlit` without MToon
sets `bUnlit`. UniVRM stamps both extensions on MToon materials -- MToon
wins, so the renderer lights them instead of emitting raw albedo. `eAlpha`
comes from glTF `alphaMode` / `alphaCutoff`. `bDoubleSided` comes from glTF
`doubleSided` (default false). When those stay OPAQUE, MToon
`transparentWithZWrite` and VRM 0 `materialProperties.floatProperties._BlendMode`
(1 = cutout / MASK, 2+ = BLEND) fill in. `VRMC_node_constraint`
on nodes fills `GLTF_MODEL::aConstraint`. Constraint
evaluation (aim at bind, rotation/roll as rest-delta) happens in
`Gltf_Render_Model_Build`, not here. Meshopt-compressed buffer views are decoded with
the decode units vendored at `src/deps/meshoptimizer` (`allocator` /
`vertexcodec` / `indexcodec` / `vertexfilter`) before accessors are read.
Draco-compressed primitives (`KHR_draco_mesh_compression`) are decoded with
the decode units vendored at `src/deps/draco` into the same float
position/normal/texcoord and uint32 index streams. Basisu/webp textures parse but stay encoded; stbi cannot decode
KTX2/WebP, so those albedos remain empty until a later decode path exists.

Each `GLTF_PRIMITIVE` carries a model-space position AABB (`aBoundMin` /
`aBoundMax`, `bBound`) computed while filling positions, so the renderer
bridge can bound the model from 8 corners instead of walking every vertex.

## Data Model

A `GLTF_MODEL` is a faithful CPU image of the loaded asset's default scene:

| Type | Contents |
|------|----------|
| `GLTF_MODEL` | The whole asset: `aMesh`, `aMaterial`, `aTexture`, `aNode`, `aSkin`, `aAnimation`, `aRoot` (root node indices of the default scene), `aConstraint` (`VRMC_node_constraint` records), and `aHumanoid` (`VRMC_vrm` / `VRMC_vrm_animation` bone name to node). |
| `GLTF_NODE` | One hierarchy node: authored rest TRS (`dp3Translation`, `dq4Rotation` xyzw, `dd3Scale`), local column-major `transform` (an Eclips3 `DMATRIX44`, translation in `adElement[12..14]`), `nMesh` index (-1 = none), `nSkin` index (-1 = none), and `aChild` indices. Children compose under the parent transform. |
| `GLTF_SKIN` | Joint node indices (`aJoint`), matching inverse-bind matrices (`aInverseBind`, identity when the accessor is omitted), and optional `nSkeleton` root (-1 = none). |
| `GLTF_ANIMATION` | One clip: `sName`, `dDuration` (last sampler input time), and `aChannel`. |
| `GLTF_CHANNEL` | One node TRS track: `nNode`, `ePath` (`kTRANSLATION` / `kROTATION` / `kSCALE`), `eInterp` (`kLINEAR` / `kSTEP` / `kCUBIC`), `aTime`, and `aValue` (3 floats/key for T/S, 4 for R; cubic stores 3x that per key). |
| `GLTF_MESH` | A list of `GLTF_PRIMITIVE` surfaces. |
| `GLTF_PRIMITIVE` | One triangle or line surface: flat `aPosition` (xyz), optional `aNormal` (xyz) / `aTexCoord` (TEXCOORD_0, else the lowest higher set) / `aTexCoord1` (TEXCOORD_1, else the next higher set) / `aTangent` (xyzw) / `aColor` (lowest COLOR_n, rgba), `aIndex` (uint32), `eTopology` (`kTRIANGLES` or `kLINES`), optional `aJoint` / `aWeight` (4 influences per vertex from `JOINTS_0` / `WEIGHTS_0`), `nMaterial` index (-1 = none), and a model-space AABB (`aBoundMin`/`aBoundMax`, `bBound`). Normals/texcoords/color/joints may be empty when the source omits them. glTF `LINES` stays a line list. `LINE_STRIP` and `LINE_LOOP` are expanded to the same list (`LINE_LOOP` adds the edge back to the first vertex). Triangle strips and fans load as triangle lists. Points, and Draco-compressed lines, strips and fans, are not loaded. Lines are not skinned. |
| `GLTF_UVX` | Per-slot UV: `nTexCoord` (0 or 1) plus `KHR_texture_transform` `dOffset` / `dRotation` / `dScale` (identity when the extension is absent). |
| `GLTF_MATERIAL` | Metallic-roughness PBR: `baseColor[4]`, `dMetallic`, `dRoughness`, `emissive[3]` (`emissiveFactor` times `KHR_materials_emissive_strength`), `shadeColor[3]` (MToon), texture indices `nBaseColorTexture` / `nEmissiveTexture` / `nMetallicRoughnessTexture` / `nNormalTexture` / `nOcclusionTexture` (-1 = none), `dNormalScale` / `dOcclusionStrength`, `dTransmission` (`KHR_materials_transmission` `transmissionFactor`, 0 when absent), per-slot `GLTF_UVX` (`nTexCoord` plus `KHR_texture_transform` offset/rotation/scale), `bUnlit` (`KHR_materials_unlit` without MToon), `bDoubleSided` (glTF `doubleSided`), `eAlpha` (`kOPAQUE` / `kMASK` / `kBLEND` from glTF `alphaMode`), and `dAlphaCutoff` (MASK only, glTF default 0.5). |
| `GLTF_CONSTRAINT` | One `VRMC_node_constraint`: destination `nNode`, `nSource`, `eKind` (`kROTATION` / `kAIM` / `kROLL`), `nAxis` (aim: 0=+X .. 5=-Z; roll: 0=X, 1=Y, 2=Z), and `dWeight`. |
| `GLTF_HUMANOID` | One humanoid bone: `sName` (`hips`, `leftUpperArm`, ...) and `nNode` index into `aNode`. |
| `GLTF_TEXTURE` | Raw encoded image bytes (`aEncoded`, e.g. PNG/JPEG) exactly as embedded in the asset -- not decoded -- plus `eWrapS` / `eWrapT` (`kREPEAT` / `kCLAMP` / `kMIRROR`) and `eMag` / `eMin` (`kNEAREST` / `kLINEAR`) from the glTF sampler. A texture with no sampler keeps REPEAT and LINEAR, the glTF defaults. Mipmap min-filters collapse to LINEAR (Halogen generates mips for linear). |

## Files

| File | Contents |
|------|----------|
| `Gltf.h` | `DEP::GLTF` loader + the `GLTF_MODEL` / `GLTF_NODE` / `GLTF_SKIN` / `GLTF_ANIMATION` / `GLTF_CHANNEL` / `GLTF_MESH` / `GLTF_PRIMITIVE` / `GLTF_UVX` / `GLTF_MATERIAL` / `GLTF_CONSTRAINT` / `GLTF_HUMANOID` / `GLTF_TEXTURE` CPU model structs |
| `Gltf.cpp` | `GLTF::Load` -- fastgltf parse (meshopt + Draco decode), external buffer/image fill, default-scene traversal, stream/material/texture/skin/animation extraction, strips/fans, morph default weights, flat normals, VRM extras (`bUnlit`, `eAlpha`, `aConstraint`, `aHumanoid`); `GLTF::External_List` |
| `../meshoptimizer/` | Decode-only meshoptimizer units compiled into Sneeze (CI does not have Filament's clone) |
| `../draco/` | Decode-only Draco units compiled into Sneeze; features header stays in `draco_config/` |