# Stremio Origin — Unofficial Windows 11 Port

This is an **unofficial Windows 11 desktop port** of [`stremio-origin/webos`](https://github.com/stremio-origin/webos), built with native C, SDL2, ANGLE (Direct3D 11 GLES), and internal `libmpv` playback.

> **Disclaimer:** Stremio™ is a trademark of its owner. Stremio Origin is independent and unofficial, and is not affiliated with, endorsed by, or sponsored by Stremio.

---

## Features (Windows 11 Edition)

- **Native C / SDL2 / ANGLE (Direct3D 11) UI:** 60 FPS GPU-accelerated UI with borderless fullscreen launch (`F11` to toggle fullscreen) and auto-hiding top-right minimize & exit buttons during video playback.
- **Internal `libmpv` Video Player:** Hardware-accelerated (`d3d11va`) playback rendered directly inside the app with full audio/subtitle track selection, playback speed, aspect ratio, and seek controls.
- **P2P Torrent Streaming (`libsbengine.dll`):** Built-in `nuvio-engine` + `libtorrent 2.0.12` support for playing torrent/magnet streams directly.
- **Seek Previews (`libsbprev.dll`):** Keyframe preview thumbnails when scrubbing supported streams.
- **LAN Cast Receiver:** Discoverable on your local network with 4-digit pairing code support.
- **Desktop Keyboard, Mouse & Clipboard:** Physical keyboard typing (auto-activated in Search), full mouse support across UI and player controls, and `Ctrl+V` / `Shift+Insert` paste.
- **Privacy:** Crash reporting and remote log sharing to upstream developer relays are disabled in this Windows build.

---

## Quick Install (End Users)

1. Download `release/installer.exe`.
2. Run `installer.exe` (no admin rights required; defaults to `%LOCALAPPDATA%\Programs\Stremio Origin`).
3. Launch **Stremio Origin** from the Start Menu or Desktop shortcut.

---

## Building from Source (Windows 11)

### Prerequisites
- **MSYS2 UCRT64** (`C:\msys64\ucrt64`) with `gcc`, `g++`, `SDL2`, `angleproject`, `mpv`, `curl`, `ffmpeg`, `openssl`, `zlib`, `cmake`, `ninja`.
- **Python 3.10+** (native Windows Python).

### Build & Package
```powershell
# 1. Compile stremioorigin.exe and stage all runtime DLLs + assets into build\win\
python win32\build.py

# 2. (Optional) Build standalone compressed installer.exe
python win32\make_installer.py release\installer.exe
```

See [HANDOFF_WIN11.md](HANDOFF_WIN11.md) for full technical details, plugin DLL build steps (`libsbprev.dll`, `libsbengine.dll`), and porting notes.

---

## Credits

- **Original Stremio Origin Project & Developer:** [`stremio-origin`](https://github.com/stremio-origin) ([`stremio-origin/webos`](https://github.com/stremio-origin/webos), [`androidtv`](https://github.com/stremio-origin/androidtv), [`tizen`](https://github.com/stremio-origin/tizen), [`android-phone`](https://github.com/stremio-origin/android-phone), [`ios`](https://github.com/stremio-origin/ios)) by [`simussu`](https://ko-fi.com/simussu).
- **Community Fork Features (`webos2`):** [`slvjtr1/webos2`](https://github.com/slvjtr1/webos2) by `slvjtr1` (Clean / Super Clean source filtering, "I use debrid" best-stream mode, subtitle mark & Arabic diacritics cleaning, subtitle drop shadow & outline-off options, faster best-stream start, buffering/seek fixes, and post-playback input reset).
- **Stremio:** [`Stremio`](https://github.com/Stremio) and the Stremio addon ecosystem ([stremio.com](https://www.stremio.com/)).
- **Torrents:** [`NuvioMedia/nuvio-engine`](https://github.com/NuvioMedia/nuvio-engine) (GPL-3.0) and `libtorrent`.
- **Media & Rendering:** `libmpv`, `FFmpeg`, `ANGLE`, `SDL2`, `FreeType`, `HarfBuzz`, `FriBidi`, `libass`, `libcurl`, `libwebp`.
- **Assets:** [Interface Sounds](https://kenney.nl/assets/interface-sounds) by Kenney (CC0), [`liquid-glass-react`](https://github.com/rdev/liquid-glass-react) by rdev, and [Twemoji](https://github.com/jdecked/twemoji) flags (CC-BY 4.0).

