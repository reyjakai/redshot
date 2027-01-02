// rs_wgc.c — Per-Window Capture Engine: Windows.Graphics.Capture (CreateForWindow)
//            + Borderless Win11 Support + HDR FP16 LUT Tone-Mapping + PrintWindow Fallback
//
// Captures a target HWND's own DWM composition surface even when covered by other windows,
// partly off-screen, or in the background. Uses CreateFreeThreaded + IAgileObject so it works
// synchronously in headless CLI invocations and 60 fps recording workers with zero message pump.

#include "rs_wgc.h"
#include "rs_native.h"

#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.directx.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.capture.h>
#include <emmintrin.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

// ============================================================================
// Local IID Definitions (Zero missing WinRT/DXGI symbols in uuid.lib!)
// ============================================================================
static const IID WGC_IID_IUnknown =
    {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const IID WGC_IID_IAgileObject =
    {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
static const IID WGC_IID_IClosable =
    {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
static const IID WGC_IID_IDXGIDevice =
    {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
static const IID WGC_IID_ID3D11Texture2D =
    {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};
static const IID WGC_IID_ID3D10Multithread =
    {0x9b7e4e00, 0x342c, 0x4106, {0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0}};
static const IID WGC_IID_IDirect3DDxgiInterfaceAccess =
    {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};
static const IID WGC_IID_IDirect3DDevice =
    {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};
static const IID WGC_IID_IGraphicsCaptureItemInterop =
    {0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
static const IID WGC_IID_IGraphicsCaptureItem =
    {0x79c3f95b, 0x31f7, 0x4ec2, {0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60}};
static const IID WGC_IID_IDirect3D11CaptureFramePoolStatics2 =
    {0x589b103f, 0x6bbc, 0x5df5, {0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5}};
static const IID WGC_IID_IGraphicsCaptureSession2 =
    {0x2c39ae40, 0x7d2e, 0x5044, {0x80, 0x4e, 0x8b, 0x67, 0x99, 0xd4, 0xcf, 0x9e}};
static const IID WGC_IID_IGraphicsCaptureSession3 =
    {0xf2cdd966, 0x22ae, 0x5ea1, {0x95, 0x96, 0x3a, 0x28, 0x93, 0x44, 0xc3, 0xbe}};
static const IID WGC_IID_IFrameArrivedHandler =
    {0x51a947f7, 0x79cf, 0x5a3e, {0xa3, 0xa5, 0x12, 0x89, 0xcf, 0xa6, 0xdf, 0xe8}};
static const IID WGC_IID_IItemClosedHandler =
    {0xe9c610c0, 0xa68c, 0x5bd9, {0x80, 0x21, 0x85, 0x89, 0x34, 0x6e, 0xee, 0xe2}};

// Pure-C COM vtable declarations for WinRT interop interfaces
typedef struct RsIDirect3DDxgiInterfaceAccessVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **ppvObject);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG   (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetInterface)(void *This, REFIID iid, void **p);
} RsIDirect3DDxgiInterfaceAccessVtbl;

typedef struct RsIDirect3DDxgiInterfaceAccess {
    const RsIDirect3DDxgiInterfaceAccessVtbl *lpVtbl;
} RsIDirect3DDxgiInterfaceAccess;

typedef struct RsIGraphicsCaptureItemInteropVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **ppvObject);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG   (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *CreateForWindow)(void *This, HWND window, REFIID riid, void **result);
    HRESULT (STDMETHODCALLTYPE *CreateForMonitor)(void *This, HMONITOR monitor, REFIID riid, void **result);
} RsIGraphicsCaptureItemInteropVtbl;

typedef struct RsIGraphicsCaptureItemInterop {
    const RsIGraphicsCaptureItemInteropVtbl *lpVtbl;
} RsIGraphicsCaptureItemInterop;

typedef HRESULT (WINAPI *PFN_D3D11CreateDevice)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

typedef HRESULT (WINAPI *PFN_CreateDirect3D11DeviceFromDXGIDevice)(
    IDXGIDevice *dxgiDevice, IInspectable **graphicsDevice);

static HMODULE g_h_d3d11 = NULL;
static PFN_D3D11CreateDevice g_fn_d3d11_create = NULL;
static PFN_CreateDirect3D11DeviceFromDXGIDevice g_fn_create_winrt_dev = NULL;
static SRWLOCK g_d3d_init_lock = SRWLOCK_INIT;

static int ensure_d3d11_loaded(void) {
    if (g_fn_d3d11_create && g_fn_create_winrt_dev) return 1;
    AcquireSRWLockExclusive(&g_d3d_init_lock);
    if (!g_h_d3d11) {
        g_h_d3d11 = LoadLibraryW(L"d3d11.dll");
    }
    if (g_h_d3d11) {
        if (!g_fn_d3d11_create) {
            g_fn_d3d11_create = (PFN_D3D11CreateDevice)GetProcAddress(g_h_d3d11, "D3D11CreateDevice");
        }
        if (!g_fn_create_winrt_dev) {
            g_fn_create_winrt_dev = (PFN_CreateDirect3D11DeviceFromDXGIDevice)GetProcAddress(
                g_h_d3d11, "CreateDirect3D11DeviceFromDXGIDevice");
        }
    }
    int ok = (g_fn_d3d11_create != NULL && g_fn_create_winrt_dev != NULL);
    ReleaseSRWLockExclusive(&g_d3d_init_lock);
    return ok;
}

static HSTRING wgc_make_hs(const wchar_t *s) {
    HSTRING h = NULL;
    WindowsCreateString(s, (UINT32)wcslen(s), &h);
    return h;
}

static void wgc_close_obj(void *obj) {
    if (!obj) return;
    IUnknown *unk = (IUnknown *)obj;
    __x_ABI_CWindows_CFoundation_CIClosable *cl = NULL;
    if (SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &WGC_IID_IClosable, (void **)&cl)) && cl) {
        cl->lpVtbl->Close(cl);
        cl->lpVtbl->Release(cl);
    }
}

// ============================================================================
// Fast SSE2 BGRA8 -> Opaque RGBA8 Conversion (4 pixels / iteration)
// ============================================================================
void rs_bgra_to_rgba_rows(const uint8_t *src, size_t src_pitch, uint8_t *dst, int w, int h) {
    if (!src || !dst || w <= 0 || h <= 0) return;
    const __m128i mask_rb = _mm_set1_epi32(0x00FF00FF);
    const __m128i mask_g  = _mm_set1_epi32(0x0000FF00);
    const __m128i mask_a  = _mm_set1_epi32((int)0xFF000000u);

    for (int y = 0; y < h; y++) {
        const uint8_t *sr = src + (size_t)y * src_pitch;
        uint8_t *dr = dst + (size_t)y * (size_t)w * 4;
        int x = 0;
        for (; x + 4 <= w; x += 4) {
            __m128i px = _mm_loadu_si128((const __m128i *)(sr + (size_t)x * 4));
            __m128i rb = _mm_and_si128(px, mask_rb);
            __m128i g  = _mm_and_si128(px, mask_g);
            __m128i swapped_rb = _mm_or_si128(_mm_slli_epi32(rb, 16), _mm_srli_epi32(rb, 16));
            swapped_rb = _mm_and_si128(swapped_rb, mask_rb);
            __m128i out = _mm_or_si128(_mm_or_si128(swapped_rb, g), mask_a);
            _mm_storeu_si128((__m128i *)(dr + (size_t)x * 4), out);
        }
        for (; x < w; x++) {
            dr[x * 4 + 0] = sr[x * 4 + 2];
            dr[x * 4 + 1] = sr[x * 4 + 1];
            dr[x * 4 + 2] = sr[x * 4 + 0];
            dr[x * 4 + 3] = 255;
        }
    }
}

