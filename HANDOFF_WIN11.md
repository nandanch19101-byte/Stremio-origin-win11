# Stremio Origin — Windows 11 Port Handoff (`HANDOFF_WIN11.md`)

This document summarizes everything done to port `stremio-origin/webos` (C / SDL2 / GLES2) to **Windows 11**, all issues diagnosed and fixed, how to build and test, and where every modification lives so another AI agent can pick up immediately.

---

## 1. Directories & Upstream Reference

- **Active Windows Port Workspace**: `<repo-root>` (`stremio-origin-win11`)
- **Upstream Reference**: `stremio-origin/webos`
- **Reference Windows 11 Port** (same `win32/` + MSYS2 UCRT64 + ANGLE + `libmpv` pattern): `nuvio-native-legacy` (`win32/`)
- **Base Upstream**: `stremio-origin/webos` (chosen because it already separates OS/video behind `src/platform/plat.h` and `src/core/video.h`, and has a desktop `mac` target).

---

## 2. Toolchain & Build Commands

### Prerequisites
- **MSYS2 UCRT64** at `C:\msys64\ucrt64` with:
  - `gcc` / `g++` (GCC 16.2.0), `windres`, `objdump`, `cmake`, `ninja`
  - `SDL2` (`sdl2-compat` + `SDL3.dll`), `angleproject` (`libEGL.dll`, `libGLESv2.dll`), `mpv` (`libmpv-2.dll`), `curl`, `ffmpeg` (`libavformat`, `libavcodec`, `libswresample`, `libavutil`), `openssl` (4.1.1), `zlib`
- **Python 3.10+** (native Windows Python)

