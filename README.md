# Ken Burns Slideshow for OBS Studio

A native C++ media source plugin for OBS Studio that plays photo slideshows with smooth Ken Burns pan and zoom motion. It is designed as a drop-in companion to OBS's built-in **Image Slideshow** source: file/folder lists, slide timing, transitions, loop/randomize/hide behavior, visibility behavior, manual mode, hotkeys, media controls, missing-file handling, and canvas sizing work the same way, with Ken Burns motion added on top.

Source ID: `ken_burns_slideshow`  
Display name: **Ken Burns Slideshow**  
Built and tested against OBS Studio **33.0.3** (libobs 33).

## Features

- **Ken Burns motion**
  - Thirteen motion styles: Random, Zoom In, Zoom Out, Zoom Random Direction, Zoom Alternating Direction, Pan Left to Right, Pan Right to Left, Pan Horizontal Random Direction, Pan Horizontal Alternating Direction, Pan Top to Bottom, Pan Bottom to Top, Pan Vertical Random Direction, Pan Vertical Alternating Direction.
  - Zoom Random Direction chooses zoom-in or zoom-out per slide; Zoom Alternating Direction alternates between them each slide.
  - Pan Horizontal Random/Alternating Direction and Pan Vertical Random/Alternating Direction do the same for horizontal and vertical pans.
  - Zoom amount from 100% to 300% (default 120%).
  - Optional cubic ease-in/ease-out (on by default).
  - Random varies both the motion style and the zoom/pan focus point from slide to slide.
  - Ken Burns motion continues throughout each slide's transition in and out.
- **Two scaling modes**
  - **Fill frame (crop)** — cover scaling; photos always fill the canvas, with room for pan/zoom.
  - **Fit whole image** — contain scaling; the complete photo is shown, with transparent edges when aspect ratios differ.
- **Playback compatible with Image Slideshow**
  - Image files and folders in the file list (folders are scanned non-recursively in alphabetical order).
  - Slide time, transition speed, Cut / Fade / Swipe / Slide / Slide Opposite / Swipe Opposite / Slide Adaptive / Swipe Adaptive transitions, Loop, Randomize, Hide when done.
  - Playback behavior: always play, stop/restart when activated, pause/unpause when hidden.
  - Automatic and manual slide modes.
  - Canvas size Auto, aspect ratios (`16:9`, `16:10`, `4:3`, `1:1`), or exact `WxH`.
- **Media source integration**
  - Play/pause, restart, stop, next, previous, duration, time and state through the OBS media controls.
  - Source hotkeys for Play/Pause, Restart, Stop, Next slide and Previous slide.
  - `slide_changed(int index, string path)` signal and `current_index` / `total_files` procedure handlers.
  - Missing-file reporting and relocation support.
