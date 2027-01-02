// rs_pin.c — Floating Always-on-Top Pinned Screenshot Windows
// Drag anywhere to move, Wheel = opacity (25%..100%), Ctrl+Wheel = resize (25%..300%),
// Ctrl+C = copy, Right-Click / Double-Click / Esc = close. Process-local pin tracking.

#include "rs_native.h"

#include <windows.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PINS 64

typedef struct {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
    HBITMAP  bmp;
    BYTE     alpha;
    int      scale_pct;
} PinData;

static SRWLOCK g_pin_lock = SRWLOCK_INIT;
static HWND    g_pin_hwnds[MAX_PINS];

static void pin_register(HWND hwnd) {
    AcquireSRWLockExclusive(&g_pin_lock);
    for (int i = 0; i < MAX_PINS; i++) {
        if (g_pin_hwnds[i] == NULL) { g_pin_hwnds[i] = hwnd; break; }
    }
    ReleaseSRWLockExclusive(&g_pin_lock);
}

static void pin_unregister(HWND hwnd) {
    AcquireSRWLockExclusive(&g_pin_lock);
    for (int i = 0; i < MAX_PINS; i++) {
        if (g_pin_hwnds[i] == hwnd) { g_pin_hwnds[i] = NULL; break; }
    }
    ReleaseSRWLockExclusive(&g_pin_lock);
}

