// rs_linux_editor.c — Native Linux Vulkan 1.3 + X11 Annotation Editor Window
// Zero GTK / Qt / FreeType dependencies! Crisp obsidian-crimson UI, pre-scaled canvas cache,
// Vulkan 1.3 swapchain presentation (with automatic X11 software fallback), and --smoke-screenshot.

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct RsVkCtx RsVkCtx;
extern RsVkCtx    *rs_linux_vk_create(RsDisplay *dpy, RsWindow win, uint32_t w, uint32_t h);
extern void        rs_linux_vk_destroy(RsVkCtx *c);
extern const char *rs_linux_vk_gpu_name(const RsVkCtx *c);
extern int         rs_linux_vk_present_bgra(RsVkCtx *c, const uint8_t *bgra, uint32_t w, uint32_t h);

#define MAX_HIT_BTNS     96
#define MAX_FREEHAND_PTS 1024

typedef struct {
    int x0, y0, x1, y1;
    int32_t ev, arg0, arg1;
} HitBtn;

typedef struct {
    RsDisplay *dpy;
    int        scr;
    RsWindow   win;
    RsAtom     wm_delete;
    RsGC       gc;
    RsVkCtx   *vk;
    int        open;
    int        hidden_smoke;
    int        win_x, win_y, win_w, win_h;

    uint32_t  *fb;
    int        fb_w, fb_h;

    uint32_t  *img_bgra;
    uint32_t   img_w, img_h, img_ver;

    uint32_t  *scaled_bgra;
    int        scaled_w, scaled_h;
    uint32_t   scaled_ver;

    int        disp_x, disp_y, disp_w, disp_h;
    float      img_scale;

    int32_t    tool_id;
    uint32_t   color_rgba;
    int32_t    stroke_w;
    int32_t    censor_str;
    int32_t    can_undo, can_redo, has_anns;
    int32_t    zoom_fit, zoom_pct;
    int32_t    post_act, fmt_id;
    int32_t    inc_cur, play_snd, autostart, prtscn_ok;
    int        show_settings, editing_text;
    char       status_txt[256];
    char       text_draft[128];

    HitBtn     btns[MAX_HIT_BTNS];
    int        btn_n, hover_idx;

    int        dragging;
    int32_t    drag_x0, drag_y0, drag_x1, drag_y1;
    int32_t    fh_xy[MAX_FREEHAND_PTS * 2];
    int        fh_n;

    int32_t    pending_ev;
    int32_t    ev_args[6];
    int        dirty;
} LinuxEd;

static LinuxEd g_ed;

static const uint32_t kPalette[10] = {
    0xFF1840FFu, 0xEF4444FFu, 0xF97316FFu, 0xFACC15FFu, 0x22C55EFFu,
    0x06B6D4FFu, 0x3B82F6FFu, 0xA855F7FFu, 0xF8FAFCFFu, 0x0F0F14FFu,
};

static inline uint32_t rgb_bgra(uint8_t r, uint8_t g, uint8_t b) {
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t rgba_u32_to_bgra(uint32_t c) {
    return rgb_bgra((uint8_t)((c >> 24) & 0xFF), (uint8_t)((c >> 16) & 0xFF), (uint8_t)((c >> 8) & 0xFF));
}

// Crisp 5x7 ASCII bitmap font (uppercase/digits/symbols)
static uint8_t glyph5x7(char ch, int row) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    switch (ch) {
    case '0': return (row==0||row==6)?14:(row==2?19:(row==3?21:(row==4?25:17)));
    case '1': return (row==0)?4:(row==1?12:(row==6?14:4));
    case '2': return (row==0)?14:(row==1?17:(row==2?1:(row==3?6:(row==4?8:(row==5?16:31)))));
    case '3': return (row==0||row==6)?14:(row==3?6:((row==1||row==5)?17:1));
    case '4': return (row==0)?2:(row==1?6:(row==2?10:(row==3?18:(row==4?31:2))));
    case '5': return (row==0)?31:(row==1?16:(row==2?30:((row==3||row==4)?1:(row==5?17:14))));
    case '6': return (row==0)?6:(row==1?8:(row==2?16:(row==3?30:((row==4||row==5)?17:14))));
    case '7': return (row==0)?31:(row==1?1:(row==2?2:(row==3?4:8)));
    case '8': return (row==0||row==3||row==6)?14:17;
    case '9': return (row==0||row==3)?14:((row==1||row==2)?17:(row==4?1:(row==5?2:12)));
    case 'A': return (row==0)?14:(row==3?31:17);
    case 'B': return (row==0||row==3||row==6)?30:17;
    case 'C': return (row==0||row==6)?14:((row==1||row==5)?17:16);
    case 'D': return (row==0||row==6)?28:((row==1||row==5)?18:17);
    case 'E': return (row==0||row==6)?31:(row==3?30:16);
    case 'F': return (row==0)?31:(row==3?30:16);
    case 'G': return (row==0||row==6)?14:(row==1?17:(row==2?16:(row==3?23:17)));
    case 'H': return (row==3)?31:17;
    case 'I': return (row==0||row==6)?14:4;
    case 'J': return (row==0)?7:(row==6?12:(row==5?18:2));
    case 'K': return (row==0||row==6)?17:((row==1||row==5)?18:((row==2||row==4)?20:24));
    case 'L': return (row==6)?31:16;
    case 'M': return (row==1)?27:((row==2||row==3)?21:17);
    case 'N': return (row==1)?25:(row==2?21:(row==3?19:17));
    case 'O': return (row==0||row==6)?14:17;
    case 'P': return (row==0||row==3)?30:((row==1||row==2)?17:16);
    case 'Q': return (row==0)?14:(row==4?21:(row==5?18:(row==6?13:17)));
    case 'R': return (row==0||row==3)?30:(row==4?20:(row==5?18:17));
    case 'S': return (row==0||row==6)?14:(row==1?17:(row==2?16:(row==3?14:(row==4?1:17))));
    case 'T': return (row==0)?31:4;
    case 'U': return (row==6)?14:17;
    case 'V': return (row==5)?10:(row==6?4:17);
    case 'W': return (row==4)?21:(row==5?27:17);
    case 'X': return (row==0||row==6||row==1||row==5)?17:((row==2||row==4)?10:4);
    case 'Y': return (row==0||row==1)?17:(row==2?10:4);
    case 'Z': return (row==0||row==6)?31:(row==1?1:(row==2?2:(row==3?4:(row==4?8:16))));
    case '+': return (row==3)?14:((row>=2&&row<=4)?4:0);
    case '-': return (row==3)?14:0;
    case '.': return (row==6)?4:0;
    case ':': return (row==2||row==5)?4:0;
    case '/': return (row==1)?1:(row==2?2:(row==3?4:(row==4?8:(row==5?16:0))));
    case '%': return (row==0)?17:(row==1?18:(row==2?4:(row==4?8:(row==5?17:0))));
    case '!': return (row==5)?0:4;
    case '|': return 4;
    case '(': return (row==0||row==6)?2:((row==1||row==5)?4:8);
    case ')': return (row==0||row==6)?8:((row==1||row==5)?4:2);
    default:  return 0;
    }
}

