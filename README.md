<p align="center">
  <img src="assets/hero-banner.png" alt="Redshot — Native Screenshot & Annotation Editor built in Blood" width="100%" />
</p>

<p align="center">
  <a href="https://github.com/reyjakai/redshot/releases/latest">
    <img src="https://img.shields.io/github/v/release/reyjakai/redshot?style=for-the-badge&color=F5163A&label=RELEASE" alt="Latest Release" />
  </a>
  <img src="https://img.shields.io/badge/PLATFORM-WINDOWS%20%7C%20LINUX-3B82F6?style=for-the-badge" alt="Windows and Linux" />
  <img src="https://img.shields.io/badge/RENDERER-PURE%20BLOOD%202D%20CPU-22C55E?style=for-the-badge" alt="Pure Blood Software Renderer" />
  <img src="https://img.shields.io/badge/LANGUAGE-BLOOD%20v0.0.30-181822?style=for-the-badge" alt="Built in Blood" />
  <a href="LICENSE">
    <img src="https://img.shields.io/badge/LICENSE-MIT-3B82F6?style=for-the-badge" alt="MIT License" />
  </a>
</p>

<p align="center">
  <strong>Lightweight native screenshot &amp; annotation editor built in <a href="https://github.com/anomalyco/blood">Blood v0.0.30</a> — for Windows &amp; Linux.</strong><br/>
  Zero Electron. Zero .NET. Zero GPU/Vulkan overhead. Pure-Blood DPI-aware editor UI, TrueType font rasterizer, PNG/JPEG/BMP codecs &amp; SHA-256 self-updater in a single standalone native binary.
</p>

---

## 📦 Quick Install

### Windows (`x64`) — 1-Line Install
Installs to `%LOCALAPPDATA%\Programs\Redshot` with **zero UAC prompt**, strictly verifies `SHA256SUMS.txt` (fail-closed), disables Windows 11 Snipping Tool's `PrintScreen` hijack, creates a Start Menu shortcut + Settings uninstaller, enables tray autostart, and launches in the system tray:

**Inside PowerShell:**
```powershell
irm https://raw.githubusercontent.com/reyjakai/redshot/main/install.ps1 | iex
```

**From Command Prompt (`cmd.exe`) or Win+R:**
```bat
powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://raw.githubusercontent.com/reyjakai/redshot/main/install.ps1 | iex"
```

### Linux (`x86_64`) — 1-Line Install
Standalone native ELF binary linked **only against `libc`, `libm`, `libdl`, and `libpthread`** (dynamically loads `libX11.so.6` at runtime, plus optional `grim`/`slurp`/`wl-copy`/`wl-paste`/`tesseract` on Wayland):

```sh
curl -fsSL https://raw.githubusercontent.com/reyjakai/redshot/main/install.sh | sh
```

- **X11**: run `redshot --tray` for global `PrintScreen`, `Alt/Ctrl/Shift+PrintScreen`, `Ctrl+Alt+S`, and `Ctrl+Shift+O` hotkeys (running `redshot` again signals the running instance to open the editor).
- **Wayland** (GNOME / KDE / Hyprland / Sway): bind `PrintScreen` in your desktop shortcut settings to `redshot --region` (and optionally `Ctrl+Shift+O` to `redshot --ocr`).

### Updating Redshot (Built-In Self-Updater)
- **Tray menu (Windows):** Right-click the red tray icon → **Check for Updates**
- **Editor UI:** Open **Settings → Check for Updates**
- **CLI:** Run `redshot --update` (prompts to confirm; pass `--yes` to skip prompt) or `redshot --check-update`

### Headless Agent & Game-Dev Automation CLI
Non-interactive commands print structured JSON on `stdout`, never open the editor or steal focus, and default to `--no-hud` (no recording border/pill):

```powershell
# Discover visible windows and exact DWM coordinates
redshot --list-windows

# Capture a specific window by case-insensitive title substring (HDR-aware)
redshot --shot-window "Keep on Truckin" --out frame.png

# Capture with offline local OCR included in the JSON response
redshot --shot-window "Keep on Truckin" --ocr --out hud.png

# Capture any screen rectangle x,y,w,h
redshot --shot-rect 100,100,1280,720 --out crop.png

# Record a game window at 60 FPS (NVENC H.264, isolated zero-leak worker)
redshot --record-window "Keep on Truckin" --duration 4.5 --fps 60 --out clip.mp4

# Record any screen rectangle x,y,w,h
redshot --record-rect 0,0,1920,1080 --duration 3 --fps 30 --cursor --out clip.mp4
```

