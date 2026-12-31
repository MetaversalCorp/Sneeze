# HUD -- What a Tab Shows Over Its Scene

The HUD is drawn over a viewport's scene in the same frame: a second world with
a camera, lights and renderer settings of its own. It holds one 2D picture, drawn
by RmlUi, and one lit 3D object, a turning cube, lower right. What the picture
shows is made up (`HudSample.cpp`), standing in for what the browser and the
fabrics will supply. The HUD's own zoom, extent, layout and skin are real.

## HUD

Public class, `include/Hud.h`, pImpl.

The host creates one for each tab, hands it to the tab's viewport with
`VIEWPORT::Hud (HUD*)` before activating it, and keeps it until the context has
closed. It outlives the viewport, so what the user has set survives a reload, and
with a `DESKTOP` (`src/context/viewport/Viewport.md`) the renderer drawing it
carries on too. `VIEWPORT::Hud` calls `Close_All`, so after a reload or a change
of fabric the menus and windows are closed and the fields are empty. A viewport
that is given none draws none. It must be deleted before the engine.

`ENGINE::CONFIG::bHud` shows and hides it. The compositor reads the switch every
frame, so a change takes effect on the next one.

- `Zoom` -- the size of everything 2D, 0.5 to 2, on top of the display's own
  scale. The two multiplied are RmlUi's `dp` ratio. The tab's zoom is separate.
- `Extent` -- the HUD's rectangle as shares of the window's width and height, 0.2
  to 1. It is always centered. Its size in pixels is odd or even as the window's
  is, so it starts on a whole pixel.
- `Elapsed` -- seconds since the HUD was created. The cube turns by it, so it
  carries on through a reload.

### Update

The compositor calls `Update (bShow, nWidth, nHeight, fDisplayScale)` each frame.
It is the only place the HUD runs RmlUi, and it never waits for the RmlUi lock:
it asks with `ENGINE::Ui_TryLock`, and when another thread has the lock the last
picture stays and the input stays queued for the next frame.

With the lock, it does something only when input is waiting, the size or the
`dp` ratio has changed, or RmlUi has asked to be run again by now (a blinking
caret, an animation). Then it hands the input over, updates and draws the
document through `UI_DRAW` (`src/deps/ui/Ui_Context.md`), and publishes the
`UI_PICTURE` if it differs from the last. `Picture ()` returns the one published.

The context and the document are made the first time the HUD is shown. The
document is made again when `CONTENT::Key` changes: another skin, or the skin's
other layout.

`Content_Show` asks `CONTENT` for each region's markup and replaces the inside of
those whose markup has changed. An open list and a window's page keep their
scroll position. A click notes the `act` of the nearest element that has one, and
the act is done once RmlUi has finished with that input. A slider being dragged is
not replaced: its readout is written directly.

### Pointer and keys

`VIEWPORT::Input_Mouse` asks `HUD::Input_Mouse` first. It answers at once, from
the published picture, without RmlUi: true when the HUD draws something under the
pointer, inside its scissor and clip shape, or the pointer is on the cube, whose
outline in the window `HUD::DISPLAY` reports each frame through `Solid`. Then the
scene gets no motion, wheel or buttons, and `Ray_From_Pointer` gives no ray. Where
the HUD draws nothing the scene has the pointer.

A button belongs to whichever it went down on until every button is up, wherever
the pointer goes meanwhile. A press on the scene takes the focus from the HUD and
closes its menus; a window stays open.
A hidden HUD takes no pointer.

`VIEWPORT::Input_Keystroke` asks `HUD::Input_Keystroke` first. It takes a
`KEYSTROKE` (`include/Typing.h`), an editing key or text, when one of its fields
has the focus, or when it is Escape and something is open that Escape closes.
Like the mouse it is queued for the next `Update`, where `UI_TYPING`
(`src/deps/ui/Ui_Context.md`) gives it to RmlUi. The host reads the clipboard and
sends a paste as text.

