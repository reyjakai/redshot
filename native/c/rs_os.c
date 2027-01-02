// rs_os.c — Lightweight Pure-Win32 Tray Daemon, Hotkeys, Clipboard (Read/Write with retry),
// Native Open/Save/Folder Dialogs, TaskbarCreated recovery, Console Attach & Synthesized Shutter.

#include "rs_native.h"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <mmsystem.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RS_CMD_RING_CAP         64
#define RS_TRAY_ICON_ID         1

#define WM_RS_TRAY              (WM_APP + 101)
#define WM_RS_NOTIFY            (WM_APP + 102)
#define WM_RS_OPEN_EDITOR_MSG   (WM_APP + 103)
#define WM_RS_SHUTDOWN          (WM_APP + 105)
#define WM_RS_RECLAIM_PRTSCN    (WM_APP + 106)

#define IDM_CAP_REGION          2001
#define IDM_CAP_WINDOW          2002
#define IDM_CAP_FULLSCREEN      2003
#define IDM_CAP_LAST            2004
#define IDM_CAP_OCR             2005
#define IDM_CAP_DELAYED         2006
#define IDM_TOGGLE_RECORD       2016
#define IDM_OPEN_EDITOR         2007
#define IDM_OPEN_FOLDER         2008
#define IDM_CLAIM_PRTSCN        2009
#define IDM_CHECK_UPDATE        2010
#define IDM_MODE_ASK            2011
#define IDM_MODE_EDITOR         2012
#define IDM_MODE_CLIPBOARD      2013
#define IDM_MODE_SAVE           2014
#define IDM_MODE_COPY_SAVE      2015
#define IDM_QUIT                2099

#define HK_REGION               3001
#define HK_WINDOW               3002
#define HK_FULLSCREEN           3003
#define HK_LAST_REGION          3004
#define HK_FALLBACK_REGION      3005
#define HK_OCR_REGION           3006
#define HK_TOGGLE_RECORD        3007

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

typedef struct {
    int32_t cmd;
    int32_t arg;
} RsCmdItem;

static SRWLOCK       g_cmd_lock = SRWLOCK_INIT;
static RsCmdItem     g_cmd_ring[RS_CMD_RING_CAP];
static uint32_t      g_cmd_head = 0, g_cmd_tail = 0, g_cmd_count = 0;
static HANDLE        g_cmd_event = NULL;

static HANDLE        g_mutex = NULL;
static volatile LONG g_prtscn_ok = 0;
static volatile LONG g_tray_post_action = 0;

static HANDLE        g_pump_thread = NULL;
static HWND          g_tray_hwnd = NULL;
static HICON         g_app_icon_lg = NULL;
static HICON         g_app_icon_sm = NULL;
static int           g_tray_added = 0;
static UINT          g_wm_taskbar_created = 0;

static SRWLOCK       g_notify_lock = SRWLOCK_INIT;
static wchar_t       g_notify_title[64] = L"";
static wchar_t       g_notify_body[256] = L"";

static uint8_t      *g_shutter_wav = NULL;

extern void     rs_editor_wake_from_tray(void);
extern uint64_t rs_cap_create_from_rgba(uint32_t w, uint32_t h, uint8_t *owned_rgba, const char *title);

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