// ============================================================================
// Fast Cached 64 KiB HDR FP16 -> sRGB LUT + Windows SDR White Level Query
// ============================================================================
static float wgc_fp16_to_f32(uint16_t h) {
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

static uint8_t wgc_linear_hdr_to_srgb_u8(float c, float sdr_white_scale) {
    if (!(c > 0.0f)) return 0;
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

static int query_path_hdr_and_sdr(LUID adapter_id, UINT32 target_id, float *out_sdr_scale) {
    int is_hdr = 0;
#ifdef DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 aci2;
    ZeroMemory(&aci2, sizeof(aci2));
    aci2.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
    aci2.header.size = sizeof(aci2);
    aci2.header.adapterId = adapter_id;
    aci2.header.id = target_id;
    if (DisplayConfigGetDeviceInfo(&aci2.header) == ERROR_SUCCESS) {
        is_hdr = (aci2.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR) ? 1 : 0;
    } else
#endif
    {
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO aci;
        ZeroMemory(&aci, sizeof(aci));
        aci.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        aci.header.size = sizeof(aci);
        aci.header.adapterId = adapter_id;
        aci.header.id = target_id;
        if (DisplayConfigGetDeviceInfo(&aci.header) == ERROR_SUCCESS) {
            is_hdr = (aci.advancedColorEnabled && !aci.wideColorEnforced) ? 1 : 0;
        }
    }
    if (is_hdr && out_sdr_scale) {
        float sc = 3.0f;
        DISPLAYCONFIG_SDR_WHITE_LEVEL sdr;
        ZeroMemory(&sdr, sizeof(sdr));
        sdr.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        sdr.header.size = sizeof(sdr);
        sdr.header.adapterId = adapter_id;
        sdr.header.id = target_id;
        if (DisplayConfigGetDeviceInfo(&sdr.header) == ERROR_SUCCESS && sdr.SDRWhiteLevel >= 1000) {
            float v = (float)sdr.SDRWhiteLevel / 1000.0f;
            if (v >= 1.0f && v <= 12.0f) sc = v;
        }
        *out_sdr_scale = sc;
    }
    return is_hdr;
}

int rs_hdr_query_monitor(HMONITOR hmon, float *out_sdr_scale) {
    if (out_sdr_scale) *out_sdr_scale = 3.0f;
    if (!hmon) return 0;
    MONITORINFOEXW mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, (LPMONITORINFO)&mi)) return 0;

    UINT32 n_paths = 0, n_modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &n_paths, &n_modes) != ERROR_SUCCESS || n_paths == 0) {
        return 0;
    }
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)calloc(n_paths, sizeof(DISPLAYCONFIG_PATH_INFO));
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)calloc(n_modes, sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!paths || !modes) {
        free(paths); free(modes);
        return 0;
    }
    int is_hdr = 0;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &n_paths, paths, &n_modes, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < n_paths; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name;
            ZeroMemory(&src_name, sizeof(src_name));
            src_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            src_name.header.size = sizeof(src_name);
            src_name.header.adapterId = paths[i].sourceInfo.adapterId;
            src_name.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&src_name.header) == ERROR_SUCCESS &&
                wcscmp(src_name.viewGdiDeviceName, mi.szDevice) == 0) {
                is_hdr = query_path_hdr_and_sdr(paths[i].targetInfo.adapterId, paths[i].targetInfo.id, out_sdr_scale);
                break;
            }
        }
    }
    free(paths);
    free(modes);
    return is_hdr;
}

int rs_hdr_any_active_display(void) {
    UINT32 n_paths = 0, n_modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &n_paths, &n_modes) != ERROR_SUCCESS || n_paths == 0) {
        return 0;
    }
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)calloc(n_paths, sizeof(DISPLAYCONFIG_PATH_INFO));
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)calloc(n_modes, sizeof(DISPLAYCONFIG_MODE_INFO));
    if (!paths || !modes) {
        free(paths); free(modes);
        return 0;
    }
    int any_hdr = 0;
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &n_paths, paths, &n_modes, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < n_paths; i++) {
            if (query_path_hdr_and_sdr(paths[i].targetInfo.adapterId, paths[i].targetInfo.id, NULL)) {
                any_hdr = 1;
                break;
            }
        }
    }
    free(paths);
    free(modes);
    return any_hdr;
}

float rs_hdr_get_sdr_white_scale(HMONITOR hmon) {
    float sc = 3.0f;
    (void)rs_hdr_query_monitor(hmon, &sc);
    return sc;
}

static SRWLOCK g_lut_lock = SRWLOCK_INIT;
static uint8_t g_fp16_lut[65536];
static float   g_fp16_lut_scale = -1.0f;

const uint8_t *rs_hdr_get_fp16_lut(float sdr_scale) {
    if (!(sdr_scale >= 0.5f && sdr_scale <= 20.0f)) sdr_scale = 3.0f;
    AcquireSRWLockExclusive(&g_lut_lock);
    if (fabsf(g_fp16_lut_scale - sdr_scale) > 0.005f) {
        for (uint32_t i = 0; i < 65536u; i++) {
            g_fp16_lut[i] = wgc_linear_hdr_to_srgb_u8(wgc_fp16_to_f32((uint16_t)i), sdr_scale);
        }
        g_fp16_lut_scale = sdr_scale;
    }
    ReleaseSRWLockExclusive(&g_lut_lock);
    return g_fp16_lut;
}

static void convert_fp16_rows(const uint8_t *src, size_t src_pitch, uint8_t *dst,
                              int w, int h, int as_rgba, const uint8_t *lut) {
    for (int y = 0; y < h; y++) {
        const uint16_t *sr = (const uint16_t *)(src + (size_t)y * src_pitch);
        uint8_t *dr = dst + (size_t)y * (size_t)w * 4;
        if (as_rgba) {
            for (int x = 0; x < w; x++) {
                const uint16_t *hp = sr + (size_t)x * 4;
                dr[x * 4 + 0] = lut[hp[0]];
                dr[x * 4 + 1] = lut[hp[1]];
                dr[x * 4 + 2] = lut[hp[2]];
                dr[x * 4 + 3] = 255;
            }
        } else {
            for (int x = 0; x < w; x++) {
                const uint16_t *hp = sr + (size_t)x * 4;
                dr[x * 4 + 2] = lut[hp[0]];
                dr[x * 4 + 1] = lut[hp[1]];
                dr[x * 4 + 0] = lut[hp[2]];
                dr[x * 4 + 3] = 255;
            }
        }
    }
}

// ============================================================================
// Window Bounds & DWM Invisible-Border Crop Computation
// ============================================================================
int rs_get_window_frame_rect(HWND hwnd, RECT *out_ext, RECT *out_win) {
    if (!hwnd || !IsWindow(hwnd)) return 0;
    RECT wr;
    if (!GetWindowRect(hwnd, &wr)) return 0;
    RECT ext = wr;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof(ext)))) {
        ext = wr;
    }
    if (out_ext) *out_ext = ext;
    if (out_win) *out_win = wr;
    return ((ext.right - ext.left) > 0 && (ext.bottom - ext.top) > 0) ? 1 : 0;
}

