// rs_capture.c — Multi-monitor DPI-aware desktop capture, frozen-screen region
// selector overlay with crimson crosshairs + 8x pixel magnifier loupe + hover
// window snap + hex color copy, and classic Greenshot post-capture popup menu.

#include "rs_native.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif

typedef struct {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
    char     title[256];
} RsCaptureBuf;

void rs_init_dpi_awareness(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != NULL) {
        typedef BOOL (WINAPI *SetCtxFn)(DPI_AWARENESS_CONTEXT);
        SetCtxFn fn = (SetCtxFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn != NULL) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            return;
        }
    }
    SetProcessDPIAware();
}

static void wide_to_utf8_fixed(const wchar_t *src, char *dst, size_t cap) {
    if (dst == NULL || cap == 0) return;
    dst[0] = '\0';
    if (src == NULL || src[0] == L'\0') return;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL);
    if (n <= 0) dst[0] = '\0';
    dst[cap - 1] = '\0';
}

// Captures virtual desktop rect (vx, vy, vw, vh) into a top-down 32-bit BGRA DIB section.
static HBITMAP capture_screen_dib(int vx, int vy, int vw, int vh, int include_cursor, uint8_t **out_bgra) {
    if (vw <= 0 || vh <= 0 || out_bgra == NULL) return NULL;
    *out_bgra = NULL;

    HDC scr = GetDC(NULL);
    if (scr == NULL) return NULL;
    HDC mem = CreateCompatibleDC(scr);
    if (mem == NULL) {
        ReleaseDC(NULL, scr);
        return NULL;
    }

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = vw;
    bmi.bmiHeader.biHeight = -vh; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (dib == NULL || bits == NULL) {
        DeleteDC(mem);
        ReleaseDC(NULL, scr);
        return NULL;
    }

    HGDIOBJ old = SelectObject(mem, dib);
    BitBlt(mem, 0, 0, vw, vh, scr, vx, vy, SRCCOPY | CAPTUREBLT);

    if (include_cursor) {
        CURSORINFO ci;
        ZeroMemory(&ci, sizeof(ci));
        ci.cbSize = sizeof(ci);
        if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor != NULL) {
            ICONINFO ii;
            ZeroMemory(&ii, sizeof(ii));
            int hx = 0, hy = 0;
            if (GetIconInfo(ci.hCursor, &ii)) {
                hx = (int)ii.xHotspot;
                hy = (int)ii.yHotspot;
                if (ii.hbmMask) DeleteObject(ii.hbmMask);
                if (ii.hbmColor) DeleteObject(ii.hbmColor);
            }
            DrawIconEx(mem, ci.ptScreenPos.x - vx - hx, ci.ptScreenPos.y - vy - hy,
                       ci.hCursor, 0, 0, 0, NULL, DI_NORMAL | DI_COMPAT);
        }
    }

    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);
    *out_bgra = (uint8_t *)bits;
    return dib;
}

static uint64_t make_capture_from_bgra_crop(const uint8_t *bgra, int full_w, int full_h,
                                            int rx, int ry, int rw, int rh, const char *title) {
    if (bgra == NULL || full_w <= 0 || full_h <= 0) return 0;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx + rw > full_w) rw = full_w - rx;
    if (ry + rh > full_h) rh = full_h - ry;
    if (rw <= 0 || rh <= 0) return 0;

    size_t npx = (size_t)rw * (size_t)rh;
    uint8_t *rgba = (uint8_t *)malloc(npx * 4);
    if (rgba == NULL) return 0;

    for (int y = 0; y < rh; y++) {
        const uint8_t *src = bgra + ((size_t)(ry + y) * (size_t)full_w + (size_t)rx) * 4;
        uint8_t *dst = rgba + ((size_t)y * (size_t)rw) * 4;
        for (int x = 0; x < rw; x++) {
            dst[x * 4 + 0] = src[x * 4 + 2]; // R
            dst[x * 4 + 1] = src[x * 4 + 1]; // G
            dst[x * 4 + 2] = src[x * 4 + 0]; // B
            dst[x * 4 + 3] = 255;            // opaque A
        }
    }

    RsCaptureBuf *cap = (RsCaptureBuf *)calloc(1, sizeof(RsCaptureBuf));
    if (cap == NULL) {
        free(rgba);
        return 0;
    }
    cap->w = (uint32_t)rw;
    cap->h = (uint32_t)rh;
    cap->rgba = rgba;
    if (title != NULL) {
        strncpy(cap->title, title, sizeof(cap->title) - 1);
    }
    return (uint64_t)(uintptr_t)cap;
}

