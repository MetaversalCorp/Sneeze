# Sneeze CI

Linux builds dependencies in parallel tiers, then Sneeze. macOS does the same
dependency order on one runner: each dependency is restored from cache or built
if that cache misses, then Sneeze is compiled in that same job.

## Workflows

- **`build-linux.yml`** - Build Linux. Manual run only. Calls the reusable Linux workflow, then Android. Push and pull request builds use `build-all.yml`
- **`build-all.yml`** - Build All. Push to `openxr-main-merge`, pull requests, and a manual run. Same Linux and Android jobs as Build Linux, and calls `build-macos.yml` so the same run publishes `linux-libs`, `android-libs`, and `macos-libs`
- **`build-platform.yml`** - reusable workflow for Linux; runs the tiered dep build
- **`build-macos.yml`** - macOS build called by `build-all.yml`. One runner restores or builds every dependency in tier order, then compiles Sneeze. A manual run is a one-off rebuild and defaults to `macos-15` and the universal Rust targets. It does not run on its own for a push. Its concurrency group is `Build macOS-<ref>`, separate from the caller, because a called workflow inherits the caller's `github.workflow` name
- **`docs.yml`** — documentation drift check for `docs/` still in this repo (warn-only)

## Documentation

Curated wiki source and live publish moved to **[MetaversalCorp/SneezeDoc](https://github.com/MetaversalCorp/SneezeDoc)**.
That repo owns `docs/**/*.md`, `scripts/publish-wiki.py`, and `.github/workflows/deploy-wiki.yml`
(omb.wiki `/sneeze/...`).

### `docs.yml` (Sneeze — drift check only)

| Job | When | What |
|-----|------|------|
| `docdrift` | PR + push + dispatch | `tools/DocDrift/docdrift.py` (warn-only) |

### Sneezedoc wiki CI

| Workflow | When | What |
|----------|------|------|
| `docs.yml` | PR + push | `publish-wiki.py --dry-run --all` |
| `deploy-wiki.yml` | Push to `main` when `docs/` changes | `publish-wiki.py --all --skip-render` |

**Secrets** (SneezeDoc repo → Settings → Actions): `WIKIJS_API_TOKEN` (`write:pages` + `read:pages`).
Optional: `WIKIJS_GRAPHQL_URL`, `CF_ACCESS_CLIENT_ID`, `CF_ACCESS_CLIENT_SECRET`.

**Cloudflare 403 / error 1010:** If publish fails with `HTTP 403: error code: 1010`, Cloudflare
is blocking GitHub Actions before Wiki.js sees the request. The wiki admin must add a WAF rule
to skip bot checks for `POST /graphql`, or issue a Cloudflare Access service token and store it
in the optional secrets above. This is not a Wiki.js token permissions problem.

**Wiki.js `Forbidden` + `INTERNAL_SERVER_ERROR` on create/update:** This is a permission denial,
not a server fault. Wiki.js `@auth` throws `Error('Forbidden')`, which GraphQL surfaces as
`extensions.code: INTERNAL_SERVER_ERROR`. The mutation never runs. `pages.list` can succeed with
only `read:pages`; create/update need `write:pages`, `manage:pages`, or `manage:system`.

**Full Access API keys are not a special bypass.** Wiki.js signs them with `grp: 1` and loads
the Administrators group's `permissions` array from the database into `req.user.permissions`.
If group id 1 is missing `write:pages` / `manage:system` (or the groups cache is stale after key
creation), Full Access tokens fail create/update even though the UI label says Full Access.
Restart Wiki.js after API key or group changes.

**Wiki.js v2 `6013` on `singleByPath`:** Wiki.js 2.x incorrectly requires `manage:pages` and
`delete:pages` in the `singleByPath` / `single` resolvers (see
[requarks/wiki#3205](https://github.com/requarks/wiki/issues/3205)). `pages.list` works with
`read:pages` only. `publish-wiki.py` indexes paths from `pages.list` for upsert lookups. Create
and update still require `write:pages` on the API group and a matching page rule under `/sneeze`.

Config: Sneezedoc `docs/wiki/publish.json`. Script: Sneezedoc `scripts/publish-wiki.py`.

## Dependency tiers

Deps don't all build in parallel — some depend on others. **Tier membership is
generated** at workflow start from [`deps/dependencies.json`](../deps/dependencies.json)
(longest-path layering) by [`scripts/ci-tier-matrix.py`](../scripts/ci-tier-matrix.py).
There is no hand-maintained dep list in the YAML. Current graph (illustrative):

```
tier0:  roots (asio, boringssl, spirv-headers, filament, anari-sdk, …)
tier1:  curl, halogen, rmlui, spirv-tools, vox, websocketpp, …
tier2:  glslang, socketio, …
tier3:  rmap
tier4:  map
sneeze: needs tier0 .. tier4
```

Re-run `python3 scripts/ci-tier-matrix.py` locally to see the live assignment.
Adding a dep only requires a manifest entry (+ edges); CI picks the tier.

Private deps (`RMAP`, `Map`, and other private Metaversal repos): set repo secret
`DEP_GIT_TOKEN` (PAT with `contents:read`). `build-linux.yml` and `build-all.yml` pass `secrets: inherit`
into `build-platform.yml`, which rewrites `https://github.com/` clones to use the
token before ExternalProject fetch. `build-macos.yml` reads the same secret directly.

## Per-dep CMake files

Each dep is defined in `deps/<dep>.cmake` as a single `ExternalProject_Add`.
`deps/CMakeLists.txt` is the CI entry point: `cmake -S deps -DDEP=<dep> -DLIBS_DIR=<path>`
configures and builds only that one dep. The user-facing root `CMakeLists.txt`
still builds everything (SuperBuild workflow unchanged).

## Sneeze lib build

The `sneeze` job uses `cmake -S src` (NOT the SuperBuild) to build directly
against pre-built deps. Faster — no ExternalProject overhead, no dep update
steps. `src/CMakeLists.txt` uses find modules in `src/cmake/` to locate each
dep under `LIBS_DIR`.

## Caching

Linux: each dep (every tier) is cached per-platform via `actions/cache`. A hit skips the build and still uploads that dep's install tree as an artifact for the `sneeze` job. A miss downloads prior-tier artifacts, builds, and uploads.

macOS: one job walks the same tier order. The cache key is the same shape Linux uses, with the `univ3-` prefix:

`<platform>-<dep>-[<macos univ3- prefix>]<ci-dep-fingerprint.sh hash>`

A hit restores that dep and does not rebuild it. A miss compiles it and saves the cache. There is no per-dep artifact hop; Sneeze is built in the same job against `libs-macos/`.

The fingerprint is the SHA of this dep **and its full transitive closure**: pinned
refs, `git ls-remote` branch tips, each `deps/<name>.cmake` recipe, plus the
shared deps CMake/manifest. So bumping a leaf ref, advancing a branch tip, or
editing an upstream recipe invalidates that dep **and every downstream** cache.

`DEP_GIT_TOKEN` is configured **before** the fingerprint so private MetaversalCorp
branch deps (`rmap`, `map`, `vox`, `sneeze-sdk`, …) resolve tips; without it a
branch tip would fall back to the branch name and fail to invalidate.

## Artifacts

Linux tier jobs upload each dep's install dir as `<platform>-<dep>`. The Linux
`sneeze` job downloads those and arranges them into `libs-linux/`.

The macOS job uploads one `macos-libs` bundle after Sneeze is built.

## Cross-platform specifics

- **Filament host tools** — Android/iOS need matc/resgen etc. from the native
  host build. The Android job waits for Linux tier0 filament to finish and
  downloads its artifact as `filament-host`. iOS likewise depends on macOS.
- **Dir name case** — ExternalProject dirs use the manifest `folder` field
  (e.g. `SPIRV-Headers`). The workflow resolves `versions.<dep>.folder` from
  `dependencies.json` for cache paths and artifact layout.
- **Toolchain path** — `-DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-...` is
  relative to repo root. The sneeze job (`cmake -S src`) rewrites it to
  absolute before passing to cmake.