void rs_wgc_compute_window_crop(HWND hwnd, int tex_w, int tex_h,
                                int *out_cx, int *out_cy, int *out_w, int *out_h) {
    int cx = 0, cy = 0, w = tex_w, h = tex_h;
    RECT ext, wr;
    if (rs_get_window_frame_rect(hwnd, &ext, &wr)) {
        int wr_w = wr.right - wr.left;
        int wr_h = wr.bottom - wr.top;
        int ext_w = ext.right - ext.left;
        int ext_h = ext.bottom - ext.top;
        // If WGC texture includes Windows 10/11's invisible resize/shadow border (matches GetWindowRect),
        // crop cleanly to DWMWA_EXTENDED_FRAME_BOUNDS. If WGC already returned extended frame bounds, keep (0,0).
        if (ext.left >= wr.left && ext.top >= wr.top &&
            ext.right <= wr.right && ext.bottom <= wr.bottom &&
            ext_w > 0 && ext_h > 0 &&
            (ext_w < wr_w || ext_h < wr_h) &&
            abs(tex_w - wr_w) <= 2 && abs(tex_h - wr_h) <= 2) {
            cx = ext.left - wr.left;
            cy = ext.top - wr.top;
            w = ext_w;
            h = ext_h;
            if (cx < 0) { w += cx; cx = 0; }
            if (cy < 0) { h += cy; cy = 0; }
            if (cx + w > tex_w) w = tex_w - cx;
            if (cy + h > tex_h) h = tex_h - cy;
            if (w <= 0 || h <= 0) { cx = 0; cy = 0; w = tex_w; h = tex_h; }
        }
    }
    if (out_cx) *out_cx = cx;
    if (out_cy) *out_cy = cy;
    if (out_w)  *out_w  = w;
    if (out_h)  *out_h  = h;
}

// ============================================================================
// Agile COM Event Handlers for FrameArrived and Item.Closed (Race-Free!)
// ============================================================================
typedef struct {
    const __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectableVtbl *lpVtbl;
    volatile LONG ref_count;
    volatile LONG active;
    HANDLE        h_event; // Owned duplicated handle; closed only when ref_count reaches 0
} WgcFrameHandler;

static HRESULT STDMETHODCALLTYPE wgc_fh_qi(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *This,
    REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &WGC_IID_IUnknown) ||
        IsEqualIID(riid, &WGC_IID_IAgileObject) ||
        IsEqualIID(riid, &WGC_IID_IFrameArrivedHandler)) {
        This->lpVtbl->AddRef(This);
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE wgc_fh_addref(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *This) {
    WgcFrameHandler *self = (WgcFrameHandler *)This;
    return (ULONG)InterlockedIncrement(&self->ref_count);
}

static ULONG STDMETHODCALLTYPE wgc_fh_release(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *This) {
    WgcFrameHandler *self = (WgcFrameHandler *)This;
    LONG c = InterlockedDecrement(&self->ref_count);
    if (c == 0) {
        if (self->h_event) CloseHandle(self->h_event);
        free(self);
    }
    return (ULONG)c;
}

static HRESULT STDMETHODCALLTYPE wgc_fh_invoke(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *This,
    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool *sender,
    IInspectable *args) {
    (void)sender; (void)args;
    WgcFrameHandler *self = (WgcFrameHandler *)This;
    if (InterlockedCompareExchange(&self->active, 0, 0) != 0 && self->h_event) {
        SetEvent(self->h_event);
    }
    return S_OK;
}

static const __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectableVtbl g_fh_vtbl = {
    wgc_fh_qi,
    wgc_fh_addref,
    wgc_fh_release,
    wgc_fh_invoke
};

static WgcFrameHandler *wgc_fh_create(HANDLE src_event) {
    HANDLE dup_ev = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), src_event, GetCurrentProcess(), &dup_ev,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return NULL;
    }
    WgcFrameHandler *h = (WgcFrameHandler *)calloc(1, sizeof(WgcFrameHandler));
    if (!h) { CloseHandle(dup_ev); return NULL; }
    h->lpVtbl = &g_fh_vtbl;
    h->ref_count = 1;
    h->active = 1;
    h->h_event = dup_ev;
    return h;
}

typedef struct {
    const __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectableVtbl *lpVtbl;
    volatile LONG ref_count;
    volatile LONG active;
    HANDLE        h_event;
} WgcClosedHandler;

static HRESULT STDMETHODCALLTYPE wgc_ch_qi(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *This,
    REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &WGC_IID_IUnknown) ||
        IsEqualIID(riid, &WGC_IID_IAgileObject) ||
        IsEqualIID(riid, &WGC_IID_IItemClosedHandler)) {
        This->lpVtbl->AddRef(This);
        *ppv = This;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE wgc_ch_addref(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *This) {
    WgcClosedHandler *self = (WgcClosedHandler *)This;
    return (ULONG)InterlockedIncrement(&self->ref_count);
}

static ULONG STDMETHODCALLTYPE wgc_ch_release(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *This) {
    WgcClosedHandler *self = (WgcClosedHandler *)This;
    LONG c = InterlockedDecrement(&self->ref_count);
    if (c == 0) {
        if (self->h_event) CloseHandle(self->h_event);
        free(self);
    }
    return (ULONG)c;
}

static HRESULT STDMETHODCALLTYPE wgc_ch_invoke(
    __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *This,
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem *sender,
    IInspectable *args) {
    (void)sender; (void)args;
    WgcClosedHandler *self = (WgcClosedHandler *)This;
    if (InterlockedCompareExchange(&self->active, 0, 0) != 0 && self->h_event) {
        SetEvent(self->h_event);
    }
    return S_OK;
}

static const __FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectableVtbl g_ch_vtbl = {
    wgc_ch_qi,
    wgc_ch_addref,
    wgc_ch_release,
    wgc_ch_invoke
};

static WgcClosedHandler *wgc_ch_create(HANDLE src_event) {
    HANDLE dup_ev = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), src_event, GetCurrentProcess(), &dup_ev,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return NULL;
    }
    WgcClosedHandler *h = (WgcClosedHandler *)calloc(1, sizeof(WgcClosedHandler));
    if (!h) { CloseHandle(dup_ev); return NULL; }
    h->lpVtbl = &g_ch_vtbl;
    h->ref_count = 1;
    h->active = 1;
    h->h_event = dup_ev;
    return h;
}

// ============================================================================
// Persistent Free-Threaded WGC Session
// ============================================================================
struct RsWgcSession {
    HWND     hwnd;
    int      did_ro;
    int      is_hdr;
    int      max_buffers;
    int      pool_w;
    int      pool_h;
    enum __x_ABI_CWindows_CGraphics_CDirectX_CDirectXPixelFormat pixel_fmt;
    const uint8_t *hdr_lut;

    ID3D11Device        *dev;
    ID3D11DeviceContext *ctx;
    ID3D11Texture2D     *stg;
    UINT                 stg_w;
    UINT                 stg_h;
    DXGI_FORMAT          stg_fmt;

    __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *winrt_dev;
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem        *item;
    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool *pool;
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession     *session;

    HANDLE               h_frame_ev;
    HANDLE               h_closed_ev;
    WgcFrameHandler     *fh;
    WgcClosedHandler    *ch;
    EventRegistrationToken fh_token;
    EventRegistrationToken ch_token;
    int                  fh_registered;
    int                  ch_registered;
};

