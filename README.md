# Yeocam Grid for OBS Studio

**One camera, many tiles.** Yeocam Grid turns a single camera (or any video source) into a
grid of 1–64 copies: 2-cam, 3-cam, 2×2, a 3×3 wall, mirrored pairs. You change the layout
with a hotkey, a Stream Deck button or a chat event, without switching scenes.

```
 count 1          count 2               count 3                 count 9
┌──────────┐    ┌─────┐┌─────┐    ┌───┐┌───┐┌───┐      ┌──┐┌──┐┌──┐
│          │    │     ││     │    │   ││   ││   │      ├──┤├──┤├──┤
│   you    │ →  │ you ││ you │ →  │you││you││you│  →   ├──┤├──┤├──┤
│          │    │     ││     │    │   ││   ││   │      └──┘└──┘└──┘
└──────────┘    └─────┘└─────┘    └───┘└───┘└───┘
```

- **Light on your PC:** tiled views reuse one camera texture per frame. The grid draws all
  tiles together and reuses the geometry until the layout changes. An unmodified, matching
  solo view can render the source directly.
- **Live controls:** open **Docks → Yeocam Grid** for clickable presets, a visual sequence
  editor and feedback on detected beats.
- **One scene instead of five:** no more "2 Cam" / "3 Cam" scenes to keep in sync. Overlays,
  alerts and music stay put while the layout changes.
- **Beat sync:** point it at your music and it steps through layouts (2 → 3 in a row → 2×2 →
  3×3 …) on every kick, then goes back to your normal cam when the music stops. No scripts.
- **Remote control:** OBS hotkeys, obs-websocket (Streamer.bot, Stream Deck, scripts), plus
  ready-made layout presets.
- **Made for OBS 33:** installs to the new plugin location, so it won't show as "Legacy".

## Install

**Requires OBS Studio 33.0 or newer, Windows 10/11 x64.**

1. Download `yeocam-grid-<version>-windows-x64-installer.exe` from the
   [Releases](../../releases) page.
2. Close OBS and run the installer. It asks for administrator rights because it installs for
   every user on the PC.
3. Start OBS. **Yeocam Grid** now appears in **Sources → +**.

The installer is not code-signed yet, so Windows SmartScreen may say "Windows protected your PC".
Click **More info → Run anyway**.

What it does:

- Installs to `C:\ProgramData\obs-studio\plugins\yeocam-grid\`, the OBS 33 location.
- Removes any old copy from the legacy `Program Files\obs-studio\obs-plugins` folder.
- Warns you if OBS is older than 33, and waits for you to close OBS if it's running.
- Upgrades in place: run a newer installer over the top.
- Uninstalls from **Settings → Apps → Installed apps → Yeocam Grid for OBS Studio**.

Silent install (for scripts): `yeocam-grid-<version>-windows-x64-installer.exe /VERYSILENT /SUPPRESSMSGBOXES`.

<details>
<summary>Manual install from the zip</summary>

1. Close OBS.
2. Copy the `yeocam-grid` folder from the `windows-x64.zip` into `C:\ProgramData\obs-studio\plugins\`, so you have:

   ```
   C:\ProgramData\obs-studio\plugins\yeocam-grid\yeocam-grid.dll
   C:\ProgramData\obs-studio\plugins\yeocam-grid\data\...
   ```

3. Start OBS. To uninstall, delete that folder.

</details>

macOS (`.pkg`) and Ubuntu (`.deb`) packages are built too, but haven't been tested in OBS on
those systems yet. To build it yourself, see [Building](#building).

## Quick start

1. Hide your camera source in the scene (eye icon). Don't delete it.
2. **Sources → + → Yeocam Grid**, then pick your camera in **Source**.
3. Under **Layout**, choose a **Preset to apply** and click **Apply preset**, or set **Tile count** directly.
4. Open **Docks → Yeocam Grid** and select your grid. Pick **Next layout** to step through
   the sequence, then **Reset** to return to your resting layout.

To use it as your everyday camera and only go multi-cam on cue, set **Tile count 1** and
**Remove gap when resting on one tile**. This keeps the gap available for multi-camera layouts. The [scene guide](docs/SCENE-GUIDE.md)
walks through this setup.

## Live dock

The eight preset buttons set tile count, shape and mirroring. Your gap stays unchanged.
Solo enables **Remove gap when resting on one tile**. Both the dock buttons and **Apply
preset** in Properties return to the selected resting layout. If Beat sync is enabled,
the next qualifying beat advances again. Clicking **OK** in Properties remembers a pending
selection. Only **Apply preset** changes the layout from that selection.

Check **Columns** and **Rows** beside **Tile count** if a preset has left a fixed shape.
For example, Strip sets one row. Set both values to zero to restore automatic layout.
Close Properties before making changes in the dock. Cancelling the Properties window
can restore its original settings, including the sequence.

**Edit sequence** opens a list of up to 16 steps. Select a row to preview its shape, add
or remove steps, and use **Up** and **Down** to reorder them. Set tile count first, then
choose a shape, zoom and mirror. **Use grid setting** inherits the source configuration.
The diagram previews the first pass through the sequence, including mirroring and zoom, without changing live output.
**Save** writes the sequence to the source. **Cancel** discards the edits.

**Test beat** sends one simulated beat through the live beats-per-step counter, even
with Beat sync off. **Next layout** always advances one step. The dock reports the live
tile count and step, flashes on beats, and estimates BPM from detected kicks. Missing
or muted sources appear as warnings. The gap warning covers the resting layout and
all sequence steps. Only layouts that need a smaller gap use one.
BPM is approximate and depends on the music and sensitivity.

## Settings

| Setting | What it does | Default |
|---|---|---|
| Source | The camera or video source to tile | — |
| Tile count | 1–64 tiles | 4 |
| Columns / Rows | Fix the grid shape. 0 = automatic (near-square). Columns win if both are set | 0 / 0 |
| Gap | Space around and between tiles. Automatically limited per layout to keep tiles visible | 16 |
| Remove gap when resting on one tile | Keep the selected gap for sequence layouts | Off |
| Transition | Cut, Slide, Pop or Beat punch. Punch zooms inside the tile on each beat, including beats between steps | Cut |
| Duration | Transition length from 50 to 1000 ms | 150 ms |
| Tile fit | **Fill (crop)** fills each tile, cropping the camera. **Fit (letterbox)** shows the whole frame | Fill |
| Crop anchor | Which part of the camera each tile keeps: 9 positions, or Custom (Focus X/Y) | Center |
| Zoom | 100–400%, crops tighter around the anchor | 100% |
| Mirror | None, all tiles, or alternate tiles | None |
| Background colour | Behind the tiles and gaps | Transparent |
| Width / Height | Size of the grid. 0 = canvas size | 0 / 0 |

Tip: in narrow layouts (3 in a row, strips), use **Crop anchor** or **Zoom** to keep your
face in each tile.

### Layout sequence

| Setting | What it does | Default |
|---|---|---|
| Sequence | Layouts that *Next layout* and beat sync step through. A number is a tile count; `CxR` is columns × rows, so `3x1` is three in a row | `2x1, 3x1, 2x2, 3x3` |
| Flip mirroring on every other step | Adds a mirror flip to each change for extra movement | Off |

The dock reports invalid entries without interrupting typing. Separate steps with commas, spaces, semicolons, slashes, pipes or arrows. The text field accepts `3x1`, `3 x 1` and `3×1`. Append `@125` for 125% zoom
or `m0`, `m1` or `m2` for no mirroring, all tiles or alternate tiles. For example,
`2x1, 3x1@125m2, 2x2, 9` overrides zoom and mirroring only on the second step.
An explicit mirror overrides the sequence flip. Use 1–64 tiles and up to 16 explicit columns.
Saved layouts above those limits still play with the old caps and a warning. For example,
`20x2` keeps 40 tiles in 16 columns. The editor saves this as `40c16` to keep the partial last row.
Other invalid entries are skipped with a warning.
If no usable step remains, the default sequence plays.

**Tile count** is the *resting* layout. It controls the grid when no sequence step is active.
Set it to 1 to look like your normal camera between moments. Turning off Beat sync restores
the resting layout. Reset takes priority over a beat received on the same frame.

### Beat sync

Tick **Beat sync** and pick a **Music source**: a Media Source with your song, Desktop Audio,
or an Application Audio Capture of Spotify. The grid then moves one step through the
sequence on each kick drum.

| Setting | What it does | Default |
|---|---|---|
| Music source | Audio to listen to for beats | — |
| Sensitivity | Higher catches softer kicks; lower only reacts to strong ones | 60 |
| Beats per step | 1 = change every beat, 4 = once per bar (4/4) | 1 |
| Minimum time between beats | Stops busy drums from flickering | 250 ms |
| Back to resting layout after silence | When the music has been quiet this long, go back to Tile count. 0 = stay on the last step | 2000 ms |

The detector listens to the bass (below ~150 Hz) for sudden jumps, which is where kicks live.
It's cheap: a few multiply-adds per audio sample, no FFT. It works best on music with a clear
kick (pop, hip-hop, EDM, K-pop). Songs without drums won't trigger much; use
**Next layout** or the beat-party script for those.

## Changing layouts live

| Method | Best for | How |
|---|---|---|
| **Beat sync** | Hands-free: layouts follow the music | Grid properties → Beat sync → pick the music source |
| **OBS hotkeys** | Keyboard, macro pads, Stream Deck hotkey buttons | Settings → Hotkeys → your grid: *Next layout in sequence*, *Back to resting layout*, *Toggle beat sync*, *Add tile*, *Remove tile*, *Toggle fill / fit*, *Next crop anchor* |
| **Layout presets** | A Stream Deck button per layout | `node examples/set-layout.mjs trio` (solo, duo, trio, quad, wall, strip, mirror-duo, party) |
| **Streamer.bot** | Gift / sub / raid automation | OBS Raw sub-action → `CallVendorRequest` or `SetInputSettings` ([recipe](docs/SCENE-GUIDE.md#3-streamerbot-gift--music--grid)) |
| **Beat party script** | Fixed-tempo sync when there's no kick to detect | `node examples/beat-party.mjs --bpm 128` |
| **Any obs-websocket client** | Your own tools | See [obs-websocket API](#obs-websocket-api) |

**Full walkthroughs are in the [scene guide](docs/SCENE-GUIDE.md):** one-scene setup, Stream
Deck, the gift → music → multi-cam flow, syncing to music, and the classic multi-scene
approach.

## obs-websocket API

OBS's built-in WebSocket server (Tools → WebSocket Server Settings) controls the grid in two
ways.

**1. Change any setting** with the standard `SetInputSettings` request. Keys: `source`,
`count`, `columns`, `rows`, `gap`, `fit` (0 fill, 1 fit), `anchor` (0–8 left-to-right,
top-to-bottom; 9 custom), `focus_x`, `focus_y` (0–100), `zoom` (100–400), `mirror`
(0 none, 1 all, 2 alternate), `background_color`, `width`, `height`, `sequence` (text),
`sequence_flip`, `beat_sync`, `audio_source`, `beat_sensitivity` (0–100), `beats_per_step`,
`beat_min_interval` (ms), `silence_reset` (ms), `zero_solo_gap` (boolean), `transition` (0 Cut, 1 Slide, 2 Pop, 3 Beat punch) and `transition_ms` (50–1000).

```json
{ "inputName": "Cam grid", "inputSettings": { "count": 3, "columns": 3 }, "overlay": true }
```

**2. Vendor requests** for relative actions: `CallVendorRequest` with `vendorName: "yeocam"`.

| requestType | requestData | Returns |
|---|---|---|
| `ListGrids` | — | `grids: [{ sourceName, targetName, count, liveCount, sequenceIndex, beatSync }]` |
| `AdjustCount` | `sourceName?`, `delta` (default 1) | `count` |
| `SetCount` | `sourceName?`, `count` | `count` |
| `ToggleFit` | `sourceName?` | `fit` |
| `SetAnchor` | `sourceName?`, `anchor` (`top_left` … `bottom_right`, `custom`) | `anchor` |
| `NextAnchor` | `sourceName?` | `anchor` |
| `NextLayout` | `sourceName?` | — (steps the sequence) |
| `ResetLayout` | `sourceName?` | — (back to Tile count) |
| `SetBeatSync` | `sourceName?`, `enabled` | `beatSync` |
| `ToggleBeatSync` | `sourceName?` | `beatSync` |

`liveCount` is the number of tiles on screen right now, and `sequenceIndex` is the current
step (`-1` when resting on Tile count).

You can leave out `sourceName` when there's only one grid. Every response includes
`success`, and failures include an `error` message.

## Examples

All examples need Node.js 22+ and no other installs. They ask for your OBS WebSocket password,
or read it from the `OBS_WS_PASSWORD` environment variable.

| File | What it does |
|---|---|
| [`examples/set-layout.mjs`](examples/set-layout.mjs) | Applies a named preset from [`layouts.json`](examples/layouts.json) |
| [`examples/beat-party.mjs`](examples/beat-party.mjs) | Steps through tile counts on the beat, then resets (`--dry-run` to preview) |
| [`examples/obs-ws.mjs`](examples/obs-ws.mjs) | Tiny obs-websocket client to copy into your own tools |
| [`tests/ws-vendor-test.mjs`](tests/ws-vendor-test.mjs) | Checks every vendor request against a running OBS |

## Roadmap

Ideas, not built yet:

- **Per-tile delay:** each tile a few frames behind the last, for an echo effect.
- **macOS and Linux builds:** the build presets exist but haven't been tested.

## Building

Windows: Visual Studio 2022 or newer (Desktop C++ workload), CMake 3.28+, Windows SDK
10.0.26100.

```bash
cmake --preset windows-x64
```

```bash
cmake --build --preset windows-x64 --config RelWithDebInfo
```

```bash
cmake --install build_x64 --config RelWithDebInfo --prefix release
```

The presets enable Qt 6 and the OBS frontend API for the dock. For a source-only build,
pass `-DENABLE_QT=OFF -DENABLE_FRONTEND_API=OFF` during configuration.

The first configure downloads the OBS 33.0.1 sources and prebuilt dependencies and builds
libobs, which takes a few minutes. The plugin ends up in `release\yeocam-grid\`, laid out for
`C:\ProgramData\obs-studio\plugins\`. For the old directory layout, configure a separate build with
`-DENABLE_BUILD_LEGACY=ON`. All packages from that build omit the dock to avoid a
dependency on OBS 33’s Qt runtime. This layout option does not guarantee OBS 32 compatibility.

To build the Windows installer, install [Inno Setup 6](https://jrsoftware.org/isinfo.php)
(`winget install JRSoftware.InnoSetup`). After the install step above, run:

```bash
ISCC /DVersion=0.3.0 .github\scripts\installer-windows.iss
```

It packages `release\yeocam-grid\` into `release\yeocam-grid-0.3.0-windows-x64-installer.exe`.

CI does this automatically (`.github/scripts/Package-Windows.ps1`) and attaches the installer to
tagged releases.

CI runs the standalone layout, beat and sequence tests on Windows, macOS and Linux.
To run them locally on Windows, use CTest.

```bash
cmake --preset windows-x64 -DYEOCAM_BUILD_TESTS=ON
cmake --build --preset windows-x64
ctest --test-dir build_x64 -C RelWithDebInfo --output-on-failure
```

For the optional Windows D3D11 and Qt smoke test, add
`"-DYEOCAM_OBS_BIN=C:/Program Files/obs-studio/bin/64bit"` to the configure command above.
It runs a synthetic source in a separate libobs process. It requires OBS 33 and a Direct3D
adapter. Clear the path with `-DYEOCAM_OBS_BIN=` to disable it.

`tests/beat-test.c` feeds synthetic music through the detector: kicks at 120 and 150 BPM,
quiet and busy mixes, a kick over a sub-bass line, plus pads, hi-hats, noise and silence
that must not trigger. `tests/make-beat-track.mjs` writes a 120 BPM WAV with a silent tail
for checking beat sync inside OBS.

### Project layout

| Path | Contents |
|---|---|
| `src/yeocam-grid.c` | The source: settings, target tracking, hotkeys, rendering |
| `src/yeocam-layout.c` | Grid, crop and transition maths |
| `src/yeocam-sequence.c` | Sequence parsing, playback and resets |
| `src/yeocam-dock.cpp` | Qt dock, layout diagrams and sequence editor |
| `src/yeocam-beat.c` | Kick-drum beat detector (no OBS calls) |
| `src/yeocam-websocket.c` | obs-websocket vendor requests |
| `src/obs-websocket-api.h` | Vendored from obs-websocket (GPL-2.0) |
| `examples/`, `docs/` | Scripts and guides |

Built on [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate), with the
OBS 33 plugin layout from
[obsproject/obs-plugintemplate#172](https://github.com/obsproject/obs-plugintemplate/pull/172).

## Licence

GPL-2.0-or-later, the same as OBS Studio.
