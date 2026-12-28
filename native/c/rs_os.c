// rs_os.c — Windows OS integrations for Redshot:
//   - Single-instance mutex + bring-to-front
//   - Main window attachment: DWM dark mode, embedded PE icon, WM_CLOSE hide-to-tray,
//     multi-monitor window placement save/restore
//   - Dedicated STA helper thread ("rs-os-pump"):
//     - System tray icon + right-click context menu + balloon notifications
//     - Global hotkeys: PrintScreen, Alt+PrintScreen, Ctrl+PrintScreen, Shift+PrintScreen,
//       plus Ctrl+Alt+S fallback if Windows Snipping Tool owns PrintScreen.

#include "rs_native.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RS_CMD_RING_CAP         64
#define RS_TRAY_ICON_ID         1

#define WM_RS_UI_WAKE           (WM_APP + 1)
#define WM_RS_TRAY              (WM_APP + 101)
#define WM_RS_NOTIFY            (WM_APP + 102)
#define WM_RS_SHUTDOWN          (WM_APP + 105)

#define IDM_CAP_REGION          2001
#define IDM_CAP_WINDOW          2002
#define IDM_CAP_FULLSCREEN      2003
#define IDM_CAP_LAST            2004
#define IDM_OPEN_EDITOR         2005
#define IDM_OPEN_FOLDER         2006
#define IDM_MODE_ASK            2010
#define IDM_MODE_EDITOR         2011
#define IDM_MODE_CLIPBOARD      2012
#define IDM_MODE_SAVE           2013
#define IDM_MODE_COPY_SAVE      2014
#define IDM_QUIT                2099

#define HK_REGION               3001
#define HK_WINDOW               3002
#define HK_FULLSCREEN           3003
#define HK_LAST_REGION          3004
#define HK_FALLBACK_REGION      3005

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

typedef struct {
    int32_t cmd;
    int32_t arg;
} RsCmdItem;

static SRWLOCK      g_cmd_lock = SRWLOCK_INIT;
static RsCmdItem    g_cmd_ring[RS_CMD_RING_CAP];
static uint32_t     g_cmd_head = 0, g_cmd_tail = 0, g_cmd_count = 0;

static HANDLE       g_mutex = NULL;
static HWND         g_main_hwnd = NULL;
static WNDPROC      g_orig_wndproc = NULL;
static volatile LONG g_min_to_tray = 1;
static volatile LONG g_allow_quit = 0;
static volatile LONG g_prtscn_ok = 0;

static HANDLE       g_pump_thread = NULL;
static HWND         g_tray_hwnd = NULL;
static HICON        g_app_icon_lg = NULL;
static HICON        g_app_icon_sm = NULL;
static int          g_tray_added = 0;

static SRWLOCK      g_notify_lock = SRWLOCK_INIT;
static wchar_t      g_notify_title[64] = L"";
static wchar_t      g_notify_body[256] = L"";

static wchar_t *utf8_to_wide_alloc(const uint8_t *src, size_t len) {
    if (src == NULL || len == 0) return (wchar_t *)calloc(1, sizeof(wchar_t));
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, NULL, 0);
    if (n <= 0) return (wchar_t *)calloc(1, sizeof(wchar_t));
    wchar_t *b = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
    if (b == NULL) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, b, n);
    b[n] = L'\0';
    return b;
}

static void push_cmd(int32_t cmd, int32_t arg) {
    AcquireSRWLockExclusive(&g_cmd_lock);
    if (g_cmd_count == RS_CMD_RING_CAP) {
        g_cmd_head = (g_cmd_head + 1u) % RS_CMD_RING_CAP;
        g_cmd_count--;
    }
    g_cmd_ring[g_cmd_tail].cmd = cmd;
    g_cmd_ring[g_cmd_tail].arg = arg;
    g_cmd_tail = (g_cmd_tail + 1u) % RS_CMD_RING_CAP;
    g_cmd_count++;
    ReleaseSRWLockExclusive(&g_cmd_lock);
    rs_os_wake_ui();
}