static SRWLOCK g_ro_lock = SRWLOCK_INIT;
static int     g_ro_initialized = 0;

static int ensure_winrt_mta(void) {
    if (g_ro_initialized) return 1;
    AcquireSRWLockExclusive(&g_ro_lock);
    if (!g_ro_initialized) {
        HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
        if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) {
            g_ro_initialized = 1;
        }
    }
    int ok = g_ro_initialized;
    ReleaseSRWLockExclusive(&g_ro_lock);
    return ok;
}

void rs_wgc_session_close(RsWgcSession *s) {
    if (!s) return;

    if (s->fh) InterlockedExchange(&s->fh->active, 0);
    if (s->ch) InterlockedExchange(&s->ch->active, 0);

    // Stop the capture session FIRST so no new FrameArrived callbacks are dispatched
    if (s->session) {
        wgc_close_obj(s->session);
        s->session->lpVtbl->Release(s->session);
        s->session = NULL;
    }
    if (s->pool && s->fh_registered) {
        s->pool->lpVtbl->remove_FrameArrived(s->pool, s->fh_token);
        s->fh_registered = 0;
    }
    if (s->item && s->ch_registered) {
        s->item->lpVtbl->remove_Closed(s->item, s->ch_token);
        s->ch_registered = 0;
    }
    if (s->pool) {
        wgc_close_obj(s->pool);
        s->pool->lpVtbl->Release(s->pool);
        s->pool = NULL;
    }
    if (s->item) {
        s->item->lpVtbl->Release(s->item);
        s->item = NULL;
    }
    if (s->winrt_dev) {
        wgc_close_obj(s->winrt_dev);
        s->winrt_dev->lpVtbl->Release(s->winrt_dev);
        s->winrt_dev = NULL;
    }
    if (s->stg) { s->stg->lpVtbl->Release(s->stg); s->stg = NULL; }
    if (s->ctx) { s->ctx->lpVtbl->Release(s->ctx); s->ctx = NULL; }
    if (s->dev) { s->dev->lpVtbl->Release(s->dev); s->dev = NULL; }

    if (s->fh) {
        s->fh->lpVtbl->Release((__FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *)s->fh);
        s->fh = NULL;
    }
    if (s->ch) {
        s->ch->lpVtbl->Release((__FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *)s->ch);
        s->ch = NULL;
    }
    if (s->h_frame_ev)  { CloseHandle(s->h_frame_ev);  s->h_frame_ev = NULL; }
    if (s->h_closed_ev) { CloseHandle(s->h_closed_ev); s->h_closed_ev = NULL; }

    // Keep process WinRT MTA alive (do NOT call RoUninitialize() while CreateFreeThreaded's
    // internal DWM callback thread may still be draining — avoids intermittent 0xC0000005!).
    free(s);
}

typedef struct {
    ID3D11Device        *dev;
    ID3D11DeviceContext *ctx;
    int                  prefer_warp;
    int                  ok;
} WgcDevInitArgs;

static DWORD WINAPI wgc_dev_init_thread(LPVOID arg) {
    WgcDevInitArgs *a = (WgcDevInitArgs *)arg;
    if (!ensure_d3d11_loaded()) return 0;

    D3D_FEATURE_LEVEL fls[2] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_DRIVER_TYPE first  = a->prefer_warp ? D3D_DRIVER_TYPE_WARP     : D3D_DRIVER_TYPE_HARDWARE;
    D3D_DRIVER_TYPE second = a->prefer_warp ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP;

    HRESULT hr = g_fn_d3d11_create(NULL, first, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   fls, 2, D3D11_SDK_VERSION, &a->dev, NULL, &a->ctx);
    if (FAILED(hr) || !a->dev || !a->ctx) {
        hr = g_fn_d3d11_create(NULL, second, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               fls, 2, D3D11_SDK_VERSION, &a->dev, NULL, &a->ctx);
    }
    if (FAILED(hr) || !a->dev || !a->ctx) return 0;

    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(a->dev->lpVtbl->QueryInterface(a->dev, &WGC_IID_ID3D10Multithread, (void **)&mt)) && mt) {
        mt->lpVtbl->SetMultithreadProtected(mt, TRUE);
        mt->lpVtbl->Release(mt);
    }
    a->ok = 1;
    return 0;
}

