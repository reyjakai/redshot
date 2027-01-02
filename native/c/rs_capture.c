// rs_capture.c — Synchronous Frozen-Screen Multi-Monitor DPI-Aware Capture Engine (Windows)
// Captures BEFORE showing/focusing the overlay so menus, tooltips, and videos stay 100% frozen!
// Uses DXGI Desktop Duplication with HDR FP16 -> SDR tone-mapping when an HDR output is active,
// falling back seamlessly to GDI BitBlt (SRCCOPY | CAPTUREBLT) for SDR/RDP/VMs.
// Zero background-thread races, zero stack-UAF, zero PostQuitMessage(0) pollution.

#include "rs_native.h"
#include "rs_wgc.h"
#include "rs_png.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <objbase.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif

typedef struct {
    uint32_t     w;
    uint32_t     h;
    uint8_t     *rgba;
    RsWgcMapped *wgc_mapped; // Zero-copy mapped WGC staging frame (converted straight into caller buf!)
    char         title[256];
} RsCaptureBuf;

static double perf_now_ms(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

void rs_sleep_ms(uint32_t ms) {
    if (ms > 0) Sleep(ms);
}

void rs_init_dpi_awareness(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != NULL) {
        typedef BOOL (WINAPI *SetCtxFn)(DPI_AWARENESS_CONTEXT);
        SetCtxFn fn = (SetCtxFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn != NULL) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            return;
        }
    }
    SetProcessDPIAware();
}

static void wide_to_utf8_fixed(const wchar_t *src, char *dst, size_t cap) {
    if (dst == NULL || cap == 0) return;
    dst[0] = '\0';
    if (src == NULL || src[0] == L'\0') return;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL);
    if (n <= 0) dst[0] = '\0';
    dst[cap - 1] = '\0';
}

// Public internal constructor used by rs_os.c clipboard paste as well
uint64_t rs_cap_create_from_rgba(uint32_t w, uint32_t h, uint8_t *owned_rgba, const char *title) {
    if (w == 0 || h == 0 || owned_rgba == NULL) {
        free(owned_rgba);
        return 0;
    }
    RsCaptureBuf *cap = (RsCaptureBuf *)calloc(1, sizeof(RsCaptureBuf));
    if (cap == NULL) {
        free(owned_rgba);
        return 0;
    }
    cap->w = w;
    cap->h = h;
    cap->rgba = owned_rgba;
    if (title != NULL) {
        strncpy(cap->title, title, sizeof(cap->title) - 1);
    }
    return (uint64_t)(uintptr_t)cap;
}

// 64-bit SWAR 50% dim pass (2 pixels per 64-bit op -> ~1.8 ms for 2560x1440!)
static void dim_bgra_rect_swar(const uint8_t *src, uint8_t *dst, int full_w, int rx, int ry, int rw, int rh) {
    for (int y = ry; y < ry + rh; y++) {
        const uint8_t *srow = src + ((size_t)y * (size_t)full_w + (size_t)rx) * 4;
        uint8_t *drow = dst + ((size_t)y * (size_t)full_w + (size_t)rx) * 4;
        int x = 0;
        for (; x + 1 < rw; x += 2) {
            uint64_t p;
            memcpy(&p, srow + x * 4, 8);
            uint64_t q = ((p >> 1) & 0x7F7F7F7F7F7F7F7FULL) | 0xFF000000FF000000ULL;
            memcpy(drow + x * 4, &q, 8);
        }
        if (x < rw) {
            drow[x * 4 + 0] = srow[x * 4 + 0] >> 1;
            drow[x * 4 + 1] = srow[x * 4 + 1] >> 1;
            drow[x * 4 + 2] = srow[x * 4 + 2] >> 1;
            drow[x * 4 + 3] = 255;
        }
    }
}

static HBITMAP create_topdown_dib(HDC ref_dc, int w, int h, uint8_t **out_bits) {
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(ref_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (out_bits) *out_bits = (uint8_t *)bits;
    return bmp;
}

static void draw_cursor_into_dc(HDC mem, int vx, int vy) {
    CURSORINFO ci;
    ZeroMemory(&ci, sizeof(ci));
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor != NULL) {
        ICONINFO ii;
        ZeroMemory(&ii, sizeof(ii));
        int hx = 0, hy = 0;
        if (GetIconInfo(ci.hCursor, &ii)) {
            hx = (int)ii.xHotspot;
            hy = (int)ii.yHotspot;
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
        }
        DrawIconEx(mem, ci.ptScreenPos.x - vx - hx, ci.ptScreenPos.y - vy - hy,
                   ci.hCursor, 0, 0, 0, NULL, DI_NORMAL | DI_COMPAT);
    }
}

// ============================================================================
// Optional Dynamic DXGI HDR Tone-Mapping Pass (scRGB FP16 -> sRGB BGRA8)
// Runs ONLY on outputs where Windows Advanced Color / HDR is enabled, patching
// those monitor rects in-place so HDR desktops never blow out to washed-out white!
// ============================================================================

