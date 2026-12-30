<p align="center">
  <img src="assets/hero-banner.png" alt="Redshot — Native Windows Screenshot & Vulkan Editor built in Blood" width="100%" />
</p>

<p align="center">
  <a href="https://github.com/reyjakai/redshot/releases/latest">
    <img src="https://img.shields.io/github/v/release/reyjakai/redshot?style=for-the-badge&color=F5163A&label=RELEASE" alt="Latest Release" />
  </a>
  <a href="https://github.com/reyjakai/redshot/releases/latest">
    <img src="https://img.shields.io/badge/PRINTSCREEN-3.96%20ms-22C55E?style=for-the-badge" alt="3.96 ms PrintScreen" />
  </a>
  <a href="https://github.com/reyjakai/redshot/releases/latest">
    <img src="https://img.shields.io/badge/SIZE-1.15%20MiB-22C55E?style=for-the-badge" alt="1.15 MiB Standalone Binary" />
  </a>
  <img src="https://img.shields.io/badge/TRAY%20RAM-3.4%20MB-22C55E?style=for-the-badge" alt="3.4 MB Private RAM" />
  <img src="https://img.shields.io/badge/PLATFORM-WINDOWS%20%7C%20LINUX-3B82F6?style=for-the-badge" alt="Windows and Linux" />
  <img src="https://img.shields.io/badge/GPU-VULKAN%201.4-F5163A?style=for-the-badge" alt="Vulkan 1.4" />
  <img src="https://img.shields.io/badge/LANGUAGE-BLOOD%20v0.0.28-181822?style=for-the-badge" alt="Built in Blood" />
  <a href="LICENSE">
    <img src="https://img.shields.io/badge/LICENSE-MIT-3B82F6?style=for-the-badge" alt="MIT License" />
  </a>
</p>

<p align="center">
  <strong>Greenshot rebuilt natively in <a href="https://github.com/anomalyco/blood">Blood v0.0.28</a> + Vulkan 1.4 — for Windows &amp; Linux.</strong><br/>
  Zero Electron. Zero .NET. Zero D3D12. Zero external DLLs. Pure-Blood UI, TrueType fonts, PNG/JPEG/BMP codecs &amp; SHA-256 self-updater in a single <strong>1.15 MiB</strong> native binary.
</p>

<p align="center">
  <a href="#-quick-install"><strong>⬇ Quick Install (Windows &amp; Linux)</strong></a>
  &nbsp;&nbsp;•&nbsp;&nbsp;
  <a href="https://github.com/reyjakai/redshot/releases/latest">Releases</a>
  &nbsp;&nbsp;•&nbsp;&nbsp;
  <a href="#-benchmarks-vs-greenshot">Benchmarks</a>
  &nbsp;&nbsp;•&nbsp;&nbsp;
  <a href="#-features">Features</a>
  &nbsp;&nbsp;•&nbsp;&nbsp;
  <a href="#-shortcuts">Shortcuts</a>
  &nbsp;&nbsp;•&nbsp;&nbsp;
  <a href="#-build-from-source">Build from Source</a>
</p>

---

## 📦 Quick Install

### Windows (`x64`) — Recommended 1-Line Install
Installs to `%LOCALAPPDATA%\Programs\Redshot` with **zero UAC admin prompt**, verifies `SHA256SUMS.txt` (avoiding browser SmartScreen Mark-of-the-Web warnings), disables Windows 11's Snipping Tool `PrintScreen` hijack, creates a Start Menu shortcut + Settings uninstaller, enables tray autostart, and launches immediately:

**Inside PowerShell** *(do not prepend `powershell`)*:
```powershell
irm https://raw.githubusercontent.com/reyjakai/redshot/main/install.ps1 | iex
```

**From Command Prompt (`cmd.exe`) or Win+R:**
```bat
powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://raw.githubusercontent.com/reyjakai/redshot/main/install.ps1 | iex"
```

