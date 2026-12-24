# Changelog

## v1.0.5
- **Offline Downloads (Windows 11)** *(ported from `stremio-origin/android-phone`)*:
  - **Top-Bar Downloads Tab:** Added a dedicated **Downloads** tab (`Discover · Home · Library · Downloads`) showing live progress bars, download speed, ETA, file size (`downloaded / total`), used/free disk space, active folder path, **Open Folder**, **Change Folder**, **Clear Finished**, and per-item **Play**, **Pause/Resume/Retry**, **Folder**, and **Cancel/Delete** controls.
  - **Download Location Prompt & Explorer-Friendly Files:** Defaults to `<installed_dir>\downloads` and prompts on the first download to either use the installed folder or choose a custom folder via the native Windows folder picker (`IFileOpenDialog`). Saves videos with clean, human-readable filenames (e.g. `Movie Name.mkv` / `Show - S01E02.mkv`) and provides one-click **Show in Explorer** (`explorer.exe /select`).
  - **Disk Space Verification:** Checks available free disk space (`GetDiskFreeSpaceExA`) before starting/resuming and re-checks when HTTP `Content-Length` / `Content-Range` arrives (100 MB safety margin, 512 MB if size is unknown).
  - **Source-Picking Flow:** Movies show a **Download** button (new downward-arrow SVG icon) that opens the source picker; series episodes offer **Download** in the episode long-press menu (global series download button removed); long-pressing any stream row in the Streams sheet shows **Stream details** with **Download**; and the **Video Player** includes a **Download** button for the currently playing source.
  - **Magnet & `.torrent` Handling:** Detects magnet links, `p2p://` URLs, `.torrent` URLs/filenames, and `application/x-bittorrent` responses, copying the magnet/`.torrent` link to the Windows clipboard with a clear prompt to use an external torrent downloader.
  - **HLS Protection & `< 100 MB` Sanity Check:** Blocks HLS/DASH streams (`.m3u8`, `.m3u`, `.mpd`, `/hls/`, `mpegurl`) with a clear message. If an HTTP download finishes under 100 MB, removes the incomplete/invalid file and prompts the user to choose another source.
  - **Completion Sound & Sleep Prevention:** Plays a subtle notification chime on completion and uses `SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)` while downloads are active so the PC stays awake for transfers while allowing the display to turn off.
  - **Settings → Downloads:** Added a dedicated category for **Open Downloads**, **Download folder**, **Open folder in Explorer**, **Use installed folder**, and **Simultaneous downloads** (`1`–`4`).

## v1.0.4
- **Hybrid-GPU Adapter Fix (`win32/win_sys.c`):** Exported `NvOptimusEnablement` and `AmdPowerXpressRequestHighPerformance` so hybrid-GPU laptops (e.g. Ryzen + RTX 3060) bind ANGLE and `libmpv` to the discrete GPU instead of bouncing frames across adapters.
- **ANGLE OpenGL ES 3.0 Upgrade (`src/main.c`):** Requests an ANGLE **OpenGL ES 3.0** context first (with automatic fallback to ES 2.0), logs `GL_VENDOR` / `GL_RENDERER` / `GL_VERSION`, and supports `SB_ANGLE_PLATFORM` / `NUVIO_ANGLE_PLATFORM` (`d3d11`, `d3d9`, `gl`, `vulkan`) overrides.
- **Hardened `libmpv` & FBO/GL State (`src/platform/win/video_win.c`, `src/ui/gfx.c`):**
  - Restricted `hwdec-codecs` to `h264,hevc,vp9,av1`, disabled `opengl-pbo` and `vd-lavc-dr`, preserved high-precision internal FBOs with `target-prim=bt.709`, `target-trc=srgb`, `tone-mapping=auto`, `GL_RGBA8` FBO texture on ES 3.0, `video-sync=audio`, `interpolation=no`, `scale`/`cscale`/`dscale=bilinear`, `demuxer-readahead-secs=20`.
  - Reset `GL_PIXEL_UNPACK_BUFFER` / `GL_UNPACK_ROW_LENGTH` / `GL_UNPACK_SKIP_*` (ES 3.0), `GL_UNPACK_ALIGNMENT=4`, `glColorMask`, `GL_ELEMENT_ARRAY_BUFFER`, and `glBindTexture(GL_TEXTURE_2D, 0)`, plus FBO completeness & `mpv_render_context_render()` error logging and codec/hwdec diagnostics on file load.
  - Added **Settings → Playback → Hardware decoding** (`Auto (Copy)`, `CUDA Copy`, `Software (CPU)`) plus `SB_HWDEC` / `NUVIO_HWDEC` env var support.
- **Constant VSync Pacing (`src/main.c`):** Keeps `SDL_GL_SetSwapInterval(1)` constant on Windows (override via `SB_VSYNC=0`) without mid-run toggling.