static void fb_fill_rect(int x, int y, int w, int h, uint32_t col) {
    if (!g_ed.fb) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > g_ed.fb_w ? g_ed.fb_w : x + w;
    int y1 = y + h > g_ed.fb_h ? g_ed.fb_h : y + h;
    for (int py = y0; py < y1; py++) {
        uint32_t *row = g_ed.fb + (size_t)py * (size_t)g_ed.fb_w;
        for (int px = x0; px < x1; px++) row[px] = col;
    }
}

static void fb_stroke_rect(int x, int y, int w, int h, int t, uint32_t col) {
    fb_fill_rect(x, y, w, t, col);
    fb_fill_rect(x, y + h - t, w, t, col);
    fb_fill_rect(x, y, t, h, col);
    fb_fill_rect(x + w - t, y, t, h, col);
}

static void fb_draw_text(const char *s, int x, int y, int sc, uint32_t col) {
    if (!s || !g_ed.fb) return;
    int cx = x;
    for (; *s; s++) {
        for (int r = 0; r < 7; r++) {
            uint8_t bits = glyph5x7(*s, r);
            if (!bits) continue;
            for (int b = 0; b < 5; b++) {
                if (bits & (1u << (4 - b))) {
                    fb_fill_rect(cx + b * sc, y + r * sc, sc, sc, col);
                }
            }
        }
        cx += 6 * sc;
    }
}

static void fb_draw_text_centered(const char *s, int x, int y, int w, int h, int sc, uint32_t col) {
    int n = (int)strlen(s);
    int tw = (n * 6 - 1) * sc;
    int th = 7 * sc;
    fb_draw_text(s, x + (w - tw) / 2, y + (h - th) / 2, sc, col);
}

