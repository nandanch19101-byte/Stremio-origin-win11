#!/usr/bin/env python3
"""Build a standalone compressed Windows GUI installer.exe from build/win."""
import ctypes
import os
import shutil
import struct
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GCC = shutil.which("gcc") or r"C:\msys64\ucrt64\bin\gcc.exe"

STUB_C = os.path.join(REPO_ROOT, "win32", "installer_stub.c")
STUB_EXE = os.path.join(REPO_ROOT, "build", "win", "installer_stub.exe")
DIST_DIR = os.path.join(REPO_ROOT, "build", "win")
CHANGELOG_MD = os.path.join(REPO_ROOT, "CHANGELOG.md")
CHANGELOG_INC = os.path.join(DIST_DIR, "changelog_inc.h")

COMPRESS_ALGORITHM_LZMS = 5


def format_changelog_for_win32(md_text: str) -> str:
    lines = []
    for raw in md_text.replace("\r\n", "\n").splitlines():
        line = raw.replace("**", "").replace("`", "")
        if line.startswith("### "):
            line = line[4:].upper()
        elif line.startswith("## "):
            line = line[3:]
        elif line.startswith("# "):
            continue
        elif line.startswith("- "):
            line = "* " + line[2:]
        lines.append(line)
    return "\r\n".join(lines).strip()


def write_changelog_header() -> None:
    if os.path.exists(CHANGELOG_MD):
        with open(CHANGELOG_MD, "r", encoding="utf-8") as f:
            text = format_changelog_for_win32(f.read())
    else:
        text = "Stremio Origin for Windows 11 (v1.0.0)"
    escaped = (
        text.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\r\n", "\\r\\n")
        .replace("\n", "\\r\\n")
    )
    with open(CHANGELOG_INC, "w", encoding="utf-8") as f:
        f.write(f'static const char INSTALLER_CHANGELOG_TEXT[] = "{escaped}";\n')


def lzms_compress(raw: bytes, hcomp, cab) -> bytes:
    if not raw:
        return b""
    out_sz = ctypes.c_size_t(0)
    cab.Compress(hcomp, raw, len(raw), None, 0, ctypes.byref(out_sz))
    buf = (ctypes.c_ubyte * out_sz.value)()
    final_sz = ctypes.c_size_t(0)
    ok = cab.Compress(hcomp, raw, len(raw), buf, out_sz.value, ctypes.byref(final_sz))
    if not ok:
        raise RuntimeError(f"Cabinet Compress failed (err={ctypes.GetLastError()})")
    return bytes(buf[: final_sz.value])


def build_installer(out_exe: str) -> int:
    os.makedirs(os.path.dirname(STUB_EXE), exist_ok=True)
    os.makedirs(os.path.dirname(out_exe), exist_ok=True)
    write_changelog_header()

    res_obj = os.path.join(REPO_ROOT, "build", "win", "obj", "win32", "app_res.o")
    rc_path = os.path.join(REPO_ROOT, "win32", "app.rc")
    windres = shutil.which("windres") or r"C:\msys64\ucrt64\bin\windres.exe"
    if not os.path.exists(res_obj) and os.path.exists(rc_path) and os.path.exists(windres):
        os.makedirs(os.path.dirname(res_obj), exist_ok=True)
        subprocess.run([windres, rc_path, "-O", "coff", "-o", res_obj], check=False)

    cmd = [
        GCC,
        "-O2",
        "-Wall",
        "-Wextra",
        "-DHAS_GENERATED_CHANGELOG",
        f"-I{DIST_DIR}",
        STUB_C,
    ]
    if os.path.exists(res_obj):
        cmd.append(res_obj)
    cmd += [
        "-static",
        "-mwindows",
        "-lcomctl32",
        "-lole32",
        "-luuid",
        "-lshell32",
        "-ladvapi32",
        "-o",
        STUB_EXE,
    ]
    print("[installer] Compiling standalone stub...")
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(res.stdout + res.stderr, file=sys.stderr)
        return res.returncode

    entries = []
    for dp, dirnames, filenames in os.walk(DIST_DIR, followlinks=True):
        dirnames[:] = sorted(d for d in dirnames if d.lower() not in ("obj", "tp", "downloads"))
        for fn in sorted(filenames):
            if fn.lower() in ("objs.rsp", "installer_stub.exe", "changelog_inc.h"):
                continue
            full = os.path.join(dp, fn)
            rel = os.path.relpath(full, DIST_DIR).replace("\\", "/")
            entries.append((rel, full))
    if os.path.exists(CHANGELOG_MD):
        entries.append(("CHANGELOG.md", CHANGELOG_MD))

    print(f"[installer] Packing {len(entries)} files into {out_exe}...")
    with open(STUB_EXE, "rb") as sf:
        stub_bytes = sf.read()

    cab = ctypes.windll.cabinet
    cab.CreateCompressor.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    cab.CreateCompressor.restype = ctypes.c_int
    cab.Compress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
    cab.Compress.restype = ctypes.c_int
    cab.CloseCompressor.argtypes = [ctypes.c_void_p]
    cab.CloseCompressor.restype = ctypes.c_int

    hcomp = ctypes.c_void_p()
    if not cab.CreateCompressor(COMPRESS_ALGORITHM_LZMS, None, ctypes.byref(hcomp)):
        raise RuntimeError("CreateCompressor failed")

    payload_offset = len(stub_bytes)
    try:
        with open(out_exe, "wb") as out:
            out.write(stub_bytes)
            for rel, full in entries:
                rel_b = rel.encode("utf-8")
                with open(full, "rb") as rf:
                    raw = rf.read()
                comp = lzms_compress(raw, hcomp, cab) if raw else b""
                out.write(struct.pack("<H", len(rel_b)))
                out.write(rel_b)
                out.write(struct.pack("<II", len(raw), len(comp)))
                if comp:
                    out.write(comp)
            out.write(struct.pack("<QI4s", payload_offset, len(entries), b"NVPK"))
    finally:
        cab.CloseCompressor(hcomp)

    size_mb = os.path.getsize(out_exe) / (1024 * 1024)
    print(f"[installer] Built {out_exe} ({size_mb:.2f} MB, {len(entries)} files)")
    return 0


if __name__ == "__main__":
    default_out = os.path.join(REPO_ROOT, "build", "installer.exe")
    target = sys.argv[1] if len(sys.argv) > 1 else default_out
    raise SystemExit(build_installer(target))

