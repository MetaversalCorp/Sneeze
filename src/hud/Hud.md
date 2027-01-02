# HUD -- What a Tab Shows Over Its Scene

The HUD is drawn over a viewport's scene in the same frame: a second world with
a camera, lights and renderer settings of its own. It holds one 2D picture, drawn
by RmlUi: the drawer, the main menu, the quick menu, search, and the windows they
open. The host supplies what is in the windows and the drawer and is told what the
user does there ("The host's content").

Search results come from the fabrics the user is in, and so does part of the quick
menu, with windows of its own. What else fabrics will supply
one day (notices, the taskbar, and one lit 3D object, a turning cube, lower right)
is made up, in `HudSample.cpp`. It shows only while `HUD_CHOICE::bSample` is on.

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
frame, so a change takes effect on the next one. While it is off, a window or the
drawer that the host opens (`Window_Open`, `Address_Open`) is shown by itself
until it is closed, so the user can always get back to the switch. `Menu_Toggle`,
for a key of the host's, does what the menu button does, and nothing while the HUD
is off.

What the user has chosen for the HUD is `ENGINE::CONFIG::Hud`, a `HUD_CHOICE`, so
it is saved and is the same in every tab.

- `Zoom` -- the size of everything 2D, 0.5 to 2, on top of the display's own
  scale. The two multiplied are RmlUi's `dp` ratio. The tab's zoom is separate.
- `Extent` -- the HUD's rectangle as shares of the window's width and height, 0.2
  to 1. It is always centered. Its size in pixels is odd or even as the window's
  is, so it starts on a whole pixel.
- `Elapsed` -- seconds since the HUD was created. The cube turns by it, so it
  carries on through a reload.

Zoom and extent are kept in range when they are read, whatever was saved.

### The host's content

`Content (sName, jContent)` gives the HUD one piece of what it shows. It can be
called on any thread and is taken up by the next `Update`. An image is named by its
pathname.

| Name | What it holds | Given again |
|------|---------------|-------------|
| `window.<name>` | A window: see "Controls" | Replaces it |
| `value` | What controls show, by the control's `sId` | Added to what is there |
| `drawer` | The parts below | The parts given are replaced |
| `time` | The quick menu's clocks, an array of `{ sLabel, Item }`, each item `{ sText, sZone }`. One clock is shown at a time, and the labels, shown when there is more than one, choose which | Replaces them |
| `search` | What the search box shows. The compositor gives it, not the host: see "Search" in `Scene.md` | Replaces it |
| `copresence` | What a fabric has put in the quick menu, `{ sOwner, sStatus, Control, Window, Value }`, or an empty object for none. `sOwner` is the fabric's name, shown above its controls with a dot for `sStatus`: red for `closed`, yellow for `opening`, and green for `open`. The compositor gives this too: see "Co-presence" in `Scene.md` | Replaces it, its windows and values included |

The drawer's parts:

- `Primary` -- the fabric the tab is on: `sUrl`, `sName`, `sCompany`, `sImage` (its
  icon), `sImage_Logo` (its logo, of any shape, shown in place of the icon and the
  name), `rgbColor` (behind the first letter of the name, where there is no image),
  `bVerified`, and `bSet`, whether it can have overlays of its own, which it
  can once it has loaded.
- `History` -- where the user has been, newest first: `sUrl`, `sName`, `sImage`,
  `rgbColor`.
- `Overlay` -- the overlays offered here, in order: the same, with `sCompany`,
  `bOn`, `bGlobal`, `bChanged` (it is no longer what the user approved, and
  `sCompany_New` is whose it is now), and `sNote`.
- `Directory` and `sDirectory` -- the overlays to choose from when adding one, and
  a line to show when there is no list.
- `Found` -- the overlay a pasted URL turned out to be, with `bGlobal` for what to
  offer first, or `sError`.

What the user does comes back as an `EVENT`, a name and a value. `IHUD::OnHudEvent`
says there is something to take; it is called on the compositor thread, so the host
only wakes its own thread there, and calls `Event_Take` until it is false. A slider
being dragged is one event, holding its last value, until it is taken.

| Event | Value |
|-------|-------|
| a control's `sId`, or a `host:` button's id | its new value, or null |
| `go` | what was typed or chosen in the URL box |
| `reload` | |
| `forget` | the URL to remove from the history |
| `details` | the URL of the fabric whose details are wanted, empty for the tab's own |
| `window` | the window now open, or empty |
| `quick` | whether the quick menu is open, so its times need to be kept current |
| `overlay.toggle`, `.remove`, `.trust`, `.find` | a URL |
| `overlay.add`, `.global` | `{ sUrl, bGlobal }` |
| `overlay.order` | every URL, in the new order |
| `overlay.list` | the directory is wanted |

What is for a fabric never reaches the host: what the user does in the search box,
and with a control of a fabric's, whose events are named `guest.`. The compositor
takes those with `Scene_Take`:

| Event | Value |
|-------|-------|
| `search.ask` | `{ sText, bEnter }`, as it is typed and at Enter |
| `search.open` | whether the box is open |
| `search.pick` | `{ sFabric }`, the fabric to pick or unpick |
| `search.act` | `{ sFabric, sId, sData }`, an action chosen on a result |
| `guest.<twFabricIx>.<sId>` | the control's new value, or null for a button |
| `guest.<twFabricIx>.<window>` | whether that window is open, as it opens and as it closes, whatever closes it |

A control whose `sId` starts with `hud.` is the HUD's own setting. The HUD reads and
saves it itself (`ENGINE::CONFIG::Hud`), and the host hears nothing: `hud.zoom`,
`hud.width`, `hud.height`, `hud.taskbar`, `hud.dialog`, `hud.show.search`, `.quick`,
`.knob`, `.taskbar` and `.notices`, and `hud.sample`.

Three values belong to the quick menu, which reports a change to them like any
control's: `compass`, `sound.mute` and `sound.deaf`. The mute and speaker buttons
are there only once the host has given `sound.mute`, so a host with no sound shows
neither, and a clock stands in for the mute button. While no fabric has given
`copresence` nobody would hear the microphone, so the mute button is gray, shows it
muted, and does nothing. The host carries them
out; the HUD only shows what it says.

### Controls

Every menu and window is made of controls, and they are the same ones whoever it
belongs to: the host's windows, the taskbar's menus, and what a fabric puts in the
quick menu and opens from there. A list of them is called `Control`.

A window is `{ sTitle, sOwner, Page, Foot }`. `sOwner` is whose it is, shown beside
the title. `Page` is an array of `{ sIcon, sTitle, sNote, sGroup, Control }`. `Foot`,
if there is one, is a button under the pages, `{ sLabel, sIcon, sAct }`.

A control is `{ sKind, sId, sLabel, ... }`. `Value` is what it starts at:

| `sKind` | Its own keys |
|---------|--------------|
| `slider` | `fMin`, `fMax`, `fStep`, `nDecimal`, `sUnit`, `fShow` (what the number shown is multiplied by), `bLog`, `Stop` (`[ { fValue, sLabel } ]`, the only values it takes), `sLess` and `sMore` |
| `switch` | `bDisabled` |
| `number` | The same as a slider's, as a number to type: what is typed is as shown, rounded to `fStep` and kept within `fMin` and `fMax`. It can share a slider's `sId`, and so its value |
| `choice` | `Option`, an array of `{ sId, sLabel }`. With no `sLabel`, or more than four options in a window, they have lines of their own. With `bConfirm`, clicking one only reports it: nothing is chosen until a new value is given, and meanwhile `sPending` is the `sId` of the one to show as on its way |
| `button` | `sIcon`, `sAct`, below, and `bDisabled` |
| `buttons` | `Button`, an array of `{ sIcon, sLabel, sAct, bDisabled }`, side by side |
| `menu` | `sIcon`, and `Control`, a list of its own. In a menu it folds away; in a window it is a heading over them |
| `text` | `sPlaceholder`, shown while it is empty |
| `field` | `sText`, something to read, not to change |
| `keys` | `Key`, the keys to draw |
| `usage` | `sNote`, and `fShare`, in percent |
| `person` | `sNote`, `sImage`, `rgbColor`, and `Button`, an array of `{ sIcon, sAct }` |
| `swatch` | `Color`, an array of `RRGGBB` |
| `note` | |
| `line` | |
| `skins` | The built-in skins, to choose from. The browser's own |

In a window each is a card. In a menu a slider, a switch, a choice, and a button are
rows, and the rest are as they are in a window.

`"bSample": true` on any of them shows it only with the made-up content. An `sAct`
is `host:<id>`, which is reported, or something the HUD does itself:
`open:<window>` or `open:<window>/<page>`, `adjust`, `reset`, or `banner`.
`host:<id>+open:<window>` is both, in that order. What is typed in a `text` or a
`number` counts at Enter, or as soon as the user does anything else, so a button sees
it. A fabric's are checked and named for it before they get here (`PANEL`, in
`src/context/scene/Panel.h`), so it cannot reach the host's, or another fabric's.

### Update

The compositor calls `Update (bShow, nWidth, nHeight, fDisplayScale)` each frame.
It returns whether there is anything to draw, which there is while the HUD is off
only when the host has opened something in it.

It is the only place the HUD runs RmlUi, and it never waits for the RmlUi lock:
it asks with `ENGINE::Ui_TryLock`, and when another thread has the lock the last
picture stays and the input stays queued for the next frame.

