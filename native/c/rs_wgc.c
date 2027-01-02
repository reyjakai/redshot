// rs_wgc.c — Unified Per-Window Capture Engine:
//   - Windows.Graphics.Capture (CreateForWindow, borderless Win11, HDR FP16 LUT)
//   - Dense Interior Near-Uniform Blank-Frame & Z-Order Occlusion Detection
//   - Warm Persistent Idle-Timeout Capture Daemon (Reuses D3D11 Device, WinRT Factories & WGC Sessions)
//   - PrintWindow (PW_RENDERFULLCONTENT + legacy WM_PRINT) Fallback for Shots & Video

#include "rs_wgc.h"
#include "rs_native.h"
#include "rs_png.h"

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
#include <stdio.h>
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

static void wgc_wide_to_utf8(const wchar_t *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL);
    if (n <= 0) dst[0] = '\0';
    dst[cap - 1] = '\0';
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
// Window Bounds, Crop, Z-Order Occlusion & Blank-Frame Detection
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

int rs_is_rect_completely_offscreen(const RECT *ext) {
    if (!ext) return 1;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vr = vx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vb = vy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vr <= vx || vb <= vy) return 1;
    int ix0 = ext->left > vx ? ext->left : vx;
    int iy0 = ext->top  > vy ? ext->top  : vy;
    int ix1 = ext->right < vr ? ext->right : vr;
    int iy1 = ext->bottom < vb ? ext->bottom : vb;
    return (ix1 <= ix0 || iy1 <= iy0) ? 1 : 0;
}

int rs_is_session_locked_or_disconnected(void) {
    HMODULE hwts = LoadLibraryW(L"wtsapi32.dll");
    if (hwts) {
        typedef BOOL (WINAPI *PFN_WTSQuery)(HANDLE, DWORD, int, LPWSTR *, DWORD *);
        typedef void (WINAPI *PFN_WTSFree)(PVOID);
        PFN_WTSQuery fn_q = (PFN_WTSQuery)GetProcAddress(hwts, "WTSQuerySessionInformationW");
        PFN_WTSFree  fn_f = (PFN_WTSFree)GetProcAddress(hwts, "WTSFreeMemory");
        if (fn_q && fn_f) {
            LPWSTR buf = NULL;
            DWORD blen = 0;
            if (fn_q(NULL, (DWORD)-1 /* WTS_CURRENT_SESSION */, 8 /* WTSConnectState */, &buf, &blen) &&
                buf && blen >= sizeof(int)) {
                int st = *(const int *)buf;
                fn_f(buf);
                if (st == 4 /* WTSDisconnected */) {
                    FreeLibrary(hwts);
                    return 1;
                }
            }
        }
        FreeLibrary(hwts);
    }
    HDESK hdesk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!hdesk) return 1;
    CloseDesktop(hdesk);
    return 0;
}

// Returns 1 if >5% of the window's frame area is occluded by opaque windows above it in Z-order
// (or off the virtual desktop); returns 0 if >=95% of the window is directly visible on screen.
int rs_is_window_covered(HWND hwnd, const RECT *ext) {
    if (!hwnd || !ext) return 1;
    int64_t tw = (int64_t)ext->right - ext->left;
    int64_t th = (int64_t)ext->bottom - ext->top;
    if (tw <= 0 || th <= 0) return 1;
    int64_t total_area = tw * th;

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vr = vx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vb = vy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    RECT vis = *ext;
    if (vis.left < vx) vis.left = vx;
    if (vis.top < vy) vis.top = vy;
    if (vis.right > vr) vis.right = vr;
    if (vis.bottom > vb) vis.bottom = vb;
    if (vis.right <= vis.left || vis.bottom <= vis.top) return 1;

    HRGN rgn = CreateRectRgnIndirect(&vis);
    if (!rgn) return 0;

    for (HWND w = GetWindow(hwnd, GW_HWNDPREV); w != NULL; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w) || IsIconic(w)) continue;
        DWORD cl = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(w, 14 /* DWMWA_CLOAKED */, &cl, sizeof(cl))) && cl != 0) {
            continue;
        }
        LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        // Skip click-through layered overlays (e.g. cursor overlays / screen HUDs)
        if ((ex & WS_EX_LAYERED) && (ex & WS_EX_TRANSPARENT)) continue;
        if (ex & WS_EX_LAYERED) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(w, NULL, &alpha, &flags) &&
                (flags & LWA_ALPHA) && alpha < 200) {
                continue;
            }
        }
        RECT wr;
        if (!rs_get_window_frame_rect(w, &wr, NULL)) continue;
        if ((wr.right - wr.left) < 16 || (wr.bottom - wr.top) < 16) continue;
        if (wr.right <= vis.left || wr.left >= vis.right ||
            wr.bottom <= vis.top || wr.top >= vis.bottom) {
            continue;
        }
        HRGN oc = CreateRectRgnIndirect(&wr);
        if (oc) {
            int res = CombineRgn(rgn, rgn, oc, RGN_DIFF);
            DeleteObject(oc);
            if (res == NULLREGION) {
                DeleteObject(rgn);
                return 1; // 100% occluded
            }
        }
    }

    int64_t uncovered_area = 0;
    DWORD sz = GetRegionData(rgn, 0, NULL);
    if (sz > 0) {
        RGNDATA *rd = (RGNDATA *)malloc(sz);
        if (rd) {
            if (GetRegionData(rgn, sz, rd) == sz) {
                const RECT *rects = (const RECT *)rd->Buffer;
                for (DWORD i = 0; i < rd->rdh.nCount; i++) {
                    int64_t rw = (int64_t)rects[i].right - rects[i].left;
                    int64_t rh = (int64_t)rects[i].bottom - rects[i].top;
                    if (rw > 0 && rh > 0) uncovered_area += rw * rh;
                }
            }
            free(rd);
        }
    }
    DeleteObject(rgn);
    return (uncovered_area * 100 < total_area * 95) ? 1 : 0;
}

static inline void read_sample_rgb(const uint8_t *data, size_t pitch, int x, int y,
                                   int fmt_kind, const uint8_t *hdr_lut,
                                   int *r, int *g, int *b) {
    if (fmt_kind == RS_PNG_FMT_FP16_LUT && hdr_lut) {
        const uint16_t *p = (const uint16_t *)(data + (size_t)y * pitch) + (size_t)x * 4;
        *r = hdr_lut[p[0]];
        *g = hdr_lut[p[1]];
        *b = hdr_lut[p[2]];
    } else if (fmt_kind == RS_PNG_FMT_BGRA8) {
        const uint8_t *p = data + (size_t)y * pitch + (size_t)x * 4;
        *r = p[2]; *g = p[1]; *b = p[0];
    } else {
        const uint8_t *p = data + (size_t)y * pitch + (size_t)x * 4;
        *r = p[0]; *g = p[1]; *b = p[2];
    }
}

static inline int rgb_near(int r1, int g1, int b1, int r2, int g2, int b2, int tol) {
    return abs(r1 - r2) <= tol && abs(g1 - g2) <= tol && abs(b1 - b2) <= tol;
}

