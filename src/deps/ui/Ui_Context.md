# UI - RmlUi (context, panels, software rasterizer)

The `ui` module wraps **RmlUi** 6.2 (a retained-mode HTML/CSS toolkit) with
**FreeType** for fonts. It owns the engine's one-time RmlUi global lifecycle and
turns RML+CSS documents into CPU pixel buffers the viewport can draw as in-scene
quads. All classes live in namespace `SNEEZE::DEP`.

Three classes:

- **UI_CONTEXT** — the per-engine manager (global lifecycle + shared services).
- **UI_PANEL** — one in-scene UI surface (one per `MAP_OBJECT_PANEL`).
- **UI_RENDER** — the software render interface (rasterizes RmlUi geometry to RGBA).

## UI_CONTEXT

One per `ENGINE`, created last among the dependency wrappers and reachable via
`ENGINE::Ui_Context()`. It brackets RmlUi's process-global state:

- `Initialize(ENGINE*)` installs the global **system interface** (`UI_SYSTEM`:
  elapsed time from a steady clock + logging routed into `ENGINE::Log`), sets the
  single shared **render interface** (`UI_RENDER`), and calls `Rml::Initialise()`.
  The destructor mirrors it: `Rml::Shutdown()`, then deletes the render interface
  last (it must outlive shutdown, which releases geometry/textures back through it).
- `Render()` — the one shared `UI_RENDER`. Every panel binds its context to this
  single, engine-lifetime interface (see "One render interface" below).

`Rml::Initialise` brings up RmlUi's FreeType-backed font engine automatically.

**Fonts are host-owned.** The engine bundles and loads no fonts. The host
application loads its faces (e.g. Inter) into RmlUi's process-global font
registry, which this engine instance shares, so panels render with the host's
fonts without the engine touching the filesystem.

## UI_PANEL

One self-contained UI surface: its own `Rml::Context` and `ElementDocument`, plus
a straight-alpha output buffer it owns. A scene may hold many; the owning
`MAP_OBJECT_PANEL` holds one.

- `Source(rml)` sets the RML+CSS document (a built-in default panel is used until
  then) and marks the canvas dirty. RmlUi defaults to `box-sizing: content-box`,
  so a percentage `width`/`height` plus padding/border is larger than that
  percentage. Documents that inset a rounded card with both must set
  `box-sizing: border-box` (and `display: block`) or the border box runs off the
  right and bottom of the canvas and those two radii are clipped square.
- `Render(ENGINE*, w, h, dDensity)` rasterizes the document into the canvas.
  `dDensity` is RmlUi's dp-to-px ratio (values below 1 are treated as 1). CSS
  `px` stays one texture pixel; CSS `dp` scales with the ratio, so a document
  written in `dp` keeps its layout when the raster is larger than the layout
  size. A change of dimensions or density marks the canvas dirty. It resolves
  the engine's `UI_CONTEXT` and shared `UI_RENDER`, creates the context lazily
  **bound to the shared `UI_RENDER`** (`Rml::CreateContext(name, dims, pUi_Render)`), then on the dirty
  path resizes the shared canvas to this panel, `Update()`s, clears, `Render()`s,
  and `Straighten()`s the result into a back buffer that is published for the
  compositor. Cheap when unchanged. Runs on a RESOURCE agent. Replaced buffers
  stay alive for a few frames after `EndFrame` so a deferred GPU read cannot
  hit freed memory.
- `Pixels()/Width()/Height()/Serial()` expose the cached **straight-alpha** RGBA8 (row-major,
  top-down) and a raster generation taken from a process-wide counter (`s_nSerialSeq`) on each
  rewrite, by both `Straighten()` and the live-stamp fast path. The counter is engine-wide rather
  than per panel so no two rasters anywhere share a generation — the renderer relies on that to
  tell a rebuilt panel's pixels from the ones it already uploaded. The destructor removes only its
  context — never the shared interface.

`Straighten()` converts `UI_RENDER`'s premultiplied-alpha canvas to straight alpha,
because the renderer's unlit **blend** material expects straight alpha. The panel
owns this UI-format knowledge so the renderer stays UI-agnostic.

