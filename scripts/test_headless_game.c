// Standalone DirectX 11 / OpenGL / GDI game-window test harness for headless/offscreen capture.
// Uses WS_EX_NOACTIVATE + SW_SHOWNOACTIVATE + HWND_BOTTOM so it NEVER steals focus!
// Self-terminates via watchdog timer so no orphan windows can ever remain.

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <gl/GL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "opengl32.lib")

typedef enum { MODE_D3D11 = 0, MODE_OPENGL = 1, MODE_GDI = 2 } RenderMode;

static RenderMode g_mode = MODE_D3D11;
static int g_frame = 0;

// D3D11 state
static ID3D11Device           *g_d3d_dev = NULL;
static ID3D11DeviceContext    *g_d3d_ctx = NULL;
static ID3D11DeviceContext1   *g_d3d_ctx1 = NULL;
static IDXGISwapChain1        *g_swap = NULL;
static ID3D11RenderTargetView *g_rtv = NULL;

// OpenGL state
static HDC   g_gl_dc = NULL;
static HGLRC g_gl_rc = NULL;

static int init_d3d11(HWND hwnd, int w, int h) {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                                   &fl, 1, D3D11_SDK_VERSION, &g_d3d_dev, NULL, &g_d3d_ctx);
    if (FAILED(hr) || !g_d3d_dev || !g_d3d_ctx) {
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0,
                               &fl, 1, D3D11_SDK_VERSION, &g_d3d_dev, NULL, &g_d3d_ctx);
        if (FAILED(hr)) return 0;
    }
    ID3D11DeviceContext_QueryInterface(g_d3d_ctx, &IID_ID3D11DeviceContext1, (void **)&g_d3d_ctx1);

    IDXGIDevice *dxgi_dev = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *fac = NULL;
    if (FAILED(ID3D11Device_QueryInterface(g_d3d_dev, &IID_IDXGIDevice, (void **)&dxgi_dev))) return 0;
    if (FAILED(IDXGIDevice_GetAdapter(dxgi_dev, &adapter))) { IDXGIDevice_Release(dxgi_dev); return 0; }
    if (FAILED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&fac))) {
        IDXGIAdapter_Release(adapter); IDXGIDevice_Release(dxgi_dev); return 0;
    }

    DXGI_SWAP_CHAIN_DESC1 sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Width = (UINT)w;
    sd.Height = (UINT)h;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    hr = IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)g_d3d_dev, hwnd, &sd, NULL, NULL, &g_swap);
    IDXGIFactory2_Release(fac);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi_dev);
    if (FAILED(hr) || !g_swap) return 0;

    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain1_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
    hr = ID3D11Device_CreateRenderTargetView(g_d3d_dev, (ID3D11Resource *)bb, NULL, &g_rtv);
    ID3D11Texture2D_Release(bb);
    return SUCCEEDED(hr) && g_rtv != NULL;
}

static void render_d3d11(int w, int h) {
    if (!g_d3d_ctx || !g_rtv || !g_swap) return;
    float bg[4] = { 0.08f, 0.09f, 0.14f, 1.0f };
    ID3D11DeviceContext_ClearRenderTargetView(g_d3d_ctx, g_rtv, bg);
    if (g_d3d_ctx1) {
        int hw = w / 2, hh = h / 2;
        float c_red[4]   = { 0.92f, 0.12f, 0.24f, 1.0f };
        float c_green[4] = { 0.12f, 0.82f, 0.35f, 1.0f };
        float c_blue[4]  = { 0.14f, 0.43f, 0.94f, 1.0f };
        float c_gold[4]  = { 0.96f, 0.76f, 0.10f, 1.0f };
        float c_white[4] = { 0.96f, 0.96f, 0.98f, 1.0f };
        float c_dark[4]  = { 0.07f, 0.08f, 0.12f, 1.0f };
        float c_cyan[4]  = { 0.04f, 0.86f, 0.92f, 1.0f };

        D3D11_RECT r_tl = { 24, 24, hw - 12, hh - 12 };
        D3D11_RECT r_tr = { hw + 12, 24, w - 24, hh - 12 };
        D3D11_RECT r_bl = { 24, hh + 12, hw - 12, h - 24 };
        D3D11_RECT r_br = { hw + 12, hh + 12, w - 24, h - 24 };
        D3D11_RECT r_cw = { hw - 140, hh - 70, hw + 140, hh + 70 };
        D3D11_RECT r_cd = { hw - 130, hh - 60, hw + 130, hh + 60 };
        int bar_x = hw - 110 + ((g_frame * 5) % 180);
        D3D11_RECT r_bar = { bar_x, hh - 20, bar_x + 40, hh + 20 };

        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_red,   &r_tl, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_green, &r_tr, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_blue,  &r_bl, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_gold,  &r_br, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_white, &r_cw, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_dark,  &r_cd, 1);
        ID3D11DeviceContext1_ClearView(g_d3d_ctx1, (ID3D11View *)g_rtv, c_cyan,  &r_bar, 1);
    }
    IDXGISwapChain1_Present(g_swap, 0, 0);
}

