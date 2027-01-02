// rs_linux_capture.c — Native Linux X11 screen capture with frozen overlay, 8x pixel loupe,
// #RRGGBB hex eyedropper (C), hover window snap (Space/click), arrow-key pixel nudge,
// honest benchmarking, and cursor-positioned opacity-adjustable Pin-to-Screen.

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "rs_native.h"
#include "rs_png.h"
#include "rs_linux_x11.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
    char     title[256];
} RsCapture;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

void rs_sleep_ms(uint32_t ms) {
    if (ms > 0) usleep((useconds_t)ms * 1000u);
}

void rs_init_dpi_awareness(void) {
    (void)rs_x11_api();
}

static unsigned int mask_shift(unsigned long mask) {
    if (mask == 0) return 0;
    unsigned int s = 0;
    while ((mask & 1UL) == 0UL) { mask >>= 1; s++; }
    return s;
}

static uint8_t mask_extract_u8(unsigned long px, unsigned long mask, unsigned int shift) {
    if (mask == 0) return 0;
    unsigned long max_v = mask >> shift;
    unsigned long v = (px & mask) >> shift;
    if (max_v == 255UL) return (uint8_t)v;
    if (max_v == 0UL) return 0;
    return (uint8_t)((v * 255UL) / max_v);
}

static RsCapture *cap_alloc(uint32_t w, uint32_t h, const char *title) {
    if (w == 0 || h == 0) return NULL;
    RsCapture *c = (RsCapture *)calloc(1, sizeof(RsCapture));
    if (!c) return NULL;
    c->rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!c->rgba) { free(c); return NULL; }
    c->w = w;
    c->h = h;
    if (title) {
        strncpy(c->title, title, sizeof(c->title) - 1);
    }
    return c;
}

int32_t rs_cap_get_dims(uint64_t handle, uint32_t *out_wh, size_t out_wh_len) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c || !out_wh || out_wh_len < 2) return 0;
    out_wh[0] = c->w;
    out_wh[1] = c->h;
    return 1;
}

int32_t rs_cap_get_title(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c || !out_buf || out_len == 0) return 0;
    size_t n = strlen(c->title);
    if (n > out_len) n = out_len;
    memcpy(out_buf, c->title, n);
    return (int32_t)n;
}

uint64_t rs_cap_copy_rgba(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c || !c->rgba || !out_buf) return 0;
    size_t total = (size_t)c->w * (size_t)c->h * 4;
    if (out_len < total) return 0;
    memcpy(out_buf, c->rgba, total);
    return (uint64_t)total;
}

int32_t rs_cap_save_png(uint64_t handle, const uint8_t *path_utf8, size_t path_len) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c || !c->rgba || !path_utf8 || path_len == 0 || c->w == 0 || c->h == 0) return 0;
    return rs_png_save_pixels(path_utf8, path_len, c->rgba, (size_t)c->w * 4,
                              (int)c->w, (int)c->h, RS_PNG_FMT_RGBA8, NULL);
}

int32_t rs_shot_window_png(uint64_t hwnd, int32_t include_cursor,
                           const uint8_t *path_utf8, size_t path_len,
                           int32_t *out_rect, size_t out_rect_len,
                           uint32_t *out_wh, size_t out_wh_len,
                           int32_t *out_method, size_t out_method_len,
                           uint8_t *out_title, size_t out_title_cap) {
    int32_t method = RS_CAP_METHOD_X11;
    uint64_t h = rs_capture_window_hwnd(hwnd, include_cursor, out_rect, out_rect_len, &method, 1);
    if (out_method && out_method_len >= 1) out_method[0] = method;
    if (method == RS_WIN_ERR_MINIMIZED) {
        if (h != 0) rs_cap_free(h);
        return RS_WIN_ERR_MINIMIZED;
    }
    if (h == 0) return 0;
    uint32_t wh[2] = { 0, 0 };
    if (!rs_cap_get_dims(h, wh, 2) || wh[0] == 0 || wh[1] == 0) {
        rs_cap_free(h);
        return 0;
    }
    if (out_wh && out_wh_len >= 2) { out_wh[0] = wh[0]; out_wh[1] = wh[1]; }
    int32_t tlen = (out_title && out_title_cap > 0) ? rs_cap_get_title(h, out_title, out_title_cap) : 0;
    int32_t ok = rs_cap_save_png(h, path_utf8, path_len);
    rs_cap_free(h);
    if (!ok) {
        rs_linux_set_last_error("Failed to save PNG file");
        return 0;
    }
    return tlen > 0 ? tlen : 1;
}

int32_t rs_wgc_run_daemon(void) {
    return 0;
}

void rs_cap_free(uint64_t handle) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c) return;
    free(c->rgba);
    free(c);
}

// ============================================================================
// Minimal 5x7 Pixel Font for X11 Overlay Dimension Pill & Hex Eyedropper Readout
// ============================================================================
static uint8_t ov_glyph_row(char ch, int row) {
    char c = (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch;
    switch (c) {
    case '0': return (row == 0 || row == 6) ? 14 : (row == 2 ? 19 : (row == 3 ? 21 : (row == 4 ? 25 : 17)));
    case '1': return (row == 0) ? 4 : (row == 1 ? 12 : (row == 6 ? 14 : 4));
    case '2': return (row == 0) ? 14 : (row == 1 ? 17 : (row == 2 ? 1 : (row == 3 ? 6 : (row == 4 ? 8 : (row == 5 ? 16 : 31)))));
    case '3': return (row == 0 || row == 6) ? 14 : (row == 3 ? 6 : ((row == 1 || row == 5) ? 17 : 1));
    case '4': return (row == 0) ? 2 : (row == 1 ? 6 : (row == 2 ? 10 : (row == 3 ? 18 : (row == 4 ? 31 : 2))));
    case '5': return (row == 0) ? 31 : (row == 1 ? 16 : (row == 2 ? 30 : ((row == 3 || row == 4) ? 1 : (row == 5 ? 17 : 14))));
    case '6': return (row == 0) ? 6 : (row == 1 ? 8 : (row == 2 ? 16 : (row == 3 ? 30 : ((row == 4 || row == 5) ? 17 : 14))));
    case '7': return (row == 0) ? 31 : (row == 1 ? 1 : (row == 2 ? 2 : (row == 3 ? 4 : 8)));
    case '8': return (row == 0 || row == 3 || row == 6) ? 14 : 17;
    case '9': return (row == 0 || row == 3) ? 14 : ((row == 1 || row == 2) ? 17 : (row == 4 ? 1 : (row == 5 ? 2 : 12)));
    case 'A': return (row == 0) ? 14 : (row == 3 ? 31 : 17);
    case 'B': return (row == 0 || row == 3 || row == 6) ? 30 : 17;
    case 'C': return (row == 0 || row == 6) ? 14 : ((row == 1 || row == 5) ? 17 : 16);
    case 'D': return (row == 0 || row == 6) ? 28 : ((row == 1 || row == 5) ? 18 : 17);
    case 'E': return (row == 0 || row == 6) ? 31 : (row == 3 ? 30 : 16);
    case 'F': return (row == 0) ? 31 : (row == 3 ? 30 : 16);
    case 'H': return (row == 3) ? 31 : 17;
    case 'X': return (row == 0 || row == 1 || row == 5 || row == 6) ? 17 : ((row == 2 || row == 4) ? 10 : 4);
    case '#': return (row == 1 || row == 5) ? 31 : 10;
    case ',': return (row == 5) ? 4 : (row == 6 ? 8 : 0);
    case '[': return (row == 0 || row == 6) ? 14 : 8;
    case ']': return (row == 0 || row == 6) ? 14 : 2;
    default:  return 0;
    }
}

static void ov_fill_rect(uint32_t *fb, int fw, int fh, int x, int y, int w, int h, uint32_t col) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (x + w > fw) ? fw : (x + w), y1 = (y + h > fh) ? fh : (y + h);
    for (int py = y0; py < y1; py++) {
        uint32_t *row = fb + (size_t)py * (size_t)fw;
        for (int px = x0; px < x1; px++) row[px] = col;
    }
}