int32_t rs_os_poll_command(int32_t *out_arg, size_t out_arg_len) {
    int32_t cmd = RS_CMD_NONE;
    int32_t arg = 0;
    AcquireSRWLockExclusive(&g_cmd_lock);
    if (g_cmd_count > 0) {
        cmd = g_cmd_ring[g_cmd_head].cmd;
        arg = g_cmd_ring[g_cmd_head].arg;
        g_cmd_head = (g_cmd_head + 1u) % RS_CMD_RING_CAP;
        g_cmd_count--;
    }
    ReleaseSRWLockExclusive(&g_cmd_lock);
    if (out_arg != NULL && out_arg_len >= 1) out_arg[0] = arg;
    return cmd;
}

void rs_os_wake_ui(void) {
    HWND h = g_main_hwnd;
    if (h != NULL && IsWindow(h)) {
        PostMessageW(h, WM_RS_UI_WAKE, 0, 0);
    }
}

static HICON create_fallback_icon(int sz) {
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sz;
    bmi.bmiHeader.biHeight = -sz;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC scr = GetDC(NULL);
    HBITMAP color = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HBITMAP mask = CreateBitmap(sz, sz, 1, 1, NULL);
    ReleaseDC(NULL, scr);
    if (color == NULL || bits == NULL || mask == NULL) {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
        return NULL;
    }

    uint8_t *px = (uint8_t *)bits;
    float c = (float)sz * 0.5f;
    float r_outer = (float)sz * 0.45f;
    float r_ring = (float)sz * 0.22f;
    for (int y = 0; y < sz; y++) {
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - c;
            float dy = (float)y + 0.5f - c;
            float d = sqrtf(dx * dx + dy * dy);
            uint8_t r = 0, g = 0, b = 0, a = 0;
            if (d <= r_outer) {
                r = 240; g = 20; b = 56; a = 255;
                if (fabsf(d - r_ring) <= 1.4f || d <= 2.2f) {
                    r = 255; g = 255; b = 255;
                }
            }
            size_t idx = ((size_t)y * (size_t)sz + (size_t)x) * 4;
            px[idx + 0] = b; px[idx + 1] = g; px[idx + 2] = r; px[idx + 3] = a;
        }
    }

    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON hico = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return hico;
}

static void ensure_icons(void) {
    if (g_app_icon_lg != NULL) return;
    HINSTANCE inst = GetModuleHandleW(NULL);
    g_app_icon_lg = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    g_app_icon_sm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (g_app_icon_lg == NULL) g_app_icon_lg = create_fallback_icon(32);
    if (g_app_icon_sm == NULL) g_app_icon_sm = create_fallback_icon(16);
}

int32_t rs_os_single_instance_acquire(const uint8_t *mutex_name, size_t mlen,
                                      const uint8_t *win_title, size_t tlen) {
    wchar_t *wmut = utf8_to_wide_alloc(mutex_name, mlen);
    HANDLE h = CreateMutexW(NULL, TRUE, wmut);
    DWORD err = GetLastError();
    free(wmut);
    if (h == NULL) return 1;
    if (err == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        wchar_t *wt = utf8_to_wide_alloc(win_title, tlen);
        HWND existing = FindWindowW(NULL, wt);
        free(wt);
        if (existing != NULL) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        return 0;
    }
    g_mutex = h;
    return 1;
}

void rs_os_single_instance_release(void) {
    if (g_mutex != NULL) {
        ReleaseMutex(g_mutex);
        CloseHandle(g_mutex);
        g_mutex = NULL;
    }
}

