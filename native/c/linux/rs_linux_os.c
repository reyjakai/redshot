// rs_linux_os.c — Dynamic X11 API loader, single-instance flock, X11 global hotkeys,
// XDG config/Pictures paths, .desktop autostart, xdg-open, and notify-send.

#include "rs_native.h"
#include "rs_linux_x11.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ============================================================================
// Dynamic libX11.so.6 Loader
// ============================================================================

static RsX11Api g_x11;
static int g_x11_init = 0;
static volatile int g_x11_err = 0;

static int x11_err_handler(RsDisplay *d, void *e) {
    (void)d; (void)e;
    g_x11_err = 1;
    return 0;
}

int rs_x11_err_seen(void) { return g_x11_err; }
void rs_x11_err_reset(void) { g_x11_err = 0; }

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
    LOAD_X(XSendEvent);
    LOAD_X(XSetErrorHandler);

    g_x11.XInitThreads();
    g_x11.XSetErrorHandler(x11_err_handler);
    g_x11.loaded = 1;
    return &g_x11;
}

// ============================================================================
// Command Queue + X11 Global Hotkey Pump Thread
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
static int             g_lock_fd = -1;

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

int32_t rs_os_poll_command(int32_t *out_arg, size_t out_arg_len) {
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
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }

    pthread_mutex_lock(&g_cmd_mtx);
    if (g_cnt == 0) pthread_cond_timedwait(&g_cmd_cv, &g_cmd_mtx, &ts);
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
    RsDisplay *dpy = x11->XOpenDisplay(NULL);
    if (!dpy) return NULL;
    int scr = x11->XDefaultScreen(dpy);
    RsWindow root = x11->XRootWindow(dpy, scr);

    RsKeyCode kc_print = x11->XKeysymToKeycode(dpy, RS_XK_Print);
    RsKeyCode kc_s     = x11->XKeysymToKeycode(dpy, 's');
    RsKeyCode kc_o     = x11->XKeysymToKeycode(dpy, 'o');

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
                }
            }
        }
    }
    x11->XCloseDisplay(dpy);
    return NULL;
}

int32_t rs_os_single_instance_acquire(const uint8_t *mutex_name, size_t mlen,
                                      const uint8_t *win_title, size_t tlen) {
    (void)mutex_name; (void)mlen; (void)win_title; (void)tlen;
    char path[256];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) snprintf(path, sizeof(path), "%s/redshot.lock", rt);
    else snprintf(path, sizeof(path), "/tmp/redshot-%d.lock", (int)getuid());
    int fd = open(path, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return 1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) { close(fd); return 0; }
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
    rs_pin_close_all();
    if (g_pump_running) {
        g_pump_stop = 1;
        pthread_join(g_pump_th, NULL);
        g_pump_running = 0;
    }
}

void rs_os_tray_notify(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen) {
    char tb[128], bb[512];
    size_t tn = tlen < sizeof(tb) - 1 ? tlen : sizeof(tb) - 1;
    size_t bn = blen < sizeof(bb) - 1 ? blen : sizeof(bb) - 1;
    memcpy(tb, title ? (const char *)title : "Redshot", tn); tb[tn] = '\0';
    memcpy(bb, body ? (const char *)body : "", bn); bb[bn] = '\0';
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); close(dn); }
        execlp("notify-send", "notify-send", "-a", "Redshot", tb, bb, (char *)NULL);
        _exit(0);
    }
}

int32_t rs_os_prtscn_registered(void) { return g_prtscn_ok ? 1 : 0; }
int32_t rs_os_claim_prtscn(void)      { return g_prtscn_ok ? 1 : 0; }

int32_t rs_os_local_appdata(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char tmp[512];
    if (xdg && xdg[0]) {
        snprintf(tmp, sizeof(tmp), "%s", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return 0;
        snprintf(tmp, sizeof(tmp), "%s/.config", home);
    }
    size_t n = strlen(tmp);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, tmp, n);
    return (int32_t)n;
}

int32_t rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s/Pictures", home);
    size_t n = strlen(tmp);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, tmp, n);
    return (int32_t)n;
}

uint64_t rs_os_local_unix_secs(void) {
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    return (uint64_t)(now + lt.tm_gmtoff);
}

void rs_os_open_folder(const uint8_t *path, size_t len) {
    if (!path || len == 0) return;
    char pbuf[1024];
    size_t n = len < sizeof(pbuf) - 1 ? len : sizeof(pbuf) - 1;
    memcpy(pbuf, path, n); pbuf[n] = '\0';
    mkdir(pbuf, 0755);
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDOUT_FILENO); dup2(dn, STDERR_FILENO); close(dn); }
        execlp("xdg-open", "xdg-open", pbuf, (char *)NULL);
        _exit(0);
    }
}

void rs_os_set_autostart(int32_t enabled) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[512], file[600];
    snprintf(dir, sizeof(dir), "%s/.config/autostart", home);
    snprintf(file, sizeof(file), "%s/redshot.desktop", dir);
    if (!enabled) {
        unlink(file);
        return;
    }
    mkdir(dir, 0755);
    char exe[512];
    ssize_t el = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (el <= 0) strcpy(exe, "redshot");
    else exe[el] = '\0';
    FILE *f = fopen(file, "w");
    if (f) {
        fprintf(f, "[Desktop Entry]\nType=Application\nName=Redshot\nExec=\"%s\" --tray\nX-GNOME-Autostart-enabled=true\n", exe);
        fclose(f);
    }
}

void rs_os_play_shutter(void) {}