static void ov_stroke_rect(uint32_t *fb, int fw, int fh, int x, int y, int w, int h, int t, uint32_t col) {
    ov_fill_rect(fb, fw, fh, x, y, w, t, col);
    ov_fill_rect(fb, fw, fh, x, y + h - t, w, t, col);
    ov_fill_rect(fb, fw, fh, x, y, t, h, col);
    ov_fill_rect(fb, fw, fh, x + w - t, y, t, h, col);
}

static void ov_draw_text(uint32_t *fb, int fw, int fh, int x, int y, const char *s, int sc, uint32_t col) {
    int cx = x;
    for (size_t i = 0; s[i] != '\0'; i++) {
        for (int r = 0; r < 7; r++) {
            uint8_t bits = ov_glyph_row(s[i], r);
            for (int b = 0; b < 5; b++) {
                if (bits & (1u << (4 - b))) {
                    ov_fill_rect(fb, fw, fh, cx + b * sc, y + r * sc, sc, sc, col);
                }
            }
        }
        cx += 6 * sc;
    }
}

static void copy_hex_x11_cmd(const char *hex) {
    if (!hex || !hex[0]) return;
    FILE *p = popen("xclip -selection clipboard 2>/dev/null || xsel --clipboard --input 2>/dev/null || wl-copy 2>/dev/null", "w");
    if (p) {
        fwrite(hex, 1, strlen(hex), p);
        pclose(p);
    }
}

// ============================================================================
// X11 Direct Capture (MIT-SHM XShmGetImage fast path + XGetImage fallback)
// ============================================================================

static RsCapture *ximage_to_capture(RsXImage *xi, int w, int h, const char *title) {
    if (!xi || !xi->data || w <= 0 || h <= 0) return NULL;
    RsCapture *c = cap_alloc((uint32_t)w, (uint32_t)h, title);
    if (!c) return NULL;
    if (xi->bits_per_pixel == 32 && xi->red_mask == 0xff0000UL && xi->green_mask == 0x00ff00UL && xi->blue_mask == 0x0000ffUL) {
        for (int row = 0; row < h; row++) {
            const uint32_t *src = (const uint32_t *)(xi->data + (size_t)row * (size_t)xi->bytes_per_line);
            uint32_t *dst = (uint32_t *)(c->rgba + (size_t)row * (size_t)w * 4);
            for (int col = 0; col < w; col++) {
                uint32_t p = src[col];
                dst[col] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p & 0x00FF0000u) >> 16);
            }
        }
    } else if (xi->f.get_pixel) {
        unsigned int rsh = mask_shift(xi->red_mask);
        unsigned int gsh = mask_shift(xi->green_mask);
        unsigned int bsh = mask_shift(xi->blue_mask);
        for (int row = 0; row < h; row++) {
            for (int col = 0; col < w; col++) {
                unsigned long px = xi->f.get_pixel(xi, col, row);
                size_t idx = ((size_t)row * (size_t)w + (size_t)col) * 4;
                c->rgba[idx + 0] = mask_extract_u8(px, xi->red_mask, rsh);
                c->rgba[idx + 1] = mask_extract_u8(px, xi->green_mask, gsh);
                c->rgba[idx + 2] = mask_extract_u8(px, xi->blue_mask, bsh);
                c->rgba[idx + 3] = 255;
            }
        }
    } else {
        rs_cap_free((uint64_t)(uintptr_t)c);
        return NULL;
    }
    return c;
}

static RsCapture *capture_x11_drawable_ex(RsX11Api *x11, RsDisplay *dpy, RsDrawable drawable,
                                          RsVisual *visual, int depth,
                                          int x, int y, int w, int h, const char *title,
                                          int32_t *out_method) {
    if (w <= 0 || h <= 0) return NULL;
    if (out_method) *out_method = RS_CAP_METHOD_X11;

    // 1. Primary fast path: MIT-SHM (XShmGetImage) — zero socket copy on local Xvfb/Xephyr/Xorg
    if (x11->shm_loaded && visual != NULL && depth > 0 && x11->XShmQueryExtension(dpy)) {
        RsXShmSegmentInfo shminfo;
        memset(&shminfo, 0, sizeof(shminfo));
        shminfo.shmid = -1;
        RsXImage *xi = x11->XShmCreateImage(dpy, visual, (unsigned int)depth, RS_X_ZPIXMAP,
                                            NULL, &shminfo, (unsigned int)w, (unsigned int)h);
        if (xi && xi->bytes_per_line > 0 && xi->height > 0) {
            size_t shm_sz = (size_t)xi->bytes_per_line * (size_t)xi->height;
            shminfo.shmid = shmget(IPC_PRIVATE, shm_sz, IPC_CREAT | 0600);
            if (shminfo.shmid >= 0) {
                void *addr = shmat(shminfo.shmid, NULL, 0);
                if (addr != (void *)-1) {
                    shminfo.shmaddr = (char *)addr;
                    shminfo.readOnly = 0;
                    xi->data = shminfo.shmaddr;
                    rs_x11_err_reset();
                    RsStatus att = x11->XShmAttach(dpy, &shminfo);
                    x11->XSync(dpy, 0);
                    // Mark segment for automatic kernel cleanup as soon as both sides detach (or exit)
                    shmctl(shminfo.shmid, IPC_RMID, NULL);
                    RsCapture *c = NULL;
                    if (att && !rs_x11_err_seen()) {
                        rs_x11_err_reset();
                        RsBool got = x11->XShmGetImage(dpy, drawable, xi, x, y, RS_X_ALLPLANES);
                        x11->XSync(dpy, 0);
                        if (got && !rs_x11_err_seen()) {
                            c = ximage_to_capture(xi, w, h, title);
                        }
                        x11->XShmDetach(dpy, &shminfo);
                        x11->XSync(dpy, 0);
                    }
                    shmdt(shminfo.shmaddr);
                    xi->data = NULL;
                    if (xi->f.destroy_image) xi->f.destroy_image(xi);
                    if (c) {
                        if (out_method) *out_method = RS_CAP_METHOD_XSHM;
                        rs_linux_set_last_method(RS_CAP_METHOD_XSHM);
                        return c;
                    }
                    xi = NULL;
                } else {
                    shmctl(shminfo.shmid, IPC_RMID, NULL);
                }
            }
        }
        if (xi) {
            xi->data = NULL;
            if (xi->f.destroy_image) xi->f.destroy_image(xi);
        }
    }

    // 2. Fallback: standard XGetImage (works over remote TCP X11 or mismatched depths)
    rs_x11_err_reset();
    RsXImage *xi = x11->XGetImage(dpy, drawable, x, y, (unsigned int)w, (unsigned int)h, RS_X_ALLPLANES, RS_X_ZPIXMAP);
    if (!xi || rs_x11_err_seen()) {
        if (xi && xi->f.destroy_image) xi->f.destroy_image(xi);
        return NULL;
    }

    RsCapture *c = ximage_to_capture(xi, w, h, title);
    if (xi->f.destroy_image) xi->f.destroy_image(xi);
    if (c) {
        if (out_method) *out_method = RS_CAP_METHOD_X11;
        rs_linux_set_last_method(RS_CAP_METHOD_X11);
    }
    return c;
}

