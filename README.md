# Snow (`snow`)

Lightweight, pure-C fixed-point (`Q8.8`) falling snow & festive Xmas overlay for **DJI Goggles 3** (`tinkerglass` schema-3 mod, `zv902` / `01.00.1600`).

Snowflakes (or festive pixel-art ornaments, stars, candy canes, and Christmas trees) drift across the goggles UI at a rock-solid **30 fps** with multi-layer parallax, optional **IMU head tracking**, and sinusoidal wind gusts. Snow accumulates into smooth rounded snowdrifts on windows, cards, menus, and text rows, **slides along with menu items when you scroll**, and **shears off into tumbling avalanche clumps** when you close a window, flick rapidly up-down in a menu, shake your head, or press **Shake / Clear snow**.

## Live Screenshots (DJI Goggles 3)

| Xmas Theme (`Mods / Snow`, 30 fps + Drifts) | Stock DJI Menu (Drifts + Focus Tracking) |
|---|---|
| ![Xmas Theme Snow Page](docs/goggles_v110_xmas.png) | ![Stock DJI Settings Menu](docs/goggles_v110_dji_menu.png) |

| Stock DJI Menu Rapid-Scroll Avalanche | Home Screen (DJI Toast & Capsule Drifts) |
|---|---|
| ![Stock DJI Menu Shake Avalanche](docs/goggles_v110_dji_shake.png) | ![Home Screen](docs/goggles_v5_home.png) |

## Features

- **30 fps Fixed-Point Parallax Physics (`snow_sim.c`):** Pure integer C11 (`Q8.8` coordinates, 65-entry sine LUT, compact active-shelf Y-band pruning, zero `libm`, zero dynamic heap allocations) with 3 depth layers, gentle sway, and sinusoidal wind gusts.
- **Smooth Snowdrift Accumulation:** Independent height profiles on up to 64 active shelves with 5-column soft mounding, natural angle-of-repose relaxation (~26° max slope), and rounded edge tapering.
- **Menu Drift Tracking & Rapid-Scroll Shake (tinkerglass + Stock DJI Menus):**
  - Moving focus or slowly scrolling a menu preserves snowdrifts and smoothly shifts them with the matching shelf/row instead of wiping them on every click.
  - Rapid up-down joystick flicking (or fast multi-row scrolling) triggers a playful avalanche with a 1.5 s cooldown so single slow presses stay calm.
  - Closing or moving a window immediately converts its snow cap into gravity-accelerated clumps that can re-land on lower cards or fall off-screen.
- **Optional IMU Head Tracking (`snow_imu.c`, `core.hub` `TG_HUB_TOPIC_IMU`):**
  - Pure-arithmetic relative quaternion (`dq = conj(q_prev) * q_curr`, zero gimbal lock, zero ±180° wrap seam, zero `libm`).
  - **Yaw turn** sweeps particles sideways with strong 3D depth parallax and smooth exponential decay; **roll tilt** gently shifts gravity diagonally; **pitch tilt** modulates fall speed (`0.50×..1.75×`).
  - **Head shake** (brisk left↔right reversal, 1.6 s cooldown) triggers an avalanche across all shelves.
  - Unsubscribes immediately when turned off or when GUI is hidden, and degrades silently with backoff if `core.hub` / IMU is unavailable.
- **Live `Theme: Snow / Xmas` (`snow_sprites.h`):** Toggles instantly between classic snowflakes and festive 7×7 (14×14 px) pixel-art red-gold baubles, golden stars, candy canes, and green Christmas trees rendered with exact bit-for-bit reverse-order pixel restoration.
- **100% Input Passthrough & Zero Flash Writes:** Never registers Embedded Wizard widgets, never steals focus, never touches `evdev` or `overlay.lock`, and keeps all state and `\0tg.snow.ctl` IPC strictly in RAM.

## Architecture

### Direct `gfx0` Scanout Front-Buffer Patching (`snow_patch.c`)
Measured on DJI Goggles 3 (`fw 01.00.1600`):
- The VOP display controller exposes no hardware plane scaling (`duss_hal_display_plane_scale_set` returns `-1001`), and `gfx0` (plane 5, `order 2`) is already the topmost hardware plane.
- Full-screen Embedded Wizard invalidation forces EW to software-recomposite DJI's 1920×1080 UI into uncached ION `dmabuf` (~115–130 ms/frame, ~85% `ew_gui_thread` CPU).