// Checks a dense 48x48 interior grid (excluding titlebar chrome & outer borders).
// Returns 1 if >=99.5% of sampled interior pixels lie within +-6 per channel of the flat background.
int rs_pixels_interior_is_uniform(const uint8_t *data, size_t pitch, int w, int h,
                                  int fmt_kind, const uint8_t *hdr_lut) {
    if (!data || w < 16 || h < 16) return 0;

    int x0 = (w * 3) / 100; if (x0 < 12) x0 = 12;
    int x1 = w - x0;
    int y0 = (h * 6) / 100; if (y0 < 64) y0 = 64;
    if (y0 > h / 3) y0 = h / 3;
    int mb = (h * 3) / 100; if (mb < 8) mb = 8;
    int y1 = h - mb;
    if (x1 <= x0 + 8 || y1 <= y0 + 8) { x0 = 0; y0 = 0; x1 = w; y1 = h; }

    // Majority of 3 interior anchor points avoids false negatives from a single cursor/caret pixel
    int r1, g1, b1, r2, g2, b2, r3, g3, b3;
    read_sample_rgb(data, pitch, (x0 + x1) / 2, (y0 + y1) / 2, fmt_kind, hdr_lut, &r1, &g1, &b1);
    read_sample_rgb(data, pitch, x0 + (x1 - x0) / 4, y0 + (y1 - y0) / 4, fmt_kind, hdr_lut, &r2, &g2, &b2);
    read_sample_rgb(data, pitch, x0 + (3 * (x1 - x0)) / 4, y0 + (3 * (y1 - y0)) / 4, fmt_kind, hdr_lut, &r3, &g3, &b3);

    int ref_r, ref_g, ref_b;
    if (rgb_near(r1, g1, b1, r2, g2, b2, 6) || rgb_near(r1, g1, b1, r3, g3, b3, 6)) {
        ref_r = r1; ref_g = g1; ref_b = b1;
    } else if (rgb_near(r2, g2, b2, r3, g3, b3, 6)) {
        ref_r = r2; ref_g = g2; ref_b = b2;
    } else {
        return 0; // All 3 anchors differ -> clearly non-uniform!
    }

    int sx = (x1 - x0) / 48; if (sx < 1) sx = 1;
    int sy = (y1 - y0) / 48; if (sy < 1) sy = 1;
    int nx = (x1 - x0 + sx - 1) / sx;
    int ny = (y1 - y0 + sy - 1) / sy;
    int max_distinct = (nx * ny) / 200; // <= 0.5% distinct pixels -> near-uniform blank

    int distinct = 0;
    for (int y = y0; y < y1; y += sy) {
        for (int x = x0; x < x1; x += sx) {
            int pr, pg, pb;
            read_sample_rgb(data, pitch, x, y, fmt_kind, hdr_lut, &pr, &pg, &pb);
            if (!rgb_near(pr, pg, pb, ref_r, ref_g, ref_b, 6)) {
                distinct++;
                if (distinct > max_distinct) return 0; // Early exit (< 2us on real windows!)
            }
        }
    }
    return 1;
}