- **Image handling**
  - BMP, TGA, PNG, JPEG, GIF, PSD and WebP (plus JXR on Windows when OBS's image loader supports it).
  - Header-only dimension probing keeps large folder lists fast; unusual files fall back to libobs' decoder.
  - Animated GIFs advance while displayed.
  - Unreadable or corrupt files are skipped with a warning instead of breaking the slideshow.
  - The next image is decoded on a worker thread and uploaded on the graphics thread. A bounded LRU cache (4 images / 512 MB) keeps memory flat for large slideshows.

## Requirements

- OBS Studio 33.x (pinned to 33.0.3 in `buildspec.json`).
- CMake 3.28 or newer.
- Platform toolchain:
  - **macOS:** Xcode. OBS Studio 33.0.3's own CMake requires the macOS 26.5 SDK (Xcode 26.5). If you are on an older SDK, either upgrade Xcode or, for local development only, relax `obs_macos_minimum_sdk` / `obs_macos_minimum_xcode` in `.deps/obs-studio-33.0.3/cmake/macos/compilerconfig.cmake` after the first configure attempt and reconfigure. The plugin deployment target is macOS 12.0.
  - **Windows:** Visual Studio 2022 (x64).
  - **Linux:** OBS Studio 33 development files (`libobs`), Ninja, pkg-config, a C++17 compiler.
- Network access on first configure: the OBS plugin template downloads the pinned `obs-deps`, Qt (even though the plugin itself does not use Qt on macOS/Windows) and OBS sources into `.deps/` and prepares the libobs SDK automatically.

## Build

### macOS (universal: x86_64 + arm64)

```sh
cmake --preset macos
cmake --build --preset macos
cmake --install build_macos --config RelWithDebInfo \
  --prefix "$HOME/Library/Application Support/obs-studio/plugins"
```

The first `cmake --preset macos` downloads dependencies and prepares libobs; this takes a minute or two. The build produces `build_macos/RelWithDebInfo/obs-ken-burns-slideshow.plugin`. The install step above copies that bundle into your per-user OBS plugins folder (it also generates an installer `.pkg` next to the bundle at the install prefix). Restart OBS afterwards.

### Windows

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
cmake --install build_x64 --prefix release\RelWithDebInfo --config RelWithDebInfo
```

The install step creates `release\RelWithDebInfo\obs-ken-burns-slideshow\` containing `bin\64bit\obs-ken-burns-slideshow.dll` and `data\locale\en-US.ini`. Copy that folder into `%APPDATA%\obs-studio\plugins\`, then restart OBS.

### Linux

```sh
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
```

The template stages the shared object and resources under `build_x86_64\rundir\`. For a manual install, copy the shared object to `~/.config/obs-studio/plugins/obs-ken-burns-slideshow/bin/64bit/` and the `data/` folder to `~/.config/obs-studio/plugins/obs-ken-burns-slideshow/data/`.

## Usage

1. In OBS, add a source and choose **Ken Burns Slideshow**.
2. Add one or more image files or folders to **Files**.
3. Pick **Scaling**:
   - **Fill frame (crop)** is the usual Ken Burns look: photos cover the canvas.
   - **Fit whole image** preserves the entire photo and leaves transparent bars where the aspect differs.
4. Choose **Motion**, **Zoom amount** and optionally turn off **Ease motion in and out**.
5. Configure slide timing, transitions, loop, randomize, canvas size, and playback behavior as needed.

### Settings

Shared keys intentionally match OBS's built-in Image Slideshow settings.

| Setting | Key | Default | Notes |
|---|---|---|---|
| Files | `files` | empty | Image files or folders. Folders are scanned in alphabetical order, non-recursively. |
| Enable Ken Burns motion | `ken_burns` | `true` | When off, images are shown still using the selected scaling mode. |
| Zoom amount | `kb_zoom` | `120` | 100–300 (%). Also supplies pan headroom. |
| Motion | `kb_motion` | `random` | `random`, `zoom_in`, `zoom_out`, `zoom_random_direction` (random direction per slide), `zoom_alternating_direction` (alternates each slide), `pan_left_to_right`, `pan_right_to_left`, `pan_horizontal_random_direction`, `pan_horizontal_alternating_direction`, `pan_top_to_bottom`, `pan_bottom_to_top`, `pan_vertical_random_direction`, `pan_vertical_alternating_direction`. |
| Ease motion in and out | `kb_ease` | `true` | Cubic ease-in/out vs. constant speed. |
| Scaling | `kb_scale` | `fill` | `fill` (cover/crop) or `fit` (contain, transparent edges). |
| Playback behavior | `playback_behavior` | `always_play` | `always_play`, `stop_restart`, `pause_unpause`. |
| Slide mode | `slide_mode` | `mode_auto` | `mode_auto` or `mode_manual`. |
| Transition | `transition` | `fade` | `cut`, `fade`, `swipe`, `slide`, `slide_opposite`, `swipe_opposite`, `slide_adaptive`, `swipe_adaptive`. |
| Slide time | `slide_time` | `8000` | 50–3,600,000 ms. |
| Transition speed | `transition_speed` | `1000` | 0–3,600,000 ms. Ignored for Cut. |
| Loop | `loop` | `true` | When off, playback stops after the last slide. |
| Hide when done | `hide` | `false` | When off, the last slide stays on screen; when on, the source fades/hides out using the selected transition. |
| Randomize | `randomize` | `false` | With Loop off, every image is played once in shuffled order, then playback ends. With Loop on, images are picked randomly without immediate repeats. |
| Canvas size | `use_custom_size` | `Auto` | `Auto` (largest width/height in the file list), an aspect ratio such as `16:9`, or an exact size such as `1920x1080`. |

### Timing and motion behavior

- As with OBS's built-in source, a slide with a Fade/Swipe/Slide transition stays on screen for `slide_time + transition_speed`: the transition to the next slide begins after `slide_time` and runs for `transition_speed` while the outgoing slide is still visible. Cut slides last `slide_time` (minimum 50 ms; transition slides have a 100 ms slide-time minimum).
- Ken Burns progress spans the whole slide lifetime, so both the outgoing image and the incoming image keep moving during the transition. For a transitioned slide, motion runs from the start of its transition-in through the end of its transition-out.
- **Slide Opposite** and **Swipe Opposite** derive their direction from the outgoing slide's resolved pan, reversing the pan's visual image motion: Pan Left to Right uses a left-to-right transition, Pan Right to Left uses right-to-left, Pan Top to Bottom uses top-to-bottom, and Pan Bottom to Top uses bottom-to-top. Zoom motions (and Random when it resolves to a zoom) use the default right-to-left direction. Regular Slide and Swipe always use the default right-to-left direction.
- **Slide Adaptive** and **Swipe Adaptive** behave exactly like Slide Opposite and Swipe Opposite for pan motions, but use a Fade instead when the outgoing slide resolves to a zoom (or Ken Burns motion is disabled). This applies to random and alternating zoom directions as well.
- Pan motions use the configured zoom as headroom. When the canvas and photo have the same aspect, panning needs zoom above 100%; at 100% a pan becomes a centered still. With a different aspect ratio, Fill mode may already have horizontal or vertical room to pan at 100%.
- **Zoom Random Direction** randomly chooses zoom-in or zoom-out for each slide, centered on the photo with the configured zoom amount. **Zoom Alternating Direction** alternates zoom-in and zoom-out on every slide; the first slide zooms in, and restarting playback resets to zoom in.
- **Pan Horizontal Random/Alternating Direction** and **Pan Vertical Random/Alternating Direction** apply the same random/alternating rule to horizontal and vertical pans. Alternation continues through automatic advances, loops and manual Next/Previous.
- Manual mode starts paused on the first slide. Use the Next/Previous hotkeys or media controls to step through images; transitions still animate while paused. Pressing Play switches to automatic playback.
- Randomize + Loop off uses a shuffled play order, so Previous/Next walk that order and no photo repeats before the show ends.

### Canvas limits

- Output canvas dimensions are clamped to 1–16384 px.
- Images wider or taller than 16384 px are skipped with a warning.
- Image file changes on disk are not watched continuously; re-apply settings or edit the source to reload them.

## Source API

- **Source ID:** `ken_burns_slideshow`
- **Output flags:** video, custom draw, sRGB, controllable media
- **Hotkeys:** `KenBurns.PlayPause`, `KenBurns.Restart`, `KenBurns.Stop`, `KenBurns.NextSlide`, `KenBurns.PreviousSlide`
- **Signal:** `void slide_changed(int index, string path)`
- **Procedure handlers:**
  - `void current_index(out int current_index)`
  - `void total_files(out int total_files)`
- **Media controls:** play/pause, restart, stop, next, previous, duration, time, state

## Implementation overview

- `src/ken-burns-core.{hpp,cpp}` — pure, deterministic slideshow logic: dimensions, camera/viewport math, motion plans, easing, shuffle, settings-ID mapping. No libobs dependency.
- `src/image-probe.{hpp,cpp}` — dimension probing from file headers for PNG, JPEG, GIF, BMP, WebP, PSD and TGA.
- `src/ken-burns-source.{hpp,cpp}` — libobs source implementation: settings, lifecycle, playback state machine, media/source callbacks, background preloading, texture cache and rendering.
- The renderer is a single full-canvas custom effect created at runtime from embedded OBS effect source. It samples up to two textures (outgoing and current), each with its own viewport (`center` + normalized `size`), and implements crossfade, directional swipe, directional slide and fade-to-transparent without child sources or OBS transition sources.
- Preloading queues only the upcoming image; the current image loads synchronously on the graphics thread if it is not already cached. Textures never leave the graphics thread, and cache entries are generation-stamped so settings changes discard stale images promptly.

## Tests

Core logic and image probing have standalone unit tests with no OBS runtime dependency:

```sh
cmake --preset macos -DKEN_BURNS_BUILD_TESTS=ON
cmake --build build_macos --config RelWithDebInfo --target ken-burns-core-tests
ctest --test-dir build_macos -C RelWithDebInfo --output-on-failure
```

The tests cover RNG/shuffle, easing, size/aspect resolution, duration rules, Fill/Fit viewports, every Ken Burns motion style (including random and alternating zoom/pan directions), opposite transition direction mapping, bounds invariants across mixed aspect ratios, ID parsing, extension filtering, and header parsing for each supported format.

For end-to-end verification, the plugin was exercised inside OBS Studio 33.0.3 over obs-websocket: zoom and pan motion, random/alternating zoom and pan directions, continuous motion through transitions, all eight transition modes, manual mode and media controls, stop/restart/pause behaviors across scene activation, loop off with hold and hide, randomized one-pass playback, Fit/Fill output, animated GIFs, folder expansion, format coverage, corrupt-file skipping, live settings updates, and properties UI localization/disabled states.

## Credits and License

Built from the official [OBS plugin template](https://github.com/obsproject/obs-plugintemplate). Licensed under the GNU General Public License v2.0 (see `LICENSE`), matching OBS Studio and the plugin template.
