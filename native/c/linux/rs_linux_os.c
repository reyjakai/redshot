// rs_linux_os.c — Dynamic X11 API loader, single-instance PID flock with SIGUSR1 reopen,
// SIGTERM clean shutdown for --update, X11 global hotkeys, and chmod +x helper.

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// ============================================================================
// Dynamic libX11.so.6 Loader
// ============================================================================

static RsX11Api g_x11;
static int g_x11_init = 0;
static volatile int g_x11_err = 0;
static char g_x11_display_override[256] = "";
static char g_last_error[256] = "";
static int32_t g_last_cap_method = RS_CAP_METHOD_X11;

static int x11_err_handler(RsDisplay *d, void *e) {
    (void)d; (void)e;
    g_x11_err = 1;
    return 0;
}

int rs_x11_err_seen(void) { return g_x11_err; }
void rs_x11_err_reset(void) { g_x11_err = 0; }

void rs_linux_clear_last_error(void) {
    g_last_error[0] = '\0';
}

void rs_linux_set_last_error(const char *fmt, ...) {
    if (!fmt) {
        g_last_error[0] = '\0';
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof(g_last_error), fmt, ap);
    va_end(ap);
    g_last_error[sizeof(g_last_error) - 1] = '\0';
}

int32_t rs_last_error(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0 || g_last_error[0] == '\0') return 0;
    size_t n = strlen(g_last_error);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, g_last_error, n);
    return (int32_t)n;
}

void rs_linux_set_last_method(int32_t method) {
    g_last_cap_method = method;
}

int32_t rs_last_capture_method(void) {
    return g_last_cap_method;
}

void rs_set_display(const uint8_t *disp_utf8, size_t disp_len) {
    if (!disp_utf8 || disp_len == 0) {
        g_x11_display_override[0] = '\0';
        return;
    }
    size_t n = disp_len < sizeof(g_x11_display_override) - 1 ? disp_len : sizeof(g_x11_display_override) - 1;
    memcpy(g_x11_display_override, disp_utf8, n);
    g_x11_display_override[n] = '\0';
}

int rs_x11_has_explicit_display(void) {
    return g_x11_display_override[0] != '\0';
}

int32_t rs_has_display_override(void) {
    return g_x11_display_override[0] != '\0' ? 1 : 0;
}

const char *rs_x11_display_name(void) {
    if (g_x11_display_override[0] != '\0') return g_x11_display_override;
    const char *env = getenv("DISPLAY");
    return (env && env[0]) ? env : NULL;
}

RsDisplay *rs_x11_open_display(void) {
    rs_linux_clear_last_error();
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) {
        rs_linux_set_last_error("Failed to load libX11.so.6");
        return NULL;
    }
    const char *disp = rs_x11_display_name();
    if (!disp || !disp[0]) {
        rs_linux_set_last_error("No X11 display configured (set DISPLAY or pass --display <name>)");
        return NULL;
    }
    RsDisplay *dpy = x11->XOpenDisplay(disp);
    if (!dpy) {
        rs_linux_set_last_error("Failed to open X11 display '%s'", disp);
        return NULL;
    }
    return dpy;
}

#define LOAD_X(sym) do { \
    *(void **)(&g_x11.sym) = dlsym(g_x11.lib, #sym); \
    if (!g_x11.sym) return &g_x11; \
} while (0)