- `Field ()` -- the field that has the focus and where it is in the window, for an
  on-screen keyboard or an input method. `IsKeyboard ()` is whether there is one;
  while there is, the scene must not have the keys.
- `Cursor ()` -- the mouse cursor's shape, from the document's `cursor` property,
  for as long as the HUD has the pointer.

What is typed in a field goes to `CONTENT::Type` and is kept there, never in the
markup, so replacing a region does not lose it. A field whose region is replaced
while it has the focus gets the focus back.

### Locks

`m_mxHud` guards the picture, the cube's outline, the input queue, the pointer,
zoom and extent. `CONTENT` is used only under the RmlUi lock. `m_mxHud` is
taken after the RmlUi lock or alone, never before it.

## HUD::CONTENT

Private class, `HudContent.h`. It holds what is open, chosen, and switched on, and
writes the RML. It never touches RmlUi.

- `Region ()` -- the parts of the document that are filled separately: `outline`,
  `window`, `page` (inside `window`), `index` (inside `page`), `search`, `found`
  (inside `search`), `quick`, `knob` (the drawer), `history` and `directory`
  (inside `knob`), `notices`, `profile`, `menu`, `main`, `taskbar` and `full`. One
  inside another holds what changes while the field beside it is typed in.
  `Markup (sRegion)` is what a region holds now, empty when it does not show.
- `Room (fRoomX, fRoomY)` -- the HUD's rectangle in `dp`. Under 640 across it is
  narrow: it takes the skin's narrow layout, and a window hides the main menu's
  buttons and the taskbar.
- `Act (sAct)` -- does what an element's `act` attribute says, a verb and usually an
  argument (`open:settings`). `none` is a stand-in that does nothing.
- `Slide (sId, fValue)` -- a slider's new value, named by its `slide` attribute.
- `Type (sField, sText)` / `Enter (sField)` / `Field_Text (sField)` -- what a text
  field, named by its `field` attribute, has been changed to, the Enter key in it,
  and what it holds.
- `Focus_Take (sField, bAll)` -- the field to give the focus to now, once.
- `Dismiss ()` / `IsOpen ()` -- closes whatever a click elsewhere or Escape closes,
  and whether there is anything to close.
- `Close_All ()` -- closes that, the windows, and the main menu, and forgets what
  was typed.
- `Delay ()` / `Tick ()` -- when something next changes by itself (a banner's six
  seconds are up), and making it happen.

A window is a set of pages, and a page a list of controls, both from the JSON. The
HUD arranges the pages: a list when it is narrow, tabs for up to five pages, and
tiles beyond that, unless the user has chosen one of the three.

Search is a magnifying-glass button until it is clicked. Then it is a bar to type
in, or in a narrow HUD a field in its panel, and the panel shows the fabrics to
ask, matching history while something is being typed, and after Enter the results,
grouped by fabric. The X beside this field, and beside the address box, empties it
when it holds something and closes it when it does not.

The taskbar is a nub or a column, as the user chooses. It becomes a nub by itself
where fewer than three icons fit, and waits for the main menu to close where not
even the nub fits beside its buttons. Icons that do not fit are behind a last one.

RmlUi does not draw text placed directly in a flex container, so such text gets an
element of its own.

## HUD::SKIN

Private class, `HudSkin.h`. How the HUD looks and where its items go, read from
JSON (`"sKind": "hud-skin"`, `"nVersion": 1`). A skin is merged over the default one
("Midnight", `HudSkin_Stock.cpp`, which gives everything), so it needs to hold only
what it changes. "Daylight", beside it, is an example.

- `Value` -- named values, used anywhere below as `$name`.
- `Element` -- each kind of element's look: `rgbBack`, `rgbText`, `rgbBorder`
  (`RRGGBB` or `RRGGBBAA`), `nBorder`, `nRadius`, `nPadding`, `nWidth`, `nHeight`,
  `nText`, `nSpacing`, `nWeight`, `fOpacity` and `sFont`, and the same again under
  `Hover`, `Press`, `Focus`, `On` and `Disabled`.