### Build App (`stremioorigin.exe`)
```powershell
cd <repo-root>
python win32\build.py
```
- Outputs `build\win\stremioorigin.exe` and stages **142 runtime DLLs**, `curl-ca-bundle.crt`, and `assets/` junction into `build\win\`.
- Static third-party archives (`freetype`, `harfbuzz`, `fribidi`, `cjson`, `qrcodegen`, `webp` with SSE2, `libass`) are cached in `build\win\tp\libtp.a` and `build\win\tp\libass.a`. Delete `build\win\tp\` to force a third-party rebuild.

### Build Standalone Installer (`build\installer.exe`)
```powershell
cd <repo-root>
python win32\make_installer.py build\installer.exe
```
- Compiles `win32\installer_stub.c` (with `win32\app.rc` / `stremio.ico`) and LZMS-packs `build\win\` (excluding `obj/` and `tp/`) into `build\installer.exe` (~79.7 MB, 2,456 files).

### Build Optional Native Plugin DLLs
1. **Seek Previews (`build\win\libsbprev.dll`)**:
   ```powershell
   $env:PATH = "C:\msys64\ucrt64\bin;" + $env:PATH
   gcc.exe -O2 -shared -std=gnu11 -DSBD_PREVIEW=1 -Isrc -IC:\msys64\ucrt64\include tools\dts\sbdts.c win32\dovi_stub.c -LC:\msys64\ucrt64\lib -lavformat -lavcodec -lswresample -lavutil -o build\win\libsbprev.dll
   ```
   *(Note: `-DSBD_PREVIEW=1` is required to compile `sbd_prev_get`.)*

2. **P2P Torrent Engine (`build\win\libsbengine.dll`)**:
   - Sources are in `build\engine\src` (`nuvio-engine` commit `99a1860` + `tools\engine\engine.patch`), `build\engine\deps\nuvio_boost-src` (Boost 1.86.0), and `build\engine\deps\nuvio_libtorrent-src` (`libtorrent 2.0.12` at `740a0b9aeabe00e762cc0efe4a0f27593db2550b`).
   - Rebuild after editing `build\engine\src\...`:
     ```powershell
     $env:PATH = "C:\msys64\ucrt64\bin;" + $env:PATH
     $R = (Get-Location).Path
     $W = "$R\build\engine"
     ninja -j 8 -C "$W\build-win" nuvio_engine
     g++.exe -std=c++20 -O2 -shared -I"$W\src\include" -I"$R\src" "$R\tools\engine\sbengine.cpp" "-Wl,--start-group" "$W\build-win\nuvio_engine.a" "$W\build-win\_deps\nuvio_libtorrent-build\libtorrent-rasterbar.a" "-Wl,--end-group" "-Wl,--defsym=_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC4EOS4_=_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1EOS4_" -lssl -lcrypto -lws2_32 -liphlpapi -lcrypt32 -lbcrypt -lmswsock -lpthread -o "$R\build\win\libsbengine.dll"
     ```

---

## 3. Architecture & Windows-Specific Changes

### New Files Added
- `win32\build.py` — Parallel UCRT64 build, `sbkeys.h`/`sbxk.h` generation, `windres` icon embedding, `objdump` DLL staging.
- `win32\win_compat.h` — Force-included (`-include win32/win_compat.h`) POSIX macros (`localtime_r`, `gmtime_r`, `timegm`, `rand_r`, `strcasestr`, `memmem`, `setenv`/`unsetenv`, `mkdir`, `rename`, `realpath`, `fsync`, `SHUT_WR`). **Do not `#define usleep` or `#define sleep`** (clashes with MinGW `<unistd.h>`), and **keep `<io.h>` + `<direct.h>` included before `#define mkdir`**.
- `win32\win_sys.c` — `WSAStartup` constructor, `dlopen`/`dlsym` (`LoadLibraryA`/`GetProcAddress`, auto-mapping `.so`/`.dylib` to `.dll`), `statvfs` (`GetDiskFreeSpaceExA`), `getifaddrs`/`freeifaddrs` (`GetAdaptersAddresses`), `sb_win_rename`/`fsync`/`mkdir`/`realpath`.
- `win32\compat_inc\` — Header shims for `dlfcn.h`, `ifaddrs.h`, `poll.h` (`WSAPoll`), `sys/socket.h`, `sys/statvfs.h`, `sys/resource.h`, `arpa/inet.h`, `netinet/in.h`, `netinet/tcp.h`, `net/if.h`.
- `win32\stremio.ico` & `win32\app.rc` — 256×256 icon converted from `assets\icon.png`.
- `win32\dovi_stub.c` — Stub for `sbdovi_to81` so `libsbprev.dll` links without Rust `libdovi`.
- `win32\installer_stub.c` & `win32\make_installer.py` — Standalone LZMS GUI installer/uninstaller.
- `src\platform\win\plat_win.c` — Window sizing (borderless `SDL_WINDOW_FULLSCREEN_DESKTOP` unless `SB_WINDOW=WxH`), `SDL_HINT_OPENGL_ES_DRIVER="1"` for ANGLE, `%LOCALAPPDATA%\StremioOrigin` data dir, key mapping, and `plat_pointer_visible()` no-op (keeps Windows cursor visible).
- `src\platform\win\mem_win.c` — `GlobalMemoryStatusEx` + `GetProcessMemoryInfo`.
- `src\platform\win\video_win.c` — Internal `libmpv` player (`vo=libmpv`, `hwdec=d3d11va,d3d11va-copy,auto-safe`, `mpv_render_context` FBO rendering, `video_win_underlay()`, `video_win_hole()`, `video_win_real()`, track selection, speed, seek, crop).

### Modified Upstream Files
- `src\main.c` — `SB_WIN` guards for signals/profiler, `video_win_underlay()`, `Ctrl+V`/`Shift+Insert` clipboard paste, `F11` fullscreen toggle, and `winControlsEvent()`/`winControlsDraw()` (yellow minimize + red close dots in top-right that auto-hide during active playback after 2.5s idle).
- `src\ui\gl.h` — `#elif defined(SB_WIN)` includes `<GLES2/gl2.h>` (ANGLE) with `precision mediump float;`.
- `src\ui\gfx.c` — `gfx_invalidate_state()` unbinds `libmpv`'s VAO (`glBindVertexArray(0)`), rebinds `vbos[vboCur]`, resets `GL_TEXTURE0`, `GL_BLEND`, `glBlendFuncSeparate`, and `glViewport`; `gfx_hole()` calls `video_win_hole()`.
- `src\ui\text.c` — Replaces `<sys/mman.h>` `mmap` with `malloc`/`read` and points fallback fonts to `%WINDIR%\Fonts`.
- `src\core\app.c` — Routes `app_pointer_move`/`app_pointer_button` during `player_open()` to `player_ptr()` on `SB_WIN`.
- `src\screens\player.c` — `player_ptr()` hit-tests the expanded focused pill (`P.focX.v .. P.focX.v + P.focW.v`) before checking `P.btns[i].x .. P.btns[i].x + P.btns[i].w`.
- `src\screens\search.c` — `enter()` calls `kbd_start()` automatically on `SB_WIN` when `S.zone == 0`.
- `src\screens\livepeek.c` — Calls `video_win_real()` on `SB_WIN`.
- `src\screens\cwmenu.c` — Renamed `static void close(void)` to `cw_close(void)` (clashed with `<io.h>` `close(int)`).
- `src\core\cast.c` — Added `sock_wouldblock()` (`WSAGetLastError()` for `WSAEWOULDBLOCK`/`WSAEINTR`) and `sock_close()` (`closesocket()`).
- `src\core\net.c` — Static `libcurl` linking on `_WIN32` (`#if defined(SB_MAC) || defined(_WIN32)`).
- `src\core\crashrep.c` & `src\core\applog.c` — **All remote crash reports, daily stats, and share-log uploads are disabled on `_WIN32`** (`crashrep_available()` returns `0`, `applog_share_start()` returns `0`, `SB_CRASH_URL` is `""`). Local logs go to `%LOCALAPPDATA%\StremioOrigin\applog.log`.
- `src\core\usb.c` — Stubbed out on Windows (not required).
- `src\core\p2p.c`, `src\core\seekprev.c`, `src\core\prevspike.c` — Windows `libsbengine.dll` / `libsbprev.dll` paths, `SDL_GetCPUCount()`, and `#ifndef _WIN32` guards for Linux-only syscalls.
- `src\core\httpd.c`, `src\core\hproxy.c`, `src\core\store.c` — `#ifndef _WIN32` guards for `fcntl(FD_CLOEXEC)`, `/proc/self/statm`, `utimensat`.
- `tools\dts\sbdts.c` & `tools\engine\sbengine.cpp` — Added `__declspec(dllexport)` for Windows DLL exports (`sbd_prev_get`, `sbe_get`).

