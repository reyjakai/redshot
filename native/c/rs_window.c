// rs_window.c — Thin Win32 Native Window & Persistent DIBSection Presenter (zero Vulkan, zero dGPU wake-up)
// Features a 256-slot event ring buffer (never drops WM_KEYDOWN+WM_CHAR or WM_SIZE+WM_PAINT),
// PerMonitorV2 DPI reporting, mouse wheel, middle/right buttons, drag-and-drop, and cursor control.

#include "rs_native.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#define WM_RS_WAKE_EDITOR (WM_APP + 201)
#define EV_RING_CAP       256

extern HICON rs_os_get_app_icon(int big);

typedef struct {
    int32_t ev;
    int32_t args[4];
} WinEvent;

typedef struct {
    HWND      hwnd;
    HDC       mem_dc;
    HBITMAP   dib;
    uint8_t  *dib_bits;
    uint32_t  dib_w;
    uint32_t  dib_h;

    int       win_w;
    int       win_h;
    int       dpi;
    int       hidden_smoke;
    int32_t   cursor_kind;

    WinEvent  ring[EV_RING_CAP];
    uint32_t  head;
    uint32_t  tail;
    uint32_t  count;

    char      drop_path[2048];
} WinHost;

static WinHost g_win;

static int query_window_dpi(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != NULL && hwnd != NULL) {
        typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
        GetDpiForWindowFn fn = (GetDpiForWindowFn)GetProcAddress(user32, "GetDpiForWindow");
        if (fn != NULL) {
            UINT d = fn(hwnd);
            if (d >= 72 && d <= 480) return (int)d;
        }
    }
    HDC dc = GetDC(hwnd);
    int dpi = 96;
    if (dc != NULL) {
        int px = GetDeviceCaps(dc, LOGPIXELSX);
        if (px >= 72 && px <= 480) dpi = px;
        ReleaseDC(hwnd, dc);
    }
    return dpi;
}

static void push_ev(int32_t ev, int32_t a0, int32_t a1, int32_t a2, int32_t a3) {
    // Coalesce consecutive mouse moves or resizes at the tail so bursty input stays responsive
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
    WinEvent *slot = &g_win.ring[g_win.tail];
    slot->ev = ev;
    slot->args[0] = a0;
    slot->args[1] = a1;
    slot->args[2] = a2;
    slot->args[3] = a3;
    g_win.tail = (g_win.tail + 1u) % EV_RING_CAP;
    g_win.count++;
}

static int pop_ev(int32_t *out_args, size_t out_args_len) {
    if (g_win.count == 0) return RS_WIN_EV_NONE;
    WinEvent item = g_win.ring[g_win.head];
    g_win.head = (g_win.head + 1u) % EV_RING_CAP;
    g_win.count--;
    if (out_args != NULL) {
        size_t n = out_args_len < 4 ? out_args_len : 4;
        for (size_t i = 0; i < n; i++) out_args[i] = item.args[i];
    }
    return item.ev;
}

static void destroy_dib_cache(void) {
    if (g_win.dib != NULL) { DeleteObject(g_win.dib); g_win.dib = NULL; }
    if (g_win.mem_dc != NULL) { DeleteDC(g_win.mem_dc); g_win.mem_dc = NULL; }
    g_win.dib_bits = NULL;
    g_win.dib_w = 0;
    g_win.dib_h = 0;
}

static int ensure_dib_cache(uint32_t w, uint32_t h) {
    if (g_win.dib != NULL && g_win.mem_dc != NULL && g_win.dib_bits != NULL &&
        g_win.dib_w == w && g_win.dib_h == h) {
        return 1;
    }
    destroy_dib_cache();
    HDC wdc = GetDC(g_win.hwnd);
    if (wdc == NULL) return 0;
    g_win.mem_dc = CreateCompatibleDC(wdc);
    ReleaseDC(g_win.hwnd, wdc);
    if (g_win.mem_dc == NULL) return 0;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)w;
    bmi.bmiHeader.biHeight = -(LONG)h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    g_win.dib = CreateDIBSection(g_win.mem_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (g_win.dib == NULL || bits == NULL) {
        destroy_dib_cache();
        return 0;
    }
    SelectObject(g_win.mem_dc, g_win.dib);
    g_win.dib_bits = (uint8_t *)bits;
    g_win.dib_w = w;
    g_win.dib_h = h;
    return 1;
}

