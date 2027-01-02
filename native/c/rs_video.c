// rs_video.c — Zero-Leak, High-Fidelity Windows MP4 Region/Screen Recorder
// - Worker-process isolation (`rs_video_set_worker_mode(1)`): spawns short-lived `<self> --video-worker <shm>`
//   so Windows reclaims 100% of MF/DXGI/NVENC handles, RAM, VRAM, and GPU P-state on Stop!
// - Primary capture: DXGI Desktop Duplication (GPU crop + HDR FP16->sRGB + Frame-0 GDI seed).
// - Separate clean_bgra buffer: zero cursor ghosting/trails even on static screens with hardware cursors.
// - Direct NV12 input to Media Foundation H.264 High Profile (native NVENC format, 2.67x less bandwidth,
//   skipping MF CPU CColorConvertDMO + static-frame NV12 reuse when screen & cursor are unchanged!).
// - Race-free HUD lifecycle (`hud_ready_ev` + `WDA_EXCLUDEFROMCAPTURE` border & Stop pill).

#include "rs_native.h"
#include "rs_wgc.h"

#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <mmsystem.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

#ifndef RS_WM_EXT_CMD
#define RS_WM_EXT_CMD (WM_APP + 10)
#endif

extern void rs_os_push_external_cmd(int32_t cmd, int32_t arg);
extern HWND rs_os_get_tray_hwnd(void);