static void fb_draw_line(int x0, int y0, int x1, int y1, int rad, uint32_t col) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        fb_fill_rect(x0 - rad, y0 - rad, rad * 2 + 1, rad * 2 + 1, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static int add_btn(int x, int y, int w, int h, int32_t ev, int32_t a0, int32_t a1) {
    if (g_ed.btn_n >= MAX_HIT_BTNS) return -1;
    int idx = g_ed.btn_n++;
    g_ed.btns[idx].x0 = x; g_ed.btns[idx].y0 = y;
    g_ed.btns[idx].x1 = x + w; g_ed.btns[idx].y1 = y + h;
    g_ed.btns[idx].ev = ev; g_ed.btns[idx].arg0 = a0; g_ed.btns[idx].arg1 = a1;
    return idx;
}

static void draw_btn(int x, int y, int w, int h, const char *label, int active, int primary,
                     int32_t ev, int32_t a0, int32_t a1) {
    int idx = add_btn(x, y, w, h, ev, a0, a1);
    int hov = (idx == g_ed.hover_idx);
    uint32_t bg = primary ? (hov ? rgb_bgra(255,48,82) : rgb_bgra(245,22,58))
                : active  ? rgb_bgra(54,14,24)
                : hov     ? rgb_bgra(40,40,52)
                :           rgb_bgra(26,26,35);
    uint32_t bd = (primary || active) ? rgb_bgra(245,22,58) : rgb_bgra(44,44,58);
    uint32_t fg = (primary || active || hov) ? rgb_bgra(248,248,252) : rgb_bgra(180,180,198);
    fb_fill_rect(x, y, w, h, bg);
    fb_stroke_rect(x, y, w, h, 1, bd);
    fb_draw_text_centered(label, x, y, w, h, 1, fg);
}

static void ensure_fb(int w, int h) {
    if (w < 64) w = 64;
    if (h < 64) h = 64;
    if (g_ed.fb && g_ed.fb_w == w && g_ed.fb_h == h) return;
    free(g_ed.fb);
    g_ed.fb = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
    g_ed.fb_w = w; g_ed.fb_h = h;
}

static void ensure_scaled(int dw, int dh) {
    if (dw <= 0 || dh <= 0 || !g_ed.img_bgra || g_ed.img_w == 0 || g_ed.img_h == 0) return;
    if (g_ed.scaled_bgra && g_ed.scaled_w == dw && g_ed.scaled_h == dh && g_ed.scaled_ver == g_ed.img_ver) return;
    if (!g_ed.scaled_bgra || g_ed.scaled_w != dw || g_ed.scaled_h != dh) {
        free(g_ed.scaled_bgra);
        g_ed.scaled_bgra = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4);
    }
    if (!g_ed.scaled_bgra) return;
    for (int y = 0; y < dh; y++) {
        uint32_t sy = (uint32_t)(((uint64_t)y * g_ed.img_h) / (uint64_t)dh);
        if (sy >= g_ed.img_h) sy = g_ed.img_h - 1;
        const uint32_t *srow = g_ed.img_bgra + (size_t)sy * g_ed.img_w;
        uint32_t *drow = g_ed.scaled_bgra + (size_t)y * (size_t)dw;
        for (int x = 0; x < dw; x++) {
            uint32_t sx = (uint32_t)(((uint64_t)x * g_ed.img_w) / (uint64_t)dw);
            if (sx >= g_ed.img_w) sx = g_ed.img_w - 1;
            drow[x] = srow[sx];
        }
    }
    g_ed.scaled_w = dw; g_ed.scaled_h = dh; g_ed.scaled_ver = g_ed.img_ver;
}