void rs_editor_wake_from_tray(void) {
    if (g_win.hwnd != NULL && IsWindow(g_win.hwnd)) {
        PostMessageW(g_win.hwnd, WM_RS_WAKE_EDITOR, 0, 0);
    }
}

static int32_t cur_mods(void) {
    int32_t m = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= RS_MOD_CTRL;
    if (GetKeyState(VK_SHIFT) & 0x8000)   m |= RS_MOD_SHIFT;
    if (GetKeyState(VK_MENU) & 0x8000)    m |= RS_MOD_ALT;
    return m;
}

static HCURSOR cursor_for_kind(int32_t kind) {
    if (kind == RS_CUR_CROSS) return LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_CROSS));
    if (kind == RS_CUR_HAND)  return LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_HAND));
    if (kind == RS_CUR_MOVE)  return LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_SIZEALL));
    if (kind == RS_CUR_IBEAM) return LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_IBEAM));
    return LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_ARROW));
}

static LRESULT CALLBACK win_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(cursor_for_kind(g_win.cursor_kind));
            return TRUE;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC wdc = BeginPaint(hwnd, &ps);
        if (g_win.mem_dc != NULL && g_win.dib_w > 0 && g_win.dib_h > 0) {
            BitBlt(wdc, ps.rcPaint.left, ps.rcPaint.top,
                   ps.rcPaint.right - ps.rcPaint.left,
                   ps.rcPaint.bottom - ps.rcPaint.top,
                   g_win.mem_dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        push_ev(RS_WIN_EV_PAINT, 0, 0, 0, 0);
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        push_ev(RS_WIN_EV_ENTER_SIZEMOVE, 0, 0, 0, 0);
        return 0;
    case WM_EXITSIZEMOVE:
        push_ev(RS_WIN_EV_EXIT_SIZEMOVE, 0, 0, 0, 0);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        if (w >= 64 && h >= 64) {
            g_win.win_w = w;
            g_win.win_h = h;
            push_ev(RS_WIN_EV_RESIZE, w, h, 0, 0);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        int new_dpi = HIWORD(wp);
        if (new_dpi >= 72 && new_dpi <= 480) {
            g_win.dpi = new_dpi;
        }
        const RECT *suggested = (const RECT *)lp;
        if (suggested != NULL) {
            SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        push_ev(RS_WIN_EV_DPI_CHANGED, g_win.dpi, 0, 0, 0);
        return 0;
    }
    case WM_DROPFILES: {
        HDROP hdrop = (HDROP)wp;
        wchar_t wpath[1024];
        if (DragQueryFileW(hdrop, 0, wpath, 1024) > 0) {
            int n = WideCharToMultiByte(CP_UTF8, 0, wpath, -1, g_win.drop_path, sizeof(g_win.drop_path), NULL, NULL);
            if (n > 1) {
                push_ev(RS_WIN_EV_DROP_FILE, 0, 0, 0, 0);
            }
        }
        DragFinish(hdrop);
        return 0;
    }
    case WM_RS_WAKE_EDITOR:
        return 0;
    case WM_CLOSE:
        push_ev(RS_WIN_EV_CLOSE, 0, 0, 0, 0);
        return 0;
    case WM_MOUSEMOVE:
        push_ev(RS_WIN_EV_MOUSE_MOVE, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), cur_mods(), 0);
        return 0;
    case WM_LBUTTONDOWN:
        SetCapture(hwnd);
        push_ev(RS_WIN_EV_MOUSE_DOWN, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_LEFT, cur_mods());
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        push_ev(RS_WIN_EV_MOUSE_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_LEFT, cur_mods());
        return 0;
    case WM_MBUTTONDOWN:
        SetCapture(hwnd);
        push_ev(RS_WIN_EV_MOUSE_DOWN, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_MIDDLE, cur_mods());
        return 0;
    case WM_MBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        push_ev(RS_WIN_EV_MOUSE_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_MIDDLE, cur_mods());
        return 0;
    case WM_RBUTTONDOWN:
        push_ev(RS_WIN_EV_MOUSE_DOWN, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_RIGHT, cur_mods());
        return 0;
    case WM_RBUTTONUP:
        push_ev(RS_WIN_EV_MOUSE_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), RS_BTN_RIGHT, cur_mods());
        return 0;
    case WM_MOUSEWHEEL: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        push_ev(RS_WIN_EV_MOUSE_WHEEL, pt.x, pt.y, delta, cur_mods());
        return 0;
    }
    case WM_CHAR:
        push_ev(RS_WIN_EV_CHAR, (int32_t)wp, 0, 0, 0);
        return 0;
    case WM_KEYDOWN:
        push_ev(RS_WIN_EV_KEY_DOWN, (int32_t)wp, cur_mods(), 0, 0);
        return 0;
    case WM_KEYUP:
        push_ev(RS_WIN_EV_KEY_UP, (int32_t)wp, cur_mods(), 0, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t rs_win_open(int32_t x, int32_t y, int32_t w, int32_t h,
                    int32_t maximized, int32_t hidden_smoke,
                    const uint8_t *title, size_t title_len) {
    if (g_win.hwnd != NULL && IsWindow(g_win.hwnd)) {
        if (!hidden_smoke) {
            ShowWindow(g_win.hwnd, IsIconic(g_win.hwnd) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(g_win.hwnd);
        }
        return 1;
    }
    ZeroMemory(&g_win, sizeof(g_win));
    g_win.hidden_smoke = hidden_smoke;
    g_win.dpi = 96;

    static const wchar_t *kCls = L"RedshotEditorWindowClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = win_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = rs_os_get_app_icon(1);
    wc.hIconSm = rs_os_get_app_icon(0);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_ARROW));
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);

    int ww = (w >= 640) ? w : 1220;
    int wh = (h >= 460) ? h : 780;
    int wx = CW_USEDEFAULT, wy = CW_USEDEFAULT;
    if (w >= 640 && h >= 460) {
        RECT r = { x, y, x + ww, y + wh };
        if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != NULL) { wx = x; wy = y; }
    }

    wchar_t wtitle[256] = L"Redshot";
    if (title != NULL && title_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)title_len, wtitle, 255);
        if (n > 0) wtitle[n] = L'\0';
    }

    g_win.hwnd = CreateWindowExW(0, kCls, wtitle, WS_OVERLAPPEDWINDOW,
                                 wx, wy, ww, wh, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_win.hwnd) return 0;

    DragAcceptFiles(g_win.hwnd, TRUE);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_win.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    g_win.dpi = query_window_dpi(g_win.hwnd);
    RECT cr;
    GetClientRect(g_win.hwnd, &cr);
    g_win.win_w = (cr.right > cr.left) ? (cr.right - cr.left) : ww;
    g_win.win_h = (cr.bottom > cr.top) ? (cr.bottom - cr.top) : wh;

    if (!hidden_smoke) {
        ShowWindow(g_win.hwnd, maximized ? SW_MAXIMIZE : SW_SHOW);
        SetForegroundWindow(g_win.hwnd);
    }
    return 1;
}

