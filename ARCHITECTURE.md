# Zoominator architecture

C++17, Qt6, libobs + obs-frontend-api, built with CMake. One class,
`ZoominatorController` (a singleton), does the work; its implementation is split
over several files so each can be read on its own.

## Threads

- **Graphics thread** (`videoTick`, a libobs tick callback): runs the zoom state
  machine and writes scene item transforms. It must not create, remove or
  reconfigure sources. It publishes what the main thread should do (marker and
  focus positions) under `inputMutex`.
- **Main/Qt thread** (`onTick`, a 16 ms timer): owns everything that changes the
  scene graph: overlays, filters, capturing and restoring items, saving settings.
- **Input hooks** (Windows/macOS/Linux): call into the controller, which only sets
  flags and timestamps.
- **Caret worker** (`caret-locator`, Windows): polls the focused app for its text
  caret while the user types.

## Files (src/)

| File | Job |
| --- | --- |
| `plugin-main.cpp` | OBS module entry; registers the blur filter and starts the controller |
| `zoominator-controller.hpp` | The class: settings, state, every method declaration |
| `zoominator-controller.cpp` | Lifecycle, wheel zoom, `onTick`, `videoTick` |
| `zoominator-view.cpp` | `applyZoomToScene` and its steps: view point, offset, item transforms, overlay placement (graphics thread) |
| `zoominator-settings.cpp` | Defaults, `loadSettings`/`saveSettings`, enum <-> string |
| `zoominator-recovery.cpp` | Remembers original transforms to undo a crash mid-zoom |
| `zoominator-sceneitems.cpp` | Read/apply/capture/restore scene item transforms |
| `zoominator-screen.cpp` | Which monitor/window is captured; maps the cursor to scene pixels (per platform) |
| `zoominator-marker.cpp` | Click halo |
| `zoominator-focus.cpp` | Focus dim, idle blur, and attaching/detaching the blur filter |
| `zoominator-tilt.cpp`, `tilt-filter.cpp/.hpp`, `data/tilt3d.effect` | 3D camera: a filter that turns the captured screen like a sheet towards the mouse; one shared pose that the frame, spotlight and halo placement also read |
| `zoominator-countdown.cpp` | 3-2-1 countdown before starting a recording (OBS hotkey and Tools menu) |
| `zoominator-cursorfx.cpp`, `cursor-fx-source.cpp`, `data/cursor_fx.effect` | Cursor ring: a canvas-sized source in the scene; onTick tells it where the cursor is (always published by `applyZoomToScene` as `pendingCursor*` and consumed in `onTick`) |
| `zoominator-keys.cpp`, `key-display-source.cpp`, `data/key_label.effect` | Key display: the keyboard hook (Windows, `handleKeyForDisplay` in `zoominator-input.cpp`) builds a label, the main thread paints key caps into a BGRA picture, the source draws it with a fade |
| `zoominator-frame.cpp`, `frame-source.cpp/.hpp`, `data/frame.effect` | Frame: a canvas-sized source that fills everything outside the captured screen with a colour and draws a glowing rounded border along the screen's edges; the screen rectangle is pushed to it every frame while zooming |
| `zoominator-camring.cpp`, `cam-ring-filter.cpp/.hpp`, `data/cam_ring.effect` | Webcam ring: a filter on the webcam source draws the circle, ring and glow; the controller attaches it and moves the webcam item with the zoom |
| `zoominator-hud.cpp/.hpp` | Status badge on the user's own monitor (zoom level, Focus on/off, recording time); click-through and excluded from screen capture |
| `zoominator-sound.cpp` | Sound effects for zoom in, zoom out and typing, played through hidden media sources straight into the recording |
| `dim-mask-filter.cpp/.hpp`, `data/dim_mask.effect` | Filter for the focus dim image: keeps the dim only where the captured screen is |
| `zoominator-guide.cpp`, `guide-source.cpp` | Reels safe-zone guide (a scene source shown only while nothing is recorded or streamed) |
| `split-transition.cpp/.hpp`, `data/split_transition.effect` | Split screen effect, registered twice: as a scene transition and as an overlay source (hotkey / Play button) |
| `glass.cpp`, `data/glass_blur.effect` | The blurred backdrop behind the glass of the split and outro. |
| `title-source.cpp/.hpp`, `data/title.effect` | Feature titles: a source showing one card at a time from a list (hotkeys / buttons); shares `paint-helpers.hpp` with the split effect |
| `outro-source.cpp/.hpp`, `data/outro.effect` | Outro: closing shot started by a hotkey; reorders the scene behind the split overlay, enlarges the webcam and paints the message. `zoominator_outro::active` pauses the layer ordering and the webcam layout |
| `zoominator-input.cpp` | Global keyboard/mouse hooks (per platform) and install/uninstall |
| `zoominator-triggers.cpp` | What a trigger does: start/stop zoom, automatic mode, pause, follow toggle |
| `zoominator-hotkeys.cpp` | Key sequences -> virtual keys; builds trigger state from settings |
| `zoominator-dialog.cpp/.hpp` | The settings window |
| `zoominator-reels-tab.cpp` | The settings window's Reels tab: add, open and try the Reels sources |
| `zoominator-internal.hpp` | Shared includes and small helpers for the files above |
| `focus-blur-filter.cpp/.hpp` | Self-contained OBS filter (shader in `data/focus_blur.effect`) |
| `caret-locator.cpp/.hpp` | Self-contained text caret finder (Windows) |

## Adding a feature

1. **Setting:** add the field in `zoominator-controller.hpp` (inside the feature's `...Settings` struct, such as
   `focus` or `cam`; runtime state goes in the matching `...Rt` struct), its default and
   load/save in `zoominator-settings.cpp` (a row in the `kScalarSettings` table for a plain switch or
   number; by hand in `loadSettings`/`saveSettings` if it needs special rules), the control in `zoominator-dialog.cpp`
   (apply and load sections), and text in `data/locale/en-US.ini` and `fa-IR.ini`.
2. **Behavior that changes the view:** `applyZoomToScene` (graphics thread). If it
   needs scene graph changes, publish a `pending*` value and act on it in `onTick`.
3. **New trigger or input:** the hook in `zoominator-input.cpp` records it,
   `zoominator-triggers.cpp` decides what it does.
4. **Something self-contained** (a filter, a locator): give it its own file pair
   with a small interface, like `focus-blur-filter` and `caret-locator`.

## Rules worth keeping

- Never mutate the scene graph from the graphics thread.
- Anything per-platform goes behind `#ifdef` inside the per-platform files
  (`screen`, `input`), not in the core.
- Files under `data/` (locale, shader) must be installed next to the plugin.
- Build all three platforms (the Dispatch workflow) before merging; the Windows
  and macOS code cannot be compiled locally on Linux.