static float fp16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t f;
    if (exp == 0) {
        if (mant == 0) {
            f = sign;
        } else {
            exp = 127 - 14;
            while ((mant & 0x0400u) == 0) { mant <<= 1; exp--; }
            mant &= 0x03FFu;
            f = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        f = sign | 0x7F800000u | (mant << 13);
    } else {
        f = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float out;
    memcpy(&out, &f, 4);
    return out;
}

static uint8_t linear_hdr_to_srgb_u8(float c, float sdr_white_scale) {
    if (!(c > 0.0f)) return 0;
    // Normalize relative to SDR white level and apply soft Reinhard shoulder above 1.0
    float v = c / sdr_white_scale;
    if (v > 0.85f) {
        float excess = v - 0.85f;
        v = 0.85f + (0.15f * excess) / (0.15f + excess);
    }
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    float s = (v <= 0.0031308f) ? (12.92f * v) : (1.055f * powf(v, 1.0f / 2.4f) - 0.055f);
    int iv = (int)(s * 255.0f + 0.5f);
    if (iv < 0) iv = 0;
    if (iv > 255) iv = 255;
    return (uint8_t)iv;
}

static void patch_hdr_outputs_dxgi(uint8_t *dst_bgra, int vx, int vy, int vw, int vh) {
    // 0.03 ms fast exit on SDR setups (avoids 13ms dxgi.dll + adapter enumeration!)
    if (!rs_hdr_any_active_display()) return;
    static const IID kIID_IDXGIFactory2 =
        {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
    static const IID kIID_IDXGIOutput6 =
        {0x068346e8, 0xaaec, 0x4b84, {0xad, 0xd7, 0x13, 0x7f, 0x51, 0x3f, 0x77, 0xa1}};
    static const IID kIID_ID3D11Texture2D =
        {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

    HMODULE h_dxgi = LoadLibraryW(L"dxgi.dll");
    if (!h_dxgi) return;
    HMODULE h_d3d = NULL;

    typedef HRESULT (WINAPI *CreateDXGIFactory1Fn)(REFIID, void **);
    typedef HRESULT (WINAPI *D3D11CreateDeviceFn)(
        IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
        const D3D_FEATURE_LEVEL *, UINT, UINT,
        ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

    CreateDXGIFactory1Fn fn_fac = (CreateDXGIFactory1Fn)GetProcAddress(h_dxgi, "CreateDXGIFactory1");
    D3D11CreateDeviceFn  fn_dev = NULL;
    if (!fn_fac) {
        FreeLibrary(h_dxgi);
        return;
    }

    IDXGIFactory2 *fac = NULL;
    if (FAILED(fn_fac(&kIID_IDXGIFactory2, (void **)&fac)) || !fac) {
        FreeLibrary(h_dxgi);
        return;
    }

    for (UINT ai = 0; ; ai++) {
        IDXGIAdapter1 *ad = NULL;
        if (fac->lpVtbl->EnumAdapters1(fac, ai, &ad) != S_OK || !ad) break;

        // First scan outputs to see if any output on this adapter is actually HDR
        int any_hdr = 0;
        for (UINT oi = 0; ; oi++) {
            IDXGIOutput *out = NULL;
            if (ad->lpVtbl->EnumOutputs(ad, oi, &out) != S_OK || !out) break;
            IDXGIOutput6 *out6 = NULL;
            if (SUCCEEDED(out->lpVtbl->QueryInterface(out, &kIID_IDXGIOutput6, (void **)&out6)) && out6) {
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(out6->lpVtbl->GetDesc1(out6, &d1))) {
                    if (d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                        d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
                        any_hdr = 1;
                    }
                }
                out6->lpVtbl->Release(out6);
            }
            out->lpVtbl->Release(out);
            if (any_hdr) break;
        }

        if (!any_hdr) {
            ad->lpVtbl->Release(ad);
            continue;
        }

        if (!h_d3d) {
            h_d3d = LoadLibraryW(L"d3d11.dll");
            if (h_d3d) fn_dev = (D3D11CreateDeviceFn)GetProcAddress(h_d3d, "D3D11CreateDevice");
        }
        if (!fn_dev) {
            ad->lpVtbl->Release(ad);
            continue;
        }

        ID3D11Device *dev = NULL;
        ID3D11DeviceContext *ctx = NULL;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        if (FAILED(fn_dev((IDXGIAdapter *)ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                          &fl, 1, D3D11_SDK_VERSION, &dev, NULL, &ctx)) || !dev || !ctx) {
            if (dev) dev->lpVtbl->Release(dev);
            if (ctx) ctx->lpVtbl->Release(ctx);
            ad->lpVtbl->Release(ad);
            continue;
        }

        for (UINT oi = 0; ; oi++) {
            IDXGIOutput *out = NULL;
            if (ad->lpVtbl->EnumOutputs(ad, oi, &out) != S_OK || !out) break;
            IDXGIOutput6 *out6 = NULL;
            if (SUCCEEDED(out->lpVtbl->QueryInterface(out, &kIID_IDXGIOutput6, (void **)&out6)) && out6) {
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(out6->lpVtbl->GetDesc1(out6, &d1)) &&
                    (d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                     d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)) {
                    DXGI_FORMAT fmts[2] = { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM };
                    IDXGIOutputDuplication *dup = NULL;
                    if (SUCCEEDED(out6->lpVtbl->DuplicateOutput1(out6, (IUnknown *)dev, 0, 2, fmts, &dup)) && dup) {
                        IDXGIResource *res = NULL;
                        DXGI_OUTDUPL_FRAME_INFO fi;
                        HRESULT hr = dup->lpVtbl->AcquireNextFrame(dup, 120, &fi, &res);
                        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                            hr = dup->lpVtbl->AcquireNextFrame(dup, 120, &fi, &res);
                        }
                        if (SUCCEEDED(hr) && res) {
                            ID3D11Texture2D *tex = NULL;
                            if (SUCCEEDED(res->lpVtbl->QueryInterface(res, &kIID_ID3D11Texture2D, (void **)&tex)) && tex) {
                                D3D11_TEXTURE2D_DESC td;
                                tex->lpVtbl->GetDesc(tex, &td);
                                D3D11_TEXTURE2D_DESC sd = td;
                                sd.Usage = D3D11_USAGE_STAGING;
                                sd.BindFlags = 0;
                                sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                                sd.MiscFlags = 0;
                                ID3D11Texture2D *stg = NULL;
                                if (SUCCEEDED(dev->lpVtbl->CreateTexture2D(dev, &sd, NULL, &stg)) && stg) {
                                    ctx->lpVtbl->CopyResource(ctx, (ID3D11Resource *)stg, (ID3D11Resource *)tex);
                                    D3D11_MAPPED_SUBRESOURCE map;
                                    if (SUCCEEDED(ctx->lpVtbl->Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &map))) {
                                        int ox = d1.DesktopCoordinates.left - vx;
                                        int oy = d1.DesktopCoordinates.top - vy;
                                        int mw = (int)td.Width;
                                        int mh = (int)td.Height;
                                        // scRGB 1.0 = 80 nits; typical Windows SDR content brightness ~240 nits (3.0)
                                        float sdr_scale = 3.0f;
                                        for (int y = 0; y < mh; y++) {
                                            int dy = oy + y;
                                            if (dy < 0 || dy >= vh) continue;
                                            const uint8_t *srow = (const uint8_t *)map.pData + (size_t)y * (size_t)map.RowPitch;
                                            for (int x = 0; x < mw; x++) {
                                                int dx = ox + x;
                                                if (dx < 0 || dx >= vw) continue;
                                                uint8_t *dp = dst_bgra + ((size_t)dy * (size_t)vw + (size_t)dx) * 4;
                                                if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                                                    const uint16_t *hp = (const uint16_t *)(srow + (size_t)x * 8);
                                                    float fr = fp16_to_f32(hp[0]);
                                                    float fg = fp16_to_f32(hp[1]);
                                                    float fb = fp16_to_f32(hp[2]);
                                                    dp[2] = linear_hdr_to_srgb_u8(fr, sdr_scale);
                                                    dp[1] = linear_hdr_to_srgb_u8(fg, sdr_scale);
                                                    dp[0] = linear_hdr_to_srgb_u8(fb, sdr_scale);
                                                    dp[3] = 255;
                                                } else if (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                                                    const uint8_t *sp = srow + (size_t)x * 4;
                                                    dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255;
                                                }
                                            }
                                        }
                                        ctx->lpVtbl->Unmap(ctx, (ID3D11Resource *)stg, 0);
                                    }
                                    stg->lpVtbl->Release(stg);
                                }
                                tex->lpVtbl->Release(tex);
                            }
                            res->lpVtbl->Release(res);
                            dup->lpVtbl->ReleaseFrame(dup);
                        }
                        dup->lpVtbl->Release(dup);
                    }
                }
                out6->lpVtbl->Release(out6);
            }
            out->lpVtbl->Release(out);
        }

        ctx->lpVtbl->Release(ctx);
        dev->lpVtbl->Release(dev);
        ad->lpVtbl->Release(ad);
    }

    fac->lpVtbl->Release(fac);
    FreeLibrary(h_dxgi);
    if (h_d3d) FreeLibrary(h_d3d);
}

static HBITMAP capture_screen_dib(int vx, int vy, int vw, int vh, int include_cursor, uint8_t **out_bgra) {
    if (vw <= 0 || vh <= 0 || out_bgra == NULL) return NULL;
    *out_bgra = NULL;
    HDC scr = GetDC(NULL);
    if (scr == NULL) return NULL;
    HDC mem = CreateCompatibleDC(scr);
    if (mem == NULL) { ReleaseDC(NULL, scr); return NULL; }

    HBITMAP dib = create_topdown_dib(mem, vw, vh, out_bgra);
    if (dib == NULL || *out_bgra == NULL) {
        DeleteDC(mem);
        ReleaseDC(NULL, scr);
        return NULL;
    }
    HGDIOBJ old = SelectObject(mem, dib);
    BitBlt(mem, 0, 0, vw, vh, scr, vx, vy, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    patch_hdr_outputs_dxgi(*out_bgra, vx, vy, vw, vh);
    if (include_cursor) draw_cursor_into_dc(mem, vx, vy);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);
    return dib;
}

static uint64_t make_capture_from_bgra_crop(const uint8_t *bgra, int full_w, int full_h,
                                            int rx, int ry, int rw, int rh, const char *title) {
    if (bgra == NULL || full_w <= 0 || full_h <= 0) return 0;
    if (rx < 0) { rw += rx; rx = 0; }
    if (ry < 0) { rh += ry; ry = 0; }
    if (rx + rw > full_w) rw = full_w - rx;
    if (ry + rh > full_h) rh = full_h - ry;
    if (rw <= 0 || rh <= 0) return 0;

    size_t npx = (size_t)rw * (size_t)rh;
    uint8_t *rgba = (uint8_t *)malloc(npx * 4);
    if (rgba == NULL) return 0;

    const uint8_t *src_start = bgra + ((size_t)ry * (size_t)full_w + (size_t)rx) * 4;
    rs_bgra_to_rgba_rows(src_start, (size_t)full_w * 4, rgba, rw, rh);
    return rs_cap_create_from_rgba((uint32_t)rw, (uint32_t)rh, rgba, title);
}

// ============================================================================
// Hover Window Finder
// ============================================================================
typedef struct {
    HWND skip_hwnd;
    int  px, py, found;
    RECT rc;
    char title[256];
} HoverSearch;

static BOOL CALLBACK enum_hover_cb(HWND hwnd, LPARAM lp) {
    HoverSearch *hs = (HoverSearch *)lp;
    if (hwnd == hs->skip_hwnd) return TRUE;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    int cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) return TRUE;

    RECT r;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(hwnd, &r)) return TRUE;
    }
    if (r.right - r.left < 24 || r.bottom - r.top < 24) return TRUE;
    if (hs->px >= r.left && hs->px < r.right && hs->py >= r.top && hs->py < r.bottom) {
        wchar_t cls[64] = L"";
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) return TRUE;
        hs->found = 1;
        hs->rc = r;
        wchar_t wt[256] = L"";
        GetWindowTextW(hwnd, wt, 256);
        wide_to_utf8_fixed(wt, hs->title, sizeof(hs->title));
        return FALSE;
    }
    return TRUE;
}