RsX11Api *rs_x11_api(void) {
    if (g_x11_init) return &g_x11;
    g_x11_init = 1;
    g_x11.lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!g_x11.lib) g_x11.lib = dlopen("libX11.so", RTLD_LAZY);
    if (!g_x11.lib) return &g_x11;

    LOAD_X(XInitThreads);
    LOAD_X(XOpenDisplay);
    LOAD_X(XCloseDisplay);
    LOAD_X(XDefaultScreen);
    LOAD_X(XRootWindow);
    LOAD_X(XDisplayWidth);
    LOAD_X(XDisplayHeight);
    LOAD_X(XDefaultDepth);
    LOAD_X(XDefaultVisual);
    LOAD_X(XDefaultGC);
    LOAD_X(XCreateWindow);
    LOAD_X(XDestroyWindow);
    LOAD_X(XMapWindow);
    LOAD_X(XMapRaised);
    LOAD_X(XUnmapWindow);
    LOAD_X(XMoveWindow);
    LOAD_X(XMoveResizeWindow);
    LOAD_X(XStoreName);
    LOAD_X(XSelectInput);
    LOAD_X(XFlush);
    LOAD_X(XSync);
    LOAD_X(XPending);
    LOAD_X(XNextEvent);
    LOAD_X(XConnectionNumber);
    LOAD_X(XGetWindowAttributes);
    *(void **)(&g_x11.XGetGeometry) = dlsym(g_x11.lib, "XGetGeometry");
    *(void **)(&g_x11.XQueryTree)   = dlsym(g_x11.lib, "XQueryTree");
    *(void **)(&g_x11.XFreePixmap)  = dlsym(g_x11.lib, "XFreePixmap");
    LOAD_X(XTranslateCoordinates);
    LOAD_X(XGetImage);
    LOAD_X(XCreateImage);
    LOAD_X(XPutImage);
    LOAD_X(XInternAtom);
    LOAD_X(XSetWMProtocols);
    LOAD_X(XChangeProperty);
    LOAD_X(XGetWindowProperty);
    LOAD_X(XFree);
    LOAD_X(XKeysymToKeycode);
    LOAD_X(XLookupKeysym);
    LOAD_X(XGrabKey);
    LOAD_X(XUngrabKey);
    LOAD_X(XGrabPointer);
    LOAD_X(XUngrabPointer);
    LOAD_X(XGrabKeyboard);
    LOAD_X(XUngrabKeyboard);
    LOAD_X(XCreateFontCursor);
    LOAD_X(XDefineCursor);
    LOAD_X(XFreeCursor);
    LOAD_X(XQueryPointer);
    *(void **)(&g_x11.XWarpPointer) = dlsym(g_x11.lib, "XWarpPointer");
    LOAD_X(XSendEvent);
    LOAD_X(XSetErrorHandler);

    g_x11.XInitThreads();
    g_x11.XSetErrorHandler(x11_err_handler);
    g_x11.loaded = 1;

    // Optional MIT-SHM (libXext.so.6)
    g_x11.ext_lib = dlopen("libXext.so.6", RTLD_LAZY);
    if (!g_x11.ext_lib) g_x11.ext_lib = dlopen("libXext.so", RTLD_LAZY);
    if (g_x11.ext_lib) {
        *(void **)(&g_x11.XShmQueryExtension) = dlsym(g_x11.ext_lib, "XShmQueryExtension");
        *(void **)(&g_x11.XShmCreateImage)    = dlsym(g_x11.ext_lib, "XShmCreateImage");
        *(void **)(&g_x11.XShmAttach)         = dlsym(g_x11.ext_lib, "XShmAttach");
        *(void **)(&g_x11.XShmDetach)         = dlsym(g_x11.ext_lib, "XShmDetach");
        *(void **)(&g_x11.XShmGetImage)       = dlsym(g_x11.ext_lib, "XShmGetImage");
        if (g_x11.XShmQueryExtension && g_x11.XShmCreateImage &&
            g_x11.XShmAttach && g_x11.XShmDetach && g_x11.XShmGetImage) {
            g_x11.shm_loaded = 1;
        }
    }

    // Optional XComposite (libXcomposite.so.1)
    g_x11.comp_lib = dlopen("libXcomposite.so.1", RTLD_LAZY);
    if (!g_x11.comp_lib) g_x11.comp_lib = dlopen("libXcomposite.so", RTLD_LAZY);
    if (g_x11.comp_lib) {
        *(void **)(&g_x11.XCompositeQueryExtension)   = dlsym(g_x11.comp_lib, "XCompositeQueryExtension");
        *(void **)(&g_x11.XCompositeNameWindowPixmap) = dlsym(g_x11.comp_lib, "XCompositeNameWindowPixmap");
        if (g_x11.XCompositeQueryExtension && g_x11.XCompositeNameWindowPixmap) {
            g_x11.comp_loaded = 1;
        }
    }

    return &g_x11;
}

// ============================================================================
// Command Queue + X11 Global Hotkey Pump Thread + POSIX Signals
// ============================================================================

#define RS_CMD_RING_CAP 64

typedef struct { int32_t cmd; int32_t arg; } RsCmdItem;