void rs_os_attach_console(void) {
    // Allow GUI subsystem redshot.exe to print CLI output in terminals while preserving piped stdout/stderr!
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD to = (ho && ho != INVALID_HANDLE_VALUE) ? GetFileType(ho) : FILE_TYPE_UNKNOWN;
    HANDLE he = GetStdHandle(STD_ERROR_HANDLE);
    DWORD te = (he && he != INVALID_HANDLE_VALUE) ? GetFileType(he) : FILE_TYPE_UNKNOWN;
    if ((to == FILE_TYPE_PIPE || to == FILE_TYPE_DISK) && (te == FILE_TYPE_PIPE || te == FILE_TYPE_DISK)) {
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *fp = NULL;
        ho = GetStdHandle(STD_OUTPUT_HANDLE);
        to = (ho && ho != INVALID_HANDLE_VALUE) ? GetFileType(ho) : FILE_TYPE_UNKNOWN;
        if (to == FILE_TYPE_CHAR || to == FILE_TYPE_UNKNOWN) {
            freopen_s(&fp, "CONOUT$", "w", stdout);
        }
        he = GetStdHandle(STD_ERROR_HANDLE);
        te = (he && he != INVALID_HANDLE_VALUE) ? GetFileType(he) : FILE_TYPE_UNKNOWN;
        if (te == FILE_TYPE_CHAR || te == FILE_TYPE_UNKNOWN) {
            freopen_s(&fp, "CONOUT$", "w", stderr);
        }
        HANDLE hi = GetStdHandle(STD_INPUT_HANDLE);
        DWORD ti = (hi && hi != INVALID_HANDLE_VALUE) ? GetFileType(hi) : FILE_TYPE_UNKNOWN;
        if (ti == FILE_TYPE_CHAR || ti == FILE_TYPE_UNKNOWN) {
            freopen_s(&fp, "CONIN$", "r", stdin);
        }
    }
}

void rs_os_signal_existing_quit(void) {
    HWND tray = FindWindowW(L"RedshotTrayPumpClass", L"RedshotTray");
    if (tray != NULL) {
        PostMessageW(tray, WM_RS_SHUTDOWN, 1, 0);
        Sleep(250);
    }
}

void rs_os_set_tray_post_action(int32_t action_id) {
    InterlockedExchange(&g_tray_post_action, (LONG)action_id);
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
    if (g_cmd_event != NULL) SetEvent(g_cmd_event);
    rs_editor_wake_from_tray();
}

void rs_os_push_external_cmd(int32_t cmd, int32_t arg) {
    push_cmd(cmd, arg);
}

HWND rs_os_get_tray_hwnd(void) {
    return g_tray_hwnd;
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
        if (g_cmd_count == 0 && g_cmd_event != NULL) ResetEvent(g_cmd_event);
    }
    ReleaseSRWLockExclusive(&g_cmd_lock);
    if (out_arg != NULL && out_arg_len >= 1) out_arg[0] = arg;
    return cmd;
}