static RsCapture *capture_x11_drawable(RsX11Api *x11, RsDisplay *dpy, RsWindow drawable,
                                       int x, int y, int w, int h, const char *title) {
    int scr = x11->XDefaultScreen(dpy);
    RsVisual *vis = x11->XDefaultVisual(dpy, scr);
    int depth = x11->XDefaultDepth(dpy, scr);
    RsXWindowAttributes wa;
    rs_x11_err_reset();
    if (x11->XGetWindowAttributes(dpy, drawable, &wa) && !rs_x11_err_seen() && wa.visual && wa.depth > 0) {
        vis = wa.visual;
        depth = wa.depth;
    }
    return capture_x11_drawable_ex(x11, dpy, drawable, vis, depth, x, y, w, h, title, NULL);
}

static RsCapture *capture_x11_rect(int x, int y, int w, int h, const char *title) {
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return NULL;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);
    if (w <= 0) w = sw;
    if (h <= 0) h = sh;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > sw) w = sw - x;
    if (y + h > sh) h = sh - y;
    if (w <= 0 || h <= 0) {
        rs_linux_set_last_error("Capture rectangle is outside X11 display bounds (%dx%d)", sw, sh);
        x11->XCloseDisplay(dpy);
        return NULL;
    }

    RsCapture *c = capture_x11_drawable_ex(x11, dpy, root,
                                           x11->XDefaultVisual(dpy, scr),
                                           x11->XDefaultDepth(dpy, scr),
                                           x, y, w, h, title, NULL);
    if (!c) {
        rs_linux_set_last_error("X11 root capture failed on display '%s' (%d,%d %dx%d)",
                                rs_x11_display_name() ? rs_x11_display_name() : "", x, y, w, h);
    }
    x11->XCloseDisplay(dpy);
    return c;
}

uint64_t rs_capture_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t include_cursor) {
    (void)include_cursor;
    if (w <= 0 || h <= 0) return 0;
    RsCapture *c = capture_x11_rect(x, y, w, h, "Region");
    return (uint64_t)(uintptr_t)c;
}

uint64_t rs_capture_fullscreen(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    (void)include_cursor;
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return 0;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);

    RsCapture *c = capture_x11_drawable_ex(x11, dpy, root,
                                           x11->XDefaultVisual(dpy, scr),
                                           x11->XDefaultDepth(dpy, scr),
                                           0, 0, sw, sh, "FullScreen", NULL);
    if (!c) {
        // XWayland / WSLg fallback: root capture can return BadMatch; try active client window directly!
        RsAtom net_active = x11->XInternAtom(dpy, "_NET_ACTIVE_WINDOW", 0);
        RsAtom actual_type = 0;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        RsWindow active = 0;
        if (x11->XGetWindowProperty(dpy, root, net_active, 0, 1, 0, 0,
                                    &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 && prop) {
            if (nitems >= 1) active = *(RsWindow *)prop;
            x11->XFree(prop);
        }
        if (active != 0 && active != root) {
            RsXWindowAttributes wa;
            if (x11->XGetWindowAttributes(dpy, active, &wa) && wa.map_state == 2 &&
                wa.width >= 16 && wa.height >= 16) {
                c = capture_x11_drawable_ex(x11, dpy, active, wa.visual, wa.depth,
                                            0, 0, wa.width, wa.height, "FullScreen", NULL);
            }
        }
    }
    if (!c) {
        rs_linux_set_last_error("X11 fullscreen capture failed on display '%s'",
                                rs_x11_display_name() ? rs_x11_display_name() : "");
        x11->XCloseDisplay(dpy);
        return 0;
    }
    x11->XCloseDisplay(dpy);
    if (out_rect && out_rect_len >= 4) {
        out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = (int32_t)c->w; out_rect[3] = (int32_t)c->h;
    }
    return (uint64_t)(uintptr_t)c;
}

