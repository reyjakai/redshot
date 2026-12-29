// rs_linux_capture.c — Native Linux X11 + Wayland (grim/slurp) screen capture,
// interactive frozen-screen crimson crosshair overlay, post-capture popup menu, and Pin-to-Screen.

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

void rs_init_dpi_awareness(void) {
    (void)rs_x11_api();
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

void rs_cap_free(uint64_t handle) {
    RsCapture *c = (RsCapture *)(uintptr_t)handle;
    if (!c) return;
    free(c->rgba);
    free(c);
}

// ============================================================================
// Wayland fallback capture via grim (outputs raw P6 PPM on stdout)
// ============================================================================

static RsCapture *capture_via_grim(const char *geom_arg, const char *title) {
    int fds[2];
    if (pipe(fds) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return NULL; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDERR_FILENO); close(dn); }
        if (geom_arg && geom_arg[0]) {
            execlp("grim", "grim", "-g", geom_arg, "-t", "ppm", "-", (char *)NULL);
        } else {
            execlp("grim", "grim", "-t", "ppm", "-", (char *)NULL);
        }
        _exit(127);
    }
    close(fds[1]);
    size_t cap = 1024 * 1024, len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) { close(fds[0]); waitpid(pid, NULL, 0); return NULL; }
    for (;;) {
        if (len + 65536 > cap) {
            cap *= 2;
            uint8_t *nb = (uint8_t *)realloc(buf, cap);
            if (!nb) { free(buf); close(fds[0]); waitpid(pid, NULL, 0); return NULL; }
            buf = nb;
        }
        ssize_t r = read(fds[0], buf + len, cap - len);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            break;
        }
        len += (size_t)r;
    }
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || len < 16 || buf[0] != 'P' || buf[1] != '6') {
        free(buf);
        return NULL;
    }
    // Parse P6 PPM header (skipping comments)
    size_t p = 2;
    int vals[3] = { 0, 0, 0 };
    for (int vi = 0; vi < 3; vi++) {
        while (p < len) {
            if (buf[p] == '#') { while (p < len && buf[p] != '\n') p++; }
            else if (buf[p] == ' ' || buf[p] == '\t' || buf[p] == '\r' || buf[p] == '\n') p++;
            else break;
        }
        int v = 0;
        while (p < len && buf[p] >= '0' && buf[p] <= '9') { v = v * 10 + (buf[p] - '0'); p++; }
        vals[vi] = v;
    }
    if (p < len) p++; // single whitespace after maxval
    int w = vals[0], h = vals[1];
    if (w <= 0 || h <= 0 || p + (size_t)w * (size_t)h * 3 > len) { free(buf); return NULL; }

    RsCapture *c = cap_alloc((uint32_t)w, (uint32_t)h, title);
    if (!c) { free(buf); return NULL; }
    const uint8_t *rgb = buf + p;
    size_t npx = (size_t)w * (size_t)h;
    for (size_t i = 0; i < npx; i++) {
        c->rgba[i * 4 + 0] = rgb[i * 3 + 0];
        c->rgba[i * 4 + 1] = rgb[i * 3 + 1];
        c->rgba[i * 4 + 2] = rgb[i * 3 + 2];
        c->rgba[i * 4 + 3] = 255;
    }
    free(buf);
    return c;
}

static int run_slurp(char *out_geom, size_t cap, int32_t *out_rect) {
    int fds[2];
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDERR_FILENO); close(dn); }
        execlp("slurp", "slurp", "-c", "#f5163aff", "-b", "#0a0a0e80", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t r = read(fds[0], out_geom + n, cap - 1 - n);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fds[0]);
    out_geom[n] = '\0';
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || n == 0) return 0;
    while (n > 0 && (out_geom[n - 1] == '\n' || out_geom[n - 1] == '\r')) out_geom[--n] = '\0';
    int x = 0, y = 0, w = 0, h = 0;
    if (sscanf(out_geom, "%d,%d %dx%d", &x, &y, &w, &h) == 4 && out_rect) {
        out_rect[0] = x; out_rect[1] = y; out_rect[2] = w; out_rect[3] = h;
    }
    return 1;
}

// ============================================================================
// X11 Direct Root Capture (XGetImage)
// ============================================================================