static pthread_mutex_t g_cmd_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cmd_cv  = PTHREAD_COND_INITIALIZER;
static RsCmdItem       g_ring[RS_CMD_RING_CAP];
static uint32_t        g_head = 0, g_tail = 0, g_cnt = 0;

static pthread_t       g_pump_th;
static int             g_pump_running = 0;
static volatile int    g_pump_stop = 0;
static volatile int    g_prtscn_ok = 0;
static volatile sig_atomic_t g_sig_open_editor = 0;
static volatile sig_atomic_t g_sig_quit = 0;
static int             g_lock_fd = -1;

static void sig_handler(int sig) {
    if (sig == SIGUSR1) g_sig_open_editor = 1;
    else if (sig == SIGTERM || sig == SIGINT) g_sig_quit = 1;
}

static void push_cmd(int32_t cmd, int32_t arg) {
    pthread_mutex_lock(&g_cmd_mtx);
    if (g_cnt == RS_CMD_RING_CAP) { g_head = (g_head + 1u) % RS_CMD_RING_CAP; g_cnt--; }
    g_ring[g_tail].cmd = cmd;
    g_ring[g_tail].arg = arg;
    g_tail = (g_tail + 1u) % RS_CMD_RING_CAP;
    g_cnt++;
    pthread_cond_signal(&g_cmd_cv);
    pthread_mutex_unlock(&g_cmd_mtx);
}

static void drain_signals(void) {
    if (g_sig_quit) {
        g_sig_quit = 0;
        push_cmd(RS_CMD_QUIT, 0);
    }
    if (g_sig_open_editor) {
        g_sig_open_editor = 0;
        push_cmd(RS_CMD_OPEN_EDITOR, 0);
    }
}

int32_t rs_os_poll_command(int32_t *out_arg, size_t out_arg_len) {
    drain_signals();
    int32_t cmd = RS_CMD_NONE, arg = 0;
    pthread_mutex_lock(&g_cmd_mtx);
    if (g_cnt > 0) {
        cmd = g_ring[g_head].cmd;
        arg = g_ring[g_head].arg;
        g_head = (g_head + 1u) % RS_CMD_RING_CAP;
        g_cnt--;
    }
    pthread_mutex_unlock(&g_cmd_mtx);
    if (out_arg && out_arg_len >= 1) out_arg[0] = arg;
    return cmd;
}