---

## 4. Issues Diagnosed & Fixed (Quick Reference)

1. **`failed loading sdl3 library` on launch**: MSYS2's `SDL2.dll` is `sdl2-compat` and dynamically loads `SDL3.dll` at runtime (`objdump` doesn't see it). Fixed by explicitly adding `SDL3.dll` to `seeds` in `win32\build.py`.
2. **Shader compile/link failure (`[gfx] link: ...`)**: Without `SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1")` before `SDL_Init`, SDL used desktop `opengl32.dll` instead of ANGLE (`libEGL.dll` + `libGLESv2.dll`), rejecting GLES2 shaders. Fixed in `plat_win.c`.
3. **White rectangles instead of text/icons during playback**: `mpv_render_context_render()` left `libmpv`'s VAO, VBO, and blend state active. Fixed in `gfx.c`'s `gfx_invalidate_state()` (using `glBindVertexArray(0)` + `glBindBuffer(GL_ARRAY_BUFFER, vbos[vboCur])` + blend/viewport reset).
4. **Video black (`No render context set` / error `-16`)**: `mpv_render_context_create()` was initially deferred until the first draw frame, after `loadfile` had already started. Fixed by calling `ensure_render_ctx()` in `video_init()` and `video_load()`.
5. **Player UI buttons only hovered, clicking paused video**:
   - First, `app.c` suppressed pointer events during `player_open()` (webOS Magic Remote behavior) — fixed by routing to `player_ptr()`.
   - Second, hovering a right-side button in `player.c` slides `P.btns[i].x` left by `-lw` while expanding the accent pill `P.focX.v .. P.focX.v + P.focW.v`, so clicking the button's icon/label missed `P.btns[i].x .. + P.btns[i].w` and fell through to `toggle()`. Fixed in `player.c` by hit-testing `P.focX.v .. P.focX.v + P.focW.v` first.
6. **Cast 4-digit pairing code never appeared on screen**: UDP discovery (`8766`) worked, so the device appeared on the phone, but `cast.c`'s non-blocking TCP `recv()` (`8765`) checked `errno` instead of `WSAGetLastError() == WSAEWOULDBLOCK`, dropping the socket before receiving `{"t":"pair","code":""}`. Fixed with `sock_wouldblock()` and `closesocket()`.
7. **P2P torrents failed with `disk cache policy error: touch disk cache entry: Permission denied`**: MinGW `libstdc++`'s `std::filesystem::last_write_time()` fails with `ERROR_ACCESS_DENIED` on directories. Fixed in `build\engine\src\src\cache\disk_cache_manager.cpp` (guarded throw under `#ifndef _WIN32`) and rebuilt `libsbengine.dll`.
8. **GCC 16 `MinSizeRel` C++20 link error in `libsbengine.dll`**: `nuvio_engine.a` emitted an undefined reference to `std::__cxx11::basic_string<...>::C4EOS4_`, resolved via `-Wl,--defsym=_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC4EOS4_=_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1EOS4_`.

---

## 5. Useful Test Environment Variables

`stremio-origin` has built-in dev/test env vars in `src/main.c` and `src/core/`:
- `SB_SKIP_LOGIN=1` — Skip sign-in and open Home.
- `SB_WINDOW=1280x720` — Launch windowed instead of fullscreen (`F11` also toggles fullscreen).
- `SB_SHOT=path.png` + `SB_SHOT_FRAME=200` + `SB_SHOT_EXIT=1` — Capture a screenshot at frame N and exit.
- `SB_PLAY=<url_or_path>` + `SB_PLAY_TITLE=...` — Immediately open the player on that stream.
- `SB_P2PTEST="p2p://<40-hex-hash>/<idx>"` — Test `libsbengine.dll` torrent resolution.
- `SB_CAST_DEBUG=1` — Print the 4-digit cast pairing code to `stderr`.

---

## 6. Known Caveats for Future Work

- **Always stop `stremioorigin.exe` before rebuilding** (`Stop-Process -Name "stremioorigin" -Force -ErrorAction SilentlyContinue`), otherwise `ld.exe` or `build.py` DLL staging will fail with `Permission denied` / `WinError 32`.
- **`build\engine\` patches**: The `libtorrent` OpenSSL 4 fixes (`ASN1_STRING_get0_data` / `ASN1_STRING_length` in `build\engine\deps\nuvio_libtorrent-src\src\torrent.cpp`) and `disk_cache_manager.cpp` fix live inside `build\engine\`. Do not `git reset --hard` those two repos without re-applying them.
- **Keep `SB_CRASH_URL` empty and `crashrep.c` / `applog.c` upload paths disabled** so Windows port logs never go to the upstream `stremio-origin` developer's relay.
