# Snow (`snow`)

Lightweight, pure-C fixed-point (`Q8.8`) falling snow overlay for **DJI Goggles 3** (`tinkerglass` schema-3 mod, `zv902` / `01.00.1600`).

Snowflakes drift across the goggles interface at a smooth **20 fps** with multi-layer parallax and sinusoidal wind gusts, accumulate into smooth rounded snowdrifts on the top edges of windows, cards, menus, and text lines, and **instantly shear off into tumbling avalanche clumps** when a window closes, moves, or you press **Shake / Clear snow**.

## Live Screenshots (DJI Goggles 3)

| Home Screen (DJI Toast & Capsule Drifts) | Console `Mods / Snow` Page (Window + Text Drifts) |
|---|---|
| ![Home Screen](docs/goggles_v5_home.png) | ![Mods Snow Page](docs/goggles_v5_snow_page.png) |

| Window Close Avalanche (Zero Ghost Pixels) |
|---|
| ![Window Close Avalanche](docs/goggles_v5_after_close.png) |

## Features

- **Fixed-Point Parallax Physics (`snow_sim.c`):** Pure integer C11 (`Q8.8` coordinates, 65-entry sine LUT, zero floating-point, zero `libm`, zero dynamic heap allocations) with 3 depth layers, gentle sway, and sinusoidal wind gusts.
- **Smooth Snowdrift Accumulation:** Independent height profiles on up to 64 active shelves with 5-column soft mounding, natural angle-of-repose relaxation (~26° max slope), and rounded edge tapering.
- **Window-Close & Move Avalanche:** Closing, moving, or shrinking a window or text shelf immediately converts its accumulated snow cap into gravity-accelerated clumps distributed proportionally across the shelf width, which can re-land on lower cards or fall off-screen.
- **100% Input Passthrough:** Never registers Embedded Wizard widgets, never steals focus, and never touches `evdev`, `keyfilter`, or `overlay.lock`.
- **Zero Flash / eMMC Writes:** All simulation state, patch buffers, and `Shake / Clear snow` control IPC (`\0tg.snow.ctl` abstract-namespace `AF_UNIX` `SOCK_DGRAM`) stay strictly in RAM.

## Architecture

### Direct `gfx0` Scanout Front-Buffer Patching (`snow_patch.c`)
Measured on DJI Goggles 3 (`fw 01.00.1600`):
- The VOP display controller exposes no hardware plane scaling (`duss_hal_display_plane_scale_set` returns `-1001`), and `gfx0` (plane 5, `order 2`) is already the topmost hardware plane.
- Embedded Wizard `ViewsImage` scaling (`ViewsImageAlignmentStretchToFill`) falls back to CPU bilinear warp (~230 ms/frame, ~4.3 fps).
- Even 1:1 full-screen `CoreRoot` invalidation forces EW to software-recomposite DJI's 1920×1080 UI into uncached ION `dmabuf` (~115–130 ms/frame, ~85–87% `ew_gui_thread` CPU).

To eliminate UI lag completely:
- `snow.so` never calls `CoreGroup__InvalidateArea` (**0 EW redraws** triggered by snow).
- On `ew_gui_thread` (`20 fps` via `core.display->ui_post()`), `snow_patch_stamp()` saves and alpha-blends only the ~1,400–5,000 pixels actually touched by snowflakes and drifts directly onto `gfx0`'s active `dmabuf`, tracking double-buffer flips via `CoreRoot__DoesNeedUpdate` + a 64-point buffer hash and frame counter.
- Before any EW UI redraw (`CoreRoot__DoesNeedUpdate` returning non-zero / `CoreRoot__BeginUpdate`) and whenever Snow is disabled or hidden, `snow_patch_restore()` restores every touched pixel in reverse order bit-for-bit so EW always renders onto a clean framebuffer.