---

## 🔥 Features

| Feature | Details |
| :--- | :--- |
| **🎯 True Frozen-Screen Capture (HDR-Aware on Windows)** | Captures the virtual desktop synchronously **before** focusing the overlay (with `CAPTUREBLT`), keeping context menus, tooltips, and videos intact. On Windows 11 HDR monitors, dynamically uses DXGI Desktop Duplication with FP16 scRGB → sRGB tone-mapping so HDR screenshots don't blow out to white. |
| **🎬 Low-Overhead Region Video Capture (`Ctrl+Shift+R`)** | Drag any screen region to record crisp H.264 High Profile MP4 (`30` or `60 FPS`, auto-scaled high bitrate). On Windows, dynamically loads DXGI Desktop Duplication + Windows Media Foundation hardware H.264 encoder ONLY while recording (zero idle overhead, automatic GDI fallback for multi-monitor spans/RDP, non-captured crimson border + floating `REC MM:SS \| Stop` pill). On Linux, drives `wf-recorder` (Wayland) or `ffmpeg` `x11grab` (X11). |
| **🔍 8× Pixel Magnifier Loupe & Eyedropper (Win & X11)** | Live zoomed pixel grid under the cursor with coordinates and `#RRGGBB` readout. Press `C` to copy hex color to clipboard, `Arrow` / `Shift+Arrows` to nudge 1px/10px, and click / `Space` to snap to hovered windows. |
| **⏱️ Delayed Capture (0s / 3s / 5s)** | Configure capture delay in Settings, Tray menu, or `--delay <sec>` for capturing transient hover states and menus. |
| **✏️ Selectable & Editable Vector Annotations** | **Select/Move/Resize/Delete (`V` / `Del`)**, **Arrow (`A`)**, **Rectangle (`R`)**, **Opaque Filled Box (`F`)**, **Ellipse (`E`)**, **Line (`L`)**, **Multiply Highlighter (`H`)**, **Freehand (`P`)**, **Auto-Numbered TrueType Step Badges (`N`)**, **O(W×H) Box Blur (`B`)**, **Mosaic Pixelate (`M`)**, **TrueType Multiline Text Callout (`T`)**, and **Undoable Crop (`K`)**. Hold `Shift` while dragging to constrain angles (45°) or 1:1 aspect ratio. *(Note: for redacting passwords/secrets, use **Filled Box (`F`)** solid blackout rather than Blur/Pixelate.)* |
| **🖥️ DPI-Aware Editor with Zoom, Pan, Open & Paste** | Scales cleanly across PerMonitorV2 DPIs (`100%–250%`), supports **Mouse-Wheel Zoom**, **Middle-Drag / `Space`+Drag Pan**, **Open Image (`Ctrl+O`)**, **Paste Image (`Ctrl+V`)**, and **Drag-and-Drop** onto the editor window. |
| **🔤 Offline Local OCR (`Ctrl+Shift+O`)** | Windows 11 offline neural OCR (`Windows.Media.Ocr` on a dedicated MTA worker thread, preserving line breaks) and `tesseract` on Linux (using private user runtime temp files). |
| **📌 Pin Screenshot to Screen (`Ctrl+P`)** | Float any capture always-on-top. Drag to move, **Mouse Wheel** for opacity (`25%–100%`), **`Ctrl+Wheel`** to resize (`25%–300%` on Windows), `Ctrl+C` to copy, right-click or `Esc` to close. |
| **🎨 One-Click Beautify (`G`)** | Wraps any screenshot in an obsidian-crimson gradient frame with anti-aliased rounded corners and soft drop shadow (undoable with `Ctrl+Z`). |
| **🪶 Zero-GPU Presenter & Clean Memory Release** | Renders directly in pure Blood and blits via persistent Win32 `DIBSection` / X11 `XPutImage` (never waking a discrete GPU). Releasing exports and closing to tray frees the editor framebuffer, fonts, and completed captures cleanly. |

---

## ⌨️ Shortcuts