static LRESULT CALLBACK main_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_RS_UI_WAKE) return 0;
    if (msg == WM_CLOSE) {
        if (!InterlockedCompareExchange(&g_allow_quit, 0, 0) &&
            InterlockedCompareExchange(&g_min_to_tray, 0, 0)) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        push_cmd(RS_CMD_QUIT, 0);
    }
    return CallWindowProcW(g_orig_wndproc, hwnd, msg, wp, lp);
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_HOTKEY:
        if (wp == HK_REGION || wp == HK_FALLBACK_REGION) push_cmd(RS_CMD_CAPTURE_REGION, 0);
        else if (wp == HK_WINDOW)      push_cmd(RS_CMD_CAPTURE_WINDOW, 0);
        else if (wp == HK_FULLSCREEN)  push_cmd(RS_CMD_CAPTURE_FULLSCREEN, 0);
        else if (wp == HK_LAST_REGION) push_cmd(RS_CMD_CAPTURE_LAST_REGION, 0);
        return 0;

    case WM_RS_TRAY:
        if (LOWORD(lp) == WM_LBUTTONDBLCLK) {
            push_cmd(RS_CMD_OPEN_EDITOR, 0);
            return 0;
        }
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, IDM_CAP_REGION,     L"Capture Region\tPrintScreen");
            AppendMenuW(menu, MF_STRING, IDM_CAP_WINDOW,     L"Capture Active Window\tAlt+PrtScn");
            AppendMenuW(menu, MF_STRING, IDM_CAP_FULLSCREEN, L"Capture Full Screen\tCtrl+PrtScn");
            AppendMenuW(menu, MF_STRING, IDM_CAP_LAST,       L"Capture Last Region\tShift+PrtScn");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, IDM_OPEN_EDITOR,    L"Open Redshot Editor");
            AppendMenuW(menu, MF_STRING, IDM_OPEN_FOLDER,    L"Open Screenshots Folder");

            HMENU sub = CreatePopupMenu();
            AppendMenuW(sub, MF_STRING, IDM_MODE_ASK,       L"Ask (Popup Menu)");
            AppendMenuW(sub, MF_STRING, IDM_MODE_EDITOR,    L"Open in Editor");
            AppendMenuW(sub, MF_STRING, IDM_MODE_CLIPBOARD, L"Copy to Clipboard");
            AppendMenuW(sub, MF_STRING, IDM_MODE_SAVE,      L"Quick Save");
            AppendMenuW(sub, MF_STRING, IDM_MODE_COPY_SAVE, L"Copy + Quick Save");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"After Capture");

            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, IDM_QUIT, L"Exit Redshot");

            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            BOOL sel = TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                        pt.x, pt.y, hwnd, NULL);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            DestroyMenu(menu);

            switch ((int)sel) {
            case IDM_CAP_REGION:     push_cmd(RS_CMD_CAPTURE_REGION, 0); break;
            case IDM_CAP_WINDOW:     push_cmd(RS_CMD_CAPTURE_WINDOW, 0); break;
            case IDM_CAP_FULLSCREEN: push_cmd(RS_CMD_CAPTURE_FULLSCREEN, 0); break;
            case IDM_CAP_LAST:       push_cmd(RS_CMD_CAPTURE_LAST_REGION, 0); break;
            case IDM_OPEN_EDITOR:    push_cmd(RS_CMD_OPEN_EDITOR, 0); break;
            case IDM_OPEN_FOLDER:    push_cmd(RS_CMD_OPEN_FOLDER, 0); break;
            case IDM_MODE_ASK:       push_cmd(RS_CMD_SET_POST_ACTION, 0); break;
            case IDM_MODE_EDITOR:    push_cmd(RS_CMD_SET_POST_ACTION, 1); break;
            case IDM_MODE_CLIPBOARD: push_cmd(RS_CMD_SET_POST_ACTION, 2); break;
            case IDM_MODE_SAVE:      push_cmd(RS_CMD_SET_POST_ACTION, 3); break;
            case IDM_MODE_COPY_SAVE: push_cmd(RS_CMD_SET_POST_ACTION, 4); break;
            case IDM_QUIT:
                InterlockedExchange(&g_allow_quit, 1);
                push_cmd(RS_CMD_QUIT, 0);
                break;
            default: break;
            }
            return 0;
        }
        break;

    case WM_RS_NOTIFY:
        if (g_tray_added) {
            NOTIFYICONDATAW nid;
            ZeroMemory(&nid, sizeof(nid));
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = RS_TRAY_ICON_ID;
            nid.uFlags = NIF_INFO;
            nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
            AcquireSRWLockShared(&g_notify_lock);
            wcsncpy(nid.szInfoTitle, g_notify_title, 63);
            wcsncpy(nid.szInfo, g_notify_body, 255);
            ReleaseSRWLockShared(&g_notify_lock);
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
        return 0;

    case WM_RS_SHUTDOWN:
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI pump_thread_proc(LPVOID arg) {
    (void)arg;
    static const wchar_t *kTrayCls = L"RedshotTrayPumpClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = tray_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = kTrayCls;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, kTrayCls, L"RedshotTray", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, NULL, GetModuleHandleW(NULL), NULL);
    g_tray_hwnd = hwnd;

    if (hwnd != NULL) {
        ensure_icons();
        NOTIFYICONDATAW nid;
        ZeroMemory(&nid, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = RS_TRAY_ICON_ID;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_RS_TRAY;
        nid.hIcon = g_app_icon_sm ? g_app_icon_sm : g_app_icon_lg;
        wcsncpy(nid.szTip, L"Redshot — PrintScreen / Ctrl+Alt+S", 127);
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            g_tray_added = 1;
        }

        BOOL prt = RegisterHotKey(hwnd, HK_REGION, MOD_NOREPEAT, VK_SNAPSHOT);
        InterlockedExchange(&g_prtscn_ok, prt ? 1 : 0);
        RegisterHotKey(hwnd, HK_WINDOW,          MOD_ALT | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_FULLSCREEN,      MOD_CONTROL | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_LAST_REGION,     MOD_SHIFT | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_FALLBACK_REGION, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');

        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        UnregisterHotKey(hwnd, HK_REGION);
        UnregisterHotKey(hwnd, HK_WINDOW);
        UnregisterHotKey(hwnd, HK_FULLSCREEN);
        UnregisterHotKey(hwnd, HK_LAST_REGION);
        UnregisterHotKey(hwnd, HK_FALLBACK_REGION);

        if (g_tray_added) {
            Shell_NotifyIconW(NIM_DELETE, &nid);
            g_tray_added = 0;
        }
        DestroyWindow(hwnd);
        g_tray_hwnd = NULL;
    }
    return 0;
}

int32_t rs_os_attach_window(const uint8_t *win_title, size_t tlen) {
    wchar_t *wt = utf8_to_wide_alloc(win_title, tlen);
    HWND hwnd = FindWindowW(NULL, wt);
    free(wt);
    if (hwnd == NULL) return 0;

    g_main_hwnd = hwnd;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    ensure_icons();
    if (g_app_icon_lg) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_app_icon_lg);
    if (g_app_icon_sm) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_app_icon_sm);

    if (g_orig_wndproc == NULL) {
        g_orig_wndproc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)main_subclass_proc);
    }

    if (g_pump_thread == NULL) {
        g_pump_thread = CreateThread(NULL, 0, pump_thread_proc, NULL, 0, NULL);
    }
    return 1;
}