int rs_wgc_session_open(RsWgcSession **out_sess, HWND hwnd, int include_cursor,
                        int max_buffers, int prefer_warp, int *out_w, int *out_h, int *out_is_hdr) {
    if (!out_sess || !hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return 0;
    *out_sess = NULL;

    RsWgcSession *s = (RsWgcSession *)calloc(1, sizeof(RsWgcSession));
    if (!s) return 0;
    s->hwnd = hwnd;
    s->max_buffers = (max_buffers >= 1 && max_buffers <= 4) ? max_buffers : 2;

    // Initialize WinRT MTA once per process (never torn down mid-process while WGC callbacks drain)
    if (!ensure_winrt_mta()) {
        free(s);
        return 0;
    }

    // Kick off pure-D3D11 device creation in parallel with WinRT factory + CreateForWindow (~10-12ms savings!)
    WgcDevInitArgs dargs;
    ZeroMemory(&dargs, sizeof(dargs));
    dargs.prefer_warp = prefer_warp;
    HANDLE h_dev_thread = CreateThread(NULL, 0, wgc_dev_init_thread, &dargs, 0, NULL);
    if (!h_dev_thread) {
        wgc_dev_init_thread(&dargs);
    }

    // 0.03 ms HDR check via QueryDisplayConfig (avoids 13ms DXGI adapter enum!)
    HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    float sdr_scale = 3.0f;
    s->is_hdr = rs_hdr_query_monitor(hmon, &sdr_scale);
    if (s->is_hdr) {
        s->pixel_fmt = DirectXPixelFormat_R16G16B16A16Float;
        s->hdr_lut = rs_hdr_get_fp16_lut(sdr_scale);
    } else {
        s->pixel_fmt = DirectXPixelFormat_B8G8R8A8UIntNormalized;
    }

    // Create GraphicsCaptureItem for target HWND + fetch FramePool factory concurrently with D3D11 init
    HSTRING hs_item = wgc_make_hs(L"Windows.Graphics.Capture.GraphicsCaptureItem");
    RsIGraphicsCaptureItemInterop *interop = NULL;
    HRESULT hr = RoGetActivationFactory(hs_item, &WGC_IID_IGraphicsCaptureItemInterop, (void **)&interop);
    WindowsDeleteString(hs_item);
    if (SUCCEEDED(hr) && interop) {
        hr = interop->lpVtbl->CreateForWindow(interop, hwnd, &WGC_IID_IGraphicsCaptureItem, (void **)&s->item);
        interop->lpVtbl->Release(interop);
    }

    struct __x_ABI_CWindows_CGraphics_CSizeInt32 isz = { 0, 0 };
    if (SUCCEEDED(hr) && s->item) {
        hr = s->item->lpVtbl->get_Size(s->item, &isz);
    }

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 *pool_stat2 = NULL;
    if (SUCCEEDED(hr) && s->item && isz.Width > 0 && isz.Height > 0) {
        HSTRING hs_pool = wgc_make_hs(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
        hr = RoGetActivationFactory(hs_pool, &WGC_IID_IDirect3D11CaptureFramePoolStatics2, (void **)&pool_stat2);
        WindowsDeleteString(hs_pool);
    }

    // Join parallel D3D11 device init thread and wrap into WinRT IDirect3DDevice on the initialized thread
    if (h_dev_thread) {
        WaitForSingleObject(h_dev_thread, INFINITE);
        CloseHandle(h_dev_thread);
    }
    s->dev = dargs.dev;
    s->ctx = dargs.ctx;

    if (dargs.ok && SUCCEEDED(hr) && s->item && pool_stat2 && isz.Width > 0 && isz.Height > 0) {
        IDXGIDevice *dxgi_dev = NULL;
        if (SUCCEEDED(s->dev->lpVtbl->QueryInterface(s->dev, &WGC_IID_IDXGIDevice, (void **)&dxgi_dev)) && dxgi_dev) {
            IInspectable *insp = NULL;
            if (SUCCEEDED(g_fn_create_winrt_dev(dxgi_dev, &insp)) && insp) {
                insp->lpVtbl->QueryInterface(insp, &WGC_IID_IDirect3DDevice, (void **)&s->winrt_dev);
                insp->lpVtbl->Release(insp);
            }
            dxgi_dev->lpVtbl->Release(dxgi_dev);
        }
    }

    if (!s->winrt_dev || FAILED(hr) || !s->item || !pool_stat2 || isz.Width <= 0 || isz.Height <= 0) {
        if (pool_stat2) pool_stat2->lpVtbl->Release(pool_stat2);
        rs_wgc_session_close(s);
        return 0;
    }

    s->pool_w = isz.Width;
    s->pool_h = isz.Height;

    hr = pool_stat2->lpVtbl->CreateFreeThreaded(pool_stat2, s->winrt_dev, s->pixel_fmt,
                                                s->max_buffers, isz, &s->pool);
    if ((FAILED(hr) || !s->pool) && s->is_hdr) {
        // Some older drivers/OS builds may reject FP16 WGC pools; fall back cleanly to BGRA8
        s->is_hdr = 0;
        s->pixel_fmt = DirectXPixelFormat_B8G8R8A8UIntNormalized;
        hr = pool_stat2->lpVtbl->CreateFreeThreaded(pool_stat2, s->winrt_dev, s->pixel_fmt,
                                                    s->max_buffers, isz, &s->pool);
    }
    pool_stat2->lpVtbl->Release(pool_stat2);
    if (FAILED(hr) || !s->pool) {
        rs_wgc_session_close(s);
        return 0;
    }

    s->h_frame_ev = CreateEventW(NULL, FALSE, FALSE, NULL); // auto-reset
    if (!s->h_frame_ev) {
        rs_wgc_session_close(s);
        return 0;
    }

    s->fh = wgc_fh_create(s->h_frame_ev);
    if (!s->fh) {
        rs_wgc_session_close(s);
        return 0;
    }

    hr = s->pool->lpVtbl->add_FrameArrived(
        s->pool,
        (__FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *)s->fh,
        &s->fh_token);
    if (FAILED(hr)) {
        rs_wgc_session_close(s);
        return 0;
    }
    s->fh_registered = 1;

    // Register Item.Closed handler for streaming video sessions (max_buffers > 1)
    if (s->max_buffers > 1) {
        s->h_closed_ev = CreateEventW(NULL, TRUE, FALSE, NULL); // manual-reset
        if (s->h_closed_ev) {
            s->ch = wgc_ch_create(s->h_closed_ev);
            if (s->ch && SUCCEEDED(s->item->lpVtbl->add_Closed(
                    s->item,
                    (__FITypedEventHandler_2_Windows__CGraphics__CCapture__CGraphicsCaptureItem_IInspectable *)s->ch,
                    &s->ch_token))) {
                s->ch_registered = 1;
            }
        }
    }

    hr = s->pool->lpVtbl->CreateCaptureSession(s->pool, s->item, &s->session);
    if (FAILED(hr) || !s->session) {
        rs_wgc_session_close(s);
        return 0;
    }

    // Match --cursor setting via IGraphicsCaptureSession2
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession2 *sess2 = NULL;
    if (SUCCEEDED(s->session->lpVtbl->QueryInterface(s->session, &WGC_IID_IGraphicsCaptureSession2, (void **)&sess2)) && sess2) {
        sess2->lpVtbl->put_IsCursorCaptureEnabled(sess2, include_cursor ? 1 : 0);
        sess2->lpVtbl->Release(sess2);
    }

    // Disable yellow capture border on Windows 11+ if the OS allows (ignore failure on older OS)
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3 *sess3 = NULL;
    if (SUCCEEDED(s->session->lpVtbl->QueryInterface(s->session, &WGC_IID_IGraphicsCaptureSession3, (void **)&sess3)) && sess3) {
        sess3->lpVtbl->put_IsBorderRequired(sess3, 0);
        sess3->lpVtbl->Release(sess3);
    }

    hr = s->session->lpVtbl->StartCapture(s->session);
    if (FAILED(hr)) {
        rs_wgc_session_close(s);
        return 0;
    }

    int cw = isz.Width, ch = isz.Height;
    rs_wgc_compute_window_crop(hwnd, isz.Width, isz.Height, NULL, NULL, &cw, &ch);
    if (out_w) *out_w = cw;
    if (out_h) *out_h = ch;
    if (out_is_hdr) *out_is_hdr = s->is_hdr;
    *out_sess = s;
    return 1;
}

static int wgc_ensure_staging(RsWgcSession *s, UINT w, UINT h, DXGI_FORMAT fmt) {
    if (s->stg && s->stg_w == w && s->stg_h == h && s->stg_fmt == fmt) return 1;
    if (s->stg) { s->stg->lpVtbl->Release(s->stg); s->stg = NULL; }
    D3D11_TEXTURE2D_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = fmt;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(s->dev->lpVtbl->CreateTexture2D(s->dev, &sd, NULL, &s->stg)) || !s->stg) {
        return 0;
    }
    s->stg_w = w;
    s->stg_h = h;
    s->stg_fmt = fmt;
    return 1;
}

static int wgc_wait_and_pop_latest_frame(RsWgcSession *s, uint32_t timeout_ms,
                                         __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame **out_frame) {
    *out_frame = NULL;
    if ((s->h_closed_ev && WaitForSingleObject(s->h_closed_ev, 0) == WAIT_OBJECT_0) ||
        !IsWindow(s->hwnd) || IsIconic(s->hwnd)) {
        return -1;
    }

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
    HRESULT hr = s->pool->lpVtbl->TryGetNextFrame(s->pool, &frame);
    if (FAILED(hr)) return -1;

    if (!frame) {
        if (timeout_ms == 0) return 0;
        ULONGLONG start = GetTickCount64();
        while (!frame) {
            ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= (ULONGLONG)timeout_ms) return 0;
            DWORD rem = (DWORD)((ULONGLONG)timeout_ms - elapsed);
            DWORD wr;
            if (s->h_closed_ev) {
                HANDLE waits[2] = { s->h_frame_ev, s->h_closed_ev };
                wr = WaitForMultipleObjects(2, waits, FALSE, rem);
                if (wr == WAIT_OBJECT_0 + 1) return -1;
            } else {
                wr = WaitForSingleObject(s->h_frame_ev, rem);
            }
            if (wr != WAIT_OBJECT_0) return 0;
            if (!IsWindow(s->hwnd) || IsIconic(s->hwnd)) return -1;
            hr = s->pool->lpVtbl->TryGetNextFrame(s->pool, &frame);
            if (FAILED(hr)) return -1;
        }
    }

    // Drain any queued older frames so we always keep the freshest frame and keep the pool responsive
    for (;;) {
        __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *next = NULL;
        if (FAILED(s->pool->lpVtbl->TryGetNextFrame(s->pool, &next)) || !next) break;
        wgc_close_obj(frame);
        frame->lpVtbl->Release(frame);
        frame = next;
    }

    *out_frame = frame;
    return 1;
}

