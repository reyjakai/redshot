#!/usr/bin/env python3
"""Standalone headless / offscreen / unfocused DirectX 11, OpenGL, and GDI game-capture test.

Builds scripts/test_headless_game.c with MSVC cl.exe, launches test windows completely offscreen
(-4000, -4000) or unfocused behind other windows (HWND_BOTTOM, WS_EX_NOACTIVATE) with zero focus
theft, captures them via redshot --shot-window, and fails on any blank, black, or wrong frame.
"""

import argparse
import ctypes
import glob
import json
import os
import subprocess
import sys
import tempfile
import time
from PIL import Image, ImageChops, ImageStat

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
HARNESS_SRC = os.path.join(SCRIPT_DIR, "test_headless_game.c")

user32 = ctypes.windll.user32
dwmapi = ctypes.windll.dwmapi


def compile_harness(build_dir: str) -> str:
    exe = os.path.join(build_dir, "test_headless_game.exe")
    obj = os.path.join(build_dir, "test_headless_game.obj")
    matches = glob.glob(r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Auxiliary\Build\vcvars64.bat")
    if not matches:
        raise RuntimeError("MSVC vcvars64.bat not found")
    vcvars = matches[0]
    cmd = (
        f'call "{vcvars}" >nul && cl /nologo /O2 /W3 "{HARNESS_SRC}" '
        f'/Fo:"{obj}" /Fe:"{exe}" /link user32.lib gdi32.lib d3d11.lib dxgi.lib dxguid.lib opengl32.lib'
    )
    res = subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=60)
    if res.returncode != 0:
        raise RuntimeError(f"Failed to build harness:\n{res.stdout}\n{res.stderr}")
    return exe


def verify_quadrants(png_path: str):
    if not os.path.exists(png_path) or os.path.getsize(png_path) < 200:
        return False, "missing or tiny PNG"
    with Image.open(png_path) as raw:
        im = raw.convert("RGB")
        w, h = im.size
        if w < 100 or h < 100:
            return False, f"unexpected small size {w}x{h}"

        def mean_at(fx: float, fy: float):
            px, py = int(w * fx), int(h * fy)
            box = im.crop((max(0, px - 10), max(0, py - 10), min(w, px + 10), min(h, py + 10)))
            return tuple(round(v, 1) for v in ImageStat.Stat(box).mean)

        tl = mean_at(0.22, 0.28)
        tr = mean_at(0.78, 0.28)
        bl = mean_at(0.22, 0.78)
        br = mean_at(0.78, 0.78)

    ok = (
        tl[0] > 180 and tl[1] < 90 and tl[2] < 100 and
        tr[1] > 160 and tr[0] < 90 and tr[2] < 130 and
        bl[2] > 180 and bl[0] < 90 and bl[1] < 150 and
        br[0] > 190 and br[1] > 140 and br[2] < 80
    )
    return ok, f"{w}x{h} {os.path.getsize(png_path)}B TL={tl} TR={tr} BL={bl} BR={br}"


def frames_differ(p1: str, p2: str) -> bool:
    with Image.open(p1) as i1, Image.open(p2) as i2:
        a, b = i1.convert("RGB"), i2.convert("RGB")
        if a.size != b.size:
            return True
        return sum(ImageStat.Stat(ImageChops.difference(a, b)).sum) > 0


def spawn_window(harness: str, mode: str, title: str, x: int, y: int, bottom: bool = False):
    args = [harness, "--mode", mode, "--title", title, "--x", str(x), "--y", str(y), "--w", "800", "--h", "600", "--timeout", "20"]
    if bottom:
        args.append("--bottom")
    proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    line = proc.stdout.readline().strip()
    if not line.startswith("READY"):
        err = proc.stderr.read()
        proc.kill()
        raise RuntimeError(f"Harness failed ({mode}/{title}): {line!r} {err!r}")
    hwnd = int(line.split("hwnd=")[1].split()[0], 16)
    time.sleep(0.18)
    return proc, hwnd


def capture(redshot_exe: str, query: str, out_path: str):
    t0 = time.perf_counter()
    res = subprocess.run([redshot_exe, "--shot-window", query, "--out", out_path], capture_output=True, text=True, timeout=15)
    dt = (time.perf_counter() - t0) * 1000.0
    return res.returncode, dt, res.stdout.strip(), res.stderr.strip()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True, help="Path to redshot.exe to test")
    ap.add_argument("--out-dir", default="", help="Directory for proof PNGs (defaults to temp dir)")
    args = ap.parse_args()

    out_dir = args.out_dir or tempfile.mkdtemp(prefix="redshot-game-test-")
    os.makedirs(out_dir, exist_ok=True)
    harness = compile_harness(out_dir)

    failures = []

    def check_case(name: str, mode: str, x: int, y: int, bottom: bool, move_offscreen: bool, cloak: bool, check_anim: bool):
        proc, hwnd = spawn_window(harness, mode, name, x, y, bottom=bottom)
        try:
            if move_offscreen:
                user32.SetWindowPos(hwnd, 0, -4000, -4000, 0, 0, 0x0001 | 0x0004 | 0x0010)
                time.sleep(0.25)
            if cloak:
                val = ctypes.c_int(1)
                dwmapi.DwmSetWindowAttribute(hwnd, 13, ctypes.byref(val), 4)
                time.sleep(0.20)
            query = hex(hwnd) if cloak else name
            out1 = os.path.join(out_dir, f"{name}.png")
            rc, dt, out, err = capture(args.exe, query, out1)
            if rc != 0:
                failures.append(f"{name}: rc={rc} out={out} err={err}")
                print(f"FAIL {name}: rc={rc} out={out}")
                return
            method = json.loads(out).get("method", "-")
            ok, info = verify_quadrants(out1)
            anim = ""
            if ok and check_anim:
                time.sleep(0.25)
                out2 = os.path.join(out_dir, f"{name}_frame2.png")
                rc2, _, _, _ = capture(args.exe, query, out2)
                moved = (rc2 == 0) and frames_differ(out1, out2)
                anim = f" | live_anim={'YES' if moved else 'STATIC'}"
                if not moved:
                    ok = False
            if not ok:
                failures.append(f"{name}: invalid frame ({info}{anim})")
            print(f"{'PASS' if ok else 'FAIL'} {name:28s} method={method:11s} {dt:5.1f}ms | {info}{anim}")
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()

    check_case("Game_Offscreen_D3D11",  "d3d11",  -4000, -4000, False, False, False, True)
    check_case("Game_Offscreen_GDI",    "gdi",    -4000, -4000, False, False, False, False)
    check_case("Game_Offscreen_OpenGL", "opengl",   120,   120, True,  True,  False, False)
    check_case("Game_Unfocused_D3D11",  "d3d11",    120,   120, True,  False, False, True)
    check_case("Game_Unfocused_OpenGL", "opengl",   140,   140, True,  False, False, True)
    check_case("Game_Cloaked_D3D11",    "d3d11",  -4000, -4000, False, False, True,  False)
    check_case("Game_Cloaked_GDI",      "gdi",    -4000, -4000, False, False, True,  False)

    if failures:
        print(f"\nFAILED ({len(failures)}): " + "; ".join(failures))
        return 1
    print(f"\nALL 7 HEADLESS GAME CAPTURE TESTS PASSED! Proofs in: {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
