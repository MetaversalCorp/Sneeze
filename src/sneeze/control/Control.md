# Control — Engine Thread, Agent Pools, and Metronome

The `control` module owns the engine thread, agent pools, the drift-free
metronome, and the job queues. It is the engine's scheduler.

## Architecture

```
CONTROL (inherits THREAD)
 ├── Engine thread (Main)
 ├── Metronome (drift-free, fixed-origin, 1ms resolution)
 ├── Pool factory table (AGENT_INIT)
 └── Pool vector (m_apPool)

POOL (base class, non-template)
 ├── Agent vector (m_apAgent)
 ├── Metronome state (nHertz, nLastTick)
 └── Lifecycle (Initialize, ~POOL tears down agents)

POOL_QUEUE<JOB_PTR> (template, inherits POOL)
 ├── Typed job queue (m_apJob, m_mxQueue)
 ├── Post (targeted wake of first idle agent)
 └── Grab (pops next job)

POOL_CYCLE (inherits POOL)
 ├── Perpetual job pool for compositor
 ├── Post/Remove lifecycle
 └── Grab routes Create/Destroy to agent 0 (Filament thread affinity)

AGENT (inherits THREAD, abstract base)
 ├── COMPOSITOR  (queue-driven via POOL_CYCLE, 1 agent)
 ├── SCRUB       (queue-driven via POOL_QUEUE, 2 agents)
 ├── FETCH       (queue-driven via POOL_QUEUE, 16 agents)
 ├── TIMER       (signal-driven, ~1000 Hz, 4 agents; drives the WASM timer service)
 ├── NETWORK     (signal-driven, ~1000 Hz, 4 agents; delivers guest network events)
 ├── C           (signal-driven, 30 Hz, 1 agent; placeholder, does no work)
 └── RESOURCE    (queue-driven via POOL_QUEUE, 4 agents; RESOURCE_MANAGER opens and builds)
```

## Ownership Chain

```
ENGINE -> CONTROL -> POOL -> AGENT
```

Each child holds a pointer to its immediate owner. Agents access engine services
via `m_pPool->Engine()`.

## Job Classes

All jobs derive from `IJOB` (Cancel/IsCancelled/Complete). Concrete jobs are
heap-allocated and self-cleaning (`Release()` calls `delete this`).

| Job | Agent | Key Fields |
|-----|-------|------------|
| `JOB_FETCH` | FETCH | `Url()`, `Path_Temp()`, `Path_Data()`, `Hash()`, `IsFetch()`, `Request()` |
| `JOB_SCRUB` | SCRUB | `Path()` |
| `JOB_COMPOSITOR` | COMPOSITOR | `Viewport()`, state machine, `m_nLastFrame` |
| `JOB_RESOURCE` | RESOURCE | `Execute()` (abstract; the resource manager's open, build and retarget steps) |

`JOB_FETCH` carries `bool m_bFetch` to distinguish real HTTP fetches from
notify-only jobs (asynchronous notifications for cached/failed files).

It also carries a `NETWORK::REQUEST` (`include/Network.h`) describing what to
send: verb, request headers, body, timeout, size cap, and `bAnyStatus`. The
last one is the XHR rule - with it set, any HTTP response counts as a completed
request, so a 404 keeps its status and body instead of being treated as a failed
fetch. `FETCH_RESULT` gained a matching `sError`, which carries the
transport-level failure text and is empty whenever the transport itself
succeeded, whatever the HTTP status. It also carries the reply's `Expires` and
`Date` headers as numbers (`utExpires`, `utDate`), so only the fetch agent needs
curl to read them.

`JOB_COMPOSITOR` has a state machine: kSTATE_CREATE -> kSTATE_RENDER ->
kSTATE_PRESENT -> kSTATE_DESTROY. `Cancel()` blocks until the compositor
thread completes destruction on agent 0. A job made for a `DESKTOP` has no viewport
and starts at kSTATE_DESTROY; it destroys the renderer the desktop keeps. The job
holds no per-scene state,
because a viewport `Deactivate`/`Activate` (a tab switch) destroys and recreates
it. That state lives on the viewport in `VIEWPORT::COMPOSITOR_STATE` (reached via
`VIEWPORT::CompositorState()`): the last frame's scene reach (`m_dReach`, for
a preview re-frame), the learned node extents (metres, keyed by composed
OBJECTIX), the one-shot camera-placement latch (`m_bFramed`), the last `SCENE*`
seen, a frame counter, and the trail, surface and ring caches (see "Orbit
trails", "Guides" and "Rings" below; an entry is dropped the first
frame its node is not traversed), the up state (see "Which way is up"), and the
resource holds (see "Resources"; released the first frame they are not asked
for, and all of them on `Deactivate`). A recreated job therefore leaves the
camera where the user left it.
When the viewport's `SCENE*` changes, all of it resets, so a heavy fabric's
extents cannot leak into the next load. `Scene_Invalidate` (which fires every
time a branch streams in) only rebuilds the renderer scene; it keeps the learned
extents, which the proximity hysteresis depends on, the camera's root and the
placement latch.

## Pool Configuration

| Index | Pool Type | Agent | Size | Hz | Behavior |
|-------|-----------|-------|------|----|----------|
| 0 | POOL_CYCLE | COMPOSITOR | 1 | 0 | Queue-driven (Filament thread affinity) |
| 1 | POOL_QUEUE\<JOB_SCRUB*\> | SCRUB | 2 | 0 | Queue-driven (disk cleanup) |
| 2 | POOL_QUEUE\<JOB_FETCH*\> | FETCH | 16 | 0 | Queue-driven (HTTP downloads) |
| 3 | POOL | TIMER | 4 | 1000 | Metronome-driven; fires due guest timers |
| 4 | POOL | NETWORK | 4 | 1000 | Metronome-driven; delivers guest request/socket events |
| 5 | POOL | C | 1 | 30 | Metronome-driven placeholder; does no work |
| 6 | POOL_QUEUE\<JOB_RESOURCE*\> | RESOURCE | 4 | 0 | Queue-driven (resource opens and builds) |

## CONTROL

Inherits THREAD. Constructor takes `ENGINE*`. `Main()` creates pools from the
static `AGENT_INIT` factory table, then runs the drift-free metronome loop
(`Wait(1ms)`, fixed-origin scheduling, `timeBeginPeriod(1)` on Windows).

Public API:
- `Queue_Post_Fetch(JOB_FETCH*)` — routes to fetch pool
- `Queue_Post_Scrub(JOB_SCRUB*)` — routes to scrub pool
- `Queue_Post_Compositor(JOB_COMPOSITOR*)` — routes to compositor pool
- `Queue_Post_Resource(JOB_RESOURCE*)` — routes to resource pool (reached through `ENGINE::Queue_Post_Resource`)
- `Engine()` — returns `m_pEngine`

## AGENT Patterns

### Queue-Driven (SCRUB, FETCH, RESOURCE)

```
Main():  Ready() → Wait([this] { return Job(); })
```

`Job()` loops: Grab from queue, process, Release. Returns `IsShutdown()`.
A RESOURCE agent runs `JOB_RESOURCE::Execute` unless the job was cancelled;
at shutdown it drains the queue the same way, and the resource manager's steps
see the shutdown and do nothing.

### Signal-Driven (TIMER, NETWORK)

```
Main():  Ready() → Wait([this] { return Tick(); })
```

The metronome ticks the TIMER pool once per wake (~1000 Hz), waking all four
agents. `Tick()` drains every currently-due timer from the engine WASM timer
service (`WASM_TIMERS`, owned by `WASM_RUNTIME`): `Claim` hands each agent a
distinct due entry from a store with no fire in flight, the agent calls
`WASM_STORE::Notify_Timer` (which takes the per-store lock; single-flight per
store means no agent ever waits on it for another), then `Complete` reschedules
a repeat or drops a one-shot.
`Tick()` returns `IsShutdown()`, so the agent sleeps until the next signal. The
timer queue, due math, and store-teardown drain all live in `WASM_TIMERS` — the
control module owns only the metronome cadence, never timer state.

The NETWORK pool is the same shape against a different service. `Tick()` drains
the engine WASM network service (`WASM_NETWORK`, also owned by `WASM_RUNTIME`):
`Claim` hands each agent the oldest queued event whose store has no delivery in
flight, the agent calls `WASM_STORE::Notify_Network` (per-store lock, same
single-flight rule as timers), then `Complete` frees the store for the next. It exists because a request or socket event
completes on a FETCH agent or an asio thread holding a lock that must not be
held while entering wasmtime - the completion only queues, and these agents do
the delivery.