uint64_t rs_capture_active_window(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (dpy) {
        int scr = x11->XDefaultScreen(dpy);
        RsWindow root = x11->XRootWindow(dpy, scr);
        RsAtom net_active = x11->XInternAtom(dpy, "_NET_ACTIVE_WINDOW", 0);
        RsAtom actual_type = 0;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        RsWindow active = 0;
        if (x11->XGetWindowProperty(dpy, root, net_active, 0, 1, 0, 0,
                                    &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 && prop) {
            if (nitems >= 1) active = *(RsWindow *)prop;
            x11->XFree(prop);
        }
        if (active != 0 && active != root) {
            RsXWindowAttributes wa;
            int rx = 0, ry = 0;
            RsWindow child = 0;
            if (x11->XGetWindowAttributes(dpy, active, &wa) &&
                x11->XTranslateCoordinates(dpy, active, root, 0, 0, &rx, &ry, &child) &&
                wa.width >= 16 && wa.height >= 16) {
                if (out_rect && out_rect_len >= 4) {
                    out_rect[0] = rx; out_rect[1] = ry; out_rect[2] = wa.width; out_rect[3] = wa.height;
                }
                RsCapture *c = capture_x11_drawable_ex(x11, dpy, root,
                                                       x11->XDefaultVisual(dpy, scr),
                                                       x11->XDefaultDepth(dpy, scr),
                                                       rx, ry, wa.width, wa.height, "Window", NULL);
                if (!c && wa.map_state == 2) {
                    c = capture_x11_drawable_ex(x11, dpy, active, wa.visual, wa.depth,
                                                0, 0, wa.width, wa.height, "Window", NULL);
                }
                x11->XCloseDisplay(dpy);
                if (c) return (uint64_t)(uintptr_t)c;
                return 0;
            }
        }
        x11->XCloseDisplay(dpy);
    }
    return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
}

// ============================================================================
// X11 Window Hover List Snapshot (for Hover Window Snap!)
// ============================================================================
typedef struct {
    int x, y, w, h;
} XWinRect;

static int snapshot_x11_windows(RsX11Api *x11, RsDisplay *dpy, RsWindow root, XWinRect *out, int cap) {
    RsAtom stacking = x11->XInternAtom(dpy, "_NET_CLIENT_LIST_STACKING", 0);
    RsAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    if (x11->XGetWindowProperty(dpy, root, stacking, 0, 256, 0, 0,
                                &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) != 0 || !prop) {
        return 0;
    }
    RsWindow *wins = (RsWindow *)prop;
    int count = 0;
    // Stacking order is bottom-to-top, so iterate from top-most down!
    for (long i = (long)nitems - 1; i >= 0 && count < cap; i--) {
        RsXWindowAttributes wa;
        int rx = 0, ry = 0;
        RsWindow child = 0;
        rs_x11_err_reset();
        if (x11->XGetWindowAttributes(dpy, wins[i], &wa) && !rs_x11_err_seen() &&
            wa.map_state == 2 /* IsViewable */ && wa.width >= 24 && wa.height >= 24 &&
            x11->XTranslateCoordinates(dpy, wins[i], root, 0, 0, &rx, &ry, &child)) {
            out[count].x = rx;
            out[count].y = ry;
            out[count].w = wa.width;
            out[count].h = wa.height;
            count++;
        }
    }
    x11->XFree(prop);
    return count;
}

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    size_t hlen = strlen(hay);
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        for (; j < nlen; j++) {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
            if (a != b) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

static int get_x11_win_title(RsX11Api *x11, RsDisplay *dpy, RsWindow win, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    RsAtom net_wm_name = x11->XInternAtom(dpy, "_NET_WM_NAME", 0);
    RsAtom wm_name     = x11->XInternAtom(dpy, "WM_NAME", 0);
    RsAtom wm_class    = x11->XInternAtom(dpy, "WM_CLASS", 0);
    RsAtom utf8_str    = x11->XInternAtom(dpy, "UTF8_STRING", 0);
    RsAtom props[3]    = { net_wm_name, wm_name, wm_class };
    for (int pi = 0; pi < 3; pi++) {
        RsAtom actual_type = 0;
        int actual_fmt = 0;
        unsigned long nitems = 0, bytes_after = 0;
        unsigned char *prop = NULL;
        rs_x11_err_reset();
        if (x11->XGetWindowProperty(dpy, win, props[pi], 0, 128, 0, pi == 0 ? utf8_str : 0,
                                    &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 && prop) {
            if (nitems > 0 && actual_fmt == 8) {
                const char *src = (const char *)prop;
                size_t slen = (size_t)nitems;
                if (pi == 2) {
                    // WM_CLASS is "instance\0class\0" — pick non-empty class or instance
                    size_t first_len = strnlen(src, slen);
                    if (first_len + 1 < slen && src[first_len + 1] != '\0') {
                        src = src + first_len + 1;
                        slen = strnlen(src, slen - first_len - 1);
                    } else {
                        slen = first_len;
                    }
                } else {
                    slen = strnlen(src, slen);
                }
                if (slen > 0) {
                    size_t n = slen < cap - 1 ? slen : cap - 1;
                    memcpy(out, src, n);
                    out[n] = '\0';
                    x11->XFree(prop);
                    return (int)n;
                }
            }
            x11->XFree(prop);
        }
    }
    return 0;
}

static uint32_t get_x11_win_pid(RsX11Api *x11, RsDisplay *dpy, RsWindow win) {
    RsAtom net_pid = x11->XInternAtom(dpy, "_NET_WM_PID", 0);
    RsAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    uint32_t pid = 0;
    rs_x11_err_reset();
    if (x11->XGetWindowProperty(dpy, win, net_pid, 0, 1, 0, 0,
                                &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 && prop) {
        if (nitems >= 1 && actual_fmt == 32) {
            pid = (uint32_t)(*(unsigned long *)prop);
        }
        x11->XFree(prop);
    }
    return pid;
}

static void get_linux_proc_name(uint32_t pid, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (pid == 0) return;
    char ppath[64];
    snprintf(ppath, sizeof(ppath), "/proc/%u/comm", pid);
    FILE *f = fopen(ppath, "r");
    if (!f) return;
    if (fgets(out, (int)cap, f)) {
        for (size_t i = 0; out[i] != '\0'; i++) {
            if (out[i] == '\n' || out[i] == '\r' || out[i] == '\t') {
                out[i] = '\0';
                break;
            }
        }
    }
    fclose(f);
}

static void collect_x11_tree_recursive(RsX11Api *x11, RsDisplay *dpy, RsWindow parent,
                                       RsWindow *out, size_t *count, size_t cap, int depth) {
    if (!x11->XQueryTree || depth > 6 || *count >= cap) return;
    RsWindow r_ret = 0, p_ret = 0;
    RsWindow *children = NULL;
    unsigned int nchildren = 0;
    rs_x11_err_reset();
    if (!x11->XQueryTree(dpy, parent, &r_ret, &p_ret, &children, &nchildren) || rs_x11_err_seen() || !children) {
        if (children) x11->XFree(children);
        return;
    }
    // Iterate top-most down in stacking order
    for (long i = (long)nchildren - 1; i >= 0 && *count < cap; i--) {
        RsWindow ch = children[i];
        int dup = 0;
        for (size_t j = 0; j < *count; j++) {
            if (out[j] == ch) { dup = 1; break; }
        }
        if (!dup) out[(*count)++] = ch;
        collect_x11_tree_recursive(x11, dpy, ch, out, count, cap, depth + 1);
    }
    x11->XFree(children);
}

static size_t collect_x11_candidates(RsX11Api *x11, RsDisplay *dpy, RsWindow root,
                                     RsWindow *out, size_t cap, int include_tree_fallback) {
    size_t count = 0;
    RsAtom stacking = x11->XInternAtom(dpy, "_NET_CLIENT_LIST_STACKING", 0);
    RsAtom actual_type = 0;
    int actual_fmt = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *prop = NULL;
    rs_x11_err_reset();
    if (x11->XGetWindowProperty(dpy, root, stacking, 0, 512, 0, 0,
                                &actual_type, &actual_fmt, &nitems, &bytes_after, &prop) == 0 && prop) {
        RsWindow *wins = (RsWindow *)prop;
        for (long i = (long)nitems - 1; i >= 0 && count < cap; i--) {
            out[count++] = wins[i];
        }
        x11->XFree(prop);
    }
    if (count == 0 || include_tree_fallback) {
        collect_x11_tree_recursive(x11, dpy, root, out, &count, cap, 0);
    }
    return count;
}

static int parse_hex_xid(const char *s, RsWindow *out_wid) {
    if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X') || s[2] == '\0') return 0;
    char *end = NULL;
    unsigned long v = strtoul(s + 2, &end, 16);
    if (!end || *end != '\0' || v == 0UL) return 0;
    if (out_wid) *out_wid = (RsWindow)v;
    return 1;
}

uint64_t rs_capture_window_hwnd(uint64_t hwnd, int32_t include_cursor,
                                int32_t *out_rect, size_t out_rect_len,
                                int32_t *out_method, size_t out_method_len) {
    (void)include_cursor;
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_X11;
    if (hwnd == 0) {
        rs_linux_set_last_error("Invalid X11 window id 0");
        return 0;
    }
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return 0;

    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);
    RsWindow win = (RsWindow)hwnd;

    RsXWindowAttributes wa;
    rs_x11_err_reset();
    if (!x11->XGetWindowAttributes(dpy, win, &wa) || rs_x11_err_seen()) {
        rs_linux_set_last_error("X11 window 0x%lx no longer exists", (unsigned long)win);
        x11->XCloseDisplay(dpy);
        return 0;
    }
    if (wa.map_state != 2) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        rs_linux_set_last_error("X11 window 0x%lx is minimized or not viewable", (unsigned long)win);
        x11->XCloseDisplay(dpy);
        return 0;
    }
    if (wa.width <= 0 || wa.height <= 0) {
        rs_linux_set_last_error("X11 window 0x%lx has empty geometry (%dx%d)", (unsigned long)win, wa.width, wa.height);
        x11->XCloseDisplay(dpy);
        return 0;
    }

    int rx = 0, ry = 0;
    RsWindow child = 0;
    x11->XTranslateCoordinates(dpy, win, root, 0, 0, &rx, &ry, &child);
    char title[256];
    get_x11_win_title(x11, dpy, win, title, sizeof(title));
    const char *use_title = title[0] ? title : "Window";

    int32_t method = RS_CAP_METHOD_X11;
    RsCapture *c = NULL;

    // 1. If XComposite has redirected this window (composited desktop such as :0), grab its offscreen Pixmap directly
    if (x11->comp_loaded && x11->XFreePixmap) {
        int evb = 0, errb = 0;
        if (x11->XCompositeQueryExtension(dpy, &evb, &errb)) {
            rs_x11_err_reset();
            RsXID pix = x11->XCompositeNameWindowPixmap(dpy, win);
            x11->XSync(dpy, 0);
            if (pix != 0 && !rs_x11_err_seen()) {
                RsWindow p_root = 0;
                int px = 0, py = 0;
                unsigned int pw = (unsigned int)wa.width, ph = (unsigned int)wa.height, pbw = 0, pdepth = (unsigned int)wa.depth;
                if (x11->XGetGeometry) {
                    rs_x11_err_reset();
                    if (!x11->XGetGeometry(dpy, pix, &p_root, &px, &py, &pw, &ph, &pbw, &pdepth) || rs_x11_err_seen()) {
                        pw = (unsigned int)wa.width; ph = (unsigned int)wa.height; pdepth = (unsigned int)wa.depth;
                    }
                }
                if (pw > 0 && ph > 0) {
                    c = capture_x11_drawable_ex(x11, dpy, pix, wa.visual, (int)pdepth,
                                                0, 0, (int)pw, (int)ph, use_title, &method);
                }
                x11->XFreePixmap(dpy, pix);
            }
        }
    }

    // 2. Direct target-window drawable capture (XShmGetImage -> XGetImage; never captures the full desktop!)
    if (!c) {
        c = capture_x11_drawable_ex(x11, dpy, win, wa.visual, wa.depth,
                                    0, 0, wa.width, wa.height, use_title, &method);
    }

    // 3. If partially offscreen on non-composited X11 caused BadMatch, capture visible sub-rect of the window drawable
    if (!c) {
        int vx0 = rx < 0 ? -rx : 0;
        int vy0 = ry < 0 ? -ry : 0;
        int vx1 = (rx + wa.width > sw) ? (sw - rx) : wa.width;
        int vy1 = (ry + wa.height > sh) ? (sh - ry) : wa.height;
        if (vx1 > vx0 && vy1 > vy0) {
            c = capture_x11_drawable_ex(x11, dpy, win, wa.visual, wa.depth,
                                        vx0, vy0, vx1 - vx0, vy1 - vy0, use_title, &method);
            if (c) {
                rx += vx0;
                ry += vy0;
            }
        }
    }

    if (!c) {
        rs_linux_set_last_error("Failed to capture X11 window 0x%lx ('%s') on display '%s'",
                                (unsigned long)win, use_title,
                                rs_x11_display_name() ? rs_x11_display_name() : "");
        x11->XCloseDisplay(dpy);
        return 0;
    }

    x11->XCloseDisplay(dpy);
    if (out_method && out_method_len >= 1) out_method[0] = method;
    if (out_rect && out_rect_len >= 4) {
        out_rect[0] = rx; out_rect[1] = ry; out_rect[2] = (int32_t)c->w; out_rect[3] = (int32_t)c->h;
    }
    return (uint64_t)(uintptr_t)c;
}

int32_t rs_find_window_target(const uint8_t *query_utf8, size_t query_len,
                              int32_t *out_rect, size_t out_rect_len,
                              uint64_t *out_hwnd, size_t out_hwnd_len,
                              uint8_t *out_title, size_t out_title_cap) {
    if (!query_utf8 || query_len == 0 || !out_rect || out_rect_len < 4) return 0;
    if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = 0;
    char q[256];
    size_t qn = query_len < sizeof(q) - 1 ? query_len : sizeof(q) - 1;
    memcpy(q, query_utf8, qn);
    q[qn] = '\0';

    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return 0;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);

    // Direct hex XID target support (e.g. --shot-window 0x2a00003)
    RsWindow direct_wid = 0;
    if (parse_hex_xid(q, &direct_wid)) {
        RsXWindowAttributes wa;
        rs_x11_err_reset();
        if (!x11->XGetWindowAttributes(dpy, direct_wid, &wa) || rs_x11_err_seen()) {
            rs_linux_set_last_error("X11 window %s not found on display '%s'",
                                    q, rs_x11_display_name() ? rs_x11_display_name() : "");
            x11->XCloseDisplay(dpy);
            return 0;
        }
        char title[256];
        int tlen = get_x11_win_title(x11, dpy, direct_wid, title, sizeof(title));
        if (tlen <= 0) {
            tlen = snprintf(title, sizeof(title), "%s", q);
        }
        if (wa.map_state != 2) {
            out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = 0; out_rect[3] = 0;
            if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)direct_wid;
            if (out_title && out_title_cap > 0) {
                size_t cn = (size_t)tlen < out_title_cap ? (size_t)tlen : out_title_cap;
                memcpy(out_title, title, cn);
                x11->XCloseDisplay(dpy);
                return cn > 0 ? -(int32_t)cn : -1;
            }
            x11->XCloseDisplay(dpy);
            return -1;
        }
        int rx = 0, ry = 0;
        RsWindow child = 0;
        x11->XTranslateCoordinates(dpy, direct_wid, root, 0, 0, &rx, &ry, &child);
        out_rect[0] = rx; out_rect[1] = ry; out_rect[2] = wa.width; out_rect[3] = wa.height;
        if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)direct_wid;
        int32_t ret = 1;
        if (out_title && out_title_cap > 0) {
            size_t cn = (size_t)tlen < out_title_cap ? (size_t)tlen : out_title_cap;
            memcpy(out_title, title, cn);
            ret = (int32_t)cn;
        }
        x11->XCloseDisplay(dpy);
        return ret;
    }

    RsWindow *cands = (RsWindow *)malloc(sizeof(RsWindow) * 1024);
    if (!cands) { x11->XCloseDisplay(dpy); return 0; }
    size_t ncands = collect_x11_candidates(x11, dpy, root, cands, 1024, 1);

    int32_t matched = 0;
    int has_min = 0;
    char min_title[256];
    RsWindow min_win = 0;
    min_title[0] = '\0';

    for (size_t i = 0; i < ncands; i++) {
        char title[256];
        int tlen = get_x11_win_title(x11, dpy, cands[i], title, sizeof(title));
        if (tlen <= 0 || !str_contains_ci(title, q)) continue;
        RsXWindowAttributes wa;
        int rx = 0, ry = 0;
        RsWindow child = 0;
        rs_x11_err_reset();
        if (!x11->XGetWindowAttributes(dpy, cands[i], &wa) || rs_x11_err_seen()) continue;
        if (wa.c_class != RS_X_INPUT_OUTPUT) continue;
        if (wa.map_state != 2) {
            if (!has_min) {
                has_min = 1;
                min_win = cands[i];
                strncpy(min_title, title, sizeof(min_title) - 1);
                min_title[sizeof(min_title) - 1] = '\0';
            }
            continue;
        }
        if (wa.width >= 16 && wa.height >= 16 &&
            x11->XTranslateCoordinates(dpy, cands[i], root, 0, 0, &rx, &ry, &child)) {
            out_rect[0] = rx; out_rect[1] = ry; out_rect[2] = wa.width; out_rect[3] = wa.height;
            if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)cands[i];
            if (out_title && out_title_cap > 0) {
                size_t cn = (size_t)tlen < out_title_cap ? (size_t)tlen : out_title_cap;
                memcpy(out_title, title, cn);
                matched = (int32_t)cn;
            } else {
                matched = 1;
            }
            break;
        }
    }
    free(cands);
    x11->XCloseDisplay(dpy);
    if (matched > 0) return matched;
    if (has_min) {
        out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = 0; out_rect[3] = 0;
        if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)min_win;
        if (out_title && out_title_cap > 0) {
            size_t cn = strlen(min_title);
            if (cn > out_title_cap) cn = out_title_cap;
            memcpy(out_title, min_title, cn);
            return cn > 0 ? -(int32_t)cn : -1;
        }
        return -1;
    }
    return 0;
}