static void paint_and_present(void) {
    int W = g_ed.win_w > 64 ? g_ed.win_w : 1220;
    int H = g_ed.win_h > 64 ? g_ed.win_h : 780;
    ensure_fb(W, H);
    if (!g_ed.fb) return;

    g_ed.btn_n = 0;
    fb_fill_rect(0, 0, W, H, rgb_bgra(12, 12, 17));

    // Top Toolbar
    fb_fill_rect(0, 0, W, 50, rgb_bgra(18, 18, 25));
    fb_fill_rect(0, 50, W, 1, rgb_bgra(34, 34, 46));
    fb_fill_rect(14, 11, 28, 28, rgb_bgra(245, 22, 58));
    fb_stroke_rect(22, 19, 12, 12, 2, rgb_bgra(255, 255, 255));
    fb_draw_text("REDSHOT", 50, 18, 2, rgb_bgra(248, 248, 252));

    int x = 148;
    draw_btn(x, 10, 66, 30, "REGION", 0, 1, RS_EV_CAP_REGION, 0, 0); x += 72;
    draw_btn(x, 10, 66, 30, "WINDOW", 0, 0, RS_EV_CAP_WINDOW, 0, 0); x += 72;
    draw_btn(x, 10, 48, 30, "FULL",   0, 0, RS_EV_CAP_FULL,   0, 0); x += 58;
    draw_btn(x, 10, 56, 30, "COPY",   0, 0, RS_EV_COPY,       0, 0); x += 62;
    draw_btn(x, 10, 74, 30, "SAVE",   0, 0, RS_EV_QUICKSAVE,  0, 0); x += 80;
    draw_btn(x, 10, 72, 30, "SAVE AS",0, 0, RS_EV_SAVE_AS,    0, 0); x += 82;
    draw_btn(x, 10, 72, 30, "BEAUTIFY",0,0, RS_EV_BEAUTIFY,   0, 0); x += 78;
    draw_btn(x, 10, 46, 30, "OCR",    0, 0, RS_EV_OCR,        0, 0); x += 52;
    draw_btn(x, 10, 44, 30, "PIN",    0, 0, RS_EV_PIN,        0, 0); x += 54;
    draw_btn(x, 10, 50, 30, "UNDO",   0, 0, RS_EV_UNDO,       0, 0); x += 56;
    draw_btn(x, 10, 50, 30, "REDO",   0, 0, RS_EV_REDO,       0, 0);

    int rx = W - 14;
    rx -= 52; draw_btn(rx, 10, 52, 30, "TRAY",     0, 0, RS_EV_CLOSED,      0, 0); rx -= 8;
    rx -= 74; draw_btn(rx, 10, 74, 30, "SETTINGS", g_ed.show_settings, 0, -99, 0, 0); rx -= 8;
    rx -= 62; draw_btn(rx, 10, 62, 30, "FOLDER",   0, 0, RS_EV_OPEN_FOLDER, 0, 0);

    // Properties bar
    fb_fill_rect(0, 51, W, 42, rgb_bgra(10, 10, 14));
    fb_fill_rect(0, 93, W, 1, rgb_bgra(32, 32, 44));
    fb_draw_text("COLOR", 14, 68, 1, rgb_bgra(120, 120, 140));
    int sx = 64;
    for (int i = 0; i < 10; i++) {
        int act = (kPalette[i] == g_ed.color_rgba);
        int sz = act ? 22 : 18;
        int sy = 51 + (42 - sz) / 2;
        add_btn(sx - 2, sy - 2, sz + 4, sz + 4, RS_EV_SELECT_COLOR, (int32_t)kPalette[i], 0);
        fb_fill_rect(sx, sy, sz, sz, rgba_u32_to_bgra(kPalette[i]));
        fb_stroke_rect(sx, sy, sz, sz, act ? 2 : 1, act ? rgb_bgra(255,255,255) : rgb_bgra(68,68,86));
        sx += 26;
    }
    sx += 16;
    const char *wn[4] = { "2PX", "4PX", "6PX", "10PX" };
    const int32_t wv[4] = { 2, 4, 6, 10 };
    for (int i = 0; i < 4; i++) {
        draw_btn(sx, 59, 44, 26, wn[i], g_ed.stroke_w == wv[i], 0, RS_EV_SET_STROKE, wv[i], 0);
        sx += 50;
    }

    int zx = W - 14;
    zx -= 28; draw_btn(zx, 59, 28, 26, "+",    0, 0, RS_EV_ZOOM_IN,  0, 0); zx -= 6;
    zx -= 44; draw_btn(zx, 59, 44, 26, "100%", !g_ed.zoom_fit && g_ed.zoom_pct == 100, 0, RS_EV_ZOOM_100, 0, 0); zx -= 6;
    zx -= 36; draw_btn(zx, 59, 36, 26, "FIT",  g_ed.zoom_fit, 0, RS_EV_ZOOM_FIT, 0, 0); zx -= 6;
    zx -= 28; draw_btn(zx, 59, 28, 26, "-",    0, 0, RS_EV_ZOOM_OUT, 0, 0);

    // Left 12-tool rail
    int rail_w = 70, status_h = 28;
    fb_fill_rect(0, 94, rail_w, H - 94 - status_h, rgb_bgra(18, 18, 25));
    fb_fill_rect(rail_w, 94, 1, H - 94 - status_h, rgb_bgra(34, 34, 46));
    static const char *kTools[12] = {
        "ARROW","RECT","BOX","OVAL","LINE","MARK","DRAW","STEP","BLUR","PIXEL","TEXT","CROP"
    };
    int ty = 100;
    int th = (H - 94 - status_h - 16) / 12;
    if (th > 46) th = 46; if (th < 30) th = 30;
    for (int i = 0; i < 12; i++) {
        draw_btn(6, ty, rail_w - 12, th - 4, kTools[i], g_ed.tool_id == i, 0, RS_EV_SELECT_TOOL, i, 0);
        ty += th;
    }

    // Center Canvas
    int st_x = rail_w + 1, st_y = 94, st_w = W - st_x, st_h = H - st_y - status_h;
    if (g_ed.img_bgra && g_ed.img_w > 0 && g_ed.img_h > 0) {
        float aw = (float)(st_w - 36); if (aw < 64.0f) aw = 64.0f;
        float ah = (float)(st_h - 36); if (ah < 64.0f) ah = 64.0f;
        float sc = g_ed.zoom_fit
            ? fminf(1.0f, fminf(aw / (float)g_ed.img_w, ah / (float)g_ed.img_h))
            : ((float)g_ed.zoom_pct / 100.0f);
        if (sc < 0.1f) sc = 0.1f;
        g_ed.img_scale = sc;
        int dw = (int)roundf((float)g_ed.img_w * sc);
        int dh = (int)roundf((float)g_ed.img_h * sc);
        int dx = st_x + (st_w - dw) / 2;
        int dy = st_y + (st_h - dh) / 2;
        g_ed.disp_x = dx; g_ed.disp_y = dy; g_ed.disp_w = dw; g_ed.disp_h = dh;

        fb_stroke_rect(dx - 2, dy - 2, dw + 4, dh + 4, 1, rgb_bgra(58, 58, 74));
        ensure_scaled(dw, dh);
        if (g_ed.scaled_bgra) {
            for (int y = 0; y < dh; y++) {
                int py = dy + y;
                if (py < st_y || py >= H - status_h) continue;
                int x0 = dx < st_x ? st_x : dx;
                int x1 = dx + dw > W ? W : dx + dw;
                if (x1 > x0) {
                    memcpy(g_ed.fb + (size_t)py * (size_t)W + x0,
                           g_ed.scaled_bgra + (size_t)y * (size_t)dw + (x0 - dx),
                           (size_t)(x1 - x0) * 4);
                }
            }
        }
        if (g_ed.dragging) {
            int p0x = dx + (int)roundf((float)g_ed.drag_x0 * sc);
            int p0y = dy + (int)roundf((float)g_ed.drag_y0 * sc);
            int p1x = dx + (int)roundf((float)g_ed.drag_x1 * sc);
            int p1y = dy + (int)roundf((float)g_ed.drag_y1 * sc);
            uint32_t pc = rgba_u32_to_bgra(g_ed.color_rgba);
            if (g_ed.tool_id == 0 || g_ed.tool_id == 4) {
                fb_draw_line(p0x, p0y, p1x, p1y, 2, pc);
            } else {
                int lx = p0x < p1x ? p0x : p1x, rx2 = p0x > p1x ? p0x : p1x;
                int ty2 = p0y < p1y ? p0y : p1y, by2 = p0y > p1y ? p0y : p1y;
                fb_stroke_rect(lx, ty2, rx2 - lx, by2 - ty2, 2, pc);
            }
        }
    } else {
        g_ed.disp_w = g_ed.disp_h = 0;
        int cx = st_x + st_w / 2, cy = st_y + st_h / 2 - 30;
        fb_draw_text_centered("REDSHOT V0.3.1 - VULKAN LINUX EDITOR", cx - 260, cy - 30, 520, 24, 2, rgb_bgra(248,248,252));
        draw_btn(cx - 210, cy + 20, 130, 38, "CAPTURE REGION", 0, 1, RS_EV_CAP_REGION, 0, 0);
        draw_btn(cx - 65,  cy + 20, 130, 38, "CAPTURE WINDOW", 0, 0, RS_EV_CAP_WINDOW, 0, 0);
        draw_btn(cx + 80,  cy + 20, 130, 38, "CAPTURE FULL",   0, 0, RS_EV_CAP_FULL,   0, 0);
    }

    // Settings modal
    if (g_ed.show_settings) {
        int mw = 460, mh = 280, mx = (W - mw) / 2, my = (H - mh) / 2;
        fb_fill_rect(mx, my, mw, mh, rgb_bgra(18, 18, 26));
        fb_stroke_rect(mx, my, mw, mh, 2, rgb_bgra(245, 22, 58));
        fb_draw_text("REDSHOT SETTINGS", mx + 20, my + 20, 2, rgb_bgra(248, 248, 252));
        draw_btn(mx + mw - 42, my + 16, 26, 26, "X", 0, 0, -99, 0, 0);
        const char *pan[5] = { "ASK", "EDITOR", "CLIP", "SAVE", "BOTH" };
        for (int i = 0; i < 5; i++) draw_btn(mx + 20 + i * 84, my + 74, 78, 28, pan[i], g_ed.post_act == i, 0, RS_EV_SET_POST_ACTION, i, 0);
        draw_btn(mx + 20, my + 124, 420, 30, g_ed.inc_cur ? "CURSOR: ON" : "CURSOR: OFF", g_ed.inc_cur, 0, RS_EV_TOGGLE_CURSOR, 0, 0);
        draw_btn(mx + 20, my + 164, 420, 30, g_ed.play_snd ? "SOUND: ON" : "SOUND: OFF", g_ed.play_snd, 0, RS_EV_TOGGLE_SOUND, 0, 0);
        draw_btn(mx + 20, my + 204, 420, 30, g_ed.autostart ? "AUTOSTART: ON" : "AUTOSTART: OFF", g_ed.autostart, 0, RS_EV_TOGGLE_AUTOSTART, 0, 0);
    }

    // Bottom status bar
    fb_fill_rect(0, H - status_h, W, 1, rgb_bgra(34, 34, 46));
    fb_fill_rect(0, H - status_h + 1, W, status_h - 1, rgb_bgra(16, 16, 22));
    fb_draw_text(g_ed.status_txt, 12, H - status_h + 10, 1, rgb_bgra(178, 178, 196));
    const char *gpu = rs_linux_vk_gpu_name(g_ed.vk);
    int gw = (int)strlen(gpu) * 6;
    fb_draw_text(gpu, W - gw - 14, H - status_h + 10, 1, rgb_bgra(34, 197, 94));

    g_ed.dirty = 0;
    if (!g_ed.dpy || !g_ed.win || g_ed.hidden_smoke) return;

    if (g_ed.vk && rs_linux_vk_present_bgra(g_ed.vk, (const uint8_t *)g_ed.fb, (uint32_t)W, (uint32_t)H)) {
        return;
    }
    RsX11Api *x11 = rs_x11_api();
    if (x11 && x11->loaded) {
        RsXImage *xi = x11->XCreateImage(g_ed.dpy, x11->XDefaultVisual(g_ed.dpy, g_ed.scr),
                                         (unsigned int)x11->XDefaultDepth(g_ed.dpy, g_ed.scr),
                                         RS_X_ZPIXMAP, 0, (char *)g_ed.fb, (unsigned int)W, (unsigned int)H, 32, W * 4);
        if (xi) {
            x11->XPutImage(g_ed.dpy, g_ed.win, g_ed.gc, xi, 0, 0, 0, 0, (unsigned int)W, (unsigned int)H);
            x11->XFlush(g_ed.dpy);
            xi->data = NULL;
            xi->f.destroy_image(xi);
        }
    }
}

