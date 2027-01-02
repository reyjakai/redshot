// rs_linux_window.c — Thin Linux X11 Window & Direct XPutImage Presenter (zero Vulkan!)
// Fixes letter-typing bug (emits BOTH KEY_DOWN and CHAR via ring buffer), adds wheel zoom,
// middle/right mouse buttons, maximize support, DPI scale detection, and cursor switching.

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>

#define EV_RING_CAP 256

typedef struct {
    int32_t ev;
    int32_t args[4];
} LinuxEvent;

typedef struct {
    RsDisplay  *dpy;
    int         scr;
    RsWindow    win;
    RsAtom      wm_delete;
    RsGC        gc;
    RsCursor    cur;
    int32_t     cur_kind;
    int         open;
    int         hidden_smoke;
    int         win_x, win_y, win_w, win_h;
    int         dpi;

    LinuxEvent  ring[EV_RING_CAP];
    uint32_t    head, tail, count;
} LinuxWin;

static LinuxWin g_win;

static void push_ev(int32_t ev, int32_t a0, int32_t a1, int32_t a2, int32_t a3) {
    if (g_win.count > 0 && (ev == RS_WIN_EV_MOUSE_MOVE || ev == RS_WIN_EV_RESIZE || ev == RS_WIN_EV_PAINT)) {
        uint32_t prev = (g_win.tail + EV_RING_CAP - 1u) % EV_RING_CAP;
        if (g_win.ring[prev].ev == ev) {
            g_win.ring[prev].args[0] = a0;
            g_win.ring[prev].args[1] = a1;
            g_win.ring[prev].args[2] = a2;
            g_win.ring[prev].args[3] = a3;
            return;
        }
    }
    if (g_win.count == EV_RING_CAP) {
        g_win.head = (g_win.head + 1u) % EV_RING_CAP;
        g_win.count--;
    }
    LinuxEvent *slot = &g_win.ring[g_win.tail];
    slot->ev = ev;
    slot->args[0] = a0; slot->args[1] = a1; slot->args[2] = a2; slot->args[3] = a3;
    g_win.tail = (g_win.tail + 1u) % EV_RING_CAP;
    g_win.count++;
}

static int32_t pop_ev(int32_t *out_args, size_t out_args_len) {
    if (g_win.count == 0) return RS_WIN_EV_NONE;
    LinuxEvent item = g_win.ring[g_win.head];
    g_win.head = (g_win.head + 1u) % EV_RING_CAP;
    g_win.count--;
    if (out_args != NULL) {
        size_t n = out_args_len < 4 ? out_args_len : 4;
        for (size_t i = 0; i < n; i++) out_args[i] = item.args[i];
    }
    return item.ev;
}

static int detect_linux_dpi(void) {
    const char *gdk = getenv("GDK_SCALE");
    if (gdk && gdk[0]) {
        int s = atoi(gdk);
        if (s >= 1 && s <= 4) return s * 96;
    }
    const char *qt = getenv("QT_SCALE_FACTOR");
    if (qt && qt[0]) {
        double f = atof(qt);
        if (f >= 0.75 && f <= 4.0) return (int)(f * 96.0 + 0.5);
    }
    return 96;
}

