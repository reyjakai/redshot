#pragma once

// Minimal zero-header-dependency dynamic libX11.so.6 loader (standard LP64 X11 ABI).
// Avoids requiring libx11-dev at build time while supporting native X11 & XWayland at runtime!

#include <stdint.h>
#include <stddef.h>
#include <dlfcn.h>

typedef unsigned long RsXID;
typedef RsXID         RsWindow;
typedef RsXID         RsDrawable;
typedef RsXID         RsAtom;
typedef RsXID         RsCursor;
typedef RsXID         RsColormap;
typedef RsXID         RsKeySym;
typedef unsigned char RsKeyCode;
typedef int           RsBool;
typedef int           RsStatus;
typedef void          RsDisplay;
typedef void          RsVisual;
typedef void         *RsGC;

#define RS_X_NONE                0L
#define RS_X_ZPIXMAP             2
#define RS_X_ALLPLANES           (~0UL)
#define RS_X_INPUT_OUTPUT        1
#define RS_X_COPY_FROM_PARENT    0L
#define RS_X_PROP_MODE_REPLACE   0
#define RS_X_GRAB_MODE_ASYNC     1
#define RS_X_CURRENT_TIME        0L

#define RS_X_CW_BACK_PIXEL       (1L << 1)
#define RS_X_CW_BORDER_PIXEL     (1L << 3)
#define RS_X_CW_OVERRIDE_REDIR   (1L << 9)
#define RS_X_CW_EVENT_MASK       (1L << 11)

#define RS_X_KEY_PRESS_MASK      (1L << 0)
#define RS_X_KEY_RELEASE_MASK    (1L << 1)
#define RS_X_BUTTON_PRESS_MASK   (1L << 2)
#define RS_X_BUTTON_RELEASE_MASK (1L << 3)
#define RS_X_POINTER_MOTION_MASK (1L << 6)
#define RS_X_EXPOSURE_MASK       (1L << 15)
#define RS_X_STRUCTURE_MASK      (1L << 17)

#define RS_X_EV_KEY_PRESS        2
#define RS_X_EV_KEY_RELEASE      3
#define RS_X_EV_BUTTON_PRESS     4
#define RS_X_EV_BUTTON_RELEASE   5
#define RS_X_EV_MOTION_NOTIFY    6
#define RS_X_EV_EXPOSE           12
#define RS_X_EV_CONFIGURE_NOTIFY 22
#define RS_X_EV_CLIENT_MESSAGE   33

#define RS_X_SHIFT_MASK          (1 << 0)
#define RS_X_LOCK_MASK           (1 << 1)
#define RS_X_CONTROL_MASK        (1 << 2)
#define RS_X_MOD1_MASK           (1 << 3)
#define RS_X_MOD2_MASK           (1 << 4)

#define RS_XK_BackSpace          0xff08
#define RS_XK_Return             0xff0d
#define RS_XK_Escape             0xff1b
#define RS_XK_Delete             0xffff
#define RS_XK_space              0x0020
#define RS_XK_Print              0xff61
#define RS_XK_Left               0xff51
#define RS_XK_Up                 0xff52
#define RS_XK_Right              0xff53
#define RS_XK_Down               0xff54

typedef struct {
    int width, height;
    int xoffset;
    int format;
    char *data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    char *obdata;
    struct {
        void *create_image;
        int (*destroy_image)(void *);
        unsigned long (*get_pixel)(void *, int, int);
        int (*put_pixel)(void *, int, int, unsigned long);
        void *sub_image;
        int (*add_pixel)(void *, long);
    } f;
} RsXImage;

typedef struct {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    RsVisual *visual;
    RsWindow root;
    int c_class;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    RsBool save_under;
    RsColormap colormap;
    RsBool map_installed;
    int map_state;
    long all_event_masks;
    long your_event_mask;
    long do_not_propagate_mask;
    RsBool override_redirect;
    void *screen;
} RsXWindowAttributes;

typedef struct {
    RsXID background_pixmap;
    unsigned long background_pixel;
    RsXID border_pixmap;
    unsigned long border_pixel;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    RsBool save_under;
    long event_mask;
    long do_not_propagate_mask;
    RsBool override_redirect;
    RsColormap colormap;
    RsCursor cursor;
} RsXSetWindowAttributes;