int32_t rs_os_wait_command(int32_t *out_arg, size_t out_arg_len, uint32_t timeout_ms) {
    int32_t cmd = rs_os_poll_command(out_arg, out_arg_len);
    if (cmd != RS_CMD_NONE) return cmd;
    if (g_cmd_event != NULL) {
        WaitForSingleObject(g_cmd_event, timeout_ms);
    } else {
        Sleep(timeout_ms > 50 ? 50 : timeout_ms);
    }
    return rs_os_poll_command(out_arg, out_arg_len);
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
                r = 245; g = 22; b = 58; a = 255;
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

HICON rs_os_get_app_icon(int big) {
    if (g_app_icon_lg == NULL) {
        HINSTANCE inst = GetModuleHandleW(NULL);
        g_app_icon_lg = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
        g_app_icon_sm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
        if (g_app_icon_lg == NULL) g_app_icon_lg = create_fallback_icon(32);
        if (g_app_icon_sm == NULL) g_app_icon_sm = create_fallback_icon(16);
    }
    return big ? g_app_icon_lg : g_app_icon_sm;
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
        // First try to restore an already-open editor window
        wchar_t *wt = utf8_to_wide_alloc(win_title, tlen);
        HWND existing = FindWindowW(L"RedshotEditorWindowClass", NULL);
        if (existing == NULL && wt != NULL && wt[0] != L'\0') {
            existing = FindWindowW(NULL, wt);
        }
        free(wt);
        if (existing != NULL) {
            ShowWindow(existing, IsIconic(existing) ? SW_RESTORE : SW_SHOW);
            SetForegroundWindow(existing);
        } else {
            // Existing instance is minimized to tray — ask its tray daemon to open the editor!
            HWND tray = FindWindowW(L"RedshotTrayPumpClass", L"RedshotTray");
            if (tray != NULL) {
                PostMessageW(tray, WM_RS_OPEN_EDITOR_MSG, 0, 0);
            }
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

static void add_tray_icon(HWND hwnd) {
    NOTIFYICONDATAW nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = RS_TRAY_ICON_ID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_RS_TRAY;
    nid.hIcon = rs_os_get_app_icon(0);
    wcsncpy(nid.szTip, L"Redshot v0.5.0 — PrintScreen / Ctrl+Alt+S", 127);
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        g_tray_added = 1;
    }
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_wm_taskbar_created != 0 && msg == g_wm_taskbar_created) {
        // Explorer restarted — re-add the tray icon so it never disappears permanently!
        add_tray_icon(hwnd);
        return 0;
    }

    switch (msg) {
    case WM_HOTKEY:
        if (wp == HK_REGION || wp == HK_FALLBACK_REGION) push_cmd(RS_CMD_CAPTURE_REGION, 0);
        else if (wp == HK_WINDOW)      push_cmd(RS_CMD_CAPTURE_WINDOW, 0);
        else if (wp == HK_FULLSCREEN)  push_cmd(RS_CMD_CAPTURE_FULLSCREEN, 0);
        else if (wp == HK_LAST_REGION)   push_cmd(RS_CMD_CAPTURE_LAST_REGION, 0);
        else if (wp == HK_OCR_REGION)    push_cmd(RS_CMD_CAPTURE_OCR, 0);
        else if (wp == HK_TOGGLE_RECORD) push_cmd(RS_CMD_TOGGLE_RECORD, 0);
        return 0;

    case WM_RS_OPEN_EDITOR_MSG:
        push_cmd(RS_CMD_OPEN_EDITOR, 0);
        return 0;

    case (WM_APP + 10):
        push_cmd((int32_t)wp, (int32_t)lp);
        return 0;

    case WM_RS_TRAY:
        if (LOWORD(lp) == WM_LBUTTONDBLCLK) {
            push_cmd(RS_CMD_OPEN_EDITOR, 0);
            return 0;
        }
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            LONG pa = InterlockedCompareExchange(&g_tray_post_action, 0, 0);
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, IDM_CAP_REGION,     L"Capture Region\tPrintScreen");
            AppendMenuW(menu, MF_STRING, IDM_TOGGLE_RECORD,
                        rs_video_is_recording() ? L"Stop Video Recording\tCtrl+Shift+R" : L"Record Region (MP4)\tCtrl+Shift+R");
            AppendMenuW(menu, MF_STRING, IDM_CAP_DELAYED,    L"Capture Region (3s Delay)");
            AppendMenuW(menu, MF_STRING, IDM_CAP_OCR,        L"Copy Text (Local OCR)\tCtrl+Shift+O");
            AppendMenuW(menu, MF_STRING, IDM_CAP_WINDOW,     L"Capture Active Window\tAlt+PrtScn");
            AppendMenuW(menu, MF_STRING, IDM_CAP_FULLSCREEN, L"Capture Full Screen\tCtrl+PrtScn");
            AppendMenuW(menu, MF_STRING, IDM_CAP_LAST,       L"Capture Last Region\tShift+PrtScn");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, IDM_OPEN_EDITOR,    L"Open Editor");
            AppendMenuW(menu, MF_STRING, IDM_OPEN_FOLDER,    L"Open Screenshots Folder");

            HMENU sub = CreatePopupMenu();
            AppendMenuW(sub, MF_STRING | (pa == 0 ? MF_CHECKED : 0), IDM_MODE_ASK,       L"Ask (Popup Menu)");
            AppendMenuW(sub, MF_STRING | (pa == 1 ? MF_CHECKED : 0), IDM_MODE_EDITOR,    L"Open in Editor");
            AppendMenuW(sub, MF_STRING | (pa == 2 ? MF_CHECKED : 0), IDM_MODE_CLIPBOARD, L"Copy to Clipboard");
            AppendMenuW(sub, MF_STRING | (pa == 3 ? MF_CHECKED : 0), IDM_MODE_SAVE,      L"Quick Save");
            AppendMenuW(sub, MF_STRING | (pa == 4 ? MF_CHECKED : 0), IDM_MODE_COPY_SAVE, L"Copy + Quick Save");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"After Capture");

            if (!rs_os_prtscn_registered()) {
                AppendMenuW(menu, MF_STRING, IDM_CLAIM_PRTSCN, L"Claim PrintScreen Key (Disable Win11 Snipping)");
            }
            AppendMenuW(menu, MF_STRING, IDM_CHECK_UPDATE, L"Check for Updates");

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
            case IDM_TOGGLE_RECORD:  push_cmd(RS_CMD_TOGGLE_RECORD, 0); break;
            case IDM_CAP_DELAYED:    push_cmd(RS_CMD_CAPTURE_DELAYED, 3000); break;
            case IDM_CAP_OCR:        push_cmd(RS_CMD_CAPTURE_OCR, 0); break;
            case IDM_CAP_WINDOW:     push_cmd(RS_CMD_CAPTURE_WINDOW, 0); break;
            case IDM_CAP_FULLSCREEN: push_cmd(RS_CMD_CAPTURE_FULLSCREEN, 0); break;
            case IDM_CAP_LAST:       push_cmd(RS_CMD_CAPTURE_LAST_REGION, 0); break;
            case IDM_OPEN_EDITOR:    push_cmd(RS_CMD_OPEN_EDITOR, 0); break;
            case IDM_OPEN_FOLDER:    push_cmd(RS_CMD_OPEN_FOLDER, 0); break;
            case IDM_CLAIM_PRTSCN: {
                int ok = rs_os_claim_prtscn();
                if (ok) {
                    rs_os_tray_notify((const uint8_t *)"Redshot", 7,
                                      (const uint8_t *)"PrintScreen claimed successfully!", 33);
                } else {
                    rs_os_tray_notify((const uint8_t *)"Redshot", 7,
                                      (const uint8_t *)"Disabled Win11 Snipping key; sign out or close other capture apps if PrintScreen is still held.", 97);
                }
                break;
            }
            case IDM_CHECK_UPDATE:   push_cmd(RS_CMD_CHECK_UPDATE, 0); break;
            case IDM_MODE_ASK:       push_cmd(RS_CMD_SET_POST_ACTION, 0); break;
            case IDM_MODE_EDITOR:    push_cmd(RS_CMD_SET_POST_ACTION, 1); break;
            case IDM_MODE_CLIPBOARD: push_cmd(RS_CMD_SET_POST_ACTION, 2); break;
            case IDM_MODE_SAVE:      push_cmd(RS_CMD_SET_POST_ACTION, 3); break;
            case IDM_MODE_COPY_SAVE: push_cmd(RS_CMD_SET_POST_ACTION, 4); break;
            case IDM_QUIT:           push_cmd(RS_CMD_QUIT, 0); break;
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

    case WM_RS_RECLAIM_PRTSCN: {
        UnregisterHotKey(hwnd, HK_REGION);
        BOOL prt = RegisterHotKey(hwnd, HK_REGION, MOD_NOREPEAT, VK_SNAPSHOT);
        InterlockedExchange(&g_prtscn_ok, prt ? 1 : 0);
        return prt ? 1 : 0;
    }

    case WM_RS_SHUTDOWN:
        if (wp == 1) {
            // External quit request (e.g. CLI --update stopping running tray daemon)
            push_cmd(RS_CMD_QUIT, 0);
        } else {
            PostQuitMessage(0);
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI pump_thread_proc(LPVOID arg) {
    (void)arg;
    g_wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    static const wchar_t *kTrayCls = L"RedshotTrayPumpClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = tray_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = kTrayCls;
    RegisterClassExW(&wc);

    // Note: top-level invisible window (not HWND_MESSAGE) so it receives TaskbarCreated broadcasts!
    HWND hwnd = CreateWindowExW(0, kTrayCls, L"RedshotTray", 0, 0, 0, 0, 0,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    g_tray_hwnd = hwnd;

    if (hwnd != NULL) {
        add_tray_icon(hwnd);

        BOOL prt = RegisterHotKey(hwnd, HK_REGION, MOD_NOREPEAT, VK_SNAPSHOT);
        InterlockedExchange(&g_prtscn_ok, prt ? 1 : 0);
        RegisterHotKey(hwnd, HK_WINDOW,          MOD_ALT | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_FULLSCREEN,      MOD_CONTROL | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_LAST_REGION,     MOD_SHIFT | MOD_NOREPEAT, VK_SNAPSHOT);
        RegisterHotKey(hwnd, HK_FALLBACK_REGION, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'S');
        RegisterHotKey(hwnd, HK_OCR_REGION,      MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'O');
        RegisterHotKey(hwnd, HK_TOGGLE_RECORD,   MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'R');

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
        UnregisterHotKey(hwnd, HK_OCR_REGION);
        UnregisterHotKey(hwnd, HK_TOGGLE_RECORD);

        if (g_tray_added) {
            NOTIFYICONDATAW nid;
            ZeroMemory(&nid, sizeof(nid));
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = RS_TRAY_ICON_ID;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            g_tray_added = 0;
        }
        DestroyWindow(hwnd);
        g_tray_hwnd = NULL;
    }
    return 0;
}

int32_t rs_os_tray_start(void) {
    if (g_cmd_event == NULL) {
        g_cmd_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    }
    if (g_pump_thread == NULL) {
        g_pump_thread = CreateThread(NULL, 0, pump_thread_proc, NULL, 0, NULL);
    }
    return (g_pump_thread != NULL) ? 1 : 0;
}

void rs_os_tray_stop(void) {
    if (rs_video_is_recording()) rs_video_stop(NULL, 0);
    rs_pin_close_all();
    if (g_tray_hwnd != NULL) {
        PostMessageW(g_tray_hwnd, WM_RS_SHUTDOWN, 0, 0);
    }
    if (g_pump_thread != NULL) {
        WaitForSingleObject(g_pump_thread, 2500);
        CloseHandle(g_pump_thread);
        g_pump_thread = NULL;
    }
    if (g_cmd_event != NULL) {
        CloseHandle(g_cmd_event);
        g_cmd_event = NULL;
    }
    if (g_app_icon_lg) { DestroyIcon(g_app_icon_lg); g_app_icon_lg = NULL; }
    if (g_app_icon_sm) { DestroyIcon(g_app_icon_sm); g_app_icon_sm = NULL; }
    if (g_shutter_wav) { PlaySoundW(NULL, NULL, 0); free(g_shutter_wav); g_shutter_wav = NULL; }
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

int32_t rs_os_claim_prtscn(void) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Keyboard", 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &hk, NULL) == ERROR_SUCCESS) {
        DWORD zero = 0;
        RegSetValueExW(hk, L"PrintScreenKeyForSnippingEnabled", 0, REG_DWORD,
                       (const BYTE *)&zero, sizeof(zero));
        RegCloseKey(hk);
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            (LPARAM)L"Control Panel\\Keyboard",
                            SMTO_ABORTIFHUNG, 500, &res);
    }
    if (g_tray_hwnd != NULL && IsWindow(g_tray_hwnd)) {
        LRESULT r = SendMessageW(g_tray_hwnd, WM_RS_RECLAIM_PRTSCN, 0, 0);
        return (r != 0) ? 1 : 0;
    }
    return rs_os_prtscn_registered();
}