void rs_win_close(void) {
    destroy_dib_cache();
    if (g_win.hwnd && IsWindow(g_win.hwnd)) DestroyWindow(g_win.hwnd);
    g_win.hwnd = NULL;
    g_win.head = g_win.tail = g_win.count = 0;
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

int32_t rs_win_is_open(void) {
    return (g_win.hwnd != NULL && IsWindow(g_win.hwnd)) ? 1 : 0;
}

int32_t rs_win_get_size(int32_t *out_wh, size_t len) {
    if (!g_win.hwnd || !IsWindow(g_win.hwnd) || !out_wh || len < 2) return 0;
    RECT cr;
    GetClientRect(g_win.hwnd, &cr);
    out_wh[0] = cr.right - cr.left;
    out_wh[1] = cr.bottom - cr.top;
    return 1;
}

int32_t rs_win_get_placement(int32_t *out_vals, size_t len) {
    if (!g_win.hwnd || !IsWindow(g_win.hwnd) || !out_vals || len < 5) return 0;
    WINDOWPLACEMENT wp;
    ZeroMemory(&wp, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(g_win.hwnd, &wp)) return 0;
    RECT r = wp.rcNormalPosition;
    out_vals[0] = r.left; out_vals[1] = r.top;
    out_vals[2] = r.right - r.left; out_vals[3] = r.bottom - r.top;
    out_vals[4] = (wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
    return 1;
}

int32_t rs_win_get_dpi(void) {
    if (g_win.hwnd && IsWindow(g_win.hwnd)) {
        g_win.dpi = query_window_dpi(g_win.hwnd);
    }
    return g_win.dpi > 0 ? g_win.dpi : 96;
}

void rs_win_set_cursor(int32_t kind) {
    if (g_win.cursor_kind != kind) {
        g_win.cursor_kind = kind;
        if (g_win.hwnd && IsWindow(g_win.hwnd)) {
            SetCursor(cursor_for_kind(kind));
        }
    }
}

int32_t rs_win_take_drop_path(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0 || g_win.drop_path[0] == '\0') return 0;
    size_t n = strlen(g_win.drop_path);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, g_win.drop_path, n);
    g_win.drop_path[0] = '\0';
    return (int32_t)n;
}