static void emit_ev(int32_t ev, int32_t a0, int32_t a1, int32_t a2, int32_t a3) {
    g_ed.pending_ev = ev;
    g_ed.ev_args[0] = a0; g_ed.ev_args[1] = a1; g_ed.ev_args[2] = a2; g_ed.ev_args[3] = a3;
}

static int hit_test(int x, int y) {
    for (int i = g_ed.btn_n - 1; i >= 0; i--) {
        if (x >= g_ed.btns[i].x0 && x < g_ed.btns[i].x1 && y >= g_ed.btns[i].y0 && y < g_ed.btns[i].y1) return i;
    }
    return -1;
}

static int client_to_img(int cx, int cy, int32_t *ox, int32_t *oy) {
    if (g_ed.img_w == 0 || g_ed.img_h == 0 || g_ed.img_scale <= 0.01f || g_ed.disp_w <= 0) return 0;
    int ix = (int)roundf((float)(cx - g_ed.disp_x) / g_ed.img_scale);
    int iy = (int)roundf((float)(cy - g_ed.disp_y) / g_ed.img_scale);
    if (ix < 0) ix = 0; if (iy < 0) iy = 0;
    if (ix > (int)g_ed.img_w) ix = (int)g_ed.img_w;
    if (iy > (int)g_ed.img_h) iy = (int)g_ed.img_h;
    *ox = ix; *oy = iy;
    return 1;
}

