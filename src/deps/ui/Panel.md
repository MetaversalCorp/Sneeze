# Panel briefing

How to author an in-scene panel. A panel is an RmlUi document drawn on a quad in the world. The document is the RML+CSS source. Size, raster, and facing are fields on the node.

Leave a field out to keep its default.

## Declare the node

The type is `"panel"`. Without a `twObjectIx` the container gives the node the next free index.

```json
{
   "sType": "panel",
   "wsName": "Panel",
   "dp3Position": [0, 0, 1.5],
   "dq4Rotation": [0, 0, 0, 1],
   "dd3Scale": [1, 1, 1],
   "dd3Bound": [0, 1.6, 0.9],
   "nWidth": 0,
   "nHeight": 0,
   "bDensity": 1,
   "sBillboard": "world",
   "sFilter": "mipmap"
}
```

`dd3Bound` y and z must both be greater than 0 or the panel is not drawn. `x` is the thickness and may be 0.

The RML source is separate from these fields. A fabric passes it through the panel module (`Data.sPanel` for `panel.wasm`) or through `Node_Panel`. If no source is set, the engine uses its built-in document.

## Shape

A panel follows the bounds rule, like every terrestrial and physical object. World frame is right-handed and Z-up, and `dq4Rotation` is a quaternion; `[0, 0, 0, 1]` is identity.

- The front faces local +X. An unrotated panel is read from its +X side, so a camera with identity rotation (looking along +X) sees its back.
- Its right is local +Y and its up local +Z.
- It is `dd3Bound` y wide and z tall. The quad lies in the plane X = 0.
- It stands on its origin: `dp3Position` is the middle of its bottom edge, so the panel rises from there.

Panels count toward the scene's size, like any bounded node.

## Fields

| Field | Values | Default |
|---|---|---|
| `nWidth`, `nHeight` | CSS pixels, or `0` for automatic | Aspect-correct canvas, 512 px tall |
| `bDensity` | `0` or `1` = 1x; `2`, `3`, or `4` = that many times the pixels | 1x |
| `sBillboard` | `"world"` upright, `"camera"` faces the eye, `"off"` | Upright |
| `sFilter` | `"mipmap"` linear with mipmaps, `"nearest"`, `"linear"` without mipmaps | Linear with mipmaps |

## Size

A panel has a real size in metres:

```
width  = dd3Bound y * accumulated scale Y
height = dd3Bound z * accumulated scale Z
```

Accumulated scale is this node's `dd3Scale` composed with its ancestors. Scale defaults to `[1, 1, 1]`, so the panel is `dd3Bound` metres until you change scale. A parent scaled by 2 doubles the panel. A 1.6 m panel is large in a room and tiny across a planetary scene.

Example: a 3.2 m by 0.9 m sign.

```json
"dd3Scale": [1, 2, 1], "dd3Bound": [0, 1.6, 0.9]
```

## Texture size

`nWidth` and `nHeight` are the layout size in CSS pixels.

- Both `0`. Height is 512. Width is `512 * aspect`, so texels stay square on the quad.
- Only `nHeight` set. Width follows the aspect.
- Only `nWidth` set. Height follows the aspect.
- Both set. Those exact dimensions. If they do not match the quad, the image stretches.

Aspect is the panel's width over its height, `(y * scaleY) / (z * scaleZ)`, so a non-uniform scale makes a wider or taller canvas.

Each axis is capped at 4096. `bDensity` is lowered until width and height times density also fit in 4096.

## Sharp text

Two things are already done for every panel. The canvas matches the quad, and glyph atlases are sampled bilinearly. You do not set either of those.

What you do control is how many texels a glyph gets.

- A `px` length is one texture pixel. Raising `bDensity` on a `px` document makes the canvas larger and the type a smaller fraction of it.
- A `dp` length is that many pixels times `bDensity`. The layout stays the same and the glyphs gain texels.

Use `dp` plus `bDensity` when the document should keep its layout and look sharper:

```css
.title { font-size: 26dp; }
.body  { font-size: 16dp; }
```

```json
"nHeight": 720, "bDensity": 2
```

That raster is 720 CSS px tall, times 2, so 1440 texture pixels tall. A `26dp` title is 52 texture pixels.

Stay in `px` only if you scale the font with the canvas. A 26px font on a 512-tall canvas is the same fraction of the panel as a 52px font on a 1024-tall canvas, with twice the texels:

```json
"nHeight": 1024, "bDensity": 1
```

```css
.title { font-size: 52px; }
```

## Texture filtering

`sFilter` chooses how the GPU samples the panel texture when the quad is drawn at a different size than the raster.

- `"mipmap"` (default). Linear filtering across a mip chain. When the panel is smaller on screen than its raster, a lower mip is used, so glyphs stay whole and steady while the panel moves. Labels and distant panels need this.
- `"nearest"`. Each screen pixel takes one texel. Texel-exact up close, blocky when enlarged, and aliased when small.
- `"linear"`. Linear filtering on the full-size texture only. Slightly crisper when the panel is drawn at about one texel per screen pixel. Smaller than that, strokes break up and swim as the panel moves.

Changing `sFilter` on a live node rebuilds the panel's texture. Filtering without mipmaps relies on a Halogen extension. Other ANARI devices keep mipmaps for `"linear"`.

Percentage width and height plus padding need `box-sizing: border-box` and `display: block`, or the card runs off the canvas and the corners clip square.

## Facing

`"sBillboard": "world"`. The panel stays upright: its up is held along the current up, the same up the camera uses, and it turns only about that up until its front faces the eye. Seen from above or below it tilts away from the eye rather than toward it. With the eye straight above or below, it faces against the camera's level look. This suits a sign or a label that should read like a standing object, and stays steady as the head turns.

`"sBillboard": "camera"`. The panel turns about its origin until the normal from its centre meets the eye, and its up matches the camera's screen up, including camera pitch and roll. Because it turns about the middle of its bottom edge, a panel placed above an object never swings down over it.

`"sBillboard": "off"`. The node's `dq4Rotation` is used. The panel can be mounted on a wall. It can be seen edge-on. The renderer draws both sides.

Position follows the node in every mode.

## Recipes

Label over an object, camera-aligned, sharper type. Fonts in `dp`.

```json
{ "sType": "panel", "dd3Bound": [0, 1.6, 0.9], "nHeight": 720, "bDensity": 2, "sBillboard": "camera" }
```

Wall plate, 1.6 m by 0.9 m, its bottom edge 1.2 m up. Identity rotation faces local +X with +Z up; set `dq4Rotation` to aim the plate.

```json
{ "sType": "panel", "dp3Position": [4, 0, 1.2], "dq4Rotation": [0, 0, 0, 1], "dd3Bound": [0, 1.6, 0.9], "nWidth": 1600, "nHeight": 900, "bDensity": 2, "sBillboard": "off" }
```

`1600` by `900` matches the 1.6:0.9 bound, so the texture is not stretched. `bDensity: 2` with `dp` fonts doubles the texels inside that layout.

## WASM

A guest that zero-fills the node and only sets `Bound` gets the defaults: upright billboard, 1x, linear filtering with mipmaps, aspect-correct 512-tall raster. `panel.wasm` does that (`Bound` 0 by 1.6 by 1.0) and loads the document from `Data.sPanel`.

To override from a guest, write the same `Properties` bytes the panel fields fill (`PANEL_PROPERTIES` in `RmcObject.h`; byte 4 is reserved and ignored). The RML string is still passed separately; it does not fit in the node.