// ============================================================================
// Agile COM Event Handlers for FrameArrived and Item.Closed (Race-Free!)
// ============================================================================
typedef struct {
    const __FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectableVtbl *lpVtbl;
    volatile LONG ref_count;
    volatile LONG active;
    HANDLE        h_event;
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
    wgc_fh_qi, wgc_fh_addref, wgc_fh_release, wgc_fh_invoke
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
    wgc_ch_qi, wgc_ch_addref, wgc_ch_release, wgc_ch_invoke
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
// Persistent Free-Threaded WGC Session (Supports Own OR Borrowed Shared Device)
// ============================================================================
struct RsWgcSession {
    HWND     hwnd;
    int      owns_device;
    int      borderless_ok;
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
    if (s->stg) { s->stg->lpVtbl->Release(s->stg); s->stg = NULL; }

    if (s->owns_device) {
        if (s->winrt_dev) {
            wgc_close_obj(s->winrt_dev);
            s->winrt_dev->lpVtbl->Release(s->winrt_dev);
        }
        if (s->ctx) s->ctx->lpVtbl->Release(s->ctx);
        if (s->dev) s->dev->lpVtbl->Release(s->dev);
    } else {
        if (s->winrt_dev) s->winrt_dev->lpVtbl->Release(s->winrt_dev);
        if (s->ctx) s->ctx->lpVtbl->Release(s->ctx);
        if (s->dev) s->dev->lpVtbl->Release(s->dev);
    }
    s->winrt_dev = NULL; s->ctx = NULL; s->dev = NULL;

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

    // Keep process WinRT MTA alive (avoids intermittent 0xC0000005 while DWM callbacks drain)
    free(s);
}

typedef struct {
    ID3D11Device        *dev;
    ID3D11DeviceContext *ctx;
    int                  prefer_warp;
    int                  strict_driver;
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
    if ((FAILED(hr) || !a->dev || !a->ctx) && !a->strict_driver) {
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

static __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *wgc_wrap_winrt_dev(ID3D11Device *dev) {
    if (!dev || !g_fn_create_winrt_dev) return NULL;
    IDXGIDevice *dxgi_dev = NULL;
    __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *out = NULL;
    if (SUCCEEDED(dev->lpVtbl->QueryInterface(dev, &WGC_IID_IDXGIDevice, (void **)&dxgi_dev)) && dxgi_dev) {
        IInspectable *insp = NULL;
        if (SUCCEEDED(g_fn_create_winrt_dev(dxgi_dev, &insp)) && insp) {
            insp->lpVtbl->QueryInterface(insp, &WGC_IID_IDirect3DDevice, (void **)&out);
            insp->lpVtbl->Release(insp);
        }
        dxgi_dev->lpVtbl->Release(dxgi_dev);
    }
    return out;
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

static int wgc_finish_session_start(RsWgcSession *s,
                                    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 *pool_stat2,
                                    struct __x_ABI_CWindows_CGraphics_CSizeInt32 isz,
                                    int include_cursor, int watch_closed,
                                    int *out_w, int *out_h, int *out_is_hdr) {
    s->pool_w = isz.Width;
    s->pool_h = isz.Height;

    HRESULT hr = pool_stat2->lpVtbl->CreateFreeThreaded(pool_stat2, s->winrt_dev, s->pixel_fmt,
                                                        s->max_buffers, isz, &s->pool);
    if ((FAILED(hr) || !s->pool) && s->is_hdr) {
        s->is_hdr = 0;
        s->pixel_fmt = DirectXPixelFormat_B8G8R8A8UIntNormalized;
        hr = pool_stat2->lpVtbl->CreateFreeThreaded(pool_stat2, s->winrt_dev, s->pixel_fmt,
                                                    s->max_buffers, isz, &s->pool);
    }
    if (FAILED(hr) || !s->pool) return 0;

    s->h_frame_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->h_frame_ev) return 0;
    s->fh = wgc_fh_create(s->h_frame_ev);
    if (!s->fh) return 0;

    hr = s->pool->lpVtbl->add_FrameArrived(
        s->pool,
        (__FITypedEventHandler_2_Windows__CGraphics__CCapture__CDirect3D11CaptureFramePool_IInspectable *)s->fh,
        &s->fh_token);
    if (FAILED(hr)) return 0;
    s->fh_registered = 1;

    if (watch_closed) {
        s->h_closed_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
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
    if (FAILED(hr) || !s->session) return 0;

    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession2 *sess2 = NULL;
    if (SUCCEEDED(s->session->lpVtbl->QueryInterface(s->session, &WGC_IID_IGraphicsCaptureSession2, (void **)&sess2)) && sess2) {
        sess2->lpVtbl->put_IsCursorCaptureEnabled(sess2, include_cursor ? 1 : 0);
        sess2->lpVtbl->Release(sess2);
    }

    s->borderless_ok = 0;
    __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3 *sess3 = NULL;
    if (SUCCEEDED(s->session->lpVtbl->QueryInterface(s->session, &WGC_IID_IGraphicsCaptureSession3, (void **)&sess3)) && sess3) {
        if (SUCCEEDED(sess3->lpVtbl->put_IsBorderRequired(sess3, 0))) {
            s->borderless_ok = 1;
        }
        sess3->lpVtbl->Release(sess3);
    }

    hr = s->session->lpVtbl->StartCapture(s->session);
    if (FAILED(hr)) return 0;

    int cw = isz.Width, ch = isz.Height;
    rs_wgc_compute_window_crop(s->hwnd, isz.Width, isz.Height, NULL, NULL, &cw, &ch);
    if (out_w) *out_w = cw;
    if (out_h) *out_h = ch;
    if (out_is_hdr) *out_is_hdr = s->is_hdr;
    return 1;
}

int rs_wgc_session_open(RsWgcSession **out_sess, HWND hwnd, int include_cursor,
                        int max_buffers, int prefer_warp, int *out_w, int *out_h, int *out_is_hdr) {
    if (!out_sess || !hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return 0;
    *out_sess = NULL;

    RsWgcSession *s = (RsWgcSession *)calloc(1, sizeof(RsWgcSession));
    if (!s) return 0;
    s->hwnd = hwnd;
    s->owns_device = 1;
    s->max_buffers = (max_buffers >= 1 && max_buffers <= 4) ? max_buffers : 2;

    if (!ensure_winrt_mta()) {
        free(s);
        return 0;
    }

    // Parallel D3D11 init alongside WinRT factory lookup + CreateForWindow
    WgcDevInitArgs dargs;
    ZeroMemory(&dargs, sizeof(dargs));
    dargs.prefer_warp = prefer_warp;
    HANDLE h_dev_thread = CreateThread(NULL, 0, wgc_dev_init_thread, &dargs, 0, NULL);
    if (!h_dev_thread) {
        wgc_dev_init_thread(&dargs);
    }

    HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    float sdr_scale = 3.0f;
    s->is_hdr = rs_hdr_query_monitor(hmon, &sdr_scale);
    if (s->is_hdr) {
        s->pixel_fmt = DirectXPixelFormat_R16G16B16A16Float;
        s->hdr_lut = rs_hdr_get_fp16_lut(sdr_scale);
    } else {
        s->pixel_fmt = DirectXPixelFormat_B8G8R8A8UIntNormalized;
    }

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

    if (h_dev_thread) {
        WaitForSingleObject(h_dev_thread, INFINITE);
        CloseHandle(h_dev_thread);
    }
    s->dev = dargs.dev;
    s->ctx = dargs.ctx;

    if (dargs.ok && SUCCEEDED(hr) && s->item && pool_stat2 && isz.Width > 0 && isz.Height > 0) {
        s->winrt_dev = wgc_wrap_winrt_dev(s->dev);
    }

    int ok = 0;
    if (s->winrt_dev && SUCCEEDED(hr) && s->item && pool_stat2 && isz.Width > 0 && isz.Height > 0) {
        ok = wgc_finish_session_start(s, pool_stat2, isz, include_cursor, s->max_buffers > 1,
                                      out_w, out_h, out_is_hdr);
    }
    if (pool_stat2) pool_stat2->lpVtbl->Release(pool_stat2);
    if (!ok) {
        rs_wgc_session_close(s);
        return 0;
    }

    *out_sess = s;
    return 1;
}

static int wgc_session_open_shared(
    RsWgcSession **out_sess, HWND hwnd, int include_cursor, int max_buffers,
    ID3D11Device *shared_dev, ID3D11DeviceContext *shared_ctx,
    __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *shared_winrt_dev,
    RsIGraphicsCaptureItemInterop *shared_interop,
    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 *shared_pool_stat2,
    int *out_w, int *out_h, int *out_is_hdr) {
    if (!out_sess || !hwnd || !IsWindow(hwnd) || IsIconic(hwnd) ||
        !shared_dev || !shared_ctx || !shared_winrt_dev || !shared_interop || !shared_pool_stat2) {
        return 0;
    }
    *out_sess = NULL;

    RsWgcSession *s = (RsWgcSession *)calloc(1, sizeof(RsWgcSession));
    if (!s) return 0;
    s->hwnd = hwnd;
    s->owns_device = 0;
    s->max_buffers = (max_buffers >= 1 && max_buffers <= 4) ? max_buffers : 2;
    s->dev = shared_dev; s->dev->lpVtbl->AddRef(s->dev);
    s->ctx = shared_ctx; s->ctx->lpVtbl->AddRef(s->ctx);
    s->winrt_dev = shared_winrt_dev; s->winrt_dev->lpVtbl->AddRef(s->winrt_dev);

    HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    float sdr_scale = 3.0f;
    s->is_hdr = rs_hdr_query_monitor(hmon, &sdr_scale);
    if (s->is_hdr) {
        s->pixel_fmt = DirectXPixelFormat_R16G16B16A16Float;
        s->hdr_lut = rs_hdr_get_fp16_lut(sdr_scale);
    } else {
        s->pixel_fmt = DirectXPixelFormat_B8G8R8A8UIntNormalized;
    }

    HRESULT hr = shared_interop->lpVtbl->CreateForWindow(shared_interop, hwnd,
                                                         &WGC_IID_IGraphicsCaptureItem, (void **)&s->item);
    struct __x_ABI_CWindows_CGraphics_CSizeInt32 isz = { 0, 0 };
    if (SUCCEEDED(hr) && s->item) {
        hr = s->item->lpVtbl->get_Size(s->item, &isz);
    }
    if (FAILED(hr) || !s->item || isz.Width <= 0 || isz.Height <= 0 ||
        !wgc_finish_session_start(s, shared_pool_stat2, isz, include_cursor, 1, out_w, out_h, out_is_hdr)) {
        rs_wgc_session_close(s);
        return 0;
    }
    *out_sess = s;
    return 1;
}

static int wgc_wait_and_pop_latest_frame_ex(
    RsWgcSession *s, uint32_t timeout_ms,
    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame **out_frame,
    int *out_popped_count) {
    *out_frame = NULL;
    if (out_popped_count) *out_popped_count = 0;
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

    int count = 1;
    for (;;) {
        __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *next = NULL;
        if (FAILED(s->pool->lpVtbl->TryGetNextFrame(s->pool, &next)) || !next) break;
        wgc_close_obj(frame);
        frame->lpVtbl->Release(frame);
        frame = next;
        count++;
    }

    if (out_popped_count) *out_popped_count = count;
    *out_frame = frame;
    return 1;
}

static int wgc_copy_frame_to_staging(RsWgcSession *s,
                                     __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame,
                                     uint32_t *out_w, uint32_t *out_h, DXGI_FORMAT *out_fmt) {
    struct __x_ABI_CWindows_CGraphics_CSizeInt32 csz = { 0, 0 };
    frame->lpVtbl->get_ContentSize(frame, &csz);

    int ok = 0;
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
                rs_wgc_compute_window_crop(s->hwnd, eff_w, eff_h, &cx, &cy, &cw, &ch);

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
                    if (out_w) *out_w = (uint32_t)cw;
                    if (out_h) *out_h = (uint32_t)ch;
                    if (out_fmt) *out_fmt = td.Format;
                    ok = 1;
                }
                tex->lpVtbl->Release(tex);
            }
            access->lpVtbl->Release(access);
        }
        surf->lpVtbl->Release(surf);
    }

    if (csz.Width > 0 && csz.Height > 0 && (csz.Width != s->pool_w || csz.Height != s->pool_h)) {
        if (SUCCEEDED(s->pool->lpVtbl->Recreate(s->pool, s->winrt_dev, s->pixel_fmt, s->max_buffers, csz))) {
            s->pool_w = csz.Width;
            s->pool_h = csz.Height;
        }
    }
    return ok;
}

int rs_wgc_session_grab_bgra(RsWgcSession *s, uint8_t *dst_bgra, int dst_w, int dst_h, uint32_t timeout_ms) {
    if (!s || !dst_bgra || dst_w <= 0 || dst_h <= 0) return -1;

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
    int pop = wgc_wait_and_pop_latest_frame_ex(s, timeout_ms, &frame, NULL);
    if (pop <= 0) return pop;

    uint32_t cw = 0, ch = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    int copied = wgc_copy_frame_to_staging(s, frame, &cw, &ch, &fmt);
    wgc_close_obj(frame);
    frame->lpVtbl->Release(frame);
    if (!copied) return -1;

    int result = -1;
    D3D11_MAPPED_SUBRESOURCE map;
    if (SUCCEEDED(s->ctx->lpVtbl->Map(s->ctx, (ID3D11Resource *)s->stg, 0, D3D11_MAP_READ, 0, &map))) {
        int copy_w = ((int)cw < dst_w) ? (int)cw : dst_w;
        int copy_h = ((int)ch < dst_h) ? (int)ch : dst_h;
        if (copy_w < dst_w || copy_h < dst_h) {
            memset(dst_bgra, 0, (size_t)dst_w * (size_t)dst_h * 4);
        }
        size_t dst_stride = (size_t)dst_w * 4;
        size_t row_bytes = (size_t)copy_w * 4;
        if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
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
        } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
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
    return result;
}

// ============================================================================
// Single-Shot Local In-Process Per-Window Capture via WGC (Zero Extra Copy)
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
    int est_w = 0, est_h = 0, est_hdr = 0;
    if (!rs_wgc_session_open(&s, hwnd, include_cursor, 1, 1, &est_w, &est_h, &est_hdr) || !s) {
        return NULL;
    }

    if (est_w > 0 && est_h > 0) {
        DXGI_FORMAT est_fmt = est_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
        (void)wgc_ensure_staging(s, (UINT)est_w, (UINT)est_h, est_fmt);
    }

    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
    int pop = wgc_wait_and_pop_latest_frame_ex(s, 500, &frame, NULL);
    RsWgcMapped *mapped = NULL;

    if (pop == 1 && frame) {
        uint32_t cw = 0, ch = 0;
        DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
        int ok_stg = wgc_copy_frame_to_staging(s, frame, &cw, &ch, &fmt);
        wgc_close_obj(frame);
        frame->lpVtbl->Release(frame);
        if (ok_stg) {
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(s->ctx->lpVtbl->Map(s->ctx, (ID3D11Resource *)s->stg, 0, D3D11_MAP_READ, 0, &map))) {
                mapped = (RsWgcMapped *)calloc(1, sizeof(RsWgcMapped));
                if (mapped) {
                    mapped->sess = s;
                    mapped->data = (const uint8_t *)map.pData;
                    mapped->pitch = (size_t)map.RowPitch;
                    mapped->w = cw;
                    mapped->h = ch;
                    mapped->fmt = fmt;
                    *out_w = cw;
                    *out_h = ch;
                } else {
                    s->ctx->lpVtbl->Unmap(s->ctx, (ID3D11Resource *)s->stg, 0);
                }
            }
        }
    }

    if (!mapped) {
        rs_wgc_session_close(s);
    }
    return mapped;
}

