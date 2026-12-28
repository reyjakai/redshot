# Redshot

Native Windows screenshot capture & **Vulkan 1.3** GPU annotation editor written in **Blood (`v0.0.26`)** — a tiny, ultra-low-RAM, zero-Electron, zero-.NET replacement for Greenshot.

## Why It's Better Than Greenshot
- **Pure-Win32 Lazy Tray Daemon (~6 MB Idle RAM, 2–3 Threads):** Zero GPU/Vulkan device loaded while sitting in the system tray! Spins up **Vulkan 1.3** (`VK_KHR_win32_surface` + `VK_KHR_swapchain`) lazily only when you open the Image Editor, and tears it down completely when closed back to tray.
- **Offline Local OCR (`Ctrl+Shift+O` / Popup Menu / `O` in Editor):** Built-in Windows 11 `Windows.Media.Ocr` neural text extraction — drag any region and copy text straight to clipboard with zero cloud calls and zero external DLLs.
- **Pin Screenshot to Screen (`Ctrl+P` / Popup Menu):** Float any capture as a borderless always-on-top reference window — drag anywhere, scroll mouse wheel to adjust opacity (`25%–100%`), `Ctrl+C` to copy, right-click or `Esc` to close.
- **One-Click Beautify (`G` in Editor):** Wraps any screenshot in a sleek obsidian-crimson gradient backdrop with anti-aliased rounded corners and soft drop shadow (undoable with `Ctrl+Z`).
- **Instant Multi-Monitor Region Capture (`PrintScreen` / `Ctrl+Alt+S`):**
  - Freezes all monitors immediately with PerMonitorV2 DPI awareness
  - Crimson crosshair guides + live dimension badge + **8× pixel magnifier loupe** with `#RRGGBB` hex copy (`C`)
  - Smart **hover window snap** (single-click or `Space` snaps cleanly to any window with DWM borderless bounds) + 1px arrow-key nudge
- **12-Tool Vulkan Annotation Editor:**
  - Arrow (`A`), Rect (`R`), Filled Box (`F`), Oval (`E`), Line (`L`), Multiply Highlighter (`H`), Freehand (`P`), Auto-Numbered Step Counter (`N`), **Irreversible Gaussian Blur (`B`)**, **Irreversible Pixelate Censor (`M`)**, Text Callout (`T`), Undoable Crop (`K`), plus Undo/Redo (`Ctrl+Z`/`Ctrl+Y`).
- **Multi-Format Export:** Universal `CF_DIB + PNG` clipboard (`Ctrl+C`) + native Windows WIC `PNG`/`JPG`/`BMP` (`Ctrl+S` / `Ctrl+Shift+S`).

## Build & Test

```powershell
blood check
blood test
blood lint core native app
.\scripts\build-release.ps1
```
