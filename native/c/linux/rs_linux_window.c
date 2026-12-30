// rs_linux_window.c — Thin Linux X11 Window & Lazy Vulkan 1.3 Surface Presenter
// All editor UI rendering, layout, hit-testing, scaling, dragging, and shortcuts live in pure Blood!

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>

typedef struct RsVkCtx RsVkCtx;
extern RsVkCtx    *rs_vk_create(RsDisplay *dpy, RsWindow win, uint32_t w, uint32_t h);
extern void        rs_vk_destroy(RsVkCtx *c);
extern const char *rs_vk_gpu_name(const RsVkCtx *c);
extern int         rs_vk_present_bgra(RsVkCtx *c, const uint8_t *bgra, uint32_t w, uint32_t h);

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
} LinuxWin;

static LinuxWin g_win;

int32_t rs_win_open(int32_t x, int32_t y, int32_t w, int32_t h,
                    int32_t maximized, int32_t hidden_smoke,
                    const uint8_t *title, size_t title_len) {
    (void)maximized;
    if (g_win.open) return 1;
    memset(&g_win, 0, sizeof(g_win));
    g_win.win_x = x; g_win.win_y = y;
    g_win.win_w = w >= 640 ? w : 1220;
    g_win.win_h = h >= 460 ? h : 780;
    g_win.hidden_smoke = hidden_smoke;
    g_win.open = 1;

    RsX11Api *x11 = rs_x11_api();
    if (!hidden_smoke && x11 && x11->loaded) {
        g_win.dpy = x11->XOpenDisplay(NULL);
        if (g_win.dpy) {
            g_win.scr = x11->XDefaultScreen(g_win.dpy);
            RsWindow root = x11->XRootWindow(g_win.dpy, g_win.scr);
            RsXSetWindowAttributes swa;
            memset(&swa, 0, sizeof(swa));
            swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_STRUCTURE_MASK | RS_X_KEY_PRESS_MASK |
                             RS_X_BUTTON_PRESS_MASK | RS_X_BUTTON_RELEASE_MASK | RS_X_POINTER_MOTION_MASK;
            g_win.win = x11->XCreateWindow(g_win.dpy, root, g_win.win_x, g_win.win_y,
                                           (unsigned int)g_win.win_w, (unsigned int)g_win.win_h, 0,
                                           x11->XDefaultDepth(g_win.dpy, g_win.scr), RS_X_INPUT_OUTPUT,
                                           x11->XDefaultVisual(g_win.dpy, g_win.scr), RS_X_CW_EVENT_MASK, &swa);
            char tbuf[256] = "Redshot";
            if (title && title_len > 0) {
                size_t n = title_len < sizeof(tbuf) - 1 ? title_len : sizeof(tbuf) - 1;
                memcpy(tbuf, title, n);
                tbuf[n] = '\0';
            }
            x11->XStoreName(g_win.dpy, g_win.win, tbuf);
            g_win.wm_delete = x11->XInternAtom(g_win.dpy, "WM_DELETE_WINDOW", 0);
            x11->XSetWMProtocols(g_win.dpy, g_win.win, &g_win.wm_delete, 1);
            g_win.gc = x11->XDefaultGC(g_win.dpy, g_win.scr);
            x11->XMapWindow(g_win.dpy, g_win.win);
            x11->XFlush(g_win.dpy);
            g_win.vk = rs_vk_create(g_win.dpy, g_win.win, (uint32_t)g_win.win_w, (uint32_t)g_win.win_h);
        }
    }
    return 1;
}

void rs_win_close(void) {
    if (!g_win.open) return;
    if (g_win.vk) { rs_vk_destroy(g_win.vk); g_win.vk = NULL; }
    RsX11Api *x11 = rs_x11_api();
    if (g_win.dpy && x11 && x11->loaded) {
        if (g_win.win) x11->XDestroyWindow(g_win.dpy, g_win.win);
        x11->XCloseDisplay(g_win.dpy);
    }
    memset(&g_win, 0, sizeof(g_win));
}

int32_t rs_win_is_open(void) { return g_win.open ? 1 : 0; }

int32_t rs_win_get_size(int32_t *out_wh, size_t len) {
    if (!g_win.open || !out_wh || len < 2) return 0;
    out_wh[0] = g_win.win_w;
    out_wh[1] = g_win.win_h;
    return 1;
}

int32_t rs_win_get_placement(int32_t *out_vals, size_t len) {
    if (!g_win.open || !out_vals || len < 5) return 0;
    out_vals[0] = g_win.win_x; out_vals[1] = g_win.win_y;
    out_vals[2] = g_win.win_w; out_vals[3] = g_win.win_h;
    out_vals[4] = 0;
    return 1;
}

int32_t rs_win_gpu_name(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    const char *nm = rs_vk_gpu_name(g_win.vk);
    size_t n = strlen(nm);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, nm, n);
    return (int32_t)n;
}