### AGENT::COMPOSITOR

Queue-driven via POOL_CYCLE. `Job()` grabs the best available
JOB_COMPOSITOR and dispatches by state:

- **Execute_Create** (agent 0 only) — calls `Viewport::Renderer_Initialize()`
- **Execute_Render** (any agent) — consumes input, updates camera, builds scene,
  says which of the fabrics registered for search or co-presence hold the eye,
  passes the HUD's events for them to the scene, and what they have to show to the
  HUD (`Scene.md`, "Search" and "Co-presence"), runs the viewport's HUD (`HUD::Update`, which never waits for the RmlUi
  lock) and hands it to the renderer when that returns that there is something
  to draw (`src/hud/Hud.md`), calls renderer BeginFrame/EndFrame
- **Execute_Present** (any agent) — readback framebuffer, calls `OnFrameReady`,
  runs `Diagnostics()`
- **Execute_Destroy** (agent 0 only) — calls `Viewport::Renderer_Shutdown()`, or
  `DESKTOP::Renderer_Shutdown()` for a desktop's job

### Rendering pipeline (Compositor.cpp)

`Execute_Render` walks the scene graph (`TraverseNode`, recursive) to build
metre-space draw lists, then narrows them to the renderer's float structures in a
single flatten seam. **Everything renders 1:1 in real world metres -- there is no
render scale.** Every position is submitted relative to the eye, so near-camera
coordinates stay small; positions are world coordinates, so at astronomical
distances from the world origin the double-precision world position itself
coarsens (about 2,000 km at 1e22 m).

**Simulation clock.** Each frame starts by setting `VIEWPORT::m_ttNow` from
`VIEWPORT::Time()`, the tab's simulation clock in ticks of 1/64 s of TT since
J2000.0, the timeline the celestial data is stated on. That clock restarts at the wall clock on every primary-fabric
load and runs at the tab's time scale (`VIEWPORT::TimeScale`, simulated seconds
per real second; 0 freezes it, negative runs it backward). Every orbit, spin and
trail in the frame is evaluated at that one time.

**Celestial spread.** The tab's spread (`VIEWPORT::Spread`, in
[`SPREAD_MIN`, `SPREAD_MAX`] = [0.1, 1.0]) pulls celestial systems toward their
parents. `Spread_Factor` turns it into a multiplier on the position a celestial
node's own `Position()` returns, chosen by the node's type and the celestial type
of the system it sits directly under:

| Node | Directly under | Factor |
|---|---|---|
| `STARSYSTEM` and every larger type | anything | spread squared |
| `PLANETSYSTEM`, `MOONSYSTEM`, `DEBRISSYSTEM`, `SATELLITESYSTEM` | `STARSYSTEM` | spread |
| `MOONSYSTEM` | `PLANETSYSTEM` | square root of the spread |
| anything else (rings and satellites hugging a planet, every other class) | | 1 |

So a comet or asteroid (a debris system under the star system) spreads with the
planets, while a planet's rings and satellites do not. The factor is applied in
`Node_LocalTRS`, which reads the parent's type off the parent node, so the walk
and every other frame transform agree. `Node_ExtentMeasured` applies it to the
child positions it measures, and the orbit-trail build to every trail point, so
a trail always passes through its body. The position math itself stays in the map object; the
compositor only scales the result.

**Fabric roots.** A fabric's root node is the fabric's world: `Node_LocalTRS`
keeps only its scale (no position, rotation or counterweight), it draws no orbit
trail, and it is no barycenter owner (`Node_IsRoot`). Its data places it in a
parent that is either not in the scene (a primary fabric's root, such as the
Solar System taken from the map service with its place in the Milky Way) or
already placed by its attachment point (an attached fabric's root). So a primary
fabric's root sits at the world origin, and its camera pose is authored in the
root's own frame.

**Counterweight.** A system's orbital elements are primary-centric, so its
origin is moved to its barycentre: `Node_Counterweight` asks the parent system's
object for its shift (`MAP_OBJECT_CELESTIAL::Counterweight`, reaching the
children through the node), and `Node_LocalTRS` adds it to every child's
position after spread. Map balances the children's true positions, so the
shift is scaled by the spread factor of the first massive child system (in
every system so far, all of a system's massive child systems share one factor),
keeping the drawn origin their balance point at any spread. `Node_ExtentMeasured` adds it to the positions it
measures, and the orbit-trail build carries it in each trail's parent frame, so
the Sun sits off its system's origin and Earth off its planet system's, by
their true barycentric offsets.

**Universal TRS.** Every node — from the synthetic `ROOT` down to the
bottom-most `PHYSICAL` node, celestial bodies included, with no exceptions —
composes a full Translation·Rotation·Scale transform and inherits its parent's
composed transform (`WORLD_FRAME` carries an Eclips3 `DMATRIX44`, double, column-major; see
`Types.h`). There is no class-specific shortcut: orbital position, axial tilt,
and scale all nest the same way for stars, planets, moons, buildings, and
colliders. Synthetic root nodes (created in `Scene::Fabric_Root_Create`, not
parsed from JSON) are seeded with an identity transform by `RmcObject_Init` —
otherwise their zeroed `scale=(0,0,0)` collapses every descendant to the origin
(this was the "moon inside the Earth" bug).

**No AU.** The old `METERS_TO_AU` celestial path is gone. All geometry is
accumulated in metres, and `dMaxReach` tracks the scene's extent as a
root-anchored bounding sphere radius (`|world_pos| + body_radius` per node, so a
single-body scene still gets a sane reach).

**Scene reach -> clip planes (no render scale).** After traversal, `dMaxReach`
(the root-anchored bounding-sphere radius of what the walk drew this frame) is
the scene reach. It grows and shrinks as children stream in and out, and the
clip planes follow it. Filament's depth is infinite-far reverse-Z whatever the
far plane says, so near is a small fixed `REVERSE_Z_NEAR_M = 0.05` and far only
bounds culling and the shadow cascades: the camera's reach across the scene (eye
distance from the world origin plus the reach) x 1.2, floored at
`FAR_PLANE_MIN = 1000`, both real metres. Geometry is never scaled. The camera
and every position are submitted relative to the submit origin
(`Submit_Relative`: each position minus the origin, computed in double, then
narrowed to float). `Submit_Origin` keeps the origin still while the eye moves,
so geometry that did not move submits identical floats and the renderer
re-uploads nothing; once the eye is more than `SUBMIT_ORIGIN_SNAP` (100) times its
altitude (`VIEW::m_dAltitude`, floored at `SUBMIT_ORIGIN_MIN_M = 1` m) from the
origin, the origin snaps to the eye. Float error near the camera therefore stays
about 6e-6 of the altitude, far below a pixel on the nearest surface.

**Camera placement.** Once `VIEWPORT::IsPrimaryResolved()` is true and the
scene has real extent, the compositor places the camera once per scene: an
authored pose (`Primary.Camera` `dp3Position`/`dq4Rotation`, or the URL query; see
`CameraFrame.h`) sets the eye and facing there, against the world origin with
no root body, and the next frame re-roots it; with no pose it frames the whole
scene. A pose is in true world metres; `Spread_Point` maps it into the spread
world by keeping its true offset from the smallest celestial node whose bound
contains it, so a pose 1.5 AU from the Sun in the universe fabric stays 1.5 AU
from the Solar System whatever the spread. Roll is discarded. Afterwards the camera is the user's. A new `SCENE*`
re-arms it; a `Scene_Invalidate` does not.

**Field of view.** The vertical field of view is
`2 atan ((height / 2) / (EYE_FOCAL_PX * DisplayScale * Zoom))`, from the tab's
zoom and the display scale (`Viewport.md` "Presentation values"). At zoom 1 a
logical pixel covers the angle of the CSS reference pixel, 1/96 inch seen from
28 inches (about 0.0213 degrees), so `EYE_FOCAL_PX` is 28 * 96 = 2688 logical
pixels and a pixel covers the same angle at any window size. The body load gate
and every pixel gate measure in this frame's pixels, so zooming in draws and
loads small things sooner.

**Travel speed.** After traversal, `View_Altitude` measures the eye's height
above the nearest surface (its ellipsoid) among the same candidates as the
camera root, or above the bounding sphere of any celestial node whose children
the walk did not visit (not yet streamed in, or collapsing; gathered as
`BOUND_BUILD`, and skipped while the eye is inside one; a ring is never one,
nor an attachment point whose fabric has arrived), never more than its height
above the root's surface, into `VIEW::m_dAltitude`. That sets the next frame's
key travel speed and wheel step (Viewport.md "VIEW"). Approaching any body slows
the eye whatever it is anchored to, and before the body has loaded: a small
body such as Mercury or Pluto streams in only when near, but its system's
bounding sphere is there all along. A change of root leaves the speed alone.

**Camera root.** The free-fly eye (see Viewport.md "VIEW") is held as an offset
from its root node, the node it rides with. After each frame's traversal the
root is found among the walk's `FRAME_BUILD`s (`Frame_Find`) and moved to where
it stands this frame, so the eye rides along while the body orbits; inside a
body the eye also turns with the root's spin (see "Which way is up"). The
compositor then chooses the node the camera should ride with next. Inside a
body's bound (see "Which way is up") that is the node that says which way is
up there -- a terrestrial object, the body's surface, or the body -- taken at
once. Otherwise `View_Anchor` chooses. The default is the eye's region from
`View_Up` (the smallest star system holding the eye, star subsystems
included, else galaxy, else universe), so the camera rides the region it is
flying through even when nothing in it is drawn. Competing with it is what
sits directly in that region, with no other region between
(`Anchor_Region`): a drawn body (the frame's surface spheres,
`SPHERE_BUILD::bRoot`, each naming its body in `pAnchor`, so only resident
bodies compete), judged by surface radius over centre distance, and a nested
region, judged by its largest bound semi-axis over centre distance once that
exceeds `PROXIMITY_LOAD_ANGULAR_RATIO` (0.15). Type does not matter: the
candidate that looks largest wins, so a planet directly in the universe
competes with galaxies. Nothing inside a star system the eye is outside of
can take the camera; the system competes on its behalf. A challenger must
look `ROOT_HANDOFF = 1.25` times larger than the current anchor to take over,
and a region holding the anchor keeps competing down to 0.15 / 1.25, so
near-ties do not trade the eye back and forth. Inside a planet's system the
planet keeps the eye until a moon outgrows it, so the camera is not handed
from one orbiting moon to the next. A region the eye enters is the anchor
until something in it takes over. A change of root re-expresses the offset
against the new root, so the eye does not move. The compositor then feeds
the view (`View_Root_Radii`) the centre of Root's body (the root itself when
it is a body, else the nearest body above it; none for a region) as an
offset from the root, the eye's distance from it, and that body's atmosphere
(bounding-sphere) and surface radii, which govern the next frame's travel. The
eye in world metres is the camera position every submitted position is made
relative to; the facing comes straight from the view's look basis. The root
key is a node address, so a new scene clears it.