int rs_wgc_mapped_is_uniform(RsWgcMapped *m) {
    if (!m || !m->data) return 1;
    if (m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM || m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        return rs_pixels_interior_is_uniform(m->data, m->pitch, (int)m->w, (int)m->h,
                                             RS_PNG_FMT_BGRA8, NULL);
    }
    if (m->fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        const uint8_t *lut = (m->sess && m->sess->hdr_lut) ? m->sess->hdr_lut : rs_hdr_get_fp16_lut(3.0f);
        return rs_pixels_interior_is_uniform(m->data, m->pitch, (int)m->w, (int)m->h,
                                             RS_PNG_FMT_FP16_LUT, lut);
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

int rs_wgc_mapped_save_png(RsWgcMapped *m, const uint8_t *path_utf8, size_t path_len) {
    if (!m || !m->data || !path_utf8 || path_len == 0) return 0;
    if (m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM || m->fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        return rs_png_save_pixels(path_utf8, path_len, m->data, m->pitch,
                                  (int)m->w, (int)m->h, RS_PNG_FMT_BGRA8, NULL);
    }
    if (m->fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        const uint8_t *lut = (m->sess && m->sess->hdr_lut) ? m->sess->hdr_lut : rs_hdr_get_fp16_lut(3.0f);
        return rs_png_save_pixels(path_utf8, path_len, m->data, m->pitch,
                                  (int)m->w, (int)m->h, RS_PNG_FMT_FP16_LUT, lut);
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
// PrintWindow (PW_RENDERFULLCONTENT + legacy WM_PRINT) Fallback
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

// ============================================================================
// Warm Persistent Idle-Timeout WGC Capture Daemon (Zero Per-Call D3D11/WinRT Init)
// ============================================================================
#define RS_DAEMON_MAGIC      0x52535747u /* 'RSWG' */
#define RS_DOP_SHOT_PNG      1
#define RS_DOP_SHOT_SHM      2

#define RS_DRESP_OK          1
#define RS_DRESP_MINIMIZED  -1
#define RS_DRESP_ERROR      -2

#define RS_DAEMON_MAX_SLOTS      6
#define RS_DAEMON_SLOT_IDLE_MS   10000ULL
#define RS_DAEMON_EXIT_IDLE_MS   20000ULL

typedef struct {
    uint32_t magic;
    uint32_t op;
    uint64_t hwnd;
    int32_t  include_cursor;
    uint32_t path_len;
    char     path_utf8[1024];
} RsDaemonReq;

typedef struct {
    uint32_t magic;
    int32_t  status;
    int32_t  method;
    uint32_t w;
    uint32_t h;
    int32_t  rect[4];
    uint64_t shm_bytes;
    char     shm_name[96];
    char     title[256];
    char     err[256];
} RsDaemonResp;

static uint64_t wgc_fnv1a_bytes(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void wgc_build_ipc_names(wchar_t *pipe_name, size_t pipe_cap,
                                wchar_t *mutex_name, size_t mutex_cap,
                                wchar_t *exe_path, size_t exe_cap) {
    wchar_t mod[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, mod, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) wcscpy(mod, L"redshot.exe");
    if (exe_path && exe_cap > 0) {
        wcsncpy(exe_path, mod, exe_cap - 1);
        exe_path[exe_cap - 1] = L'\0';
    }
    uint64_t h = 14695981039346656037ULL;
    h = wgc_fnv1a_bytes(h, mod, wcslen(mod) * sizeof(wchar_t));
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(mod, GetFileExInfoStandard, &fad)) {
        h = wgc_fnv1a_bytes(h, &fad.nFileSizeLow, sizeof(fad.nFileSizeLow));
        h = wgc_fnv1a_bytes(h, &fad.nFileSizeHigh, sizeof(fad.nFileSizeHigh));
        h = wgc_fnv1a_bytes(h, &fad.ftLastWriteTime, sizeof(fad.ftLastWriteTime));
    }
    DWORD sid = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sid);
    if (pipe_name && pipe_cap > 0) {
        swprintf(pipe_name, pipe_cap, L"\\\\.\\pipe\\redshot-wgc-%lu-%016llx",
                 (unsigned long)sid, (unsigned long long)h);
    }
    if (mutex_name && mutex_cap > 0) {
        swprintf(mutex_name, mutex_cap, L"Local\\redshot-wgc-daemon-%lu-%016llx",
                 (unsigned long)sid, (unsigned long long)h);
    }
}

static int wgc_daemon_disabled(void) {
    wchar_t buf[16];
    DWORD n = GetEnvironmentVariableW(L"REDSHOT_NO_DAEMON", buf, 16);
    return (n > 0 && buf[0] == L'1') ? 1 : 0;
}

static void wgc_spawn_daemon_async(const wchar_t *exe_path, const wchar_t *mutex_name) {
    if (!exe_path || !exe_path[0]) return;
    // If daemon mutex already exists, daemon is already starting or running
    HANDLE hm = OpenMutexW(SYNCHRONIZE, FALSE, mutex_name);
    if (hm) {
        CloseHandle(hm);
        return;
    }
    wchar_t cmd[MAX_PATH + 32];
    swprintf(cmd, MAX_PATH + 32, L"\"%ls\" --wgc-daemon", exe_path);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    // bInheritHandles = FALSE guarantees parent stdout/stderr pipes are NEVER held open by the daemon!
    DWORD flags = CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB;
    BOOL ok = CreateProcessW(exe_path, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi);
    if (!ok) {
        flags = CREATE_NO_WINDOW | DETACHED_PROCESS;
        ok = CreateProcessW(exe_path, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi);
    }
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static int wgc_pipe_write_ov(HANDLE hp, HANDLE h_ev, const void *buf, DWORD len, DWORD timeout_ms) {
    const uint8_t *p = (const uint8_t *)buf;
    DWORD done = 0;
    while (done < len) {
        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof(ov));
        ResetEvent(h_ev);
        ov.hEvent = h_ev;
        DWORD nw = 0;
        BOOL ok = WriteFile(hp, p + done, len - done, &nw, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return 0;
            if (WaitForSingleObject(h_ev, timeout_ms) != WAIT_OBJECT_0) {
                CancelIo(hp);
                return 0;
            }
            if (!GetOverlappedResult(hp, &ov, &nw, FALSE)) return 0;
        }
        if (nw == 0) return 0;
        done += nw;
    }
    return 1;
}

static int wgc_pipe_read_ov(HANDLE hp, HANDLE h_ev, void *buf, DWORD len, DWORD timeout_ms) {
    uint8_t *p = (uint8_t *)buf;
    DWORD done = 0;
    while (done < len) {
        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof(ov));
        ResetEvent(h_ev);
        ov.hEvent = h_ev;
        DWORD nr = 0;
        BOOL ok = ReadFile(hp, p + done, len - done, &nr, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return 0;
            if (WaitForSingleObject(h_ev, timeout_ms) != WAIT_OBJECT_0) {
                CancelIo(hp);
                return 0;
            }
            if (!GetOverlappedResult(hp, &ov, &nr, FALSE)) return 0;
        }
        if (nr == 0) return 0;
        done += nr;
    }
    return 1;
}

static int wgc_pipe_write_all(HANDLE hp, const void *buf, DWORD len) {
    const uint8_t *p = (const uint8_t *)buf;
    DWORD done = 0;
    while (done < len) {
        DWORD nw = 0;
        if (!WriteFile(hp, p + done, len - done, &nw, NULL) || nw == 0) return 0;
        done += nw;
    }
    return 1;
}

static int wgc_pipe_read_all(HANDLE hp, void *buf, DWORD len) {
    uint8_t *p = (uint8_t *)buf;
    DWORD done = 0;
    while (done < len) {
        DWORD nr = 0;
        if (!ReadFile(hp, p + done, len - done, &nr, NULL) || nr == 0) return 0;
        done += nr;
    }
    return 1;
}

static HANDLE wgc_connect_daemon_pipe(const wchar_t *pipe_name, const wchar_t *exe_path, const wchar_t *mutex_name) {
    for (int attempt = 0; attempt < 3; attempt++) {
        HANDLE hp = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (hp != INVALID_HANDLE_VALUE) return hp;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            if (!WaitNamedPipeW(pipe_name, 1500)) break;
            continue;
        }
        if (err == ERROR_FILE_NOT_FOUND) {
            wgc_spawn_daemon_async(exe_path, mutex_name);
        }
        break;
    }
    return INVALID_HANDLE_VALUE;
}

static int wgc_resolve_full_utf8_path(const uint8_t *in_utf8, size_t in_len, char *out_utf8, size_t out_cap) {
    if (!in_utf8 || in_len == 0 || !out_utf8 || out_cap == 0) return 0;
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)in_utf8, (int)in_len, NULL, 0);
    if (wn <= 0 || wn > 1020) return 0;
    wchar_t wrel[1024];
    MultiByteToWideChar(CP_UTF8, 0, (const char *)in_utf8, (int)in_len, wrel, wn);
    wrel[wn] = L'\0';
    wchar_t wabs[1024];
    DWORD an = GetFullPathNameW(wrel, 1024, wabs, NULL);
    const wchar_t *use_w = (an > 0 && an < 1024) ? wabs : wrel;
    int un = WideCharToMultiByte(CP_UTF8, 0, use_w, -1, out_utf8, (int)out_cap, NULL, NULL);
    return (un > 1) ? (un - 1) : 0;
}

