// rs_editor.c — Lazy Native Vulkan 1.3 Annotation Editor Window (Obsidian & Crimson UI)
// Created ONLY when the user opens the Editor; destroyed completely (including VkDevice
// and vulkan-1.dll) when closed back to tray so idle tray RAM stays ~5-8 MB!

#include "rs_native.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#define WM_RS_WAKE_EDITOR (WM_APP + 201)

// External Vulkan presenter (rs_vulkan.c)
typedef struct RsVkCtx RsVkCtx;
extern RsVkCtx    *rs_vk_create(HWND hwnd, uint32_t w, uint32_t h);
extern void        rs_vk_destroy(RsVkCtx *c);
extern const char *rs_vk_gpu_name(const RsVkCtx *c);
extern int         rs_vk_present_bgra(RsVkCtx *c, const uint8_t *bgra, uint32_t w, uint32_t h);
extern HICON       rs_os_get_app_icon(int big);

#define MAX_HIT_BTNS     96
#define MAX_FREEHAND_PTS 1024

typedef struct {
    RECT    rc;
    int32_t ev;
    int32_t arg0;
    int32_t arg1;
} HitBtn;

typedef struct {
    HWND     hwnd;
    RsVkCtx *vk;
    int      win_w;
    int      win_h;
    int      hidden_smoke;

    // Backbuffer DIB (top-down 32-bit BGRA) presented via Vulkan 1.3!
    HDC      dc_fb;
    HBITMAP  bmp_fb;
    uint8_t *bits_fb;
    int      fb_w;
    int      fb_h;

    // Composited screenshot DIB from Blood
    HDC      dc_img;
    HBITMAP  bmp_img;
    uint8_t *bits_img;
    uint32_t img_w;
    uint32_t img_h;
    uint32_t img_ver;

    // Pre-scaled canvas cache (HALFTONE StretchBlt runs ONLY on image/zoom/size change!)
    HDC      dc_scaled;
    HBITMAP  bmp_scaled;
    int      scaled_w;
    int      scaled_h;
    uint32_t scaled_ver;

    RECT     img_disp_rc;
    float    img_scale;
    int      dirty;
    int      in_size_move;
    int      scaled_hq;

    // Fonts
    HFONT    f_brand;
    HFONT    f_bold;
    HFONT    f_ui;
    HFONT    f_small;
    HFONT    f_mono;
    HFONT    f_title;

    // Synced UI state from Blood
    int32_t  tool_id;
    uint32_t color_rgba;
    int32_t  stroke_w;
    int32_t  censor_str;
    int32_t  can_undo;
    int32_t  can_redo;
    int32_t  has_anns;
    int32_t  zoom_fit;
    int32_t  zoom_pct;
    int32_t  post_act;
    int32_t  fmt_id;
    int32_t  inc_cur;
    int32_t  play_snd;
    int32_t  autostart;
    int32_t  prtscn_ok;
    int      show_settings;
    char     status_txt[256];
    char     text_draft[128];
    int      editing_text;

    // Hit-tested buttons built each paint
    HitBtn   btns[MAX_HIT_BTNS];
    int      btn_n;
    int      hover_idx;

    // Interactive canvas drag state
    int      dragging;
    int32_t  drag_x0, drag_y0, drag_x1, drag_y1;
    int32_t  fh_xy[MAX_FREEHAND_PTS * 2];
    int      fh_n;

    // Pending event to return to Blood
    int32_t  pending_ev;
    int32_t  ev_args[6];
} EdState;

static EdState g_ed;

static const uint32_t kPalette[10] = {
    0xFF1840FFu, 0xEF4444FFu, 0xF97316FFu, 0xFACC15FFu, 0x22C55EFFu,
    0x06B6D4FFu, 0x3B82F6FFu, 0xA855F7FFu, 0xF8FAFCFFu, 0x0F0F14FFu,
};