// ============================================================================
// Top-level window finder (for smart hover-snap inside region overlay)
// ============================================================================
typedef struct {
    HWND skip_hwnd;
    int  px;
    int  py;
    int  found;
    RECT rc;
    char title[256];
} HoverSearch;

static BOOL CALLBACK enum_hover_cb(HWND hwnd, LPARAM lp) {
    HoverSearch *hs = (HoverSearch *)lp;
    if (hwnd == hs->skip_hwnd) return TRUE;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;

    int cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    RECT r;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(hwnd, &r)) return TRUE;
    }
    if (r.right - r.left < 24 || r.bottom - r.top < 24) return TRUE;

    if (hs->px >= r.left && hs->px < r.right && hs->py >= r.top && hs->py < r.bottom) {
        wchar_t cls[64];
        cls[0] = L'\0';
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) {
            return TRUE;
        }
        hs->found = 1;
        hs->rc = r;
        wchar_t wt[256];
        wt[0] = L'\0';
        GetWindowTextW(hwnd, wt, 256);
        wide_to_utf8_fixed(wt, hs->title, sizeof(hs->title));
        return FALSE; // stop at topmost hit
    }
    return TRUE;
}

// ============================================================================
// Frozen-Screen Interactive Multi-Monitor Region Selector Overlay
// ============================================================================
typedef struct {
    int      vx, vy, vw, vh;
    HBITMAP  bmp_bright;
    uint8_t *bits_bright;
    HBITMAP  bmp_dim;
    uint8_t *bits_dim;
    HBITMAP  bmp_back;
    HDC      dc_bright;
    HDC      dc_dim;
    HDC      dc_back;
    HFONT    font_ui;
    HFONT    font_mono;

    int      mouse_x; // local to overlay (0..vw-1)
    int      mouse_y;
    int      dragging;
    int      start_x;
    int      start_y;
    int      has_hover;
    RECT     hover_rc; // local coords
    char     hover_title[256];

    int      done;
    int      confirmed;
    RECT     result_rc; // local coords
    char     result_title[256];
} OverlayState;

static void update_hover_window(HWND hwnd, OverlayState *st) {
    HoverSearch hs;
    ZeroMemory(&hs, sizeof(hs));
    hs.skip_hwnd = hwnd;
    hs.px = st->vx + st->mouse_x;
    hs.py = st->vy + st->mouse_y;
    EnumWindows(enum_hover_cb, (LPARAM)&hs);
    st->has_hover = hs.found;
    if (hs.found) {
        st->hover_rc.left = hs.rc.left - st->vx;
        st->hover_rc.top = hs.rc.top - st->vy;
        st->hover_rc.right = hs.rc.right - st->vx;
        st->hover_rc.bottom = hs.rc.bottom - st->vy;
        strncpy(st->hover_title, hs.title, sizeof(st->hover_title) - 1);
    }
}

static void draw_round_pill(HDC dc, int x, int y, int w, int h, COLORREF bg, COLORREF border) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, 8, 8);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