With the lock, it does something only when input or content is waiting, the size or
the `dp` ratio has changed, or RmlUi has asked to be run again by now (a blinking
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

Four attributes are for what RmlUi has no event for, and the HUD follows the
pointer itself: `hold` is an act done when the element has been held down for half
a second, `hover` is one done when the pointer has rested on it for a quarter of a
second, `spot` is a tile that can be dragged to another place among its like, and
`grip` is an edge or corner that sizes the HUD's rectangle. `beside` names the
element a side menu belongs to, and the HUD places the menu by it: right of the
panel where there is room, else left of it, else under the element.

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

`m_mxHud` guards the picture, the cube's outline, the input queue, the content and
the events waiting, and the pointer. `CONTENT` is used only under the RmlUi lock. `m_mxHud` is
taken after the RmlUi lock or alone, never before it.

## HUD::CONTENT

Private class, `HudContent.h`. It holds what is open, chosen, and switched on, and
writes the RML. It never touches RmlUi.

- `Region ()` -- the parts of the document that are filled separately: `window`,
  `page` (inside `window`), `index` (inside `page`), `search`, `found` and `aside`
  (inside `search`), `quick`, `copresence` and `times` (inside `quick`), `knob` (the drawer),
  `erase`, `details`, `history` and `overlays` (inside `knob`), `directory` (inside `overlays`),
  `notices`, `profile`, `menu`, `main`, `taskbar`, `full` and `adjust`. One inside
  another holds what changes while the rest is being used: a field typed in, or a
  button clicked. An element replaced between the press and the release gets no
  click.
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
- `Focus_Take (sField, bAll)` -- the field to give the focus to now, once, or none.
- `Focused (sField)` -- the field that has it, however it came by it.
- `Dismiss ()` / `IsOpen ()` -- closes whatever a click elsewhere or Escape closes,
  and whether there is anything to close.
- `Close_All ()` -- closes that, the windows, and the main menu, and forgets what
  was typed.
- `Delay ()` / `Tick ()` -- when something next changes by itself (a banner's six
  seconds are up), and making it happen.

A window is a set of pages, and a page a list of controls, both from the JSON. The
HUD arranges the pages: a list when it is narrow, tabs for up to five pages, and
tiles beyond that, unless the user has chosen one of the three.

The drawer's knob is on the very edge of the HUD, with the logo of the fabric the tab
is on, or its icon and name. Open, the drawer comes from that edge the way a window
shade does, with the knob, only an arrow now, at the end of it. From the knob it opens
on the overlays offered here. `Address_Open` opens it with the URL selected, ready to
be typed over. Whenever the URL box has the focus, it has the X that empties it, and
the history, or what matches in it, is in place of the overlays. The details of the
fabric in the card, or of an overlay, take the place of all that is under the card:
the host gives them as the window `details`, and opening that window shows them there.
Holding an overlay down starts editing them: each gets an X and a button for
where it shows, they can be dragged into another order, and a click on one asks for
its details. An overlay that has changed hands asks to be trusted before it can be
turned on.

Adjust mode outlines the HUD's rectangle, with grips to drag, and has a zoom slider,
Reset, and Done. Nothing else in the HUD can be used until it ends.

Each of search, the quick menu, the drawer, and the taskbar is always there or
waits for the main menu, as the user has chosen.

The quick menu is the mute button and an arrow in one outline, all of which but
the mute button opens it. Open, the outline grows from where it is, away from the
edges, and holds the speaker and compass buttons, what a fabric has put there, which
scrolls when it is too tall, and one of the host's clocks, with their labels above it
to choose which when there are more. The mute
button and the arrow do not move. The three buttons have one look while what they
switch is on (the skin's `Live`, green) and another while it is off (`Alert`,
red). Each digit of a time has a
space of the same width (`Digits`), so nothing moves as they change.

Search is there only while a fabric the user is in answers searches. It is a
magnifying-glass button until it is clicked. Then it is a bar to type in, or in a
narrow HUD a field in its panel. The panel shows those fabrics, outermost first,
each of which can be picked or not, and under them the results. An answer, or what
is happening right now, is a card with its actions on it. Every other result is a
row. A suggestion is asked when it is clicked. The rest have three dots that open a
side menu, holding what else is known and the actions, when the pointer rests on
them or they are clicked; so does a click on the row. What a fabric says is on its
way has its heading, in the place where it will go, with "Asking..." under it. The X beside this field, and beside the address box, empties it
when it holds something and closes it when it does not.

The taskbar is a nub or a column, as the user chooses, and does not show while it
has nothing in it. It becomes a nub by itself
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
  `Hover`, `Press`, `Focus`, `On`, `Disabled`, and `Pending`.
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
| `include/Hud.h` | `HUD` and `IHUD`, the host's side of it |
| `Hud.cpp` | `HUD`: the document, input, the host's content and events, zoom and extent, and publishing the picture |
| `HudContent.h`, `HudContent.cpp` | `HUD::CONTENT`: what is open, and the RML of every element |
| `HudSample.cpp` | The made-up content, as JSON |
| `HudSkin.h`, `HudSkin.cpp` | `HUD::SKIN`: reading and checking a skin, and its styles and layout |
| `HudSkin_Stock.cpp` | The built-in skins, as JSON |
| `HudDisplay.h` | `HUD::DISPLAY` declaration |
| `HudDisplay.cpp` | `HUD::DISPLAY`: the ANARI objects, the picture, placement, and the frame parameters |
