// rs_window.c — Thin Win32 Native Window & Lazy Vulkan 1.3 Surface Presenter
// All editor UI rendering, layout, hit-testing, scaling, dragging, and shortcuts live in pure Blood!

#include "rs_native.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#define WM_RS_WAKE_EDITOR (WM_APP + 201)

typedef struct RsVkCtx RsVkCtx;
extern RsVkCtx    *rs_vk_create(HWND hwnd, uint32_t w, uint32_t h);
extern void        rs_vk_destroy(RsVkCtx *c);
extern const char *rs_vk_gpu_name(const RsVkCtx *c);
extern int         rs_vk_present_bgra(RsVkCtx *c, const uint8_t *bgra, uint32_t w, uint32_t h);
extern HICON       rs_os_get_app_icon(int big);

typedef struct {
    HWND     hwnd;
    RsVkCtx *vk;
    int      win_w;
    int      win_h;
    int      hidden_smoke;
    int32_t  pending_ev;
    int32_t  ev_args[4];
} WinHost;

static WinHost g_win;

static void emit_raw(int32_t ev, int32_t a0, int32_t a1) {
    g_win.pending_ev = ev;
    g_win.ev_args[0] = a0;
    g_win.ev_args[1] = a1;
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

static LRESULT CALLBACK win_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        emit_raw(RS_WIN_EV_PAINT, 0, 0);
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        emit_raw(RS_WIN_EV_ENTER_SIZEMOVE, 0, 0);
        return 0;
    case WM_EXITSIZEMOVE:
        emit_raw(RS_WIN_EV_EXIT_SIZEMOVE, 0, 0);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        if (w >= 64 && h >= 64) {
            g_win.win_w = w;
            g_win.win_h = h;
            emit_raw(RS_WIN_EV_RESIZE, w, h);
        }
        return 0;
    }
    case WM_RS_WAKE_EDITOR:
        return 0;
    case WM_CLOSE:
        emit_raw(RS_WIN_EV_CLOSE, 0, 0);
        return 0;
    case WM_MOUSEMOVE:
        emit_raw(RS_WIN_EV_MOUSE_MOVE, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONDOWN:
        SetCapture(hwnd);
        emit_raw(RS_WIN_EV_MOUSE_DOWN, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        emit_raw(RS_WIN_EV_MOUSE_UP, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_CHAR:
        emit_raw(RS_WIN_EV_CHAR, (int32_t)wp, 0);
        return 0;
    case WM_KEYDOWN:
        emit_raw(RS_WIN_EV_KEY_DOWN, (int32_t)wp, cur_mods());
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

    static const wchar_t *kCls = L"RedshotVulkanWindowClass";
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = win_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = rs_os_get_app_icon(1);
    wc.hIconSm = rs_os_get_app_icon(0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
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
    if (title && title_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)title_len, wtitle, 255);
        if (n > 0) wtitle[n] = L'\0';
    }

    g_win.hwnd = CreateWindowExW(0, kCls, wtitle, WS_OVERLAPPEDWINDOW,
                                 wx, wy, ww, wh, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_win.hwnd) return 0;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_win.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    RECT cr;
    GetClientRect(g_win.hwnd, &cr);
    g_win.win_w = (cr.right > cr.left) ? (cr.right - cr.left) : ww;
    g_win.win_h = (cr.bottom > cr.top) ? (cr.bottom - cr.top) : wh;
    g_win.vk = rs_vk_create(g_win.hwnd, (uint32_t)g_win.win_w, (uint32_t)g_win.win_h);

    if (!hidden_smoke) {
        ShowWindow(g_win.hwnd, maximized ? SW_MAXIMIZE : SW_SHOW);
        SetForegroundWindow(g_win.hwnd);
    }
    return 1;
}

void rs_win_close(void) {
    if (g_win.vk) { rs_vk_destroy(g_win.vk); g_win.vk = NULL; }
    if (g_win.hwnd && IsWindow(g_win.hwnd)) DestroyWindow(g_win.hwnd);
    g_win.hwnd = NULL;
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
    WINDOWPLACEMENT wp = {0};
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(g_win.hwnd, &wp)) return 0;
    RECT r = wp.rcNormalPosition;
    out_vals[0] = r.left; out_vals[1] = r.top;
    out_vals[2] = r.right - r.left; out_vals[3] = r.bottom - r.top;
    out_vals[4] = (wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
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
    if (!g_win.hwnd || !bgra || w == 0 || h == 0 || bgra_len < (size_t)w * (size_t)h * 4) return 0;
    if (g_win.hidden_smoke) return 1;
    if (g_win.vk && rs_vk_present_bgra(g_win.vk, bgra, w, h)) return 1;

    // Software GDI fallback if Vulkan unavailable
    HDC wdc = GetDC(g_win.hwnd);
    if (!wdc) return 0;
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)w;
    bmi.bmiHeader.biHeight = -(LONG)h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(wdc, 0, 0, w, h, 0, 0, 0, h, bgra, &bmi, DIB_RGB_COLORS);
    ReleaseDC(g_win.hwnd, wdc);
    return 1;
}

int32_t rs_win_wait_event(int32_t *out_args, size_t out_args_len) {
    if (!g_win.hwnd || !IsWindow(g_win.hwnd)) return RS_WIN_EV_CLOSE;
    g_win.pending_ev = RS_WIN_EV_NONE;

    MSG msg;
    while (g_win.pending_ev == RS_WIN_EV_NONE && g_win.hwnd && IsWindow(g_win.hwnd)) {
        BOOL got = GetMessageW(&msg, NULL, 0, 0);
        if (got <= 0) return RS_WIN_EV_CLOSE;
        if (msg.message == WM_RS_WAKE_EDITOR) return RS_WIN_EV_NONE;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);

        // Coalesce bursty mouse moves / resizes before waking Blood
        if (g_win.pending_ev == RS_WIN_EV_MOUSE_MOVE || g_win.pending_ev == RS_WIN_EV_RESIZE) {
            int32_t coalescing = g_win.pending_ev;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE)) {
                if ((coalescing == RS_WIN_EV_MOUSE_MOVE && msg.message == WM_MOUSEMOVE) ||
                    (coalescing == RS_WIN_EV_RESIZE && msg.message == WM_SIZE)) {
                    PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE);
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                } else {
                    break;
                }
            }
        }
    }

    if (out_args) {
        size_t n = out_args_len < 4 ? out_args_len : 4;
        for (size_t i = 0; i < n; i++) out_args[i] = g_win.ev_args[i];
    }
    return g_win.pending_ev;
}