int32_t rs_find_window_rect(const uint8_t *query_utf8, size_t query_len,
                            int32_t *out_rect, size_t out_rect_len,
                            uint8_t *out_title, size_t out_title_cap) {
    uint64_t hwnd = 0;
    int32_t r = rs_find_window_target(query_utf8, query_len, out_rect, out_rect_len, &hwnd, 1, out_title, out_title_cap);
    return (r > 0) ? r : 0;
}

int32_t rs_list_windows(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return -1;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);

    typedef struct { int x, y, w, h; char proc[128]; char title[256]; } SeenXWin;
    SeenXWin *seen = (SeenXWin *)calloc(256, sizeof(SeenXWin));
    size_t seen_n = 0;

    RsWindow *cands = (RsWindow *)malloc(sizeof(RsWindow) * 1024);
    size_t ncands = cands ? collect_x11_candidates(x11, dpy, root, cands, 1024, 0) : 0;

    size_t len = 0;
    for (size_t i = 0; i < ncands; i++) {
        char title[256];
        int tlen = get_x11_win_title(x11, dpy, cands[i], title, sizeof(title));
        if (tlen <= 0) continue;
        RsXWindowAttributes wa;
        int rx = 0, ry = 0;
        RsWindow child = 0;
        rs_x11_err_reset();
        if (x11->XGetWindowAttributes(dpy, cands[i], &wa) && !rs_x11_err_seen() &&
            wa.c_class == RS_X_INPUT_OUTPUT && wa.map_state == 2 &&
            wa.width >= 32 && wa.height >= 32 &&
            x11->XTranslateCoordinates(dpy, cands[i], root, 0, 0, &rx, &ry, &child)) {
            for (int k = 0; title[k] != '\0'; k++) {
                if (title[k] == '\t' || title[k] == '\r' || title[k] == '\n') title[k] = ' ';
            }
            uint32_t pid = get_x11_win_pid(x11, dpy, cands[i]);
            char proc[128];
            get_linux_proc_name(pid, proc, sizeof(proc));
            int dup = 0;
            if (seen) {
                for (size_t s = 0; s < seen_n; s++) {
                    if (seen[s].x == rx && seen[s].y == ry && seen[s].w == wa.width && seen[s].h == wa.height &&
                        strcmp(seen[s].proc, proc) == 0 && strcmp(seen[s].title, title) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup && seen_n < 256) {
                    seen[seen_n].x = rx; seen[seen_n].y = ry;
                    seen[seen_n].w = wa.width; seen[seen_n].h = wa.height;
                    strncpy(seen[seen_n].proc, proc, sizeof(seen[seen_n].proc) - 1);
                    strncpy(seen[seen_n].title, title, sizeof(seen[seen_n].title) - 1);
                    seen_n++;
                }
            }
            if (dup) continue;
            char line[512];
            int ln = snprintf(line, sizeof(line), "%d,%d,%d,%d\t%u\t%s\t%s\n",
                              rx, ry, wa.width, wa.height, pid, proc, title);
            if (ln > 0 && len + (size_t)ln < out_cap) {
                memcpy(out_buf + len, line, (size_t)ln);
                len += (size_t)ln;
            }
        }
    }
    free(cands);
    free(seen);
    x11->XCloseDisplay(dpy);
    return (int32_t)len;
}