int32_t rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    PWSTR p = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_Pictures, 0, NULL, &p)) || p == NULL) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, (char *)out_buf, (int)out_cap, NULL, NULL);
    CoTaskMemFree(p);
    return (n > 1) ? (n - 1) : 0;
}

int32_t rs_os_self_exe(uint8_t *out_buf, size_t out_cap) {
    if (out_buf == NULL || out_cap == 0) return 0;
    wchar_t exe[4096];
    DWORD len = GetModuleFileNameW(NULL, exe, 4096);
    if (len == 0 || len >= 4096) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, exe, (int)len, (char *)out_buf, (int)out_cap, NULL, NULL);
    return (n > 0) ? n : 0;
}

int32_t rs_os_confirm_dialog(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen) {
    wchar_t *wt = utf8_to_wide_alloc(title, tlen);
    wchar_t *wb = utf8_to_wide_alloc(body, blen);
    int res = MessageBoxW(NULL, wb ? wb : L"", wt ? wt : L"Redshot",
                          MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
    free(wt);
    free(wb);
    return (res == IDYES) ? 1 : 0;
}

static BOOL open_clipboard_retry(void) {
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(g_tray_hwnd)) return TRUE;
        Sleep(15);
    }
    return FALSE;
}

static HGLOBAL alloc_hglobal_copy(const uint8_t *src, size_t len) {
    if (src == NULL || len == 0) return NULL;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, len);
    if (hg == NULL) return NULL;
    void *dst = GlobalLock(hg);
    if (dst == NULL) { GlobalFree(hg); return NULL; }
    memcpy(dst, src, len);
    GlobalUnlock(hg);
    return hg;
}