**Which way is up.** The walk gathers every node that can say which way is up
(`FRAME_BUILD`: the universe, galaxies, star systems, bodies -- star, planet,
moon, debris other than a ring, satellite, transport -- surfaces, and
terrestrial objects), and `View_Up` picks two nodes from them: the region whose
bound holds the eye, and the source whose +Z is up. A bound is an ellipsoid of
the node's `Bound` semi-axes in its own frame, not scaled by spread (spread
moves nodes, not the space inside them).

- Inside a body's bound -- its atmosphere; the smallest such body -- the region
  is the body. The source is the terrestrial object under it whose origin is
  nearest the eye (straight distance to the origin), else its surface, else the
  body itself. Subsurfaces are planes, so up is the object's plane normal; the
  engine never infers up from a radius. The root is the source, so the eye
  rides it: each frame the eye's offset is turned by how far the root has
  turned since the last (`m_pRide_Node`, `m_dm33Ride`), and so is the up when the
  root gives it, with the look rebuilt from the turned up (`VIEW::Update` built it
  from the up before the turn). Trails and guides are hidden.
- Outside every body, the region and the source are the smallest star system
  whose bound holds the eye, else the smallest such galaxy, else the universe,
  else nothing (the world's axes). Planet and moon systems never set up;
  nebulae and clusters are ignored.

An attached fabric's root and its attachment point are one region
(`Region_Key`), and a tie in size goes to the node below.

The view's up frame turns across a transition zone just inside each region's
bound, so travel never stops at a boundary (`Up_Blend`). Every region holding
the eye is taken from the outside in -- the universe, galaxies, star systems,
then bodies, larger before smaller -- and each turns up, starting from the
walk's +Z, toward its own source's +Z by its share (`Up_Share`). The share is
0 on the region's bound and 1 once the eye is `UP_TRANSITION_DEPTH` (0.25) of
the way in, eased at both ends. The way in runs along the line from the
region's centre through the eye: for a body, from its bound to its surface
ellipsoid (the outer quarter of its atmosphere); for a star system or galaxy, from
its bound to its centre. So on a bound the up is still the outer region's, and
past the zone it is the inner one's, in both directions and between siblings
(moon to space to planet). Each turn is the shortest arc; exactly opposite ups
have none, and turn about the look instead (made perpendicular to the old up),
which keeps up as far from the line of sight as it can be, so the picture rolls
over rather than flipping. The frame is the innermost source's, turned by the
shortest arc onto the resulting up. The walk's axes are the world's, so the
blend is the up frame in world axes.

At the end of each frame:

- The look stays where it is in the world while the up frame turns under it
  (`VIEW::Frame (dm33Up, true)`): the body turns, not the head, and the look
  and the direction of travel need not agree. Up turns from last frame's
  only while the eye travels, and no faster than `UP_TURN_RATE_MAX` (30 deg
  per second of travel; `Up_Limit`). Travel time is `VIEW::m_dTravelSeconds`:
  the frame's time while a key moves the eye, plus a tenth of a second per
  wheel notch (a steady spin, `NAV_TURBO_NOTCHES`). So a fast pass through a
  zone (Shift, the wheel) turns smoothly, and stopping leaves up short of the
  zone's up until the eye moves again. While the eye is still, up turns only
  as far as the up it is turning toward has moved since last frame
  (`m_dv3Up_Target`), so the scene streaming in (an attached fabric arriving
  after placement) still sets up, and the lag is kept. The first frame after a
  placement or a new scene is not limited.
- Within one body, a new source (the nearest terrestrial object changed)
  snaps up at once, turning the look by the shortest arc between the two ups,
  as someone standing on the ground tilts with it.
- A placement (pose, or a preview re-frame) takes whatever up it lands in on
  the next frame. A new scene forgets the regions.

**Proximity-driven lazy loading (map-managed fabrics).** Deeper tiers of a
map-managed scene stream in as the camera approaches, rather than all at once.
Detection is folded into the read-only `TraverseNode` walk. For each node it
compares the node's size (its learned extent in metres) with its distance from
the camera. A node is visible when the camera is inside it or its extent over
distance exceeds the load ratio, and it unloads when the camera is outside it and
the ratio drops under the unload ratio. The gap between the two ratios is
hysteresis. The default ratios are `PROXIMITY_LOAD_ANGULAR_RATIO = 0.15` and
`PROXIMITY_UNLOAD_ANGULAR_RATIO = 0.01`. Terrestrial tiles load at the tab's
current cull ratio, which starts at `TERRESTRIAL_LOAD_ANGULAR_RATIO = 0.05`
so county, town, and street tiers populate at a normal viewing distance, and
unload at `TERRESTRIAL_UNLOAD_FRACTION` (0.2) of that ratio. The gap is the
band that keeps a tile on the load threshold from blinking. The unload ratio
rises with the cull, so a tighter cull still sheds tiles. A map-managed
terrestrial node still inside the band is walked, so its children can unload
on their own. A node under the unload ratio is not descended, and its children
collapse on that frame. The map root never collapses, so when the root falls
under the unload ratio each of its children is collapsed as well. After the walk,
if more than `TERRESTRIAL_NODE_MAX` (4096) terrestrial nodes are resident, the
ratio rises by `TERRESTRIAL_CULL_RAISE` (1.08), up to `TERRESTRIAL_CULL_MAX`
(2). When the count is under half that maximum, the ratio eases back by
`TERRESTRIAL_CULL_EASE` (0.97) toward 0.05. A node the eye is inside of still
passes. A terrestrial or physical node's size is the radius about its origin
that holds its bound box, except a cylindrical or geodetic mantle's, which is
its largest semi-axis (see Scene.md). A celestial node is gated on its
bounding sphere (the largest of its bound's semi-axes, never less than the
body's own radius), with one ratio for
loading and unloading alike. A **body** (`Celestial_GatedAsBody`: a star, planet,
moon, debris, satellite or transport, or the planet, moon, debris or satellite
system wrapped around one) streams in once its sphere's radius covers
`CELESTIAL_BODY_PX` (1) pixels, a disc about two pixels across; the ratio is
that many pixels at this frame's field of view, so zooming in loads a body
sooner. Its system uses the same ratio because the body exists only once the
system is loaded, and a system's bound can be as small as its body. Every
other celestial node is a **container** (universe, clusters, galaxies, sectors,
nebulae, star systems, surfaces), whose sphere is mostly empty space; it uses
`CELESTIAL_CONTAINER_ANGULAR_RATIO = 0.1`, loading as the eye approaches it. A
**star** is always visible once resident and never unloads itself: its disk is
its surface child, drawn no smaller than `STAR_MIN_PX`, because a star is seen
by its light long after a ball its size is too small to see. A
**sub-container** (`Node_IsSubContainer`: a container with a subtype other than
0 or 255 whose parent is the same type with subtype 0, such as a star subsystem
or a sub-sector) is forced the same way, since it divides its parent rather
than holding space of its own. Collapsing a node closes its stars and
sub-containers with it. A visible map-managed node is recorded in `aExpand`; an
unloading one with children is recorded in `aCollapse` and its subtree is
skipped. Nodes their fabric's map service did not open (WASM-injected or static
MSF) never stream in or out.

The camera's metre position for the gate is the root's centre as of the
**previous** frame plus the eye's offset from it (the root is moved to this
frame's position only after traversal; the one-frame lag is harmless for a
proximity gate). Nothing is mutated during traversal. After the frame is
submitted, `Execute_Render` drains `aCollapse` through
`CONTAINER::Node_Collapse(fabric, handle)` and then `aExpand` through
`CONTAINER::Node_Expand(fabric, handle)`. The container forwards each to the
`MAPSVC` of the fabric that holds the node, which streams one child level
(`Node_Open`) when the node's RMAP model is ready or defers until it becomes
ready; a fabric with no map service no-ops. Collection is recomputed every
frame and de-duplicated downstream (`bChildrenLoaded`), so no per-node "already
requested" bookkeeping lives in the compositor. Because the drain runs on the
render thread after traversal, the ready-now `Node_Open` is safe against the
current frame; a model that becomes ready later opens on the RMAP thread and
shares the same pre-existing traversal/mutation hazard documented in `Scene.md`
"Known Limitations" (no shared read-guard yet).

