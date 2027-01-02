# Sneeze — Engine Core

The `sneeze` module is the heart of the Sneeze engine. It owns the ENGINE class
(the single entry point for the host application), the THREAD base class for
managed thread lifecycle, and the foundational types (Eclips3 geometry, colours, constants).

## ENGINE

ENGINE is the single entry point the host application instantiates.
Uses the pimpl idiom. Constructor takes `IENGINE*` (host interface).

```cpp
#include <Sneeze.h>

auto* pHost = new ENGINE_HOST ();   // implements IENGINE
ENGINE engine (pHost);
engine.Initialize ();

// Open a context (one per browser tab)
auto* pContextHost = new CONTEXT_HOST ();   // implements ICONTEXT
CONTEXT* pContext = engine.Context_Open (pContextHost, "https://example.com/world.msf", kSESSION_PERSISTENT);

// Attach a viewport to the context (activates rendering)
auto* pViewportHost = new VIEWPORT_HOST ();   // implements IVIEWPORT
pContext->Viewport ()->Activate (pViewportHost);

// Application event loop feeds input to the viewport
pContext->Viewport ()->Input_Mouse (x, y, dx, dy, scroll, bLeft, bRight);
pContext->Viewport ()->Input_Key (bPlus, bMinus, bA, bS, bD, bW, bQ, bE, bLeft, bRight, bUp, bDown, bShift);

// Teardown
pContext->Viewport ()->Deactivate ();
engine.Context_Close (pContext);
```

### Initialization

`Initialize()` is parameterless — reads configuration from the `IENGINE*` host.
Uses nested `if` success pattern with `bool m_bInitialized`. Creates engine-level
services in order:

1. WASM_RUNTIME
2. SPV_PIPELINE
3. XR_RUNTIME
4. CAPTURE (live camera devices)
5. UI_CONTEXT
6. curl_global_init
7. CONTROL (spawns the engine thread, creates all agent pools)
8. InitializePaths (cache directory structure, orphan cleanup)
9. CONSOLE
10. NETWORK
11. STORAGE
12. The engine's own silo, and its settings read from it (`Config_Open`)

`PERSONA` is constructed first. Shutdown tears down in reverse order.

### Settings

`ENGINE::CONFIG` holds what the engine remembers for the user: the developer
guides and labels, the HUD switch and what the user has chosen for the
HUD (`HUD_CHOICE`, see `src/hud/Hud.md`), and the movement speed. The engine reads
it from its own storage in `Initialize ()`; the host application passes nothing in.
`GetConfig` copies it out, and `SetConfig` applies it and saves whatever changed.

What the user has set for one primary fabric is the host's to keep. The engine asks
for it with `ICONTEXT::OnPrimaryOpened`, below.

It is kept in a silo with no container (see `Storage.md`), in
`sAppDataPath/Sneeze/Engine/<user>/Storage/user.json`, where `<user>` is
`ENGINE::sUSER_DEFAULT` (`"000000000000"`). `Engine/Storage/device.json` is for
what belongs to the device; nothing is kept there yet.

| Key | `CONFIG` member | When absent |
|---|---|---|
| `guides.body`, `guides.orbit` | `bGuides_Body`, `bGuides_Orbit` | false |
| `labels.body` | `bLabels_Body` | true |
| `movement.scale` | `fMoveScale` | 1 |
| `hud.on` | `bHud` | true |
| `hud.zoom`, `.width`, `.height` | `Hud.fZoom`, `.fExtentX`, `.fExtentY` | 1 |
| `hud.column` | `Hud.bColumn` | false |
| `hud.dialog` | `Hud.sDialog` | `"auto"` |
| `hud.show.search`, `.quick`, `.drawer`, `.taskbar`, `.notices` | `Hud.bShow_Search` and so on | true |
| `hud.sample` | `Hud.bSample` | false |

### Context Lifecycle

- `Context_Open(pHost, sUrl, kSession)` — computes permanent/temporary paths,
  creates CONTEXT, adds to `m_apContext` (add-before-init), calls Initialize
- `Context_Close(pContext)` — captures temporary path, deletes, erases, queues
  cleanup via SCRUB

### Persona

```cpp
engine.Login ("Dean", "Abramson");
engine.Logout ();
engine.ChangePersona ("Jane", "Doe");   // Logout + Login
```

### Path Management

ENGINE owns three path strings:
- `m_sPath_Persistent` — `sAppDataPath/Sneeze/Cache/Persistent/`
- `m_sPath_Transitory` — `sAppDataPath/Sneeze/Cache/Transitory/`
- `m_sPath_Transitory_Session` — `.../Transitory/s<8-hex>/`