### Updating Redshot (Built-In Self-Updater)
Redshot `v0.4.3+` includes a pure-Blood, SHA-256-verified in-place updater (Windows & Linux) that checks GitHub Releases, **asks for confirmation before installing**, verifies the checksum, and restarts cleanly:
- **Tray menu:** Right-click the red tray icon → **Check for Updates**
- **Editor UI:** Open **Settings → Check for Updates**
- **CLI:** Run `redshot --update` (prompts to confirm; pass `--yes` to skip prompt) or `redshot --check-update`

Or install via **[Scoop](https://scoop.sh)**:
```powershell
scoop install https://raw.githubusercontent.com/reyjakai/redshot/main/scoop/redshot.json
```

*Prefer a portable `.exe`? Grab [`redshot.exe`](https://github.com/reyjakai/redshot/releases/latest) directly — open **Settings → Claim PrintScreen Key** inside Redshot to take over `PrintScreen` from Windows 11 Snipping Tool in one click.*

### Linux (`x86_64`) — 1-Line Install
Standalone native ELF binary linked **only against `libc` and `libm`** (dynamically loads `libvulkan.so.1` and `libX11.so.6` at runtime, plus optional `grim`/`slurp`/`wl-copy`/`tesseract` on Wayland):

```sh
curl -fsSL https://raw.githubusercontent.com/reyjakai/redshot/main/install.sh | sh
```

- **X11**: run `redshot --tray` for global `PrintScreen`, `Alt/Ctrl/Shift+PrintScreen`, `Ctrl+Alt+S`, and `Ctrl+Shift+O` hotkeys.
- **Wayland** (GNOME / KDE / Hyprland / Sway): bind `PrintScreen` in your desktop shortcut settings to `redshot --region` (and optionally `Ctrl+Shift+O` to `redshot --ocr`).

---

## ✨ Live Preview

### Native Vulkan 1.4 Annotation Editor
*Lazy-loaded on `Open in Vulkan Editor` — spins up `vulkan-1.dll` (`VK_KHR_win32_surface` + `VK_KHR_swapchain`) only while editing, then tears down 100% of GPU state when closed back to the system tray.*

<p align="center">
  <img src="assets/screenshot-editor.png" alt="Redshot v0.4.2 Native Vulkan 1.4 Annotation Editor" width="100%" />
</p>

### Frozen-Screen Multi-Monitor Capture, 8× Pixel Loupe & After-Capture Menu
*Instant PerMonitorV2 DPI capture across mixed-DPI displays, crimson crosshair guides, live `#RRGGBB` hex eyedropper (`C`), smart hover window snap (`Space` / click), and classic Greenshot popup menu with **Local OCR** and **Pin to Screen**.*

<p align="center">
  <img src="assets/screenshot-capture.png" alt="Redshot Frozen-Screen Region Capture with 8x Pixel Loupe and Popup Menu" width="100%" />
</p>

---

## ⚡ Benchmarks vs Greenshot

Measured live on Windows 11 (`5120 × 1440` dual-monitor, `NVIDIA GeForce RTX 4060 Ti`, `Blood v0.0.28`):

<p align="center">
  <img src="assets/benchmarks.png" alt="Redshot vs Greenshot Live Benchmarks" width="100%" />
</p>

| Metric | **Redshot `v0.4.3` (Blood 0.0.28 + Vulkan)** | **Greenshot (`.NET`)** | Improvement |
| :--- | :---: | :---: | :---: |
| **`PrintScreen` → Crosshair** | **`3.96–5.35 ms`** *(sub-frame!)* | `~110–160 ms` | **~25–30× faster** |
| **Install Size on Disk** | **`1.15 MiB`** (single `.exe`, incl. pure-Blood UI/fonts/codecs/updater) | `12.85 MiB` (100 files + `.NET`) | **11.2× smaller** |
| **Idle Private RAM (Tray)** | **`3.4 MB`** | `57.4 MB` | **16.9× less RAM** |
| **Idle Working Set (Tray)** | **`10.8 MB`** | `82.6 MB` | **7.6× less RAM** |
| **OS Handles (Tray)** | **`159`** | `719` | **4.5× fewer** |
| **Thread Count (Tray)** | **`4 threads`** | `8 threads` | **2.0× fewer** |
| **Idle CPU / GPU (Tray)** | **`0.0%` CPU / `0.0%` GPU** | `0.0%` CPU / `0.0%` GPU | Pure Win32 tray |
| **GPU Backend** | **Native Vulkan 1.4 (lazy)** | Legacy GDI+ (CPU) | Zero D3D12 |

---

## 🔥 Features

| Feature | Details |
| :--- | :--- |
| **🎯 Multi-Monitor Frozen-Screen Capture** | PerMonitorV2 DPI-aware capture across all screens — freezes menus, tooltips, and videos immediately on `PrintScreen`. |
| **🔍 8× Pixel Magnifier Loupe & Eyedropper** | Live zoomed pixel grid under the cursor with coordinates and `#RRGGBB` readout. Press `C` to copy the hex color straight to clipboard. |
| **🪟 Smart Hover Window Snap** | Hover any window and single-click (or press `Space`) for crisp DWM borderless capture (`DWMWA_EXTENDED_FRAME_BOUNDS`) with zero invisible Windows 11 shadows. |
| **🔤 Offline Local OCR (`Ctrl+Shift+O`)** | Built-in Windows 11 neural OCR (`Windows.Media.Ocr`) extracts text from any screen region straight to your clipboard — 100% offline, zero external DLLs. |
| **📌 Pin Screenshot to Screen (`Ctrl+P`)** | Float any capture as a borderless always-on-top reference window. Drag anywhere, scroll mouse wheel to adjust opacity (`25%–100%`), `Ctrl+C` to copy, right-click or `Esc` to close. |
| **🎨 One-Click Beautify (`G`)** | Wraps any screenshot in an obsidian-crimson gradient backdrop with anti-aliased rounded corners and soft drop shadow — ready for Twitter, GitHub PRs, or docs (undoable with `Ctrl+Z`). |
| **✏️ 12-Tool GPU Annotation Editor** | Anti-aliased **Arrow**, **Rect**, **Filled Box**, **Oval**, **Line**, **Multiply Highlighter**, **Freehand**, **Auto-Numbered Step Counter (`1..99`)**, **Irreversible Gaussian Blur**, **Irreversible Pixelate Censor**, **Text Callout**, and **Undoable Crop**. |
| **📋 Auto-Copy & Universal Export** | Automatically copies every finished screenshot (and editor edit) to the clipboard (`CF_DIB + PNG` on Windows, `image/png` on Linux; toggleable in Settings) so pasting works immediately in Discord, Chrome, Slack, Office, and Paint — plus pure-Blood `PNG`/`JPG`/`BMP` export (`Ctrl+S` / `Ctrl+Shift+S`). |
| **🪶 True Lazy-Tray Architecture** | Runs as a `3.4 MB` pure-Win32 tray daemon (`--tray`) with zero GPU memory allocated while idle; optional Windows autostart in Settings. |

---

## ⌨️ Shortcuts

### Global Hotkeys (Always Active in Tray)
| Shortcut | Action |
| :--- | :--- |
| `PrintScreen` *(or `Ctrl+Alt+S`)* | Capture Region (frozen screen + 8× loupe + window snap) |
| `Ctrl + Shift + O` | Capture Region → **Local Offline OCR** straight to clipboard |
| `Alt + PrintScreen` | Capture Active Window (borderless DWM bounds) |
| `Ctrl + PrintScreen` | Capture Full Screen (all monitors) |
| `Shift + PrintScreen` | Capture Last Region |

### Region Overlay Controls
| Key / Mouse | Action |
| :--- | :--- |
| **Drag** | Select custom rectangle |
| **Single-Click** or `Space` | Snap to highlighted window under cursor |
| `C` | Copy `#RRGGBB` hex color under cursor to clipboard |
| `Arrow Keys` / `Shift + Arrows` | Nudge cursor `1px` / `10px` |
| `Esc` or **Right-Click** | Cancel capture |

### Vulkan Editor Shortcuts
| Key | Tool / Action | Key | Tool / Action |
| :--- | :--- | :--- | :--- |
| `A` | Arrow | `B` | Irreversible Gaussian Blur |
| `R` / `F` | Rectangle / Filled Box | `M` | Irreversible Pixelate Censor |
| `E` / `L` | Ellipse / Line | `T` | Text Callout |
| `H` | Multiply Highlighter | `K` | Undoable Crop |
| `P` | Freehand Draw | `G` | **One-Click Beautify Frame** |
| `N` | Step Badge (`1`, `2`, `3`…) | `O` | **Copy Text (Local OCR)** |
| `Ctrl+C` | Copy (`CF_DIB + PNG`) | `Ctrl+P` | **Pin to Screen (Float)** |
| `Ctrl+S` / `Ctrl+Shift+S` | Quick Save / Save As… | `Ctrl+Z` / `Ctrl+Y` | Undo / Redo |

---

## 🏗️ Architecture

```text
redshot/
├── core/                 # Pure, FFI-free Blood v0.0.28 (100% unit-tested)
│   ├── model.blood       # EditorDoc, Undo/Redo snapshots, Crop, Beautify, AppConfig JSON
│   ├── render.blood      # Pure-Blood RGBA8 anti-aliased rasterizer, Blur, Pixelate, Beautify
│   ├── codec.blood       # Pure-Blood PNG/JPEG/BMP/PPM/CF_DIB codecs (`image` package)
│   ├── font_raster.blood # Pure-Blood TrueType UI font rasterizer & glyph cache (`text.font`)
│   ├── editor_ui.blood   # Pure-Blood unified Obsidian-Crimson Vulkan Editor UI & input router
│   └── tests.blood       # Unit test suite (`blood test`)
├── native/               # Pure-Blood OS/Wayland/clipboard/OCR logic + minimal C shims
│   ├── native.blood      # Cross-platform Blood OS layer & safe RedshotSys FFI wrappers
│   └── c/
│       ├── rs_vulkan.c   # Unified Windows + Linux dynamic Vulkan 1.3/1.4 MAILBOX presenter
│       ├── rs_window.c   # Thin Win32 window + event host (zero GDI UI)
│       ├── rs_capture.c  # Sub-4ms PerMonitorV2 capture, 8x loupe & popup menu
│       ├── rs_ocr.c      # Offline Windows 11 Windows.Media.Ocr WinRT engine
│       ├── rs_pin.c      # Borderless floating always-on-top pinned windows
│       ├── rs_os.c       # Pure-Win32 lazy tray daemon, hotkeys & clipboard paste helper
│       └── linux/        # Minimal X11 window, XGetImage capture/pin & hotkey shims
├── app/                  # Application orchestration & CLI (`--tray`, `--region`, `--ocr`)
├── install.ps1           # 1-line Windows installer (zero UAC, SHA-256 verified)
├── install.sh            # 1-line Linux x86_64 installer (SHA-256 verified)
├── scoop/redshot.json    # Scoop manifest for Windows
└── scripts/              # Multi-resolution icon generator & PE release build script
```

---

## 🛠️ Build from Source

Requires **[Blood `v0.0.28+`](https://github.com/anomalyco/blood)** and MSVC/Windows SDK (the Khronos Vulkan C headers are vendored in `native/c/vulkan/` — **no Vulkan SDK installation required**):

```powershell
# Typecheck, run pure-Blood unit tests, and lint
blood check
blood test
blood lint core native app

# Build optimized standalone Windows GUI binary with embedded icon (957 KiB)
.\scripts\build-release.ps1
```

Launch straight into the tray with `.\redshot.exe --tray`, or double-click `redshot.exe` to open the Vulkan editor immediately.

---

## 📄 License

Licensed under the [MIT License](LICENSE).