To eliminate UI lag completely:
- `snow.so` never calls `CoreGroup__InvalidateArea` (**0 EW redraws** triggered by snow).
- On `ew_gui_thread` (`30 fps` via nanosecond `ppoll()` worker pacing + `core.display->ui_post()`), `snow_patch_stamp()` performs division-free SWAR alpha blending and row-major `dmabuf` writes for only the touched pixels (~3,800–8,000 px), tracking double-buffer flips via `CoreRoot__DoesNeedUpdate` + a 64-point buffer hash and frame counter.
- Before any EW UI redraw (`CoreRoot__DoesNeedUpdate` returning non-zero / `CoreRoot__BeginUpdate`) and whenever Snow is disabled or hidden, `snow_patch_restore()` restores every touched pixel in reverse order bit-for-bit, then immediately re-stamps when EW finishes (`need == 0`) for zero-blink UI navigation.

### Hybrid Shelf Detection (`snow_mask.c` + `ew_walk_bfs`)
1. **Fast popup pixel scanner (`snow_mask_scan_bgra`):** Read-only `mmap` of `$TG_RUN_ROOT/display/popup` and `$TG_RUN_ROOT/display/overlay` on the worker thread (seqlocked `tg_popup_hdr`, single-stream 1 px/cell scan with row luma cache, ~8 ms, debounced at 100 ms while scrolling and instant on open/close, run strictly after `ui_post` so it never delays frame pacing).
2. **Bounded BFS EW filter + clean-FB verification (`ew_walk_bfs` + `shelf_has_visible_edge`):** Runs on `ew_gui_thread` only when `core.display->frames()` advances (0 µs when idle). Detects 18 verified DJI menu/dialog/toast/card classes (`DuThemedControlsMenu`, `DuCardCard`, dialogs, toasts, capsules) validated against the clean framebuffer, plus visible `CoreVerticalList` rows, `DuThemedControlsMenuItem` items, and focus borders clipped strictly inside verified panels (0 phantom shelves in open sky).

## Measured Performance on DJI Goggles 3 (`01.00.1600`)

Measured live on hardware (`Density=Normal`, `Wind=Breeze`, `Accumulation=High`, `Theme=Xmas`, `Head tracking=On` at 100 Hz IMU):

| Scenario | `dji_glasses` CPU | `ew_gui_thread` CPU | Effective FPS | `ui_us` (`sim` / `patch`) | EW Redraws |
|---|---:|---:|---:|---:|---:|
| Snow OFF (baseline) | 10% | 3% | — | 0 µs | 0 |
| Legacy `1920×1080` EW `ViewsImage` | 93% | 85% | ~7–8 fps | ~500 µs + ~120 ms EW | 1 / frame |
| **`v1.1.0` Home (`Xmas` + 100 Hz IMU)** | **14%** | **5%** | **30.0 fps** | **400–460 µs** (`46` / `360` µs) | **0** |
| **`v1.1.0` Stock DJI Menu (`Xmas` + IMU)** | **15%** | **7%** | **30.0 fps** | **580–660 µs** (`73` / `505` µs) | **0** |
| **`v1.1.0` `Mods / Snow` Popup (`Xmas` + IMU)** | **14%** | **6%** | **29.6–30.0 fps** | **605–690 µs** (`96` / `500` µs) | **0** |

## Live Settings (`mod.json`)

All settings apply immediately without reloading the goggles UI (`More → tinkerglass → Mods → Snow`):

| Setting | Type | Default | Options / Behavior |
|---|---|---|---|
| **Shake / Clear snow** | Action (`snow_ctl shake`) | — | Dislodges all accumulated drifts into falling clumps via RAM-only `\0tg.snow.ctl` socket |
| **Snow** | Toggle (`live`) | `On` | `On` / `Off` |
| **Density** | Choice (`live`) | `Normal` | `Light` / `Normal` / `Blizzard` |
| **Wind** | Choice (`live`) | `Breeze` | `Calm` / `Breeze` / `Gusts` |
| **Accumulation** | Choice (`live`) | `High` | `Off` / `Low` / `High` |
| **Theme** | Choice (`live`) | `Snow` | `Snow` (classic flakes) / `Xmas` (baubles, stars, candy canes, trees) |
| **Head tracking** | Toggle (`live`) | `Off` | Uses `core.hub` IMU for yaw parallax sway, roll gravity tilt, pitch speed modulation, and shake-to-avalanche |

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