int32_t rs_clipboard_set_dib_and_png(const uint8_t *dib, size_t dib_len,
                                     const uint8_t *png, size_t png_len) {
    HGLOBAL h_dib = alloc_hglobal_copy(dib, dib_len);
    HGLOBAL h_png = alloc_hglobal_copy(png, png_len);
    if (h_dib == NULL && h_png == NULL) return 0;

    int ok = 0;
    if (open_clipboard_retry()) {
        EmptyClipboard();
        if (h_dib != NULL && SetClipboardData(CF_DIB, h_dib) != NULL) { h_dib = NULL; ok = 1; }
        if (h_png != NULL) {
            UINT png_fmt = RegisterClipboardFormatW(L"PNG");
            if (png_fmt != 0 && SetClipboardData(png_fmt, h_png) != NULL) { h_png = NULL; ok = 1; }
        }
        CloseClipboard();
    }
    if (h_dib != NULL) GlobalFree(h_dib);
    if (h_png != NULL) GlobalFree(h_png);
    return ok;
}

int32_t rs_clipboard_set_text(const uint8_t *utf8, size_t len) {
    if (utf8 == NULL || len == 0) return 0;
    wchar_t *w = utf8_to_wide_alloc(utf8, len);
    if (w == NULL) return 0;
    size_t bytes = (wcslen(w) + 1) * sizeof(wchar_t);
    HGLOBAL hg = alloc_hglobal_copy((const uint8_t *)w, bytes);
    free(w);
    if (hg == NULL) return 0;
    int ok = 0;
    if (open_clipboard_retry()) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, hg) != NULL) { hg = NULL; ok = 1; }
        CloseClipboard();
    }
    if (hg != NULL) GlobalFree(hg);
    return ok;
}

