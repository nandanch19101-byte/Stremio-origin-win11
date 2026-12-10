# Changelog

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