- `Layout` -- `nMargin`, `nGap`, and for `Wide` and `Narrow` where each item goes: an
  edge (`sEdge`), a percentage along it (`fAlong`), and its order among those at the
  same place (`nOrder`).
- `Icon` -- each icon's character in the icon font, in hex.

Every value is checked before it becomes a style. One that is wrong is ignored,
with a warning, which the HUD logs.

## HUD::DISPLAY

Private class, `HudDisplay.h`. It is the HUD as one renderer draws it: the ANARI
objects, made on that renderer's device. `RENDERER::ANARI` makes it the first
time it is asked for a HUD, on the compositor thread, and deletes it with itself.

- `Update (nWidth, nHeight)` -- each frame the HUD is shown: takes up a new
  picture, places the panel for the frame's size, turns the cube, and reports the
  cube's outline to the HUD.
- `Attach (pFrame)` / `Detach (pFrame)` -- put the HUD in an ANARI frame or take
  it out, through Halogen's `overlay.world`, `overlay.camera` and
  `overlay.renderer` frame parameters. The caller commits the frame.
- `Empty ()` -- takes everything out of the HUD's world. A renderer closing down
  detaches, empties, renders its flush frames, and then deletes the display, so
  Filament has let go of the objects before they are released.

### Space

HUD space is right-handed, in metres, with the eye at the origin: +X forward,
+Y left, +Z up. The camera never moves. Its field of view is a fixed 40 degrees
top to bottom, whatever the tab's zoom. The picture's panel is 4 m in front of
it, sized so that a pixel of the picture is a pixel of the frame. The cube is 2 m
in front, so it covers the panel where they meet, and keeps to the corner of the
HUD's rectangle.

### The picture

The panel's material shows a `"canvas"` sampler, a texture Halogen draws the
picture's triangles into on the GPU (`Canvas.cpp`, extension
`HALOGEN_SAMPLER_CANVAS`), with 4x MSAA and clip shapes in the stencil. It is
redrawn only when a new picture arrives. The canvas blends as a browser does, on
the sRGB values, and the material undoes the encoding, so an opaque color reaches
the screen exactly as the document has it.

Each `UI_IMAGE` (a font's glyphs) becomes one image sampler, kept as long as
pictures use it. A picture of a new size gets a new panel, with a canvas and a
material of its own, because Halogen cannot change either while something in a
world is drawn with it. The old one is released `RETIRE_FRAMES` frames later.

### How the frame draws it

Halogen (`Frame.cpp`, extension `HALOGEN_FRAME_OVERLAY`) renders the HUD as a
second Filament view, translucent, over the scene's:

- No shadows, bloom or dithering; 4x MSAA.
- Its own color grading, a linear tone mapper. The scene's ACES tone mapping does
  not touch it.
- Its own ambient light, from its own renderer object.

A device that does not advertise both extensions draws the scene alone. A frame
that has an overlay and no scene is valid too: it draws the HUD on transparent
pixels, premultiplied, so the HUD can be drawn into an image by itself.

## Files

| File | Contents |
|------|----------|
| `include/Hud.h` | `HUD` |
| `Hud.cpp` | `HUD`: the document, input, zoom and extent, and publishing the picture |
| `HudContent.h`, `HudContent.cpp` | `HUD::CONTENT`: what is open, and the RML of every element |
| `HudSample.cpp` | The made-up content, as JSON |
| `HudSkin.h`, `HudSkin.cpp` | `HUD::SKIN`: reading and checking a skin, and its styles and layout |
| `HudSkin_Stock.cpp` | The built-in skins, as JSON |
| `HudDisplay.h` | `HUD::DISPLAY` declaration |
| `HudDisplay.cpp` | `HUD::DISPLAY`: the ANARI objects, the picture, placement, and the frame parameters |