int rs_wgc_daemon_shot_png(HWND hwnd, int include_cursor,
                           const uint8_t *path_utf8, size_t path_len,
                           int32_t *out_rect, uint32_t *out_wh, int32_t *out_method,
                           char *out_title, size_t title_cap,
                           char *out_err, size_t err_cap) {
    if (wgc_daemon_disabled()) return 0;
    wchar_t pipe_name[128], mutex_name[128], exe_path[MAX_PATH];
    wgc_build_ipc_names(pipe_name, 128, mutex_name, 128, exe_path, MAX_PATH);

    HANDLE hp = wgc_connect_daemon_pipe(pipe_name, exe_path, mutex_name);
    if (hp == INVALID_HANDLE_VALUE) return 0;

    RsDaemonReq req;
    ZeroMemory(&req, sizeof(req));
    req.magic = RS_DAEMON_MAGIC;
    req.op = RS_DOP_SHOT_PNG;
    req.hwnd = (uint64_t)(uintptr_t)hwnd;
    req.include_cursor = include_cursor ? 1 : 0;
    int alen = wgc_resolve_full_utf8_path(path_utf8, path_len, req.path_utf8, sizeof(req.path_utf8));
    if (alen <= 0) {
        CloseHandle(hp);
        return 0;
    }
    req.path_len = (uint32_t)alen;

    RsDaemonResp resp;
    ZeroMemory(&resp, sizeof(resp));
    int io_ok = wgc_pipe_write_all(hp, &req, sizeof(req)) && wgc_pipe_read_all(hp, &resp, sizeof(resp));
    CloseHandle(hp);
    if (!io_ok || resp.magic != RS_DAEMON_MAGIC) return 0;

    if (out_method) *out_method = resp.method;
    if (out_rect) {
        out_rect[0] = resp.rect[0]; out_rect[1] = resp.rect[1];
        out_rect[2] = resp.rect[2]; out_rect[3] = resp.rect[3];
    }
    if (out_wh) { out_wh[0] = resp.w; out_wh[1] = resp.h; }
    if (out_title && title_cap > 0) {
        strncpy(out_title, resp.title, title_cap - 1);
        out_title[title_cap - 1] = '\0';
    }
    if (out_err && err_cap > 0) {
        strncpy(out_err, resp.err, err_cap - 1);
        out_err[err_cap - 1] = '\0';
    }
    return resp.status;
}

int rs_wgc_daemon_shot_rgba(HWND hwnd, int include_cursor,
                            uint8_t **out_rgba, int32_t *out_rect, uint32_t *out_wh, int32_t *out_method,
                            char *out_title, size_t title_cap,
                            char *out_err, size_t err_cap) {
    if (!out_rgba || wgc_daemon_disabled()) return 0;
    *out_rgba = NULL;
    wchar_t pipe_name[128], mutex_name[128], exe_path[MAX_PATH];
    wgc_build_ipc_names(pipe_name, 128, mutex_name, 128, exe_path, MAX_PATH);

    HANDLE hp = wgc_connect_daemon_pipe(pipe_name, exe_path, mutex_name);
    if (hp == INVALID_HANDLE_VALUE) return 0;

    RsDaemonReq req;
    ZeroMemory(&req, sizeof(req));
    req.magic = RS_DAEMON_MAGIC;
    req.op = RS_DOP_SHOT_SHM;
    req.hwnd = (uint64_t)(uintptr_t)hwnd;
    req.include_cursor = include_cursor ? 1 : 0;

    RsDaemonResp resp;
    ZeroMemory(&resp, sizeof(resp));
    int io_ok = wgc_pipe_write_all(hp, &req, sizeof(req)) && wgc_pipe_read_all(hp, &resp, sizeof(resp));
    if (!io_ok || resp.magic != RS_DAEMON_MAGIC) {
        CloseHandle(hp);
        return 0;
    }

    if (resp.status == RS_DRESP_OK && resp.shm_name[0] && resp.shm_bytes > 0) {
        wchar_t wshm[96];
        MultiByteToWideChar(CP_UTF8, 0, resp.shm_name, -1, wshm, 96);
        HANDLE hmap = OpenFileMappingW(FILE_MAP_READ, FALSE, wshm);
        if (hmap) {
            void *view = MapViewOfFile(hmap, FILE_MAP_READ, 0, 0, (SIZE_T)resp.shm_bytes);
            if (view) {
                uint8_t *buf = (uint8_t *)malloc((size_t)resp.shm_bytes);
                if (buf) {
                    memcpy(buf, view, (size_t)resp.shm_bytes);
                    *out_rgba = buf;
                }
                UnmapViewOfFile(view);
            }
            CloseHandle(hmap);
        }
        uint8_t ack = 1;
        (void)wgc_pipe_write_all(hp, &ack, 1);
    }
    CloseHandle(hp);

    if (resp.status == RS_DRESP_OK && !*out_rgba) return 0;
    if (out_method) *out_method = resp.method;
    if (out_rect) {
        out_rect[0] = resp.rect[0]; out_rect[1] = resp.rect[1];
        out_rect[2] = resp.rect[2]; out_rect[3] = resp.rect[3];
    }
    if (out_wh) { out_wh[0] = resp.w; out_wh[1] = resp.h; }
    if (out_title && title_cap > 0) {
        strncpy(out_title, resp.title, title_cap - 1);
        out_title[title_cap - 1] = '\0';
    }
    if (out_err && err_cap > 0) {
        strncpy(out_err, resp.err, err_cap - 1);
        out_err[err_cap - 1] = '\0';
    }
    return resp.status;
}

typedef struct {
    HWND          hwnd;
    int           include_cursor;
    int           last_covered;
    int           last_cloaked;
    int           last_offscreen;
    int           last_hdr;
    int           last_w;
    int           last_h;
    int           has_frame;
    uint32_t      frame_w;
    uint32_t      frame_h;
    DXGI_FORMAT   frame_fmt;
    ULONGLONG     last_used_ms;
    RsWgcSession *sess;
} WgcDaemonSlot;

typedef struct {
    ID3D11Device        *dev;
    ID3D11DeviceContext *ctx;
    __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *winrt_dev;
    RsIGraphicsCaptureItemInterop *item_interop;
    __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 *pool_stat2;
    int                  using_hw;
    uint32_t             shm_seq;
    WgcDaemonSlot        slots[RS_DAEMON_MAX_SLOTS];
} WgcDaemonCtx;

static void daemon_close_slot(WgcDaemonSlot *sl) {
    if (!sl) return;
    if (sl->sess) {
        rs_wgc_session_close(sl->sess);
        sl->sess = NULL;
    }
    ZeroMemory(sl, sizeof(*sl));
}

static void daemon_evict_stale_slots(WgcDaemonCtx *d, ULONGLONG now_ms) {
    for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) {
        WgcDaemonSlot *sl = &d->slots[i];
        if (!sl->sess) continue;
        int dead = !IsWindow(sl->hwnd) || IsIconic(sl->hwnd) ||
                   (sl->sess->h_closed_ev && WaitForSingleObject(sl->sess->h_closed_ev, 0) == WAIT_OBJECT_0) ||
                   (now_ms - sl->last_used_ms > RS_DAEMON_SLOT_IDLE_MS);
        if (dead) daemon_close_slot(sl);
    }
}