int32_t rs_editor_open(int32_t x, int32_t y, int32_t w, int32_t h, int32_t maximized, int32_t hidden_smoke) {
    (void)maximized;
    if (g_ed.open) return 1;
    memset(&g_ed, 0, sizeof(g_ed));
    g_ed.hover_idx = -1;
    g_ed.win_x = x; g_ed.win_y = y;
    g_ed.win_w = w >= 640 ? w : 1220;
    g_ed.win_h = h >= 460 ? h : 780;
    g_ed.hidden_smoke = hidden_smoke;
    strcpy(g_ed.text_draft, "NOTE");
    g_ed.open = 1;

    RsX11Api *x11 = rs_x11_api();
    if (!hidden_smoke && x11 && x11->loaded) {
        g_ed.dpy = x11->XOpenDisplay(NULL);
        if (g_ed.dpy) {
            g_ed.scr = x11->XDefaultScreen(g_ed.dpy);
            RsWindow root = x11->XRootWindow(g_ed.dpy, g_ed.scr);
            RsXSetWindowAttributes swa;
            memset(&swa, 0, sizeof(swa));
            swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_STRUCTURE_MASK | RS_X_KEY_PRESS_MASK |
                             RS_X_BUTTON_PRESS_MASK | RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK;
            g_ed.win = x11->XCreateWindow(g_ed.dpy, root, g_ed.win_x, g_ed.win_y,
                                          (unsigned int)g_ed.win_w, (unsigned int)g_ed.win_h, 0,
                                          x11->XDefaultDepth(g_ed.dpy, g_ed.scr), RS_X_INPUT_OUTPUT,
                                          x11->XDefaultVisual(g_ed.dpy, g_ed.scr), RS_X_CW_EVENT_MASK, &swa);
            x11->XStoreName(g_ed.dpy, g_ed.win, "Redshot v0.3.1 — Vulkan Screenshot Editor");
            g_ed.wm_delete = x11->XInternAtom(g_ed.dpy, "WM_DELETE_WINDOW", 0);
            x11->XSetWMProtocols(g_ed.dpy, g_ed.win, &g_ed.wm_delete, 1);
            g_ed.gc = x11->XDefaultGC(g_ed.dpy, g_ed.scr);
            x11->XMapWindow(g_ed.dpy, g_ed.win);
            x11->XFlush(g_ed.dpy);
            g_ed.vk = rs_linux_vk_create(g_ed.dpy, g_ed.win, (uint32_t)g_ed.win_w, (uint32_t)g_ed.win_h);
        }
    }
    paint_and_present();
    return 1;
}

void rs_editor_close(void) {
    if (!g_ed.open) return;
    if (g_ed.vk) { rs_linux_vk_destroy(g_ed.vk); g_ed.vk = NULL; }
    RsX11Api *x11 = rs_x11_api();
    if (g_ed.dpy && x11 && x11->loaded) {
        if (g_ed.win) x11->XDestroyWindow(g_ed.dpy, g_ed.win);
        x11->XCloseDisplay(g_ed.dpy);
    }
    free(g_ed.fb); free(g_ed.img_bgra); free(g_ed.scaled_bgra);
    memset(&g_ed, 0, sizeof(g_ed));
}

int32_t rs_editor_is_open(void) { return g_ed.open ? 1 : 0; }

int32_t rs_editor_get_placement(int32_t *out_vals, size_t len) {
    if (!g_ed.open || !out_vals || len < 5) return 0;
    out_vals[0] = g_ed.win_x; out_vals[1] = g_ed.win_y;
    out_vals[2] = g_ed.win_w; out_vals[3] = g_ed.win_h;
    out_vals[4] = 0;
    return 1;
}

int32_t rs_editor_gpu_name(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    const char *nm = rs_linux_vk_gpu_name(g_ed.vk);
    size_t n = strlen(nm);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, nm, n);
    return (int32_t)n;
}

void rs_editor_set_image(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (!rgba || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) {
        free(g_ed.img_bgra); g_ed.img_bgra = NULL;
        g_ed.img_w = g_ed.img_h = 0; g_ed.img_ver++;
        return;
    }
    if (!g_ed.img_bgra || g_ed.img_w != w || g_ed.img_h != h) {
        free(g_ed.img_bgra);
        g_ed.img_bgra = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
        g_ed.img_w = w; g_ed.img_h = h;
    }
    if (g_ed.img_bgra) {
        const uint32_t *src = (const uint32_t *)rgba;
        size_t npx = (size_t)w * (size_t)h;
        for (size_t i = 0; i < npx; i++) {
            uint32_t p = src[i];
            g_ed.img_bgra[i] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p & 0x00FF0000u) >> 16);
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
    g_ed.tool_id = tool_id; g_ed.color_rgba = color_rgba; g_ed.stroke_w = stroke_w;
    g_ed.censor_str = censor_str; g_ed.can_undo = can_undo; g_ed.can_redo = can_redo;
    g_ed.has_anns = has_anns; g_ed.zoom_fit = zoom_fit; g_ed.zoom_pct = zoom_pct;
    g_ed.post_act = post_act; g_ed.fmt_id = fmt_id; g_ed.inc_cur = inc_cur;
    g_ed.play_snd = play_snd; g_ed.autostart = autostart; g_ed.prtscn_ok = prtscn_ok;
    size_t sl = status_len < sizeof(g_ed.status_txt) - 1 ? status_len : sizeof(g_ed.status_txt) - 1;
    if (status_utf8 && sl > 0) memcpy(g_ed.status_txt, status_utf8, sl);
    g_ed.status_txt[sl] = '\0';
    if (!g_ed.editing_text && text_draft) {
        size_t tl = text_len < sizeof(g_ed.text_draft) - 1 ? text_len : sizeof(g_ed.text_draft) - 1;
        if (tl > 0) memcpy(g_ed.text_draft, text_draft, tl);
        g_ed.text_draft[tl] = '\0';
    }
    paint_and_present();
}