static COLORREF rgba_u32_to_cr(uint32_t c) {
    return RGB((c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF);
}

static void emit_ev(int32_t ev, int32_t a0, int32_t a1, int32_t a2, int32_t a3) {
    g_ed.pending_ev = ev;
    g_ed.ev_args[0] = a0;
    g_ed.ev_args[1] = a1;
    g_ed.ev_args[2] = a2;
    g_ed.ev_args[3] = a3;
}

void rs_editor_wake_from_tray(void) {
    if (g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) {
        PostMessageW(g_ed.hwnd, WM_RS_WAKE_EDITOR, 0, 0);
    }
}

static void ensure_fb(int w, int h) {
    if (w < 64) w = 64;
    if (h < 64) h = 64;
    if (g_ed.bmp_fb != NULL && g_ed.fb_w == w && g_ed.fb_h == h) return;

    if (g_ed.dc_fb) { DeleteDC(g_ed.dc_fb); g_ed.dc_fb = NULL; }
    if (g_ed.bmp_fb) { DeleteObject(g_ed.bmp_fb); g_ed.bmp_fb = NULL; }
    g_ed.bits_fb = NULL;

    HDC scr = GetDC(NULL);
    g_ed.dc_fb = CreateCompatibleDC(scr);
    ReleaseDC(NULL, scr);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    g_ed.bmp_fb = CreateDIBSection(g_ed.dc_fb, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (g_ed.bmp_fb && bits) {
        SelectObject(g_ed.dc_fb, g_ed.bmp_fb);
        g_ed.bits_fb = (uint8_t *)bits;
        g_ed.fb_w = w;
        g_ed.fb_h = h;
    }
}

static void fill_rect_col(HDC dc, int x, int y, int w, int h, COLORREF col) {
    RECT r = { x, y, x + w, y + h };
    SetDCBrushColor(dc, col);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

static void draw_round_box(HDC dc, int x, int y, int w, int h, int rad, COLORREF bg, COLORREF border, int bw) {
    SetDCBrushColor(dc, bg);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HPEN pen = NULL;
    HGDIOBJ op = NULL;
    if (bw <= 1) {
        SetDCPenColor(dc, bw > 0 ? border : bg);
        op = SelectObject(dc, GetStockObject(DC_PEN));
    } else {
        pen = CreatePen(PS_SOLID, bw, border);
        op = SelectObject(dc, pen);
    }
    RoundRect(dc, x, y, x + w, y + h, rad, rad);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    if (pen != NULL) DeleteObject(pen);
}

static void ensure_scaled_cache(int dw, int dh) {
    if (dw <= 0 || dh <= 0 || g_ed.dc_img == NULL || g_ed.img_w == 0 || g_ed.img_h == 0) return;
    int want_hq = g_ed.in_size_move ? 0 : 1;
    if (g_ed.bmp_scaled != NULL && g_ed.scaled_w == dw && g_ed.scaled_h == dh &&
        g_ed.scaled_ver == g_ed.img_ver && g_ed.scaled_hq >= want_hq) {
        return;
    }
    if (g_ed.bmp_scaled == NULL || g_ed.scaled_w != dw || g_ed.scaled_h != dh) {
        if (g_ed.dc_scaled) { DeleteDC(g_ed.dc_scaled); g_ed.dc_scaled = NULL; }
        if (g_ed.bmp_scaled) { DeleteObject(g_ed.bmp_scaled); g_ed.bmp_scaled = NULL; }
        HDC scr = GetDC(NULL);
        g_ed.dc_scaled = CreateCompatibleDC(scr);
        ReleaseDC(NULL, scr);
        BITMAPINFO bmi;
        ZeroMemory(&bmi, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = dw;
        bmi.bmiHeader.biHeight = -dh;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void *bits = NULL;
        g_ed.bmp_scaled = CreateDIBSection(g_ed.dc_scaled, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (g_ed.bmp_scaled != NULL) {
            SelectObject(g_ed.dc_scaled, g_ed.bmp_scaled);
        }
    }
    if (g_ed.dc_scaled != NULL && g_ed.bmp_scaled != NULL) {
        if (dw == (int)g_ed.img_w && dh == (int)g_ed.img_h) {
            BitBlt(g_ed.dc_scaled, 0, 0, dw, dh, g_ed.dc_img, 0, 0, SRCCOPY);
        } else if (want_hq) {
            SetStretchBltMode(g_ed.dc_scaled, HALFTONE);
            SetBrushOrgEx(g_ed.dc_scaled, 0, 0, NULL);
            StretchBlt(g_ed.dc_scaled, 0, 0, dw, dh, g_ed.dc_img, 0, 0, (int)g_ed.img_w, (int)g_ed.img_h, SRCCOPY);
        } else {
            SetStretchBltMode(g_ed.dc_scaled, COLORONCOLOR);
            StretchBlt(g_ed.dc_scaled, 0, 0, dw, dh, g_ed.dc_img, 0, 0, (int)g_ed.img_w, (int)g_ed.img_h, SRCCOPY);
        }
        g_ed.scaled_w = dw;
        g_ed.scaled_h = dh;
        g_ed.scaled_ver = g_ed.img_ver;
        g_ed.scaled_hq = want_hq;
    }
}

static void request_repaint(void) {
    g_ed.dirty = 1;
    if (g_ed.hwnd != NULL) {
        InvalidateRect(g_ed.hwnd, NULL, FALSE);
    }
}

static void draw_text_utf8(HDC dc, HFONT font, const char *utf8, RECT *rc, COLORREF col, UINT fmt) {
    wchar_t wbuf[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8 ? utf8 : "", -1, wbuf, 256);
    if (n <= 1) return;
    HGDIOBJ of = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, wbuf, n - 1, rc, fmt | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}

static int add_btn(int x, int y, int w, int h, int32_t ev, int32_t a0, int32_t a1) {
    if (g_ed.btn_n >= MAX_HIT_BTNS) return -1;
    int idx = g_ed.btn_n++;
    g_ed.btns[idx].rc.left = x;
    g_ed.btns[idx].rc.top = y;
    g_ed.btns[idx].rc.right = x + w;
    g_ed.btns[idx].rc.bottom = y + h;
    g_ed.btns[idx].ev = ev;
    g_ed.btns[idx].arg0 = a0;
    g_ed.btns[idx].arg1 = a1;
    return idx;
}

static void draw_pill_btn(HDC dc, int x, int y, int w, int h, const char *label,
                          int active, int primary, int32_t ev, int32_t a0, int32_t a1) {
    int idx = add_btn(x, y, w, h, ev, a0, a1);
    int hov = (idx == g_ed.hover_idx);
    COLORREF bg = primary ? (hov ? RGB(255, 48, 82) : RGB(245, 22, 58))
                : active  ? RGB(54, 14, 24)
                : hov     ? RGB(40, 40, 52)
                :           RGB(26, 26, 35);
    COLORREF bd = (primary || active) ? RGB(245, 22, 58) : RGB(44, 44, 58);
    COLORREF fg = (primary || active || hov) ? RGB(248, 248, 252) : RGB(180, 180, 198);
    draw_round_box(dc, x, y, w, h, 8, bg, bd, 1);
    RECT tr = { x, y, x + w, y + h };
    draw_text_utf8(dc, (primary || active) ? g_ed.f_bold : g_ed.f_ui, label, &tr, fg, DT_CENTER | DT_VCENTER);
}

static void paint_and_present(void) {
    if (g_ed.hwnd == NULL) return;
    RECT cr;
    GetClientRect(g_ed.hwnd, &cr);
    int W = cr.right - cr.left;
    int H = cr.bottom - cr.top;
    if (W < 64 || H < 64) return;
    g_ed.win_w = W;
    g_ed.win_h = H;
    ensure_fb(W, H);
    if (g_ed.dc_fb == NULL || g_ed.bits_fb == NULL) return;

    HDC dc = g_ed.dc_fb;
    g_ed.btn_n = 0;

    // 1. Background stage
    fill_rect_col(dc, 0, 0, W, H, RGB(12, 12, 17));

    // 2. Top Toolbar (height 50px)
    fill_rect_col(dc, 0, 0, W, 50, RGB(18, 18, 25));
    fill_rect_col(dc, 0, 50, W, 1, RGB(34, 34, 46));

    // Crimson viewfinder brand badge
    draw_round_box(dc, 14, 11, 28, 28, 8, RGB(245, 22, 58), RGB(245, 22, 58), 1);
    HPEN wp = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    HGDIOBJ op = SelectObject(dc, wp);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, 23, 20, 33, 30);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(wp);

    RECT br = { 48, 0, 126, 50 };
    draw_text_utf8(dc, g_ed.f_brand, "Redshot", &br, RGB(248, 248, 252), DT_LEFT | DT_VCENTER);

    int x = 132;
    draw_pill_btn(dc, x, 10, 68, 30, "Region", 0, 1, RS_EV_CAP_REGION, 0, 0); x += 74;
    draw_pill_btn(dc, x, 10, 68, 30, "Window", 0, 0, RS_EV_CAP_WINDOW, 0, 0); x += 74;
    draw_pill_btn(dc, x, 10, 48, 30, "Full",   0, 0, RS_EV_CAP_FULL,   0, 0); x += 58;

    fill_rect_col(dc, x, 14, 1, 22, RGB(40, 40, 54)); x += 10;

    draw_pill_btn(dc, x, 10, 58, 30, "Copy",       0, 0, RS_EV_COPY,      0, 0); x += 64;
    draw_pill_btn(dc, x, 10, 84, 30, "Quick Save", 0, 0, RS_EV_QUICKSAVE, 0, 0); x += 90;
    draw_pill_btn(dc, x, 10, 74, 30, "Save As...", 0, 0, RS_EV_SAVE_AS,   0, 0); x += 82;

    fill_rect_col(dc, x, 14, 1, 22, RGB(40, 40, 54)); x += 10;

    // 10x Greenshot-beating quick actions: OCR, Pin, Beautify!
    draw_pill_btn(dc, x, 10, 72, 30, "Beautify", 0, 0, RS_EV_BEAUTIFY, 0, 0); x += 78;
    draw_pill_btn(dc, x, 10, 48, 30, "OCR",      0, 0, RS_EV_OCR,      0, 0); x += 54;
    draw_pill_btn(dc, x, 10, 46, 30, "Pin",      0, 0, RS_EV_PIN,      0, 0); x += 56;

    fill_rect_col(dc, x, 14, 1, 22, RGB(40, 40, 54)); x += 10;

    draw_pill_btn(dc, x, 10, 52, 30, "Undo", 0, 0, RS_EV_UNDO, 0, 0); x += 58;
    draw_pill_btn(dc, x, 10, 52, 30, "Redo", 0, 0, RS_EV_REDO, 0, 0); x += 58;
    if (g_ed.has_anns) {
        draw_pill_btn(dc, x, 10, 52, 30, "Clear", 0, 0, RS_EV_CLEAR, 0, 0);
    }

    // Top-right utilities
    int rx = W - 14;
    rx -= 52; draw_pill_btn(dc, rx, 10, 52, 30, "Tray",     0, 0, RS_EV_CLOSED,      0, 0); rx -= 8;
    rx -= 72; draw_pill_btn(dc, rx, 10, 72, 30, "Settings", g_ed.show_settings, 0, -99, 0, 0); rx -= 8;
    rx -= 62; draw_pill_btn(dc, rx, 10, 62, 30, "Folder",   0, 0, RS_EV_OPEN_FOLDER, 0, 0);

    // 3. Properties Bar (y: 51..93)
    fill_rect_col(dc, 0, 51, W, 42, RGB(10, 10, 14));
    fill_rect_col(dc, 0, 93, W, 1, RGB(32, 32, 44));

    RECT clbl = { 14, 51, 64, 93 };
    draw_text_utf8(dc, g_ed.f_small, "COLOR", &clbl, RGB(112, 112, 132), DT_LEFT | DT_VCENTER);

    int sx = 66;
    for (int i = 0; i < 10; i++) {
        int active = (kPalette[i] == g_ed.color_rgba);
        int sz = active ? 22 : 18;
        int sy = 51 + (42 - sz) / 2;
        add_btn(sx - 2, sy - 2, sz + 4, sz + 4, RS_EV_SELECT_COLOR, (int32_t)kPalette[i], 0);
        HBRUSH br = CreateSolidBrush(rgba_u32_to_cr(kPalette[i]));
        HPEN pn = CreatePen(PS_SOLID, active ? 2 : 1, active ? RGB(255, 255, 255) : RGB(68, 68, 86));
        HGDIOBJ o1 = SelectObject(dc, br);
        HGDIOBJ o2 = SelectObject(dc, pn);
        Ellipse(dc, sx, sy, sx + sz, sy + sz);
        SelectObject(dc, o2);
        SelectObject(dc, o1);
        DeleteObject(pn);
        DeleteObject(br);
        sx += 26;
    }

    fill_rect_col(dc, sx + 4, 62, 1, 20, RGB(38, 38, 52));
    sx += 16;

    if (g_ed.tool_id == 8 || g_ed.tool_id == 9) {
        RECT sl = { sx, 51, sx + 72, 93 };
        draw_text_utf8(dc, g_ed.f_small, "STRENGTH", &sl, RGB(112, 112, 132), DT_LEFT | DT_VCENTER);
        sx += 76;
        const char *lnames[3] = { "Light", "Med", "Heavy" };
        const int32_t lvals[3] = { 8, 12, 20 };
        for (int i = 0; i < 3; i++) {
            draw_pill_btn(dc, sx, 59, 52, 26, lnames[i], g_ed.censor_str == lvals[i], 0, RS_EV_SET_STRENGTH, lvals[i], 0);
            sx += 58;
        }
    } else {
        RECT sl = { sx, 51, sx + 38, 93 };
        draw_text_utf8(dc, g_ed.f_small, "SIZE", &sl, RGB(112, 112, 132), DT_LEFT | DT_VCENTER);
        sx += 40;
        const char *wnames[4] = { "2px", "4px", "6px", "10px" };
        const int32_t wvals[4] = { 2, 4, 6, 10 };
        for (int i = 0; i < 4; i++) {
            draw_pill_btn(dc, sx, 59, 44, 26, wnames[i], g_ed.stroke_w == wvals[i], 0, RS_EV_SET_STROKE, wvals[i], 0);
            sx += 50;
        }
    }

    if (g_ed.tool_id == 10) {
        fill_rect_col(dc, sx + 4, 62, 1, 20, RGB(38, 38, 52));
        sx += 16;
        add_btn(sx, 58, 220, 28, -98, 0, 0);
        draw_round_box(dc, sx, 58, 220, 28, 6, RGB(18, 18, 26),
                       g_ed.editing_text ? RGB(245, 22, 58) : RGB(58, 58, 74), 1);
        char tdisp[160];
        snprintf(tdisp, sizeof(tdisp), "%s%s", g_ed.text_draft, g_ed.editing_text ? "|" : "");
        RECT tr = { sx + 8, 58, sx + 214, 86 };
        draw_text_utf8(dc, g_ed.f_ui, tdisp, &tr, RGB(245, 245, 250), DT_LEFT | DT_VCENTER);
    }

    // Properties right: Image dims + Zoom controls
    int zx = W - 14;
    zx -= 28; draw_pill_btn(dc, zx, 59, 28, 26, "+",    0, 0, RS_EV_ZOOM_IN,  0, 0); zx -= 6;
    zx -= 46; draw_pill_btn(dc, zx, 59, 46, 26, "100%", !g_ed.zoom_fit && g_ed.zoom_pct == 100, 0, RS_EV_ZOOM_100, 0, 0); zx -= 6;
    zx -= 36; draw_pill_btn(dc, zx, 59, 36, 26, "Fit",  g_ed.zoom_fit, 0, RS_EV_ZOOM_FIT, 0, 0); zx -= 6;
    zx -= 28; draw_pill_btn(dc, zx, 59, 28, 26, "-",    0, 0, RS_EV_ZOOM_OUT, 0, 0); zx -= 14;

    if (g_ed.img_w > 0 && g_ed.img_h > 0) {
        char dimb[64];
        snprintf(dimb, sizeof(dimb), "%u x %u (%d%%)", g_ed.img_w, g_ed.img_h, g_ed.zoom_pct);
        RECT dr = { zx - 150, 51, zx, 93 };
        draw_text_utf8(dc, g_ed.f_mono, dimb, &dr, RGB(174, 174, 192), DT_RIGHT | DT_VCENTER);
    }

    // 4. Left 12-Tool Rail (x: 0..70, y: 94..H-28)
    int rail_w = 70;
    int status_h = 28;
    fill_rect_col(dc, 0, 94, rail_w, H - 94 - status_h, RGB(18, 18, 25));
    fill_rect_col(dc, rail_w, 94, 1, H - 94 - status_h, RGB(34, 34, 46));

    static const char *kToolLabels[12] = {
        "Arrow", "Rect", "Box", "Oval", "Line", "Mark",
        "Draw", "Step", "Blur", "Pixel", "Text", "Crop"
    };
    static const char *kToolKeys[12] = {
        "A", "R", "F", "E", "L", "H", "P", "N", "B", "M", "T", "K"
    };
    int ty = 100;
    int th = (H - 94 - status_h - 16) / 12;
    if (th > 48) th = 48;
    if (th < 32) th = 32;
    for (int i = 0; i < 12; i++) {
        int active = (g_ed.tool_id == i);
        int idx = add_btn(6, ty, rail_w - 12, th - 4, RS_EV_SELECT_TOOL, i, 0);
        int hov = (idx == g_ed.hover_idx);
        COLORREF bg = active ? RGB(52, 14, 24) : (hov ? RGB(34, 34, 46) : RGB(18, 18, 25));
        COLORREF bd = active ? RGB(245, 22, 58) : bg;
        draw_round_box(dc, 6, ty, rail_w - 12, th - 4, 8, bg, bd, 1);

        RECT kr = { 6, ty + 3, rail_w - 6, ty + (th - 4) / 2 + 2 };
        draw_text_utf8(dc, g_ed.f_bold, kToolKeys[i], &kr,
                       active ? RGB(255, 58, 92) : RGB(220, 220, 232), DT_CENTER | DT_VCENTER);
        RECT lr = { 6, ty + (th - 4) / 2 - 1, rail_w - 6, ty + th - 6 };
        draw_text_utf8(dc, g_ed.f_small, kToolLabels[i], &lr,
                       active ? RGB(248, 248, 252) : RGB(126, 126, 144), DT_CENTER | DT_VCENTER);
        ty += th;
    }

    // 5. Center Canvas Stage (x: 71..W, y: 94..H-28)
    int st_x = rail_w + 1;
    int st_y = 94;
    int st_w = W - st_x;
    int st_h = H - st_y - status_h;

    if (g_ed.bmp_img != NULL && g_ed.img_w > 0 && g_ed.img_h > 0) {
        float avail_w = (float)(st_w - 36);
        float avail_h = (float)(st_h - 36);
        if (avail_w < 64.0f) avail_w = 64.0f;
        if (avail_h < 64.0f) avail_h = 64.0f;
        float sc = g_ed.zoom_fit
            ? fminf(1.0f, fminf(avail_w / (float)g_ed.img_w, avail_h / (float)g_ed.img_h))
            : ((float)g_ed.zoom_pct / 100.0f);
        if (sc < 0.1f) sc = 0.1f;
        g_ed.img_scale = sc;

        int dw = (int)roundf((float)g_ed.img_w * sc);
        int dh = (int)roundf((float)g_ed.img_h * sc);
        int dx = st_x + (st_w - dw) / 2;
        int dy = st_y + (st_h - dh) / 2;
        g_ed.img_disp_rc.left = dx;
        g_ed.img_disp_rc.top = dy;
        g_ed.img_disp_rc.right = dx + dw;
        g_ed.img_disp_rc.bottom = dy + dh;

        // Subtle border around screenshot
        draw_round_box(dc, dx - 2, dy - 2, dw + 4, dh + 4, 2, RGB(20, 20, 28), RGB(58, 58, 74), 1);

        // Instant cached 1:1 BitBlt (< 0.3ms) instead of repeating 30ms HALFTONE StretchBlt every frame!
        ensure_scaled_cache(dw, dh);
        if (g_ed.dc_scaled != NULL) {
            BitBlt(dc, dx, dy, dw, dh, g_ed.dc_scaled, 0, 0, SRCCOPY);
        }

        // Live rubber-band drag preview
        if (g_ed.dragging) {
            int p0x = dx + (int)roundf((float)g_ed.drag_x0 * sc);
            int p0y = dy + (int)roundf((float)g_ed.drag_y0 * sc);
            int p1x = dx + (int)roundf((float)g_ed.drag_x1 * sc);
            int p1y = dy + (int)roundf((float)g_ed.drag_y1 * sc);
            COLORREF pcol = (g_ed.tool_id == 11) ? RGB(34, 197, 94)
                          : (g_ed.tool_id == 8 || g_ed.tool_id == 9) ? RGB(245, 158, 11)
                          : rgba_u32_to_cr(g_ed.color_rgba);
            int pw = (int)roundf(fmaxf(2.0f, (float)g_ed.stroke_w * sc));
            HPEN dp = CreatePen(PS_SOLID, pw, pcol);
            HGDIOBJ odp = SelectObject(dc, dp);
            HGDIOBJ odb = SelectObject(dc, GetStockObject(NULL_BRUSH));
            if (g_ed.tool_id == 0 || g_ed.tool_id == 4) {
                MoveToEx(dc, p0x, p0y, NULL);
                LineTo(dc, p1x, p1y);
            } else if (g_ed.tool_id == 3) {
                Ellipse(dc, p0x, p0y, p1x, p1y);
            } else if (g_ed.tool_id == 6 && g_ed.fh_n >= 2) {
                MoveToEx(dc, dx + (int)roundf((float)g_ed.fh_xy[0] * sc),
                         dy + (int)roundf((float)g_ed.fh_xy[1] * sc), NULL);
                for (int k = 1; k < g_ed.fh_n; k++) {
                    LineTo(dc, dx + (int)roundf((float)g_ed.fh_xy[k * 2] * sc),
                           dy + (int)roundf((float)g_ed.fh_xy[k * 2 + 1] * sc));
                }
            } else if (g_ed.tool_id == 7) {
                int r = (int)fmaxf(12.0f, (float)pw * 3.0f + 8.0f);
                Ellipse(dc, p1x - r, p1y - r, p1x + r, p1y + r);
            } else {
                Rectangle(dc, p0x, p0y, p1x, p1y);
            }
            SelectObject(dc, odb);
            SelectObject(dc, odp);
            DeleteObject(dp);
        }
    } else {
        ZeroMemory(&g_ed.img_disp_rc, sizeof(g_ed.img_disp_rc));
        int cx = st_x + st_w / 2;
        int cy = st_y + st_h / 2 - 40;
        RECT t1 = { cx - 320, cy - 46, cx + 320, cy - 8 };
        draw_text_utf8(dc, g_ed.f_title, "Redshot v0.3.1 — Vulkan Editor", &t1, RGB(248, 248, 252), DT_CENTER | DT_VCENTER);
        RECT t2 = { cx - 360, cy, cx + 360, cy + 28 };
        draw_text_utf8(dc, g_ed.f_ui, "Capture Region (PrintScreen)  ·  Local OCR (Ctrl+Shift+O)  ·  Pin  ·  Beautify",
                       &t2, RGB(158, 158, 176), DT_CENTER | DT_VCENTER);

        draw_pill_btn(dc, cx - 224, cy + 48, 140, 42, "Capture Region", 0, 1, RS_EV_CAP_REGION, 0, 0);
        draw_pill_btn(dc, cx - 70,  cy + 48, 140, 42, "Capture Window", 0, 0, RS_EV_CAP_WINDOW, 0, 0);
        draw_pill_btn(dc, cx + 84,  cy + 48, 140, 42, "Capture Full",   0, 0, RS_EV_CAP_FULL,   0, 0);
    }

    // 6. Settings Modal Overlay (when toggled)
    if (g_ed.show_settings) {
        int mw = 480, mh = 376;
        int mx = (W - mw) / 2, my = (H - mh) / 2;
        draw_round_box(dc, mx, my, mw, mh, 14, RGB(18, 18, 26), RGB(245, 22, 58), 2);
        RECT sh = { mx + 20, my + 16, mx + mw - 60, my + 48 };
        draw_text_utf8(dc, g_ed.f_title, "Redshot Settings", &sh, RGB(248, 248, 252), DT_LEFT | DT_VCENTER);
        draw_pill_btn(dc, mx + mw - 44, my + 16, 28, 28, "X", 0, 0, -99, 0, 0);

        RECT l1 = { mx + 20, my + 60, mx + mw - 20, my + 82 };
        draw_text_utf8(dc, g_ed.f_bold, "After Capture", &l1, RGB(180, 180, 198), DT_LEFT | DT_VCENTER);
        const char *pan[5] = { "Ask", "Editor", "Clipboard", "Save", "Copy+Save" };
        for (int i = 0; i < 5; i++) {
            draw_pill_btn(dc, mx + 20 + i * 88, my + 88, 82, 28, pan[i], g_ed.post_act == i, 0, RS_EV_SET_POST_ACTION, i, 0);
        }

        RECT l2 = { mx + 20, my + 132, mx + mw - 20, my + 154 };
        draw_text_utf8(dc, g_ed.f_bold, "Default Format", &l2, RGB(180, 180, 198), DT_LEFT | DT_VCENTER);
        const char *fmn[3] = { "PNG", "JPG", "BMP" };
        for (int i = 0; i < 3; i++) {
            draw_pill_btn(dc, mx + 20 + i * 74, my + 158, 66, 28, fmn[i], g_ed.fmt_id == i, 0, RS_EV_SET_FORMAT, i, 0);
        }

        draw_pill_btn(dc, mx + 20, my + 204, 440, 30,
                      g_ed.inc_cur ? "Include Mouse Cursor: ON" : "Include Mouse Cursor: OFF",
                      g_ed.inc_cur, 0, RS_EV_TOGGLE_CURSOR, 0, 0);
        draw_pill_btn(dc, mx + 20, my + 242, 440, 30,
                      g_ed.play_snd ? "Shutter Sound: ON" : "Shutter Sound: OFF",
                      g_ed.play_snd, 0, RS_EV_TOGGLE_SOUND, 0, 0);
        draw_pill_btn(dc, mx + 20, my + 280, 440, 30,
                      g_ed.autostart ? "Start in Tray with Windows: ON" : "Start in Tray with Windows: OFF",
                      g_ed.autostart, 0, RS_EV_TOGGLE_AUTOSTART, 0, 0);
        draw_pill_btn(dc, mx + 20, my + 322, 440, 34,
                      g_ed.prtscn_ok
                          ? "PrintScreen Key: Active (Owned by Redshot)"
                          : "Claim PrintScreen Key (Disable Win11 Snipping)",
                      g_ed.prtscn_ok, !g_ed.prtscn_ok, RS_EV_CLAIM_PRTSCN, 0, 0);
    }

    // 7. Bottom Status Bar (y: H-28..H) showing live Vulkan GPU backend!
    fill_rect_col(dc, 0, H - status_h, W, 1, RGB(34, 34, 46));
    fill_rect_col(dc, 0, H - status_h + 1, W, status_h - 1, RGB(16, 16, 22));

    RECT sr1 = { 12, H - status_h + 1, W / 2 + 80, H };
    draw_text_utf8(dc, g_ed.f_small, g_ed.status_txt, &sr1, RGB(178, 178, 196), DT_LEFT | DT_VCENTER);

    char gpu_bar[320];
    snprintf(gpu_bar, sizeof(gpu_bar), "%s  ·  %s",
             rs_vk_gpu_name(g_ed.vk),
             g_ed.prtscn_ok ? "PrintScreen Active" : "Ctrl+Alt+S (Settings -> Claim PrtScn)");
    RECT sr2 = { W / 2 + 80, H - status_h + 1, W - 12, H };
    draw_text_utf8(dc, g_ed.f_mono, gpu_bar, &sr2,
                   g_ed.prtscn_ok ? RGB(34, 197, 94) : RGB(250, 204, 21), DT_RIGHT | DT_VCENTER);

    // 8. Present to screen via VULKAN 1.3 (fallback to GDI BitBlt only if Vulkan unavailable)
    g_ed.dirty = 0;
    if (g_ed.vk != NULL) {
        if (!rs_vk_present_bgra(g_ed.vk, g_ed.bits_fb, (uint32_t)W, (uint32_t)H)) {
            HDC wdc = GetDC(g_ed.hwnd);
            BitBlt(wdc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
            ReleaseDC(g_ed.hwnd, wdc);
        }
    } else {
        HDC wdc = GetDC(g_ed.hwnd);
        BitBlt(wdc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
        ReleaseDC(g_ed.hwnd, wdc);
    }
}

static int client_to_img_xy(int cx, int cy, int32_t *ox, int32_t *oy) {
    if (g_ed.img_w == 0 || g_ed.img_h == 0 || g_ed.img_scale <= 0.01f) return 0;
    RECT r = g_ed.img_disp_rc;
    if (r.right <= r.left || r.bottom <= r.top) return 0;
    float nx = (float)(cx - r.left) / g_ed.img_scale;
    float ny = (float)(cy - r.top) / g_ed.img_scale;
    int ix = (int)roundf(nx);
    int iy = (int)roundf(ny);
    if (ix < 0) ix = 0;
    if (iy < 0) iy = 0;
    if (ix > (int)g_ed.img_w) ix = (int)g_ed.img_w;
    if (iy > (int)g_ed.img_h) iy = (int)g_ed.img_h;
    *ox = ix;
    *oy = iy;
    return 1;
}

static int hit_test_btns(int x, int y) {
    for (int i = g_ed.btn_n - 1; i >= 0; i--) {
        RECT r = g_ed.btns[i].rc;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
    }
    return -1;
}

static LRESULT CALLBACK editor_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        paint_and_present();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ENTERSIZEMOVE:
        g_ed.in_size_move = 1;
        return 0;

    case WM_EXITSIZEMOVE:
        g_ed.in_size_move = 0;
        request_repaint();
        return 0;

    case WM_SIZE:
        request_repaint();
        return 0;

    case WM_RS_WAKE_EDITOR:
        return 0;

    case WM_CLOSE:
        emit_ev(RS_EV_CLOSED, 0, 0, 0, 0);
        return 0;

    case WM_MOUSEMOVE: {
        int mx = GET_X_LPARAM(lp);
        int my = GET_Y_LPARAM(lp);
        if (g_ed.dragging) {
            int32_t ix = 0, iy = 0;
            if (client_to_img_xy(mx, my, &ix, &iy)) {
                if (ix != g_ed.drag_x1 || iy != g_ed.drag_y1) {
                    g_ed.drag_x1 = ix;
                    g_ed.drag_y1 = iy;
                    if (g_ed.tool_id == 6 && g_ed.fh_n < MAX_FREEHAND_PTS) {
                        int lx = g_ed.fh_n > 0 ? g_ed.fh_xy[(g_ed.fh_n - 1) * 2] : -9999;
                        int ly = g_ed.fh_n > 0 ? g_ed.fh_xy[(g_ed.fh_n - 1) * 2 + 1] : -9999;
                        if ((ix - lx) * (ix - lx) + (iy - ly) * (iy - ly) >= 4) {
                            g_ed.fh_xy[g_ed.fh_n * 2 + 0] = ix;
                            g_ed.fh_xy[g_ed.fh_n * 2 + 1] = iy;
                            g_ed.fh_n++;
                        }
                    }
                    request_repaint();
                }
            }
            return 0;
        }
        int hi = hit_test_btns(mx, my);
        if (hi != g_ed.hover_idx) {
            g_ed.hover_idx = hi;
            request_repaint();
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int mx = GET_X_LPARAM(lp);
        int my = GET_Y_LPARAM(lp);
        int hi = hit_test_btns(mx, my);
        if (hi >= 0) {
            HitBtn b = g_ed.btns[hi];
            if (b.ev == -99) {
                g_ed.show_settings = !g_ed.show_settings;
                g_ed.editing_text = 0;
                request_repaint();
            } else if (b.ev == -98) {
                g_ed.editing_text = 1;
                request_repaint();
            } else {
                g_ed.editing_text = 0;
                emit_ev(b.ev, b.arg0, b.arg1, 0, 0);
            }
            return 0;
        }
        g_ed.editing_text = 0;
        if (!g_ed.show_settings && g_ed.img_w > 0 &&
            mx >= g_ed.img_disp_rc.left && mx <= g_ed.img_disp_rc.right &&
            my >= g_ed.img_disp_rc.top && my <= g_ed.img_disp_rc.bottom) {
            int32_t ix = 0, iy = 0;
            if (client_to_img_xy(mx, my, &ix, &iy)) {
                g_ed.dragging = 1;
                g_ed.drag_x0 = g_ed.drag_x1 = ix;
                g_ed.drag_y0 = g_ed.drag_y1 = iy;
                g_ed.fh_xy[0] = ix;
                g_ed.fh_xy[1] = iy;
                g_ed.fh_n = 1;
                SetCapture(hwnd);
                request_repaint();
            }
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (g_ed.dragging) {
            ReleaseCapture();
            g_ed.dragging = 0;
            int32_t ix = g_ed.drag_x1, iy = g_ed.drag_y1;
            client_to_img_xy(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &ix, &iy);
            emit_ev(RS_EV_DRAG_COMMIT, g_ed.drag_x0, g_ed.drag_y0, ix, iy);
        }
        return 0;
    }

    case WM_CHAR: {
        if (g_ed.editing_text && g_ed.tool_id == 10) {
            size_t len = strlen(g_ed.text_draft);
            if (wp == '\b') {
                if (len > 0) g_ed.text_draft[len - 1] = '\0';
                emit_ev(RS_EV_TEXT_CHANGE, 0, 0, 0, 0);
                paint_and_present();
            } else if (wp == '\r' || wp == 27) {
                g_ed.editing_text = 0;
                paint_and_present();
            } else if (wp >= 32 && wp < 127 && len + 1 < sizeof(g_ed.text_draft)) {
                g_ed.text_draft[len] = (char)wp;
                g_ed.text_draft[len + 1] = '\0';
                emit_ev(RS_EV_TEXT_CHANGE, 0, 0, 0, 0);
                paint_and_present();
            }
            return 0;
        }
        break;
    }

    case WM_KEYDOWN: {
        int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        int shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (wp == VK_ESCAPE) {
            if (g_ed.show_settings) { g_ed.show_settings = 0; paint_and_present(); }
            else if (g_ed.editing_text) { g_ed.editing_text = 0; paint_and_present(); }
            else emit_ev(RS_EV_CLOSED, 0, 0, 0, 0);
            return 0;
        }
        if (ctrl) {
            if (wp == 'C') emit_ev(RS_EV_COPY, 0, 0, 0, 0);
            else if (wp == 'S') emit_ev(shift ? RS_EV_SAVE_AS : RS_EV_QUICKSAVE, 0, 0, 0, 0);
            else if (wp == 'Z') emit_ev(RS_EV_UNDO, 0, 0, 0, 0);
            else if (wp == 'Y') emit_ev(RS_EV_REDO, 0, 0, 0, 0);
            else if (wp == 'P') emit_ev(RS_EV_PIN, 0, 0, 0, 0);
            else if (wp == 'Q') emit_ev(RS_EV_QUIT, 0, 0, 0, 0);
            return 0;
        }
        if (!g_ed.editing_text) {
            switch (wp) {
            case 'A': emit_ev(RS_EV_SELECT_TOOL, 0, 0, 0, 0); break;
            case 'R': emit_ev(RS_EV_SELECT_TOOL, 1, 0, 0, 0); break;
            case 'F': emit_ev(RS_EV_SELECT_TOOL, 2, 0, 0, 0); break;
            case 'E': emit_ev(RS_EV_SELECT_TOOL, 3, 0, 0, 0); break;
            case 'L': emit_ev(RS_EV_SELECT_TOOL, 4, 0, 0, 0); break;
            case 'H': emit_ev(RS_EV_SELECT_TOOL, 5, 0, 0, 0); break;
            case 'P': emit_ev(RS_EV_SELECT_TOOL, 6, 0, 0, 0); break;
            case 'N': emit_ev(RS_EV_SELECT_TOOL, 7, 0, 0, 0); break;
            case 'B': emit_ev(RS_EV_SELECT_TOOL, 8, 0, 0, 0); break;
            case 'M': emit_ev(RS_EV_SELECT_TOOL, 9, 0, 0, 0); break;
            case 'T': emit_ev(RS_EV_SELECT_TOOL, 10, 0, 0, 0); break;
            case 'K': emit_ev(RS_EV_SELECT_TOOL, 11, 0, 0, 0); break;
            case 'G': emit_ev(RS_EV_BEAUTIFY, 0, 0, 0, 0); break;
            case 'O': emit_ev(RS_EV_OCR, 0, 0, 0, 0); break;
            default: break;
            }
        }
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t rs_editor_open(int32_t x, int32_t y, int32_t w, int32_t h, int32_t maximized, int32_t hidden_smoke) {
    if (g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) {
        if (!hidden_smoke) {
            if (IsIconic(g_ed.hwnd)) ShowWindow(g_ed.hwnd, SW_RESTORE);
            else ShowWindow(g_ed.hwnd, SW_SHOW);
            SetForegroundWindow(g_ed.hwnd);
        }
        return 1;
    }

    ZeroMemory(&g_ed, sizeof(g_ed));
    g_ed.hover_idx = -1;
    g_ed.hidden_smoke = hidden_smoke;
    strcpy(g_ed.text_draft, "NOTE");

    static const wchar_t *kEdCls = L"RedshotVulkanEditorClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = editor_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = rs_os_get_app_icon(1);
    wc.hIconSm = rs_os_get_app_icon(0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = kEdCls;
    RegisterClassExW(&wc);

    int ww = (w >= 640) ? w : 1220;
    int wh = (h >= 460) ? h : 780;
    int wx = CW_USEDEFAULT, wy = CW_USEDEFAULT;
    if (w >= 640 && h >= 460) {
        RECT r = { x, y, x + ww, y + wh };
        if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != NULL) {
            wx = x; wy = y;
        }
    }

    g_ed.hwnd = CreateWindowExW(
        0, kEdCls, L"Redshot v0.3.1 — Vulkan Screenshot Editor",
        WS_OVERLAPPEDWINDOW,
        wx, wy, ww, wh,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );
    if (g_ed.hwnd == NULL) return 0;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_ed.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    g_ed.f_brand = CreateFontW(-17, 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ed.f_title = CreateFontW(-22, 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ed.f_bold  = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ed.f_ui    = CreateFontW(-13, 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ed.f_small = CreateFontW(-11, 0, 0, 0, FW_MEDIUM,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_ed.f_mono  = CreateFontW(-12, 0, 0, 0, FW_MEDIUM,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    RECT cr;
    GetClientRect(g_ed.hwnd, &cr);
    uint32_t cw = (cr.right > cr.left) ? (uint32_t)(cr.right - cr.left) : (uint32_t)ww;
    uint32_t ch = (cr.bottom > cr.top) ? (uint32_t)(cr.bottom - cr.top) : (uint32_t)wh;

    // Spin up Vulkan 1.3 lazily ONLY when the Editor opens!
    g_ed.vk = rs_vk_create(g_ed.hwnd, cw, ch);

    if (!hidden_smoke) {
        ShowWindow(g_ed.hwnd, maximized ? SW_MAXIMIZE : SW_SHOW);
        SetForegroundWindow(g_ed.hwnd);
    }
    return 1;
}

void rs_editor_close(void) {
    if (g_ed.vk != NULL) {
        rs_vk_destroy(g_ed.vk);
        g_ed.vk = NULL;
    }
    if (g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) {
        DestroyWindow(g_ed.hwnd);
    }
    g_ed.hwnd = NULL;
    if (g_ed.dc_fb)  { DeleteDC(g_ed.dc_fb); g_ed.dc_fb = NULL; }
    if (g_ed.bmp_fb) { DeleteObject(g_ed.bmp_fb); g_ed.bmp_fb = NULL; }
    if (g_ed.dc_img)    { DeleteDC(g_ed.dc_img); g_ed.dc_img = NULL; }
    if (g_ed.bmp_img)   { DeleteObject(g_ed.bmp_img); g_ed.bmp_img = NULL; }
    g_ed.bits_img = NULL;
    if (g_ed.dc_scaled) { DeleteDC(g_ed.dc_scaled); g_ed.dc_scaled = NULL; }
    if (g_ed.bmp_scaled){ DeleteObject(g_ed.bmp_scaled); g_ed.bmp_scaled = NULL; }
    if (g_ed.f_brand){ DeleteObject(g_ed.f_brand); g_ed.f_brand = NULL; }
    if (g_ed.f_title){ DeleteObject(g_ed.f_title); g_ed.f_title = NULL; }
    if (g_ed.f_bold) { DeleteObject(g_ed.f_bold);  g_ed.f_bold  = NULL; }
    if (g_ed.f_ui)   { DeleteObject(g_ed.f_ui);    g_ed.f_ui    = NULL; }
    if (g_ed.f_small){ DeleteObject(g_ed.f_small); g_ed.f_small = NULL; }
    if (g_ed.f_mono) { DeleteObject(g_ed.f_mono);  g_ed.f_mono  = NULL; }
    // Trim working set so Windows immediately reflects ~5-8 MB idle tray RAM!
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

int32_t rs_editor_is_open(void) {
    return (g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) ? 1 : 0;
}

int32_t rs_editor_get_placement(int32_t *out_vals, size_t len) {
    if (g_ed.hwnd == NULL || !IsWindow(g_ed.hwnd) || out_vals == NULL || len < 5) return 0;
    WINDOWPLACEMENT wp;
    ZeroMemory(&wp, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(g_ed.hwnd, &wp)) return 0;
    RECT r = wp.rcNormalPosition;
    out_vals[0] = r.left;
    out_vals[1] = r.top;
    out_vals[2] = r.right - r.left;
    out_vals[3] = r.bottom - r.top;
    out_vals[4] = (wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
    return 1;
}

int32_t rs_editor_gpu_name(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    const char *nm = rs_vk_gpu_name(g_ed.vk);
    size_t n = strlen(nm);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, nm, n);
    return (int32_t)n;
}

void rs_editor_set_image(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (rgba == NULL || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) {
        if (g_ed.dc_img) { DeleteDC(g_ed.dc_img); g_ed.dc_img = NULL; }
        if (g_ed.bmp_img){ DeleteObject(g_ed.bmp_img); g_ed.bmp_img = NULL; }
        g_ed.bits_img = NULL;
        g_ed.img_w = 0;
        g_ed.img_h = 0;
        g_ed.img_ver++;
        return;
    }

    // Reuse existing DIBSection when dimensions match (zero GDI allocs on annotation commit!)
    if (g_ed.bmp_img == NULL || g_ed.bits_img == NULL || g_ed.img_w != w || g_ed.img_h != h) {
        if (g_ed.dc_img) { DeleteDC(g_ed.dc_img); g_ed.dc_img = NULL; }
        if (g_ed.bmp_img){ DeleteObject(g_ed.bmp_img); g_ed.bmp_img = NULL; }
        g_ed.bits_img = NULL;

        HDC scr = GetDC(NULL);
        g_ed.dc_img = CreateCompatibleDC(scr);
        ReleaseDC(NULL, scr);

        BITMAPINFO bmi;
        ZeroMemory(&bmi, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = (LONG)w;
        bmi.bmiHeader.biHeight = -(LONG)h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void *bits = NULL;
        g_ed.bmp_img = CreateDIBSection(g_ed.dc_img, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (g_ed.bmp_img && bits) {
            SelectObject(g_ed.dc_img, g_ed.bmp_img);
            g_ed.bits_img = (uint8_t *)bits;
            g_ed.img_w = w;
            g_ed.img_h = h;
        }
    }

    if (g_ed.bits_img != NULL) {
        const uint32_t *src = (const uint32_t *)rgba;
        uint32_t *dst = (uint32_t *)g_ed.bits_img;
        size_t npx = (size_t)w * (size_t)h;
        for (size_t i = 0; i < npx; i++) {
            uint32_t p = src[i];
            dst[i] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p & 0x00FF0000u) >> 16);
        }
        g_ed.img_ver++;
    }
}

void rs_editor_sync_ui(int32_t tool_id, uint32_t color_rgba, int32_t stroke_w, int32_t censor_str,
                       int32_t can_undo, int32_t can_redo, int32_t has_anns,
                       int32_t zoom_fit, int32_t zoom_pct, int32_t post_act, int32_t fmt_id,
                       int32_t inc_cur, int32_t play_snd, int32_t autostart, int32_t prtscn_ok,
                       const uint8_t *status_utf8, size_t status_len,
                       const uint8_t *text_draft, size_t text_len) {
    g_ed.tool_id = tool_id;
    g_ed.color_rgba = color_rgba;
    g_ed.stroke_w = stroke_w;
    g_ed.censor_str = censor_str;
    g_ed.can_undo = can_undo;
    g_ed.can_redo = can_redo;
    g_ed.has_anns = has_anns;
    g_ed.zoom_fit = zoom_fit;
    g_ed.zoom_pct = zoom_pct;
    g_ed.post_act = post_act;
    g_ed.fmt_id = fmt_id;
    g_ed.inc_cur = inc_cur;
    g_ed.play_snd = play_snd;
    g_ed.autostart = autostart;
    g_ed.prtscn_ok = prtscn_ok;

    size_t sl = status_len < sizeof(g_ed.status_txt) - 1 ? status_len : sizeof(g_ed.status_txt) - 1;
    if (status_utf8 && sl > 0) memcpy(g_ed.status_txt, status_utf8, sl);
    g_ed.status_txt[sl] = '\0';

    if (!g_ed.editing_text && text_draft != NULL) {
        size_t tl = text_len < sizeof(g_ed.text_draft) - 1 ? text_len : sizeof(g_ed.text_draft) - 1;
        if (tl > 0) memcpy(g_ed.text_draft, text_draft, tl);
        g_ed.text_draft[tl] = '\0';
    }
    paint_and_present();
}

int32_t rs_editor_wait_event(int32_t *out_i32, size_t out_i32_len) {
    if (g_ed.hwnd == NULL || !IsWindow(g_ed.hwnd)) return RS_EV_CLOSED;
    g_ed.pending_ev = RS_EV_NONE;

    MSG msg;
    while (g_ed.pending_ev == RS_EV_NONE && g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) {
        // Block at 0% CPU until input arrives, then coalesce bursty WM_MOUSEMOVE/WM_SIZE before presenting ONCE!
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) return RS_EV_CLOSED;
        if (msg.message == WM_RS_WAKE_EDITOR) {
            return RS_EV_NONE;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);

        // Drain any already-queued non-paint messages (e.g. rapid 1000Hz mouse moves) before painting
        while (g_ed.pending_ev == RS_EV_NONE &&
               PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return RS_EV_CLOSED;
            if (msg.message == WM_RS_WAKE_EDITOR) return RS_EV_NONE;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (g_ed.dirty && g_ed.pending_ev == RS_EV_NONE && g_ed.hwnd != NULL && IsWindow(g_ed.hwnd)) {
            ValidateRect(g_ed.hwnd, NULL);
            paint_and_present();
        }
    }

    if (out_i32 != NULL) {
        size_t n = out_i32_len < 6 ? out_i32_len : 6;
        for (size_t i = 0; i < n; i++) out_i32[i] = g_ed.ev_args[i];
    }
    return g_ed.pending_ev;
}

int32_t rs_editor_get_freehand_pts(int32_t *out_xy, size_t out_xy_len) {
    if (out_xy == NULL || out_xy_len < 2 || g_ed.fh_n <= 0) return 0;
    int max_pts = (int)(out_xy_len / 2);
    int n = g_ed.fh_n < max_pts ? g_ed.fh_n : max_pts;
    memcpy(out_xy, g_ed.fh_xy, (size_t)n * 2 * sizeof(int32_t));
    return n;
}

int32_t rs_editor_get_text_draft(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    size_t n = strlen(g_ed.text_draft);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, g_ed.text_draft, n);
    return (int32_t)n;
}

int32_t rs_editor_save_window_png(const uint8_t *path, size_t path_len) {
    paint_and_present();
    if (g_ed.bits_fb == NULL || g_ed.fb_w <= 0 || g_ed.fb_h <= 0) return 0;
    size_t npx = (size_t)g_ed.fb_w * (size_t)g_ed.fb_h;
    uint8_t *rgba = (uint8_t *)malloc(npx * 4);
    if (rgba == NULL) return 0;
    for (size_t i = 0; i < npx; i++) {
        rgba[i * 4 + 0] = g_ed.bits_fb[i * 4 + 2];
        rgba[i * 4 + 1] = g_ed.bits_fb[i * 4 + 1];
        rgba[i * 4 + 2] = g_ed.bits_fb[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }
    int32_t ok = rs_wic_save_rgba(path, path_len, RS_FMT_PNG, 95,
                                  (uint32_t)g_ed.fb_w, (uint32_t)g_ed.fb_h, rgba, npx * 4);
    free(rgba);
    return ok;
}