static WgcDaemonSlot *daemon_alloc_slot(WgcDaemonCtx *d) {
    int oldest_idx = 0;
    ULONGLONG oldest_ms = (ULONGLONG)-1;
    for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) {
        if (!d->slots[i].sess) return &d->slots[i];
        if (d->slots[i].last_used_ms < oldest_ms) {
            oldest_ms = d->slots[i].last_used_ms;
            oldest_idx = i;
        }
    }
    daemon_close_slot(&d->slots[oldest_idx]);
    return &d->slots[oldest_idx];
}

static int daemon_emit_rgba_result(WgcDaemonCtx *d, HANDLE h_pipe, HANDLE h_ev, const RsDaemonReq *req,
                                   RsDaemonResp *resp, const uint8_t *rgba, uint32_t w, uint32_t h,
                                   int32_t method, const RECT *rect, const char *title) {
    resp->w = w;
    resp->h = h;
    resp->method = method;
    resp->rect[0] = rect->left; resp->rect[1] = rect->top;
    resp->rect[2] = (int32_t)w; resp->rect[3] = (int32_t)h;
    strncpy(resp->title, title, sizeof(resp->title) - 1);

    if (req->op == RS_DOP_SHOT_PNG) {
        if (!rs_png_save_pixels((const uint8_t *)req->path_utf8, req->path_len,
                                rgba, (size_t)w * 4, (int)w, (int)h, RS_PNG_FMT_RGBA8, NULL)) {
            resp->status = RS_DRESP_ERROR;
            snprintf(resp->err, sizeof(resp->err), "Failed to save screenshot PNG");
            (void)wgc_pipe_write_ov(h_pipe, h_ev, resp, sizeof(*resp), 3000);
            return 0;
        }
        resp->status = RS_DRESP_OK;
        (void)wgc_pipe_write_ov(h_pipe, h_ev, resp, sizeof(*resp), 3000);
        return 1;
    }

    // RS_DOP_SHOT_SHM: expose RGBA via temporary named shared memory section until client ACKs
    size_t total = (size_t)w * (size_t)h * 4;
    uint32_t seq = ++d->shm_seq;
    snprintf(resp->shm_name, sizeof(resp->shm_name), "Local\\redshot-wgc-shm-%lu-%lu",
             (unsigned long)GetCurrentProcessId(), (unsigned long)seq);
    wchar_t wshm[96];
    MultiByteToWideChar(CP_UTF8, 0, resp->shm_name, -1, wshm, 96);
    HANDLE hmap = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                     (DWORD)((uint64_t)total >> 32), (DWORD)(total & 0xFFFFFFFFu), wshm);
    if (!hmap) {
        resp->status = RS_DRESP_ERROR;
        snprintf(resp->err, sizeof(resp->err), "Failed to allocate shared memory for RGBA transfer");
        (void)wgc_pipe_write_ov(h_pipe, h_ev, resp, sizeof(*resp), 3000);
        return 0;
    }
    void *view = MapViewOfFile(hmap, FILE_MAP_WRITE, 0, 0, total);
    if (!view) {
        CloseHandle(hmap);
        resp->status = RS_DRESP_ERROR;
        snprintf(resp->err, sizeof(resp->err), "Failed to map shared memory");
        (void)wgc_pipe_write_ov(h_pipe, h_ev, resp, sizeof(*resp), 3000);
        return 0;
    }
    memcpy(view, rgba, total);
    UnmapViewOfFile(view);

    resp->shm_bytes = (uint64_t)total;
    resp->status = RS_DRESP_OK;
    (void)wgc_pipe_write_ov(h_pipe, h_ev, resp, sizeof(*resp), 3000);
    uint8_t ack = 0;
    (void)wgc_pipe_read_ov(h_pipe, h_ev, &ack, 1, 2000);
    CloseHandle(hmap);
    return 1;
}