// ============================================================================
// Interactive Frozen-Screen Region Capture (X11 + 8x Loupe + Eyedropper + Snap)
// ============================================================================

uint64_t rs_capture_region_interactive(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    (void)include_cursor;
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return 0;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);

    XWinRect xwins[64];
    int n_xwins = snapshot_x11_windows(x11, dpy, root, xwins, 64);

    RsCapture *full = capture_x11_rect(0, 0, sw, sh, "Region");
    if (!full) { x11->XCloseDisplay(dpy); return 0; }

    size_t npx = (size_t)sw * (size_t)sh;
    uint32_t *bright = (uint32_t *)malloc(npx * 4);
    uint32_t *dimmed = (uint32_t *)malloc(npx * 4);
    uint32_t *frame  = (uint32_t *)malloc(npx * 4);
    if (!bright || !dimmed || !frame) {
        free(bright); free(dimmed); free(frame);
        rs_cap_free((uint64_t)(uintptr_t)full);
        x11->XCloseDisplay(dpy);
        return 0;
    }
    for (size_t i = 0; i < npx; i++) {
        uint32_t r = full->rgba[i * 4 + 0];
        uint32_t g = full->rgba[i * 4 + 1];
        uint32_t b = full->rgba[i * 4 + 2];
        bright[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        dimmed[i] = 0xFF000000u | ((r >> 1) << 16) | ((g >> 1) << 8) | (b >> 1);
    }

    RsXSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = 1;
    swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_KEY_PRESS_MASK | RS_X_BUTTON_PRESS_MASK |
                     RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK;
    RsWindow win = x11->XCreateWindow(dpy, root, 0, 0, (unsigned int)sw, (unsigned int)sh, 0,
                                      x11->XDefaultDepth(dpy, scr), RS_X_INPUT_OUTPUT,
                                      x11->XDefaultVisual(dpy, scr),
                                      RS_X_CW_OVERRIDE_REDIR | RS_X_CW_EVENT_MASK, &swa);
    RsCursor cur = x11->XCreateFontCursor(dpy, 34); // XC_crosshair
    if (cur) x11->XDefineCursor(dpy, win, cur);
    x11->XMapRaised(dpy, win);
    x11->XGrabKeyboard(dpy, win, 1, RS_X_GRAB_MODE_ASYNC, RS_X_GRAB_MODE_ASYNC, RS_X_CURRENT_TIME);
    x11->XGrabPointer(dpy, win, 1, RS_X_BUTTON_PRESS_MASK | RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK,
                      RS_X_GRAB_MODE_ASYNC, RS_X_GRAB_MODE_ASYNC, win, cur, RS_X_CURRENT_TIME);

    RsGC gc = x11->XDefaultGC(dpy, scr);
    RsXImage *ximg = x11->XCreateImage(dpy, x11->XDefaultVisual(dpy, scr),
                                       (unsigned int)x11->XDefaultDepth(dpy, scr),
                                       RS_X_ZPIXMAP, 0, (char *)frame, (unsigned int)sw, (unsigned int)sh, 32, sw * 4);

    int mx = sw / 2, my = sh / 2;
    RsWindow rr, cr; int rx, ry, wx, wy; unsigned int mask;
    if (x11->XQueryPointer(dpy, root, &rr, &cr, &rx, &ry, &wx, &wy, &mask)) { mx = rx; my = ry; }

    int dragging = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0, accepted = 0, done = 0;
    int dirty = 1;
    int hover_idx = -1;

    while (!done) {
        hover_idx = -1;
        if (!dragging) {
            for (int i = 0; i < n_xwins; i++) {
                if (mx >= xwins[i].x && mx < xwins[i].x + xwins[i].w &&
                    my >= xwins[i].y && my < xwins[i].y + xwins[i].h) {
                    hover_idx = i;
                    break;
                }
            }
        }

        if (dirty && ximg) {
            memcpy(frame, dimmed, npx * 4);
            int sel_l = 0, sel_t = 0, sel_r = 0, sel_b = 0, has_sel = 0;
            if (dragging) {
                sel_l = x0 < x1 ? x0 : x1; sel_r = x0 > x1 ? x0 : x1;
                sel_t = y0 < y1 ? y0 : y1; sel_b = y0 > y1 ? y0 : y1;
                if (sel_r - sel_l >= 2 && sel_b - sel_t >= 2) has_sel = 1;
            } else if (hover_idx >= 0) {
                sel_l = xwins[hover_idx].x;
                sel_t = xwins[hover_idx].y;
                sel_r = sel_l + xwins[hover_idx].w;
                sel_b = sel_t + xwins[hover_idx].h;
                has_sel = 1;
            }
            if (has_sel) {
                if (sel_l < 0) sel_l = 0;
                if (sel_t < 0) sel_t = 0;
                if (sel_r > sw) sel_r = sw;
                if (sel_b > sh) sel_b = sh;
                for (int y = sel_t; y < sel_b; y++) {
                    memcpy(frame + (size_t)y * (size_t)sw + sel_l,
                           bright + (size_t)y * (size_t)sw + sel_l,
                           (size_t)(sel_r - sel_l) * 4);
                }
                ov_stroke_rect(frame, sw, sh, sel_l, sel_t, sel_r - sel_l, sel_b - sel_t, 2,
                               dragging ? 0xFFF5163Au : 0xFFFF5A73u);
                char dim_s[48];
                snprintf(dim_s, sizeof(dim_s), "%d X %d", sel_r - sel_l, sel_b - sel_t);
                int pw = (int)strlen(dim_s) * 12 + 16;
                int ph = 24;
                int px = sel_l, py = sel_t - ph - 6;
                if (py < 6) py = sel_t + 6;
                if (px + pw > sw - 6) px = sw - pw - 6;
                ov_fill_rect(frame, sw, sh, px, py, pw, ph, 0xFF0E0E14u);
                ov_stroke_rect(frame, sw, sh, px, py, pw, ph, 1, 0xFFF5163Au);
                ov_draw_text(frame, sw, sh, px + 8, py + 5, dim_s, 2, 0xFFF8F8FCu);
            }

            // Crimson crosshair lines
            uint32_t ch_col = 0xFFE62044u;
            if (my >= 0 && my < sh) {
                for (int x = 0; x < sw; x++) frame[(size_t)my * (size_t)sw + x] = ch_col;
            }
            if (mx >= 0 && mx < sw) {
                for (int y = 0; y < sh; y++) frame[(size_t)y * (size_t)sw + mx] = ch_col;
            }

            // 8x Pixel Magnifier Loupe + #RRGGBB Hex Readout
            const int zoom = 8, sample_n = 17, loupe_sz = sample_n * zoom, info_h = 44;
            const int box_w = loupe_sz + 12, box_h = loupe_sz + info_h + 8;
            int lx = mx + 24, ly = my + 24;
            if (lx + box_w > sw - 8) lx = mx - box_w - 24;
            if (ly + box_h > sh - 8) ly = my - box_h - 24;
            if (lx < 6) lx = 6;
            if (ly < 6) ly = 6;

            ov_fill_rect(frame, sw, sh, lx, ly, box_w, box_h, 0xFF0C0C12u);
            ov_stroke_rect(frame, sw, sh, lx, ly, box_w, box_h, 1, 0xFFF5163Au);
            for (int sy = 0; sy < sample_n; sy++) {
                int src_y = my - sample_n / 2 + sy;
                for (int sx = 0; sx < sample_n; sx++) {
                    int src_x = mx - sample_n / 2 + sx;
                    uint32_t cpx = 0xFF000000u;
                    if (src_x >= 0 && src_x < sw && src_y >= 0 && src_y < sh) {
                        cpx = bright[(size_t)src_y * (size_t)sw + (size_t)src_x];
                    }
                    ov_fill_rect(frame, sw, sh, lx + 6 + sx * zoom, ly + 4 + sy * zoom, zoom, zoom, cpx);
                }
            }
            int rcx = lx + 6 + (sample_n / 2) * zoom;
            int rcy = ly + 4 + (sample_n / 2) * zoom;
            ov_stroke_rect(frame, sw, sh, rcx - 1, rcy - 1, zoom + 2, zoom + 2, 2, 0xFFF5163Au);

            uint32_t cur_px = (mx >= 0 && mx < sw && my >= 0 && my < sh) ? bright[(size_t)my * (size_t)sw + (size_t)mx] : 0;
            uint8_t pr = (uint8_t)((cur_px >> 16) & 255u);
            uint8_t pg = (uint8_t)((cur_px >> 8) & 255u);
            uint8_t pb = (uint8_t)(cur_px & 255u);
            ov_fill_rect(frame, sw, sh, lx + 8, ly + loupe_sz + 10, 16, 16, cur_px);
            char hex_s[32];
            snprintf(hex_s, sizeof(hex_s), "#%02X%02X%02X", pr, pg, pb);
            ov_draw_text(frame, sw, sh, lx + 30, ly + loupe_sz + 11, hex_s, 2, 0xFFF2F2F8u);
            char xy_s[48];
            snprintf(xy_s, sizeof(xy_s), "%d,%d [C]HEX", mx, my);
            ov_draw_text(frame, sw, sh, lx + 8, ly + loupe_sz + 32, xy_s, 1, 0xFF9696A8u);

            x11->XPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned int)sw, (unsigned int)sh);
            x11->XFlush(dpy);
            dirty = 0;
        }

        RsXEvent ev;
        x11->XNextEvent(dpy, &ev);
        do {
            if (ev.type == RS_X_EV_EXPOSE) {
                dirty = 1;
            } else if (ev.type == RS_X_EV_MOTION_NOTIFY) {
                mx = ev.xmotion.x; my = ev.xmotion.y;
                if (dragging) { x1 = mx; y1 = my; }
                dirty = 1;
            } else if (ev.type == RS_X_EV_BUTTON_PRESS) {
                if (ev.xbutton.keycode_or_button == 3) { done = 1; break; }
                if (ev.xbutton.keycode_or_button == 1) {
                    dragging = 1;
                    x0 = x1 = ev.xbutton.x;
                    y0 = y1 = ev.xbutton.y;
                    dirty = 1;
                }
            } else if (ev.type == RS_X_EV_BUTTON_RELEASE) {
                if (ev.xbutton.keycode_or_button == 1 && dragging) {
                    x1 = ev.xbutton.x; y1 = ev.xbutton.y;
                    dragging = 0;
                    if (abs(x1 - x0) >= 4 && abs(y1 - y0) >= 4) {
                        accepted = 1;
                        done = 1;
                    } else if (hover_idx >= 0) {
                        x0 = xwins[hover_idx].x;
                        y0 = xwins[hover_idx].y;
                        x1 = x0 + xwins[hover_idx].w;
                        y1 = y0 + xwins[hover_idx].h;
                        accepted = 1;
                        done = 1;
                    }
                    break;
                }
            } else if (ev.type == RS_X_EV_KEY_PRESS) {
                RsKeySym ks = x11->XLookupKeysym(&ev.xkey, 0);
                if (ks == RS_XK_Escape) { done = 1; break; }
                if (ks == RS_XK_space && hover_idx >= 0 && !dragging) {
                    x0 = xwins[hover_idx].x;
                    y0 = xwins[hover_idx].y;
                    x1 = x0 + xwins[hover_idx].w;
                    y1 = y0 + xwins[hover_idx].h;
                    accepted = 1; done = 1; break;
                }
                if (ks == 'c' || ks == 'C') {
                    if (mx >= 0 && mx < sw && my >= 0 && my < sh) {
                        uint32_t cur_px = bright[(size_t)my * (size_t)sw + (size_t)mx];
                        char hex_s[16];
                        snprintf(hex_s, sizeof(hex_s), "#%02X%02X%02X",
                                 (unsigned)((cur_px >> 16) & 255u),
                                 (unsigned)((cur_px >> 8) & 255u),
                                 (unsigned)(cur_px & 255u));
                        copy_hex_x11_cmd(hex_s);
                    }
                    done = 1; break;
                }
                if (ks == RS_XK_Left || ks == RS_XK_Right || ks == RS_XK_Up || ks == RS_XK_Down) {
                    int step = (ev.xkey.state & RS_X_SHIFT_MASK) ? 10 : 1;
                    int dx = (ks == RS_XK_Right) ? step : ((ks == RS_XK_Left) ? -step : 0);
                    int dy = (ks == RS_XK_Down) ? step : ((ks == RS_XK_Up) ? -step : 0);
                    if (x11->XWarpPointer) {
                        x11->XWarpPointer(dpy, RS_X_NONE, RS_X_NONE, 0, 0, 0, 0, dx, dy);
                        x11->XFlush(dpy);
                    }
                }
            }
        } while (!done && x11->XPending(dpy) > 0 && (x11->XNextEvent(dpy, &ev), 1));
    }

    if (ximg) { ximg->data = NULL; ximg->f.destroy_image(ximg); }
    x11->XUngrabPointer(dpy, RS_X_CURRENT_TIME);
    x11->XUngrabKeyboard(dpy, RS_X_CURRENT_TIME);
    if (cur) x11->XFreeCursor(dpy, cur);
    x11->XDestroyWindow(dpy, win);
    x11->XSync(dpy, 0);
    x11->XCloseDisplay(dpy);
    free(bright); free(dimmed); free(frame);

    if (!accepted) { rs_cap_free((uint64_t)(uintptr_t)full); return 0; }
    int lx = x0 < x1 ? x0 : x1, rx2 = x0 > x1 ? x0 : x1;
    int ty = y0 < y1 ? y0 : y1, by = y0 > y1 ? y0 : y1;
    if (lx < 0) lx = 0;
    if (ty < 0) ty = 0;
    if (rx2 > sw) rx2 = sw;
    if (by > sh) by = sh;
    int rw = rx2 - lx, rh = by - ty;
    if (rw < 4 || rh < 4) { rs_cap_free((uint64_t)(uintptr_t)full); return 0; }

    RsCapture *sub = cap_alloc((uint32_t)rw, (uint32_t)rh, "Region");
    if (sub) {
        for (int y = 0; y < rh; y++) {
            memcpy(sub->rgba + (size_t)y * (size_t)rw * 4,
                   full->rgba + ((size_t)(ty + y) * (size_t)sw + (size_t)lx) * 4,
                   (size_t)rw * 4);
        }
        if (out_rect && out_rect_len >= 4) {
            out_rect[0] = lx; out_rect[1] = ty; out_rect[2] = rw; out_rect[3] = rh;
        }
    }
    rs_cap_free((uint64_t)(uintptr_t)full);
    return (uint64_t)(uintptr_t)sub;
}