int32_t rs_win_open(int32_t x, int32_t y, int32_t w, int32_t h,
                    int32_t maximized, int32_t hidden_smoke,
                    const uint8_t *title, size_t title_len) {
    if (g_win.open) return 1;
    memset(&g_win, 0, sizeof(g_win));
    g_win.win_x = x; g_win.win_y = y;
    g_win.win_w = w >= 640 ? w : 1220;
    g_win.win_h = h >= 460 ? h : 780;
    g_win.hidden_smoke = hidden_smoke;
    g_win.dpi = detect_linux_dpi();
    g_win.open = 1;

    RsX11Api *x11 = rs_x11_api();
    if (!hidden_smoke) {
        if (!x11 || !x11->loaded) {
            memset(&g_win, 0, sizeof(g_win));
            return 0;
        }
        g_win.dpy = x11->XOpenDisplay(NULL);
        if (!g_win.dpy) {
            memset(&g_win, 0, sizeof(g_win));
            return 0;
        }
        if (g_win.dpy) {
            g_win.scr = x11->XDefaultScreen(g_win.dpy);
            RsWindow root = x11->XRootWindow(g_win.dpy, g_win.scr);
            RsXSetWindowAttributes swa;
            memset(&swa, 0, sizeof(swa));
            swa.event_mask = RS_X_EXPOSURE_MASK | RS_X_STRUCTURE_MASK |
                             RS_X_KEY_PRESS_MASK | RS_X_KEY_RELEASE_MASK |
                             RS_X_BUTTON_PRESS_MASK | RS_X_BUTTON_RELEASE_MASK |
                             RS_X_POINTER_MOTION_MASK;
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

            if (maximized) {
                RsAtom wm_state = x11->XInternAtom(g_win.dpy, "_NET_WM_STATE", 0);
                RsAtom max_h = x11->XInternAtom(g_win.dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", 0);
                RsAtom max_v = x11->XInternAtom(g_win.dpy, "_NET_WM_STATE_MAXIMIZED_VERT", 0);
                RsAtom atom_type = x11->XInternAtom(g_win.dpy, "ATOM", 0);
                RsAtom states[2] = { max_h, max_v };
                x11->XChangeProperty(g_win.dpy, g_win.win, wm_state, atom_type, 32,
                                     RS_X_PROP_MODE_REPLACE, (const unsigned char *)states, 2);
            }

            g_win.gc = x11->XDefaultGC(g_win.dpy, g_win.scr);
            x11->XMapWindow(g_win.dpy, g_win.win);
            x11->XFlush(g_win.dpy);
        }
    }
    return 1;
}

void rs_win_close(void) {
    if (!g_win.open) return;
    RsX11Api *x11 = rs_x11_api();
    if (g_win.dpy && x11 && x11->loaded) {
        if (g_win.cur) x11->XFreeCursor(g_win.dpy, g_win.cur);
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

int32_t rs_win_get_dpi(void) {
    return g_win.dpi > 0 ? g_win.dpi : 96;
}

void rs_win_set_cursor(int32_t kind) {
    if (!g_win.open || !g_win.dpy || !g_win.win || g_win.cur_kind == kind) return;
    g_win.cur_kind = kind;
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return;
    unsigned int shape = 68; // XC_left_ptr
    if (kind == RS_CUR_CROSS) shape = 34;      // XC_crosshair
    else if (kind == RS_CUR_HAND) shape = 60;  // XC_hand2
    else if (kind == RS_CUR_MOVE) shape = 52;  // XC_fleur
    else if (kind == RS_CUR_IBEAM) shape = 152;// XC_xterm
    RsCursor nc = x11->XCreateFontCursor(g_win.dpy, shape);
    if (nc) {
        x11->XDefineCursor(g_win.dpy, g_win.win, nc);
        if (g_win.cur) x11->XFreeCursor(g_win.dpy, g_win.cur);
        g_win.cur = nc;
        x11->XFlush(g_win.dpy);
    }
}

int32_t rs_win_take_drop_path(uint8_t *out_buf, size_t out_cap) {
    (void)out_buf; (void)out_cap;
    return 0;
}

int32_t rs_win_present_bgra(uint32_t w, uint32_t h, const uint8_t *bgra, size_t bgra_len) {
    if (!g_win.open || !bgra || w == 0 || h == 0 || bgra_len < (size_t)w * (size_t)h * 4) return 0;
    if (g_win.hidden_smoke || !g_win.dpy || !g_win.win) return 1;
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

static int32_t x11_mods(unsigned int state) {
    int32_t mods = 0;
    if (state & RS_X_CONTROL_MASK) mods |= RS_MOD_CTRL;
    if (state & RS_X_SHIFT_MASK)   mods |= RS_MOD_SHIFT;
    if (state & RS_X_MOD1_MASK)    mods |= RS_MOD_ALT;
    return mods;
}

int32_t rs_win_wait_event(int32_t *out_args, size_t out_args_len) {
    if (!g_win.open || !g_win.dpy) return RS_WIN_EV_CLOSE;
    if (g_win.count > 0) return pop_ev(out_args, out_args_len);

    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return RS_WIN_EV_CLOSE;

    int xfd = x11->XConnectionNumber(g_win.dpy);
    if (x11->XPending(g_win.dpy) == 0) {
        struct pollfd pfd = { xfd, POLLIN, 0 };
        if (poll(&pfd, 1, 100) <= 0) return RS_WIN_EV_NONE;
    }

    while (x11->XPending(g_win.dpy) > 0 && g_win.count < EV_RING_CAP / 2) {
        RsXEvent ev;
        x11->XNextEvent(g_win.dpy, &ev);
        if (ev.type == RS_X_EV_CLIENT_MESSAGE && (RsAtom)ev.xclient.data.l[0] == g_win.wm_delete) {
            push_ev(RS_WIN_EV_CLOSE, 0, 0, 0, 0);
        } else if (ev.type == RS_X_EV_EXPOSE) {
            push_ev(RS_WIN_EV_PAINT, 0, 0, 0, 0);
        } else if (ev.type == RS_X_EV_CONFIGURE_NOTIFY) {
            g_win.win_x = ev.xconfigure.x; g_win.win_y = ev.xconfigure.y;
            if (ev.xconfigure.width != g_win.win_w || ev.xconfigure.height != g_win.win_h) {
                g_win.win_w = ev.xconfigure.width; g_win.win_h = ev.xconfigure.height;
                push_ev(RS_WIN_EV_RESIZE, g_win.win_w, g_win.win_h, 0, 0);
            }
        } else if (ev.type == RS_X_EV_MOTION_NOTIFY) {
            push_ev(RS_WIN_EV_MOUSE_MOVE, ev.xmotion.x, ev.xmotion.y, x11_mods(ev.xmotion.state), 0);
        } else if (ev.type == RS_X_EV_BUTTON_PRESS) {
            unsigned int b = ev.xbutton.keycode_or_button;
            int32_t mods = x11_mods(ev.xbutton.state);
            if (b == 1 || b == 2 || b == 3) {
                int32_t btn = (b == 1) ? RS_BTN_LEFT : ((b == 2) ? RS_BTN_MIDDLE : RS_BTN_RIGHT);
                push_ev(RS_WIN_EV_MOUSE_DOWN, ev.xbutton.x, ev.xbutton.y, btn, mods);
            } else if (b == 4 || b == 5) {
                int32_t delta = (b == 4) ? 120 : -120;
                push_ev(RS_WIN_EV_MOUSE_WHEEL, ev.xbutton.x, ev.xbutton.y, delta, mods);
            }
        } else if (ev.type == RS_X_EV_BUTTON_RELEASE) {
            unsigned int b = ev.xbutton.keycode_or_button;
            int32_t mods = x11_mods(ev.xbutton.state);
            if (b == 1 || b == 2 || b == 3) {
                int32_t btn = (b == 1) ? RS_BTN_LEFT : ((b == 2) ? RS_BTN_MIDDLE : RS_BTN_RIGHT);
                push_ev(RS_WIN_EV_MOUSE_UP, ev.xbutton.x, ev.xbutton.y, btn, mods);
            }
        } else if (ev.type == RS_X_EV_KEY_PRESS) {
            int32_t mods = x11_mods(ev.xkey.state);
            int shifted = (ev.xkey.state & RS_X_SHIFT_MASK) ? 1 : 0;
            RsKeySym ks_raw = x11->XLookupKeysym(&ev.xkey, 0);
            RsKeySym ks_chr = x11->XLookupKeysym(&ev.xkey, shifted);
            if (ks_chr == 0) ks_chr = ks_raw;

            if (ks_raw == RS_XK_Escape) {
                push_ev(RS_WIN_EV_KEY_DOWN, 27, mods, 0, 0);
            } else if (ks_raw == RS_XK_Delete) {
                push_ev(RS_WIN_EV_KEY_DOWN, 46, mods, 0, 0);
            } else if (ks_raw == RS_XK_BackSpace) {
                push_ev(RS_WIN_EV_KEY_DOWN, 8, mods, 0, 0);
                push_ev(RS_WIN_EV_CHAR, 8, 0, 0, 0);
            } else if (ks_raw == RS_XK_Return) {
                push_ev(RS_WIN_EV_KEY_DOWN, 13, mods, 0, 0);
                push_ev(RS_WIN_EV_CHAR, 13, 0, 0, 0);
            } else {
                // Emit KEY_DOWN (with uppercase ASCII for letters) for shortcuts & Space pan
                if (ks_raw >= 'a' && ks_raw <= 'z') {
                    push_ev(RS_WIN_EV_KEY_DOWN, (int32_t)(ks_raw - 32), mods, 0, 0);
                } else if (ks_raw >= 'A' && ks_raw <= 'Z') {
                    push_ev(RS_WIN_EV_KEY_DOWN, (int32_t)ks_raw, mods, 0, 0);
                } else if (ks_raw == RS_XK_space) {
                    push_ev(RS_WIN_EV_KEY_DOWN, 32, mods, 0, 0);
                }
                // AND emit CHAR for all printable ASCII (including letters!) when no Ctrl/Alt held
                if ((mods & (RS_MOD_CTRL | RS_MOD_ALT)) == 0 && ks_chr >= 32 && ks_chr < 127) {
                    push_ev(RS_WIN_EV_CHAR, (int32_t)ks_chr, 0, 0, 0);
                }
            }
        } else if (ev.type == RS_X_EV_KEY_RELEASE) {
            int32_t mods = x11_mods(ev.xkey.state);
            RsKeySym ks_raw = x11->XLookupKeysym(&ev.xkey, 0);
            if (ks_raw == RS_XK_space) {
                push_ev(RS_WIN_EV_KEY_UP, 32, mods, 0, 0);
            }
        }
    }

    return pop_ev(out_args, out_args_len);
}
