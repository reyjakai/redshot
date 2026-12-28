// rs_wic.c — Native Windows WIC PNG/JPEG/BMP encoder, multi-format clipboard
// image export (CF_DIBV5 + CF_DIB + PNG), and native Save As file dialog.

#include "rs_native.h"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <stdlib.h>
#include <string.h>

static wchar_t *utf8_to_wide(const uint8_t *src, size_t len) {
    if (src == NULL || len == 0) {
        wchar_t *e = (wchar_t *)calloc(1, sizeof(wchar_t));
        return e;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, NULL, 0);
    if (n <= 0) return (wchar_t *)calloc(1, sizeof(wchar_t));
    wchar_t *buf = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
    if (buf == NULL) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)len, buf, n);
    buf[n] = L'\0';
    return buf;
}

static int encode_rgba_to_stream(IStream *stream, int32_t fmt, uint32_t jpeg_quality,
                                 uint32_t w, uint32_t h, const uint8_t *rgba) {
    if (stream == NULL || rgba == NULL || w == 0 || h == 0) return 0;

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int did_com = SUCCEEDED(hr_com);

    IWICImagingFactory *factory = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IPropertyBag2 *props = NULL;
    uint8_t *bgra = NULL;
    int ok = 0;

    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || factory == NULL) goto cleanup;

    const GUID *fmt_guid = &GUID_ContainerFormatPng;
    if (fmt == RS_FMT_JPG) fmt_guid = &GUID_ContainerFormatJpeg;
    else if (fmt == RS_FMT_BMP) fmt_guid = &GUID_ContainerFormatBmp;

    hr = IWICImagingFactory_CreateEncoder(factory, fmt_guid, NULL, &encoder);
    if (FAILED(hr) || encoder == NULL) goto cleanup;

    hr = IWICBitmapEncoder_Initialize(encoder, stream, WICBitmapEncoderNoCache);
    if (FAILED(hr)) goto cleanup;

    hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, &props);
    if (FAILED(hr) || frame == NULL) goto cleanup;

    if (fmt == RS_FMT_JPG && props != NULL) {
        PROPBAG2 opt;
        ZeroMemory(&opt, sizeof(opt));
        opt.pstrName = L"ImageQuality";
        VARIANT val;
        VariantInit(&val);
        val.vt = VT_R4;
        uint32_t q = jpeg_quality;
        if (q < 10) q = 10;
        if (q > 100) q = 100;
        val.fltVal = (float)q / 100.0f;
        IPropertyBag2_Write(props, 1, &opt, &val);
    }

    hr = IWICBitmapFrameEncode_Initialize(frame, props);
    if (FAILED(hr)) goto cleanup;

    hr = IWICBitmapFrameEncode_SetSize(frame, w, h);
    if (FAILED(hr)) goto cleanup;

    WICPixelFormatGUID pix_fmt = (fmt == RS_FMT_JPG) ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    hr = IWICBitmapFrameEncode_SetPixelFormat(frame, &pix_fmt);
    if (FAILED(hr)) goto cleanup;

    if (IsEqualGUID(&pix_fmt, &GUID_WICPixelFormat24bppBGR)) {
        uint32_t stride = ((w * 3 + 3) & ~3u);
        bgra = (uint8_t *)malloc((size_t)stride * (size_t)h);
        if (bgra == NULL) goto cleanup;
        for (uint32_t y = 0; y < h; y++) {
            const uint8_t *s = rgba + (size_t)y * (size_t)w * 4;
            uint8_t *d = bgra + (size_t)y * (size_t)stride;
            for (uint32_t x = 0; x < w; x++) {
                d[x * 3 + 0] = s[x * 4 + 2];
                d[x * 3 + 1] = s[x * 4 + 1];
                d[x * 3 + 2] = s[x * 4 + 0];
            }
        }
        hr = IWICBitmapFrameEncode_WritePixels(frame, h, stride, stride * h, bgra);
    } else {
        uint32_t stride = w * 4;
        bgra = (uint8_t *)malloc((size_t)stride * (size_t)h);
        if (bgra == NULL) goto cleanup;
        size_t npx = (size_t)w * (size_t)h;
        for (size_t i = 0; i < npx; i++) {
            bgra[i * 4 + 0] = rgba[i * 4 + 2];
            bgra[i * 4 + 1] = rgba[i * 4 + 1];
            bgra[i * 4 + 2] = rgba[i * 4 + 0];
            bgra[i * 4 + 3] = rgba[i * 4 + 3];
        }
        hr = IWICBitmapFrameEncode_WritePixels(frame, h, stride, stride * h, bgra);
    }
    if (FAILED(hr)) goto cleanup;

    hr = IWICBitmapFrameEncode_Commit(frame);
    if (FAILED(hr)) goto cleanup;
    hr = IWICBitmapEncoder_Commit(encoder);
    if (FAILED(hr)) goto cleanup;

    ok = 1;

cleanup:
    if (bgra) free(bgra);
    if (props) IPropertyBag2_Release(props);
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (factory) IWICImagingFactory_Release(factory);
    if (did_com) CoUninitialize();
    return ok;
}