int32_t rs_editor_wait_event(int32_t *out_i32, size_t out_i32_len) {
    if (!g_ed.open || !g_ed.dpy) return RS_EV_CLOSED;
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return RS_EV_CLOSED;
    g_ed.pending_ev = RS_EV_NONE;

    int xfd = x11->XConnectionNumber(g_ed.dpy);
    while (g_ed.pending_ev == RS_EV_NONE && g_ed.open) {
        if (x11->XPending(g_ed.dpy) == 0) {
            struct pollfd pfd;
            pfd.fd = xfd; pfd.events = POLLIN; pfd.revents = 0;
            int pr = poll(&pfd, 1, 100);
            if (pr == 0) return RS_EV_NONE; // Let Blood loop check tray/hotkey commands
        }
        while (g_ed.pending_ev == RS_EV_NONE && x11->XPending(g_ed.dpy) > 0) {
            RsXEvent ev;
            x11->XNextEvent(g_ed.dpy, &ev);
            if (ev.type == RS_X_EV_CLIENT_MESSAGE && (RsAtom)ev.xclient.data.l[0] == g_ed.wm_delete) {
                emit_ev(RS_EV_CLOSED, 0, 0, 0, 0);
            } else if (ev.type == RS_X_EV_EXPOSE) {
                g_ed.dirty = 1;
            } else if (ev.type == RS_X_EV_CONFIGURE_NOTIFY) {
                if (ev.xconfigure.width != g_ed.win_w || ev.xconfigure.height != g_ed.win_h) {
                    g_ed.win_w = ev.xconfigure.width; g_ed.win_h = ev.xconfigure.height;
                    g_ed.dirty = 1;
                }
                g_ed.win_x = ev.xconfigure.x; g_ed.win_y = ev.xconfigure.y;
            } else if (ev.type == RS_X_EV_MOTION_NOTIFY) {
                int mx = ev.xmotion.x, my = ev.xmotion.y;
                if (g_ed.dragging) {
                    int32_t ix = 0, iy = 0;
                    if (client_to_img(mx, my, &ix, &iy)) {
                        g_ed.drag_x1 = ix; g_ed.drag_y1 = iy;
                        if (g_ed.tool_id == 6 && g_ed.fh_n < MAX_FREEHAND_PTS) {
                            g_ed.fh_xy[g_ed.fh_n * 2] = ix; g_ed.fh_xy[g_ed.fh_n * 2 + 1] = iy; g_ed.fh_n++;
                        }
                        g_ed.dirty = 1;
                    }
                } else {
                    int hi = hit_test(mx, my);
                    if (hi != g_ed.hover_idx) { g_ed.hover_idx = hi; g_ed.dirty = 1; }
                }
            } else if (ev.type == RS_X_EV_BUTTON_PRESS && ev.xbutton.keycode_or_button == 1) {
                int mx = ev.xbutton.x, my = ev.xbutton.y;
                int hi = hit_test(mx, my);
                if (hi >= 0) {
                    HitBtn b = g_ed.btns[hi];
                    if (b.ev == -99) { g_ed.show_settings = !g_ed.show_settings; g_ed.dirty = 1; }
                    else emit_ev(b.ev, b.arg0, b.arg1, 0, 0);
                } else if (!g_ed.show_settings && g_ed.img_w > 0 &&
                           mx >= g_ed.disp_x && mx <= g_ed.disp_x + g_ed.disp_w &&
                           my >= g_ed.disp_y && my <= g_ed.disp_y + g_ed.disp_h) {
                    int32_t ix = 0, iy = 0;
                    if (client_to_img(mx, my, &ix, &iy)) {
                        g_ed.dragging = 1;
                        g_ed.drag_x0 = g_ed.drag_x1 = ix;
                        g_ed.drag_y0 = g_ed.drag_y1 = iy;
                        g_ed.fh_xy[0] = ix; g_ed.fh_xy[1] = iy; g_ed.fh_n = 1;
                        g_ed.dirty = 1;
                    }
                }
            } else if (ev.type == RS_X_EV_BUTTON_RELEASE && ev.xbutton.keycode_or_button == 1 && g_ed.dragging) {
                g_ed.dragging = 0;
                int32_t ix = g_ed.drag_x1, iy = g_ed.drag_y1;
                client_to_img(ev.xbutton.x, ev.xbutton.y, &ix, &iy);
                emit_ev(RS_EV_DRAG_COMMIT, g_ed.drag_x0, g_ed.drag_y0, ix, iy);
            } else if (ev.type == RS_X_EV_KEY_PRESS) {
                RsKeySym ks = x11->XLookupKeysym(&ev.xkey, 0);
                int ctrl = (ev.xkey.state & RS_X_CONTROL_MASK) != 0;
                int shift = (ev.xkey.state & RS_X_SHIFT_MASK) != 0;
                if (ks == RS_XK_Escape) {
                    if (g_ed.show_settings) { g_ed.show_settings = 0; g_ed.dirty = 1; }
                    else emit_ev(RS_EV_CLOSED, 0, 0, 0, 0);
                } else if (ctrl) {
                    if (ks == 'c' || ks == 'C') emit_ev(RS_EV_COPY, 0, 0, 0, 0);
                    else if (ks == 's' || ks == 'S') emit_ev(shift ? RS_EV_SAVE_AS : RS_EV_QUICKSAVE, 0, 0, 0, 0);
                    else if (ks == 'z' || ks == 'Z') emit_ev(RS_EV_UNDO, 0, 0, 0, 0);
                    else if (ks == 'y' || ks == 'Y') emit_ev(RS_EV_REDO, 0, 0, 0, 0);
                    else if (ks == 'p' || ks == 'P') emit_ev(RS_EV_PIN, 0, 0, 0, 0);
                    else if (ks == 'q' || ks == 'Q') emit_ev(RS_EV_QUIT, 0, 0, 0, 0);
                } else {
                    if (ks == 'a') emit_ev(RS_EV_SELECT_TOOL, 0, 0, 0, 0);
                    else if (ks == 'r') emit_ev(RS_EV_SELECT_TOOL, 1, 0, 0, 0);
                    else if (ks == 'f') emit_ev(RS_EV_SELECT_TOOL, 2, 0, 0, 0);
                    else if (ks == 'e') emit_ev(RS_EV_SELECT_TOOL, 3, 0, 0, 0);
                    else if (ks == 'l') emit_ev(RS_EV_SELECT_TOOL, 4, 0, 0, 0);
                    else if (ks == 'h') emit_ev(RS_EV_SELECT_TOOL, 5, 0, 0, 0);
                    else if (ks == 'p') emit_ev(RS_EV_SELECT_TOOL, 6, 0, 0, 0);
                    else if (ks == 'n') emit_ev(RS_EV_SELECT_TOOL, 7, 0, 0, 0);
                    else if (ks == 'b') emit_ev(RS_EV_SELECT_TOOL, 8, 0, 0, 0);
                    else if (ks == 'm') emit_ev(RS_EV_SELECT_TOOL, 9, 0, 0, 0);
                    else if (ks == 't') emit_ev(RS_EV_SELECT_TOOL, 10, 0, 0, 0);
                    else if (ks == 'k') emit_ev(RS_EV_SELECT_TOOL, 11, 0, 0, 0);
                    else if (ks == 'g') emit_ev(RS_EV_BEAUTIFY, 0, 0, 0, 0);
                    else if (ks == 'o') emit_ev(RS_EV_OCR, 0, 0, 0, 0);
                }
            }
        }
        if (g_ed.dirty && g_ed.pending_ev == RS_EV_NONE) {
            paint_and_present();
        }
    }
    if (out_i32) {
        size_t n = out_i32_len < 6 ? out_i32_len : 6;
        for (size_t i = 0; i < n; i++) out_i32[i] = g_ed.ev_args[i];
    }
    return g_ed.pending_ev;
}