void rs_os_shutdown(void) {
    if (g_main_hwnd != NULL && g_orig_wndproc != NULL && IsWindow(g_main_hwnd)) {
        SetWindowLongPtrW(g_main_hwnd, GWLP_WNDPROC, (LONG_PTR)g_orig_wndproc);
        g_orig_wndproc = NULL;
    }
    if (g_tray_hwnd != NULL) {
        PostMessageW(g_tray_hwnd, WM_RS_SHUTDOWN, 0, 0);
    }
    if (g_pump_thread != NULL) {
        WaitForSingleObject(g_pump_thread, 2500);
        CloseHandle(g_pump_thread);
        g_pump_thread = NULL;
    }
    if (g_app_icon_lg) { DestroyIcon(g_app_icon_lg); g_app_icon_lg = NULL; }
    if (g_app_icon_sm) { DestroyIcon(g_app_icon_sm); g_app_icon_sm = NULL; }
}

void rs_os_set_minimize_to_tray(int32_t enabled) {
    InterlockedExchange(&g_min_to_tray, enabled ? 1 : 0);
}

void rs_os_allow_quit(int32_t allow) {
    InterlockedExchange(&g_allow_quit, allow ? 1 : 0);
}

void rs_os_show_window(void) {
    if (g_main_hwnd == NULL || !IsWindow(g_main_hwnd)) return;
    if (IsIconic(g_main_hwnd)) ShowWindow(g_main_hwnd, SW_RESTORE);
    else ShowWindow(g_main_hwnd, SW_SHOW);
    SetForegroundWindow(g_main_hwnd);
}