static void paint_overlay(HWND hwnd, OverlayState *st) {
    HDC dc = st->dc_back;

    // 1. Dimmed full frozen desktop
    BitBlt(dc, 0, 0, st->vw, st->vh, st->dc_dim, 0, 0, SRCCOPY);

    // 2. Highlighted selection or hover-snapped window
    RECT sel = {0, 0, 0, 0};
    int has_sel = 0;
    if (st->dragging) {
        sel.left   = (st->start_x < st->mouse_x) ? st->start_x : st->mouse_x;
        sel.right  = (st->start_x > st->mouse_x) ? st->start_x : st->mouse_x;
        sel.top    = (st->start_y < st->mouse_y) ? st->start_y : st->mouse_y;
        sel.bottom = (st->start_y > st->mouse_y) ? st->start_y : st->mouse_y;
        if (sel.right - sel.left >= 2 && sel.bottom - sel.top >= 2) {
            has_sel = 1;
        }
    } else if (st->has_hover) {
        sel = st->hover_rc;
        if (sel.left < 0) sel.left = 0;
        if (sel.top < 0) sel.top = 0;
        if (sel.right > st->vw) sel.right = st->vw;
        if (sel.bottom > st->vh) sel.bottom = st->vh;
        if (sel.right - sel.left >= 4 && sel.bottom - sel.top >= 4) {
            has_sel = 1;
        }
    }

    if (has_sel) {
        int sw = sel.right - sel.left;
        int sh = sel.bottom - sel.top;
        BitBlt(dc, sel.left, sel.top, sw, sh, st->dc_bright, sel.left, sel.top, SRCCOPY);

        // Crisp crimson selection border
        COLORREF border_col = st->dragging ? RGB(255, 24, 64) : RGB(255, 90, 115);
        HPEN pen = CreatePen(PS_SOLID, st->dragging ? 2 : 2, border_col);
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, sel.left, sel.top, sel.right, sel.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(pen);

        // Dimension badge above or inside top-left of selection
        wchar_t dim_txt[96];
        if (st->dragging) {
            swprintf(dim_txt, 96, L"%d x %d", sw, sh);
        } else {
            swprintf(dim_txt, 96, L"Window %d x %d  (Click or Space)", sw, sh);
        }
        HGDIOBJ of = SelectObject(dc, st->font_mono);
        SIZE tsz;
        GetTextExtentPoint32W(dc, dim_txt, (int)wcslen(dim_txt), &tsz);
        int pw = tsz.cx + 18;
        int ph = tsz.cy + 10;
        int px = sel.left;
        int py = sel.top - ph - 8;
        if (py < 8) py = sel.top + 8;
        if (px + pw > st->vw - 8) px = st->vw - pw - 8;
        if (px < 8) px = 8;

        draw_round_pill(dc, px, py, pw, ph, RGB(14, 14, 20), RGB(255, 24, 64));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(248, 248, 252));
        TextOutW(dc, px + 9, py + 5, dim_txt, (int)wcslen(dim_txt));
        SelectObject(dc, of);
    }

    // 3. Full-span thin crimson crosshair guides through cursor
    HPEN cpen = CreatePen(PS_SOLID, 1, RGB(230, 32, 68));
    HGDIOBJ ocp = SelectObject(dc, cpen);
    MoveToEx(dc, 0, st->mouse_y, NULL);
    LineTo(dc, st->vw, st->mouse_y);
    MoveToEx(dc, st->mouse_x, 0, NULL);
    LineTo(dc, st->mouse_x, st->vh);
    SelectObject(dc, ocp);
    DeleteObject(cpen);

    // 4. 8x Pixel Magnifier Loupe + RGB/HEX Color Readout (classic Greenshot precision!)
    const int zoom = 8;
    const int sample_n = 17; // odd -> exact center pixel
    const int loupe_sz = sample_n * zoom; // 136x136
    const int info_h = 44;
    const int box_w = loupe_sz + 8;
    const int box_h = loupe_sz + info_h + 8;

    int lx = st->mouse_x + 24;
    int ly = st->mouse_y + 24;
    // Keep loupe inside the current monitor bounds!
    POINT cur_scr = { st->vx + st->mouse_x, st->vy + st->mouse_y };
    HMONITOR hmon = MonitorFromPoint(cur_scr, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    int mon_r = st->vw, mon_b = st->vh, mon_l = 0, mon_t = 0;
    if (GetMonitorInfoW(hmon, &mi)) {
        mon_l = mi.rcMonitor.left - st->vx;
        mon_t = mi.rcMonitor.top - st->vy;
        mon_r = mi.rcMonitor.right - st->vx;
        mon_b = mi.rcMonitor.bottom - st->vy;
    }
    if (lx + box_w > mon_r - 10) lx = st->mouse_x - box_w - 24;
    if (ly + box_h > mon_b - 10) ly = st->mouse_y - box_h - 24;
    if (lx < mon_l + 6) lx = mon_l + 6;
    if (ly < mon_t + 6) ly = mon_t + 6;

    draw_round_pill(dc, lx, ly, box_w, box_h, RGB(12, 12, 18), RGB(255, 24, 64));

    int sx0 = st->mouse_x - sample_n / 2;
    int sy0 = st->mouse_y - sample_n / 2;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchBlt(dc, lx + 4, ly + 4, loupe_sz, loupe_sz,
               st->dc_bright, sx0, sy0, sample_n, sample_n, SRCCOPY);

    // Center pixel reticle inside loupe
    int cx = lx + 4 + (sample_n / 2) * zoom;
    int cy = ly + 4 + (sample_n / 2) * zoom;
    HPEN rpen = CreatePen(PS_SOLID, 2, RGB(255, 24, 64));
    HGDIOBJ orp = SelectObject(dc, rpen);
    HGDIOBJ orb = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, cx - 1, cy - 1, cx + zoom + 1, cy + zoom + 1);
    SelectObject(dc, orb);
    SelectObject(dc, orp);
    DeleteObject(rpen);

    // Sample center pixel color
    uint8_t pr = 0, pg = 0, pb = 0;
    if (st->mouse_x >= 0 && st->mouse_x < st->vw && st->mouse_y >= 0 && st->mouse_y < st->vh) {
        const uint8_t *p = st->bits_bright + ((size_t)st->mouse_y * (size_t)st->vw + (size_t)st->mouse_x) * 4;
        pb = p[0]; pg = p[1]; pr = p[2];
    }

    // Color swatch + coords + HEX
    HBRUSH swb = CreateSolidBrush(RGB(pr, pg, pb));
    RECT swr = { lx + 8, ly + loupe_sz + 10, lx + 26, ly + loupe_sz + 28 };
    FillRect(dc, &swr, swb);
    DeleteObject(swb);

    HGDIOBJ of2 = SelectObject(dc, st->font_mono);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(242, 242, 248));
    wchar_t hex_line[64];
    swprintf(hex_line, 64, L"#%02X%02X%02X", pr, pg, pb);
    TextOutW(dc, lx + 32, ly + loupe_sz + 10, hex_line, (int)wcslen(hex_line));

    SetTextColor(dc, RGB(150, 150, 168));
    wchar_t xy_line[64];
    swprintf(xy_line, 64, L"%d,%d  [C] Hex  [Esc]", st->vx + st->mouse_x, st->vy + st->mouse_y);
    TextOutW(dc, lx + 8, ly + loupe_sz + 28, xy_line, (int)wcslen(xy_line));
    SelectObject(dc, of2);

    // Blit backbuffer to screen
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(hwnd, &ps);
    BitBlt(wdc, 0, 0, st->vw, st->vh, dc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayState *st = (OverlayState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(NULL, IDC_CROSS));
        return TRUE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        if (st != NULL) {
            paint_overlay(hwnd, st);
            return 0;
        }
        break;

    case WM_MOUSEMOVE:
        if (st != NULL) {
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            if (!st->dragging) {
                update_hover_window(hwnd, st);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (st != NULL) {
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            st->start_x = st->mouse_x;
            st->start_y = st->mouse_y;
            st->dragging = 1;
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (st != NULL && st->dragging) {
            ReleaseCapture();
            st->dragging = 0;
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            int dx = abs(st->mouse_x - st->start_x);
            int dy = abs(st->mouse_y - st->start_y);
            if (dx >= 4 && dy >= 4) {
                st->result_rc.left   = (st->start_x < st->mouse_x) ? st->start_x : st->mouse_x;
                st->result_rc.right  = (st->start_x > st->mouse_x) ? st->start_x : st->mouse_x;
                st->result_rc.top    = (st->start_y < st->mouse_y) ? st->start_y : st->mouse_y;
                st->result_rc.bottom = (st->start_y > st->mouse_y) ? st->start_y : st->mouse_y;
                st->result_title[0] = '\0';
                st->confirmed = 1;
                st->done = 1;
            } else if (st->has_hover) {
                // Single-click snaps to the hovered window!
                st->result_rc = st->hover_rc;
                strncpy(st->result_title, st->hover_title, sizeof(st->result_title) - 1);
                st->confirmed = 1;
                st->done = 1;
            }
            if (st->done) PostQuitMessage(0);
        }
        return 0;

    case WM_RBUTTONDOWN:
        if (st != NULL) {
            st->confirmed = 0;
            st->done = 1;
            PostQuitMessage(0);
        }
        return 0;

    case WM_KEYDOWN:
        if (st != NULL) {
            if (wp == VK_ESCAPE) {
                st->confirmed = 0;
                st->done = 1;
                PostQuitMessage(0);
            } else if (wp == VK_SPACE && st->has_hover && !st->dragging) {
                st->result_rc = st->hover_rc;
                strncpy(st->result_title, st->hover_title, sizeof(st->result_title) - 1);
                st->confirmed = 1;
                st->done = 1;
                PostQuitMessage(0);
            } else if (wp == 'C' || wp == 'c') {
                // Eyedropper: copy #RRGGBB under cursor to clipboard and exit
                if (st->mouse_x >= 0 && st->mouse_x < st->vw && st->mouse_y >= 0 && st->mouse_y < st->vh) {
                    const uint8_t *p = st->bits_bright + ((size_t)st->mouse_y * (size_t)st->vw + (size_t)st->mouse_x) * 4;
                    char hex[16];
                    snprintf(hex, sizeof(hex), "#%02X%02X%02X", p[2], p[1], p[0]);
                    rs_clipboard_set_text((const uint8_t *)hex, strlen(hex));
                }
                st->confirmed = 0;
                st->done = 1;
                PostQuitMessage(0);
            } else if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN) {
                POINT pt;
                if (GetCursorPos(&pt)) {
                    int step = (GetKeyState(VK_SHIFT) & 0x8000) ? 10 : 1;
                    if (wp == VK_LEFT)  pt.x -= step;
                    if (wp == VK_RIGHT) pt.x += step;
                    if (wp == VK_UP)    pt.y -= step;
                    if (wp == VK_DOWN)  pt.y += step;
                    SetCursorPos(pt.x, pt.y);
                }
            }
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint64_t rs_capture_region_interactive(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return 0;

    OverlayState st;
    ZeroMemory(&st, sizeof(st));
    st.vx = vx; st.vy = vy; st.vw = vw; st.vh = vh;

    st.bmp_bright = capture_screen_dib(vx, vy, vw, vh, include_cursor, &st.bits_bright);
    if (st.bmp_bright == NULL) return 0;

    // Create dimmed copy (48% brightness) for instant region framing
    HDC scr = GetDC(NULL);
    st.dc_bright = CreateCompatibleDC(scr);
    st.dc_dim = CreateCompatibleDC(scr);
    st.dc_back = CreateCompatibleDC(scr);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = vw;
    bmi.bmiHeader.biHeight = -vh;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *dim_bits = NULL;
    st.bmp_dim = CreateDIBSection(st.dc_dim, &bmi, DIB_RGB_COLORS, &dim_bits, NULL, 0);
    st.bits_dim = (uint8_t *)dim_bits;
    st.bmp_back = CreateCompatibleBitmap(scr, vw, vh);
    ReleaseDC(NULL, scr);

    if (st.bmp_dim == NULL || st.bmp_back == NULL) {
        if (st.bmp_dim) DeleteObject(st.bmp_dim);
        if (st.bmp_back) DeleteObject(st.bmp_back);
        if (st.dc_bright) DeleteDC(st.dc_bright);
        if (st.dc_dim) DeleteDC(st.dc_dim);
        if (st.dc_back) DeleteDC(st.dc_back);
        DeleteObject(st.bmp_bright);
        return 0;
    }

    size_t total_bytes = (size_t)vw * (size_t)vh * 4;
    for (size_t i = 0; i < total_bytes; i += 4) {
        st.bits_dim[i + 0] = (uint8_t)((st.bits_bright[i + 0] * 118u) >> 8);
        st.bits_dim[i + 1] = (uint8_t)((st.bits_bright[i + 1] * 118u) >> 8);
        st.bits_dim[i + 2] = (uint8_t)((st.bits_bright[i + 2] * 118u) >> 8);
        st.bits_dim[i + 3] = 255;
    }

    HGDIOBJ ob1 = SelectObject(st.dc_bright, st.bmp_bright);
    HGDIOBJ ob2 = SelectObject(st.dc_dim, st.bmp_dim);
    HGDIOBJ ob3 = SelectObject(st.dc_back, st.bmp_back);

    st.font_mono = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    static const wchar_t *kClass = L"RedshotRegionOverlayClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_CROSS);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    POINT cur_pt;
    GetCursorPos(&cur_pt);
    st.mouse_x = cur_pt.x - vx;
    st.mouse_y = cur_pt.y - vy;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kClass, L"Redshot Capture",
        WS_POPUP,
        vx, vy, vw, vh,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );

    uint64_t handle = 0;
    if (hwnd != NULL) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&st);
        update_hover_window(hwnd, &st);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);

        MSG msg;
        while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        DestroyWindow(hwnd);
    }

    if (st.confirmed) {
        int rx = st.result_rc.left;
        int ry = st.result_rc.top;
        int rw = st.result_rc.right - st.result_rc.left;
        int rh = st.result_rc.bottom - st.result_rc.top;
        handle = make_capture_from_bgra_crop(st.bits_bright, vw, vh, rx, ry, rw, rh, st.result_title);
        if (handle != 0 && out_rect != NULL && out_rect_len >= 4) {
            out_rect[0] = vx + rx;
            out_rect[1] = vy + ry;
            out_rect[2] = rw;
            out_rect[3] = rh;
        }
    }

    if (st.font_mono) DeleteObject(st.font_mono);
    SelectObject(st.dc_bright, ob1);
    SelectObject(st.dc_dim, ob2);
    SelectObject(st.dc_back, ob3);
    DeleteDC(st.dc_bright);
    DeleteDC(st.dc_dim);
    DeleteDC(st.dc_back);
    DeleteObject(st.bmp_bright);
    DeleteObject(st.bmp_dim);
    DeleteObject(st.bmp_back);

    return handle;
}