Live camera textures: `LoadTexture("camera://N")` opens `ENGINE::Capture()`
(the engine shim over the portable Capture library) device N and reports a 1x1
intrinsic size so the img does not drive layout (CSS width/height size it). Each `Render` calls `UI_RENDER::LiveTexture_Update()`
so a new camera frame dirties the panel. Live frames are contain-fitted into
the CSS img box (letterbox / pillarbox) so capture aspect ratio is kept. After
the first full raster, later frames stamp camera RGB only onto pixels that raster
covered (`LiveTexture_Stamp`)
and keep the first raster's alpha so rounded corners stay transparent. See
`Capture.md`. A document may also include optional element ids (`cam-status`,
`cam-name`, `cam-model`, `cam-size`, `cam-fx`, `cam-fy`, `cam-cx`, `cam-cy`,
`cam-orientation`); when those exist, `Render` copies `Device_Intrinsics` into
them. The same pass fills `vps-status`, `vps-map`, `vps-pos`, `vps-rot`, and
`vps-conf` from `VPS` when `vps-status` is present, and that panel is held in
front of the camera. Fabrics without those ids are unchanged (`camera.json`).
`camera2.json` is the intrinsics readout. `camera3.json` adds the VPS pose.

## UI_RENDER

A CPU implementation of `Rml::RenderInterface`. It rasterizes RmlUi's 2D triangle
geometry into an RGBA8 canvas (**premultiplied alpha**, row-major, top-down),
with a top-left fill rule (no double-drawn shared edges), bilinear texture
sampling (texel-centered, clamp to edge; font atlases are coverage masks, and a
nearest tap is what made glyphs look uneven before the GPU's linear filter),
scissor clipping, and a CPU clip-mask stencil (so `overflow` plus
`border-radius` clips children to the rounded shape). Optional layer/filter/shader
hooks keep their no-op defaults, so soft-glow/blur effects are deferred to a
future GPU path. `DrawCount()/DrawTextured()` are per-pass diagnostics reset on
`Clear()`.

## One render interface (and the host split)

RmlUi keeps a **process-global render-manager registry keyed by render
interface**. The host application shares that registry: it creates its own
`Rml::Context` + its own render interface for chrome, and its teardown calls
the global `Rml::ReleaseRenderManagers()`. If the engine handed each panel its own
render interface, tearing a panel down would leave RmlUi holding a render manager
for a freed interface, and the host's `ReleaseRenderManagers()` would call into
freed memory and crash. So **every engine panel shares the one `UI_RENDER` owned
by `UI_CONTEXT`**, alive for the whole engine; panels render one at a time on the
compositor thread and reuse its canvas as scratch, copying each result out.

Ownership contract with the host:

- **Engine (Sneeze):** owns `Rml::Initialise`/`Shutdown`, the global system
  interface, and the one engine-side render interface. It loads no fonts.
- **Host application:** loads its font faces into RmlUi's process-global registry
  and creates its own context(s) and render interface for chrome; must tear those
  down before the engine shuts RmlUi down.

## How a panel reaches the screen

`MAP_OBJECT_PANEL` (scene) owns a `UI_PANEL`. The compositor rasterizes it during
traversal and flattens it to a `PANEL_DATA` (transform + pixel buffer); the ANARI
renderer draws it as an unlit, alpha-blended textured quad. Full panel rasters
run on a RESOURCE agent (`NODE::Panel_Want`) so a large set of new or dirty
panels does not stall the walk. See `Scene.md`
(`MAP_OBJECT_PANEL`), `Control.md` (compositor panel build), and `Viewport.md`
(renderer panel path).

## Files

| File | Contents |
|------|----------|
| `Ui_Context.h/.cpp` | UI_CONTEXT — RmlUi global lifecycle, system interface, fonts, shared render interface |
| `Ui_Panel.h/.cpp`   | UI_PANEL — per-panel context/document, rasterize to straight-alpha buffer |
| `Ui_Render.h/.cpp`  | UI_RENDER — software `Rml::RenderInterface` (premultiplied-alpha RGBA canvas, `camera://N` live textures) |