static int init_opengl(HWND hwnd) {
    g_gl_dc = GetDC(hwnd);
    if (!g_gl_dc) return 0;
    PIXELFORMATDESCRIPTOR pfd;
    ZeroMemory(&pfd, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    int pf = ChoosePixelFormat(g_gl_dc, &pfd);
    if (pf == 0 || !SetPixelFormat(g_gl_dc, pf, &pfd)) return 0;
    g_gl_rc = wglCreateContext(g_gl_dc);
    if (!g_gl_rc) return 0;
    return wglMakeCurrent(g_gl_dc, g_gl_rc) ? 1 : 0;
}

static void gl_fill_rect(int x, int y_top, int rw, int rh, int win_h, float r, float g, float b) {
    int gl_y = win_h - (y_top + rh);
    glScissor(x, gl_y, rw, rh);
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void render_opengl(int w, int h) {
    if (!g_gl_dc || !g_gl_rc) return;
    wglMakeCurrent(g_gl_dc, g_gl_rc);
    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.08f, 0.09f, 0.14f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glEnable(GL_SCISSOR_TEST);
    int hw = w / 2, hh = h / 2;
    gl_fill_rect(24, 24, hw - 36, hh - 36, h, 0.92f, 0.12f, 0.24f);         // TL Red
    gl_fill_rect(hw + 12, 24, hw - 36, hh - 36, h, 0.12f, 0.82f, 0.35f);    // TR Green
    gl_fill_rect(24, hh + 12, hw - 36, hh - 36, h, 0.14f, 0.43f, 0.94f);    // BL Blue
    gl_fill_rect(hw + 12, hh + 12, hw - 36, hh - 36, h, 0.96f, 0.76f, 0.10f); // BR Gold
    gl_fill_rect(hw - 140, hh - 70, 280, 140, h, 0.96f, 0.96f, 0.98f);      // Center white
    gl_fill_rect(hw - 130, hh - 60, 260, 120, h, 0.07f, 0.08f, 0.12f);      // Center dark
    int bar_x = hw - 110 + ((g_frame * 5) % 180);
    gl_fill_rect(bar_x, hh - 20, 40, 40, h, 0.85f, 0.18f, 0.92f);           // Magenta OpenGL badge
    glDisable(GL_SCISSOR_TEST);
    SwapBuffers(g_gl_dc);
}

static void paint_gdi(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom, hw = w / 2, hh = h / 2;
    HBRUSH bg = CreateSolidBrush(RGB(20, 23, 36));
    FillRect(dc, &rc, bg); DeleteObject(bg);
    struct { RECT r; COLORREF c; } rects[7] = {
        { { 24, 24, hw - 12, hh - 12 }, RGB(235, 30, 60) },
        { { hw + 12, 24, w - 24, hh - 12 }, RGB(30, 210, 90) },
        { { 24, hh + 12, hw - 12, h - 24 }, RGB(35, 110, 240) },
        { { hw + 12, hh + 12, w - 24, h - 24 }, RGB(245, 195, 25) },
        { { hw - 140, hh - 70, hw + 140, hh + 70 }, RGB(245, 245, 250) },
        { { hw - 130, hh - 60, hw + 130, hh + 60 }, RGB(18, 20, 30) },
        { { hw - 60, hh - 20, hw + 60, hh + 20 }, RGB(255, 110, 40) },
    };
    for (int i = 0; i < 7; i++) {
        HBRUSH b = CreateSolidBrush(rects[i].c);
        FillRect(dc, &rects[i].r, b);
        DeleteObject(b);
    }
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_TIMER) {
        if (wp == 1) {
            g_frame++;
            RECT rc; GetClientRect(hwnd, &rc);
            if (g_mode == MODE_D3D11) render_d3d11(rc.right, rc.bottom);
            else if (g_mode == MODE_OPENGL) render_opengl(rc.right, rc.bottom);
            else InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == 2) {
            PostQuitMessage(0);
        }
        return 0;
    }
    if (msg == WM_PAINT) {
        if (g_mode == MODE_GDI) {
            paint_gdi(hwnd);
            return 0;
        }
        ValidateRect(hwnd, NULL);
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int wmain(int argc, wchar_t **argv) {
    const wchar_t *title = L"RedshotGameTest";
    int x = -4000, y = -4000, w = 800, h = 600, timeout_sec = 20;
    int bottom = 0;

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--mode") == 0 && i + 1 < argc) {
            i++;
            if (wcscmp(argv[i], L"d3d11") == 0) g_mode = MODE_D3D11;
            else if (wcscmp(argv[i], L"opengl") == 0) g_mode = MODE_OPENGL;
            else if (wcscmp(argv[i], L"gdi") == 0) g_mode = MODE_GDI;
        } else if (wcscmp(argv[i], L"--title") == 0 && i + 1 < argc) {
            title = argv[++i];
        } else if (wcscmp(argv[i], L"--x") == 0 && i + 1 < argc) {
            x = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"--y") == 0 && i + 1 < argc) {
            y = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"--w") == 0 && i + 1 < argc) {
            w = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"--h") == 0 && i + 1 < argc) {
            h = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"--timeout") == 0 && i + 1 < argc) {
            timeout_sec = _wtoi(argv[++i]);
        } else if (wcscmp(argv[i], L"--bottom") == 0) {
            bottom = 1;
        }
    }

    SetProcessDPIAware();

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"RedshotGameHarnessClass";
    RegisterClassExW(&wc);

    RECT adj = { 0, 0, w, h };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRectEx(&adj, style, FALSE, WS_EX_NOACTIVATE | WS_EX_APPWINDOW);
    int ww = adj.right - adj.left;
    int wh = adj.bottom - adj.top;

    HWND hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_APPWINDOW,
        wc.lpszClassName, title, style,
        x, y, ww, wh,
        NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        fprintf(stderr, "CreateWindowExW failed\n");
        return 1;
    }

    if (g_mode == MODE_D3D11 && !init_d3d11(hwnd, w, h)) {
        fprintf(stderr, "init_d3d11 failed\n");
        return 2;
    }
    if (g_mode == MODE_OPENGL && !init_opengl(hwnd)) {
        fprintf(stderr, "init_opengl failed\n");
        return 3;
    }

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (bottom) {
        SetWindowPos(hwnd, HWND_BOTTOM, x, y, ww, wh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    UpdateWindow(hwnd);

    // Render initial frames immediately so surface is populated before READY signal
    RECT rc; GetClientRect(hwnd, &rc);
    for (int f = 0; f < 3; f++) {
        g_frame++;
        if (g_mode == MODE_D3D11) render_d3d11(rc.right, rc.bottom);
        else if (g_mode == MODE_OPENGL) render_opengl(rc.right, rc.bottom);
        else { InvalidateRect(hwnd, NULL, FALSE); UpdateWindow(hwnd); }
        Sleep(16);
    }

    printf("READY hwnd=0x%llx pid=%lu x=%d y=%d w=%d h=%d\n",
           (unsigned long long)(uintptr_t)hwnd, (unsigned long)GetCurrentProcessId(), x, y, ww, wh);
    fflush(stdout);

    SetTimer(hwnd, 1, 33, NULL);
    SetTimer(hwnd, 2, (UINT)(timeout_sec * 1000), NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_rtv) ID3D11RenderTargetView_Release(g_rtv);
    if (g_swap) IDXGISwapChain1_Release(g_swap);
    if (g_d3d_ctx1) ID3D11DeviceContext1_Release(g_d3d_ctx1);
    if (g_d3d_ctx) ID3D11DeviceContext_Release(g_d3d_ctx);
    if (g_d3d_dev) ID3D11Device_Release(g_d3d_dev);
    if (g_gl_rc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(g_gl_rc); }
    if (g_gl_dc) ReleaseDC(hwnd, g_gl_dc);
    DestroyWindow(hwnd);
    return 0;
}