int32_t rs_clipboard_get_text(uint8_t *out_utf8, size_t out_cap) {
    if (out_utf8 == NULL || out_cap == 0) return 0;
    int32_t out_n = 0;
    if (open_clipboard_retry()) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h != NULL) {
            const wchar_t *w = (const wchar_t *)GlobalLock(h);
            if (w != NULL) {
                int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)out_utf8, (int)out_cap, NULL, NULL);
                if (n > 1) out_n = n - 1;
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }
    return out_n;
}

uint64_t rs_clipboard_get_image_handle(void) {
    if (!open_clipboard_retry()) return 0;
    HANDLE h = GetClipboardData(CF_DIB);
    if (h == NULL) {
        CloseClipboard();
        return 0;
    }
    SIZE_T total_sz = GlobalSize(h);
    const uint8_t *raw = (const uint8_t *)GlobalLock(h);
    uint64_t handle = 0;
    if (raw != NULL && total_sz >= sizeof(BITMAPINFOHEADER)) {
        const BITMAPINFOHEADER *bih = (const BITMAPINFOHEADER *)raw;
        int w = (int)bih->biWidth;
        int raw_h = (int)bih->biHeight;
        int top_down = raw_h < 0;
        int hh = top_down ? -raw_h : raw_h;
        int bpp = bih->biBitCount;
        if (w > 0 && hh > 0 && w <= 16384 && hh <= 16384 && (bpp == 24 || bpp == 32) &&
            (bih->biCompression == BI_RGB || bih->biCompression == BI_BITFIELDS)) {
            size_t hdr_off = (size_t)bih->biSize;
            if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) {
                hdr_off += 12;
            }
            size_t src_stride = (((size_t)w * (size_t)bpp + 31u) / 32u) * 4u;
            if (hdr_off + src_stride * (size_t)hh <= total_sz) {
                uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)hh * 4);
                if (rgba != NULL) {
                    const uint8_t *px_base = raw + hdr_off;
                    for (int y = 0; y < hh; y++) {
                        int sy = top_down ? y : (hh - 1 - y);
                        const uint8_t *sr = px_base + (size_t)sy * src_stride;
                        uint8_t *dr = rgba + (size_t)y * (size_t)w * 4;
                        if (bpp == 32) {
                            for (int x = 0; x < w; x++) {
                                dr[x * 4 + 0] = sr[x * 4 + 2];
                                dr[x * 4 + 1] = sr[x * 4 + 1];
                                dr[x * 4 + 2] = sr[x * 4 + 0];
                                dr[x * 4 + 3] = 255;
                            }
                        } else {
                            for (int x = 0; x < w; x++) {
                                dr[x * 4 + 0] = sr[x * 3 + 2];
                                dr[x * 4 + 1] = sr[x * 3 + 1];
                                dr[x * 4 + 2] = sr[x * 3 + 0];
                                dr[x * 4 + 3] = 255;
                            }
                        }
                    }
                    handle = rs_cap_create_from_rgba((uint32_t)w, (uint32_t)hh, rgba, "Clipboard");
                }
            }
        }
    }
    if (raw != NULL) GlobalUnlock(h);
    CloseClipboard();
    return handle;
}