// ============================================================================
// Synchronous Frozen-Screen Region Overlay (freezes menus & tooltips cleanly!)
// ============================================================================
typedef struct {
    HWND     hwnd;
    int      vx, vy, vw, vh;
    int      bench_only;
    double   t_start_ms;
    double   t_capture_ms;
    double   t_first_paint_ms;

    HBITMAP  bmp_bright;
    uint8_t *bits_bright;
    HBITMAP  bmp_dim;
    uint8_t *bits_dim;
    HBITMAP  bmp_back;
    HDC      dc_bright;
    HDC      dc_dim;
    HDC      dc_back;
    HFONT    font_mono;

    int      mouse_x, mouse_y;
    int      dragging;
    int      start_x, start_y;
    int      has_hover;
    RECT     hover_rc;
    char     hover_title[256];

    int      done;
    int      confirmed;
    RECT     result_rc;
    char     result_title[256];
} OverlayState;

static void update_hover_window(HWND hwnd, OverlayState *st) {
    HoverSearch hs;
    ZeroMemory(&hs, sizeof(hs));
    hs.skip_hwnd = hwnd;
    hs.px = st->vx + st->mouse_x;
    hs.py = st->vy + st->mouse_y;
    EnumWindows(enum_hover_cb, (LPARAM)&hs);
    st->has_hover = hs.found;
    if (hs.found) {
        st->hover_rc.left = hs.rc.left - st->vx;
        st->hover_rc.top = hs.rc.top - st->vy;
        st->hover_rc.right = hs.rc.right - st->vx;
        st->hover_rc.bottom = hs.rc.bottom - st->vy;
        strncpy(st->hover_title, hs.title, sizeof(st->hover_title) - 1);
    }
}

static void draw_round_pill(HDC dc, int x, int y, int w, int h, COLORREF bg, COLORREF border) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, 8, 8);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(br);
}

static void paint_overlay(HWND hwnd, OverlayState *st) {
    HDC dc = st->dc_back;
    BitBlt(dc, 0, 0, st->vw, st->vh, st->dc_dim, 0, 0, SRCCOPY);

    RECT sel = {0, 0, 0, 0};
    int has_sel = 0;
    if (st->dragging) {
        sel.left   = (st->start_x < st->mouse_x) ? st->start_x : st->mouse_x;
        sel.right  = (st->start_x > st->mouse_x) ? st->start_x : st->mouse_x;
        sel.top    = (st->start_y < st->mouse_y) ? st->start_y : st->mouse_y;
        sel.bottom = (st->start_y > st->mouse_y) ? st->start_y : st->mouse_y;
        if (sel.right - sel.left >= 2 && sel.bottom - sel.top >= 2) has_sel = 1;
    } else if (st->has_hover) {
        sel = st->hover_rc;
        if (sel.left < 0) sel.left = 0;
        if (sel.top < 0) sel.top = 0;
        if (sel.right > st->vw) sel.right = st->vw;
        if (sel.bottom > st->vh) sel.bottom = st->vh;
        if (sel.right - sel.left >= 4 && sel.bottom - sel.top >= 4) has_sel = 1;
    }

    if (has_sel) {
        int sw = sel.right - sel.left;
        int sh = sel.bottom - sel.top;
        BitBlt(dc, sel.left, sel.top, sw, sh, st->dc_bright, sel.left, sel.top, SRCCOPY);

        HPEN pen = CreatePen(PS_SOLID, 2, st->dragging ? RGB(255, 24, 64) : RGB(255, 90, 115));
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, sel.left, sel.top, sel.right, sel.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(pen);

        wchar_t dim_txt[96];
        if (st->dragging) swprintf(dim_txt, 96, L"%d x %d", sw, sh);
        else swprintf(dim_txt, 96, L"Window %d x %d  (Click or Space)", sw, sh);

        HGDIOBJ of = SelectObject(dc, st->font_mono);
        SIZE tsz;
        GetTextExtentPoint32W(dc, dim_txt, (int)wcslen(dim_txt), &tsz);
        int pw = tsz.cx + 18, ph = tsz.cy + 10;
        int px = sel.left, py = sel.top - ph - 8;
        if (py < 8) py = sel.top + 8;
        if (px + pw > st->vw - 8) px = st->vw - pw - 8;
        if (px < 8) px = 8;

        draw_round_pill(dc, px, py, pw, ph, RGB(14, 14, 20), RGB(255, 24, 64));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(248, 248, 252));
        TextOutW(dc, px + 9, py + 5, dim_txt, (int)wcslen(dim_txt));
        SelectObject(dc, of);
    }

    HPEN cpen = CreatePen(PS_SOLID, 1, RGB(230, 32, 68));
    HGDIOBJ ocp = SelectObject(dc, cpen);
    MoveToEx(dc, 0, st->mouse_y, NULL);
    LineTo(dc, st->vw, st->mouse_y);
    MoveToEx(dc, st->mouse_x, 0, NULL);
    LineTo(dc, st->mouse_x, st->vh);
    SelectObject(dc, ocp);
    DeleteObject(cpen);

    // 8x Pixel Magnifier Loupe + #RRGGBB Hex Readout
    const int zoom = 8, sample_n = 17, loupe_sz = sample_n * zoom, info_h = 46;
    const int box_w = loupe_sz + 16, box_h = loupe_sz + info_h + 8;
    int lx = st->mouse_x + 24, ly = st->mouse_y + 24;

    POINT cur_scr = { st->vx + st->mouse_x, st->vy + st->mouse_y };
    HMONITOR hmon = MonitorFromPoint(cur_scr, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    int mon_l = 0, mon_t = 0, mon_r = st->vw, mon_b = st->vh;
    if (GetMonitorInfoW(hmon, &mi)) {
        mon_l = mi.rcMonitor.left - st->vx;
        mon_t = mi.rcMonitor.top - st->vy;
        mon_r = mi.rcMonitor.right - st->vx;
        mon_b = mi.rcMonitor.bottom - st->vy;
    }
    if (lx + box_w > mon_r - 10) lx = st->mouse_x - box_w - 24;
    if (ly + box_h > mon_b - 10) ly = st->mouse_y - box_h - 24;
    if (lx < mon_l + 6) lx = mon_l + 6;
    if (ly < mon_t + 6) ly = mon_t + 6;

    draw_round_pill(dc, lx, ly, box_w, box_h, RGB(12, 12, 18), RGB(255, 24, 64));
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchBlt(dc, lx + 8, ly + 4, loupe_sz, loupe_sz,
               st->dc_bright, st->mouse_x - sample_n / 2, st->mouse_y - sample_n / 2,
               sample_n, sample_n, SRCCOPY);

    int cx = lx + 8 + (sample_n / 2) * zoom;
    int cy = ly + 4 + (sample_n / 2) * zoom;
    HPEN rpen = CreatePen(PS_SOLID, 2, RGB(255, 24, 64));
    HGDIOBJ orp = SelectObject(dc, rpen);
    HGDIOBJ orb = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, cx - 1, cy - 1, cx + zoom + 1, cy + zoom + 1);
    SelectObject(dc, orb);
    SelectObject(dc, orp);
    DeleteObject(rpen);

    uint8_t pr = 0, pg = 0, pb = 0;
    if (st->mouse_x >= 0 && st->mouse_x < st->vw && st->mouse_y >= 0 && st->mouse_y < st->vh) {
        const uint8_t *p = st->bits_bright + ((size_t)st->mouse_y * (size_t)st->vw + (size_t)st->mouse_x) * 4;
        pb = p[0]; pg = p[1]; pr = p[2];
    }

    HBRUSH swb = CreateSolidBrush(RGB(pr, pg, pb));
    RECT swr = { lx + 10, ly + loupe_sz + 10, lx + 28, ly + loupe_sz + 28 };
    FillRect(dc, &swr, swb);
    DeleteObject(swb);

    HGDIOBJ of2 = SelectObject(dc, st->font_mono);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(242, 242, 248));
    wchar_t hex_line[64];
    swprintf(hex_line, 64, L"#%02X%02X%02X", pr, pg, pb);
    TextOutW(dc, lx + 34, ly + loupe_sz + 10, hex_line, (int)wcslen(hex_line));

    SetTextColor(dc, RGB(150, 150, 168));
    wchar_t xy_line[64];
    swprintf(xy_line, 64, L"%d,%d · [C] Hex", st->vx + st->mouse_x, st->vy + st->mouse_y);
    TextOutW(dc, lx + 10, ly + loupe_sz + 30, xy_line, (int)wcslen(xy_line));
    SelectObject(dc, of2);

    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(hwnd, &ps);
    BitBlt(wdc, 0, 0, st->vw, st->vh, dc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);

    if (st->t_first_paint_ms == 0.0) {
        st->t_first_paint_ms = perf_now_ms() - st->t_start_ms;
        if (st->bench_only) st->done = 1;
    }
}

static LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayState *st = (OverlayState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_CROSS)));
        return TRUE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        if (st != NULL) {
            paint_overlay(hwnd, st);
            return 0;
        }
        break;

    case WM_MOUSEMOVE:
        if (st != NULL) {
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            if (!st->dragging) update_hover_window(hwnd, st);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (st != NULL) {
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            st->start_x = st->mouse_x;
            st->start_y = st->mouse_y;
            st->dragging = 1;
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_LBUTTONUP:
        if (st != NULL && st->dragging) {
            ReleaseCapture();
            st->dragging = 0;
            st->mouse_x = GET_X_LPARAM(lp);
            st->mouse_y = GET_Y_LPARAM(lp);
            int dx = abs(st->mouse_x - st->start_x);
            int dy = abs(st->mouse_y - st->start_y);
            if (dx >= 4 && dy >= 4) {
                st->result_rc.left   = (st->start_x < st->mouse_x) ? st->start_x : st->mouse_x;
                st->result_rc.right  = (st->start_x > st->mouse_x) ? st->start_x : st->mouse_x;
                st->result_rc.top    = (st->start_y < st->mouse_y) ? st->start_y : st->mouse_y;
                st->result_rc.bottom = (st->start_y > st->mouse_y) ? st->start_y : st->mouse_y;
                st->result_title[0] = '\0';
                st->confirmed = 1;
                st->done = 1;
            } else if (st->has_hover) {
                st->result_rc = st->hover_rc;
                strncpy(st->result_title, st->hover_title, sizeof(st->result_title) - 1);
                st->confirmed = 1;
                st->done = 1;
            }
        }
        return 0;

    case WM_RBUTTONDOWN:
        if (st != NULL) { st->confirmed = 0; st->done = 1; }
        return 0;

    case WM_KEYDOWN:
        if (st != NULL) {
            if (wp == VK_ESCAPE) {
                st->confirmed = 0; st->done = 1;
            } else if (wp == VK_SPACE && st->has_hover && !st->dragging) {
                st->result_rc = st->hover_rc;
                strncpy(st->result_title, st->hover_title, sizeof(st->result_title) - 1);
                st->confirmed = 1; st->done = 1;
            } else if (wp == 'C' || wp == 'c') {
                if (st->mouse_x >= 0 && st->mouse_x < st->vw && st->mouse_y >= 0 && st->mouse_y < st->vh) {
                    const uint8_t *p = st->bits_bright + ((size_t)st->mouse_y * (size_t)st->vw + (size_t)st->mouse_x) * 4;
                    char hex[16];
                    snprintf(hex, sizeof(hex), "#%02X%02X%02X", p[2], p[1], p[0]);
                    rs_clipboard_set_text((const uint8_t *)hex, strlen(hex));
                }
                st->confirmed = 0; st->done = 1;
            } else if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == VK_DOWN) {
                POINT pt;
                if (GetCursorPos(&pt)) {
                    int step = (GetKeyState(VK_SHIFT) & 0x8000) ? 10 : 1;
                    if (wp == VK_LEFT)  pt.x -= step;
                    if (wp == VK_RIGHT) pt.x += step;
                    if (wp == VK_UP)    pt.y -= step;
                    if (wp == VK_DOWN)  pt.y += step;
                    SetCursorPos(pt.x, pt.y);
                }
            }
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static uint64_t run_region_overlay_internal(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len,
                                            int bench_only, double *out_timings) {
    double t0 = perf_now_ms();
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return 0;

    OverlayState st;
    ZeroMemory(&st, sizeof(st));
    st.vx = vx; st.vy = vy; st.vw = vw; st.vh = vh;
    st.bench_only = bench_only;
    st.t_start_ms = t0;

    POINT cur_pt;
    GetCursorPos(&cur_pt);
    st.mouse_x = cur_pt.x - vx;
    st.mouse_y = cur_pt.y - vy;

    // 1. Freeze the ENTIRE virtual screen BEFORE creating/focusing the overlay window!
    // This guarantees context menus, hover tooltips, and animations are captured intact.
    HDC scr = GetDC(NULL);
    if (scr == NULL) return 0;
    st.dc_bright  = CreateCompatibleDC(scr);
    st.dc_dim     = CreateCompatibleDC(scr);
    st.dc_back    = CreateCompatibleDC(scr);
    st.bmp_bright = create_topdown_dib(st.dc_bright, vw, vh, &st.bits_bright);
    st.bmp_dim    = create_topdown_dib(st.dc_dim,    vw, vh, &st.bits_dim);
    st.bmp_back   = CreateCompatibleBitmap(scr, vw, vh);
    if (!st.dc_bright || !st.dc_dim || !st.dc_back || !st.bmp_bright || !st.bmp_dim || !st.bmp_back) {
        ReleaseDC(NULL, scr);
        goto cleanup;
    }
    SelectObject(st.dc_bright, st.bmp_bright);
    SelectObject(st.dc_dim,    st.bmp_dim);
    SelectObject(st.dc_back,   st.bmp_back);

    BitBlt(st.dc_bright, 0, 0, vw, vh, scr, vx, vy, SRCCOPY | CAPTUREBLT);
    GdiFlush();
    patch_hdr_outputs_dxgi(st.bits_bright, vx, vy, vw, vh);
    if (include_cursor) draw_cursor_into_dc(st.dc_bright, vx, vy);
    dim_bgra_rect_swar(st.bits_bright, st.bits_dim, vw, 0, 0, vw, vh);
    ReleaseDC(NULL, scr);
    st.t_capture_ms = perf_now_ms() - t0;

    static const wchar_t *kClass = L"RedshotRegionOverlayClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_CROSS));
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    st.font_mono = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kClass, L"Redshot Capture",
        WS_POPUP,
        vx, vy, vw, vh,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );
    if (hwnd == NULL) goto cleanup;
    st.hwnd = hwnd;

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&st);
    update_hover_window(hwnd, &st);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(hwnd);

    if (out_timings != NULL) {
        out_timings[0] = st.t_first_paint_ms;
        out_timings[1] = st.t_capture_ms;
        out_timings[2] = st.t_first_paint_ms;
    }

    uint64_t handle = 0;
    if (st.confirmed && st.bits_bright != NULL) {
        int rx = st.result_rc.left;
        int ry = st.result_rc.top;
        int rw = st.result_rc.right - st.result_rc.left;
        int rh = st.result_rc.bottom - st.result_rc.top;
        handle = make_capture_from_bgra_crop(st.bits_bright, vw, vh, rx, ry, rw, rh, st.result_title);
        if (handle != 0 && out_rect != NULL && out_rect_len >= 4) {
            out_rect[0] = vx + rx;
            out_rect[1] = vy + ry;
            out_rect[2] = rw;
            out_rect[3] = rh;
        }
    }

    if (st.font_mono) DeleteObject(st.font_mono);
    if (st.dc_bright) DeleteDC(st.dc_bright);
    if (st.dc_dim)    DeleteDC(st.dc_dim);
    if (st.dc_back)   DeleteDC(st.dc_back);
    if (st.bmp_bright) DeleteObject(st.bmp_bright);
    if (st.bmp_dim)    DeleteObject(st.bmp_dim);
    if (st.bmp_back)   DeleteObject(st.bmp_back);
    return handle;

cleanup:
    if (st.font_mono) DeleteObject(st.font_mono);
    if (st.dc_bright) DeleteDC(st.dc_bright);
    if (st.dc_dim)    DeleteDC(st.dc_dim);
    if (st.dc_back)   DeleteDC(st.dc_back);
    if (st.bmp_bright) DeleteObject(st.bmp_bright);
    if (st.bmp_dim)    DeleteObject(st.bmp_dim);
    if (st.bmp_back)   DeleteObject(st.bmp_back);
    return 0;
}

uint64_t rs_capture_region_interactive(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    return run_region_overlay_internal(include_cursor, out_rect, out_rect_len, 0, NULL);
}