uint64_t rs_capture_active_window(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    HWND fg = GetForegroundWindow();
    if (fg == NULL) {
        return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
    }
    RECT r;
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(fg, &r)) {
            return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
        }
    }
    int rw = r.right - r.left;
    int rh = r.bottom - r.top;
    if (rw <= 4 || rh <= 4) {
        return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
    }

    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(r.left, r.top, rw, rh, include_cursor, &bgra);
    if (dib == NULL) return 0;

    wchar_t wt[256];
    wt[0] = L'\0';
    GetWindowTextW(fg, wt, 256);
    char title[256];
    wide_to_utf8_fixed(wt, title, sizeof(title));

    uint64_t h = make_capture_from_bgra_crop(bgra, rw, rh, 0, 0, rw, rh, title);
    DeleteObject(dib);
    if (h != 0 && out_rect != NULL && out_rect_len >= 4) {
        out_rect[0] = r.left;
        out_rect[1] = r.top;
        out_rect[2] = rw;
        out_rect[3] = rh;
    }
    return h;
}

uint64_t rs_capture_fullscreen(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return 0;

    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(vx, vy, vw, vh, include_cursor, &bgra);
    if (dib == NULL) return 0;

    uint64_t h = make_capture_from_bgra_crop(bgra, vw, vh, 0, 0, vw, vh, "Desktop");
    DeleteObject(dib);
    if (h != 0 && out_rect != NULL && out_rect_len >= 4) {
        out_rect[0] = vx;
        out_rect[1] = vy;
        out_rect[2] = vw;
        out_rect[3] = vh;
    }
    return h;
}