int32_t rs_os_wait_command(int32_t *out_arg, size_t out_arg_len, uint32_t timeout_ms) {
    int32_t cmd = rs_os_poll_command(out_arg, out_arg_len);
    if (cmd != RS_CMD_NONE) return cmd;

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint32_t capped = timeout_ms > 250 ? 250 : timeout_ms;
    ts.tv_sec += capped / 1000;
    ts.tv_nsec += (long)(capped % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

    pthread_mutex_lock(&g_cmd_mtx);
    if (g_cnt == 0 && !g_sig_quit && !g_sig_open_editor) {
        pthread_cond_timedwait(&g_cmd_cv, &g_cmd_mtx, &ts);
    }
    pthread_mutex_unlock(&g_cmd_mtx);
    return rs_os_poll_command(out_arg, out_arg_len);
}

static void grab_key_combos(RsX11Api *x11, RsDisplay *dpy, RsWindow root, RsKeyCode kc, unsigned int mod) {
    if (!kc) return;
    unsigned int ignores[4] = { 0, RS_X_MOD2_MASK, RS_X_LOCK_MASK, RS_X_MOD2_MASK | RS_X_LOCK_MASK };
    for (int i = 0; i < 4; i++) {
        x11->XGrabKey(dpy, (int)kc, mod | ignores[i], root, 1, RS_X_GRAB_MODE_ASYNC, RS_X_GRAB_MODE_ASYNC);
    }
}

static void *hotkey_pump_thread(void *arg) {
    (void)arg;
    RsX11Api *x11 = rs_x11_api();
    if (!x11 || !x11->loaded) return NULL;
    RsDisplay *dpy = rs_x11_open_display();
    if (!dpy) return NULL;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);

    RsKeyCode kc_print = x11->XKeysymToKeycode(dpy, RS_XK_Print);
    RsKeyCode kc_s     = x11->XKeysymToKeycode(dpy, 's');
    RsKeyCode kc_o     = x11->XKeysymToKeycode(dpy, 'o');
    RsKeyCode kc_r     = x11->XKeysymToKeycode(dpy, 'r');

    rs_x11_err_reset();
    if (kc_print) {
        grab_key_combos(x11, dpy, root, kc_print, 0);
        x11->XSync(dpy, 0);
        g_prtscn_ok = rs_x11_err_seen() ? 0 : 1;
        grab_key_combos(x11, dpy, root, kc_print, RS_X_MOD1_MASK);
        grab_key_combos(x11, dpy, root, kc_print, RS_X_CONTROL_MASK);
        grab_key_combos(x11, dpy, root, kc_print, RS_X_SHIFT_MASK);
    }
    grab_key_combos(x11, dpy, root, kc_s, RS_X_CONTROL_MASK | RS_X_MOD1_MASK);
    grab_key_combos(x11, dpy, root, kc_o, RS_X_CONTROL_MASK | RS_X_SHIFT_MASK);
    grab_key_combos(x11, dpy, root, kc_r, RS_X_CONTROL_MASK | RS_X_SHIFT_MASK);
    x11->XSync(dpy, 0);

    int xfd = x11->XConnectionNumber(dpy);
    while (!g_pump_stop) {
        struct pollfd pfd;
        pfd.fd = xfd; pfd.events = POLLIN; pfd.revents = 0;
        if (poll(&pfd, 1, 200) <= 0) continue;
        while (x11->XPending(dpy) > 0) {
            RsXEvent ev;
            x11->XNextEvent(dpy, &ev);
            if (ev.type == RS_X_EV_KEY_PRESS) {
                unsigned int st = ev.xkey.state & (RS_X_SHIFT_MASK | RS_X_CONTROL_MASK | RS_X_MOD1_MASK);
                if (ev.xkey.keycode_or_button == kc_print) {
                    if (st == RS_X_MOD1_MASK) push_cmd(RS_CMD_CAPTURE_WINDOW, 0);
                    else if (st == RS_X_CONTROL_MASK) push_cmd(RS_CMD_CAPTURE_FULLSCREEN, 0);
                    else if (st == RS_X_SHIFT_MASK) push_cmd(RS_CMD_CAPTURE_LAST_REGION, 0);
                    else push_cmd(RS_CMD_CAPTURE_REGION, 0);
                } else if (ev.xkey.keycode_or_button == kc_s && (st == (RS_X_CONTROL_MASK | RS_X_MOD1_MASK))) {
                    push_cmd(RS_CMD_CAPTURE_REGION, 0);
                } else if (ev.xkey.keycode_or_button == kc_o && (st == (RS_X_CONTROL_MASK | RS_X_SHIFT_MASK))) {
                    push_cmd(RS_CMD_CAPTURE_OCR, 0);
                } else if (ev.xkey.keycode_or_button == kc_r && (st == (RS_X_CONTROL_MASK | RS_X_SHIFT_MASK))) {
                    push_cmd(RS_CMD_TOGGLE_RECORD, 0);
                }
            }
        }
    }
    x11->XCloseDisplay(dpy);
    return NULL;
}

static void lockfile_path(char *buf, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) snprintf(buf, cap, "%s/redshot.lock", rt);
    else snprintf(buf, cap, "/tmp/redshot-%d.lock", (int)getuid());
}

static pid_t read_lock_pid(int fd) {
    char pbuf[32];
    memset(pbuf, 0, sizeof(pbuf));
    if (pread(fd, pbuf, sizeof(pbuf) - 1, 0) > 0) {
        long v = strtol(pbuf, NULL, 10);
        if (v > 1) return (pid_t)v;
    }
    return 0;
}

void rs_os_signal_existing_quit(void) {
    char path[256];
    lockfile_path(path, sizeof(path));
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        pid_t pid = read_lock_pid(fd);
        close(fd);
        if (pid > 1 && pid != getpid()) {
            kill(pid, SIGTERM);
            usleep(250000);
        }
    }
}