int32_t rs_editor_get_freehand_pts(int32_t *out_xy, size_t out_xy_len) {
    if (!out_xy || out_xy_len < 2 || g_ed.fh_n <= 0) return 0;
    int m = (int)(out_xy_len / 2);
    int n = g_ed.fh_n < m ? g_ed.fh_n : m;
    memcpy(out_xy, g_ed.fh_xy, (size_t)n * 2 * sizeof(int32_t));
    return n;
}

int32_t rs_editor_get_text_draft(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    size_t n = strlen(g_ed.text_draft);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, g_ed.text_draft, n);
    return (int32_t)n;
}

int32_t rs_editor_save_window_png(const uint8_t *path, size_t path_len) {
    paint_and_present();
    if (!g_ed.fb || g_ed.fb_w <= 0 || g_ed.fb_h <= 0) return 0;
    size_t npx = (size_t)g_ed.fb_w * (size_t)g_ed.fb_h;
    uint8_t *rgba = (uint8_t *)malloc(npx * 4);
    if (!rgba) return 0;
    for (size_t i = 0; i < npx; i++) {
        uint32_t p = g_ed.fb[i];
        rgba[i * 4 + 0] = (uint8_t)((p >> 16) & 0xFF);
        rgba[i * 4 + 1] = (uint8_t)((p >> 8) & 0xFF);
        rgba[i * 4 + 2] = (uint8_t)(p & 0xFF);
        rgba[i * 4 + 3] = 255;
    }
    int32_t ok = rs_wic_save_rgba(path, path_len, RS_FMT_PNG, 95,
                                  (uint32_t)g_ed.fb_w, (uint32_t)g_ed.fb_h, rgba, npx * 4);
    free(rgba);
    return ok;
}