uint64_t rs_capture_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t include_cursor) {
    if (w <= 0 || h <= 0) return 0;
    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(x, y, w, h, include_cursor, &bgra);
    if (dib == NULL) return 0;
    uint64_t cap = make_capture_from_bgra_crop(bgra, w, h, 0, 0, w, h, "Region");
    DeleteObject(dib);
    return cap;
}

int32_t rs_cap_get_dims(uint64_t handle, uint32_t *out_wh, size_t out_wh_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || out_wh == NULL || out_wh_len < 2) return 0;
    out_wh[0] = cap->w;
    out_wh[1] = cap->h;
    return 1;
}

int32_t rs_cap_get_title(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || out_buf == NULL || out_len == 0) return 0;
    size_t n = strlen(cap->title);
    if (n > out_len) n = out_len;
    memcpy(out_buf, cap->title, n);
    return (int32_t)n;
}

uint64_t rs_cap_copy_rgba(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || cap->rgba == NULL || out_buf == NULL) return 0;
    size_t total = (size_t)cap->w * (size_t)cap->h * 4;
    if (out_len < total) return 0;
    memcpy(out_buf, cap->rgba, total);
    return (uint64_t)total;
}

void rs_cap_free(uint64_t handle) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL) return;
    if (cap->rgba != NULL) free(cap->rgba);
    free(cap);
}