int32_t rs_os_single_instance_acquire(const uint8_t *mutex_name, size_t mlen,
                                      const uint8_t *win_title, size_t tlen) {
    (void)mutex_name; (void)mlen; (void)win_title; (void)tlen;
    char path[256];
    lockfile_path(path, sizeof(path));
    int fd = open(path, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return 1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        // Another instance is running — signal it with SIGUSR1 to open/raise the editor window!
        pid_t existing = read_lock_pid(fd);
        close(fd);
        if (existing > 1 && existing != getpid()) {
            kill(existing, SIGUSR1);
        }
        return 0;
    }
    char pbuf[32];
    int n = snprintf(pbuf, sizeof(pbuf), "%d\n", (int)getpid());
    if (ftruncate(fd, 0) == 0 && n > 0) {
        ssize_t wr = pwrite(fd, pbuf, (size_t)n, 0);
        (void)wr;
    }
    signal(SIGUSR1, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);
    g_lock_fd = fd;
    return 1;
}

void rs_os_single_instance_release(void) {
    if (g_lock_fd >= 0) {
        flock(g_lock_fd, LOCK_UN);
        close(g_lock_fd);
        g_lock_fd = -1;
    }
}

int32_t rs_os_tray_start(void) {
    if (g_pump_running) return 1;
    g_pump_stop = 0;
    if (pthread_create(&g_pump_th, NULL, hotkey_pump_thread, NULL) == 0) {
        g_pump_running = 1;
        return 1;
    }
    return 0;
}

void rs_os_tray_stop(void) {
    rs_video_stop(NULL, 0);
    rs_pin_close_all();
    if (g_pump_running) {
        g_pump_stop = 1;
        pthread_join(g_pump_th, NULL);
        g_pump_running = 0;
    }
}

int32_t rs_os_chmod_exec(const uint8_t *path, size_t len) {
    if (!path || len == 0 || len >= 2048) return 0;
    char p[2048];
    memcpy(p, path, len);
    p[len] = '\0';
    return chmod(p, 0755) == 0 ? 1 : 0;
}

void rs_os_attach_console(void) {}
void rs_os_set_tray_post_action(int32_t action_id) { (void)action_id; }
void rs_os_tray_notify(const uint8_t *t, size_t tl, const uint8_t *b, size_t bl) { (void)t; (void)tl; (void)b; (void)bl; }
int32_t rs_os_prtscn_registered(void) { return g_prtscn_ok ? 1 : 0; }
int32_t rs_os_claim_prtscn(void)      { return g_prtscn_ok ? 1 : 0; }
int32_t rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap) { (void)out_buf; (void)out_cap; return 0; }
int32_t rs_os_self_exe(uint8_t *out_buf, size_t out_cap) { (void)out_buf; (void)out_cap; return 0; }
int32_t rs_os_confirm_dialog(const uint8_t *t, size_t tl, const uint8_t *b, size_t bl) { (void)t; (void)tl; (void)b; (void)bl; return 0; }
void rs_os_open_folder(const uint8_t *path, size_t len) { (void)path; (void)len; }
void rs_os_set_autostart(int32_t enabled) { (void)enabled; }
void rs_os_play_shutter(void) {}
int32_t rs_clipboard_set_dib_and_png(const uint8_t *d, size_t dl, const uint8_t *p, size_t pl) { (void)d; (void)dl; (void)p; (void)pl; return 0; }
int32_t rs_clipboard_set_text(const uint8_t *u, size_t l) { (void)u; (void)l; return 0; }
int32_t rs_clipboard_get_text(uint8_t *o, size_t oc) { (void)o; (void)oc; return 0; }
uint64_t rs_clipboard_get_image_handle(void) { return 0; }
int32_t rs_dialog_save_as(const uint8_t *d, size_t dl, const uint8_t *n, size_t nl, uint8_t *o, size_t oc) { (void)d; (void)dl; (void)n; (void)nl; (void)o; (void)oc; return 0; }
int32_t rs_dialog_open_image(const uint8_t *d, size_t dl, uint8_t *o, size_t oc) { (void)d; (void)dl; (void)o; (void)oc; return 0; }
int32_t rs_dialog_pick_folder(const uint8_t *d, size_t dl, uint8_t *o, size_t oc) { (void)d; (void)dl; (void)o; (void)oc; return 0; }
int32_t rs_ocr_extract_rgba(uint32_t w, uint32_t h, const uint8_t *r, size_t rl, uint8_t *o, size_t oc) { (void)w; (void)h; (void)r; (void)rl; (void)o; (void)oc; return 0; }
static pthread_mutex_t g_vid_mtx = PTHREAD_MUTEX_INITIALIZER;
static pid_t           g_vid_pid = -1;
static uint64_t        g_vid_start_ms = 0;
static uint32_t        g_vid_fps = 30;
static char            g_vid_out_path[2048];