static void daemon_handle_request(WgcDaemonCtx *d, HANDLE h_pipe, HANDLE h_ev, const RsDaemonReq *req) {
    RsDaemonResp resp;
    ZeroMemory(&resp, sizeof(resp));
    resp.magic = RS_DAEMON_MAGIC;
    resp.method = RS_CAP_METHOD_SCREEN;

    HWND hwnd = (HWND)(uintptr_t)req->hwnd;
    if (!hwnd || !IsWindow(hwnd)) {
        resp.status = RS_DRESP_ERROR;
        snprintf(resp.err, sizeof(resp.err), "Target window handle is invalid or closed");
        (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
        return;
    }
    if (IsIconic(hwnd)) {
        resp.status = RS_DRESP_MINIMIZED;
        resp.method = RS_WIN_ERR_MINIMIZED;
        snprintf(resp.err, sizeof(resp.err), "Target window is minimized and cannot be captured");
        (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
        return;
    }

    RECT ext, wr;
    if (!rs_get_window_frame_rect(hwnd, &ext, &wr)) {
        resp.status = RS_DRESP_ERROR;
        snprintf(resp.err, sizeof(resp.err), "Target window has empty or unreadable bounds");
        (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
        return;
    }

    wchar_t wt[256] = L"";
    GetWindowTextW(hwnd, wt, 256);
    char title[256];
    wgc_wide_to_utf8(wt, title, sizeof(title));
    strncpy(resp.title, title, sizeof(resp.title) - 1);

    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked));
    int offscreen = rs_is_rect_completely_offscreen(&ext);
    int covered = (cloaked != 0 || offscreen) ? 1 : rs_is_window_covered(hwnd, &ext);
    int ext_w = ext.right - ext.left;
    int ext_h = ext.bottom - ext.top;

    HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    float sdr_scale = 3.0f;
    int now_hdr = rs_hdr_query_monitor(hmon, &sdr_scale);

    // 1. Lookup cached WGC session slot for (hwnd, include_cursor)
    WgcDaemonSlot *sl = NULL;
    for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) {
        if (d->slots[i].sess &&
            d->slots[i].hwnd == hwnd &&
            d->slots[i].include_cursor == req->include_cursor) {
            sl = &d->slots[i];
            break;
        }
    }

    if (sl) {
        int changed = (sl->sess->h_closed_ev && WaitForSingleObject(sl->sess->h_closed_ev, 0) == WAIT_OBJECT_0) ||
                      (sl->last_w != ext_w || sl->last_h != ext_h) ||
                      (sl->last_hdr != now_hdr) ||
                      (sl->last_covered != covered) ||
                      (sl->last_cloaked != (cloaked != 0)) ||
                      (sl->last_offscreen != offscreen);
        if (changed) {
            daemon_close_slot(sl);
            sl = NULL;
        }
    }

    int wgc_ok = 0;
    int wgc_blank = 0;
    int opened_fresh = 0;

    if (!sl) {
        sl = daemon_alloc_slot(d);
        int cw_est = 0, ch_est = 0, is_hdr = 0;
        if (wgc_session_open_shared(&sl->sess, hwnd, req->include_cursor, 2,
                                    d->dev, d->ctx, d->winrt_dev, d->item_interop, d->pool_stat2,
                                    &cw_est, &ch_est, &is_hdr)) {
            sl->hwnd = hwnd;
            sl->include_cursor = req->include_cursor;
            sl->last_covered = covered;
            sl->last_cloaked = (cloaked != 0);
            sl->last_offscreen = offscreen;
            sl->last_hdr = is_hdr;
            sl->last_w = ext_w;
            sl->last_h = ext_h;
            sl->has_frame = 0;
            sl->last_used_ms = GetTickCount64();
            opened_fresh = 1;
            if (cw_est > 0 && ch_est > 0) {
                DXGI_FORMAT efmt = is_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
                (void)wgc_ensure_staging(sl->sess, (UINT)cw_est, (UINT)ch_est, efmt);
            }
        } else {
            daemon_close_slot(sl);
            sl = NULL;
        }
    }

    if (sl && sl->sess) {
        __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *frame = NULL;
        int popped = 0;
        int pop = wgc_wait_and_pop_latest_frame_ex(sl->sess, opened_fresh ? 500 : 0, &frame, &popped);
        if (pop == 1 && frame) {
            // If a full 2-buffer pool was drained after an idle pause on a live animating window,
            // wait briefly (<=20ms) for the newly unblocked fresh frame from DWM!
            if (!opened_fresh && popped >= sl->sess->max_buffers) {
                __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame *fresher = NULL;
                if (wgc_wait_and_pop_latest_frame_ex(sl->sess, 20, &fresher, NULL) == 1 && fresher) {
                    wgc_close_obj(frame);
                    frame->lpVtbl->Release(frame);
                    frame = fresher;
                }
            }
            if (wgc_copy_frame_to_staging(sl->sess, frame, &sl->frame_w, &sl->frame_h, &sl->frame_fmt)) {
                sl->has_frame = 1;
            }
            wgc_close_obj(frame);
            frame->lpVtbl->Release(frame);
        } else if (pop == -1) {
            daemon_close_slot(sl);
            sl = NULL;
        }

        if (sl && sl->sess && sl->has_frame && sl->sess->stg) {
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(sl->sess->ctx->lpVtbl->Map(sl->sess->ctx, (ID3D11Resource *)sl->sess->stg,
                                                     0, D3D11_MAP_READ, 0, &map))) {
                int fmt_kind = (sl->frame_fmt == DXGI_FORMAT_R16G16B16A16_FLOAT)
                    ? RS_PNG_FMT_FP16_LUT : RS_PNG_FMT_BGRA8;
                const uint8_t *lut = (fmt_kind == RS_PNG_FMT_FP16_LUT)
                    ? (sl->sess->hdr_lut ? sl->sess->hdr_lut : rs_hdr_get_fp16_lut(3.0f)) : NULL;

                wgc_blank = rs_pixels_interior_is_uniform((const uint8_t *)map.pData, (size_t)map.RowPitch,
                                                          (int)sl->frame_w, (int)sl->frame_h, fmt_kind, lut);
                if (!wgc_blank) {
                    wgc_ok = 1;
                    resp.w = sl->frame_w;
                    resp.h = sl->frame_h;
                    resp.method = RS_CAP_METHOD_WGC;
                    resp.rect[0] = ext.left; resp.rect[1] = ext.top;
                    resp.rect[2] = (int32_t)sl->frame_w; resp.rect[3] = (int32_t)sl->frame_h;

                    if (req->op == RS_DOP_SHOT_PNG) {
                        if (rs_png_save_pixels((const uint8_t *)req->path_utf8, req->path_len,
                                               (const uint8_t *)map.pData, (size_t)map.RowPitch,
                                               (int)sl->frame_w, (int)sl->frame_h, fmt_kind, lut)) {
                            resp.status = RS_DRESP_OK;
                        } else {
                            resp.status = RS_DRESP_ERROR;
                            snprintf(resp.err, sizeof(resp.err), "Failed to save screenshot PNG");
                        }
                        sl->sess->ctx->lpVtbl->Unmap(sl->sess->ctx, (ID3D11Resource *)sl->sess->stg, 0);
                        sl->last_used_ms = GetTickCount64();
                        if (!sl->sess->borderless_ok) daemon_close_slot(sl);
                        (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
                        return;
                    } else {
                        // RS_DOP_SHOT_SHM: convert straight from mapped staging into shared memory!
                        size_t total = (size_t)sl->frame_w * (size_t)sl->frame_h * 4;
                        uint32_t seq = ++d->shm_seq;
                        snprintf(resp.shm_name, sizeof(resp.shm_name), "Local\\redshot-wgc-shm-%lu-%lu",
                                 (unsigned long)GetCurrentProcessId(), (unsigned long)seq);
                        wchar_t wshm[96];
                        MultiByteToWideChar(CP_UTF8, 0, resp.shm_name, -1, wshm, 96);
                        HANDLE hmap = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                                         (DWORD)((uint64_t)total >> 32),
                                                         (DWORD)(total & 0xFFFFFFFFu), wshm);
                        void *view = hmap ? MapViewOfFile(hmap, FILE_MAP_WRITE, 0, 0, total) : NULL;
                        if (view) {
                            if (fmt_kind == RS_PNG_FMT_FP16_LUT) {
                                convert_fp16_rows((const uint8_t *)map.pData, (size_t)map.RowPitch,
                                                  (uint8_t *)view, (int)sl->frame_w, (int)sl->frame_h, 1, lut);
                            } else {
                                rs_bgra_to_rgba_rows((const uint8_t *)map.pData, (size_t)map.RowPitch,
                                                     (uint8_t *)view, (int)sl->frame_w, (int)sl->frame_h);
                            }
                            UnmapViewOfFile(view);
                            sl->sess->ctx->lpVtbl->Unmap(sl->sess->ctx, (ID3D11Resource *)sl->sess->stg, 0);
                            sl->last_used_ms = GetTickCount64();
                            if (!sl->sess->borderless_ok) daemon_close_slot(sl);
                            resp.shm_bytes = (uint64_t)total;
                            resp.status = RS_DRESP_OK;
                            (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
                            uint8_t ack = 0;
                            (void)wgc_pipe_read_ov(h_pipe, h_ev, &ack, 1, 2000);
                            CloseHandle(hmap);
                            return;
                        }
                        if (hmap) CloseHandle(hmap);
                        sl->sess->ctx->lpVtbl->Unmap(sl->sess->ctx, (ID3D11Resource *)sl->sess->stg, 0);
                        resp.status = RS_DRESP_ERROR;
                        snprintf(resp.err, sizeof(resp.err), "Failed to allocate RGBA shared memory");
                        (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
                        return;
                    }
                }
                sl->sess->ctx->lpVtbl->Unmap(sl->sess->ctx, (ID3D11Resource *)sl->sess->stg, 0);
                // Blank frame detected — never keep a blank session cached
                daemon_close_slot(sl);
                sl = NULL;
            }
        }
        if (sl && !sl->has_frame) {
            daemon_close_slot(sl);
            sl = NULL;
        }
    }

    // 2. WGC either failed or produced a near-uniform blank frame.
    //    - If visible (unoccluded, on-screen, uncloaked) and WGC was blank -> direct screen copy fallback.
    //    - If covered / offscreen / cloaked (or WGC failed) -> try PrintWindow; if non-blank, return it!
    //    - If still blank while covered / offscreen / cloaked / locked -> return error (never blank PNG!).
    int is_visible = (!covered && cloaked == 0 && !offscreen && !rs_is_session_locked_or_disconnected());

    if (!wgc_ok && !(wgc_blank && is_visible)) {
        uint8_t *pw_rgba = NULL;
        uint32_t pw_w = 0, pw_h = 0;
        if (rs_printwindow_capture_window_rgba(hwnd, req->include_cursor, &pw_rgba, &pw_w, &pw_h) &&
            pw_rgba && pw_w > 0 && pw_h > 0) {
            if (!rs_pixels_interior_is_uniform(pw_rgba, (size_t)pw_w * 4, (int)pw_w, (int)pw_h,
                                               RS_PNG_FMT_RGBA8, NULL)) {
                (void)daemon_emit_rgba_result(d, h_pipe, h_ev, req, &resp, pw_rgba, pw_w, pw_h,
                                              RS_CAP_METHOD_PRINTWINDOW, &ext, title);
                free(pw_rgba);
                return;
            }
            free(pw_rgba);
        }
    }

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
        uint8_t *scr_rgba = NULL;
        if (rw > 4 && rh > 4 && rs_capture_screen_rect_rgba(cl.left, cl.top, rw, rh, req->include_cursor, &scr_rgba) && scr_rgba) {
            (void)daemon_emit_rgba_result(d, h_pipe, h_ev, req, &resp, scr_rgba, (uint32_t)rw, (uint32_t)rh,
                                          RS_CAP_METHOD_SCREEN, &cl, title);
            free(scr_rgba);
            return;
        }
    }

    // Covered / offscreen / cloaked / locked blank frame -> explicit error, NO blank PNG written!
    resp.status = RS_DRESP_ERROR;
    const char *label = title[0] ? title : "window";
    if (rs_is_session_locked_or_disconnected()) {
        snprintf(resp.err, sizeof(resp.err),
                 "Session desktop is locked or disconnected and '%s' produced a blank frame", label);
    } else if (cloaked != 0) {
        snprintf(resp.err, sizeof(resp.err),
                 "Window '%s' is cloaked (e.g. on another virtual desktop) and produced a blank frame", label);
    } else if (offscreen) {
        snprintf(resp.err, sizeof(resp.err),
                 "Window '%s' is offscreen and produced a blank frame", label);
    } else {
        snprintf(resp.err, sizeof(resp.err),
                 "Window '%s' is covered and produced a blank frame (the application likely suspends rendering while occluded)", label);
    }
    (void)wgc_pipe_write_ov(h_pipe, h_ev, &resp, sizeof(resp), 3000);
}