int32_t rs_select_region_rect(int32_t *out_rect, size_t out_rect_len) {
    if (out_rect == NULL || out_rect_len < 4) return 0;
    uint64_t h = run_region_overlay_internal(0, out_rect, out_rect_len, 0, NULL);
    if (h == 0) return 0;
    rs_cap_free(h);
    return (out_rect[2] >= 16 && out_rect[3] >= 16) ? 1 : 0;
}

int32_t rs_bench_region_overlay(double *out_ms, size_t out_len) {
    double t[3] = {0.0, 0.0, 0.0};
    run_region_overlay_internal(0, NULL, 0, 1, t);
    if (out_ms != NULL && out_len >= 3) {
        out_ms[0] = t[0];
        out_ms[1] = t[1];
        out_ms[2] = t[2];
        return 1;
    }
    return 0;
}

// ============================================================================
// Headless / Offscreen / Virtual-Desktop / Blank-Frame / Warm Daemon Helpers
// ============================================================================
static char    g_win_last_error[256] = "";
static int32_t g_win_last_method = RS_CAP_METHOD_SCREEN;

static void win_set_last_error(const char *fmt, ...) {
    if (!fmt) { g_win_last_error[0] = '\0'; return; }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_win_last_error, sizeof(g_win_last_error), fmt, ap);
    va_end(ap);
    g_win_last_error[sizeof(g_win_last_error) - 1] = '\0';
}

void rs_set_display(const uint8_t *disp_utf8, size_t disp_len) {
    (void)disp_utf8; (void)disp_len;
}

int32_t rs_has_display_override(void) {
    return 0;
}

int32_t rs_last_error(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0 || g_win_last_error[0] == '\0') return 0;
    size_t n = strlen(g_win_last_error);
    if (n > out_cap) n = out_cap;
    memcpy(out_buf, g_win_last_error, n);
    return (int32_t)n;
}

int32_t rs_last_capture_method(void) {
    return g_win_last_method;
}

typedef struct RsIVirtualDesktopManagerVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **ppvObject);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG   (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *IsWindowOnCurrentVirtualDesktop)(void *This, HWND topLevelWindow, BOOL *onCurrentDesktop);
    HRESULT (STDMETHODCALLTYPE *GetWindowDesktopId)(void *This, HWND topLevelWindow, GUID *desktopId);
    HRESULT (STDMETHODCALLTYPE *MoveWindowToDesktop)(void *This, HWND topLevelWindow, REFGUID desktopId);
} RsIVirtualDesktopManagerVtbl;

typedef struct RsIVirtualDesktopManager {
    const RsIVirtualDesktopManagerVtbl *lpVtbl;
} RsIVirtualDesktopManager;

// Returns 1 if a DWM_CLOAKED_SHELL window is a genuine top-level window on another Virtual Desktop
static int is_window_on_other_virtual_desktop(HWND hwnd) {
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return 0;
    static const CLSID kCLSID_VDM =
        {0xaa509086, 0x5ca9, 0x4c25, {0x8f, 0x95, 0x58, 0x9d, 0x3c, 0x07, 0xb4, 0x8a}};
    static const IID kIID_IVDM =
        {0xa5cd92ff, 0x29be, 0x454c, {0x8d, 0x04, 0xd8, 0x28, 0x79, 0xfb, 0x3f, 0x1b}};

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int did_co = SUCCEEDED(hr_co);
    int on_other = 0;
    RsIVirtualDesktopManager *vdm = NULL;
    if (SUCCEEDED(CoCreateInstance(&kCLSID_VDM, NULL, CLSCTX_INPROC_SERVER, &kIID_IVDM, (void **)&vdm)) && vdm) {
        BOOL on_cur = TRUE;
        GUID did;
        ZeroMemory(&did, sizeof(did));
        if (SUCCEEDED(vdm->lpVtbl->IsWindowOnCurrentVirtualDesktop(vdm, hwnd, &on_cur)) && !on_cur &&
            SUCCEEDED(vdm->lpVtbl->GetWindowDesktopId(vdm, hwnd, &did))) {
            static const GUID kGuidZero = {0};
            if (!IsEqualGUID(&did, &kGuidZero)) {
                on_other = 1;
            }
        }
        vdm->lpVtbl->Release(vdm);
    }
    if (did_co) CoUninitialize();
    return on_other;
}

int rs_capture_screen_rect_rgba(int x, int y, int w, int h, int include_cursor, uint8_t **out_rgba) {
    if (!out_rgba || w <= 0 || h <= 0) return 0;
    *out_rgba = NULL;
    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(x, y, w, h, include_cursor, &bgra);
    if (!dib || !bgra) {
        if (dib) DeleteObject(dib);
        return 0;
    }
    uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (rgba) {
        rs_bgra_to_rgba_rows(bgra, (size_t)w * 4, rgba, w, h);
    }
    DeleteObject(dib);
    if (!rgba) return 0;
    *out_rgba = rgba;
    return 1;
}

static uint64_t capture_window_hwnd_local(HWND hwnd, int32_t include_cursor,
                                          int32_t *out_rect, size_t out_rect_len,
                                          int32_t *out_method, size_t out_method_len) {
    g_win_last_error[0] = '\0';
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
    if (hwnd == NULL || !IsWindow(hwnd)) {
        win_set_last_error("Target window handle is invalid or closed");
        return 0;
    }
    if (IsIconic(hwnd)) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        win_set_last_error("Target window is minimized and cannot be captured");
        return 0;
    }

    RECT ext, wr;
    if (!rs_get_window_frame_rect(hwnd, &ext, &wr)) {
        win_set_last_error("Target window has empty or unreadable bounds");
        return 0;
    }

    wchar_t wt[256] = L"";
    GetWindowTextW(hwnd, wt, 256);
    char title[256];
    wide_to_utf8_fixed(wt, title, sizeof(title));

    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked));
    int offscreen = rs_is_rect_completely_offscreen(&ext);
    int covered = (cloaked != 0 || offscreen) ? 1 : rs_is_window_covered(hwnd, &ext);
    int locked = rs_is_session_locked_or_disconnected();
    int is_visible = (!covered && cloaked == 0 && !offscreen && !locked);

    uint32_t cw = 0, ch = 0;
    int wgc_blank = 0;

    // 1. Primary: Windows.Graphics.Capture (zero-copy mapped staging)
    RsWgcMapped *mapped = rs_wgc_capture_window_mapped(hwnd, include_cursor, &cw, &ch);
    if (mapped && cw > 0 && ch > 0) {
        wgc_blank = rs_wgc_mapped_is_uniform(mapped);
        if (!wgc_blank) {
            RsCaptureBuf *cap = (RsCaptureBuf *)calloc(1, sizeof(RsCaptureBuf));
            if (cap) {
                cap->w = cw;
                cap->h = ch;
                cap->wgc_mapped = mapped;
                strncpy(cap->title, title, sizeof(cap->title) - 1);
                g_win_last_method = RS_CAP_METHOD_WGC;
                if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_WGC;
                if (out_rect && out_rect_len >= 4) {
                    out_rect[0] = ext.left; out_rect[1] = ext.top;
                    out_rect[2] = (int32_t)cw; out_rect[3] = (int32_t)ch;
                }
                return (uint64_t)(uintptr_t)cap;
            }
        }
        rs_wgc_mapped_free(mapped);
        mapped = NULL;
    }

    // 2. If WGC failed outright OR returned blank on a covered/offscreen/cloaked window,
    //    try PrintWindow (PW_RENDERFULLCONTENT + legacy fallback); accept only if non-uniform.
    //    If WGC returned blank on a visible (unoccluded) window, fall straight back to screen copy!
    if (!(wgc_blank && is_visible)) {
        uint8_t *pw_rgba = NULL;
        uint32_t pw_w = 0, pw_h = 0;
        if (rs_printwindow_capture_window_rgba(hwnd, include_cursor, &pw_rgba, &pw_w, &pw_h) &&
            pw_rgba && pw_w > 0 && pw_h > 0) {
            if (!rs_pixels_interior_is_uniform(pw_rgba, (size_t)pw_w * 4, (int)pw_w, (int)pw_h,
                                               RS_PNG_FMT_RGBA8, NULL)) {
                g_win_last_method = RS_CAP_METHOD_PRINTWINDOW;
                if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_PRINTWINDOW;
                if (out_rect && out_rect_len >= 4) {
                    out_rect[0] = ext.left; out_rect[1] = ext.top;
                    out_rect[2] = (int32_t)pw_w; out_rect[3] = (int32_t)pw_h;
                }
                return rs_cap_create_from_rgba(pw_w, pw_h, pw_rgba, title);
            }
            free(pw_rgba);
        }
    }

    // 3. Visible on-screen window -> fall back cleanly to screen-rect copy
    if (is_visible) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vr = vx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vb = vy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        RECT cl = ext;
        if (cl.left < vx) cl.left = vx;
        if (cl.top < vy) cl.top = vy;
        if (cl.right > vr) cl.right = vr;
        if (cl.bottom > vb) cl.bottom = vb;
        int rw = cl.right - cl.left;
        int rh = cl.bottom - cl.top;
        if (rw > 4 && rh > 4) {
            uint8_t *bgra = NULL;
            HBITMAP dib = capture_screen_dib(cl.left, cl.top, rw, rh, include_cursor, &bgra);
            if (dib != NULL) {
                uint64_t h = make_capture_from_bgra_crop(bgra, rw, rh, 0, 0, rw, rh, title);
                DeleteObject(dib);
                if (h != 0) {
                    g_win_last_method = RS_CAP_METHOD_SCREEN;
                    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
                    if (out_rect && out_rect_len >= 4) {
                        out_rect[0] = cl.left; out_rect[1] = cl.top; out_rect[2] = rw; out_rect[3] = rh;
                    }
                    return h;
                }
            }
        }
    }

    // 4. Covered / offscreen / cloaked / locked window produced a blank frame -> explicit error!
    const char *label = title[0] ? title : "window";
    if (locked) {
        win_set_last_error("Session desktop is locked or disconnected and '%s' produced a blank frame", label);
    } else if (cloaked != 0) {
        win_set_last_error("Window '%s' is cloaked (e.g. on another virtual desktop) and produced a blank frame", label);
    } else if (offscreen) {
        win_set_last_error("Window '%s' is offscreen and produced a blank frame", label);
    } else {
        win_set_last_error("Window '%s' is covered and produced a blank frame (the application likely suspends rendering while occluded)", label);
    }
    return 0;
}