// Local Media Foundation GUIDs (zero mfuuid.lib dependency!)
static const GUID RS_MFMediaType_Video =
    {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID RS_MFVideoFormat_H264 =
    {0x34363248, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID RS_MFVideoFormat_NV12 =
    {0x3231564e, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID RS_MF_MT_MAJOR_TYPE =
    {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
static const GUID RS_MF_MT_SUBTYPE =
    {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
static const GUID RS_MF_MT_AVG_BITRATE =
    {0x20332624, 0xfb0d, 0x4d9e, {0xbd, 0x0d, 0xcb, 0xf6, 0x78, 0x6c, 0x10, 0x2e}};
static const GUID RS_MF_MT_INTERLACE_MODE =
    {0xe2724bb8, 0xe676, 0x4806, {0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd}};
static const GUID RS_MF_MT_FRAME_SIZE =
    {0x1652c33d, 0xd6b2, 0x4012, {0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d}};
static const GUID RS_MF_MT_FRAME_RATE =
    {0xc459a2e8, 0x3d2c, 0x4e44, {0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0}};
static const GUID RS_MF_MT_PIXEL_ASPECT_RATIO =
    {0xc6376a1e, 0x8d0a, 0x4027, {0xbe, 0x45, 0x6d, 0x9a, 0x0a, 0xd3, 0x9b, 0xb6}};
static const GUID RS_MF_MT_MPEG2_PROFILE =
    {0xad76a80b, 0x2d5c, 0x4e0b, {0xb3, 0x75, 0x64, 0xe5, 0x20, 0x13, 0x70, 0x36}};
static const GUID RS_MF_MT_VIDEO_PRIMARIES =
    {0xdbfbe4d7, 0x0740, 0x4ee8, {0x81, 0x92, 0x85, 0x0a, 0xb0, 0xe2, 0x19, 0x35}};
static const GUID RS_MF_MT_YUV_MATRIX =
    {0x3e23d450, 0x2c75, 0x4d25, {0xa0, 0x0e, 0xb9, 0x16, 0x70, 0xd1, 0x23, 0x27}};
static const GUID RS_MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS =
    {0xa634a91c, 0x822b, 0x41b9, {0xa4, 0x94, 0x4d, 0xe4, 0x64, 0x36, 0x12, 0xb0}};
static const GUID RS_MF_SINK_WRITER_DISABLE_THROTTLING =
    {0x08b845d8, 0x2b74, 0x4afe, {0x9d, 0x53, 0xbe, 0x16, 0xd2, 0xd5, 0xae, 0x4f}};

static const IID RS_IID_IDXGIFactory2 =
    {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static const IID RS_IID_IDXGIOutput6 =
    {0x068346e8, 0xaaec, 0x4b84, {0xad, 0xd7, 0x13, 0x7f, 0x51, 0x3f, 0x77, 0xa1}};
static const IID RS_IID_ID3D11Texture2D =
    {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

typedef HRESULT (WINAPI *PFN_MFStartup)(ULONG, DWORD);
typedef HRESULT (WINAPI *PFN_MFShutdown)(void);
typedef HRESULT (WINAPI *PFN_MFCreateAttributes)(IMFAttributes **, UINT32);
typedef HRESULT (WINAPI *PFN_MFCreateMediaType)(IMFMediaType **);
typedef HRESULT (WINAPI *PFN_MFCreateMemoryBuffer)(DWORD, IMFMediaBuffer **);
typedef HRESULT (WINAPI *PFN_MFCreateSample)(IMFSample **);
typedef HRESULT (WINAPI *PFN_MFCreateSinkWriterFromURL)(LPCWSTR, IMFByteStream *, IMFAttributes *, IMFSinkWriter **);

// Shared memory layout between parent tray process and isolated `--video-worker` process
typedef struct {
    uint64_t      target_hwnd;
    int32_t       rx, ry, rw, rh;
    uint32_t      fps;
    int32_t       include_cursor;
    int32_t       show_hud;
    uint64_t      parent_tray_hwnd;
    wchar_t       out_path[2048];
    wchar_t       init_ev_name[128];
    wchar_t       stop_ev_name[128];

    volatile LONG init_ok;
    volatile LONG init_err;
    volatile LONG cap_method;
    volatile LONG running;
    volatile LONG frames_written;
    volatile LONG elapsed_ms;
    volatile LONG final_duration_ms;
    volatile LONG stop_by_hud;
} RecShm;

// Parent-side handle to an active isolated worker process
typedef struct {
    HANDLE        h_proc;
    HANDLE        h_shm;
    HANDLE        h_init_ev;
    HANDLE        h_stop_ev;
    RecShm       *shm;
} WorkerParent;

// In-process recording state (also used inside the isolated worker process!)
typedef struct {
    uint64_t      target_hwnd;
    int32_t       rx, ry, rw, rh;
    uint32_t      enc_w, enc_h;
    uint32_t      fps;
    int32_t       include_cursor;
    int32_t       show_hud;
    wchar_t       out_path[2048];
    RecShm       *ext_shm;       // Non-NULL when running inside `--video-worker`
    HANDLE        ext_stop_ev;   // Non-NULL when running inside `--video-worker`

    volatile LONG running;
    volatile LONG stop_req;
    volatile LONG init_done;
    volatile LONG init_ok;
    volatile LONG init_err;
    volatile LONG cap_method;
    HANDLE        init_ev;
    HANDLE        hud_ready_ev;
    HANDLE        rec_thread;
    HANDLE        hud_thread;
    HWND          hud_hwnd;
    HWND          border_hwnd;

    uint64_t      qpc_freq;
    uint64_t      qpc_start;
    volatile LONG frames_written;
    volatile LONG final_duration_ms;
} RecState;

static volatile LONG g_worker_mode = 0;
static volatile LONG g_show_hud    = 1;
static volatile LONG g_worker_seq  = 0;
static WorkerParent  g_wp;
static RecState      g_rec;

// Keep MF DLLs loaded in-process once (prevents MFStartup/FreeLibrary thrash leaks when in-process)
static HMODULE g_h_mfplat = NULL;
static HMODULE g_h_mfrw   = NULL;
static LONG    g_mf_started = 0;

static uint64_t qpc_now(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
}

static UINT64 pack_u32_pair(UINT32 hi, UINT32 lo) {
    return ((UINT64)hi << 32) | (UINT64)lo;
}

static float rec_fp16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t f;
    if (exp == 0) {
        if (mant == 0) f = sign;
        else {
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

static uint8_t rec_hdr_to_srgb(float c) {
    if (!(c > 0.0f)) return 0;
    float v = c / 3.0f;
    if (v > 0.85f) {
        float ex = v - 0.85f;
        v = 0.85f + (0.15f * ex) / (0.15f + ex);
    }
    if (v > 1.0f) v = 1.0f;
    float s = (v <= 0.0031308f) ? (12.92f * v) : (1.055f * powf(v, 1.0f / 2.4f) - 0.055f);
    int iv = (int)(s * 255.0f + 0.5f);
    return (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
}

// Fast top-down BGRA32 -> NV12 (BT.709 limited range, 2x2 block chroma averaging).
// Feeds NVENC's native NV12 surface directly (skips MF CPU CColorConvertDMO & cuts buffer size by 62.5%!).
static void bgra_topdown_to_nv12(const uint8_t * __restrict bgra, uint32_t w, uint32_t h, uint8_t * __restrict nv12) {
    const size_t stride = (size_t)w * 4;
    uint8_t * __restrict y_plane  = nv12;
    uint8_t * __restrict uv_plane = nv12 + (size_t)w * (size_t)h;

    for (uint32_t y = 0; y < h; y += 2) {
        const uint8_t * __restrict s0 = bgra + (size_t)y * stride;
        const uint8_t * __restrict s1 = s0 + stride;
        uint8_t * __restrict dy0 = y_plane + (size_t)y * (size_t)w;
        uint8_t * __restrict dy1 = dy0 + (size_t)w;
        uint8_t * __restrict duv = uv_plane + (size_t)(y >> 1) * (size_t)w;

        for (uint32_t x = 0; x < w; x += 2) {
            const uint8_t *p00 = s0 + (size_t)x * 4;
            const uint8_t *p01 = p00 + 4;
            const uint8_t *p10 = s1 + (size_t)x * 4;
            const uint8_t *p11 = p10 + 4;

            int b00 = p00[0], g00 = p00[1], r00 = p00[2];
            int b01 = p01[0], g01 = p01[1], r01 = p01[2];
            int b10 = p10[0], g10 = p10[1], r10 = p10[2];
            int b11 = p11[0], g11 = p11[1], r11 = p11[2];

            // BT.709 limited-range Y = ((47*R + 157*G + 16*B + 128) >> 8) + 16
            dy0[x]     = (uint8_t)(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16);
            dy0[x + 1] = (uint8_t)(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16);
            dy1[x]     = (uint8_t)(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16);
            dy1[x + 1] = (uint8_t)(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16);

            // 2x2 averaged RGB for chroma U/V
            int r = (r00 + r01 + r10 + r11 + 2) >> 2;
            int g = (g00 + g01 + g10 + g11 + 2) >> 2;
            int b = (b00 + b01 + b10 + b11 + 2) >> 2;
            // BT.709 limited-range U/V
            int u = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
            int v = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
            if (u < 16) u = 16; else if (u > 240) u = 240;
            if (v < 16) v = 16; else if (v > 240) v = 240;
            duv[x]     = (uint8_t)u;
            duv[x + 1] = (uint8_t)v;
        }
    }
}

static int rec_get_cursor_state(int vx, int vy, int w, int h, int *out_x, int *out_y, HCURSOR *out_hcur) {
    CURSORINFO ci;
    ZeroMemory(&ci, sizeof(ci));
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || ci.hCursor == NULL) {
        return 0;
    }
    int rx = ci.ptScreenPos.x - vx;
    int ry = ci.ptScreenPos.y - vy;
    // Only consider cursor inside (or within 64px margin of) captured region
    if (rx < -64 || ry < -64 || rx > w + 64 || ry > h + 64) {
        return 0;
    }
    *out_x = rx;
    *out_y = ry;
    *out_hcur = ci.hCursor;
    return 1;
}

static void rec_draw_cursor_at(HDC mem, int rx, int ry, HCURSOR hcur) {
    if (!hcur) return;
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    int hx = 0, hy = 0;
    if (GetIconInfo(hcur, &ii)) {
        hx = (int)ii.xHotspot;
        hy = (int)ii.yHotspot;
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
    }
    DrawIconEx(mem, rx - hx, ry - hy, hcur, 0, 0, 0, NULL, DI_NORMAL | DI_COMPAT);
}

// ============================================================================
// Optional DXGI Desktop Duplication Context (single-monitor zero-GDI fast path)
// ============================================================================
typedef struct {
    HMODULE                 h_dxgi;
    HMODULE                 h_d3d;
    ID3D11Device           *dev;
    ID3D11DeviceContext    *ctx;
    IDXGIOutputDuplication *dup;
    ID3D11Texture2D        *stg;
    DXGI_FORMAT             stg_fmt;
    int                     crop_x;
    int                     crop_y;
    int                     active;
    int                     has_frame;
} DxgiCap;

static void dxgi_cap_close(DxgiCap *d) {
    if (!d) return;
    if (d->stg) { d->stg->lpVtbl->Release(d->stg); d->stg = NULL; }
    if (d->dup) { d->dup->lpVtbl->Release(d->dup); d->dup = NULL; }
    if (d->ctx) { d->ctx->lpVtbl->Release(d->ctx); d->ctx = NULL; }
    if (d->dev) { d->dev->lpVtbl->Release(d->dev); d->dev = NULL; }
    if (d->h_dxgi) { FreeLibrary(d->h_dxgi); d->h_dxgi = NULL; }
    if (d->h_d3d)  { FreeLibrary(d->h_d3d);  d->h_d3d = NULL; }
    d->active = 0;
}

static int dxgi_cap_init(DxgiCap *d, int rx, int ry, uint32_t rw, uint32_t rh) {
    ZeroMemory(d, sizeof(*d));
    d->h_dxgi = LoadLibraryW(L"dxgi.dll");
    d->h_d3d  = LoadLibraryW(L"d3d11.dll");
    if (!d->h_dxgi || !d->h_d3d) { dxgi_cap_close(d); return 0; }

    typedef HRESULT (WINAPI *CreateDXGIFactory1Fn)(REFIID, void **);
    typedef HRESULT (WINAPI *D3D11CreateDeviceFn)(
        IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
        const D3D_FEATURE_LEVEL *, UINT, UINT,
        ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

    CreateDXGIFactory1Fn fn_fac = (CreateDXGIFactory1Fn)GetProcAddress(d->h_dxgi, "CreateDXGIFactory1");
    D3D11CreateDeviceFn  fn_dev = (D3D11CreateDeviceFn)GetProcAddress(d->h_d3d, "D3D11CreateDevice");
    if (!fn_fac || !fn_dev) { dxgi_cap_close(d); return 0; }

    IDXGIFactory2 *fac = NULL;
    if (FAILED(fn_fac(&RS_IID_IDXGIFactory2, (void **)&fac)) || !fac) { dxgi_cap_close(d); return 0; }

    for (UINT ai = 0; !d->active; ai++) {
        IDXGIAdapter1 *ad = NULL;
        if (fac->lpVtbl->EnumAdapters1(fac, ai, &ad) != S_OK || !ad) break;

        for (UINT oi = 0; !d->active; oi++) {
            IDXGIOutput *out = NULL;
            if (ad->lpVtbl->EnumOutputs(ad, oi, &out) != S_OK || !out) break;
            IDXGIOutput6 *out6 = NULL;
            if (SUCCEEDED(out->lpVtbl->QueryInterface(out, &RS_IID_IDXGIOutput6, (void **)&out6)) && out6) {
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(out6->lpVtbl->GetDesc1(out6, &d1))) {
                    if (rx >= d1.DesktopCoordinates.left && ry >= d1.DesktopCoordinates.top &&
                        rx + (int)rw <= d1.DesktopCoordinates.right && ry + (int)rh <= d1.DesktopCoordinates.bottom) {
                        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
                        if (SUCCEEDED(fn_dev((IDXGIAdapter *)ad, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                                             &fl, 1, D3D11_SDK_VERSION, &d->dev, NULL, &d->ctx)) &&
                            d->dev && d->ctx) {
                            int is_hdr = (d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                                          d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
                            DXGI_FORMAT fmts[2];
                            UINT n_fmts = 0;
                            if (is_hdr) {
                                fmts[n_fmts++] = DXGI_FORMAT_R16G16B16A16_FLOAT;
                                fmts[n_fmts++] = DXGI_FORMAT_B8G8R8A8_UNORM;
                            } else {
                                fmts[n_fmts++] = DXGI_FORMAT_B8G8R8A8_UNORM;
                            }
                            if (SUCCEEDED(out6->lpVtbl->DuplicateOutput1(out6, (IUnknown *)d->dev, 0, n_fmts, fmts, &d->dup)) && d->dup) {
                                d->crop_x = rx - d1.DesktopCoordinates.left;
                                d->crop_y = ry - d1.DesktopCoordinates.top;
                                d->active = 1;
                            }
                        }
                    }
                }
                out6->lpVtbl->Release(out6);
            }
            out->lpVtbl->Release(out);
        }
        ad->lpVtbl->Release(ad);
    }

    fac->lpVtbl->Release(fac);
    if (!d->active) { dxgi_cap_close(d); return 0; }
    return 1;
}

// Captures the cropped rect into a TOP-DOWN 32bpp BGRA buffer (dst_topdown).
// Returns: 1 = new frame copied, 0 = unchanged (reuse prior frame), -1 = lost/fallback to GDI.
static int dxgi_cap_grab_topdown(DxgiCap *d, uint8_t *dst_topdown, uint32_t enc_w, uint32_t enc_h) {
    if (!d || !d->active || !d->dup) return -1;
    IDXGIResource *res = NULL;
    DXGI_OUTDUPL_FRAME_INFO fi;
    UINT timeout = d->has_frame ? 4u : 40u;
    HRESULT hr = d->dup->lpVtbl->AcquireNextFrame(d->dup, timeout, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return d->has_frame ? 0 : 2; // 2 = static Frame-0 (caller seeds once via BitBlt & keeps DXGI!)
    }
    if (FAILED(hr) || !res) {
        dxgi_cap_close(d);
        return -1;
    }

    // Pointer-only update (LastPresentTime == 0) when we already have a frame: no desktop pixels changed!
    if (d->has_frame && fi.LastPresentTime.QuadPart == 0) {
        res->lpVtbl->Release(res);
        d->dup->lpVtbl->ReleaseFrame(d->dup);
        return 0;
    }

    int ok = -1;
    ID3D11Texture2D *tex = NULL;
    if (SUCCEEDED(res->lpVtbl->QueryInterface(res, &RS_IID_ID3D11Texture2D, (void **)&tex)) && tex) {
        D3D11_TEXTURE2D_DESC td;
        tex->lpVtbl->GetDesc(tex, &td);

        if (d->stg == NULL || d->stg_fmt != td.Format) {
            if (d->stg) { d->stg->lpVtbl->Release(d->stg); d->stg = NULL; }
            D3D11_TEXTURE2D_DESC sd;
            ZeroMemory(&sd, sizeof(sd));
            sd.Width = enc_w;
            sd.Height = enc_h;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            sd.Format = td.Format;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (SUCCEEDED(d->dev->lpVtbl->CreateTexture2D(d->dev, &sd, NULL, &d->stg)) && d->stg) {
                d->stg_fmt = td.Format;
            }
        }

        if (d->stg != NULL) {
            D3D11_BOX box;
            box.left = (UINT)d->crop_x;
            box.top = (UINT)d->crop_y;
            box.front = 0;
            box.right = (UINT)(d->crop_x + (int)enc_w);
            box.bottom = (UINT)(d->crop_y + (int)enc_h);
            box.back = 1;
            d->ctx->lpVtbl->CopySubresourceRegion(d->ctx, (ID3D11Resource *)d->stg, 0, 0, 0, 0, (ID3D11Resource *)tex, 0, &box);

            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(d->ctx->lpVtbl->Map(d->ctx, (ID3D11Resource *)d->stg, 0, D3D11_MAP_READ, 0, &map))) {
                size_t dst_stride = (size_t)enc_w * 4;
                if (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                    if ((size_t)map.RowPitch == dst_stride) {
                        memcpy(dst_topdown, map.pData, dst_stride * (size_t)enc_h);
                    } else {
                        for (uint32_t y = 0; y < enc_h; y++) {
                            const uint8_t *sr = (const uint8_t *)map.pData + (size_t)y * (size_t)map.RowPitch;
                            uint8_t *dr = dst_topdown + (size_t)y * dst_stride;
                            memcpy(dr, sr, dst_stride);
                        }
                    }
                    ok = 1;
                    d->has_frame = 1;
                } else if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    for (uint32_t y = 0; y < enc_h; y++) {
                        const uint8_t *sr = (const uint8_t *)map.pData + (size_t)y * (size_t)map.RowPitch;
                        uint8_t *dr = dst_topdown + (size_t)y * dst_stride;
                        for (uint32_t x = 0; x < enc_w; x++) {
                            const uint16_t *hp = (const uint16_t *)(sr + (size_t)x * 8);
                            dr[x * 4 + 2] = rec_hdr_to_srgb(rec_fp16_to_f32(hp[0]));
                            dr[x * 4 + 1] = rec_hdr_to_srgb(rec_fp16_to_f32(hp[1]));
                            dr[x * 4 + 0] = rec_hdr_to_srgb(rec_fp16_to_f32(hp[2]));
                            dr[x * 4 + 3] = 255;
                        }
                    }
                    ok = 1;
                    d->has_frame = 1;
                }
                d->ctx->lpVtbl->Unmap(d->ctx, (ID3D11Resource *)d->stg, 0);
            }
        }
        tex->lpVtbl->Release(tex);
    }

    res->lpVtbl->Release(res);
    d->dup->lpVtbl->ReleaseFrame(d->dup);
    return ok;
}

// ============================================================================
// Non-Intrusive Recording Border + Floating Stop Pill HUD (WDA_EXCLUDEFROMCAPTURE)
// ============================================================================
#define HUD_TIMER_ID 1
#define HUD_KEY_COL  RGB(1, 2, 3)

static uint32_t local_rec_elapsed_ms(void) {
    if (!InterlockedCompareExchange(&g_rec.running, 0, 0) || g_rec.qpc_freq == 0) return 0;
    uint64_t now = qpc_now();
    if (now < g_rec.qpc_start) return 0;
    return (uint32_t)(((double)(now - g_rec.qpc_start) * 1000.0) / (double)g_rec.qpc_freq);
}

static LRESULT CALLBACK border_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT cr;
        GetClientRect(hwnd, &cr);
        HBRUSH kb = CreateSolidBrush(HUD_KEY_COL);
        FillRect(dc, &cr, kb);
        DeleteObject(kb);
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
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK hud_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == HUD_TIMER_ID) {
            if (InterlockedCompareExchange(&g_rec.stop_req, 0, 0) != 0) {
                DestroyWindow(hwnd);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(lp);
        RECT cr;
        GetClientRect(hwnd, &cr);
        if (x >= cr.right - 66) {
            if (g_rec.ext_shm != NULL) {
                InterlockedExchange(&g_rec.ext_shm->stop_by_hud, 1);
                InterlockedExchange(&g_rec.stop_req, 1);
                if (g_rec.ext_stop_ev) SetEvent(g_rec.ext_stop_ev);
                if (g_rec.ext_shm->parent_tray_hwnd != 0) {
                    PostMessageW((HWND)(uintptr_t)g_rec.ext_shm->parent_tray_hwnd,
                                 RS_WM_EXT_CMD, (WPARAM)RS_CMD_TOGGLE_RECORD, 0);
                }
            } else {
                rs_os_push_external_cmd(RS_CMD_TOGGLE_RECORD, 0);
            }
        }
        return 0;
    }
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        RECT cr;
        GetClientRect(hwnd, &cr);
        if (pt.x >= cr.right - 66) return HTCLIENT;
        return HTCAPTION;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT cr;
        GetClientRect(hwnd, &cr);
        HBRUSH bg = CreateSolidBrush(RGB(16, 16, 24));
        FillRect(dc, &cr, bg);
        DeleteObject(bg);

        HPEN bp = CreatePen(PS_SOLID, 1, RGB(245, 22, 58));
        HGDIOBJ op = SelectObject(dc, bp);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 0, 0, cr.right, cr.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(bp);

        uint32_t ms = local_rec_elapsed_ms();
        uint32_t secs = ms / 1000u;
        int blink = ((ms / 500u) % 2u) == 0u;
        HBRUSH dot = CreateSolidBrush(blink ? RGB(245, 22, 58) : RGB(120, 18, 36));
        HGDIOBJ od = SelectObject(dc, dot);
        HPEN np = (HPEN)GetStockObject(NULL_PEN);
        HGDIOBJ onp = SelectObject(dc, np);
        Ellipse(dc, 10, 10, 22, 22);
        SelectObject(dc, onp);
        SelectObject(dc, od);
        DeleteObject(dot);

        HFONT fnt = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ of = SelectObject(dc, fnt);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(248, 248, 252));
        wchar_t tbuf[64];
        swprintf(tbuf, 64, L"REC %02u:%02u", secs / 60u, secs % 60u);
        TextOutW(dc, 28, 8, tbuf, (int)wcslen(tbuf));

        RECT sr = { cr.right - 62, 5, cr.right - 6, cr.bottom - 5 };
        HBRUSH sb = CreateSolidBrush(RGB(245, 22, 58));
        FillRect(dc, &sr, sb);
        DeleteObject(sb);
        DrawTextW(dc, L"Stop", -1, &sr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(dc, of);
        DeleteObject(fnt);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, HUD_TIMER_ID);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI hud_thread_proc(LPVOID arg) {
    (void)arg;
    HINSTANCE inst = GetModuleHandleW(NULL);

    WNDCLASSEXW wcb;
    ZeroMemory(&wcb, sizeof(wcb));
    wcb.cbSize = sizeof(wcb);
    wcb.lpfnWndProc = border_wnd_proc;
    wcb.hInstance = inst;
    wcb.lpszClassName = L"RedshotRecBorderClass";
    RegisterClassExW(&wcb);

    WNDCLASSEXW wch;
    ZeroMemory(&wch, sizeof(wch));
    wch.cbSize = sizeof(wch);
    wch.lpfnWndProc = hud_wnd_proc;
    wch.hInstance = inst;
    wch.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW((ULONG_PTR)IDC_HAND));
    wch.lpszClassName = L"RedshotRecHudClass";
    RegisterClassExW(&wch);

    HWND bwin = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
        L"RedshotRecBorderClass", L"", WS_POPUP,
        g_rec.rx - 2, g_rec.ry - 2, (int)g_rec.enc_w + 4, (int)g_rec.enc_h + 4,
        NULL, NULL, inst, NULL
    );
    if (bwin) {
        SetLayeredWindowAttributes(bwin, HUD_KEY_COL, 0, LWA_COLORKEY);
        SetWindowDisplayAffinity(bwin, WDA_EXCLUDEFROMCAPTURE);
        ShowWindow(bwin, SW_SHOWNOACTIVATE);
    }
    g_rec.border_hwnd = bwin;

    int hud_w = 176, hud_h = 32;
    int hx = g_rec.rx;
    int hy = g_rec.ry - hud_h - 6;
    if (hy < 4) hy = g_rec.ry + (int)g_rec.enc_h + 6;
    int vs_b = GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (hy + hud_h > vs_b - 4) hy = g_rec.ry + 6;

    HWND hwin = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"RedshotRecHudClass", L"Redshot Recording", WS_POPUP,
        hx, hy, hud_w, hud_h,
        NULL, NULL, inst, NULL
    );
    if (hwin) {
        SetWindowDisplayAffinity(hwin, WDA_EXCLUDEFROMCAPTURE);
        SetTimer(hwin, HUD_TIMER_ID, 250, NULL);
        ShowWindow(hwin, SW_SHOWNOACTIVATE);
    }
    g_rec.hud_hwnd = hwin;
    if (g_rec.hud_ready_ev) SetEvent(g_rec.hud_ready_ev);

    // Check stop_req immediately in case stop arrived during window creation
    if (InterlockedCompareExchange(&g_rec.stop_req, 0, 0) == 0 && hwin) {
        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (hwin && IsWindow(hwin)) DestroyWindow(hwin);
    if (bwin && IsWindow(bwin)) DestroyWindow(bwin);
    g_rec.border_hwnd = NULL;
    g_rec.hud_hwnd = NULL;
    return 0;
}

// ============================================================================
// Media Foundation H.264 (Native NV12 Input) Recording Thread
// ============================================================================
static DWORD WINAPI record_thread_proc(LPVOID arg) {
    (void)arg;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int did_co = SUCCEEDED(hr_co);

    if (!g_h_mfplat) g_h_mfplat = LoadLibraryW(L"mfplat.dll");
    if (!g_h_mfrw)   g_h_mfrw   = LoadLibraryW(L"mfreadwrite.dll");
    if (!g_h_mfplat || !g_h_mfrw) goto fail_init;

    PFN_MFStartup                 fn_startup    = (PFN_MFStartup)GetProcAddress(g_h_mfplat, "MFStartup");
    PFN_MFCreateAttributes        fn_attrs      = (PFN_MFCreateAttributes)GetProcAddress(g_h_mfplat, "MFCreateAttributes");
    PFN_MFCreateMediaType         fn_mtype      = (PFN_MFCreateMediaType)GetProcAddress(g_h_mfplat, "MFCreateMediaType");
    PFN_MFCreateMemoryBuffer      fn_membuf     = (PFN_MFCreateMemoryBuffer)GetProcAddress(g_h_mfplat, "MFCreateMemoryBuffer");
    PFN_MFCreateSample            fn_sample     = (PFN_MFCreateSample)GetProcAddress(g_h_mfplat, "MFCreateSample");
    PFN_MFCreateSinkWriterFromURL fn_sinkwriter = (PFN_MFCreateSinkWriterFromURL)GetProcAddress(g_h_mfrw, "MFCreateSinkWriterFromURL");

    if (!fn_startup || !fn_attrs || !fn_mtype || !fn_membuf || !fn_sample || !fn_sinkwriter) {
        goto fail_init;
    }

    if (InterlockedCompareExchange(&g_mf_started, 1, 0) == 0) {
        if (FAILED(fn_startup(MF_VERSION, MFSTARTUP_NOSOCKET))) {
            InterlockedExchange(&g_mf_started, 0);
            goto fail_init;
        }
    }

    IMFAttributes *attrs = NULL;
    IMFSinkWriter *writer = NULL;
    IMFMediaType  *out_mt = NULL;
    IMFMediaType  *in_mt  = NULL;
    DWORD stream_idx = 0;

    if (SUCCEEDED(fn_attrs(&attrs, 2)) && attrs) {
        attrs->lpVtbl->SetUINT32(attrs, &RS_MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1);
        attrs->lpVtbl->SetUINT32(attrs, &RS_MF_SINK_WRITER_DISABLE_THROTTLING, 1);
    }

    HRESULT hr = fn_sinkwriter(g_rec.out_path, NULL, attrs, &writer);
    if (attrs) { attrs->lpVtbl->Release(attrs); attrs = NULL; }
    if (FAILED(hr) || !writer) goto fail_init;

    uint64_t bps64 = (uint64_t)g_rec.enc_w * (uint64_t)g_rec.enc_h * (uint64_t)g_rec.fps / 5ULL;
    if (bps64 < 4000000ULL) bps64 = 4000000ULL;
    if (bps64 > 24000000ULL) bps64 = 24000000ULL;

    hr = fn_mtype(&out_mt);
    if (SUCCEEDED(hr) && out_mt) {
        out_mt->lpVtbl->SetGUID(out_mt, &RS_MF_MT_MAJOR_TYPE, &RS_MFMediaType_Video);
        out_mt->lpVtbl->SetGUID(out_mt, &RS_MF_MT_SUBTYPE, &RS_MFVideoFormat_H264);
        out_mt->lpVtbl->SetUINT32(out_mt, &RS_MF_MT_AVG_BITRATE, (UINT32)bps64);
        out_mt->lpVtbl->SetUINT32(out_mt, &RS_MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        out_mt->lpVtbl->SetUINT32(out_mt, &RS_MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        out_mt->lpVtbl->SetUINT32(out_mt, &RS_MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        out_mt->lpVtbl->SetUINT32(out_mt, &RS_MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        out_mt->lpVtbl->SetUINT64(out_mt, &RS_MF_MT_FRAME_SIZE, pack_u32_pair(g_rec.enc_w, g_rec.enc_h));
        out_mt->lpVtbl->SetUINT64(out_mt, &RS_MF_MT_FRAME_RATE, pack_u32_pair(g_rec.fps, 1));
        out_mt->lpVtbl->SetUINT64(out_mt, &RS_MF_MT_PIXEL_ASPECT_RATIO, pack_u32_pair(1, 1));
        hr = writer->lpVtbl->AddStream(writer, out_mt, &stream_idx);
        out_mt->lpVtbl->Release(out_mt);
        out_mt = NULL;
    }
    if (FAILED(hr)) { writer->lpVtbl->Release(writer); goto fail_init; }

    // Native NV12 top-down input stream — bypasses slow CPU CColorConvertDMO and feeds NVENC directly!
    hr = fn_mtype(&in_mt);
    if (SUCCEEDED(hr) && in_mt) {
        in_mt->lpVtbl->SetGUID(in_mt, &RS_MF_MT_MAJOR_TYPE, &RS_MFMediaType_Video);
        in_mt->lpVtbl->SetGUID(in_mt, &RS_MF_MT_SUBTYPE, &RS_MFVideoFormat_NV12);
        in_mt->lpVtbl->SetUINT32(in_mt, &RS_MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        in_mt->lpVtbl->SetUINT32(in_mt, &RS_MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        in_mt->lpVtbl->SetUINT32(in_mt, &RS_MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        in_mt->lpVtbl->SetUINT64(in_mt, &RS_MF_MT_FRAME_SIZE, pack_u32_pair(g_rec.enc_w, g_rec.enc_h));
        in_mt->lpVtbl->SetUINT64(in_mt, &RS_MF_MT_FRAME_RATE, pack_u32_pair(g_rec.fps, 1));
        in_mt->lpVtbl->SetUINT64(in_mt, &RS_MF_MT_PIXEL_ASPECT_RATIO, pack_u32_pair(1, 1));
        hr = writer->lpVtbl->SetInputMediaType(writer, stream_idx, in_mt, NULL);
        in_mt->lpVtbl->Release(in_mt);
        in_mt = NULL;
    }
    if (FAILED(hr)) { writer->lpVtbl->Release(writer); goto fail_init; }

    hr = writer->lpVtbl->BeginWriting(writer);
    if (FAILED(hr)) { writer->lpVtbl->Release(writer); goto fail_init; }

    // Top-down 32bpp DIBSection (negative biHeight -> matches DXGI top-down & NV12!)
    HDC scr_dc = GetDC(NULL);
    HDC mem_dc = CreateCompatibleDC(scr_dc);
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)g_rec.enc_w;
    bmi.bmiHeader.biHeight = -(LONG)g_rec.enc_h; // Top-down!
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    uint8_t *dib_bits = NULL;
    HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, (void **)&dib_bits, NULL, 0);

    const size_t bgra_bytes = (size_t)g_rec.enc_w * (size_t)g_rec.enc_h * 4;
    const DWORD  nv12_bytes = (DWORD)((size_t)g_rec.enc_w * (size_t)g_rec.enc_h * 3 / 2);
    uint8_t *clean_bgra = (uint8_t *)malloc(bgra_bytes);
    uint8_t *nv12_cache = (uint8_t *)malloc(nv12_bytes);

    if (!scr_dc || !mem_dc || !dib || !dib_bits || !clean_bgra || !nv12_cache) {
        free(clean_bgra);
        free(nv12_cache);
        if (dib) DeleteObject(dib);
        if (mem_dc) DeleteDC(mem_dc);
        if (scr_dc) ReleaseDC(NULL, scr_dc);
        writer->lpVtbl->Release(writer);
        goto fail_init;
    }
    HGDIOBJ old_bmp = SelectObject(mem_dc, dib);

    RsWgcSession *wgc_sess = NULL;
    RsPrintWinCtx pw_ctx;
    rs_printwin_ctx_init(&pw_ctx);
    DxgiCap dxgi;
    ZeroMemory(&dxgi, sizeof(dxgi));

    int active_method = RS_CAP_METHOD_SCREEN;
    int has_frame0 = 0;
    int use_dxgi = 0;
    HWND target_hwnd = (HWND)(uintptr_t)g_rec.target_hwnd;

    // Clamped screen sub-rect (only used if active_method == RS_CAP_METHOD_SCREEN)
    int scr_rx = g_rec.rx, scr_ry = g_rec.ry;
    int scr_dst_ox = 0, scr_dst_oy = 0;
    int scr_copy_w = (int)g_rec.enc_w, scr_copy_h = (int)g_rec.enc_h;

    if (target_hwnd != NULL) {
        if (!IsWindow(target_hwnd) || IsIconic(target_hwnd)) {
            InterlockedExchange(&g_rec.init_err, RS_WIN_ERR_MINIMIZED);
            if (g_rec.ext_shm) InterlockedExchange(&g_rec.ext_shm->init_err, RS_WIN_ERR_MINIMIZED);
            free(clean_bgra);
            free(nv12_cache);
            SelectObject(mem_dc, old_bmp);
            DeleteObject(dib);
            DeleteDC(mem_dc);
            ReleaseDC(NULL, scr_dc);
            writer->lpVtbl->Release(writer);
            goto fail_init;
        }

        // 1. Primary: Windows.Graphics.Capture (CreateForWindow, borderless if allowed, HDR-aware)
        // Prefer Hardware GPU for 60 fps streaming (2.5ms/frame readback vs 9.5ms on WARP)
        int ww = 0, wh = 0, whdr = 0;
        if (rs_wgc_session_open(&wgc_sess, target_hwnd, g_rec.include_cursor, 2, 0, &ww, &wh, &whdr) && wgc_sess) {
            if (rs_wgc_session_grab_bgra(wgc_sess, clean_bgra, (int)g_rec.enc_w, (int)g_rec.enc_h, 500) == 1) {
                active_method = RS_CAP_METHOD_WGC;
                has_frame0 = 1;
            } else {
                rs_wgc_session_close(wgc_sess);
                wgc_sess = NULL;
            }
        }

        // 2. Fallback: PrintWindow with PW_RENDERFULLCONTENT
        if (!has_frame0) {
            if (rs_printwin_ctx_grab_bgra(&pw_ctx, target_hwnd, clean_bgra, (int)g_rec.enc_w, (int)g_rec.enc_h)) {
                active_method = RS_CAP_METHOD_PRINTWINDOW;
                has_frame0 = 1;
            }
        }

        // 3. Final fallback: Screen-rect copy (clamped to virtual desktop)
        if (!has_frame0) {
            active_method = RS_CAP_METHOD_SCREEN;
            int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int vr = vx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int vb = vy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
            int x0 = g_rec.rx < vx ? vx : g_rec.rx;
            int y0 = g_rec.ry < vy ? vy : g_rec.ry;
            int x1 = (g_rec.rx + (int)g_rec.enc_w) > vr ? vr : (g_rec.rx + (int)g_rec.enc_w);
            int y1 = (g_rec.ry + (int)g_rec.enc_h) > vb ? vb : (g_rec.ry + (int)g_rec.enc_h);
            scr_rx = x0; scr_ry = y0;
            scr_dst_ox = x0 - g_rec.rx;
            scr_dst_oy = y0 - g_rec.ry;
            scr_copy_w = x1 - x0;
            scr_copy_h = y1 - y0;
            if (scr_copy_w < 16 || scr_copy_h < 16) {
                rs_printwin_ctx_close(&pw_ctx);
                free(clean_bgra);
                free(nv12_cache);
                SelectObject(mem_dc, old_bmp);
                DeleteObject(dib);
                DeleteDC(mem_dc);
                ReleaseDC(NULL, scr_dc);
                writer->lpVtbl->Release(writer);
                goto fail_init;
            }
            if (scr_dst_ox == 0 && scr_dst_oy == 0 &&
                scr_copy_w == (int)g_rec.enc_w && scr_copy_h == (int)g_rec.enc_h) {
                use_dxgi = dxgi_cap_init(&dxgi, scr_rx, scr_ry, g_rec.enc_w, g_rec.enc_h);
            }
        }
    } else {
        active_method = RS_CAP_METHOD_SCREEN;
        use_dxgi = dxgi_cap_init(&dxgi, g_rec.rx, g_rec.ry, g_rec.enc_w, g_rec.enc_h);
    }

    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    g_rec.qpc_freq = (uint64_t)fq.QuadPart;
    g_rec.qpc_start = qpc_now();
    InterlockedExchange(&g_rec.cap_method, active_method);
    InterlockedExchange(&g_rec.frames_written, 0);
    InterlockedExchange(&g_rec.running, 1);
    InterlockedExchange(&g_rec.init_ok, 1);
    InterlockedExchange(&g_rec.init_done, 1);
    if (g_rec.ext_shm) {
        InterlockedExchange(&g_rec.ext_shm->cap_method, active_method);
        InterlockedExchange(&g_rec.ext_shm->running, 1);
        InterlockedExchange(&g_rec.ext_shm->init_ok, 1);
    }
    if (g_rec.init_ev) SetEvent(g_rec.init_ev);

    timeBeginPeriod(1);
    const LONGLONG frame_dur_100ns = 10000000LL / (LONGLONG)g_rec.fps;
    const double   frame_ms = 1000.0 / (double)g_rec.fps;
    uint64_t frame_idx = 0;
    LONGLONG prev_rt = -1;
    int nv12_valid = 0;
    int last_cur_vis = -1, last_cur_x = -99999, last_cur_y = -99999;
    HCURSOR last_hcur = NULL;

    while (!InterlockedCompareExchange(&g_rec.stop_req, 0, 0)) {
        if (g_rec.ext_stop_ev && WaitForSingleObject(g_rec.ext_stop_ev, 0) == WAIT_OBJECT_0) {
            InterlockedExchange(&g_rec.stop_req, 1);
            break;
        }

        uint64_t now = qpc_now();
        double elapsed_ms = (double)(now - g_rec.qpc_start) * 1000.0 / (double)g_rec.qpc_freq;
        if (g_rec.ext_shm) {
            InterlockedExchange(&g_rec.ext_shm->elapsed_ms, (LONG)elapsed_ms);
        }

        double target_ms = (double)frame_idx * frame_ms;
        if (elapsed_ms + 0.15 < target_ms) {
            double rem = target_ms - elapsed_ms;
            if (rem > 2.5) {
                DWORD wait_ms = (DWORD)(rem - 1.5);
                if (wait_ms > 20) wait_ms = 20;
                if (wait_ms > 0) Sleep(wait_ms);
            } else {
                SwitchToThread();
            }
            continue;
        }
        // Prevent frame bursts after a stall: fast-forward frame_idx if we fell >2 frames behind
        if (elapsed_ms > target_ms + frame_ms * 2.0) {
            frame_idx = (uint64_t)(elapsed_ms / frame_ms);
        }

        int pixels_changed = 0;
        int captured = 0;
        int use_gdi_cursor = g_rec.include_cursor;
        int cur_orig_x = g_rec.rx, cur_orig_y = g_rec.ry;

        if (active_method == RS_CAP_METHOD_WGC) {
            // WGC natively captures/hides cursor via IsCursorCaptureEnabled!
            use_gdi_cursor = 0;
            if (has_frame0) {
                has_frame0 = 0;
                captured = 1;
                pixels_changed = 1;
            } else if (wgc_sess) {
                int gr = rs_wgc_session_grab_bgra(wgc_sess, clean_bgra, (int)g_rec.enc_w, (int)g_rec.enc_h, 0);
                if (gr == 1) {
                    captured = 1;
                    pixels_changed = 1;
                } else if (gr == 0) {
                    captured = 1;
                    pixels_changed = 0; // Static window: reuse NV12 cache with zero GPU/CPU work!
                } else {
                    if (!IsWindow(target_hwnd)) {
                        break;
                    }
                    if (IsIconic(target_hwnd)) {
                        // Window minimized mid-recording: hold last good frame instead of black
                        captured = 1;
                        pixels_changed = 0;
                    } else {
                        // WGC session lost: fall back cleanly to PrintWindow
                        rs_wgc_session_close(wgc_sess);
                        wgc_sess = NULL;
                        active_method = RS_CAP_METHOD_PRINTWINDOW;
                    }
                }
            }
        }

        if (!captured && active_method == RS_CAP_METHOD_PRINTWINDOW) {
            if (has_frame0) {
                has_frame0 = 0;
                captured = 1;
                pixels_changed = 1;
            } else if (target_hwnd && IsWindow(target_hwnd) && !IsIconic(target_hwnd)) {
                RECT ext;
                if (rs_get_window_frame_rect(target_hwnd, &ext, NULL)) {
                    cur_orig_x = ext.left;
                    cur_orig_y = ext.top;
                }
                if (rs_printwin_ctx_grab_bgra(&pw_ctx, target_hwnd, clean_bgra, (int)g_rec.enc_w, (int)g_rec.enc_h)) {
                    captured = 1;
                    pixels_changed = 1;
                }
            } else if (target_hwnd && !IsWindow(target_hwnd)) {
                break;
            } else {
                // Minimized mid-recording: hold last good frame
                captured = 1;
                pixels_changed = 0;
            }
        }

        if (!captured) {
            if (use_dxgi) {
                int gr = dxgi_cap_grab_topdown(&dxgi, clean_bgra, g_rec.enc_w, g_rec.enc_h);
                if (gr == 1) {
                    captured = 1;
                    pixels_changed = 1;
                } else if (gr == 0) {
                    captured = 1;
                    pixels_changed = 0; // Static desktop frame: clean_bgra is already up to date!
                } else if (gr == 2) {
                    // Static Frame-0 timeout: seed clean_bgra ONCE via BitBlt and KEEP DXGI active!
                    BitBlt(mem_dc, 0, 0, (int)g_rec.enc_w, (int)g_rec.enc_h, scr_dc, g_rec.rx, g_rec.ry, SRCCOPY | CAPTUREBLT);
                    GdiFlush();
                    memcpy(clean_bgra, dib_bits, bgra_bytes);
                    dxgi.has_frame = 1;
                    captured = 1;
                    pixels_changed = 1;
                } else {
                    use_dxgi = 0;
                }
            }
            if (!captured) {
                if (scr_dst_ox != 0 || scr_dst_oy != 0 ||
                    scr_copy_w != (int)g_rec.enc_w || scr_copy_h != (int)g_rec.enc_h) {
                    memset(dib_bits, 0, bgra_bytes);
                    BitBlt(mem_dc, scr_dst_ox, scr_dst_oy, scr_copy_w, scr_copy_h,
                           scr_dc, scr_rx, scr_ry, SRCCOPY | CAPTUREBLT);
                } else {
                    BitBlt(mem_dc, 0, 0, (int)g_rec.enc_w, (int)g_rec.enc_h,
                           scr_dc, g_rec.rx, g_rec.ry, SRCCOPY | CAPTUREBLT);
                }
                GdiFlush();
                memcpy(clean_bgra, dib_bits, bgra_bytes);
                pixels_changed = 1;
            }
        }

        int cur_vis = 0, cur_x = -99999, cur_y = -99999;
        HCURSOR hcur = NULL;
        if (use_gdi_cursor) {
            cur_vis = rec_get_cursor_state(cur_orig_x, cur_orig_y, (int)g_rec.enc_w, (int)g_rec.enc_h, &cur_x, &cur_y, &hcur);
        }
        int cur_changed = (cur_vis != last_cur_vis) || (cur_vis && (cur_x != last_cur_x || cur_y != last_cur_y || hcur != last_hcur));

        // Only re-composite cursor & convert BGRA->NV12 when screen pixels OR cursor actually changed!
        if (!nv12_valid || pixels_changed || cur_changed) {
            const uint8_t *src_bgra = clean_bgra;
            if (cur_vis) {
                // Copy clean frame into DIB and stamp cursor cleanly — ZERO cursor ghosting/trails!
                memcpy(dib_bits, clean_bgra, bgra_bytes);
                rec_draw_cursor_at(mem_dc, cur_x, cur_y, hcur);
                GdiFlush();
                src_bgra = dib_bits;
            }
            bgra_topdown_to_nv12(src_bgra, g_rec.enc_w, g_rec.enc_h, nv12_cache);
            nv12_valid = 1;
            last_cur_vis = cur_vis;
            last_cur_x = cur_x;
            last_cur_y = cur_y;
            last_hcur = hcur;
        }

        IMFMediaBuffer *mbuf = NULL;
        IMFSample *samp = NULL;
        if (SUCCEEDED(fn_membuf(nv12_bytes, &mbuf)) && mbuf) {
            BYTE *dst = NULL;
            if (SUCCEEDED(mbuf->lpVtbl->Lock(mbuf, &dst, NULL, NULL)) && dst) {
                memcpy(dst, nv12_cache, nv12_bytes);
                mbuf->lpVtbl->Unlock(mbuf);
                mbuf->lpVtbl->SetCurrentLength(mbuf, nv12_bytes);
                if (SUCCEEDED(fn_sample(&samp)) && samp) {
                    LONGLONG rt = (LONGLONG)frame_idx * frame_dur_100ns;
                    if (prev_rt >= 0 && rt <= prev_rt) {
                        rt = prev_rt + frame_dur_100ns;
                    }
                    prev_rt = rt;
                    samp->lpVtbl->AddBuffer(samp, mbuf);
                    samp->lpVtbl->SetSampleTime(samp, rt);
                    samp->lpVtbl->SetSampleDuration(samp, frame_dur_100ns);
                    if (SUCCEEDED(writer->lpVtbl->WriteSample(writer, stream_idx, samp))) {
                        LONG fw = InterlockedIncrement(&g_rec.frames_written);
                        if (g_rec.ext_shm) InterlockedExchange(&g_rec.ext_shm->frames_written, fw);
                    }
                    samp->lpVtbl->Release(samp);
                }
            }
            mbuf->lpVtbl->Release(mbuf);
        }
        frame_idx++;
    }

    timeEndPeriod(1);
    uint64_t end_qpc = qpc_now();
    LONG dur_ms = (LONG)(((double)(end_qpc - g_rec.qpc_start) * 1000.0) / (double)g_rec.qpc_freq);
    InterlockedExchange(&g_rec.final_duration_ms, dur_ms);
    if (g_rec.ext_shm) {
        InterlockedExchange(&g_rec.ext_shm->final_duration_ms, dur_ms);
        InterlockedExchange(&g_rec.ext_shm->elapsed_ms, dur_ms);
    }

    writer->lpVtbl->Finalize(writer);
    writer->lpVtbl->Release(writer);

    if (wgc_sess) rs_wgc_session_close(wgc_sess);
    rs_printwin_ctx_close(&pw_ctx);
    dxgi_cap_close(&dxgi);
    free(clean_bgra);
    free(nv12_cache);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(NULL, scr_dc);

    if (did_co) CoUninitialize();
    InterlockedExchange(&g_rec.running, 0);
    if (g_rec.ext_shm) InterlockedExchange(&g_rec.ext_shm->running, 0);
    return 0;

fail_init:
    if (did_co) CoUninitialize();
    InterlockedExchange(&g_rec.running, 0);
    InterlockedExchange(&g_rec.init_ok, 0);
    InterlockedExchange(&g_rec.init_done, 1);
    if (g_rec.ext_shm) {
        InterlockedExchange(&g_rec.ext_shm->running, 0);
        InterlockedExchange(&g_rec.ext_shm->init_ok, 0);
    }
    if (g_rec.init_ev) SetEvent(g_rec.init_ev);
    return 0;
}

// ============================================================================
// In-Process Start / Stop (also invoked directly inside `--video-worker`)
// ============================================================================
static int32_t start_in_process(uint64_t target_hwnd, int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t fps, int32_t include_cursor, int32_t show_hud,
                                const wchar_t *wpath, RecShm *ext_shm, HANDLE ext_init_ev, HANDLE ext_stop_ev,
                                int32_t *out_method) {
    if (InterlockedCompareExchange(&g_rec.running, 0, 0) != 0) return 0;
    uint32_t ew = (uint32_t)w & ~1u;
    uint32_t eh = (uint32_t)h & ~1u;
    if (ew < 16 || eh < 16 || !wpath || !wpath[0]) return 0;

    ZeroMemory(&g_rec, sizeof(g_rec));
    g_rec.target_hwnd = target_hwnd;
    g_rec.rx = x; g_rec.ry = y; g_rec.rw = w; g_rec.rh = h;
    g_rec.enc_w = ew; g_rec.enc_h = eh;
    g_rec.fps = (fps >= 15 && fps <= 60) ? (uint32_t)fps : 30u;
    g_rec.include_cursor = include_cursor;
    g_rec.show_hud = show_hud ? 1 : 0;
    wcsncpy(g_rec.out_path, wpath, 2047);
    g_rec.out_path[2047] = L'\0';
    g_rec.ext_shm = ext_shm;
    g_rec.ext_stop_ev = ext_stop_ev;

    g_rec.init_ev = ext_init_ev ? ext_init_ev : CreateEventW(NULL, TRUE, FALSE, NULL);
    g_rec.rec_thread = CreateThread(NULL, 0, record_thread_proc, NULL, 0, NULL);
    if (!g_rec.rec_thread) {
        if (!ext_init_ev && g_rec.init_ev) { CloseHandle(g_rec.init_ev); g_rec.init_ev = NULL; }
        return 0;
    }

    if (g_rec.init_ev) {
        WaitForSingleObject(g_rec.init_ev, 8000);
        if (!ext_init_ev) {
            CloseHandle(g_rec.init_ev);
            g_rec.init_ev = NULL;
        }
    }

    if (!InterlockedCompareExchange(&g_rec.init_ok, 0, 0)) {
        LONG err = InterlockedCompareExchange(&g_rec.init_err, 0, 0);
        WaitForSingleObject(g_rec.rec_thread, 2000);
        CloseHandle(g_rec.rec_thread);
        g_rec.rec_thread = NULL;
        return (err == RS_WIN_ERR_MINIMIZED) ? RS_WIN_ERR_MINIMIZED : 0;
    }

    if (out_method) {
        *out_method = (int32_t)InterlockedCompareExchange(&g_rec.cap_method, 0, 0);
    }

    if (g_rec.show_hud) {
        g_rec.hud_ready_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_rec.hud_thread = CreateThread(NULL, 0, hud_thread_proc, NULL, 0, NULL);
        if (g_rec.hud_thread && g_rec.hud_ready_ev) {
            WaitForSingleObject(g_rec.hud_ready_ev, 500);
        }
        if (g_rec.hud_ready_ev) {
            CloseHandle(g_rec.hud_ready_ev);
            g_rec.hud_ready_ev = NULL;
        }
    }
    return 1;
}

static int32_t stop_in_process(uint32_t *out_stats, size_t out_stats_len) {
    if (!g_rec.rec_thread && !InterlockedCompareExchange(&g_rec.running, 0, 0)) return 0;
    InterlockedExchange(&g_rec.stop_req, 1);

    if (g_rec.hud_hwnd && IsWindow(g_rec.hud_hwnd)) {
        PostMessageW(g_rec.hud_hwnd, WM_CLOSE, 0, 0);
    }
    if (g_rec.hud_thread) {
        WaitForSingleObject(g_rec.hud_thread, 2000);
        CloseHandle(g_rec.hud_thread);
        g_rec.hud_thread = NULL;
    }
    if (g_rec.rec_thread) {
        WaitForSingleObject(g_rec.rec_thread, 10000);
        CloseHandle(g_rec.rec_thread);
        g_rec.rec_thread = NULL;
    }

    if (out_stats && out_stats_len >= 2) {
        out_stats[0] = (uint32_t)InterlockedCompareExchange(&g_rec.frames_written, 0, 0);
        out_stats[1] = (uint32_t)InterlockedCompareExchange(&g_rec.final_duration_ms, 0, 0);
    }
    return 1;
}

// ============================================================================
// Worker-Process Isolation Mode (Zero Parent Leaks of Handles / RAM / VRAM!)
// ============================================================================
static void wp_cleanup(void) {
    if (g_wp.shm)       { UnmapViewOfFile(g_wp.shm); g_wp.shm = NULL; }
    if (g_wp.h_shm)     { CloseHandle(g_wp.h_shm); g_wp.h_shm = NULL; }
    if (g_wp.h_init_ev) { CloseHandle(g_wp.h_init_ev); g_wp.h_init_ev = NULL; }
    if (g_wp.h_stop_ev) { CloseHandle(g_wp.h_stop_ev); g_wp.h_stop_ev = NULL; }
    if (g_wp.h_proc)    { CloseHandle(g_wp.h_proc); g_wp.h_proc = NULL; }
}

void rs_video_set_worker_mode(int32_t enabled) {
    InterlockedExchange(&g_worker_mode, enabled ? 1 : 0);
}

void rs_video_set_show_hud(int32_t show_hud) {
    InterlockedExchange(&g_show_hud, show_hud ? 1 : 0);
}

int32_t rs_video_run_worker(const uint8_t *shm_name, size_t shm_name_len) {
    if (!shm_name || shm_name_len == 0 || shm_name_len >= 200) return 0;
    wchar_t wshm[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)shm_name, (int)shm_name_len, wshm, 255);
    if (n <= 0) return 0;
    wshm[n] = L'\0';

    HANDLE h_shm = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wshm);
    if (!h_shm) return 0;
    RecShm *shm = (RecShm *)MapViewOfFile(h_shm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RecShm));
    if (!shm) { CloseHandle(h_shm); return 0; }

    HANDLE h_init = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, shm->init_ev_name);
    HANDLE h_stop = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, shm->stop_ev_name);
    if (!h_init || !h_stop) {
        if (h_init) CloseHandle(h_init);
        if (h_stop) CloseHandle(h_stop);
        UnmapViewOfFile(shm);
        CloseHandle(h_shm);
        return 0;
    }

    int32_t started = start_in_process(shm->target_hwnd, shm->rx, shm->ry, shm->rw, shm->rh,
                                       (int32_t)shm->fps, shm->include_cursor, shm->show_hud,
                                       shm->out_path, shm, h_init, h_stop, NULL);
    if (started == 1) {
        // Wait until parent signals h_stop OR HUD Stop clicked OR record thread exits
        HANDLE waits[2] = { h_stop, g_rec.rec_thread };
        WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        uint32_t st[2] = {0, 0};
        stop_in_process(st, 2);
        InterlockedExchange(&shm->frames_written, (LONG)st[0]);
        InterlockedExchange(&shm->final_duration_ms, (LONG)st[1]);
    }

    CloseHandle(h_init);
    CloseHandle(h_stop);
    UnmapViewOfFile(shm);
    CloseHandle(h_shm);
    return (started == 1) ? 1 : 0;
}

static int32_t video_start_internal(uint64_t hwnd_u64, int32_t x, int32_t y, int32_t w, int32_t h,
                                    int32_t fps, int32_t include_cursor,
                                    const uint8_t *out_path, size_t out_path_len,
                                    int32_t *out_method, size_t out_method_len) {
    if (out_method && out_method_len >= 1) out_method[0] = RS_CAP_METHOD_SCREEN;
    if (!out_path || out_path_len == 0) return 0;

    if (hwnd_u64 != 0) {
        HWND hwnd = (HWND)(uintptr_t)hwnd_u64;
        if (!IsWindow(hwnd)) return 0;
        if (IsIconic(hwnd)) return RS_WIN_ERR_MINIMIZED;
        RECT ext;
        if (rs_get_window_frame_rect(hwnd, &ext, NULL)) {
            x = ext.left;
            y = ext.top;
            w = ext.right - ext.left;
            h = ext.bottom - ext.top;
        }
        if (w < 16 || h < 16) return 0;
    } else {
        if (w < 16 || h < 16) return 0;
        // Clamp screen-rect recording to virtual desktop bounds for DXGI crop
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vr = vx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vb = vy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        int rx0 = x < vx ? vx : x;
        int ry0 = y < vy ? vy : y;
        int rx1 = (x + w) > vr ? vr : (x + w);
        int ry1 = (y + h) > vb ? vb : (y + h);
        x = rx0; y = ry0; w = rx1 - rx0; h = ry1 - ry0;
        if (w < 16 || h < 16) return 0;
    }

    uint32_t ew = (uint32_t)w & ~1u;
    uint32_t eh = (uint32_t)h & ~1u;
    if (ew < 16 || eh < 16) return 0;
    int32_t show_hud = (InterlockedCompareExchange(&g_show_hud, 0, 0) != 0) ? 1 : 0;

    wchar_t wpath[2048];
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)out_path, (int)out_path_len, wpath, 2047);
    if (wn <= 0) return 0;
    wpath[wn] = L'\0';

    if (InterlockedCompareExchange(&g_worker_mode, 0, 0) != 0) {
        if (g_wp.h_proc != NULL) {
            if (WaitForSingleObject(g_wp.h_proc, 0) == WAIT_TIMEOUT) return 0;
            wp_cleanup();
        }
        DWORD pid = GetCurrentProcessId();
        LONG seq = InterlockedIncrement(&g_worker_seq);
        wchar_t shm_name[128], init_name[128], stop_name[128];
        swprintf(shm_name,  128, L"Local\\RedshotRecShm_%lu_%ld",  (unsigned long)pid, (long)seq);
        swprintf(init_name, 128, L"Local\\RedshotRecInit_%lu_%ld", (unsigned long)pid, (long)seq);
        swprintf(stop_name, 128, L"Local\\RedshotRecStop_%lu_%ld", (unsigned long)pid, (long)seq);

        g_wp.h_shm = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(RecShm), shm_name);
        if (!g_wp.h_shm) { wp_cleanup(); return 0; }
        g_wp.shm = (RecShm *)MapViewOfFile(g_wp.h_shm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RecShm));
        if (!g_wp.shm) { wp_cleanup(); return 0; }
        ZeroMemory(g_wp.shm, sizeof(RecShm));

        g_wp.h_init_ev = CreateEventW(NULL, TRUE, FALSE, init_name);
        g_wp.h_stop_ev = CreateEventW(NULL, TRUE, FALSE, stop_name);
        if (!g_wp.h_init_ev || !g_wp.h_stop_ev) { wp_cleanup(); return 0; }

        g_wp.shm->target_hwnd = hwnd_u64;
        g_wp.shm->rx = x; g_wp.shm->ry = y; g_wp.shm->rw = w; g_wp.shm->rh = h;
        g_wp.shm->fps = (fps >= 15 && fps <= 60) ? (uint32_t)fps : 30u;
        g_wp.shm->include_cursor = include_cursor;
        g_wp.shm->show_hud = show_hud;
        g_wp.shm->parent_tray_hwnd = (uint64_t)(uintptr_t)rs_os_get_tray_hwnd();
        wcsncpy(g_wp.shm->out_path, wpath, 2047);
        wcsncpy(g_wp.shm->init_ev_name, init_name, 127);
        wcsncpy(g_wp.shm->stop_ev_name, stop_name, 127);

        wchar_t self_exe[4096];
        DWORD elen = GetModuleFileNameW(NULL, self_exe, 4096);
        if (elen == 0 || elen >= 4096) { wp_cleanup(); return 0; }

        wchar_t cmd[4608];
        swprintf(cmd, 4608, L"\"%ls\" --video-worker %ls", self_exe, shm_name);

        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof(si));
        ZeroMemory(&pi, sizeof(pi));
        si.cb = sizeof(si);
        if (!CreateProcessW(self_exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            wp_cleanup();
            return 0;
        }
        CloseHandle(pi.hThread);
        g_wp.h_proc = pi.hProcess;

        HANDLE waits[2] = { g_wp.h_init_ev, g_wp.h_proc };
        WaitForMultipleObjects(2, waits, FALSE, 8000);
        if (!InterlockedCompareExchange(&g_wp.shm->init_ok, 0, 0)) {
            LONG err = InterlockedCompareExchange(&g_wp.shm->init_err, 0, 0);
            SetEvent(g_wp.h_stop_ev);
            WaitForSingleObject(g_wp.h_proc, 3000);
            wp_cleanup();
            return (err == RS_WIN_ERR_MINIMIZED) ? RS_WIN_ERR_MINIMIZED : 0;
        }
        if (out_method && out_method_len >= 1) {
            out_method[0] = (int32_t)InterlockedCompareExchange(&g_wp.shm->cap_method, 0, 0);
        }
        return 1;
    }

    int32_t m = RS_CAP_METHOD_SCREEN;
    int32_t r = start_in_process(hwnd_u64, x, y, w, h, fps, include_cursor, show_hud, wpath, NULL, NULL, NULL, &m);
    if (r == 1 && out_method && out_method_len >= 1) out_method[0] = m;
    return r;
}

int32_t rs_video_start(int32_t x, int32_t y, int32_t w, int32_t h, int32_t fps, int32_t include_cursor,
                       const uint8_t *out_path, size_t out_path_len) {
    int32_t m = RS_CAP_METHOD_SCREEN;
    return video_start_internal(0, x, y, w, h, fps, include_cursor, out_path, out_path_len, &m, 1) == 1 ? 1 : 0;
}

int32_t rs_video_start_window(uint64_t hwnd, int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t fps, int32_t include_cursor,
                              const uint8_t *out_path, size_t out_path_len,
                              int32_t *out_method, size_t out_method_len) {
    return video_start_internal(hwnd, x, y, w, h, fps, include_cursor, out_path, out_path_len, out_method, out_method_len);
}

int32_t rs_video_stop(uint32_t *out_stats, size_t out_stats_len) {
    if (g_wp.h_proc != NULL && g_wp.shm != NULL) {
        if (g_wp.h_stop_ev) SetEvent(g_wp.h_stop_ev);
        if (WaitForSingleObject(g_wp.h_proc, 10000) == WAIT_TIMEOUT) {
            TerminateProcess(g_wp.h_proc, 1);
            WaitForSingleObject(g_wp.h_proc, 2000);
        }
        if (out_stats && out_stats_len >= 2) {
            out_stats[0] = (uint32_t)InterlockedCompareExchange(&g_wp.shm->frames_written, 0, 0);
            out_stats[1] = (uint32_t)InterlockedCompareExchange(&g_wp.shm->final_duration_ms, 0, 0);
        }
        wp_cleanup();
        return 1;
    }
    return stop_in_process(out_stats, out_stats_len);
}

int32_t rs_video_is_recording(void) {
    if (g_wp.h_proc != NULL && g_wp.shm != NULL) {
        if (WaitForSingleObject(g_wp.h_proc, 0) == WAIT_TIMEOUT) {
            return 1;
        }
        // Worker finished via HUD Stop click — still treat as pending stop until rs_video_stop reaps stats
        return InterlockedCompareExchange(&g_wp.shm->stop_by_hud, 0, 0) ? 1 : 0;
    }
    return InterlockedCompareExchange(&g_rec.running, 0, 0) != 0 ? 1 : 0;
}

uint32_t rs_video_elapsed_ms(void) {
    if (g_wp.h_proc != NULL && g_wp.shm != NULL) {
        return (uint32_t)InterlockedCompareExchange(&g_wp.shm->elapsed_ms, 0, 0);
    }
    return local_rec_elapsed_ms();
}