int32_t rs_show_post_capture_menu(int32_t width, int32_t height) {
    (void)width; (void)height;
    return RS_DEST_EDITOR;
}

int32_t rs_select_region_rect(int32_t *out_rect, size_t out_rect_len) {
    if (!out_rect || out_rect_len < 4) return 0;
    uint64_t h = rs_capture_region_interactive(0, out_rect, out_rect_len);
    if (h == 0) return 0;
    rs_cap_free(h);
    return (out_rect[2] >= 16 && out_rect[3] >= 16) ? 1 : 0;
}

int32_t rs_bench_region_overlay(double *out_ms, size_t out_len) {
    if (!out_ms || out_len < 3) return 0;
    double t0 = now_ms();
    RsCapture *c = capture_x11_rect(0, 0, 0, 0, "Bench");
    double t1 = now_ms();
    if (c) rs_cap_free((uint64_t)(uintptr_t)c);
    // Report the honest end-to-end XGetImage freeze duration (no fabricated multiplier!)
    out_ms[0] = t1 - t0;
    out_ms[1] = t1 - t0;
    out_ms[2] = t1 - t0;
    return 1;
}

// ============================================================================
// Floating Pin-to-Screen Always-on-Top X11 Window (Cursor-Positioned + Opacity)
// ============================================================================