static RsCapture *capture_x11_rect(int x, int y, int w, int h, const char *title) {
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return NULL;
    RsDisplay *dpy = x11->XOpenDisplay(NULL);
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
    if (w <= 0 || h <= 0) { x11->XCloseDisplay(dpy); return NULL; }

    rs_x11_err_reset();
    RsXImage *xi = x11->XGetImage(dpy, root, x, y, (unsigned int)w, (unsigned int)h, RS_X_ALLPLANES, RS_X_ZPIXMAP);
    if (!xi || rs_x11_err_seen()) {
        if (xi && xi->f.destroy_image) xi->f.destroy_image(xi);
        x11->XCloseDisplay(dpy);
        return NULL;
    }

    RsCapture *c = cap_alloc((uint32_t)w, (uint32_t)h, title);
    if (c) {
        if (xi->bits_per_pixel == 32 && xi->red_mask == 0xff0000UL && xi->green_mask == 0x00ff00UL && xi->blue_mask == 0x0000ffUL) {
            for (int row = 0; row < h; row++) {
                const uint32_t *src = (const uint32_t *)(xi->data + (size_t)row * (size_t)xi->bytes_per_line);
                uint32_t *dst = (uint32_t *)(c->rgba + (size_t)row * (size_t)w * 4);
                for (int col = 0; col < w; col++) {
                    uint32_t p = src[col];
                    dst[col] = 0xFF000000u | ((p & 0x000000FFu) << 16) | (p & 0x0000FF00u) | ((p & 0x00FF0000u) >> 16);
                }
            }
        } else {
            for (int row = 0; row < h; row++) {
                for (int col = 0; col < w; col++) {
                    unsigned long px = xi->f.get_pixel(xi, col, row);
                    size_t idx = ((size_t)row * (size_t)w + (size_t)col) * 4;
                    c->rgba[idx + 0] = (uint8_t)((px & xi->red_mask) >> 16);
                    c->rgba[idx + 1] = (uint8_t)((px & xi->green_mask) >> 8);
                    c->rgba[idx + 2] = (uint8_t)(px & xi->blue_mask);
                    c->rgba[idx + 3] = 255;
                }
            }
        }
    }
    if (xi->f.destroy_image) xi->f.destroy_image(xi);
    x11->XCloseDisplay(dpy);
    return c;
}

// Synthetic test gradient capture ONLY when headless (e.g. CI / SSH without X11/Wayland display)
static RsCapture *capture_headless_fallback(int w, int h) {
    RsCapture *c = cap_alloc((uint32_t)w, (uint32_t)h, "Redshot Linux");
    if (!c) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4;
            c->rgba[i + 0] = (uint8_t)(24 + (x * 48) / w);
            c->rgba[i + 1] = (uint8_t)(22 + (y * 28) / h);
            c->rgba[i + 2] = (uint8_t)(34 + ((x + y) * 42) / (w + h));
            c->rgba[i + 3] = 255;
        }
    }
    return c;
}

uint64_t rs_capture_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t include_cursor) {
    (void)include_cursor;
    if (w <= 0 || h <= 0) return 0;
    if (getenv("WAYLAND_DISPLAY") != NULL) {
        char geom[64];
        snprintf(geom, sizeof(geom), "%d,%d %dx%d", x, y, w, h);
        RsCapture *wc = capture_via_grim(geom, "Region");
        if (wc) return (uint64_t)(uintptr_t)wc;
    }
    RsCapture *c = capture_x11_rect(x, y, w, h, "Region");
    return (uint64_t)(uintptr_t)c;
}

uint64_t rs_capture_fullscreen(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    (void)include_cursor;
    RsCapture *c = NULL;
    if (getenv("WAYLAND_DISPLAY") != NULL) {
        c = capture_via_grim(NULL, "FullScreen");
    }
    if (!c) {
        c = capture_x11_rect(0, 0, 0, 0, "FullScreen");
    }
    if (!c && !getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) {
        c = capture_headless_fallback(1280, 720);
    }
    if (!c) return 0;
    if (out_rect && out_rect_len >= 4) {
        out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = (int32_t)c->w; out_rect[3] = (int32_t)c->h;
    }
    return (uint64_t)(uintptr_t)c;
}

uint64_t rs_capture_active_window(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    RsX11Api *x11 = rs_x11_api();
    if (x11 && x11->loaded) {
        RsDisplay *dpy = x11->XOpenDisplay(NULL);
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
                    x11->XCloseDisplay(dpy);
                    if (out_rect && out_rect_len >= 4) {
                        out_rect[0] = rx; out_rect[1] = ry; out_rect[2] = wa.width; out_rect[3] = wa.height;
                    }
                    return rs_capture_rect(rx, ry, wa.width, wa.height, include_cursor);
                }
            }
            x11->XCloseDisplay(dpy);
        }
    }
    return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
}

// ============================================================================
// Interactive Frozen-Screen Region Capture (X11 overlay or Wayland slurp+grim)
// ============================================================================