`InitializePaths()` creates directories, scans for orphaned session folders,
and queues them for cleanup via AGENT::SCRUB.

`Path_Session ()` gives a host application the session folder, for temporary
files of its own. It is deleted at shutdown, or at the next start after a crash,
so whatever is open in it must be closed before the engine is deleted.

## IENGINE

Host interface between the application and the engine.

```cpp
class IENGINE
{
public:
   virtual std::string const& sAppDataPath () const& = 0;
   virtual std::string const& sRenderer ()    const& = 0;
   virtual void Log (eLOGLEVEL, const std::string& sModule, const std::string& sMessage) = 0;
};
```

## ICONTEXT

Per-context host interface.

`OnPrimaryOpened (FABRIC*, sUrl, USER_DEFAULT& User)` is called once for each
primary fabric, when it has loaded and before any of it is shown, on a network
thread. The host reads from the fabric's `MSF` what it is called and who it is from,
and fills in `User` with what the user has set for it: ambient, zoom, spread, time
scale, and trail length, each with a flag. Those come before what the fabric authors
(`src/context/scene/Scene.md`). The fabric is null when it could not be loaded. The
host copies what it needs and calls nothing that waits.

The rest are for an inspector: optional virtual callbacks
(default no-op) for NETWORK file, STORAGE silo, CONSOLE entry, and CONTAINER
lifecycle notifications. `OnContainerCreated(CONTAINER*)` /
`OnContainerDeleted(CONTAINER*)` fire when a container's resources open and
close — the `CONTAINER*` exposes `Stream()` and `Silo()` for inspection.

## IVIEWPORT

Per-viewport host interface for rendering.

```cpp
class IVIEWPORT
{
public:
   virtual void* FrameWindow () = 0;
   virtual bool  FrameSize (int& nWidth, int& nHeight) = 0;
   virtual void  OnFrameReady (const uint32_t* pFB, int nFbW, int nFbH) = 0;
};
```

- `FrameWindow()` - the native window the renderer presents into directly
  (`RENDERER::SetNativeWindow`, read when the compositor thread creates the
  viewport's renderer).
- `FrameSize(nWidth, nHeight)` - asked once per compositor frame with the
  viewport's current size; returns true, with the new size, when the host's
  frame size changed, and the compositor then resizes the viewport and
  renderer.
- `OnFrameReady(pFB, nFbW, nFbH)` - the finished frame's pixels, called only
  when the renderer is not presenting to a native surface.

## THREAD

Base class for managed thread lifecycle. Declared in `Engine.h`, implemented
in `Thread.cpp`. All managed threads (CONTROL, every AGENT) inherit THREAD.

- `Initialize()` — spawns thread, blocks until `Ready()` is called
- `Main()` — pure virtual entry point
- `Wait(predicate)` / `Wait(duration)` — neither reads shutdown flag
- `Signal(bShutdown)` — wakes thread, optionally latches shutdown
- `Join()` — signals shutdown + joins; must be called in every derived destructor
- `~THREAD()` — calls Join() as safety net, then deletes thread

## Types

Geometry comes from Eclips3 (`<Eclips3/Geometry.h>`, namespace `ECLIPS3`),
which `Types.h` includes: matrices (`DMATRIX44`, `FMATRIX44`; column-major,
translation in `adElement[12..14]` / `afElement[12..14]`), points, vectors,
quaternions, and `PI` / `TWO_PI` / `HALF_PI`. `Types.h` adds the colour and
size types and the engine's constants:

```cpp
struct RGB   { float fR, fG, fB; };       // layout of ANARI_FLOAT32_VEC3
struct RGBA  { float fR, fG, fB, fA; };   // layout of ANARI_FLOAT32_VEC4
struct DIM2  { int    nW, nH; };
struct DIM2F { float  fW, fH; };
struct DIM2D { double dW, dH; };

constexpr double DEG_TO_RAD = ECLIPS3::PI / 180.0;
constexpr double AU_M       = 149597870700.0;
```

plus `GM_SUN_M3S2`, `JULIAN_YEAR`, `G_M3_KG_S2`, `TICKS_PER_CY` (a Julian
century in Eclips3's `TICKS_PER_SECOND`) and `OBLIQUITY_J2000`.

## Files

| File | Contents |
|------|----------|
| `Engine.cpp` | ENGINE::Impl (pimpl body, subsystem lifecycle, context management, paths) |
| `Engine.h` | THREAD base class declaration |
| `Thread.cpp` | THREAD implementation (spawn, signal, wait, shutdown, join) |
| `Types.h` | Eclips3 geometry include, RGB/RGBA, DIM2/DIM2F/DIM2D, constants |