int32_t rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                          const uint8_t *default_name, size_t name_len,
                          uint8_t *out_path, size_t out_cap) {
    if (out_path == NULL || out_cap == 0) return 0;
    wchar_t *wdir = utf8_to_wide_alloc(default_dir, dir_len);
    wchar_t *wname = utf8_to_wide_alloc(default_name, name_len);
    wchar_t file_buf[4096];
    ZeroMemory(file_buf, sizeof(file_buf));
    if (wname != NULL) wcsncpy(file_buf, wname, 4095);

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"PNG Image (*.png)\0*.png\0JPEG Image (*.jpg)\0*.jpg\0Bitmap (*.bmp)\0*.bmp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = 4096;
    ofn.lpstrInitialDir = (wdir != NULL && wdir[0] != L'\0') ? wdir : NULL;
    ofn.lpstrDefExt = L"png";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    int32_t out_n = 0;
    if (GetSaveFileNameW(&ofn)) {
        int n = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, (char *)out_path, (int)out_cap, NULL, NULL);
        if (n > 1) out_n = n - 1;
    }
    free(wdir);
    free(wname);
    return out_n;
}

int32_t rs_dialog_open_image(const uint8_t *default_dir, size_t dir_len,
                             uint8_t *out_path, size_t out_cap) {
    if (out_path == NULL || out_cap == 0) return 0;
    wchar_t *wdir = utf8_to_wide_alloc(default_dir, dir_len);
    wchar_t file_buf[4096];
    ZeroMemory(file_buf, sizeof(file_buf));

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Images (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = 4096;
    ofn.lpstrInitialDir = (wdir != NULL && wdir[0] != L'\0') ? wdir : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    int32_t out_n = 0;
    if (GetOpenFileNameW(&ofn)) {
        int n = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, (char *)out_path, (int)out_cap, NULL, NULL);
        if (n > 1) out_n = n - 1;
    }
    free(wdir);
    return out_n;
}