int rs_wgc_session_grab_bgra(RsWgcSession *s, uint8_t *dst_bgra, int dst_w, int dst_h, uint32_t timeout_ms) {
    if (!s || !dst_bgra || dst_w <= 0 || dst_h <= 0) return -1;

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
    int pop = wgc_wait_and_pop_latest_frame(s, timeout_ms, &frame);
    if (pop <= 0) return pop;

    struct __x_ABI_CWindows_CGraphics_CSizeInt32 csz = { 0, 0 };
    frame->lpVtbl->get_ContentSize(frame, &csz);

    __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface *surf = NULL;
    int result = -1;
    if (SUCCEEDED(frame->lpVtbl->get_Surface(frame, &surf)) && surf) {
        RsIDirect3DDxgiInterfaceAccess *access = NULL;
        if (SUCCEEDED(surf->lpVtbl->QueryInterface(surf, &WGC_IID_IDirect3DDxgiInterfaceAccess, (void **)&access)) && access) {
            ID3D11Texture2D *tex = NULL;
            if (SUCCEEDED(access->lpVtbl->GetInterface(access, &WGC_IID_ID3D11Texture2D, (void **)&tex)) && tex) {
                D3D11_TEXTURE2D_DESC td;
                tex->lpVtbl->GetDesc(tex, &td);

                int eff_w = (csz.Width > 0 && (UINT)csz.Width <= td.Width) ? csz.Width : (int)td.Width;
                int eff_h = (csz.Height > 0 && (UINT)csz.Height <= td.Height) ? csz.Height : (int)td.Height;
                int cx = 0, cy = 0, cw = eff_w, ch = eff_h;
                rs_wgc_compute_window_crop(s->hwnd, eff_w, eff_h, &cx, &cy, &cw, &ch);

                int copy_w = (cw < dst_w) ? cw : dst_w;
                int copy_h = (ch < dst_h) ? ch : dst_h;
                if (copy_w > 0 && copy_h > 0 && wgc_ensure_staging(s, (UINT)copy_w, (UINT)copy_h, td.Format)) {
                    D3D11_BOX box;
                    box.left = (UINT)cx;
                    box.top = (UINT)cy;
                    box.front = 0;
                    box.right = (UINT)(cx + copy_w);
                    box.bottom = (UINT)(cy + copy_h);
                    box.back = 1;
                    s->ctx->lpVtbl->CopySubresourceRegion(
                        s->ctx, (ID3D11Resource *)s->stg, 0, 0, 0, 0, (ID3D11Resource *)tex, 0, &box);

                    D3D11_MAPPED_SUBRESOURCE map;
                    if (SUCCEEDED(s->ctx->lpVtbl->Map(s->ctx, (ID3D11Resource *)s->stg, 0, D3D11_MAP_READ, 0, &map))) {
                        if (copy_w < dst_w || copy_h < dst_h) {
                            memset(dst_bgra, 0, (size_t)dst_w * (size_t)dst_h * 4);
                        }
                        size_t dst_stride = (size_t)dst_w * 4;
                        size_t row_bytes = (size_t)copy_w * 4;
                        if (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM || td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
                            if (copy_w == dst_w && (size_t)map.RowPitch == dst_stride) {
                                memcpy(dst_bgra, map.pData, dst_stride * (size_t)copy_h);
                            } else {
                                for (int y = 0; y < copy_h; y++) {
                                    memcpy(dst_bgra + (size_t)y * dst_stride,
                                           (const uint8_t *)map.pData + (size_t)y * (size_t)map.RowPitch,
                                           row_bytes);
                                }
                            }
                            result = 1;
                        } else if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                            const uint8_t *lut = s->hdr_lut ? s->hdr_lut : rs_hdr_get_fp16_lut(3.0f);
                            for (int y = 0; y < copy_h; y++) {
                                const uint16_t *sr = (const uint16_t *)((const uint8_t *)map.pData + (size_t)y * (size_t)map.RowPitch);
                                uint8_t *dr = dst_bgra + (size_t)y * dst_stride;
                                for (int x = 0; x < copy_w; x++) {
                                    const uint16_t *hp = sr + (size_t)x * 4;
                                    dr[x * 4 + 2] = lut[hp[0]];
                                    dr[x * 4 + 1] = lut[hp[1]];
                                    dr[x * 4 + 0] = lut[hp[2]];
                                    dr[x * 4 + 3] = 255;
                                }
                            }
                            result = 1;
                        }
                        s->ctx->lpVtbl->Unmap(s->ctx, (ID3D11Resource *)s->stg, 0);
                    }
                }
                tex->lpVtbl->Release(tex);
            }
            access->lpVtbl->Release(access);
        }
        surf->lpVtbl->Release(surf);
    }

    wgc_close_obj(frame);
    frame->lpVtbl->Release(frame);

    // Handle live window resize cleanly
    if (csz.Width > 0 && csz.Height > 0 && (csz.Width != s->pool_w || csz.Height != s->pool_h)) {
        if (SUCCEEDED(s->pool->lpVtbl->Recreate(s->pool, s->winrt_dev, s->pixel_fmt, s->max_buffers, csz))) {
            s->pool_w = csz.Width;
            s->pool_h = csz.Height;
        }
    }
    return result;
}

// ============================================================================
// Single-Shot Per-Window Capture via WGC (Zero Extra Copy -> Direct RGBA8!)
// ============================================================================
struct RsWgcMapped {
    RsWgcSession *sess;
    const uint8_t *data;
    size_t        pitch;
    uint32_t      w;
    uint32_t      h;
    DXGI_FORMAT   fmt;
};