static LRESULT CALLBACK pin_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PinData *pd = (PinData *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCHITTEST:
        return HTCAPTION;

    case WM_NCLBUTTONDBLCLK:
    case WM_NCRBUTTONUP:
    case WM_RBUTTONUP:
        DestroyWindow(hwnd);
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if ((wp == 'C' || wp == 'c') && (GetKeyState(VK_CONTROL) & 0x8000) && pd != NULL) {
            size_t px_bytes = (size_t)pd->w * (size_t)pd->h * 4;
            size_t dib_sz = sizeof(BITMAPINFOHEADER) + px_bytes;
            uint8_t *dib = (uint8_t *)calloc(1, dib_sz);
            int copied = 0;
            if (dib != NULL) {
                BITMAPINFOHEADER *bih = (BITMAPINFOHEADER *)dib;
                bih->biSize = sizeof(BITMAPINFOHEADER);
                bih->biWidth = (LONG)pd->w;
                bih->biHeight = (LONG)pd->h;
                bih->biPlanes = 1;
                bih->biBitCount = 32;
                bih->biCompression = BI_RGB;
                bih->biSizeImage = (DWORD)px_bytes;
                uint8_t *dst = dib + sizeof(BITMAPINFOHEADER);
                for (uint32_t y = 0; y < pd->h; y++) {
                    const uint8_t *s = pd->rgba + (size_t)(pd->h - 1 - y) * (size_t)pd->w * 4;
                    uint8_t *d = dst + (size_t)y * (size_t)pd->w * 4;
                    for (uint32_t x = 0; x < pd->w; x++) {
                        d[x * 4 + 0] = s[x * 4 + 2];
                        d[x * 4 + 1] = s[x * 4 + 1];
                        d[x * 4 + 2] = s[x * 4 + 0];
                        d[x * 4 + 3] = 255;
                    }
                }
                copied = rs_clipboard_set_dib_and_png(dib, dib_sz, NULL, 0);
                free(dib);
            }
            if (copied) {
                rs_os_tray_notify((const uint8_t *)"Redshot Pin", 11,
                                  (const uint8_t *)"Copied pinned image to clipboard", 32);
            }
            return 0;
        }
        return 0;

    case WM_MOUSEWHEEL:
        if (pd != NULL) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                // Ctrl+Wheel resizes pinned image smoothly (25%..300%)
                int next_sc = pd->scale_pct + (delta > 0 ? 15 : -15);
                if (next_sc < 25) next_sc = 25;
                if (next_sc > 300) next_sc = 300;
                if (next_sc != pd->scale_pct) {
                    pd->scale_pct = next_sc;
                    int nw = (int)((pd->w * (uint32_t)next_sc) / 100u) + 4;
                    int nh = (int)((pd->h * (uint32_t)next_sc) / 100u) + 4;
                    if (nw < 32) nw = 32;
                    if (nh < 32) nh = 32;
                    SetWindowPos(hwnd, NULL, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            } else {
                int next = (int)pd->alpha + (delta > 0 ? 18 : -18);
                if (next < 64) next = 64;
                if (next > 255) next = 255;
                pd->alpha = (BYTE)next;
                SetLayeredWindowAttributes(hwnd, 0, pd->alpha, LWA_ALPHA);
            }
        }
        return 0;

    case WM_PAINT:
        if (pd != NULL) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT cr;
            GetClientRect(hwnd, &cr);
            int dw = (cr.right - cr.left) - 4;
            int dh = (cr.bottom - cr.top) - 4;
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;

            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, pd->bmp);
            if (dw == (int)pd->w && dh == (int)pd->h) {
                BitBlt(dc, 2, 2, dw, dh, mem, 0, 0, SRCCOPY);
            } else {
                SetStretchBltMode(dc, HALFTONE);
                StretchBlt(dc, 2, 2, dw, dh, mem, 0, 0, (int)pd->w, (int)pd->h, SRCCOPY);
            }
            SelectObject(mem, old);
            DeleteDC(mem);

            HPEN pen = CreatePen(PS_SOLID, 2, RGB(245, 22, 58));
            HGDIOBJ op = SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, 1, 1, cr.right - 1, cr.bottom - 1);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(pen);
            EndPaint(hwnd, &ps);
            return 0;
        }
        break;

    case WM_DESTROY:
        pin_unregister(hwnd);
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI pin_thread_proc(LPVOID arg) {
    PinData *pd = (PinData *)arg;
    if (pd == NULL) return 0;

    static const wchar_t *kPinCls = L"RedshotPinnedImageClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = pin_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_SIZEALL));
    wc.lpszClassName = kPinCls;
    RegisterClassExW(&wc);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)pd->w;
    bmi.bmiHeader.biHeight = -(LONG)pd->h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC scr = GetDC(NULL);
    pd->bmp = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, scr);
    if (pd->bmp != NULL && bits != NULL) {
        uint8_t *dst = (uint8_t *)bits;
        size_t npx = (size_t)pd->w * (size_t)pd->h;
        for (size_t i = 0; i < npx; i++) {
            dst[i * 4 + 0] = pd->rgba[i * 4 + 2];
            dst[i * 4 + 1] = pd->rgba[i * 4 + 1];
            dst[i * 4 + 2] = pd->rgba[i * 4 + 0];
            dst[i * 4 + 3] = 255;
        }
    }

    POINT pt;
    GetCursorPos(&pt);
    int win_w = (int)pd->w + 4;
    int win_h = (int)pd->h + 4;
    int wx = pt.x - win_w / 2;
    int wy = pt.y - win_h / 2;

    HMONITOR hm = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, &mi)) {
        if (wx + win_w > mi.rcWork.right) wx = mi.rcWork.right - win_w;
        if (wy + win_h > mi.rcWork.bottom) wy = mi.rcWork.bottom - win_h;
        if (wx < mi.rcWork.left) wx = mi.rcWork.left;
        if (wy < mi.rcWork.top) wy = mi.rcWork.top;
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kPinCls, L"Redshot Pin",
        WS_POPUP,
        wx, wy, win_w, win_h,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );

    if (hwnd != NULL) {
        pd->alpha = 255;
        pd->scale_pct = 100;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)pd);
        pin_register(hwnd);
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);

        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (pd->bmp) DeleteObject(pd->bmp);
    free(pd->rgba);
    free(pd);
    return 0;
}

int32_t rs_pin_spawn_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (rgba == NULL || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;
    PinData *pd = (PinData *)calloc(1, sizeof(PinData));
    if (pd == NULL) return 0;
    size_t sz = (size_t)w * (size_t)h * 4;
    pd->rgba = (uint8_t *)malloc(sz);
    if (pd->rgba == NULL) {
        free(pd);
        return 0;
    }
    memcpy(pd->rgba, rgba, sz);
    pd->w = w;
    pd->h = h;
    HANDLE th = CreateThread(NULL, 0, pin_thread_proc, pd, 0, NULL);
    if (th == NULL) {
        free(pd->rgba);
        free(pd);
        return 0;
    }
    CloseHandle(th);
    return 1;
}

void rs_pin_close_all(void) {
    HWND snapshot[MAX_PINS];
    AcquireSRWLockShared(&g_pin_lock);
    memcpy(snapshot, g_pin_hwnds, sizeof(snapshot));
    ReleaseSRWLockShared(&g_pin_lock);
    for (int i = 0; i < MAX_PINS; i++) {
        if (snapshot[i] != NULL && IsWindow(snapshot[i])) {
            PostMessageW(snapshot[i], WM_CLOSE, 0, 0);
        }
    }
}