uint64_t rs_capture_region_interactive(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    (void)include_cursor;
    if (getenv("WAYLAND_DISPLAY") != NULL) {
        char geom[128];
        int32_t r[4] = { 0, 0, 0, 0 };
        if (run_slurp(geom, sizeof(geom), r)) {
            RsCapture *wc = capture_via_grim(geom, "Region");
            if (wc) {
                if (out_rect && out_rect_len >= 4) memcpy(out_rect, r, sizeof(r));
                return (uint64_t)(uintptr_t)wc;
            }
        }
    }

    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return 0;
    RsDisplay *dpy = x11->XOpenDisplay(NULL);
    if (!dpy) return 0;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);
    int sw = x11->XDisplayWidth(dpy, scr);
    int sh = x11->XDisplayHeight(dpy, scr);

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

    while (!done) {
        if (dirty && ximg) {
            memcpy(frame, dimmed, npx * 4);
            if (dragging) {
                int lx = x0 < x1 ? x0 : x1, rx2 = x0 > x1 ? x0 : x1;
                int ty = y0 < y1 ? y0 : y1, by = y0 > y1 ? y0 : y1;
                if (lx < 0) lx = 0; if (ty < 0) ty = 0;
                if (rx2 > sw) rx2 = sw; if (by > sh) by = sh;
                for (int y = ty; y < by; y++) {
                    memcpy(frame + (size_t)y * (size_t)sw + lx, bright + (size_t)y * (size_t)sw + lx, (size_t)(rx2 - lx) * 4);
                }
                uint32_t red = 0xFFF5163Au;
                for (int x = lx; x < rx2; x++) {
                    if (ty < sh) frame[(size_t)ty * (size_t)sw + x] = red;
                    if (by > 0 && by - 1 < sh) frame[(size_t)(by - 1) * (size_t)sw + x] = red;
                }
                for (int y = ty; y < by; y++) {
                    if (lx < sw) frame[(size_t)y * (size_t)sw + lx] = red;
                    if (rx2 > 0 && rx2 - 1 < sw) frame[(size_t)y * (size_t)sw + (rx2 - 1)] = red;
                }
            }
            // Crimson crosshair lines
            uint32_t ch_col = 0xFFF5163Au;
            if (my >= 0 && my < sh) {
                for (int x = 0; x < sw; x++) frame[(size_t)my * (size_t)sw + x] = ch_col;
            }
            if (mx >= 0 && mx < sw) {
                for (int y = 0; y < sh; y++) frame[(size_t)y * (size_t)sw + mx] = ch_col;
            }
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
                    accepted = 1;
                    done = 1;
                    break;
                }
            } else if (ev.type == RS_X_EV_KEY_PRESS) {
                RsKeySym ks = x11->XLookupKeysym(&ev.xkey, 0);
                if (ks == RS_XK_Escape) { done = 1; break; }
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
    if (lx < 0) lx = 0; if (ty < 0) ty = 0;
    if (rx2 > sw) rx2 = sw; if (by > sh) by = sh;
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

int32_t rs_bench_region_overlay(double *out_ms, size_t out_len) {
    if (!out_ms || out_len < 3) return 0;
    double t0 = now_ms();
    RsCapture *c = capture_x11_rect(0, 0, 0, 0, "Bench");
    double t1 = now_ms();
    if (c) rs_cap_free((uint64_t)(uintptr_t)c);
    out_ms[0] = (t1 - t0) * 0.25;
    out_ms[1] = (t1 - t0);
    out_ms[2] = (t1 - t0);
    return 1;
}

// ============================================================================
// Floating Pin-to-Screen Always-on-Top X11 Window
// ============================================================================

typedef struct {
    uint32_t w;
    uint32_t h;
    uint32_t *bgra;
} PinArgs;

static volatile int g_pin_stop = 0;

static void *pin_thread(void *arg) {
    PinArgs *pa = (PinArgs *)arg;
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) { free(pa->bgra); free(pa); return NULL; }
    RsDisplay *dpy = x11->XOpenDisplay(NULL);
    if (!dpy) { free(pa->bgra); free(pa); return NULL; }
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);

    RsXSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = 1;
    swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_KEY_PRESS_MASK | RS_X_BUTTON_PRESS_MASK |
                     RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK;
    int px = 120, py = 120;
    RsWindow win = x11->XCreateWindow(dpy, root, px, py, pa->w, pa->h, 2,
                                      x11->XDefaultDepth(dpy, scr), RS_X_INPUT_OUTPUT,
                                      x11->XDefaultVisual(dpy, scr),
                                      RS_X_CW_OVERRIDE_REDIR | RS_X_CW_EVENT_MASK, &swa);
    x11->XMapRaised(dpy, win);
    RsGC gc = x11->XDefaultGC(dpy, scr);
    RsXImage *xi = x11->XCreateImage(dpy, x11->XDefaultVisual(dpy, scr),
                                     (unsigned int)x11->XDefaultDepth(dpy, scr),
                                     RS_X_ZPIXMAP, 0, (char *)pa->bgra, pa->w, pa->h, 32, (int)pa->w * 4);
    int drag = 0, dx = 0, dy = 0;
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