int32_t rs_wgc_run_daemon(void) {
    rs_init_dpi_awareness();
    wchar_t pipe_name[128], mutex_name[128];
    wgc_build_ipc_names(pipe_name, 128, mutex_name, 128, NULL, 0);

    HANDLE h_mutex = CreateMutexW(NULL, FALSE, mutex_name);
    if (!h_mutex) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h_mutex);
        return 1;
    }

    if (!ensure_winrt_mta() || !ensure_d3d11_loaded()) {
        CloseHandle(h_mutex);
        return 0;
    }

    WgcDaemonCtx d;
    ZeroMemory(&d, sizeof(d));

    // Cache WinRT activation factories ONCE for the entire daemon lifetime
    HSTRING hs_item = wgc_make_hs(L"Windows.Graphics.Capture.GraphicsCaptureItem");
    HRESULT hr1 = RoGetActivationFactory(hs_item, &WGC_IID_IGraphicsCaptureItemInterop, (void **)&d.item_interop);
    WindowsDeleteString(hs_item);
    HSTRING hs_pool = wgc_make_hs(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
    HRESULT hr2 = RoGetActivationFactory(hs_pool, &WGC_IID_IDirect3D11CaptureFramePoolStatics2, (void **)&d.pool_stat2);
    WindowsDeleteString(hs_pool);
    if (FAILED(hr1) || FAILED(hr2) || !d.item_interop || !d.pool_stat2) {
        if (d.item_interop) d.item_interop->lpVtbl->Release(d.item_interop);
        if (d.pool_stat2) d.pool_stat2->lpVtbl->Release(d.pool_stat2);
        CloseHandle(h_mutex);
        return 0;
    }

    // Stage 1: Instant WARP device (~18ms) so the named pipe is ready BEFORE Call 1 even exits!
    WgcDevInitArgs warp_args;
    ZeroMemory(&warp_args, sizeof(warp_args));
    warp_args.prefer_warp = 1;
    wgc_dev_init_thread(&warp_args);
    if (!warp_args.ok) {
        d.item_interop->lpVtbl->Release(d.item_interop);
        d.pool_stat2->lpVtbl->Release(d.pool_stat2);
        CloseHandle(h_mutex);
        return 0;
    }
    d.dev = warp_args.dev;
    d.ctx = warp_args.ctx;
    d.winrt_dev = wgc_wrap_winrt_dev(d.dev);
    if (!d.winrt_dev) {
        d.ctx->lpVtbl->Release(d.ctx);
        d.dev->lpVtbl->Release(d.dev);
        d.item_interop->lpVtbl->Release(d.item_interop);
        d.pool_stat2->lpVtbl->Release(d.pool_stat2);
        CloseHandle(h_mutex);
        return 0;
    }

    // Stage 2: Kick off Hardware GPU D3D11 init asynchronously (~200ms) for 2.5ms readback once ready!
    WgcDevInitArgs hw_args;
    ZeroMemory(&hw_args, sizeof(hw_args));
    hw_args.prefer_warp = 0;
    hw_args.strict_driver = 1;
    HANDLE h_hw_thread = CreateThread(NULL, 0, wgc_dev_init_thread, &hw_args, 0, NULL);

    HANDLE h_pipe = CreateNamedPipeW(
        pipe_name,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        (DWORD)sizeof(RsDaemonResp) * 2,
        (DWORD)sizeof(RsDaemonReq) * 2,
        1500,
        NULL);
    if (h_pipe == INVALID_HANDLE_VALUE) {
        if (h_hw_thread) {
            WaitForSingleObject(h_hw_thread, 5000);
            CloseHandle(h_hw_thread);
            if (hw_args.ctx) hw_args.ctx->lpVtbl->Release(hw_args.ctx);
            if (hw_args.dev) hw_args.dev->lpVtbl->Release(hw_args.dev);
        }
        wgc_close_obj(d.winrt_dev);
        d.winrt_dev->lpVtbl->Release(d.winrt_dev);
        d.ctx->lpVtbl->Release(d.ctx);
        d.dev->lpVtbl->Release(d.dev);
        d.item_interop->lpVtbl->Release(d.item_interop);
        d.pool_stat2->lpVtbl->Release(d.pool_stat2);
        CloseHandle(h_mutex);
        return 0;
    }

    HANDLE h_ov_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    ULONGLONG last_req_ms = GetTickCount64();

    for (;;) {
        // Opportunistically upgrade from WARP to Hardware GPU once background init finishes
        if (h_hw_thread && WaitForSingleObject(h_hw_thread, 0) == WAIT_OBJECT_0) {
            CloseHandle(h_hw_thread);
            h_hw_thread = NULL;
            if (hw_args.ok && hw_args.dev && hw_args.ctx) {
                __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *hw_wdev = wgc_wrap_winrt_dev(hw_args.dev);
                if (hw_wdev) {
                    for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) daemon_close_slot(&d.slots[i]);
                    wgc_close_obj(d.winrt_dev);
                    d.winrt_dev->lpVtbl->Release(d.winrt_dev);
                    d.ctx->lpVtbl->Release(d.ctx);
                    d.dev->lpVtbl->Release(d.dev);
                    d.dev = hw_args.dev;
                    d.ctx = hw_args.ctx;
                    d.winrt_dev = hw_wdev;
                    d.using_hw = 1;
                } else {
                    hw_args.ctx->lpVtbl->Release(hw_args.ctx);
                    hw_args.dev->lpVtbl->Release(hw_args.dev);
                }
            }
        }

        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof(ov));
        ResetEvent(h_ov_ev);
        ov.hEvent = h_ov_ev;

        BOOL connected = ConnectNamedPipe(h_pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                while (!connected) {
                    DWORD w = WaitForSingleObject(h_ov_ev, 1000);
                    if (w == WAIT_OBJECT_0) {
                        DWORD dummy = 0;
                        if (GetOverlappedResult(h_pipe, &ov, &dummy, FALSE)) {
                            connected = TRUE;
                        }
                        break;
                    }
                    ULONGLONG now = GetTickCount64();
                    daemon_evict_stale_slots(&d, now);
                    if (now - last_req_ms > RS_DAEMON_EXIT_IDLE_MS) {
                        CancelIo(h_pipe);
                        goto shutdown;
                    }
                    // Also check HW upgrade while idle so next call immediately uses Hardware GPU!
                    if (h_hw_thread && WaitForSingleObject(h_hw_thread, 0) == WAIT_OBJECT_0) {
                        CloseHandle(h_hw_thread);
                        h_hw_thread = NULL;
                        if (hw_args.ok && hw_args.dev && hw_args.ctx) {
                            __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice *hw_wdev = wgc_wrap_winrt_dev(hw_args.dev);
                            if (hw_wdev) {
                                for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) daemon_close_slot(&d.slots[i]);
                                wgc_close_obj(d.winrt_dev);
                                d.winrt_dev->lpVtbl->Release(d.winrt_dev);
                                d.ctx->lpVtbl->Release(d.ctx);
                                d.dev->lpVtbl->Release(d.dev);
                                d.dev = hw_args.dev;
                                d.ctx = hw_args.ctx;
                                d.winrt_dev = hw_wdev;
                                d.using_hw = 1;
                            } else {
                                hw_args.ctx->lpVtbl->Release(hw_args.ctx);
                                hw_args.dev->lpVtbl->Release(hw_args.dev);
                            }
                        }
                    }
                }
            }
        }

        if (connected) {
            RsDaemonReq req;
            ZeroMemory(&req, sizeof(req));
            if (wgc_pipe_read_ov(h_pipe, h_ov_ev, &req, sizeof(req), 3000) && req.magic == RS_DAEMON_MAGIC) {
                last_req_ms = GetTickCount64();
                daemon_handle_request(&d, h_pipe, h_ov_ev, &req);
                FlushFileBuffers(h_pipe);
            }
            DisconnectNamedPipe(h_pipe);
        }
    }

shutdown:
    for (int i = 0; i < RS_DAEMON_MAX_SLOTS; i++) daemon_close_slot(&d.slots[i]);
    CloseHandle(h_ov_ev);
    CloseHandle(h_pipe);
    if (h_hw_thread) {
        WaitForSingleObject(h_hw_thread, 3000);
        CloseHandle(h_hw_thread);
        if (hw_args.ctx) hw_args.ctx->lpVtbl->Release(hw_args.ctx);
        if (hw_args.dev) hw_args.dev->lpVtbl->Release(hw_args.dev);
    }
    wgc_close_obj(d.winrt_dev);
    d.winrt_dev->lpVtbl->Release(d.winrt_dev);
    d.ctx->lpVtbl->Release(d.ctx);
    d.dev->lpVtbl->Release(d.dev);
    d.item_interop->lpVtbl->Release(d.item_interop);
    d.pool_stat2->lpVtbl->Release(d.pool_stat2);
    CloseHandle(h_mutex);
    return 1;
}
