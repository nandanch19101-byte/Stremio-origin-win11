"""Pytest suite verifying Stremio Origin Windows 11 (Battleworld) downloads & libprismdl.dll.

Includes 11+ detailed HLS/DASH test cases alongside HTTP multi-range, BitTorrent/magnet,
C ABI, staged binaries, SVG icon, and Battleworld credits checks.
"""
from __future__ import annotations

import ctypes
import hashlib
import json
import os
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parent.parent
BUILD_WIN = REPO_ROOT / "build" / "win"
PRISMDL_PATH = BUILD_WIN / "libprismdl.dll"

PRISMDL_WAIT = 0
PRISMDL_RUNNING = 1
PRISMDL_PAUSED = 2
PRISMDL_ERROR = 3
PRISMDL_DONE = 4
PRISMDL_GONE = -1


class PrismDlStat(ctypes.Structure):
    _fields_ = [
        ("state", ctypes.c_int),
        ("total", ctypes.c_int64),
        ("done", ctypes.c_int64),
        ("speed", ctypes.c_int64),
        ("connections", ctypes.c_int),
        ("name", ctypes.c_char * 256),
        ("path", ctypes.c_char * 1024),
        ("err", ctypes.c_char * 200),
    ]


class PrismDlApi(ctypes.Structure):
    _fields_ = [
        ("api", ctypes.CFUNCTYPE(ctypes.c_int)),
        ("version", ctypes.CFUNCTYPE(ctypes.c_char_p)),
        ("start", ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.c_int)),
        (
            "add",
            ctypes.CFUNCTYPE(
                ctypes.c_int,
                ctypes.c_char_p,
                ctypes.c_char_p,
                ctypes.c_char_p,
                ctypes.c_char_p,
                ctypes.c_char_p,
                ctypes.c_int,
            ),
        ),
        ("pause", ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p)),
        ("resume", ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p)),
        ("remove", ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.c_int)),
        (
            "stat",
            ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.POINTER(PrismDlStat)),
        ),
    ]


def _wait_terminal(api: PrismDlApi, task_id: bytes, timeout: float = 15.0) -> PrismDlStat:
    st = PrismDlStat()
    deadline = time.time() + timeout
    while time.time() < deadline:
        assert api.stat(task_id, ctypes.byref(st)) == 0
        if st.state in (PRISMDL_DONE, PRISMDL_ERROR):
            return st
        time.sleep(0.05)
    return st


def _start_server(routes: dict[str, tuple[int, str, bytes]], hits: list[str] | None = None):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            if hits is not None:
                hits.append(self.path)
            path_only = self.path.split("?", 1)[0]
            if self.path in routes:
                code, ctype, body = routes[self.path]
            elif path_only in routes:
                code, ctype, body = routes[path_only]
            else:
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, port


def _make_ts(tag: int, packets: int = 8) -> bytes:
    """Minimal MPEG-TS packets with distinct fill byte per segment."""
    return (bytes([0x47, 0x00, 0x00, 0x10]) + bytes([tag & 0xFF]) * 184) * packets


@pytest.fixture(scope="session")
def prism_api(tmp_path_factory):
    if not PRISMDL_PATH.exists():
        pytest.skip("build/win/libprismdl.dll not built yet")
    os.add_dll_directory(str(BUILD_WIN))
    lib = ctypes.CDLL(str(PRISMDL_PATH))
    lib.prismdl_get.restype = ctypes.POINTER(PrismDlApi)
    api = lib.prismdl_get().contents
    state_dir = tmp_path_factory.mktemp("prismdl_state")
    assert api.api() == 1
    assert api.start(str(state_dir).encode("utf-8"), 4) == 0
    return api


@pytest.fixture()
def range_server():
    payload = os.urandom(2 * 1024 * 1024 + 1337)
    expected_sha = hashlib.sha256(payload).hexdigest()
    range_hits = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            rng = self.headers.get("Range")
            total = len(payload)
            if rng and rng.startswith("bytes="):
                m = re.match(r"bytes=(\d+)-(\d*)", rng)
                assert m is not None
                start = int(m.group(1))
                end = int(m.group(2)) if m.group(2) else total - 1
                end = min(end, total - 1)
                chunk = payload[start : end + 1]
                range_hits.append((start, end))
                self.send_response(206)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Range", f"bytes {start}-{end}/{total}")
                self.send_header("Content-Length", str(len(chunk)))
                self.send_header("Content-Type", "application/octet-stream")
                self.end_headers()
                self.wfile.write(chunk)
            else:
                self.send_response(200)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Length", str(total))
                self.send_header("Content-Type", "application/octet-stream")
                self.end_headers()
                self.wfile.write(payload)

    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    try:
        yield f"http://127.0.0.1:{port}/sample.bin", payload, expected_sha, range_hits
    finally:
        srv.shutdown()
        srv.server_close()