uint64_t rs_capture_window_hwnd(uint64_t hwnd_u64, int32_t include_cursor,
                                int32_t *out_rect, size_t out_rect_len,
                                int32_t *out_method, size_t out_method_len) {
    g_win_last_error[0] = '\0';
    HWND hwnd = (HWND)(uintptr_t)hwnd_u64;
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
    if (hwnd == NULL || !IsWindow(hwnd)) {
        win_set_last_error("Target window handle is invalid or closed");
        return 0;
    }
    if (IsIconic(hwnd)) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        win_set_last_error("Target window is minimized and cannot be captured");
        return 0;
    }

    // Try warm persistent WGC daemon first (reuses D3D11 device + WinRT factories + cached sessions)
    uint8_t *d_rgba = NULL;
    int32_t d_rect[4] = { 0, 0, 0, 0 };
    uint32_t d_wh[2] = { 0, 0 };
    int32_t d_method = RS_CAP_METHOD_SCREEN;
    char d_title[256] = "";
    char d_err[256] = "";
    int dr = rs_wgc_daemon_shot_rgba(hwnd, include_cursor, &d_rgba, d_rect, d_wh, &d_method,
                                     d_title, sizeof(d_title), d_err, sizeof(d_err));
    if (dr == 1 && d_rgba && d_wh[0] > 0 && d_wh[1] > 0) {
        g_win_last_method = d_method;
        if (out_method && out_method_len >= 1) out_method[0] = d_method;
        if (out_rect && out_rect_len >= 4) {
            out_rect[0] = d_rect[0]; out_rect[1] = d_rect[1];
            out_rect[2] = d_rect[2]; out_rect[3] = d_rect[3];
        }
        return rs_cap_create_from_rgba(d_wh[0], d_wh[1], d_rgba, d_title);
    }
    if (d_rgba) free(d_rgba);
    if (dr == -1) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        win_set_last_error("%s", d_err[0] ? d_err : "Target window is minimized and cannot be captured");
        return 0;
    }
    if (dr == -2) {
        win_set_last_error("%s", d_err[0] ? d_err : "Window capture produced a blank frame");
        return 0;
    }

    return capture_window_hwnd_local(hwnd, include_cursor, out_rect, out_rect_len, out_method, out_method_len);
}

int32_t rs_shot_window_png(uint64_t hwnd_u64, int32_t include_cursor,
                           const uint8_t *path_utf8, size_t path_len,
                           int32_t *out_rect, size_t out_rect_len,
                           uint32_t *out_wh, size_t out_wh_len,
                           int32_t *out_method, size_t out_method_len,
                           uint8_t *out_title, size_t out_title_cap) {
    g_win_last_error[0] = '\0';
    HWND hwnd = (HWND)(uintptr_t)hwnd_u64;
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
    if (hwnd == NULL || !IsWindow(hwnd)) {
        win_set_last_error("Target window handle is invalid or closed");
        return 0;
    }
    if (IsIconic(hwnd)) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        win_set_last_error("Target window is minimized and cannot be captured");
        return RS_WIN_ERR_MINIMIZED;
    }

    // 1. Try warm persistent WGC daemon (direct zero-copy PNG write, zero per-call D3D11/WinRT init!)
    int32_t d_rect[4] = { 0, 0, 0, 0 };
    uint32_t d_wh[2] = { 0, 0 };
    int32_t d_method = RS_CAP_METHOD_SCREEN;
    char d_title[256] = "";
    char d_err[256] = "";
    int dr = rs_wgc_daemon_shot_png(hwnd, include_cursor, path_utf8, path_len,
                                    d_rect, d_wh, &d_method,
                                    d_title, sizeof(d_title), d_err, sizeof(d_err));
    if (dr == 1) {
        g_win_last_method = d_method;
        if (out_method && out_method_len >= 1) out_method[0] = d_method;
        if (out_rect && out_rect_len >= 4) {
            out_rect[0] = d_rect[0]; out_rect[1] = d_rect[1];
            out_rect[2] = d_rect[2]; out_rect[3] = d_rect[3];
        }
        if (out_wh && out_wh_len >= 2) { out_wh[0] = d_wh[0]; out_wh[1] = d_wh[1]; }
        if (out_title && out_title_cap > 0) {
            size_t n = strlen(d_title);
            if (n > out_title_cap) n = out_title_cap;
            memcpy(out_title, d_title, n);
            return n > 0 ? (int32_t)n : 1;
        }
        return 1;
    }
    if (dr == -1) {
        if (out_method && out_method_len >= 1) out_method[0] = RS_WIN_ERR_MINIMIZED;
        win_set_last_error("%s", d_err[0] ? d_err : "Target window is minimized and cannot be captured");
        return RS_WIN_ERR_MINIMIZED;
    }
    if (dr == -2) {
        win_set_last_error("%s", d_err[0] ? d_err : "Window capture produced a blank frame");
        return 0;
    }

    // 2. Call 1 (daemon warming asynchronously in background) or REDSHOT_NO_DAEMON=1: local WARP path
    int32_t method = RS_CAP_METHOD_SCREEN;
    uint64_t h = capture_window_hwnd_local(hwnd, include_cursor, out_rect, out_rect_len, &method, 1);
    if (out_method && out_method_len >= 1) out_method[0] = method;
    if (method == RS_WIN_ERR_MINIMIZED) {
        if (h != 0) rs_cap_free(h);
        return RS_WIN_ERR_MINIMIZED;
    }
    if (h == 0) return 0;

    uint32_t wh[2] = { 0, 0 };
    if (!rs_cap_get_dims(h, wh, 2) || wh[0] == 0 || wh[1] == 0) {
        rs_cap_free(h);
        return 0;
    }
    if (out_wh && out_wh_len >= 2) { out_wh[0] = wh[0]; out_wh[1] = wh[1]; }
    int32_t tlen = (out_title && out_title_cap > 0) ? rs_cap_get_title(h, out_title, out_title_cap) : 0;
    int32_t ok = rs_cap_save_png(h, path_utf8, path_len);
    rs_cap_free(h);
    if (!ok) {
        win_set_last_error("Failed to save screenshot PNG");
        return 0;
    }
    return tlen > 0 ? tlen : 1;
}