**True scale.** Every body is drawn at its true radius and every orbit at its
true size (the scaled metres), with no magnification or per-type boost. The
viewport's spread slider (`Spread_Factor`) is the only thing that moves bodies
off their true positions, and at its default of 1 it does nothing.

**Surfaces draw from their own object,** as whatever its resource is. An image
wraps an ellipsoid of the surface's own bound: a unit sphere scaled by its
three semi-axes along its own axes (`Bound_Semi_Axes`: a missing Y or Z takes
X's). A model or a 3D Tiles tileset draws in the surface's frame, like any
other node's (see "Models" and "3D Tiles"), and no ellipsoid is drawn. Its
parent body contributes only its type (a star's surface is emissive; a
planet's or moon's is terrestrial and may carry the camera). Only the surface
of a body (star, planet, moon, debris) is drawn round; a satellite or
transport draws through its 3D model. A surface draws nothing until its
resource has arrived, and nothing at all without one -- a star's no
differently from a planet's, since only a node's assigned resource gives it an
appearance. It is still gathered from the moment the surface is resident,
whatever its resource, so the anchor, the altitude and the surface floor see
the body before it is drawn. Its size for the pixel gates and the anchor is
its largest semi-axis; the travel altitude and the labels measure the
ellipsoid itself.

**Pixel gates.** At the flatten seam each body is measured by its drawn
diameter in pixels (`Sphere_Pixels`, using the pixels per radian at
the centre of the view). A non-emissive body under `SPHERE_MIN_PX = 1` is not
drawn; a star never is (see "Stars"). A body under `GUIDE_MIN_PX = 10` has no guides. Once
shown, either hides only below `PIXEL_GATE_HYSTERESIS = 0.75` of its threshold
(latched per surface in the surface cache), so a body on the line does not
flicker. The star light's reference distance still considers every body, drawn
or not, so the gate never changes the lighting.

**Inside an atmosphere.** A celestial body's `Bound.d3Max` holds its semi-axes
out to the top of its atmosphere. A camera inside that ellipsoid (see "Which
way is up") is inside the body's atmosphere, and no orbit trail or guide is
drawn at all.

**Textured bodies turn with their frame.** A celestial surface's sphere carries
`mOrient`, the rotation part of its world frame (`Mat4_OrientOnly`: the three
columns normalized, identity if degenerate). The renderer scales its columns by
the surface's semi-axes and applies it to the textured unit sphere, so the
ellipsoid and its texture follow the body's spin and tilt and line up with the
orientation guides.

**Orbit trails.** Curve (tube) geometry per planet, moon, debris or satellite system orbit;
star systems carry none (a galaxy view streams in thousands of them, and a trail
each exhausts Filament's handle pool). A trail runs back along the orbit from
the body for the tab's trail length (`VIEWPORT::TrailLength`, a share of a full
turn, with `TRAIL_SEGMENTS = 128` points per full turn before splitting); at 0
no trail is drawn. A trail is a fixed width on screen -- `TRAIL_WIDTH_PX_PLANET = 2`,
`TRAIL_WIDTH_PX_MOON = 1` pixels (moon/debris/satellite systems use the thinner one) --
along its whole length, tapering to its tail, at any distance and zoom: each
point's tube radius is half that width in this frame's pixels times the point's
distance from the eye. A zoom change rebuilds the trails, since their width in
radians changes.
A trail's colour is the system's `fColor` times `ORBIT_TRAIL_DIM = 0.4` times an
intensity per system type -- `TRAIL_OPACITY_PLANET = 0.45`,
`TRAIL_OPACITY_MOON = 0.20` (moon and satellite systems), `TRAIL_OPACITY_DEBRIS = 0.25` -- matching the
SolarSystem app's unselected (faint) trails, drawn unlit so no light changes
it. The renderer interpolates the radius between points, so a segment longer
than `TRAIL_SPLIT_RATIO = 0.25` of its distance from the eye is halved (up to
`TRAIL_SPLIT_DEPTH` times per segment, `TRAIL_POINT_MAX` points per trail);
otherwise a segment passing close to the eye would carry its far ends' radius
and draw as a wedge, and its chord would stray from the orbit.

Traversal only gathers a `TRAIL_BUILD` per orbiting system (the parent frame
with the parent's counterweight, the orbit plane at the frame's tick from
`OrbitOrientation`, the system's position, its spread factor, its bound over
its parent system's bound, and the parent's bound as drawn). `Trails_Build` at the flatten seam
then decides, per trail:

- **Strength** (`Trail_Fade` through `Orbit_Fade`, 0 to 1). It depends only
  on the camera, the bounds of the system and its parent, and the system's
  position, never on what has streamed in. An orbit in a star system (a
  planet's, a comet's) is seen across the whole system: with `M` the parent
  system's bound (spread factor applied; its measured extent if it has no
  bound) and `Q` the system's bound over the parent's (both as authored), a
  trail starts to appear at `M * (1 + lead)` from the parent's centre and
  brightens linearly to full strength at `M`. `lead` is `1 + log10 (Q /
  TRAIL_RATIO_REF) / TRAIL_RATIO_DECADES` (`TRAIL_RATIO_REF = 0.004`;
  `TRAIL_RATIO_DECADES = 5`), clamped to [`TRAIL_LEAD_MIN = 0.1`, 1]. Every
  other orbit (a moon's, a satellite's; `TRAIL_BUILD::bApparent`) shows by the
  system's apparent size, its bound over its distance from the camera
  (`Apparent_Fade`). Outside its parent system it is full from
  `ORBIT_APPARENT_FULL = 3e-3` up, falling linearly in the logarithm to 0 at
  `ORBIT_APPARENT_DECADES = 2` decades below. So bigger moons appear first, and
  of moons the same size the nearer first, from whichever side the camera
  comes: Ganymede's trail appears about 88 million km from Ganymede, Himalia's
  about 2.8 million km from Himalia, a 5 km rock's about 170,000 km from it.
  Inside its parent system (within the parent's bound of its centre) it is
  never hidden (`Inside_Fade`): `INSIDE_FADE_MIN = 0.375`, rising linearly in
  the logarithm to full as the apparent size rises
  `INSIDE_APPARENT_DECADES = 4` decades to `INSIDE_APPARENT_FULL = 1e-3`. In
  Jupiter's system, a Galilean moon 1 million km away is full, Himalia
  10 million km away about 0.68, and a 5 km rock 20 million km away about
  0.44. The strength is quantized to
  `TRAIL_FADE_STEPS = 32` levels, since each level is a new colour (the trail
  colour times the strength). A trail at 0 is neither built nor drawn.
- **Drift** (`Trail_Error`, pixels). The trail as last built (the trail cache
  holds its metre points and the state it was built against) is compared with
  the live state: the parent's motion, the body's phase along its orbit and the
  parent frame's turn bound how far any point moved, measured at the trail's
  nearest distance from the camera (floored at `CURVE_NEAR_FLOOR = 0.02` of its
  reach). A camera move changes every point's tube thickness, since each radius
  was set from that point's camera distance at build time: the cache keeps the
  camera position and the nearest trail point's distance from it, and the
  camera's move since then, over that nearest distance, bounds the thickness
  change (not floored, so closing on a trail always rebuilds it). A trail never
  built, or built at another spread or length, is infinitely drifted.
- **Rebuild.** Visible trails that drifted at least `TRAIL_PREBUILD_PX = 0.2`
  are rebuilt most-drifted first, at most `TRAIL_BUILD_BUDGET = 16` per frame;
  a frame with budget to spare thereby rebuilds trails ahead of need. Every
  other visible trail is re-emitted from its cache, placed relative to the
  camera. A still camera with time frozen rebuilds nothing.

**Stars.** A star is drawn only once its surface's texture has arrived; neither
a star system nor a star body draws a placeholder. Once drawn it is never
hidden: its sphere is drawn at least `STAR_MIN_PX = 2` pixels across, so it
shrinks with distance down to a small dot and holds there, with no switch. Only the drawn size changes (all three semi-axes alike); the light's
reference distance and the camera anchor use the true radius. A star body
carries its temperature, an integer in kelvin, in the bits of its `fColor`;
`ColorFromKelvin` turns it into the star's colour: the blackbody spectrum seen
through the CIE 1931 observer, relative to a star at `STAR_WHITE_K = 5900` (the
Sun is white), brightest channel 1, encoded like an authored `0xRRGGBB` (3000 K
reads `0xFFC376`, 10000 K `0xBFD5FF`). A star's temperature decides one thing
only, the colour of the light it casts; a star without a temperature casts
white. The compositor
submits no star field; the renderer's batched star field is compiled out
(`#ifdef STARFIELD`) and kept for reference until stars in space return with
the shader work.

**Seeing a star is not being lit by one.** The two tests are unrelated. A star
is a light source only while the eye is inside a star system that holds it: at
interstellar range even the nearest star illuminates nothing, however plainly
its disk shows -- we see a sky full of stars, and not one of them lights
anything in this solar system. The walk gathers a light for every resident star
(`LIGHT_BUILD::pNode_Star` names it); after the walk, `Lights_Star_Cull` keeps
a star's light only when one of the star systems above it holds the eye, tested
against the walk's frames with `Frame_Inside` -- the same ellipsoid test, eye
and frames that decide which way is up. It is decided after the walk, never
during it, because the walk's order says nothing about containment (in an
inverted walk a star can be reached before its own system). Every star a star
system holds lights it together, sub-star systems included; in Alpha Centauri
that is three point lights, two of which do next to nothing, which is correct
and costs one light each. A star outside the eye's star systems still draws
its disk and its label, and gathers its sphere for the anchor and the altitude.
The practical effect is that no view has more than a handful of star lights,
where a galaxy of resident stars would otherwise submit one per star and
overrun Filament's `CONFIG_MAX_LIGHT_COUNT` of 255.

**Rings.** A debris body sitting directly on a planet or moon body is a ring
(`MAP_OBJECT_CELESTIAL::Ring` gives its inner and outer radii). Traversal
gathers a `RING_BUILD` (the ring node, its world frame, whose XY plane is the
body's equator, and the radii). At the flatten seam a ring at least
`SPHERE_MIN_PX` across (held until it falls under `PIXEL_GATE_HYSTERESIS` of
that) asks the resource manager for its texture (a radial strip), and once it
has it becomes a mesh: the ring cache holds a unit annulus (`GenerateUnitRing`,
`RING_SLICES = 512`, rebuilt only when the inner/outer ratio changes), scaled
to the outer radius in the node's frame, lit, double-sided, alpha-blended, with
the texture clamped. It joins the model draws (`MESH_BUILD`) and is submitted
with them.

**Guides.** Two flags, read once per frame, draw developer guides.

*Body guides* (`ENGINE::CONFIG::bGuides_Body`): every celestial surface emits
curves showing its body frame: the three axes (X red, Y green, Z blue), the
equator (yellow), the longitude 0 and 180 half-meridians (cyan, magenta), and
a light-orange line toward the barycenter the body orbits: the origin of the frame
its nearest orbiting ancestor moves in (Earth -> the solar-system root; the
Moon -> Earth's planet system, whether the orbit sits on the Moon or on a moon
system). They follow the surface's ellipsoid (its three semi-axes): the rings
sit `GUIDE_SURFACE_LIFT` x it, and each line runs from the centre to
`GUIDE_AXIS_EXTEND` x the surface's radius along it. Orbit fields on the
surface itself are ignored. Every system that
carries a counterweight also emits one light-orange line along its +Z through
its origin, which the counterweight makes its barycenter, its bound (or,
without one, its measured extent) each way.

*Orbit guides* (`ENGINE::CONFIG::bGuides_Orbit`): every orbit whose system's
parent is a star system (planets, and the comets and asteroids directly under
a star; a planet's moons are left out, since a hundred of them would bury it in
lines) emits lines in its orbit plane's frame, which no node carries (a
system takes its parent's axes; the orbit's orientation is `OrbitOrientation`,
the frame its trail is drawn in). With the occupied focus F (the primary's
centre: the elements are primary-centric), semi-major axis a, semi-minor b and
c = a e: the major axis, the orbit's +X, from apoapsis through both foci to
periapsis (light red); the orbit's +Y through F, the latus rectum, b^2 / a each
way (light green); the minor axis, parallel to it through the ellipse's centre
(light yellow); and the orbit's normal, +Z, through F, a each way (light blue).
When the system's body (its star, planet, moon or debris child) has a spin
axis tilted to the orbit, two more lines through F run from the ellipse to the
ellipse: the equinox line, where the body's equator crosses the orbit plane
(spin axis x orbit normal, light cyan), and the solstice line at right angles
to it in the plane (light magenta). Their four ends are where the body is at
its equinoxes and solstices. They are taken from the trail's own ellipse,
frame and spread (periapsis at eccentric anomaly 0, apoapsis at pi, the minor
axis's ends at +-pi/2; `Guide_Lines`) and fade in and out with the trail
(`Orbit_Fade`). Every such orbit shares its star as the focus, so all of them
at once is a starburst of lines through the star: one orbit is drawn at a
time, the one whose system is nearest the eye (`Guides_Orbit_Nearest`),
standing in for selecting an orbit.

Traversal records one `GUIDE_BUILD` per surface (metres, unit axes, true
radius), per system (`bSystem`: the barycenter, the system's axes, its bound;
keyed by `Node_Key` slot 7, apart from its orbit's slots 1-6) and per orbit
(`bOrbit`: the focus, the orbit's axes, a and b as drawn, and with `bEquinox`
the equinox direction); `Guides_Build` turns it into curves at the flatten
seam, with the rings just above the sphere. Every guide is `GUIDE_WIDTH_PX = 1`
pixel wide: each point's tube radius is half that width in radians (from the
pixels per radian) times its distance from the eye. The tube interpolates the
radius between points, so a long span next to the eye would swell into a
wedge; each line's points (`Guide_Line_Points`: a body's axes and barycenter
line, a system's or orbit's lines) are halved toward its origin and toward its
point nearest the eye, and each ring's (`Guide_Arc_Points`) toward its point
nearest the eye, `GUIDE_HALVINGS = 24` times. A system's line is drawn once its
length passes the guide pixel gate, an orbit's lines once its major axis does.
Guides follow the pixel gate and the atmosphere rule above. The surface cache
keeps the guides as last built (world metres); they are rebuilt only once the
centre's motion, the axes' turn, the reach's change (`Guide_Reach`) or the
camera's move would change them by `GUIDE_ERROR_PX = 0.5` on screen
(`Guide_Error`), judged at the guides' nearest distance to the camera
(`Guide_Near`: the eye's distance to the nearest line or ring), and otherwise
re-emitted from the cache, placed relative to the camera.

**Compass.** With `VIEWPORT::Compass`, which is each tab's own, `Compass_Build` adds a level ring
ahead of the eye and below it, so it turns as the camera does. Its center keeps its
place on screen, where the ring, when it is a full circle, is as far from the bottom
of the view as the HUD's top buttons are from the top (`HUD::Inset`). A red needle points north, and ticks mark the other three
points. Inside a body north is toward its +Z pole along the ground; elsewhere, and
where the pole is straight up or down, it is the up frame's +Y. It is made of
curves (`COMPASS_WIDTH_PX = 2`), and its place and size are shares of half the
view's height, so the zoom does not change them. Its distance is 1 m, or
`COMPASS_PRECISION` of the eye's distance from the submit origin when that is more,
since its points are submitted as floats.

**Labels.** With `ENGINE::CONFIG::bLabels_Body`, each body shows its name in
Inter Light (`LABEL_FONT_PX = 13`) over a 1 px tick (`LABEL_TICK_PX = 12`
long) that starts `LABEL_GAP_PX = 3` above the top of its drawn disk, the same
size on screen at any distance. Traversal records a `LABEL_BUILD` for every
orbiting system that gathers a trail (its body's name, or while the body is
not streamed in, the system's name without " System"), for every satellite
system with no orbit (named the same way, and fading as a trail there would),
for every star, and
for every region from a star system up to a supercluster (by its name; an
attached fabric's root is labelled by its attachment point). A region is
subtype 0 (or 255, an attachment point); any other subtype is a sub-object,
such as a star subsystem, and is neither labelled nor a region that holds
anything for labels (it still says which way is up). A label shows in
`LABEL_FADE_STEPS = 8` steps. The fade is a colour, not a transparency: text
and tick are grey, from `LABEL_GREY_DIM` (`#111111`, the first step) to
`LABEL_GREY_FULL` (`#AAAAAA`, full strength), and the text's alpha is only the
glyphs' coverage. A label's step is its strength times `LABEL_FADE_STEPS`,
rounded up. A label is as bright as its object looks large, its bound over
its distance from the camera, and inside the container that holds its object
it is never hidden: `Inside_Fade` (see the trail strength above) keeps it at
step 3 (grey about `#3C3C3C`) or above. Outside that container a small
object's label can be hidden. A star's label is always full. A moon's or a
satellite's label shows as strongly as its trail (`Orbit_Fade`), so exactly
when the trail does. Every other label, a region's and a planet's or a
comet's in a star system, is shown only inside its region (below), at
`Inside_Fade`. A star system's bound of 1.8e13 m reads about 0.88 at 10
light-years, 0.75 at 100 and 0.56 at 1,000; from Earth, Jupiter's system is
full, Mercury's about 0.75 and the comets' at the floor. From star systems
up, only what the camera's own
regions hold is labelled: a label shows only when the nearest region holding
its node (`Label_Region`, by `Region_Key`) also holds the camera, and a region
that holds the camera is not labelled. A region holds the camera when its
bound does (`Frame_Inside`; the regions are gathered with the up frames as
`FRAME_BUILD`), and the universe always does. So from inside the Solar System
Alpha Centauri is one label, not its three stars, and another galaxy is one
label, not what it holds. Labels never drop as a body grows, and none show
inside an atmosphere, like the trails.
`Labels_Build` places each at the flatten seam: at its body's drawn sphere
(the star minimum included), or without one at its system's position as a
point; the disk's top is the upper tangent to the ellipsoid in the plane
through the eye holding the screen's up. How far the ellipsoid reaches toward
that tangent depends on the tangent, so it is refined from the line through
the centre (`LABEL_TANGENT_PASSES`). The label is a panel quad (`PANEL_DATA`,
linear filter, straight alpha; Halogen's unlit blend premultiplies it) its
name's own size in pixels with its edges on pixel boundaries, and the tick a
curve, both at the body's depth, so nearer things hide them. Both keys are the
label's `Node_Key` with `LABEL_KEY` (bit 63) set, apart from every node key
and object index; labels are not in `aPanelBuild`, so the pointer ray never
hits one. The label cache (`COMPOSITOR_STATE::m_mapLabel`) keeps each name as
drawn into pixels by a `UI_PANEL` made only in a frame that needs one
(`Label_Raster`: a `LABEL_RASTER_W` x `LABEL_HEIGHT_PX` document, cut to the
name's width) and the faded copy submitted, rewritten under a new serial when
the fade step changes. At most `LABEL_RASTER_BUDGET = 8` names are drawn a
frame; a label leaves the cache in the first frame that does not gather it.

**Resources.** The compositor never opens a file. Each frame it asks the
engine's `RESOURCE_MANAGER` (`src/sneeze/resource/Resource.md`) for the
resources of the nodes big enough to draw, under one `RESOURCE_HOLD` per node
and slot in `COMPOSITOR_STATE::m_mapHold` (keyed by `Node_Key`: slot 0 the
node's resource, 1 its VRMA, 2 the retarget). An ask returns null until the
resource is built, and the frame carries on without it; nothing stands in for
it. After `EndFrame`, when the renderer has copied what it draws, the holds not
asked for this frame are released and `Frame_End` lets the manager free what
has gone unused long enough. `VIEWPORT::Deactivate` releases every hold.
"Big enough" depends only on size and distance, never on view direction:

- A body's surface asks for its resource once its sphere passes the sphere
  pixel gate (a star's always). It is drawn only when the resource is an
  image, a star's no differently from a planet's (see "Stars"). The surface is
  also gathered as a model (below), which draws the resource when it is a
  model or a tileset.
- A ring asks for its texture as described under "Rings".
- Any other node with a resource (or a model of its own) is gathered as a
  `MODEL_BUILD` with its bound radius in metres: the distance from its origin
  to a top corner of its `Bound` box, which stands on the origin (the largest
  semi-axis for a celestial node or a cylindrical or geodetic mantle). A node
  without a bound is
  guessed from its nearest ancestor that has one: `RESOURCE_GUESS_FILL` (0.5)
  of that bound divided by the cube root of the ancestor's child count; with
  nothing above it either, it is always asked for. After the walk,
  `Model_Emit` asks for it once it spans `MODEL_MIN_PX` (1) and keeps it until
  it falls under `PIXEL_GATE_HYSTERESIS` of that.

**Models.** A node whose world scale is zero draws nothing; fabrics hide a
mesh that way, and a node-owned model would otherwise skip the size gate.
Once a node's resource comes back as a model (or it has its own,
`NODE::Model_Own`), `Model_Emit` asks for any `"vrma"` supplementary and its
retarget, binds them with `NODE::Model_Bind` (a new model raises
`VIEWPORT::Mesh_Notify` and is posed from the next frame), calls
`Animation_Tick`, and emits one `MESH_BUILD` per draw, whatever the node's
class, composing each draw's model-internal transform under the node's world
frame. The model's bounding sphere extends `dMaxReach`, so models are emitted
before the frame's reach is taken. A node whose resource is a texture, or
not yet built, draws nothing. Nodes whose resource reference begins with
`"action:"` (e.g. `action://collider`) have no `Resource_Url` and never carry
geometry -- they are invisible helpers, and skipping them also keeps a giant
collider (e.g. DFW's multi-km "Sector Floor Collider") from dominating
`dMaxReach`. A glTF 2.1 `externalAsset` uri is not part of that load. After the
model's own draws, each one is asked for under `m_mapHold_External` and, once
built, its meshes are drawn at the node's instance transform. A node with a
bounding sphere is asked for only once that sphere spans `MODEL_MIN_PX`;
without one it is asked for with the model. A url already being loaded above
it, or a chain deeper than 8, is skipped; one model node asks for at most
`EXTERNAL_FETCH_MAX` (1024) external assets a frame over all depths. The
authored bounding sphere only gates the ask; reach grows only from what has
built. A built child's draw indices come from its slot's path in the model
tree, so a child arriving late renumbers no other. A packaged external asset
is already in the model's draws.

**3D Tiles.** When the node's resource comes back as a `kRESOURCE_KIND_TILESET`,
`Tileset_Emit` walks it with `Tileset_Select` instead of drawing one model.
The test is Cesium's base screen-space error: geometric error, scaled into
world metres, times `dPixelPerRad`, divided by the distance. The distance is
the eye's gap to the tile's bounding volume, and at least the eye's altitude
above the surface ellipsoid of the body the node sits on (the surface child's
bound, or the body's own when it has no surface child). Inside a volume the
gap is 0, which would refine to the leaves from any height; the altitude holds
the coarser tile until the eye is nearer the ground. On the ground the
altitude is 0, so the leaves are selected. With no body in this frame's walk
the altitude is not applied. The cutoff is the tab's `m_dTile_Sse`:
`TILESET_SSE_MAX` (32), raised while memory is short (below). A 2.0 tileset's geometric error is already metres and is not
scaled, and the tileset's own error hides the whole tree while it is at or
under that cutoff. Above the cutoff the tile refines. A
finer level that is already loaded stays until the error falls under half of
that (`TILESET_SSE_HYSTERESIS`). Once it has, those finer tiles are not
drawn, and the coarser tile is requested so it can take their place. Leaving
them up until the coarser model reloaded kept the near-ground set on screen
for the whole trip back out.
A tile whose bounding sphere lies outside the view frustum (`Tile_Frustum`:
the four sides and a near plane through the eye, widened on every side by
`TILE_FRUSTUM_PAD` (a quarter) of the half field of view, about 7.5 degrees at
the default zoom, so a tile starts loading before a turn brings it in; the pad
narrows as the view zooms in) is skipped: it asks for
nothing and counts as drawn, so its parent still refines to the children in
view. The compositor gives the selection an occluder (`Body_Occluder`): a
sphere about the tileset origin that lies inside the body the node sits on,
`TILESET_OCCLUDER_MARGIN` (0.99) of the smallest semi-axis of that body's
surface bound (its own bound when it has no surface child), found by walking
up through parents and attachment points. In a tileset whose root wraps the
body (root sphere at least 90% of the occluder's radius, centred within 10%
of the tileset origin), a sphere that lies wholly behind the plane through
the eye's tangent points on the occluder and wholly inside the cone of
those lines is skipped the same way, so a far-side sibling is not fetched
and cannot keep a coarse shell on screen. A tile standing higher than the
eye, or beside the occluder's limb, is kept. A node on no body, any other
tileset, and an eye inside the occluder have no horizon test.
`REPLACE` draws the children once every one of them can be drawn, and only
this tile's content until then, never the parent together with part of its
children: the level on screen stays until the next one has arrived. A child
just outside the view (but not past the horizon) has its own content asked
for too, at `TILESET_SIBLING_PRIORITY` plus its distance so it loads after
everything in view, and is not drawn: like 3DTilesRendererJS's
`loadSiblings`, a turn then finds it loaded instead of uncovering a hole.
A sibling load counts against the frame's load slots, after the tiles in view.
This tile's content is asked for while its children are drawn and the
renderer is still admitting them, so it stays loaded underneath them: a child
that has not arrived falls back one level, not to a continent-sized ancestor.
Once those children have been admitted, the parent is no longer asked for.
Google's coarsest tiles bulge up to about 27 km above the ellipsoid, so from
near the ground only their edges face the eye.

The renderer admits only a few new meshes a frame, so a tile can be ready
before it is on screen. A tile that was drawn and is no longer selected stays
drawn for `TILESET_LINGER_FRAMES` (32) frames, or up to
`TILESET_LINGER_STREAM_FRAMES` (1800) while a tile the selection draws is not
yet on screen (`RENDERER::Mesh_Shown`), so a heavy fabric upload holding the
queue does not open the ground. A replaced tile that never reached the screen
does not linger. A selected tile not yet on screen is not refined past
(`Tileset_Select`'s `fnShown`, for up to `TILESET_SHOW_WAIT_FRAMES`), so what
stands in for a level on its way is its parent, never an older, much coarser
tile. Tile draws are flagged `bTile` and the renderer admits them ahead of
other meshes. A lingering tile is drawn on the tileset node's
current transform so a turning or rescaled parent carries it along, lowered
towards the tileset origin by `TILESET_LINGER_DROP_FRAC` (0.001) of its own
radius as it is now, and at least `TILESET_LINGER_DROP_MIN_M` (0.15 m) and
at most `TILESET_LINGER_DROP_MAX_M` (1.5 m), in world units. The lowering
scales the whole tile about the origin so its centre moves by exactly that
drop, whatever the size of the body; a tile within two drops of the origin
stays put. Where its replacement has
appeared that covers it, and the two surfaces are far enough apart not to
flicker against each other. `ADD`
draws this tile as well. A tile with children and no
content refines even when the error is already small, so an empty ancestor
does not hide the GLBs under it. A content URL that is itself a tileset is
walked the same way. Content URLs are resolved with `UrlResolve::Resolve_Tile`,
which also keeps the base's `session` and `key` query parameters on a
same-origin result that does not name them (Google's tiles reject a request
without either); no other URL is changed this way. Content is asked for as
`kRESOURCE_READ_TILE`, so it is lit by the scene's lights even where its
materials say unlit, as photogrammetry's do (their daylight is baked in): a
planet's ground is lit by its star. The mesh normals used for that are the
direction from the body's centre through each vertex, not the triangle
normals, so adjacent facets and the vertical skirts at tile edges take the
same light.

A resident node may carry a `Cut`: a convex XY ring, optional inner rings, and
a local +Z band. The walk gathers those cuts with the node's world frame.
After the walk, each tile draw whose bounds overlap a cut is clipped on the
CPU (`Cut_Mesh`): triangles outside stay, triangles inside are dropped, and
triangles that cross the prism are split, with position, normal, and UVs
interpolated. Inner rings restore the part of the draw that lies inside them.
The clipped buffers stay on the tile hold while the tile's pose relative to
each cut, and the cuts themselves, stay the same, because the renderer keys
geometry by pointer. A parent that turns, such as Earth, moves the tile and
the cut together, so the relative pose holds and the clip is reused. Coarse
parents and lingering tiles are clipped too, so an unclipped parent cannot
fill the hole. When a cut appears or changes, tiles already on screen are
re-clipped at most `TILESET_CUT_PER_FRAME` (4) touched tiles a frame and keep
their current draw until then; a tile not yet on screen is clipped at once so
it never uploads twice. The replacement mesh is an ordinary model draw and is not
clipped. Stored tile models stay uncut.

Holds live in `m_mapHold_Tile`, per node and then per URL, each with its
meshes' renderer slots (`TILE_HOLD::aDrawIx`) and when the selection last
asked for it. A URL the node already holds is asked again every frame it is
selected. Any other becomes a candidate with its priority (the eye's distance
to the tile's volume); after the walk, candidates start nearest first while
fewer than `TILESET_LOAD_MAX` (20) of the node's holds are loading for this
frame. A failed load does not count, and neither does one the selection has
turned away from. A prefetched sibling does count, so tiles in view take the
slots first and only the nearest siblings start. Those turned-away loads are
still polled so they land or are dropped on their own. A hold still loading
that has not been asked for in `TILESET_HOLD_KEEP_SEC` (5) is released, which
drops its load. Loaded holds the selection does not draw are kept, up to
`TILESET_HOLD_SPARE` (2048) per node with the least recently asked released
first, so turning or stepping back draws them again without reopening the
file. Once the replacement tiles are drawn and the renderer has admitted
them, a parent kept underneath is no longer asked for and joins that spare
set. Spare holds are also released, oldest first, while the tile models this
viewport holds exceed `TILESET_MEMORY_MAX_MB` (512). The cap never releases a
tile asked for in the frame, so what the selection asks for is kept under
`TILESET_MEMORY_SELECT_MB` (384) instead (`Tile_Sse_Adjust`): the bytes of the
holds each tileset node asks for that frame (drawn, loading in view, and
parents kept under their children; lingering tiles aside) are summed into
`m_nTile_Bytes_Select`, and while they exceed it the cutoff rises by
`TILESET_SSE_RAISE` (1.05) a frame, up to `TILESET_SSE_CEILING` (256), so the
view settles a level coarser rather than the cap releasing tiles it still
needs and the selection falling back to their ancestors. Under half of it the
cutoff eases back by `TILESET_SSE_EASE` (0.98) toward `TILESET_SSE_MAX`
(Cesium's memory-adjusted screen-space error). A new scene starts at
`TILESET_SSE_MAX`. A returned model
is drawn under the node's world frame times the tile's accumulated transform,
with its own Y-up conversion still inside the model. `asset.gltfUpAxis` `"Z"`
cancels that conversion. The tileset's root volume extends `dMaxReach` before
any GLB has arrived. i3dm, pnts, cmpt, and implicit tiling are not drawn.

**Panels.** Each `MAP_OBJECT_PANEL` node draws from the CPU pixels it already
holds. When the document is dirty, the raster size changed, or a live
`camera://` texture is open, the walk posts `NODE::Panel_Want` and a RESOURCE
agent runs `UI_PANEL::Render`. One raster runs at a time, so the fabric can
still set panel sources while the rest wait. A panel still waiting for its first draw is
left undrawn until a later frame; a panel that already has pixels keeps
showing them until the new raster publishes. After `EndFrame` the previous
pixel buffers are retired. The walk then emits a `PANEL_DATA` (transform + pixel buffer + `nSerial` + `qwObjectIx`, the
node's composed OBJECTIX that gives the renderer a stable identity for the panel)
the renderer draws as an
unlit textured quad (see `Ui_Context.md`, `Scene.md`, `Viewport.md`). A panel
follows the bounds rule: it faces local `+X`, is `Bound.y` wide and `Bound.z`
tall in metres times the accumulated world-matrix scale, and stands on its
origin (the middle of its bottom edge). Like any bounded node it extends
`dMaxReach`. `Panel_Typing` gives the panel whose field has the focus the
keystrokes the viewport has queued, takes the focus away when a press lands
anywhere else, and reports the field to the viewport, placed where the press was.
Raster size and billboard come from `PANEL_PROPERTIES` on the node
(see `Scene.md`). `Panel_Axes` turns it: billboard `0` stays upright along the
current up and turns about it toward the eye; `1` turns about its origin until
the normal from its centre meets the eye, up along the camera's screen up; `2`
keeps the node's rotation. The anchor is the node translation in real metres,
made submit-relative with the rest of the scene; the quad is centred half its
height above it, and the pointer ray is tested against that same quad.

**Lighting.** The compositor produces two kinds of light. **Placed lights**
(point/spot): `TraverseNode` gathers a `LIGHT_BUILD` from every `STAR` celestial
node (a point light at the star's world position, in its temperature's colour,
kept only when a star system holding it holds the eye; see "Stars" and "Seeing
a star is not being lit by one") and every explicit `MAP_OBJECT_LIGHT` node (see `Scene.md`). A
light node's colour comes from `Properties.Light.fColor`, its intensity from
`Properties.Light.fBrightness`, and its subtype selects point or spot. A placed
light's position is a real metre world position (1:1, no render scale). A spot
additionally aims along the node's local +X (rotated by its world frame) with a
cone from `fOpeningAngle`/`fFalloffAngle`.
These are pushed with `RENDERER::SetLights`. **Scene-global** ambient and
directional ("sun") are *not* light nodes — they are scene properties authored in
the primary fabric's `"Primary"` block, read straight off the `SCENE`
(`SCENE::Ambient` / `SCENE::Directional`) and pushed with
`RENDERER::SetSceneLighting`, so a local node can never alter global illumination.
Before that push, the ambient's intensity is replaced by the tab's
(`VIEWPORT::Ambient`, 0 to 1) times `AMBIENT_RADIANCE_MAX = 0.5`, keeping the
fabric-authored colour. The renderer ambient is Halogen's indirect-light
intensity at unit exposure, where 1.0 alone lights a white surface to full
display white; 0.5 is the brightest useful setting, so the tab's 1.0 maps to it.

*Intensity invariance.* A point light's `1/r^2` falloff means distances matter, so
a light authored inside a scaled embed must be compensated to keep illumination
constant. Each `LIGHT_BUILD` records `dWorldScale` (the average of its world
frame's upper-3x3 column norms); at the seam a compensated point light's intensity
is multiplied by `dWorldScale^2`, so a light authored at unit scale illuminates
identically however the fabric is embedded/scaled. No render scale is involved.
The engine-generated **star** light is a special case (`bStar`): everything
renders 1:1, so its planets sit AU (~1e11 m) away and a fixed intensity would fall
to nothing. At the flatten seam its intensity is set from the camera's distance
`d` to the star, clamped to `[1, STAR_REF_MAX = 1e13]` metres: `I = E * d^2`,
with `E = E0 * (STAR_REF_AU / d)^STAR_FALLOFF` and `E0 = fIntensity * STAR_GAIN`
(`STAR_GAIN = 35.0`, `STAR_REF_AU` = 1 AU, `STAR_FALLOFF = 0.5`). With the
Sun's `fIntensity` (0.09), `E0` is about pi lux: under Filament's diffuse
shading (albedo / pi, exposure 1), a surface facing the Sun from Earth's
distance shows in its texture's own colour. The `d^2`
cancels the `1/r^2` at the camera, so bodies near the camera, the only ones big
enough to see, are lit at `E`: `E0` at Earth's distance, about two fifths of
that at Jupiter, a third at Saturn and a sixth at Pluto. The true inverse square (a power of 2) would leave the
outer planets black under Halogen's fixed exposure. The distance changes smoothly,
so the light never jumps. The ceiling keeps a star seen from galaxy scale from
overflowing float32. See `Viewport.md` "Lighting" for the ANARI side.

*Global promotion and radius.* A star light is always `bGlobal` (it bypasses
Filament's froxel culling and lights every fragment). Any other placed light is
promoted to global when its distance from the camera exceeds
`GLOBAL_LIGHT_PROMOTE_M = 10000` metres, beyond which the froxel grid is
unreliable. Promotion changes nothing on screen: every placed light except a
star gets the same radius either way, the distance at which its light drops to
`LIGHT_REACH_LUX = 1` lux, `fRadius = sqrt (I / LIGHT_REACH_LUX)` (at least
`LIGHT_REACH_MIN_M = 1` m): 10 cd reaches about 3 m, 100,000 cd about 300 m,
10,000,000 cd about 3 km. The radius also sizes the light's shadow-map depth
range, so it must stay tight; Halogen's own derived radius for a bright light
(about 100 km for 10,000,000 cd) leaves the shadow map no precision and the
ground shadows itself black. A star gets `fRadius = 0`, letting Halogen derive
a scene-spanning radius from its intensity.

**Backdrop.** After the draw lists are built, the compositor calls
`SCENE::Background_Consume` and, only when the colour changed, pushes it to
`RENDERER::SetBackground` (see `Scene.md` "Backdrop").

### AGENT::FETCH

Checks `IsFetch()`: if true, performs the fetch; if false (notify-only), skips
network work. A `file://` URL is read by `Execute_Local` through the job's
`LOCAL_SCOPE` (GET and HEAD only; HTTP 200 on success, 404 when the file is
missing). Any other URL is a blocking curl download with SRI hash verification,
limited to `http` and `https`. Curl progress callback checks `IsCancelled()` to
abort in-flight downloads.

## Files

| File | Contents |
|------|----------|
| `Control.h` | All declarations: IJOB, JOB_FETCH, JOB_SCRUB, JOB_COMPOSITOR, JOB_RESOURCE, POOL, POOL_QUEUE, POOL_CYCLE, CONTROL, AGENT + derived |
| `Control.cpp` | CONTROL implementation, pool factory table, metronome |
| `Pool.cpp` | POOL base class |
| `Pool_Queue.cpp` | POOL_QUEUE template + explicit instantiations |
| `Pool_Cycle.cpp` | POOL_CYCLE (perpetual compositor pool) |
| `Agent.cpp` | AGENT base class |
| `Compositor.cpp` | AGENT::COMPOSITOR (render loop, state machine) |
| `Scrub.cpp` | AGENT::SCRUB (disk cleanup) |
| `Fetch.cpp` | AGENT::FETCH (HTTP downloads) |
| `AgentTimer.cpp` | AGENT::TIMER (fires due guest timers via WASM_TIMERS) |
| `AgentNetwork.cpp` | AGENT::NETWORK (delivers guest network events via WASM_NETWORK) |
| `AgentC.cpp` | AGENT::C (placeholder; pooled at 30 Hz, does no work) |
| `AgentResource.cpp` | AGENT::RESOURCE (runs RESOURCE_MANAGER steps) |
| `IJob.cpp` | IJOB base (Cancel/IsCancelled/Complete) |