typedef struct {
    int type;
    unsigned long serial;
    RsBool send_event;
    RsDisplay *display;
    RsWindow window;
    RsWindow root;
    RsWindow subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    unsigned int keycode_or_button;
    RsBool same_screen;
} RsXKeyButtonEvent;

typedef struct {
    int type;
    unsigned long serial;
    RsBool send_event;
    RsDisplay *display;
    RsWindow window;
    RsWindow root;
    RsWindow subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    char is_hint;
    RsBool same_screen;
} RsXMotionEvent;

typedef struct {
    int type;
    unsigned long serial;
    RsBool send_event;
    RsDisplay *display;
    RsWindow event;
    RsWindow window;
    int x, y;
    int width, height;
    int border_width;
    RsWindow above;
    RsBool override_redirect;
} RsXConfigureEvent;

typedef struct {
    int type;
    unsigned long serial;
    RsBool send_event;
    RsDisplay *display;
    RsWindow window;
    RsAtom message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
} RsXClientMessageEvent;

typedef union {
    int type;
    RsXKeyButtonEvent xkey;
    RsXKeyButtonEvent xbutton;
    RsXMotionEvent xmotion;
    RsXConfigureEvent xconfigure;
    RsXClientMessageEvent xclient;
    long pad[24];
} RsXEvent;

typedef int (*RsXErrorHandler)(RsDisplay *, void *);

typedef struct {
    RsXID  shmseg;
    int    shmid;
    char  *shmaddr;
    RsBool readOnly;
} RsXShmSegmentInfo;