## v1.0.3
- **Fixed Horizontal Lines & Purple/Pink Video Corruption (`video_win.c`):** Changed `libmpv` `hwdec` priority from `"d3d11va,d3d11va-copy,auto-safe"` to `"d3d11va-copy,dxva2-copy,auto-copy"` to avoid broken zero-copy D3D11-to-ANGLE texture sharing on affected Intel/AMD GPU drivers and 10-bit streams.
- **Dependency Note:** DirectX 11 and all 142 runtime DLLs are already built into Windows 10/11 or bundled in the installer; only up-to-date GPU drivers (and `d3dcompiler_47.dll` via DirectX End-User Runtime on stripped Windows builds) may be needed externally.

## v1.0.2
- **Clean Sources & Super Clean Filtering** *(from [`slvjtr1/webos2`](https://github.com/slvjtr1/webos2))*: Configurable in **Settings → Playback → Clean sources** (`Off`, `Clean`, `Super clean` [default]):
  - **Junk & Non-Video Removal:** Drops executables, scripts, archives, shortcuts, and tiny/sample files that are not real playable video files.
  - **Episode & Season Matching:** Checks stream titles, filenames, and URLs against the requested season and episode (including absolute episode numbering such as `S01E45` for anime/long-running series) so wrong-episode packs are filtered out.
  - **Title & Year Verification (`Super clean`):** Compares stream names against the title's name, aliases, and release year(s) (and related TMDB titles when a key is set) to leave out sequels, spin-offs, remakes, and unrelated titles sharing similar words.
  - **Cinema Recording (`CAM`) Filtering (`Super clean`):** Hides CAM/TS recordings whenever an addon already provides at least 2 real copies.
  - **Known-Wrong Memory & One-Click Override:** Remembers sources previously detected as another video, while adding a **"N source(s) left out by Clean sources. Show them"** row at the bottom of the streams list to reveal everything anytime.
- **"I Use Debrid" Mode** *(from [`slvjtr1/webos2`](https://github.com/slvjtr1/webos2))*: Allows remuxes and high-bitrate direct files to be picked freely when auto-selecting the best stream, plus faster 4 s / 7 s best-stream startup.
- **Subtitle Enhancements** *(from [`slvjtr1/webos2`](https://github.com/slvjtr1/webos2))*: Added **Clean subtitle marks** (`(...)` & quotes removal), **Remove Arabic diacritics** (`tashkeel`) & embedded Arabic cue normalization, **Outline Off**, and **Drop Shadow** (`Off` / `Light` / `Medium` / `Strong`) in Player Studio.
- **Playback Buffering & Input Fixes** *(from [`slvjtr1/webos2`](https://github.com/slvjtr1/webos2))*: Improved seek-preview buffering/paused-focus guards and clean input state reset (`app_player_input_reset`) after closing playback.
- **Credits:** Thanks to [`slvjtr1`](https://github.com/slvjtr1/webos2) for the `webos2` fork improvements ported in this release.

## v1.0.1
- **Nuvio Win 11 Mouse Pointer:** Imported the custom circular pointer with hover feedback and disabled the duplicate OS cursor.
- **Auto-Hide Pointer During Video Playback:** Mouse cursor now hides cleanly when player controls fade out or after 5 seconds of inactivity.
- **Subtitle Settings Mouse Clicks:** Fixed mouse click selection for Subtitle Size, Colour, Background, Brightness, Font, Arabic Font, and Done in the player.
- **In-Installer Changelog:** Added a scrollable Release Notes & Changelog view inside `installer.exe` and bundled `CHANGELOG.md`.

## v1.0.0 — Initial Windows 11 Release

### Features
- **Native Windows 11 Desktop Port:** Built with C, SDL2, and ANGLE (Direct3D 11 GLES) from `stremio-origin/webos`.
- **Internal `libmpv` Video Player:** Hardware-accelerated (`d3d11va`) playback rendered directly inside the app with audio/subtitle track selection, playback speed, aspect ratio, and seek controls.
- **P2P Torrent Streaming (`libsbengine.dll`):** Built-in `nuvio-engine` + `libtorrent 2.0.12` support for magnet/torrent streams.
- **Seek Previews (`libsbprev.dll`):** Keyframe preview thumbnails when scrubbing supported streams.
- **Borderless Fullscreen & Window Controls:** Launches in borderless fullscreen (`F11` toggles windowed/fullscreen) with auto-hiding top-right minimize and exit buttons during playback.
- **Desktop Input:** Full mouse support across UI and player controls, physical keyboard typing (auto-activated in Search), and `Ctrl+V` / `Shift+Insert` paste.
- **LAN Cast Receiver:** Local network discovery and 4-digit pairing code support.
- **Privacy:** Upstream crash reporting and remote log uploads are disabled; logs stay local at `%LOCALAPPDATA%\StremioOrigin\applog.log`.
- **Standalone Installer (`release/installer.exe`):** Installs to `%LOCALAPPDATA%\Programs\Stremio Origin` with Start Menu/Desktop shortcuts and uninstaller (no admin required).

### Important Notes for Users
- **Windows Firewall Prompt:** On first launch, Windows Defender Firewall may prompt to allow network access. **Allow access on Private/Local networks** so LAN Casting (phone discovery & pairing) and P2P torrent streaming work properly.
- **Windows SmartScreen:** Because this is an unsigned community build, SmartScreen may warn on first run—choose **More info → Run anyway** if prompted.
- **Account & Addons:** Sign in with your Stremio account to load your addons and library.