uint64_t rs_capture_active_window(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    HWND fg = GetForegroundWindow();
    if (fg == NULL || IsIconic(fg)) return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
    RECT ext;
    if (!rs_get_window_frame_rect(fg, &ext, NULL)) {
        return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
    }
    int rw = ext.right - ext.left, rh = ext.bottom - ext.top;
    if (rw <= 4 || rh <= 4) return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);

    int32_t method = RS_CAP_METHOD_SCREEN;
    uint64_t h = rs_capture_window_hwnd((uint64_t)(uintptr_t)fg, include_cursor, out_rect, out_rect_len, &method, 1);
    if (h != 0) return h;
    return rs_capture_fullscreen(include_cursor, out_rect, out_rect_len);
}

uint64_t rs_capture_fullscreen(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len) {
    g_win_last_error[0] = '\0';
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) {
        win_set_last_error("Virtual screen has empty dimensions (%dx%d)", vw, vh);
        return 0;
    }

    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(vx, vy, vw, vh, include_cursor, &bgra);
    if (dib == NULL) {
        if (rs_is_session_locked_or_disconnected()) {
            win_set_last_error("Session desktop is locked or disconnected; fullscreen capture unavailable");
        }
        return 0;
    }

    uint64_t h = make_capture_from_bgra_crop(bgra, vw, vh, 0, 0, vw, vh, "Desktop");
    DeleteObject(dib);
    if (h != 0) {
        g_win_last_method = RS_CAP_METHOD_SCREEN;
        if (out_rect != NULL && out_rect_len >= 4) {
            out_rect[0] = vx; out_rect[1] = vy; out_rect[2] = vw; out_rect[3] = vh;
        }
    }
    return h;
}

uint64_t rs_capture_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t include_cursor) {
    g_win_last_error[0] = '\0';
    if (w <= 0 || h <= 0) return 0;
    uint8_t *bgra = NULL;
    HBITMAP dib = capture_screen_dib(x, y, w, h, include_cursor, &bgra);
    if (dib == NULL) {
        if (rs_is_session_locked_or_disconnected()) {
            win_set_last_error("Session desktop is locked or disconnected; screen rect capture unavailable");
        }
        return 0;
    }
    uint64_t cap = make_capture_from_bgra_crop(bgra, w, h, 0, 0, w, h, "Region");
    DeleteObject(dib);
    if (cap != 0) g_win_last_method = RS_CAP_METHOD_SCREEN;
    return cap;
}

// ============================================================================
// Window Discovery by Title Substring / Hex HWND & Window Listing (Agent / CLI)
// ============================================================================
static int wcs_contains_ci(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = wcslen(needle);
    size_t hlen = wcslen(hay);
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (_wcsnicmp(hay + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

static int get_window_unclamped_bounds(HWND hwnd, RECT *out_r) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return 0;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        // Allow genuine top-level windows on another Virtual Desktop (DWM_CLOAKED_SHELL == 2),
        // while filtering out suspended/hidden UWP background apps (DWM_CLOAKED_APP/INHERITED).
        if (cloaked != 2 || !is_window_on_other_virtual_desktop(hwnd)) {
            return 0;
        }
    }
    RECT r;
    if (!rs_get_window_frame_rect(hwnd, &r, NULL)) return 0;
    if ((r.right - r.left) < 32 || (r.bottom - r.top) < 32) return 0;
    *out_r = r;
    return 1;
}

static void get_process_name_utf8(DWORD pid, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (pid == 0) return;
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return;
    wchar_t path[1024];
    DWORD plen = 1024;
    if (QueryFullProcessImageNameW(hp, 0, path, &plen) && plen > 0) {
        const wchar_t *base = path;
        for (DWORD i = 0; i < plen; i++) {
            if (path[i] == L'\\' || path[i] == L'/') base = path + i + 1;
        }
        wide_to_utf8_fixed(base, dst, cap);
        for (size_t i = 0; dst[i] != '\0'; i++) {
            if (dst[i] == '\t' || dst[i] == '\r' || dst[i] == '\n') dst[i] = ' ';
        }
    }
    CloseHandle(hp);
}

typedef struct {
    wchar_t query[256];
    int     found;
    HWND    hwnd;
    RECT    rc;
    wchar_t title[256];
    int     found_min;
    HWND    min_hwnd;
    wchar_t min_title[256];
} FindWinCtx;

static BOOL CALLBACK enum_find_win_cb(HWND hwnd, LPARAM lp) {
    FindWinCtx *ctx = (FindWinCtx *)lp;
    wchar_t wt[256];
    int tlen = GetWindowTextW(hwnd, wt, 256);
    if (tlen <= 0) return TRUE;
    if (!wcs_contains_ci(wt, ctx->query)) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    if (IsIconic(hwnd)) {
        if (!ctx->found_min) {
            ctx->found_min = 1;
            ctx->min_hwnd = hwnd;
            wcsncpy(ctx->min_title, wt, 255);
            ctx->min_title[255] = L'\0';
        }
        return TRUE; // Keep looking in case a non-minimized matching window also exists
    }

    RECT r;
    if (!get_window_unclamped_bounds(hwnd, &r)) return TRUE;
    ctx->found = 1;
    ctx->hwnd = hwnd;
    ctx->rc = r;
    wcsncpy(ctx->title, wt, 255);
    ctx->title[255] = L'\0';
    return FALSE; // Stop at top-most non-minimized matching window in Z-order
}

static int parse_hex_hwnd_w(const wchar_t *s, HWND *out_hwnd) {
    if (!s || s[0] != L'0' || (s[1] != L'x' && s[1] != L'X') || s[2] == L'\0') return 0;
    wchar_t *end = NULL;
    unsigned long long v = wcstoull(s + 2, &end, 16);
    if (!end || *end != L'\0' || v == 0ULL) return 0;
    if (out_hwnd) *out_hwnd = (HWND)(uintptr_t)v;
    return 1;
}

int32_t rs_find_window_target(const uint8_t *query_utf8, size_t query_len,
                              int32_t *out_rect, size_t out_rect_len,
                              uint64_t *out_hwnd, size_t out_hwnd_len,
                              uint8_t *out_title, size_t out_title_cap) {
    g_win_last_error[0] = '\0';
    if (!query_utf8 || query_len == 0 || !out_rect || out_rect_len < 4) return 0;
    if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = 0;

    FindWinCtx ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)query_utf8, (int)query_len, ctx.query, 255);
    if (wn <= 0) return 0;
    ctx.query[wn] = L'\0';

    // Direct hex HWND lookup (e.g. --shot-window 0x1a042c) — works even for DWM-cloaked windows!
    HWND direct_hwnd = NULL;
    if (parse_hex_hwnd_w(ctx.query, &direct_hwnd)) {
        if (!IsWindow(direct_hwnd)) {
            win_set_last_error("Window handle 0x%llx does not exist", (unsigned long long)(uintptr_t)direct_hwnd);
            return 0;
        }
        wchar_t wt[256] = L"";
        GetWindowTextW(direct_hwnd, wt, 256);
        if (wt[0] == L'\0') wcsncpy(wt, ctx.query, 255);
        if (IsIconic(direct_hwnd)) {
            out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = 0; out_rect[3] = 0;
            if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)(uintptr_t)direct_hwnd;
            if (out_title && out_title_cap > 0) {
                int n = WideCharToMultiByte(CP_UTF8, 0, wt, -1, (char *)out_title, (int)out_title_cap, NULL, NULL);
                return (n > 1) ? -(n - 1) : -1;
            }
            return -1;
        }
        RECT r;
        if (!rs_get_window_frame_rect(direct_hwnd, &r, NULL)) {
            win_set_last_error("Window 0x%llx has empty bounds", (unsigned long long)(uintptr_t)direct_hwnd);
            return 0;
        }
        out_rect[0] = r.left; out_rect[1] = r.top;
        out_rect[2] = r.right - r.left; out_rect[3] = r.bottom - r.top;
        if (out_hwnd && out_hwnd_len >= 1) out_hwnd[0] = (uint64_t)(uintptr_t)direct_hwnd;
        if (out_title && out_title_cap > 0) {
            int n = WideCharToMultiByte(CP_UTF8, 0, wt, -1, (char *)out_title, (int)out_title_cap, NULL, NULL);
            return (n > 1) ? (n - 1) : 1;
        }
        return 1;
    }

    EnumWindows(enum_find_win_cb, (LPARAM)&ctx);
    if (ctx.found) {
        out_rect[0] = ctx.rc.left;
        out_rect[1] = ctx.rc.top;
        out_rect[2] = ctx.rc.right - ctx.rc.left;
        out_rect[3] = ctx.rc.bottom - ctx.rc.top;
        if (out_hwnd && out_hwnd_len >= 1) {
            out_hwnd[0] = (uint64_t)(uintptr_t)ctx.hwnd;
        }
        if (out_title && out_title_cap > 0) {
            int n = WideCharToMultiByte(CP_UTF8, 0, ctx.title, -1, (char *)out_title, (int)out_title_cap, NULL, NULL);
            return (n > 1) ? (n - 1) : 1;
        }
        return 1;
    }

    if (ctx.found_min) {
        out_rect[0] = 0; out_rect[1] = 0; out_rect[2] = 0; out_rect[3] = 0;
        if (out_hwnd && out_hwnd_len >= 1) {
            out_hwnd[0] = (uint64_t)(uintptr_t)ctx.min_hwnd;
        }
        if (out_title && out_title_cap > 0) {
            int n = WideCharToMultiByte(CP_UTF8, 0, ctx.min_title, -1, (char *)out_title, (int)out_title_cap, NULL, NULL);
            return (n > 1) ? -(n - 1) : -1;
        }
        return -1;
    }
    return 0;
}