typedef struct {
    void *lib;
    int   loaded;
    void *ext_lib;
    int   shm_loaded;
    void *comp_lib;
    int   comp_loaded;

    RsStatus    (*XInitThreads)(void);
    RsDisplay  *(*XOpenDisplay)(const char *);
    int         (*XCloseDisplay)(RsDisplay *);
    int         (*XDefaultScreen)(RsDisplay *);
    RsWindow    (*XRootWindow)(RsDisplay *, int);
    int         (*XDisplayWidth)(RsDisplay *, int);
    int         (*XDisplayHeight)(RsDisplay *, int);
    int         (*XDefaultDepth)(RsDisplay *, int);
    RsVisual   *(*XDefaultVisual)(RsDisplay *, int);
    RsGC        (*XDefaultGC)(RsDisplay *, int);
    RsWindow    (*XCreateWindow)(RsDisplay *, RsWindow, int, int, unsigned int, unsigned int,
                                 unsigned int, int, unsigned int, RsVisual *, unsigned long, RsXSetWindowAttributes *);
    int         (*XDestroyWindow)(RsDisplay *, RsWindow);
    int         (*XMapWindow)(RsDisplay *, RsWindow);
    int         (*XMapRaised)(RsDisplay *, RsWindow);
    int         (*XUnmapWindow)(RsDisplay *, RsWindow);
    int         (*XMoveWindow)(RsDisplay *, RsWindow, int, int);
    int         (*XMoveResizeWindow)(RsDisplay *, RsWindow, int, int, unsigned int, unsigned int);
    int         (*XStoreName)(RsDisplay *, RsWindow, const char *);
    int         (*XSelectInput)(RsDisplay *, RsWindow, long);
    int         (*XFlush)(RsDisplay *);
    int         (*XSync)(RsDisplay *, RsBool);
    int         (*XPending)(RsDisplay *);
    int         (*XNextEvent)(RsDisplay *, RsXEvent *);
    int         (*XConnectionNumber)(RsDisplay *);
    RsStatus    (*XGetWindowAttributes)(RsDisplay *, RsWindow, RsXWindowAttributes *);
    RsStatus    (*XGetGeometry)(RsDisplay *, RsDrawable, RsWindow *, int *, int *,
                                unsigned int *, unsigned int *, unsigned int *, unsigned int *);
    RsStatus    (*XQueryTree)(RsDisplay *, RsWindow, RsWindow *, RsWindow *, RsWindow **, unsigned int *);
    int         (*XFreePixmap)(RsDisplay *, RsXID);
    RsBool      (*XTranslateCoordinates)(RsDisplay *, RsWindow, RsWindow, int, int, int *, int *, RsWindow *);
    RsXImage   *(*XGetImage)(RsDisplay *, RsDrawable, int, int, unsigned int, unsigned int, unsigned long, int);
    RsXImage   *(*XCreateImage)(RsDisplay *, RsVisual *, unsigned int, int, int, char *, unsigned int, unsigned int, int, int);
    int         (*XPutImage)(RsDisplay *, RsDrawable, RsGC, RsXImage *, int, int, int, int, unsigned int, unsigned int);
    RsAtom      (*XInternAtom)(RsDisplay *, const char *, RsBool);
    RsStatus    (*XSetWMProtocols)(RsDisplay *, RsWindow, RsAtom *, int);
    int         (*XChangeProperty)(RsDisplay *, RsWindow, RsAtom, RsAtom, int, int, const unsigned char *, int);
    int         (*XGetWindowProperty)(RsDisplay *, RsWindow, RsAtom, long, long, RsBool, RsAtom,
                                      RsAtom *, int *, unsigned long *, unsigned long *, unsigned char **);
    int         (*XFree)(void *);
    RsKeyCode   (*XKeysymToKeycode)(RsDisplay *, RsKeySym);
    RsKeySym    (*XLookupKeysym)(RsXKeyButtonEvent *, int);
    int         (*XGrabKey)(RsDisplay *, int, unsigned int, RsWindow, RsBool, int, int);
    int         (*XUngrabKey)(RsDisplay *, int, unsigned int, RsWindow);
    int         (*XGrabPointer)(RsDisplay *, RsWindow, RsBool, unsigned int, int, int, RsWindow, RsCursor, unsigned long);
    int         (*XUngrabPointer)(RsDisplay *, unsigned long);
    int         (*XGrabKeyboard)(RsDisplay *, RsWindow, RsBool, int, int, unsigned long);
    int         (*XUngrabKeyboard)(RsDisplay *, unsigned long);
    RsCursor    (*XCreateFontCursor)(RsDisplay *, unsigned int);
    int         (*XDefineCursor)(RsDisplay *, RsWindow, RsCursor);
    int         (*XFreeCursor)(RsDisplay *, RsCursor);
    RsBool      (*XQueryPointer)(RsDisplay *, RsWindow, RsWindow *, RsWindow *, int *, int *, int *, int *, unsigned int *);
    int         (*XWarpPointer)(RsDisplay *, RsWindow, RsWindow, int, int, unsigned int, unsigned int, int, int);
    int         (*XSendEvent)(RsDisplay *, RsWindow, RsBool, long, RsXEvent *);
    RsXErrorHandler (*XSetErrorHandler)(RsXErrorHandler);

    // Optional MIT-SHM (libXext.so.6) for zero-copy local X11/Xvfb capture
    RsBool      (*XShmQueryExtension)(RsDisplay *);
    RsXImage   *(*XShmCreateImage)(RsDisplay *, RsVisual *, unsigned int, int, char *,
                                   RsXShmSegmentInfo *, unsigned int, unsigned int);
    RsStatus    (*XShmAttach)(RsDisplay *, RsXShmSegmentInfo *);
    RsStatus    (*XShmDetach)(RsDisplay *, RsXShmSegmentInfo *);
    RsBool      (*XShmGetImage)(RsDisplay *, RsDrawable, RsXImage *, int, int, unsigned long);

    // Optional XComposite (libXcomposite.so.1) for offscreen/occluded composited window pixmaps
    RsBool      (*XCompositeQueryExtension)(RsDisplay *, int *, int *);
    RsXID       (*XCompositeNameWindowPixmap)(RsDisplay *, RsWindow);
} RsX11Api;

extern RsX11Api   *rs_x11_api(void);
extern int         rs_x11_err_seen(void);
extern void        rs_x11_err_reset(void);
extern const char *rs_x11_display_name(void);
extern int         rs_x11_has_explicit_display(void);
extern RsDisplay  *rs_x11_open_display(void);
extern void        rs_linux_set_last_error(const char *fmt, ...);
extern void        rs_linux_clear_last_error(void);
extern void        rs_linux_set_last_method(int32_t method);
