#!/usr/bin/env python3
"""
Capture, sanitize, and export crisp high-DPI documentation screenshots of Apollo Desktop.

Uses Win32 PrintWindow(..., PW_RENDERFULLCONTENT) with DWM extended-frame cropping
to capture authentic, border-clean, dark-studio PNGs directly from Apollo.exe
without desktop/taskbar clutter, red annotations, or private license/path leaks.

Usage:
  python scripts/capture_docs_screenshots.py --capture-all
  python scripts/capture_docs_screenshots.py --export-from <dir>
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import json
import subprocess
import tempfile
import time
import urllib.request
from pathlib import Path
from typing import Any

from PIL import Image
import win32con
import win32gui
import win32process
import win32ui

REPO_ROOT = Path(__file__).resolve().parent.parent
APOLLO_EXE = REPO_ROOT / "juce" / "build" / "MultimodalMusicGen_artefacts" / "Release" / "Apollo.exe"
DOCS_ASSETS_DIR = REPO_ROOT / "web" / "site" / "assets" / "docs"
DEFAULT_STAGING_DIR = Path(tempfile.gettempdir()) / "apollo_docs_screenshots"

SESSION_NEOSOUL = REPO_ROOT / "output" / "apollo_session_20261217_131900.mmg"
AGENT_SETTINGS_PATH = Path.home() / ".apollo" / "agent_settings.json"
STEM_SERVER_SCRIPT = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"
STEM_VENV_PYTHON = Path.home() / ".apollo" / "venv-stem-gpu" / "Scripts" / "python.exe"
STEM_CHECKPOINT_DIR = Path.home() / ".apollo" / "models" / "ace-step-v1"

PW_RENDERFULLCONTENT = 0x00000002
DWMWA_EXTENDED_FRAME_BOUNDS = 9

SCREENSHOT_SPECS: list[dict[str, str]] = [
    {
        "id": "arrange-workspace",
        "filename": "01-arrange-workspace.png",
        "title": "Apollo Desktop Studio Arrange Workspace",
        "alt": "Apollo Desktop Arrange view showing transport controls at 84 BPM, the Producer Agent sidebar with a completed Neo-Soul generation, five color-coded MIDI tracks plus a Neural Brass audio stem, Master WAV and Follow toggles, and the bottom Analog synth strip.",
        "caption": "Full Apollo Desktop Studio workspace with Transport, Producer Agent sidebar, multi-track MIDI & Neural Stem arrangement lanes, Master WAV/Follow toggles, and the live Analog Synth Strip.",
        "section": "tutorial-first-song",
    },
    {
        "id": "mixer-console",
        "filename": "02-mixer-console.png",
        "title": "Pro Studio Mixer Console (Live Mix)",
        "alt": "Apollo Pro Studio Mixer open in Live Mix mode displaying five MIDI channel strips and a Neural Brass audio channel strip with volume faders, PAN, WID, REV, DLY knobs, Mute and Solo toggles, RET A Reverb, RET B Delay, and Master Bus metering.",
        "caption": "Docked Pro Studio Mixer in Live Mix mode with per-track faders, PAN/WID/REV/DLY sends, Mute/Solo controls, RET A/B Aux Returns, and the Master Bus meter.",
        "section": "tutorial-mixer-recording",
    },
    {
        "id": "piano-roll-midi",
        "filename": "03-piano-roll-midi.png",
        "title": "Piano Roll & Multi-Track MIDI Editor",
        "alt": "Apollo Piano Roll editing Studio Rhodes Mk1 Keys with labeled C3 to C6 keyboard keys, emerald MIDI chord and melody blocks, Ghost notes enabled from companion tracks, 1/8 grid snap, 16 Pads toggle, and Follow playhead controls.",
        "caption": "Piano Roll & MIDI Editor on Studio Rhodes Mk1 (Keys) featuring labeled octave keys, 1/8 grid snap, multi-track Ghost Notes overlay, and quick 16 Pads handoff.",
        "section": "tutorial-mixer-recording",
    },
    {
        "id": "stem-studio-chopper",
        "filename": "04-stem-studio-chopper.png",
        "title": "Neural Stem Studio & 16-Pad MPC Chopper",
        "alt": "Apollo Neural Stem Studio showing the Neural Brass audio stem waveform with 16 numbered chop slice guides, LUFS and peak loudness readout, Audition, Loop Stem, Refine, -> 16 Pads button, GAIN/NORM -16/TRIM/HPF/LPF/PAN knobs, and zero-crossing LOOP/REV/Z-Snap start and end controls.",
        "caption": "Neural Stem Studio & 16-Pad Chopper displaying the Neural Brass waveform sliced into 16 numbered chop regions with LUFS metering, zero-crossing Z-Snap loop controls, and one-click -> 16 Pads slicing.",
        "section": "tutorial-stems-mpc",
    },
    {
        "id": "synth-fx-rack",
        "filename": "05-synth-fx-rack.png",
        "title": "Multi-Engine Synth Suite & Master FX Chain Rack",
        "alt": "Apollo Desktop displaying the Multi-Engine Synth Suite with Basic, Analog, FM-Tine, Pluck, Drums, and Ensemble engines, eight rotary shaping knobs, and the docked FX Chain Rack on Master Bus LIVE showing EQ, Comp, and Limiter inserts with the real-time atomic DSP EQ Curve Inspector.",
        "caption": "Built-in Multi-Engine Synth Suite (Warm Analog Pad with Tone/Bite/Drive/Attack/Release/Glide/Breath/Space) paired with the live docked Master Bus FX Chain Rack (EQ -> Comp -> Limiter) and EQ Curve Inspector.",
        "section": "tutorial-synth-fx",
    },
    {
        "id": "settings-license-updater",
        "filename": "06-settings-license-updater.png",
        "title": "Producer Agent Settings: License Activation, Auto-Updater & BYOK",
        "alt": "Apollo Producer Agent Settings Providers & Auth tab displaying Plan Tier Pro (Ad-Free), placeholder License Key APOLLO-PRO-XXXX-XXXX-XXXX with Activate, Deactivate PC, and Upgrade buttons, 3-device offline grace status, SHA-256 Check Updates and Install Update controls, BYOK API key slots, and green Apollo is up to date status.",
        "caption": "Apollo Producer Agent Settings (Providers & Auth) showing Pro tier license activation, 3-PC seat management with 30-day offline grace, built-in SHA-256 auto-updater controls, and OS Credential Manager BYOK API key slots.",
        "section": "activation-models",
    },
    {
        "id": "neural-gpu-settings",
        "filename": "07-neural-gpu-settings.png",
        "title": "Local GPU (ACE-Step) Neural Stems & VRAM Lifecycle Controls",
        "alt": "Apollo Producer Agent Settings Neural Stems card configured for Local GPU (ACE-Step) at http://127.0.0.1:8790 with model ace-step-v1, green Connected: ace-step-v1 (Apache-2.0) badge, Start GPU, Free VRAM, Stop, Open Status Page buttons, and 7 min VRAM Idle Offload selector with +10m Extend.",
        "caption": "On-device Local GPU (ACE-Step v1 Apache-2.0) Neural Stem configuration with live connection status, Start GPU / Free VRAM / Stop controls, and automatic VRAM Idle Offload timer.",
        "section": "tutorial-stems-mpc",
    },
]

user32 = ctypes.windll.user32
dwmapi = ctypes.windll.dwmapi

try:
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception:
    try:
        user32.SetProcessDPIAware()
    except Exception:
        pass


def get_window_pid(hwnd: int) -> int:
    _, pid = win32process.GetWindowThreadProcessId(hwnd)
    return int(pid)


def enum_process_windows(pid: int | None = None, title_contains: str | None = None) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []

    def _cb(hwnd: int, _extra: Any) -> bool:
        if not win32gui.IsWindowVisible(hwnd):
            return True
        wpid = get_window_pid(hwnd)
        if pid is not None and wpid != pid:
            return True
        title = win32gui.GetWindowText(hwnd)
        if title_contains and title_contains.lower() not in title.lower():
            return True
        rect = win32gui.GetWindowRect(hwnd)
        w = rect[2] - rect[0]
        h = rect[3] - rect[1]
        if w < 50 or h < 50:
            return True
        cls = win32gui.GetClassName(hwnd)
        results.append({
            "hwnd": hwnd,
            "pid": wpid,
            "title": title,
            "class": cls,
            "rect": rect,
            "width": w,
            "height": h,
        })
        return True

    win32gui.EnumWindows(_cb, None)
    return results


def get_dwm_bounds(hwnd: int) -> tuple[int, int, int, int]:
    rect = wt.RECT()
    hr = dwmapi.DwmGetWindowAttribute(
        wt.HWND(hwnd),
        wt.DWORD(DWMWA_EXTENDED_FRAME_BOUNDS),
        ctypes.byref(rect),
        ctypes.sizeof(rect),
    )
    if hr == 0:
        return (rect.left, rect.top, rect.right, rect.bottom)
    return win32gui.GetWindowRect(hwnd)


def capture_window(hwnd: int, crop_dwm: bool = True) -> Image.Image:
    """Capture a window cleanly via Win32 PrintWindow(PW_RENDERFULLCONTENT)."""
    win_rect = win32gui.GetWindowRect(hwnd)
    width = win_rect[2] - win_rect[0]
    height = win_rect[3] - win_rect[1]

    hwnd_dc = win32gui.GetWindowDC(hwnd)
    mfc_dc = win32ui.CreateDCFromHandle(hwnd_dc)
    save_dc = mfc_dc.CreateCompatibleDC()
    bitmap = win32ui.CreateBitmap()
    bitmap.CreateCompatibleBitmap(mfc_dc, width, height)
    save_dc.SelectObject(bitmap)

    ok = user32.PrintWindow(wt.HWND(hwnd), wt.HDC(save_dc.GetSafeHdc()), wt.UINT(PW_RENDERFULLCONTENT))
    if not ok:
        save_dc.BitBlt((0, 0), (width, height), mfc_dc, (0, 0), win32con.SRCCOPY)

    bmp_info = bitmap.GetInfo()
    bmp_bytes = bitmap.GetBitmapBits(True)
    img = Image.frombuffer(
        "RGB",
        (bmp_info["bmWidth"], bmp_info["bmHeight"]),
        bmp_bytes,
        "raw",
        "BGRX",
        0,
        1,
    ).copy()

    win32gui.DeleteObject(bitmap.GetHandle())
    save_dc.DeleteDC()
    mfc_dc.DeleteDC()
    win32gui.ReleaseDC(hwnd, hwnd_dc)

    if crop_dwm:
        dwm = get_dwm_bounds(hwnd)
        dx0 = max(0, dwm[0] - win_rect[0])
        dy0 = max(0, dwm[1] - win_rect[1])
        dx1 = min(width, dwm[2] - win_rect[0])
        dy1 = min(height, dwm[3] - win_rect[1])
        if dx1 - dx0 > 100 and dy1 - dy0 > 100:
            img = img.crop((dx0, dy0, dx1, dy1))

    return img


def save_optimized_png(img: Image.Image, out_path: Path) -> dict[str, Any]:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    rgb = img.convert("RGB")
    rgb.save(out_path, format="PNG", optimize=True, compress_level=9)
    return {
        "filename": out_path.name,
        "width": rgb.width,
        "height": rgb.height,
        "bytes": out_path.stat().st_size,
    }


def focus_window(hwnd: int) -> None:
    try:
        if win32gui.IsIconic(hwnd):
            win32gui.ShowWindow(hwnd, win32con.SW_RESTORE)
        win32gui.SetForegroundWindow(hwnd)
    except Exception:
        pass
    time.sleep(0.15)


def resize_window_client(hwnd: int, target_w: int, target_h: int, x: int = 120, y: int = 40) -> None:
    win32gui.ShowWindow(hwnd, win32con.SW_RESTORE)
    win32gui.MoveWindow(hwnd, x, y, target_w + 16, target_h + 10, True)
    time.sleep(0.35)
    wrect = win32gui.GetWindowRect(hwnd)
    dwm = get_dwm_bounds(hwnd)
    extra_w = (wrect[2] - wrect[0]) - (dwm[2] - dwm[0])
    extra_h = (wrect[3] - wrect[1]) - (dwm[3] - dwm[1])
    win32gui.MoveWindow(hwnd, x, y, target_w + extra_w, target_h + extra_h, True)
    time.sleep(0.45)


def click_in_window(hwnd: int, rel_x: int, rel_y: int) -> None:
    focus_window(hwnd)
    dwm = get_dwm_bounds(hwnd)
    user32.SetCursorPos(dwm[0] + rel_x, dwm[1] + rel_y)
    time.sleep(0.08)
    user32.mouse_event(win32con.MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0)
    time.sleep(0.04)
    user32.mouse_event(win32con.MOUSEEVENTF_LEFTUP, 0, 0, 0, 0)
    time.sleep(0.08)


def scroll_in_window(hwnd: int, rel_x: int, rel_y: int, notches: int) -> None:
    focus_window(hwnd)
    dwm = get_dwm_bounds(hwnd)
    user32.SetCursorPos(dwm[0] + rel_x, dwm[1] + rel_y)
    time.sleep(0.08)
    step = -120 if notches < 0 else 120
    for _ in range(abs(notches)):
        user32.mouse_event(win32con.MOUSEEVENTF_WHEEL, 0, 0, step, 0)
        time.sleep(0.055)


def send_vk(vk: int, ctrl: bool = False, alt: bool = False) -> None:
    KEYEVENTF_KEYUP = 0x0002
    if ctrl:
        user32.keybd_event(win32con.VK_CONTROL, 0, 0, 0)
    if alt:
        user32.keybd_event(win32con.VK_MENU, 0, 0, 0)
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(0.03)
    user32.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)
    if alt:
        user32.keybd_event(win32con.VK_MENU, 0, KEYEVENTF_KEYUP, 0)
    if ctrl:
        user32.keybd_event(win32con.VK_CONTROL, 0, KEYEVENTF_KEYUP, 0)
    time.sleep(0.08)


def type_ascii(text: str) -> None:
    INPUT_KEYBOARD = 1
    KEYEVENTF_UNICODE = 0x0004
    KEYEVENTF_KEYUP = 0x0002

    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [
            ("wVk", wt.WORD),
            ("wScan", wt.WORD),
            ("dwFlags", wt.DWORD),
            ("time", wt.DWORD),
            ("dwExtraInfo", ctypes.POINTER(ctypes.c_ulong)),
        ]

    class _INPUT_UNION(ctypes.Union):
        _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]

    class INPUT(ctypes.Structure):
        _fields_ = [("type", wt.DWORD), ("u", _INPUT_UNION)]

    extra = ctypes.c_ulong(0)
    for ch in text:
        code = ord(ch)
        inp_down = INPUT(INPUT_KEYBOARD, _INPUT_UNION(ki=KEYBDINPUT(0, code, KEYEVENTF_UNICODE, 0, ctypes.pointer(extra))))
        inp_up = INPUT(INPUT_KEYBOARD, _INPUT_UNION(ki=KEYBDINPUT(0, code, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP, 0, ctypes.pointer(extra))))
        user32.SendInput(1, ctypes.byref(inp_down), ctypes.sizeof(INPUT))
        user32.SendInput(1, ctypes.byref(inp_up), ctypes.sizeof(INPUT))
        time.sleep(0.012)


def get_apollo_pid() -> int | None:
    out = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq Apollo.exe", "/FO", "CSV", "/NH"],
        capture_output=True,
        text=True,
        check=False,
    ).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split(",")]
        if len(parts) >= 2 and parts[0].lower() == "apollo.exe" and parts[1].isdigit():
            return int(parts[1])
    return None


def kill_tcp_port_owners(port: int) -> None:
    out = subprocess.run(["netstat", "-ano", "-p", "tcp"], capture_output=True, text=True, check=False).stdout
    pids: set[int] = set()
    suffix = f":{port}"
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 5 and parts[0].upper() == "TCP" and parts[1].endswith(suffix) and parts[3].upper() == "LISTENING":
            if parts[4].isdigit() and int(parts[4]) > 0:
                pids.add(int(parts[4]))
    for pid in pids:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)], check=False)


def stop_all_apollo(stem_proc: subprocess.Popen[Any] | None = None) -> None:
    if stem_proc is not None and stem_proc.poll() is None:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(stem_proc.pid)], check=False)
    kill_tcp_port_owners(8790)
    subprocess.run(["node", str(REPO_ROOT / "scripts" / "stop.js")], cwd=str(REPO_ROOT), check=False)
    time.sleep(0.6)
    pid = get_apollo_pid()
    if pid is not None:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(pid)], check=False)
        time.sleep(0.5)


def start_apollo_stack() -> int:
    subprocess.run(["node", str(REPO_ROOT / "scripts" / "start-all.js")], cwd=str(REPO_ROOT), check=True)
    deadline = time.time() + 25.0
    while time.time() < deadline:
        pid = get_apollo_pid()
        if pid is not None:
            wins = [w for w in enum_process_windows(pid=pid) if w["width"] > 800]
            if wins:
                time.sleep(4.5)
                return pid
        time.sleep(0.5)
    raise RuntimeError("Timed out waiting for Apollo.exe main window")


def start_real_stem_server() -> subprocess.Popen[Any] | None:
    if not STEM_VENV_PYTHON.exists() or not STEM_SERVER_SCRIPT.exists():
        return None
    cmd = [
        str(STEM_VENV_PYTHON),
        str(STEM_SERVER_SCRIPT),
        "--host", "127.0.0.1",
        "--port", "8790",
        "--dtype", "auto",
        "--isolate-stem", "auto",
        "--idle-offload-seconds", "420",
        "--cpu-offload",
    ]
    if STEM_CHECKPOINT_DIR.exists():
        cmd += ["--checkpoint-dir", str(STEM_CHECKPOINT_DIR)]
    proc = subprocess.Popen(
        cmd,
        cwd=str(REPO_ROOT),
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NO_WINDOW if hasattr(subprocess, "CREATE_NO_WINDOW") else 0,
    )
    deadline = time.time() + 25.0
    while time.time() < deadline:
        if proc.poll() is not None:
            return None
        try:
            with urllib.request.urlopen("http://127.0.0.1:8790/health", timeout=1.5) as resp:
                if resp.status == 200:
                    return proc
        except Exception:
            pass
        time.sleep(0.5)
    return proc


def open_project_via_dialog(pid: int, main_hwnd: int, file_path: Path) -> bool:
    click_in_window(main_hwnd, 406, 48)
    deadline = time.time() + 8.0
    dlg_hwnd = None
    while time.time() < deadline:
        for w in enum_process_windows(pid=pid):
            if w["hwnd"] != main_hwnd and (w["class"] == "#32770" or "open" in w["title"].lower()):
                dlg_hwnd = w["hwnd"]
                break
        if dlg_hwnd:
            break
        time.sleep(0.2)
    if not dlg_hwnd:
        return False

    time.sleep(0.45)
    focus_window(dlg_hwnd)
    send_vk(ord("N"), alt=True)
    time.sleep(0.2)
    send_vk(ord("A"), ctrl=True)
    type_ascii(str(file_path))
    time.sleep(0.2)
    send_vk(win32con.VK_RETURN)
    time.sleep(2.5)
    return True


def trigger_tools_menu_item(main_hwnd: int, down_count: int) -> None:
    click_in_window(main_hwnd, 508, 48)
    time.sleep(0.35)
    for _ in range(down_count):
        send_vk(win32con.VK_DOWN)
        time.sleep(0.06)
    send_vk(win32con.VK_RETURN)
    time.sleep(0.9)


def write_manifest(out_dir: Path) -> list[dict[str, Any]]:
    manifest: list[dict[str, Any]] = []
    for spec in SCREENSHOT_SPECS:
        png_path = out_dir / spec["filename"]
        if not png_path.exists():
            raise FileNotFoundError(f"Missing expected screenshot: {png_path}")
        with Image.open(png_path) as im:
            w, h = im.size
        size_bytes = png_path.stat().st_size
        manifest.append({
            "id": spec["id"],
            "filename": spec["filename"],
            "width": w,
            "height": h,
            "bytes": size_bytes,
            "title": spec["title"],
            "alt": spec["alt"],
            "caption": spec["caption"],
            "section": spec["section"],
        })
    manifest_path = out_dir / "screenshots.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest


def export_from_dir(src_dir: Path, mapping: dict[str, str], out_dir: Path = DOCS_ASSETS_DIR) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for target_filename, src_filename in mapping.items():
        src_path = src_dir / src_filename
        if not src_path.exists():
            raise FileNotFoundError(f"Source image not found: {src_path}")
        with Image.open(src_path) as im:
            info = save_optimized_png(im, out_dir / target_filename)
            print(f"Exported {info['filename']}: {info['width']}x{info['height']} ({info['bytes']} B)")
    manifest = write_manifest(out_dir)
    print(f"Wrote {out_dir / 'screenshots.json'} ({len(manifest)} entries)")


def capture_all(out_dir: Path = DOCS_ASSETS_DIR) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    settings_backup = AGENT_SETTINGS_PATH.read_bytes() if AGENT_SETTINGS_PATH.exists() else None
    stem_proc: subprocess.Popen[Any] | None = None

    try:
        stem_proc = start_real_stem_server()
        pid = start_apollo_stack()
        wins = enum_process_windows(pid=pid)
        main_win = max(wins, key=lambda w: w["width"] * w["height"])
        hwnd = main_win["hwnd"]
        resize_window_client(hwnd, 1600, 920, x=120, y=40)
        time.sleep(3.5)

        if not open_project_via_dialog(pid, hwnd, SESSION_NEOSOUL):
            raise RuntimeError("Failed to open Neo-Soul session via Open dialog")
        time.sleep(2.0)

        # 01: Arrange Workspace (Track 5 Analog Pad selected -> Synth Strip + 6 tracks + Master WAV/Follow)
        click_in_window(hwnd, 402, 635)
        time.sleep(0.5)
        click_in_window(hwnd, 610, 620)
        time.sleep(0.5)
        save_optimized_png(capture_window(hwnd), out_dir / "01-arrange-workspace.png")

        # 05: Multi-Engine Synth Suite + Master FX Chain Rack (EQ -> Comp -> Limiter + EQ Inspector)
        click_in_window(hwnd, 1550, 770)
        time.sleep(0.8)
        click_in_window(hwnd, 445, 666)
        time.sleep(0.5)
        click_in_window(hwnd, 740, 680)
        time.sleep(0.5)
        save_optimized_png(capture_window(hwnd), out_dir / "05-synth-fx-rack.png")
        trigger_tools_menu_item(hwnd, 2)
        time.sleep(0.5)

        # 02: Studio Mixer Console (Live Mix active)
        trigger_tools_menu_item(hwnd, 4)
        time.sleep(0.7)
        click_in_window(hwnd, 1288, 138)
        time.sleep(0.7)
        save_optimized_png(capture_window(hwnd), out_dir / "02-mixer-console.png")
        trigger_tools_menu_item(hwnd, 4)
        time.sleep(0.5)

        # 03: Piano Roll & MIDI Editor (Track 3 Studio Rhodes Mk1)
        click_in_window(hwnd, 496, 108)
        time.sleep(0.8)
        click_in_window(hwnd, 545, 138)
        time.sleep(0.35)
        for _ in range(6):
            send_vk(win32con.VK_UP)
            time.sleep(0.04)
        send_vk(win32con.VK_DOWN)
        send_vk(win32con.VK_DOWN)
        send_vk(win32con.VK_RETURN)
        time.sleep(0.9)
        save_optimized_png(capture_window(hwnd), out_dir / "03-piano-roll-midi.png")

        # 04: Neural Stem Studio & 16-Pad Chopper ([STEM] 6. Neural Brass + -> 16 Pads)
        click_in_window(hwnd, 545, 138)
        time.sleep(0.35)
        for _ in range(3):
            send_vk(win32con.VK_DOWN)
            time.sleep(0.06)
        send_vk(win32con.VK_RETURN)
        time.sleep(1.0)
        click_in_window(hwnd, 1455, 170)
        time.sleep(1.8)
        save_optimized_png(capture_window(hwnd), out_dir / "04-stem-studio-chopper.png")

        # 06 & 07: Settings -> Providers & Auth (sanitized license placeholder + Check Updates + Local GPU)
        click_in_window(hwnd, 332, 218)
        time.sleep(1.4)
        settings_wins = [w for w in enum_process_windows(pid=pid) if w["hwnd"] != hwnd and "settings" in w["title"].lower()]
        if settings_wins:
            shwnd = settings_wins[0]["hwnd"]
            click_in_window(shwnd, 400, 122)
            time.sleep(0.25)
            send_vk(win32con.VK_DOWN)
            time.sleep(0.1)
            send_vk(win32con.VK_RETURN)
            time.sleep(0.4)

            click_in_window(shwnd, 280, 152)
            time.sleep(0.15)
            send_vk(ord("A"), ctrl=True)
            type_ascii("APOLLO-PRO-XXXX-XXXX-XXXX")
            time.sleep(0.2)

            click_in_window(shwnd, 465, 260)
            time.sleep(2.5)
            save_optimized_png(capture_window(shwnd), out_dir / "06-settings-license-updater.png")

            scroll_in_window(shwnd, 340, 320, -20)
            time.sleep(0.6)
            save_optimized_png(capture_window(shwnd), out_dir / "07-neural-gpu-settings.png")

            send_vk(win32con.VK_ESCAPE)
            time.sleep(0.3)

        write_manifest(out_dir)
    finally:
        stop_all_apollo(stem_proc)
        if settings_backup is not None:
            AGENT_SETTINGS_PATH.write_bytes(settings_backup)


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture or export Apollo Desktop docs screenshots")
    parser.add_argument("--capture-all", action="store_true", help="Run full live capture into web/site/assets/docs/")
    parser.add_argument("--export-from", type=Path, help="Export verified staged PNGs into web/site/assets/docs/")
    args = parser.parse_args()

    if args.capture_all:
        capture_all(DOCS_ASSETS_DIR)
        return 0

    if args.export_from:
        mapping = {
            "01-arrange-workspace.png": "p3_01_arrange.png",
            "02-mixer-console.png": "p2_02_mixer.png",
            "03-piano-roll-midi.png": "p4_03_rhodes_piano_roll.png",
            "04-stem-studio-chopper.png": "p4_04b_chopper.png",
            "05-synth-fx-rack.png": "p3_05_synth_fx.png",
            "06-settings-license-updater.png": "p2_06_settings.png",
            "07-neural-gpu-settings.png": "p3_07_gpu_20.png",
        }
        export_from_dir(args.export_from, mapping, DOCS_ASSETS_DIR)
        return 0

    parser.print_help()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