int32_t rs_win_present_bgra(uint32_t w, uint32_t h, const uint8_t *bgra, size_t bgra_len) {
    if (!g_win.open || !bgra || w == 0 || h == 0 || bgra_len < (size_t)w * (size_t)h * 4) return 0;
    if (g_win.hidden_smoke || !g_win.dpy || !g_win.win) return 1;
    if (g_win.vk && rs_vk_present_bgra(g_win.vk, bgra, w, h)) return 1;
    RsX11Api *x11 = rs_x11_api();
    if (x11 && x11->loaded) {
        RsXImage *xi = x11->XCreateImage(g_win.dpy, x11->XDefaultVisual(g_win.dpy, g_win.scr),
                                         (unsigned int)x11->XDefaultDepth(g_win.dpy, g_win.scr),
                                         RS_X_ZPIXMAP, 0, (char *)bgra, w, h, 32, (int)w * 4);
        if (xi) {
            x11->XPutImage(g_win.dpy, g_win.win, g_win.gc, xi, 0, 0, 0, 0, w, h);
            x11->XFlush(g_win.dpy);
            xi->data = NULL;
            xi->f.destroy_image(xi);
            return 1;
        }
    }
    return 0;
}

int32_t rs_win_wait_event(int32_t *out_args, size_t out_args_len) {
    if (!g_win.open || !g_win.dpy) return RS_WIN_EV_CLOSE;
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return RS_WIN_EV_CLOSE;
    int32_t a0 = 0, a1 = 0, res = RS_WIN_EV_NONE;

    int xfd = x11->XConnectionNumber(g_win.dpy);
    if (x11->XPending(g_win.dpy) == 0) {
        struct pollfd pfd = { xfd, POLLIN, 0 };
        if (poll(&pfd, 1, 100) <= 0) return RS_WIN_EV_NONE;
    }

    while (x11->XPending(g_win.dpy) > 0) {
        RsXEvent ev;
        x11->XNextEvent(g_win.dpy, &ev);
        if (ev.type == RS_X_EV_CLIENT_MESSAGE && (RsAtom)ev.xclient.data.l[0] == g_win.wm_delete) {
            res = RS_WIN_EV_CLOSE; break;
        } else if (ev.type == RS_X_EV_EXPOSE) {
            res = RS_WIN_EV_PAINT; break;
        } else if (ev.type == RS_X_EV_CONFIGURE_NOTIFY) {
            g_win.win_x = ev.xconfigure.x; g_win.win_y = ev.xconfigure.y;
            if (ev.xconfigure.width != g_win.win_w || ev.xconfigure.height != g_win.win_h) {
                g_win.win_w = ev.xconfigure.width; g_win.win_h = ev.xconfigure.height;
                res = RS_WIN_EV_RESIZE; a0 = g_win.win_w; a1 = g_win.win_h;
                break;
            }
        } else if (ev.type == RS_X_EV_MOTION_NOTIFY) {
            res = RS_WIN_EV_MOUSE_MOVE; a0 = ev.xmotion.x; a1 = ev.xmotion.y;
            // Coalesce pending motion events
            if (x11->XPending(g_win.dpy) == 0) break;
        } else if (ev.type == RS_X_EV_BUTTON_PRESS && ev.xbutton.keycode_or_button == 1) {
            res = RS_WIN_EV_MOUSE_DOWN; a0 = ev.xbutton.x; a1 = ev.xbutton.y; break;
        } else if (ev.type == RS_X_EV_BUTTON_RELEASE && ev.xbutton.keycode_or_button == 1) {
            res = RS_WIN_EV_MOUSE_UP; a0 = ev.xbutton.x; a1 = ev.xbutton.y; break;
        } else if (ev.type == RS_X_EV_KEY_PRESS) {
            RsKeySym ks = x11->XLookupKeysym(&ev.xkey, 0);
            int32_t mods = 0;
            if (ev.xkey.state & RS_X_CONTROL_MASK) mods |= RS_MOD_CTRL;
            if (ev.xkey.state & RS_X_SHIFT_MASK)   mods |= RS_MOD_SHIFT;
            if (ev.xkey.state & RS_X_MOD1_MASK)    mods |= RS_MOD_ALT;
            if (ks == RS_XK_Escape) { res = RS_WIN_EV_KEY_DOWN; a0 = 27; a1 = mods; break; }
            if (ks == RS_XK_BackSpace) { res = RS_WIN_EV_CHAR; a0 = 8; break; }
            if (ks == RS_XK_Return) { res = RS_WIN_EV_CHAR; a0 = 13; break; }
            if (ks >= 'a' && ks <= 'z') {
                res = RS_WIN_EV_KEY_DOWN; a0 = (int32_t)(ks - 32); a1 = mods; break;
            }
            if (ks >= 'A' && ks <= 'Z') {
                res = RS_WIN_EV_KEY_DOWN; a0 = (int32_t)ks; a1 = mods; break;
            }
            if (ks >= 32 && ks < 127) { res = RS_WIN_EV_CHAR; a0 = (int32_t)ks; break; }
        }
    }

    if (out_args && out_args_len >= 2) { out_args[0] = a0; out_args[1] = a1; }
    return res;
}