RsWgcMapped *rs_wgc_capture_window_mapped(HWND hwnd, int include_cursor,
                                          uint32_t *out_w, uint32_t *out_h) {
    if (!out_w || !out_h) return NULL;
    *out_w = 0; *out_h = 0;

    RsWgcSession *s = NULL;
    // Prefer WARP for single-shot: 13ms init vs ~240ms NVIDIA hardware D3D11 cold init!
    if (!rs_wgc_session_open(&s, hwnd, include_cursor, 1, 1, NULL, NULL, NULL) || !s) {
        return NULL;
    }

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
    int pop = wgc_wait_and_pop_latest_frame(s, 500, &frame);
    RsWgcMapped *mapped = NULL;

    if (pop == 1 && frame) {
        struct __x_ABI_CWindows_CGraphics_CSizeInt32 csz = { 0, 0 };
        frame->lpVtbl->get_ContentSize(frame, &csz);

        __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface *surf = NULL;
        if (SUCCEEDED(frame->lpVtbl->get_Surface(frame, &surf)) && surf) {
            RsIDirect3DDxgiInterfaceAccess *access = NULL;
            if (SUCCEEDED(surf->lpVtbl->QueryInterface(surf, &WGC_IID_IDirect3DDxgiInterfaceAccess, (void **)&access)) && access) {
                ID3D11Texture2D *tex = NULL;
                if (SUCCEEDED(access->lpVtbl->GetInterface(access, &WGC_IID_ID3D11Texture2D, (void **)&tex)) && tex) {
                    D3D11_TEXTURE2D_DESC td;
                    tex->lpVtbl->GetDesc(tex, &td);

                    int eff_w = (csz.Width > 0 && (UINT)csz.Width <= td.Width) ? csz.Width : (int)td.Width;
                    int eff_h = (csz.Height > 0 && (UINT)csz.Height <= td.Height) ? csz.Height : (int)td.Height;
                    int cx = 0, cy = 0, cw = eff_w, ch = eff_h;
                    rs_wgc_compute_window_crop(hwnd, eff_w, eff_h, &cx, &cy, &cw, &ch);

                    if (cw > 0 && ch > 0 &&
                        (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                         td.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                         td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
                        wgc_ensure_staging(s, (UINT)cw, (UINT)ch, td.Format)) {
                        D3D11_BOX box;
                        box.left = (UINT)cx;
                        box.top = (UINT)cy;
                        box.front = 0;
                        box.right = (UINT)(cx + cw);
                        box.bottom = (UINT)(cy + ch);
                        box.back = 1;
                        s->ctx->lpVtbl->CopySubresourceRegion(
                            s->ctx, (ID3D11Resource *)s->stg, 0, 0, 0, 0, (ID3D11Resource *)tex, 0, &box);

                        D3D11_MAPPED_SUBRESOURCE map;
                        if (SUCCEEDED(s->ctx->lpVtbl->Map(s->ctx, (ID3D11Resource *)s->stg, 0, D3D11_MAP_READ, 0, &map))) {
                            mapped = (RsWgcMapped *)calloc(1, sizeof(RsWgcMapped));
                            if (mapped) {
                                mapped->sess = s;
                                mapped->data = (const uint8_t *)map.pData;
                                mapped->pitch = (size_t)map.RowPitch;
                                mapped->w = (uint32_t)cw;
                                mapped->h = (uint32_t)ch;
                                mapped->fmt = td.Format;
                                *out_w = (uint32_t)cw;
                                *out_h = (uint32_t)ch;
                            } else {
                                s->ctx->lpVtbl->Unmap(s->ctx, (ID3D11Resource *)s->stg, 0);
                            }
                        }
                    }
                    tex->lpVtbl->Release(tex);
                }
                access->lpVtbl->Release(access);
            }
            surf->lpVtbl->Release(surf);
        }
        wgc_close_obj(frame);
        frame->lpVtbl->Release(frame);
    }

    if (!mapped) {
        rs_wgc_session_close(s);
    }
    return mapped;
}

int rs_wgc_mapped_client_is_uniform(RsWgcMapped *m) {
    if (!m || !m->data || m->w < 16 || m->h < 16) return 1;
    int x0 = (int)((m->w * 15u) / 100u);
    int x1 = (int)((m->w * 85u) / 100u);
    int y0 = (int)((m->h * 20u) / 100u);
    int y1 = (int)((m->h * 85u) / 100u);
    if (x1 <= x0 || y1 <= y0) { x0 = 0; y0 = 0; x1 = (int)m->w; y1 = (int)m->h; }
    int sx = (x1 - x0) / 16; if (sx < 1) sx = 1;
    int sy = (y1 - y0) / 16; if (sy < 1) sy = 1;

    if (m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM || m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        uint32_t first = 0;
        int have = 0;
        for (int y = y0; y < y1; y += sy) {
            const uint32_t *row = (const uint32_t *)(m->data + (size_t)y * m->pitch);
            for (int x = x0; x < x1; x += sx) {
                uint32_t p = row[x] & 0x00FFFFFFu;
                if (!have) { first = p; have = 1; }
                else if (p != first) return 0;
            }
        }
        return 1;
    }
    if (m->fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        uint64_t first = 0;
        int have = 0;
        for (int y = y0; y < y1; y += sy) {
            const uint64_t *row = (const uint64_t *)(m->data + (size_t)y * m->pitch);
            for (int x = x0; x < x1; x += sx) {
                uint64_t p = row[x];
                if (!have) { first = p; have = 1; }
                else if (p != first) return 0;
            }
        }
        return 1;
    }
    return 0;
}

size_t rs_wgc_mapped_copy_rgba(RsWgcMapped *m, uint8_t *dst_rgba, size_t dst_cap) {
    if (!m || !m->data || !dst_rgba) return 0;
    size_t total = (size_t)m->w * (size_t)m->h * 4;
    if (dst_cap < total) return 0;
    if (m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM || m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        rs_bgra_to_rgba_rows(m->data, m->pitch, dst_rgba, (int)m->w, (int)m->h);
        return total;
    }
    if (m->fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        const uint8_t *lut = (m->sess && m->sess->hdr_lut) ? m->sess->hdr_lut : rs_hdr_get_fp16_lut(3.0f);
        convert_fp16_rows(m->data, m->pitch, dst_rgba, (int)m->w, (int)m->h, 1, lut);
        return total;
    }
    return 0;
}

void rs_wgc_mapped_free(RsWgcMapped *m) {
    if (!m) return;
    if (m->sess) {
        if (m->sess->ctx && m->sess->stg) {
            m->sess->ctx->lpVtbl->Unmap(m->sess->ctx, (ID3D11Resource *)m->sess->stg, 0);
        }
        rs_wgc_session_close(m->sess);
    }
    free(m);
}

int rs_wgc_capture_window_rgba(HWND hwnd, int include_cursor,
                               uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h) {
    if (!out_rgba || !out_w || !out_h) return 0;
    *out_rgba = NULL; *out_w = 0; *out_h = 0;
    uint32_t cw = 0, ch = 0;
    RsWgcMapped *m = rs_wgc_capture_window_mapped(hwnd, include_cursor, &cw, &ch);
    if (!m) return 0;
    size_t total = (size_t)cw * (size_t)ch * 4;
    uint8_t *rgba = (uint8_t *)malloc(total);
    int ok = 0;
    if (rgba && rs_wgc_mapped_copy_rgba(m, rgba, total) == total) {
        *out_rgba = rgba;
        *out_w = cw;
        *out_h = ch;
        ok = 1;
    } else {
        free(rgba);
    }
    rs_wgc_mapped_free(m);
    return ok;
}

// ============================================================================
// PrintWindow (PW_RENDERFULLCONTENT) Fallback for Screenshots & Video
// ============================================================================
static const uint32_t PW_SENTINEL = 0x00DEADBEu;

static void fill_sentinel_u32(uint8_t *buf, size_t n_pixels) {
    uint32_t *p = (uint32_t *)buf;
    for (size_t i = 0; i < n_pixels; i++) p[i] = PW_SENTINEL;
}

static int buffer_touched_from_sentinel(const uint8_t *buf, int full_w, int cx, int cy, int cw, int ch) {
    int step_y = ch > 64 ? (ch / 32) : 1;
    int step_x = cw > 64 ? (cw / 32) : 1;
    for (int y = cy; y < cy + ch; y += step_y) {
        const uint32_t *row = (const uint32_t *)(buf + (size_t)y * (size_t)full_w * 4);
        for (int x = cx; x < cx + cw; x += step_x) {
            if (row[x] != PW_SENTINEL) return 1;
        }
    }
    return 0;
}

static void draw_cursor_into_window_dc(HDC mem, int origin_x, int origin_y, int w, int h) {
    CURSORINFO ci;
    ZeroMemory(&ci, sizeof(ci));
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;
    int rx = ci.ptScreenPos.x - origin_x;
    int ry = ci.ptScreenPos.y - origin_y;
    if (rx < -64 || ry < -64 || rx > w + 64 || ry > h + 64) return;
    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    int hx = 0, hy = 0;
    if (GetIconInfo(ci.hCursor, &ii)) {
        hx = (int)ii.xHotspot;
        hy = (int)ii.yHotspot;
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
    }
    DrawIconEx(mem, rx - hx, ry - hy, ci.hCursor, 0, 0, 0, NULL, DI_NORMAL | DI_COMPAT);
}

int rs_printwindow_capture_window_rgba(HWND hwnd, int include_cursor,
                                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h) {
    if (!out_rgba || !out_w || !out_h || !hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return 0;
    *out_rgba = NULL; *out_w = 0; *out_h = 0;

    RECT ext, wr;
    if (!rs_get_window_frame_rect(hwnd, &ext, &wr)) return 0;
    int wr_w = wr.right - wr.left;
    int wr_h = wr.bottom - wr.top;
    if (wr_w <= 0 || wr_h <= 0) return 0;

    HDC scr = GetDC(NULL);
    if (!scr) return 0;
    HDC mem = CreateCompatibleDC(scr);
    if (!mem) { ReleaseDC(NULL, scr); return 0; }

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = wr_w;
    bmi.bmiHeader.biHeight = -wr_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    uint8_t *bits = NULL;
    HBITMAP dib = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(mem);
        ReleaseDC(NULL, scr);
        return 0;
    }

    HGDIOBJ old = SelectObject(mem, dib);
    fill_sentinel_u32(bits, (size_t)wr_w * (size_t)wr_h);

    BOOL ok_pw = PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT);
    GdiFlush();

    int cx = 0, cy = 0, cw = wr_w, ch = wr_h;
    if (ext.left >= wr.left && ext.top >= wr.top && ext.right <= wr.right && ext.bottom <= wr.bottom &&
        (ext.right - ext.left) > 0 && (ext.bottom - ext.top) > 0) {
        cx = ext.left - wr.left;
        cy = ext.top - wr.top;
        cw = ext.right - ext.left;
        ch = ext.bottom - ext.top;
    }

    int touched = ok_pw && buffer_touched_from_sentinel(bits, wr_w, cx, cy, cw, ch);
    if (!touched) {
        // Fallback to classic WM_PRINT for legacy GDI or locked/disconnected surfaces
        fill_sentinel_u32(bits, (size_t)wr_w * (size_t)wr_h);
        ok_pw = PrintWindow(hwnd, mem, 0);
        GdiFlush();
        touched = ok_pw && buffer_touched_from_sentinel(bits, wr_w, cx, cy, cw, ch);
    }

    int ok = 0;
    if (touched) {
        if (include_cursor) {
            draw_cursor_into_window_dc(mem, wr.left, wr.top, wr_w, wr_h);
            GdiFlush();
        }
        uint8_t *rgba = (uint8_t *)malloc((size_t)cw * (size_t)ch * 4);
        if (rgba) {
            const uint8_t *crop_src = bits + ((size_t)cy * (size_t)wr_w + (size_t)cx) * 4;
            rs_bgra_to_rgba_rows(crop_src, (size_t)wr_w * 4, rgba, cw, ch);
            *out_rgba = rgba;
            *out_w = (uint32_t)cw;
            *out_h = (uint32_t)ch;
            ok = 1;
        }
    }

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);
    return ok;
}