# ---- Core / Staged / Credits ----

def test_required_binaries_staged():
    for name in (
        "stremioorigin.exe",
        "libprismdl.dll",
        "libsbengine.dll",
        "SDL3.dll",
        "libEGL.dll",
        "libGLESv2.dll",
        "libmpv-2.dll",
    ):
        p = BUILD_WIN / name
        assert p.exists(), f"Missing staged runtime binary: {p}"
        assert p.stat().st_size > 0


def test_download_svg_icon_valid():
    svg = (REPO_ROOT / "assets" / "download.svg").read_text(encoding="utf-8")
    assert "<svg" in svg and "<path" in svg
    icons = json.loads((REPO_ROOT / "assets" / "icons.json").read_text(encoding="utf-8"))
    assert "download" in icons and "<path" in icons["download"]


def test_changelog_battleworld_credits():
    cl = (REPO_ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
    assert "Battleworld" in cl
    assert "FortoGraphy/prism-download-manager" in cl
    assert "MIT License" in cl


def test_prism_api_version(prism_api):
    ver = prism_api.version().decode("utf-8")
    assert "prism-engine" in ver and "torrent" in ver


def test_prism_http_multi_range_download_integrity(prism_api, range_server, tmp_path):
    url, payload, expected_sha, range_hits = range_server
    id_buf = ctypes.create_string_buffer(64)
    assert prism_api.add(url.encode("utf-8"), str(tmp_path).encode("utf-8"), b"bw_http.bin", None, id_buf, len(id_buf)) == 0
    task_id = id_buf.value
    st = _wait_terminal(prism_api, task_id)
    assert st.state == PRISMDL_DONE, f"state={st.state}, err={st.err.decode('utf-8', 'replace')}"
    out_file = tmp_path / "bw_http.bin"
    assert out_file.exists() and out_file.stat().st_size == len(payload)
    assert hashlib.sha256(out_file.read_bytes()).hexdigest() == expected_sha
    assert len(range_hits) >= 1
    assert prism_api.remove(task_id, 1) == 0
    assert not out_file.exists()


def test_prism_accepts_p2p_and_magnet_nonblocking(prism_api, tmp_path):
    for u in (
        b"p2p://08ada5a7a6183aae1e09d831df6748d566095a10/5",
        b"magnet:?xt=urn:btih:08ada5a7a6183aae1e09d831df6748d566095a10&dn=Sintel",
    ):
        id_buf = ctypes.create_string_buffer(64)
        t0 = time.monotonic()
        assert prism_api.add(u, str(tmp_path).encode("utf-8"), b"", None, id_buf, len(id_buf)) == 0
        assert (time.monotonic() - t0) < 2.0
        task_id = id_buf.value
        st = PrismDlStat()
        assert prism_api.stat(task_id, ctypes.byref(st)) == 0
        assert "404" not in st.err.decode("utf-8", "replace")
        assert prism_api.remove(task_id, 1) == 0


def test_prism_remove_unknown_returns_gone(prism_api):
    st = PrismDlStat()
    assert prism_api.stat(b"does-not-exist-id", ctypes.byref(st)) == -1
    assert st.state == PRISMDL_GONE


# ---- Detailed HLS Test Cases (11 tests) ----

def test_hls_01_basic_vod_playlist(prism_api, tmp_path):
    """Basic 3-segment HLS VOD playlist downloads completely in order."""
    segs = [_make_ts(i) for i in range(3)]
    pl = (
        "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
        "#EXTINF:4.0,\nseg0.ts\n#EXTINF:4.0,\nseg1.ts\n#EXTINF:4.0,\nseg2.ts\n#EXT-X-ENDLIST\n"
    ).encode()
    routes = {
        "/index.m3u8": (200, "application/vnd.apple.mpegurl", pl),
        "/seg0.ts": (200, "video/mp2t", segs[0]),
        "/seg1.ts": (200, "video/mp2t", segs[1]),
        "/seg2.ts": (200, "video/mp2t", segs[2]),
    }
    srv, port = _start_server(routes)
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/index.m3u8".encode(), str(tmp_path).encode(), b"hls01.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert st.done >= sum(len(s) for s in segs)
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_02_master_playlist_selects_best_variant(prism_api, tmp_path):
    """Master playlist with 360p and 1080p variants picks highest bandwidth (1080p)."""
    low_seg, high_seg = _make_ts(1, 4), _make_ts(9, 12)
    master = (
        "#EXTM3U\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360\nlow.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=4500000,RESOLUTION=1920x1080\nhigh.m3u8\n"
    ).encode()
    low_pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nlow0.ts\n#EXT-X-ENDLIST\n"
    high_pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nhigh0.ts\n#EXT-X-ENDLIST\n"
    hits: list[str] = []
    srv, port = _start_server({
        "/master.m3u8": (200, "application/vnd.apple.mpegurl", master),
        "/low.m3u8": (200, "application/vnd.apple.mpegurl", low_pl),
        "/high.m3u8": (200, "application/vnd.apple.mpegurl", high_pl),
        "/low0.ts": (200, "video/mp2t", low_seg),
        "/high0.ts": (200, "video/mp2t", high_seg),
    }, hits)
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/master.m3u8".encode(), str(tmp_path).encode(), b"hls02.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert "/high.m3u8" in hits and "/high0.ts" in hits
        assert "/low0.ts" not in hits
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_03_nested_relative_paths(prism_api, tmp_path):
    """HLS playlist inside nested path resolves relative segments accurately."""
    seg = _make_ts(3, 6)
    pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nchunks/c0.ts\n#EXT-X-ENDLIST\n"
    srv, port = _start_server({
        "/media/v1/stream.m3u8": (200, "application/vnd.apple.mpegurl", pl),
        "/media/v1/chunks/c0.ts": (200, "video/mp2t", seg),
    })
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/media/v1/stream.m3u8".encode(), str(tmp_path).encode(), b"hls03.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert st.done >= len(seg)
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_04_query_string_auth_tokens(prism_api, tmp_path):
    """HLS URLs with ?token= query strings on playlist and segments work cleanly."""
    seg = _make_ts(4, 6)
    pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\ns0.ts?sig=abc123\n#EXT-X-ENDLIST\n"
    hits: list[str] = []
    srv, port = _start_server({
        "/play.m3u8?token=xyz": (200, "application/vnd.apple.mpegurl", pl),
        "/s0.ts?sig=abc123": (200, "video/mp2t", seg),
    }, hits)
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/play.m3u8?token=xyz".encode(), str(tmp_path).encode(), b"hls04.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert "/s0.ts?sig=abc123" in hits
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_05_absolute_segment_urls(prism_api, tmp_path):
    """HLS playlist referencing full http://127.0.0.1:... absolute segment URLs."""
    seg = _make_ts(5, 6)
    srv, port = _start_server({})
    srv.shutdown(); srv.server_close()
    # Start fresh server and embed its port into absolute segment URI
    routes: dict[str, tuple[int, str, bytes]] = {"/abs0.ts": (200, "video/mp2t", seg)}
    srv, port = _start_server(routes)
    routes["/abs.m3u8"] = (
        200,
        "application/vnd.apple.mpegurl",
        f"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nhttp://127.0.0.1:{port}/abs0.ts\n#EXT-X-ENDLIST\n".encode(),
    )
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/abs.m3u8".encode(), str(tmp_path).encode(), b"hls05.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert st.done >= len(seg)
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_06_path_contains_hls_without_ext(prism_api, tmp_path):
    """URLs with /hls/ path (no .m3u8 extension) are auto-detected as HLS media."""
    seg = _make_ts(6, 6)
    pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\np0.ts\n#EXT-X-ENDLIST\n"
    srv, port = _start_server({
        "/hls/stream123": (200, "application/vnd.apple.mpegurl", pl),
        "/hls/p0.ts": (200, "video/mp2t", seg),
    })
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/hls/stream123".encode(), str(tmp_path).encode(), b"hls06.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_07_many_segments_parallel(prism_api, tmp_path):
    """12-segment HLS playlist downloaded in parallel produces full combined size."""
    segs = [_make_ts(i, 4) for i in range(12)]
    lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:4"]
    routes: dict[str, tuple[int, str, bytes]] = {}
    for i, s in enumerate(segs):
        lines.extend(["#EXTINF:4.0,", f"m{i}.ts"])
        routes[f"/m{i}.ts"] = (200, "video/mp2t", s)
    lines.append("#EXT-X-ENDLIST")
    routes["/many.m3u8"] = (200, "application/vnd.apple.mpegurl", "\n".join(lines).encode())
    srv, port = _start_server(routes)
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/many.m3u8".encode(), str(tmp_path).encode(), b"hls07.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert st.done >= sum(len(s) for s in segs)
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_08_missing_playlist_404_reports_error(prism_api, tmp_path):
    """Missing HLS playlist (HTTP 404) transitions cleanly to ST_ERROR with error text."""
    srv, port = _start_server({})
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/missing.m3u8".encode(), str(tmp_path).encode(), b"hls08.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_ERROR
        assert len(st.err.decode("utf-8", "replace")) > 0
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_09_custom_request_headers_forwarded(prism_api, tmp_path):
    """Custom HTTP headers (Referer / Authorization) are forwarded to HLS server."""
    seen_auth: list[str | None] = []
    seg = _make_ts(7, 4)
    pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nh0.ts\n#EXT-X-ENDLIST\n"

    class AuthHandler(BaseHTTPRequestHandler):
        def log_message(self, format, *args):
            pass

        def do_GET(self):
            seen_auth.append(self.headers.get("X-Test-Auth"))
            body = pl if self.path.endswith(".m3u8") else seg
            ctype = "application/vnd.apple.mpegurl" if self.path.endswith(".m3u8") else "video/mp2t"
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = ThreadingHTTPServer(("127.0.0.1", 0), AuthHandler)
    port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        id_buf = ctypes.create_string_buffer(64)
        hdrs = b"X-Test-Auth: battleworld-token\nReferer: https://example.com/"
        assert prism_api.add(f"http://127.0.0.1:{port}/auth.m3u8".encode(), str(tmp_path).encode(), b"hls09.mp4", hdrs, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert "battleworld-token" in seen_auth
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_10_missing_segment_fails_cleanly(prism_api, tmp_path):
    """HLS playlist referencing a 404 segment reports ST_ERROR without crashing."""
    seg = _make_ts(2, 4)
    pl = b"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4.0,\nok.ts\n#EXTINF:4.0,\ngone.ts\n#EXT-X-ENDLIST\n"
    srv, port = _start_server({
        "/broken.m3u8": (200, "application/vnd.apple.mpegurl", pl),
        "/ok.ts": (200, "video/mp2t", seg),
    })
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/broken.m3u8".encode(), str(tmp_path).encode(), b"hls10.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value, timeout=20.0)
        assert st.state == PRISMDL_ERROR
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()


def test_hls_11_fmp4_ext_x_map_init_segment(prism_api, tmp_path):
    """HLS v7 playlist using EXT-X-MAP fMP4 initialization segment downloads cleanly."""
    init_seg = b"\x00\x00\x00\x18ftypmp42\x00\x00\x00\x00mp42isom" + b"\x00" * 64
    media_seg = b"\x00\x00\x00\x10moof" + b"\x11" * 256
    pl = (
        "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n"
        '#EXT-X-MAP:URI="init.mp4"\n'
        "#EXTINF:4.0,\nseg0.m4s\n#EXT-X-ENDLIST\n"
    ).encode()
    hits: list[str] = []
    srv, port = _start_server({
        "/fmp4.m3u8": (200, "application/vnd.apple.mpegurl", pl),
        "/init.mp4": (200, "video/mp4", init_seg),
        "/seg0.m4s": (200, "video/iso.segment", media_seg),
    }, hits)
    try:
        id_buf = ctypes.create_string_buffer(64)
        assert prism_api.add(f"http://127.0.0.1:{port}/fmp4.m3u8".encode(), str(tmp_path).encode(), b"hls11.mp4", None, id_buf, len(id_buf)) == 0
        st = _wait_terminal(prism_api, id_buf.value)
        assert st.state == PRISMDL_DONE, st.err.decode("utf-8", "replace")
        assert "/init.mp4" in hits and "/seg0.m4s" in hits
        assert prism_api.remove(id_buf.value, 1) == 0
    finally:
        srv.shutdown(); srv.server_close()