int32_t rs_find_window_rect(const uint8_t *query_utf8, size_t query_len,
                            int32_t *out_rect, size_t out_rect_len,
                            uint8_t *out_title, size_t out_title_cap) {
    uint64_t hwnd = 0;
    int32_t r = rs_find_window_target(query_utf8, query_len, out_rect, out_rect_len, &hwnd, 1, out_title, out_title_cap);
    return (r > 0) ? r : 0;
}

#define RS_MAX_LIST_DEDUPE 512

typedef struct {
    int32_t x, y, w, h;
    char    proc[128];
    char    title[384];
} SeenWinEntry;

typedef struct {
    uint8_t      *buf;
    size_t        cap;
    size_t        len;
    SeenWinEntry *seen;
    size_t        seen_count;
} ListWinCtx;

static BOOL CALLBACK enum_list_win_cb(HWND hwnd, LPARAM lp) {
    ListWinCtx *ctx = (ListWinCtx *)lp;
    wchar_t wt[256];
    int tlen = GetWindowTextW(hwnd, wt, 256);
    if (tlen <= 0) return TRUE;
    RECT r;
    if (!get_window_unclamped_bounds(hwnd, &r)) return TRUE;

    char u8[384];
    int n = WideCharToMultiByte(CP_UTF8, 0, wt, -1, u8, sizeof(u8), NULL, NULL);
    if (n <= 1) return TRUE;
    for (int i = 0; u8[i] != '\0'; i++) {
        if (u8[i] == '\t' || u8[i] == '\r' || u8[i] == '\n') u8[i] = ' ';
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    char proc[128];
    get_process_name_utf8(pid, proc, sizeof(proc));

    int32_t rx = (int32_t)r.left;
    int32_t ry = (int32_t)r.top;
    int32_t rw = (int32_t)(r.right - r.left);
    int32_t rh = (int32_t)(r.bottom - r.top);

    // Dedupe identical (title, process, x, y, w, h) entries, keeping topmost in Z-order
    if (ctx->seen) {
        for (size_t i = 0; i < ctx->seen_count; i++) {
            const SeenWinEntry *e = &ctx->seen[i];
            if (e->x == rx && e->y == ry && e->w == rw && e->h == rh &&
                strcmp(e->proc, proc) == 0 && strcmp(e->title, u8) == 0) {
                return TRUE;
            }
        }
        if (ctx->seen_count < RS_MAX_LIST_DEDUPE) {
            SeenWinEntry *dst = &ctx->seen[ctx->seen_count++];
            dst->x = rx; dst->y = ry; dst->w = rw; dst->h = rh;
            strncpy(dst->proc, proc, sizeof(dst->proc) - 1);
            dst->proc[sizeof(dst->proc) - 1] = '\0';
            strncpy(dst->title, u8, sizeof(dst->title) - 1);
            dst->title[sizeof(dst->title) - 1] = '\0';
        }
    }

    char line[640];
    int ln = snprintf(line, sizeof(line), "%ld,%ld,%ld,%ld\t%lu\t%s\t%s\n",
                      (long)rx, (long)ry, (long)rw, (long)rh,
                      (unsigned long)pid, proc, u8);
    if (ln > 0 && ctx->len + (size_t)ln < ctx->cap) {
        memcpy(ctx->buf + ctx->len, line, (size_t)ln);
        ctx->len += (size_t)ln;
    }
    return TRUE;
}

int32_t rs_list_windows(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    ListWinCtx ctx;
    ctx.buf = out_buf;
    ctx.cap = out_cap;
    ctx.len = 0;
    ctx.seen = (SeenWinEntry *)calloc(RS_MAX_LIST_DEDUPE, sizeof(SeenWinEntry));
    ctx.seen_count = 0;
    EnumWindows(enum_list_win_cb, (LPARAM)&ctx);
    free(ctx.seen);
    return (int32_t)ctx.len;
}

int32_t rs_cap_get_dims(uint64_t handle, uint32_t *out_wh, size_t out_wh_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || out_wh == NULL || out_wh_len < 2) return 0;
    out_wh[0] = cap->w;
    out_wh[1] = cap->h;
    return 1;
}

int32_t rs_cap_get_title(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || out_buf == NULL || out_len == 0) return 0;
    size_t n = strlen(cap->title);
    if (n > out_len) n = out_len;
    memcpy(out_buf, cap->title, n);
    return (int32_t)n;
}

uint64_t rs_cap_copy_rgba(uint64_t handle, uint8_t *out_buf, size_t out_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || out_buf == NULL) return 0;
    size_t total = (size_t)cap->w * (size_t)cap->h * 4;
    if (out_len < total) return 0;
    if (cap->wgc_mapped != NULL) {
        return (uint64_t)rs_wgc_mapped_copy_rgba(cap->wgc_mapped, out_buf, out_len);
    }
    if (cap->rgba == NULL) return 0;
    memcpy(out_buf, cap->rgba, total);
    return (uint64_t)total;
}

int32_t rs_cap_save_png(uint64_t handle, const uint8_t *path_utf8, size_t path_len) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL || path_utf8 == NULL || path_len == 0 || cap->w == 0 || cap->h == 0) return 0;
    if (cap->wgc_mapped != NULL) {
        return rs_wgc_mapped_save_png(cap->wgc_mapped, path_utf8, path_len);
    }
    if (cap->rgba != NULL) {
        return rs_png_save_pixels(path_utf8, path_len, cap->rgba, (size_t)cap->w * 4,
                                  (int)cap->w, (int)cap->h, RS_PNG_FMT_RGBA8, NULL);
    }
    return 0;
}

void rs_cap_free(uint64_t handle) {
    RsCaptureBuf *cap = (RsCaptureBuf *)(uintptr_t)handle;
    if (cap == NULL) return;
    if (cap->wgc_mapped != NULL) rs_wgc_mapped_free(cap->wgc_mapped);
    if (cap->rgba != NULL) free(cap->rgba);
    free(cap);
}

int32_t rs_show_post_capture_menu(int32_t width, int32_t height) {
    static const wchar_t *kMenuCls = L"RedshotPopupHostClass";
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = kMenuCls;
    RegisterClassExW(&wc);

    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kMenuCls, L"",
                                WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (host == NULL) return RS_DEST_EDITOR;

    HMENU menu = CreatePopupMenu();
    wchar_t hdr[64];
    swprintf(hdr, 64, L"Redshot (%d x %d)", width, height);
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, hdr);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, RS_DEST_CLIPBOARD,        L"&Copy to Clipboard");
    AppendMenuW(menu, MF_STRING, RS_DEST_EDITOR,           L"Open in &Editor");
    AppendMenuW(menu, MF_STRING, RS_DEST_OCR_CLIPBOARD,    L"Copy &Text (Local OCR)");
    AppendMenuW(menu, MF_STRING, RS_DEST_PIN_TO_SCREEN,    L"&Pin to Screen (Float)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, RS_DEST_QUICKSAVE,        L"&Quick Save (Pictures\\Redshot)");
    AppendMenuW(menu, MF_STRING, RS_DEST_COPY_AND_SAVE,    L"Copy + Quick Save (&B)");
    AppendMenuW(menu, MF_STRING, RS_DEST_SAVE_AS,          L"&Save As...");
    AppendMenuW(menu, MF_STRING, RS_DEST_SAVE_OPEN_FOLDER, L"Save && Open &Folder");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(host);
    BOOL cmd = TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                pt.x, pt.y, host, NULL);
    PostMessageW(host, WM_NULL, 0, 0);
    DestroyMenu(menu);
    DestroyWindow(host);
    return (int32_t)cmd;
}