static uint64_t mono_ms_linux(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

int32_t rs_video_start(int32_t x, int32_t y, int32_t w, int32_t h,
                       int32_t fps, int32_t include_cursor,
                       const uint8_t *out_path, size_t out_path_len) {
    if (!out_path || out_path_len == 0 || out_path_len >= 2040) return 0;
    int32_t ew = w & ~1;
    int32_t eh = h & ~1;
    if (ew < 16 || eh < 16) return 0;
    int32_t use_fps = (fps >= 10 && fps <= 60) ? fps : 30;

    char path_buf[2048];
    memcpy(path_buf, out_path, out_path_len);
    path_buf[out_path_len] = '\0';

    pthread_mutex_lock(&g_vid_mtx);
    if (g_vid_pid > 0) {
        int st = 0;
        if (waitpid(g_vid_pid, &st, WNOHANG) == 0) {
            pthread_mutex_unlock(&g_vid_mtx);
            return 0;
        }
        g_vid_pid = -1;
    }

    const char *wl = getenv("WAYLAND_DISPLAY");
    const char *disp = rs_x11_display_name();
    int explicit_x11 = rs_x11_has_explicit_display();
    int has_wl = (!explicit_x11 && wl && wl[0]);
    int has_x11 = (disp && disp[0]);
    if (!has_wl && !has_x11) {
        pthread_mutex_unlock(&g_vid_mtx);
        return 0;
    }

    char geom[96], fps_s[16], size_s[48], input_s[320], cur_s[8];
    snprintf(geom, sizeof(geom), "%d,%d %dx%d", x, y, ew, eh);
    snprintf(fps_s, sizeof(fps_s), "%d", use_fps);
    snprintf(size_s, sizeof(size_s), "%dx%d", ew, eh);
    snprintf(input_s, sizeof(input_s), "%s+%d,%d", has_x11 ? disp : ":0.0", x, y);
    snprintf(cur_s, sizeof(cur_s), "%d", include_cursor ? 1 : 0);

    // Deterministic O_CLOEXEC pipe: detects missing wf-recorder/ffmpeg in <1ms with zero usleep race!
    int err_pipe[2] = { -1, -1 };
    if (pipe(err_pipe) != 0) {
        pthread_mutex_unlock(&g_vid_mtx);
        return 0;
    }
    fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(err_pipe[0]);
        close(err_pipe[1]);
        pthread_mutex_unlock(&g_vid_mtx);
        return 0;
    }
    if (pid == 0) {
        close(err_pipe[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        // Try wf-recorder on Wayland first; if missing and X11/XWayland DISPLAY is present, fall back to ffmpeg!
        if (has_wl) {
            char *argv[] = {
                "wf-recorder", "-g", geom, "-r", fps_s,
                "-c", "libx264", "-p", "preset=veryfast", "-p", "crf=18",
                "-f", path_buf, NULL
            };
            execvp("wf-recorder", argv);
        }
        if (has_x11) {
            char *argv[] = {
                "ffmpeg", "-y", "-loglevel", "error",
                "-f", "x11grab", "-framerate", fps_s,
                "-draw_mouse", cur_s, "-video_size", size_s,
                "-i", input_s,
                "-c:v", "libx264", "-preset", "veryfast", "-crf", "18",
                "-pix_fmt", "yuv420p", "-movflags", "+faststart",
                path_buf, NULL
            };
            execvp("ffmpeg", argv);
        }
        int err = errno ? errno : ENOENT;
        ssize_t nw = write(err_pipe[1], &err, sizeof(err));
        (void)nw;
        close(err_pipe[1]);
        _exit(127);
    }

    close(err_pipe[1]);
    int child_err = 0;
    ssize_t nr = read(err_pipe[0], &child_err, sizeof(child_err));
    close(err_pipe[0]);
    if (nr > 0) {
        // execvp failed deterministically (neither wf-recorder nor ffmpeg found)
        int st = 0;
        waitpid(pid, &st, 0);
        pthread_mutex_unlock(&g_vid_mtx);
        return 0;
    }

    // execvp succeeded — brief liveness check catches immediate compositor / x11grab startup errors
    usleep(120000);
    int st = 0;
    if (waitpid(pid, &st, WNOHANG) != 0) {
        pthread_mutex_unlock(&g_vid_mtx);
        return 0;
    }

    g_vid_pid = pid;
    g_vid_start_ms = mono_ms_linux();
    g_vid_fps = (uint32_t)use_fps;
    strncpy(g_vid_out_path, path_buf, sizeof(g_vid_out_path) - 1);
    g_vid_out_path[sizeof(g_vid_out_path) - 1] = '\0';
    pthread_mutex_unlock(&g_vid_mtx);
    return 1;
}

int32_t rs_video_start_window(uint64_t hwnd, int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t fps, int32_t include_cursor,
                              const uint8_t *out_path, size_t out_path_len,
                              int32_t *out_method, size_t out_method_len) {
    (void)hwnd;
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
    return rs_video_start(x, y, w, h, fps, include_cursor, out_path, out_path_len);
}

int32_t rs_video_stop(uint32_t *out_stats, size_t out_stats_len) {
    pthread_mutex_lock(&g_vid_mtx);
    pid_t pid = g_vid_pid;
    uint64_t start_ms = g_vid_start_ms;
    uint32_t fps = g_vid_fps;
    char out_copy[2048];
    memcpy(out_copy, g_vid_out_path, sizeof(out_copy));
    g_vid_pid = -1;
    g_vid_out_path[0] = '\0';
    pthread_mutex_unlock(&g_vid_mtx);

    if (pid <= 0) return 0;

    // SIGINT lets ffmpeg / wf-recorder finalize the MP4 moov atom cleanly
    kill(pid, SIGINT);
    int st = 0;
    int reaped = 0;
    for (int i = 0; i < 100; i++) {
        if (waitpid(pid, &st, WNOHANG) != 0) { reaped = 1; break; }
        usleep(50000);
    }
    if (!reaped) {
        kill(pid, SIGTERM);
        usleep(200000);
        if (waitpid(pid, &st, WNOHANG) == 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
        }
    }

    // Never lie about success if no valid MP4 file was written!
    struct stat sb;
    if (out_copy[0] == '\0' || stat(out_copy, &sb) != 0 || sb.st_size < 256) {
        return 0;
    }

    uint64_t elapsed = mono_ms_linux();
    uint32_t dur_ms = (elapsed >= start_ms) ? (uint32_t)(elapsed - start_ms) : 0u;
    uint32_t est_frames = (uint32_t)(((uint64_t)dur_ms * (uint64_t)fps) / 1000ULL);
    if (out_stats && out_stats_len >= 2) {
        out_stats[0] = est_frames;
        out_stats[1] = dur_ms;
    }
    return 1;
}

int32_t rs_video_is_recording(void) {
    pthread_mutex_lock(&g_vid_mtx);
    int32_t rec = 0;
    if (g_vid_pid > 0) {
        int st = 0;
        if (waitpid(g_vid_pid, &st, WNOHANG) == 0) {
            rec = 1;
        } else {
            g_vid_pid = -1;
        }
    }
    pthread_mutex_unlock(&g_vid_mtx);
    return rec;
}

uint32_t rs_video_elapsed_ms(void) {
    pthread_mutex_lock(&g_vid_mtx);
    uint32_t ms = 0;
    if (g_vid_pid > 0) {
        uint64_t now = mono_ms_linux();
        ms = (now >= g_vid_start_ms) ? (uint32_t)(now - g_vid_start_ms) : 0u;
    }
    pthread_mutex_unlock(&g_vid_mtx);
    return ms;
}

void rs_video_set_worker_mode(int32_t enabled) { (void)enabled; }
void rs_video_set_show_hud(int32_t show_hud) { (void)show_hud; }
int32_t rs_video_run_worker(const uint8_t *shm_name, size_t shm_name_len) {
    (void)shm_name; (void)shm_name_len;
    return 0;
}