int32_t rs_wic_save_rgba(const uint8_t *path, size_t path_len, int32_t fmt, uint32_t jpeg_quality,
                         uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (path == NULL || path_len == 0 || rgba == NULL || w == 0 || h == 0) return 0;
    if (rgba_len < (size_t)w * (size_t)h * 4) return 0;

    wchar_t *wpath = utf8_to_wide(path, path_len);
    if (wpath == NULL || wpath[0] == L'\0') {
        free(wpath);
        return 0;
    }

    // Ensure parent directory exists
    wchar_t *dir = _wcsdup(wpath);
    if (dir != NULL) {
        PathRemoveFileSpecW(dir);
        if (dir[0] != L'\0') {
            CreateDirectoryW(dir, NULL);
        }
        free(dir);
    }

    IStream *stream = NULL;
    HRESULT hr = SHCreateStreamOnFileEx(wpath, STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE,
                                        FILE_ATTRIBUTE_NORMAL, TRUE, NULL, &stream);
    free(wpath);
    if (FAILED(hr) || stream == NULL) return 0;

    int ok = encode_rgba_to_stream(stream, fmt, jpeg_quality, w, h, rgba);
    IStream_Commit(stream, STGC_DEFAULT);
    IStream_Release(stream);
    return ok ? 1 : 0;
}

int32_t rs_clipboard_set_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (rgba == NULL || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;

    // 1. Build CF_DIB (bottom-up 32bpp BGRA) — universal Windows clipboard format
    size_t px_bytes = (size_t)w * (size_t)h * 4;
    size_t dib_size = sizeof(BITMAPINFOHEADER) + px_bytes;
    HGLOBAL h_dib = GlobalAlloc(GMEM_MOVEABLE, dib_size);
    if (h_dib == NULL) return 0;
    uint8_t *p_dib = (uint8_t *)GlobalLock(h_dib);
    if (p_dib == NULL) {
        GlobalFree(h_dib);
        return 0;
    }

    BITMAPINFOHEADER *bih = (BITMAPINFOHEADER *)p_dib;
    ZeroMemory(bih, sizeof(*bih));
    bih->biSize = sizeof(BITMAPINFOHEADER);
    bih->biWidth = (LONG)w;
    bih->biHeight = (LONG)h; // positive = bottom-up
    bih->biPlanes = 1;
    bih->biBitCount = 32;
    bih->biCompression = BI_RGB;
    bih->biSizeImage = (DWORD)px_bytes;

    uint8_t *dst_px = p_dib + sizeof(BITMAPINFOHEADER);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *s = rgba + (size_t)(h - 1 - y) * (size_t)w * 4;
        uint8_t *d = dst_px + (size_t)y * (size_t)w * 4;
        for (uint32_t x = 0; x < w; x++) {
            d[x * 4 + 0] = s[x * 4 + 2];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = s[x * 4 + 0];
            d[x * 4 + 3] = 255;
        }
    }
    GlobalUnlock(h_dib);

    // 2. Also encode PNG to HGLOBAL for Discord / Chromium / modern apps
    HGLOBAL h_png = NULL;
    IStream *mem_stream = NULL;
    if (SUCCEEDED(CreateStreamOnHGlobal(NULL, FALSE, &mem_stream)) && mem_stream != NULL) {
        if (encode_rgba_to_stream(mem_stream, RS_FMT_PNG, 95, w, h, rgba)) {
            GetHGlobalFromStream(mem_stream, &h_png);
        }
        IStream_Release(mem_stream);
    }

    int ok = 0;
    if (OpenClipboard(NULL)) {
        EmptyClipboard();
        if (SetClipboardData(CF_DIB, h_dib) != NULL) {
            h_dib = NULL; // owned by clipboard now
            ok = 1;
        }
        if (h_png != NULL) {
            UINT png_fmt = RegisterClipboardFormatW(L"PNG");
            if (png_fmt != 0 && SetClipboardData(png_fmt, h_png) != NULL) {
                h_png = NULL;
            }
        }
        CloseClipboard();
    }

    if (h_dib != NULL) GlobalFree(h_dib);
    if (h_png != NULL) GlobalFree(h_png);
    return ok;
}

int32_t rs_clipboard_set_text(const uint8_t *utf8, size_t len) {
    if (utf8 == NULL || len == 0) return 0;
    wchar_t *w = utf8_to_wide(utf8, len);
    if (w == NULL) return 0;
    size_t bytes = (wcslen(w) + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg == NULL) {
        free(w);
        return 0;
    }
    void *dst = GlobalLock(hg);
    memcpy(dst, w, bytes);
    GlobalUnlock(hg);
    free(w);

    int ok = 0;
    if (OpenClipboard(NULL)) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, hg) != NULL) {
            hg = NULL;
            ok = 1;
        }
        CloseClipboard();
    }
    if (hg != NULL) GlobalFree(hg);
    return ok;
}

int32_t rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                          const uint8_t *default_name, size_t name_len,
                          uint8_t *out_path, size_t out_cap) {
    if (out_path == NULL || out_cap == 0) return 0;

    wchar_t *wdir = utf8_to_wide(default_dir, dir_len);
    wchar_t *wname = utf8_to_wide(default_name, name_len);
    wchar_t file_buf[MAX_PATH * 2];
    ZeroMemory(file_buf, sizeof(file_buf));
    if (wname != NULL) {
        wcsncpy(file_buf, wname, (MAX_PATH * 2) - 1);
    }

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"PNG Image (*.png)\0*.png\0JPEG Image (*.jpg)\0*.jpg\0Bitmap (*.bmp)\0*.bmp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH * 2;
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