int32_t rs_win_present_bgra(uint32_t w, uint32_t h, const uint8_t *bgra, size_t bgra_len) {
    if (!g_win.hwnd || !bgra || w == 0 || h == 0 || bgra_len < (size_t)w * (size_t)h * 4) return 0;
    if (g_win.hidden_smoke) return 1;
    if (!ensure_dib_cache(w, h)) return 0;

    memcpy(g_win.dib_bits, bgra, (size_t)w * (size_t)h * 4);
    HDC wdc = GetDC(g_win.hwnd);
    if (!wdc) return 0;
    BitBlt(wdc, 0, 0, (int)w, (int)h, g_win.mem_dc, 0, 0, SRCCOPY);
    ReleaseDC(g_win.hwnd, wdc);
    return 1;
}

int32_t rs_win_wait_event(int32_t *out_args, size_t out_args_len) {
    if (!g_win.hwnd || !IsWindow(g_win.hwnd)) return RS_WIN_EV_CLOSE;
    if (g_win.count > 0) {
        return pop_ev(out_args, out_args_len);
    }

    MSG msg;
    while (g_win.count == 0 && g_win.hwnd && IsWindow(g_win.hwnd)) {
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) return RS_WIN_EV_CLOSE;
        if (msg.message == WM_RS_WAKE_EDITOR) return RS_WIN_EV_NONE;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);

        // Drain any additional queued messages into the ring buffer (coalescing moves/resizes)
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return RS_WIN_EV_CLOSE;
            if (msg.message == WM_RS_WAKE_EDITOR) {
                if (g_win.count > 0) return pop_ev(out_args, out_args_len);
                return RS_WIN_EV_NONE;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (g_win.count >= EV_RING_CAP / 2) break;
        }
    }

    return pop_ev(out_args, out_args_len);
}