### Hybrid Shelf Detection (`snow_mask.c` + `ew_walk_bfs`)
1. **Clean pixel alpha + luminance scan (`snow_mask_scan_bgra`):** Read-only `mmap` of `$TG_RUN_ROOT/display/popup` and `$TG_RUN_ROOT/display/overlay` on the worker thread (seqlocked `tg_popup_hdr`, rescanned only when `seq` changes). Detects outer rounded window edges (alpha transition) and internal headers/text lines (2×2 max-luminance contrast step with vertical glyph-stroke deduplication).
2. **Bounded BFS EW filter + clean-FB edge verification (`ew_walk_bfs` + `shelf_has_visible_edge`):** Throttled to ~3 Hz only on `core.display->frames()` advance. Traverses `CoreRoot` breadth-first and emits shelves strictly for 13 verified DJI menu/dialog/toast/card classes plus visible `ViewsText` descendants inside those panels, then verifies each candidate edge across 8 sample points on the clean framebuffer (<5 µs) to reject invisible transparent layout containers in open sky.

## Measured Performance on DJI Goggles 3 (`01.00.1600`)

Measured over 4-second windows on live hardware (`enabled=1`):

| Metric | Snow OFF (baseline) | Before (`1920×1080` EW `ViewsImage`) | After (`snow_patch` @ 20 fps) |
|---|---:|---:|---:|
| **`dji_glasses` total CPU** | 10% | 93% | **12%** |
| **`ew_gui_thread` CPU** | 3% | 85% | **5%** (+2% vs idle) |
| **Effective snow FPS** | — | ~7–8 fps | **19.9 fps** |
| **UI-thread work per frame** | 0 µs | ~500 µs + ~120 ms EW redraw | **310–410 µs** (0 EW redraws) |
| **Home screen phantom sky shelves** | — | 13+ | **0** (only visible cards) |

## Live Settings (`mod.json`)

All settings apply immediately without reloading the goggles UI (`More → tinkerglass → Mods → Snow`):

| Setting | Type | Options / Behavior |
|---|---|---|
| **Shake / Clear snow** | Action (`snow_ctl shake`) | Dislodges all accumulated drifts into falling clumps via RAM-only `\0tg.snow.ctl` socket |
| **Snow** | Toggle (`live`) | `On` / `Off` |
| **Density** | Choice (`live`) | `Light` / `Normal` / `Blizzard` |
| **Wind** | Choice (`live`) | `Calm` / `Breeze` / `Gusts` |
| **Accumulation** | Choice (`live`) | `Off` / `Low` / `High` |

## Installation

### From GitHub Release (tinkerglass Web App or CLI)

Because third-party releases are signed by GitHub Actions build provenance (not a core maintainer key), enable **Developer → Allow untrusted mods** in the tinkerglass web app, or pass `--allow-untrusted` in the CLI:

```sh
# 1. Fetch and verify the release from GitHub
./tg mod fetch https://github.com/kalabayevaltair/tinkerglass-mod-snow

# 2. Try in RAM first (reverted by reboot or `./tg dev push --undo`)
./tg mod plan https://github.com/kalabayevaltair/tinkerglass-mod-snow --temporary --allow-untrusted
./tg mod apply https://github.com/kalabayevaltair/tinkerglass-mod-snow --temporary --allow-untrusted --confirm=<digest>
```

Verify the downloaded `tinkerglass-mod.zip` build provenance with GitHub CLI:

```sh
gh attestation verify tinkerglass-mod.zip \
  --repo kalabayevaltair/tinkerglass-mod-snow \
  --signer-workflow tinkerglass-org/tinkerglass/.github/workflows/mod-release.yml
```

### Local Development Checkout

Place this repository under `tinkerglass/mods-external/snow`, then run from the `tinkerglass/` root:

```sh
# Run host C + TypeScript unit tests (normal + ASan/UBSan)
node --test mods-external/snow/test/snow.test.ts
TG_ASAN=1 node --test mods-external/snow/test/snow.test.ts

# Cross-compile for DJI Goggles 3 (aarch64-linux-android28, fw 01.00.1600)
./tg dev build --only=snow

# Pack standalone schema-3 release archive (out/tinkerglass-mod.zip)
./tg dev pack --dir=mods-external/snow
```

## License

[AGPL-3.0-or-later](LICENSE)
