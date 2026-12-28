# Redshot

Native Windows screenshot capture & GPU-accelerated annotation editor written in **Blood** — a tiny, fast, zero-Electron, zero-.NET replacement for Greenshot.

## Features
- **Instant Multi-Monitor Region Capture (`PrintScreen` / `Ctrl+Alt+S`):**
  - Freezes all monitors immediately with PerMonitorV2 DPI awareness
  - Crimson crosshair guides + live dimension badge + **8× pixel magnifier loupe** with `#RRGGBB` readout (`C` copies hex color directly to clipboard!)
  - Smart **hover window snap** (single-click or press `Space` to capture any window under your cursor cleanly with DWM borderless bounds)
  - 1px arrow-key cursor nudge (`Shift+Arrow` for 10px)
- **Global Hotkeys:**
  - `PrintScreen` (or `Ctrl+Alt+S`) — Capture Region
  - `Alt+PrintScreen` — Capture Active Window (zero invisible Windows 11 border)
  - `Ctrl+PrintScreen` — Capture Full Screen (all monitors)
  - `Shift+PrintScreen` — Capture Last Region
- **Classic Greenshot Post-Capture Workflow:**
  - Choose **Ask (Popup Menu)**, **Open in Editor**, **Copy to Clipboard**, **Quick Save**, or **Copy + Quick Save**
  - Multi-format clipboard export (`CF_DIB` + `PNG`) so pasting works crisply in Discord, Chrome, Slack, T3 Code, Paint, and Office
- **Native D3D12 + DirectWrite Annotation Editor:**
  - 12 tools: **Arrow** (`A`), **Rectangle** (`R`), **Filled Box** (`F`), **Ellipse** (`E`), **Line** (`L`), **Highlighter** (`H`), **Freehand** (`P`), **Numbered Step Counter** (`N`), **Irreversible Gaussian Blur Censor** (`B`), **Irreversible Pixelate Censor** (`M`), **Text Callout** (`T`), and **Crop** (`K`)
  - Unlimited Undo/Redo (`Ctrl+Z` / `Ctrl+Y`), including undoable Crop
  - Native Windows WIC export (`PNG`, `JPG`, `BMP`) with zero external DLLs
  - System tray integration (`0%` CPU / `0%` GPU idle), multi-monitor window placement memory, and optional Windows autostart

## Build & Test

```powershell
blood check
blood test
blood lint
.\scripts\build-release.ps1
```