typedef struct {
    uint32_t w;
    uint32_t h;
    uint32_t *bgra;
} PinArgs;

static volatile int g_pin_stop = 0;

static void set_x11_opacity(RsX11Api *x11, RsDisplay *dpy, RsWindow win, int alpha_pct) {
    RsAtom atom_op = x11->XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", 0);
    RsAtom atom_card = x11->XInternAtom(dpy, "CARDINAL", 0);
    uint32_t val = (uint32_t)(((uint64_t)alpha_pct * 0xFFFFFFFFULL) / 100ULL);
    x11->XChangeProperty(dpy, win, atom_op, atom_card, 32, RS_X_PROP_MODE_REPLACE,
                         (const unsigned char *)&val, 1);
}

static void *pin_thread(void *arg) {
    PinArgs *pa = (PinArgs *)arg;
    RsX11Api *x11 = rs_x11_api();
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) { free(pa->bgra); free(pa); return NULL; }
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);

    int px = 120, py = 120;
    RsWindow rr, cr; int rx, ry, wx, wy; unsigned int mask;
    if (x11->XQueryPointer(dpy, root, &rr, &cr, &rx, &ry, &wx, &wy, &mask)) {
        px = rx - (int)pa->w / 2;
        py = ry - (int)pa->h / 2;
        if (px + (int)pa->w > sw - 8) px = sw - (int)pa->w - 8;
        if (py + (int)pa->h > sh - 8) py = sh - (int)pa->h - 8;
        if (px < 8) px = 8;
        if (py < 8) py = 8;
    }

    RsXSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = 1;
    swa.border_pixel = 0xF5163AUL;
    swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_KEY_PRESS_MASK | RS_X_BUTTON_PRESS_MASK |
                     RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK;
    RsWindow win = x11->XCreateWindow(dpy, root, px, py, pa->w, pa->h, 2,
                                      x11->XDefaultDepth(dpy, scr), RS_X_INPUT_OUTPUT,
                                      x11->XDefaultVisual(dpy, scr),
                                      RS_X_CW_OVERRIDE_REDIR | RS_X_CW_BORDER_PIXEL | RS_X_CW_EVENT_MASK, &swa);
    x11->XMapRaised(dpy, win);
    RsGC gc = x11->XDefaultGC(dpy, scr);
    RsXImage *xi = x11->XCreateImage(dpy, x11->XDefaultVisual(dpy, scr),
                                     (unsigned int)x11->XDefaultDepth(dpy, scr),
                                     RS_X_ZPIXMAP, 0, (char *)pa->bgra, pa->w, pa->h, 32, (int)pa->w * 4);
    int drag = 0, dx = 0, dy = 0, alpha_pct = 100;
    while (!g_pin_stop) {
        if (x11->XPending(dpy) > 0) {
            RsXEvent ev;
            x11->XNextEvent(dpy, &ev);
            if (ev.type == RS_X_EV_EXPOSE && xi) {
                x11->XPutImage(dpy, win, gc, xi, 0, 0, 0, 0, pa->w, pa->h);
                x11->XFlush(dpy);
            } else if (ev.type == RS_X_EV_BUTTON_PRESS) {
                if (ev.xbutton.keycode_or_button == 3) break;
                if (ev.xbutton.keycode_or_button == 1) { drag = 1; dx = ev.xbutton.x; dy = ev.xbutton.y; }
                if (ev.xbutton.keycode_or_button == 4 || ev.xbutton.keycode_or_button == 5) {
                    alpha_pct += (ev.xbutton.keycode_or_button == 4) ? 10 : -10;
                    if (alpha_pct < 25) alpha_pct = 25;
                    if (alpha_pct > 100) alpha_pct = 100;
                    set_x11_opacity(x11, dpy, win, alpha_pct);
                    x11->XFlush(dpy);
                }
            } else if (ev.type == RS_X_EV_BUTTON_RELEASE) {
                drag = 0;
            } else if (ev.type == RS_X_EV_MOTION_NOTIFY && drag) {
                px = ev.xmotion.x_root - dx;
                py = ev.xmotion.y_root - dy;
                x11->XMoveWindow(dpy, win, px, py);
                x11->XFlush(dpy);
            } else if (ev.type == RS_X_EV_KEY_PRESS) {
                if (x11->XLookupKeysym(&ev.xkey, 0) == RS_XK_Escape) break;
            }
        } else {
            usleep(16000);
        }
    }
    if (xi) { xi->data = NULL; xi->f.destroy_image(xi); }
    x11->XDestroyWindow(dpy, win);
    x11->XCloseDisplay(dpy);
    free(pa->bgra);
    free(pa);
    return NULL;
}

int32_t rs_pin_spawn_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (!rgba || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;
    PinArgs *pa = (PinArgs *)calloc(1, sizeof(PinArgs));
    if (!pa) return 0;
    size_t npx = (size_t)w * (size_t)h;
    pa->bgra = (uint32_t *)malloc(npx * 4);
    if (!pa->bgra) { free(pa); return 0; }
    pa->w = w; pa->h = h;
    for (size_t i = 0; i < npx; i++) {
        pa->bgra[i] = 0xFF000000u | ((uint32_t)rgba[i * 4 + 0] << 16) |
                      ((uint32_t)rgba[i * 4 + 1] << 8) | (uint32_t)rgba[i * 4 + 2];
    }
    g_pin_stop = 0;
    pthread_t th;
    if (pthread_create(&th, NULL, pin_thread, pa) != 0) { free(pa->bgra); free(pa); return 0; }
    pthread_detach(th);
    return 1;
}

void rs_pin_close_all(void) {
    g_pin_stop = 1;
}