// ============================================================================
// Classic Greenshot Post-Capture Destination Popup Menu
// ============================================================================
int32_t rs_show_post_capture_menu(int32_t width, int32_t height) {
    static const wchar_t *kMenuCls = L"RedshotPopupHostClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = kMenuCls;
    RegisterClassExW(&wc);

    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kMenuCls, L"",
                                WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (host == NULL) return RS_DEST_EDITOR;

    HMENU menu = CreatePopupMenu();
    wchar_t hdr[64];
    swprintf(hdr, 64, L"Redshot (%d x %d)", width, height);
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, hdr);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, RS_DEST_CLIPBOARD,        L"&Copy to Clipboard");
    AppendMenuW(menu, MF_STRING, RS_DEST_EDITOR,           L"Open in &Vulkan Editor");
    AppendMenuW(menu, MF_STRING, RS_DEST_OCR_CLIPBOARD,    L"Copy &Text (Local OCR)");
    AppendMenuW(menu, MF_STRING, RS_DEST_PIN_TO_SCREEN,    L"&Pin to Screen (Float)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, RS_DEST_QUICKSAVE,        L"&Quick Save (Pictures\\Redshot)");
    AppendMenuW(menu, MF_STRING, RS_DEST_COPY_AND_SAVE,    L"Copy + Quick Save (&B)");
    AppendMenuW(menu, MF_STRING, RS_DEST_SAVE_AS,          L"&Save As...");
    AppendMenuW(menu, MF_STRING, RS_DEST_SAVE_OPEN_FOLDER, L"Save && Open &Folder");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(host);
    BOOL cmd = TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                pt.x, pt.y, host, NULL);
    PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);
    DestroyWindow(host);
    return (int32_t)cmd;
}