void rs_printwin_ctx_init(RsPrintWinCtx *ctx) {
    if (ctx) ZeroMemory(ctx, sizeof(*ctx));
}

void rs_printwin_ctx_close(RsPrintWinCtx *ctx) {
    if (!ctx) return;
    if (ctx->mem_dc && ctx->old_bmp) SelectObject(ctx->mem_dc, ctx->old_bmp);
    if (ctx->dib) DeleteObject(ctx->dib);
    if (ctx->mem_dc) DeleteDC(ctx->mem_dc);
    ZeroMemory(ctx, sizeof(*ctx));
}

int rs_printwin_ctx_grab_bgra(RsPrintWinCtx *ctx, HWND hwnd, uint8_t *dst_bgra, int dst_w, int dst_h) {
    if (!ctx || !dst_bgra || dst_w <= 0 || dst_h <= 0 || !hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return 0;

    RECT ext, wr;
    if (!rs_get_window_frame_rect(hwnd, &ext, &wr)) return 0;
    int wr_w = wr.right - wr.left;
    int wr_h = wr.bottom - wr.top;
    if (wr_w <= 0 || wr_h <= 0) return 0;

    if (!ctx->mem_dc || !ctx->dib || ctx->dib_w != wr_w || ctx->dib_h != wr_h) {
        rs_printwin_ctx_close(ctx);
        HDC scr = GetDC(NULL);
        if (!scr) return 0;
        ctx->mem_dc = CreateCompatibleDC(scr);
        ReleaseDC(NULL, scr);
        if (!ctx->mem_dc) return 0;

        BITMAPINFO bmi;
        ZeroMemory(&bmi, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = wr_w;
        bmi.bmiHeader.biHeight = -wr_h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        ctx->dib = CreateDIBSection(ctx->mem_dc, &bmi, DIB_RGB_COLORS, (void **)&ctx->bits, NULL, 0);
        if (!ctx->dib || !ctx->bits) {
            rs_printwin_ctx_close(ctx);
            return 0;
        }
        ctx->old_bmp = SelectObject(ctx->mem_dc, ctx->dib);
        ctx->dib_w = wr_w;
        ctx->dib_h = wr_h;
    }

    fill_sentinel_u32(ctx->bits, (size_t)wr_w * (size_t)wr_h);
    BOOL ok_pw = PrintWindow(hwnd, ctx->mem_dc, PW_RENDERFULLCONTENT);
    GdiFlush();

    int cx = 0, cy = 0, cw = wr_w, ch = wr_h;
    if (ext.left >= wr.left && ext.top >= wr.top && ext.right <= wr.right && ext.bottom <= wr.bottom &&
        (ext.right - ext.left) > 0 && (ext.bottom - ext.top) > 0) {
        cx = ext.left - wr.left;
        cy = ext.top - wr.top;
        cw = ext.right - ext.left;
        ch = ext.bottom - ext.top;
    }
    if (!ok_pw || !buffer_touched_from_sentinel(ctx->bits, wr_w, cx, cy, cw, ch)) {
        return 0;
    }

    int copy_w = (cw < dst_w) ? cw : dst_w;
    int copy_h = (ch < dst_h) ? ch : dst_h;
    if (copy_w < dst_w || copy_h < dst_h) {
        memset(dst_bgra, 0, (size_t)dst_w * (size_t)dst_h * 4);
    }
    size_t src_stride = (size_t)wr_w * 4;
    size_t dst_stride = (size_t)dst_w * 4;
    size_t row_bytes  = (size_t)copy_w * 4;
    for (int y = 0; y < copy_h; y++) {
        memcpy(dst_bgra + (size_t)y * dst_stride,
               ctx->bits + (size_t)(cy + y) * src_stride + (size_t)cx * 4,
               row_bytes);
    }
    return 1;
}