void rs_os_hide_window(void) {
    if (g_main_hwnd == NULL || !IsWindow(g_main_hwnd)) return;
    ShowWindow(g_main_hwnd, SW_HIDE);
}

int32_t rs_os_is_window_visible(void) {
    if (g_main_hwnd == NULL || !IsWindow(g_main_hwnd)) return 0;
    return (IsWindowVisible(g_main_hwnd) && !IsIconic(g_main_hwnd)) ? 1 : 0;
}

int32_t rs_os_get_window_placement(int32_t *out_vals, size_t len) {
    if (g_main_hwnd == NULL || !IsWindow(g_main_hwnd) || out_vals == NULL || len < 5) return 0;
    WINDOWPLACEMENT wp;
    ZeroMemory(&wp, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(g_main_hwnd, &wp)) return 0;
    RECT r = wp.rcNormalPosition;
    out_vals[0] = r.left;
    out_vals[1] = r.top;
    out_vals[2] = r.right - r.left;
    out_vals[3] = r.bottom - r.top;
    out_vals[4] = (wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
    return 1;
}

void rs_os_restore_window_placement(int32_t x, int32_t y, int32_t w, int32_t h) {
    if (g_main_hwnd == NULL || !IsWindow(g_main_hwnd)) return;
    if (w < 480 || h < 360) return;
    RECT rc = { x, y, x + w, y + h };
    if (MonitorFromRect(&rc, MONITOR_DEFAULTTONULL) == NULL) return;
    SetWindowPos(g_main_hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void rs_os_maximize_window(void) {
    if (g_main_hwnd != NULL && IsWindow(g_main_hwnd)) {
        ShowWindow(g_main_hwnd, SW_MAXIMIZE);
    }
}

void rs_os_tray_notify(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen) {
    if (g_tray_hwnd == NULL) return;
    wchar_t *wt = utf8_to_wide_alloc(title, tlen);
    wchar_t *wb = utf8_to_wide_alloc(body, blen);
    AcquireSRWLockExclusive(&g_notify_lock);
    wcsncpy(g_notify_title, wt ? wt : L"Redshot", 63);
    g_notify_title[63] = L'\0';
    wcsncpy(g_notify_body, wb ? wb : L"", 255);
    g_notify_body[255] = L'\0';
    ReleaseSRWLockExclusive(&g_notify_lock);
    free(wt);
    free(wb);
    PostMessageW(g_tray_hwnd, WM_RS_NOTIFY, 0, 0);
}

int32_t rs_os_prtscn_registered(void) {
    return (int32_t)InterlockedCompareExchange(&g_prtscn_ok, 0, 0);
}

int32_t rs_os_local_appdata(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    PWSTR p = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &p)) || p == NULL) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, (char *)out_buf, (int)out_cap, NULL, NULL);
    CoTaskMemFree(p);
    return (n > 1) ? (n - 1) : 0;
}

int32_t rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    PWSTR p = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_Pictures, 0, NULL, &p)) || p == NULL) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, (char *)out_buf, (int)out_cap, NULL, NULL);
    CoTaskMemFree(p);
    return (n > 1) ? (n - 1) : 0;
}

uint64_t rs_os_local_unix_secs(void) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;
    if (u.QuadPart < EPOCH_DIFF) return 0;
    return (u.QuadPart - EPOCH_DIFF) / 10000000ULL;
}

void rs_os_open_folder(const uint8_t *path, size_t len) {
    wchar_t *w = utf8_to_wide_alloc(path, len);
    if (w != NULL && w[0] != L'\0') {
        CreateDirectoryW(w, NULL);
        ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    }
    free(w);
}

void rs_os_set_autostart(int32_t enabled) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hk) != ERROR_SUCCESS) {
        return;
    }
    if (enabled) {
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            wchar_t val[MAX_PATH + 32];
            swprintf(val, MAX_PATH + 32, L"\"%s\" --tray", exe);
            RegSetValueExW(hk, L"Redshot", 0, REG_SZ, (const BYTE *)val,
                           (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(hk, L"Redshot");
    }
    RegCloseKey(hk);
}

void rs_os_play_shutter(void) {
    MessageBeep(MB_OK);
}