int32_t rs_dialog_pick_folder(const uint8_t *default_dir, size_t dir_len,
                              uint8_t *out_path, size_t out_cap) {
    if (out_path == NULL || out_cap == 0) return 0;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int did_co = SUCCEEDED(hr_co);

    int32_t out_n = 0;
    IFileOpenDialog *dlg = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL,
                                   &IID_IFileOpenDialog, (void **)&dlg)) && dlg != NULL) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->lpVtbl->GetOptions(dlg, &opts))) {
            dlg->lpVtbl->SetOptions(dlg, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        }
        wchar_t *wdir = utf8_to_wide_alloc(default_dir, dir_len);
        if (wdir != NULL && wdir[0] != L'\0') {
            IShellItem *init_item = NULL;
            if (SUCCEEDED(SHCreateItemFromParsingName(wdir, NULL, &IID_IShellItem, (void **)&init_item)) && init_item) {
                dlg->lpVtbl->SetFolder(dlg, init_item);
                init_item->lpVtbl->Release(init_item);
            }
        }
        free(wdir);

        if (SUCCEEDED(dlg->lpVtbl->Show(dlg, NULL))) {
            IShellItem *item = NULL;
            if (SUCCEEDED(dlg->lpVtbl->GetResult(dlg, &item)) && item != NULL) {
                PWSTR psz = NULL;
                if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &psz)) && psz != NULL) {
                    int n = WideCharToMultiByte(CP_UTF8, 0, psz, -1, (char *)out_path, (int)out_cap, NULL, NULL);
                    if (n > 1) out_n = n - 1;
                    CoTaskMemFree(psz);
                }
                item->lpVtbl->Release(item);
            }
        }
        dlg->lpVtbl->Release(dlg);
    }
    if (did_co) CoUninitialize();
    return out_n;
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
        wchar_t exe[4096];
        DWORD n = GetModuleFileNameW(NULL, exe, 4096);
        if (n > 0 && n < 4096) {
            wchar_t val[4128];
            swprintf(val, 4128, L"\"%s\" --tray", exe);
            RegSetValueExW(hk, L"Redshot", 0, REG_SZ, (const BYTE *)val,
                           (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(hk, L"Redshot");
    }
    RegCloseKey(hk);
}

static uint8_t *build_shutter_wav(void) {
    // Synthesize a crisp 70ms mechanical camera shutter click (22050 Hz, 16-bit mono PCM WAV)
    const uint32_t rate = 22050;
    const uint32_t samples = 1540; // ~70ms
    const uint32_t data_bytes = samples * 2;
    const uint32_t total = 44 + data_bytes;
    uint8_t *buf = (uint8_t *)calloc(1, total);
    if (!buf) return NULL;

    memcpy(buf + 0, "RIFF", 4);
    uint32_t riff_sz = total - 8;
    memcpy(buf + 4, &riff_sz, 4);
    memcpy(buf + 8, "WAVEfmt ", 8);
    uint32_t fmt_sz = 16; uint16_t audio_fmt = 1, ch = 1, align = 2, bps = 16;
    uint32_t byte_rate = rate * 2;
    memcpy(buf + 16, &fmt_sz, 4);
    memcpy(buf + 20, &audio_fmt, 2);
    memcpy(buf + 22, &ch, 2);
    memcpy(buf + 24, &rate, 4);
    memcpy(buf + 28, &byte_rate, 4);
    memcpy(buf + 32, &align, 2);
    memcpy(buf + 34, &bps, 2);
    memcpy(buf + 36, "data", 4);
    memcpy(buf + 40, &data_bytes, 4);

    int16_t *pcm = (int16_t *)(buf + 44);
    uint32_t rng = 0x12345678u;
    for (uint32_t i = 0; i < samples; i++) {
        rng = rng * 1664525u + 1013904223u;
        float noise = ((float)((int32_t)(rng >> 16) - 32768)) / 32768.0f;
        float t = (float)i / (float)rate;
        // Two sharp mechanical transients at t=0ms (curtain open) and t=28ms (curtain close)
        float env1 = expf(-t * 190.0f);
        float t2 = t - 0.028f;
        float env2 = (t2 >= 0.0f) ? (0.7f * expf(-t2 * 220.0f)) : 0.0f;
        float click = sinf(2.0f * 3.1415926f * 1450.0f * t) * env1 * 0.35f +
                      sinf(2.0f * 3.1415926f * 1950.0f * (t2 > 0.0f ? t2 : 0.0f)) * env2 * 0.25f +
                      noise * (env1 * 0.55f + env2 * 0.45f);
        int v = (int)(click * 14000.0f);
        if (v < -32767) v = -32767;
        if (v > 32767) v = 32767;
        pcm[i] = (int16_t)v;
    }
    return buf;
}

void rs_os_play_shutter(void) {
    if (g_shutter_wav == NULL) {
        g_shutter_wav = build_shutter_wav();
    }
    if (g_shutter_wav != NULL) {
        PlaySoundW((LPCWSTR)g_shutter_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
}

int32_t rs_os_chmod_exec(const uint8_t *path, size_t len) {
    (void)path; (void)len;
    return 1;
}