### Global Hotkeys (Windows Tray & Linux X11)
| Shortcut | Action |
| :--- | :--- |
| `PrintScreen` *(or `Ctrl+Alt+S`)* | Capture Region |
| `Ctrl + Shift + R` | Start / Stop Region Video Recording (MP4) |
| `Ctrl + Shift + O` | Capture Region → Offline OCR to clipboard |
| `Alt + PrintScreen` | Capture Active Window |
| `Ctrl + PrintScreen` | Capture Full Screen (all monitors) |
| `Shift + PrintScreen` | Capture Last Region |

### Editor Shortcuts
| Key | Tool / Action | Key | Tool / Action |
| :--- | :--- | :--- | :--- |
| `V` | **Select / Move / Resize** | `Del` / `Backspace` | Delete Selected Annotation |
| `A` / `L` | Arrow / Line (`Shift` = 45° snap) | `R` / `F` | Rectangle / Opaque Filled Box (`Shift` = square) |
| `E` | Ellipse (`Shift` = circle) | `H` / `P` | Multiply Highlighter / Freehand |
| `N` / `T` | TrueType Step Badge / Text Callout | `B` / `M` | Box Blur / Mosaic Pixelate |
| `K` | Undoable Crop | `G` / `O` | Beautify Frame / Local OCR |
| `Wheel` | Zoom In / Out | `Space+Drag` / `Middle-Drag` | Pan Zoomed Canvas |
| `Ctrl+O` / `Ctrl+V` | Open Image / Paste Image | `Ctrl+C` / `Ctrl+P` | Copy (`CF_DIB + PNG`) / Pin to Screen |
| `Ctrl+S` / `Ctrl+Shift+S` | Quick Save (collision-free) / Save As… | `Ctrl+Z` / `Ctrl+Y` | Undo / Redo |

---

## 🏗️ Architecture

```text
redshot/
├── core/                 # Pure, FFI-free Blood v0.0.30 (unit-tested)
│   ├── model.blood       # EditorDoc, selectable/resizable Annotations, Undo/Redo, AppConfig
│   ├── render.blood      # Pure-Blood RGBA8 compositor, O(W*H) blur, TrueType callouts, Beautify
│   ├── codec.blood       # Pure-Blood PNG/JPEG/BMP/PPM/CF_DIB codecs (`image` package)
│   ├── font_raster.blood # Pure-Blood TrueType font rasterizer & bounded glyph cache (`text.font`)
│   ├── editor_ui.blood   # DPI-aware Editor UI, zoom/pan, modal click-blocking, shortcut router
│   ├── updater.blood     # SemVer (incl. pre-release) & strict SHA256SUMS.txt parser/verifier
│   └── tests.blood       # Unit test suite (`blood test`)
├── native/               # Pure-Blood OS layer + minimal Win32/X11 C shims (zero Vulkan)
│   ├── native.blood      # Cross-platform Blood OS, Wayland, clipboard, dialogs & self-updater
│   └── c/
│       ├── rs_window.c   # Win32 window + persistent DIBSection blit + 256-slot event ring + DPI
│       ├── rs_capture.c  # Synchronous frozen-screen capture + DXGI HDR tone-mapping + 8x loupe
│       ├── rs_video.c    # Lazy-loaded DXGI + Media Foundation H.264 MP4 recorder + floating Stop HUD
│       ├── rs_ocr.c      # Offline Windows 11 Windows.Media.Ocr (dedicated MTA thread, multiline)
│       ├── rs_pin.c      # Floating always-on-top pinned windows (opacity + resize)
│       ├── rs_os.c       # Win32 tray daemon (TaskbarCreated recovery), hotkeys, dialogs, shutter WAV
│       └── linux/        # X11 window (XPutImage + ring buffer), X11 loupe/snap capture, PID signals
├── app/                  # Application orchestration & CLI
├── install.ps1           # Fail-closed SHA-256 Windows installer
├── install.sh            # Fail-closed SHA-256 Linux x86_64 installer
├── scoop/redshot.json    # Scoop manifest for Windows
└── scripts/              # Icon generator & PE release build script
```

---

## 🛠️ Build from Source

Requires **[Blood `v0.0.30+`](https://github.com/anomalyco/blood)** and MSVC/Windows SDK (on Windows) or GCC/Clang (on Linux):

```powershell
# Typecheck, run pure-Blood unit tests, and lint
blood check
blood test
blood lint core native app

# Build optimized standalone Windows GUI binary with embedded icon
.\scripts\build-release.ps1
```

---

## 📄 License

Licensed under the [MIT License](LICENSE).
