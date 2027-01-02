// rs_ocr.c — Offline local Windows 11 Neural OCR via WinRT Windows.Media.Ocr
// Runs on a dedicated MTA worker thread so RoInitialize(RO_INIT_MULTITHREADED) never
// conflicts with the GUI thread's STA COM apartment, and preserves line breaks via OcrResult.Lines!

#include "rs_native.h"

#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.graphics.imaging.h>
#include <windows.media.ocr.h>
#include <stdlib.h>
#include <string.h>

static const IID RS_IID_ISoftwareBitmapFactory =
    {0xc99feb69, 0x2d62, 0x4d47, {0xa6, 0xb3, 0x4f, 0xdb, 0x6a, 0x07, 0xfd, 0xf8}};
static const IID RS_IID_IOcrEngineStatics =
    {0x5bffa85a, 0x3384, 0x3540, {0x99, 0x40, 0x69, 0x91, 0x20, 0xd4, 0x28, 0xa8}};
static const IID RS_IID_IMemoryBufferByteAccess =
    {0x5b0d3235, 0x4dba, 0x4d44, {0x86, 0x5e, 0x8f, 0x1d, 0x0e, 0x4f, 0xd0, 0x4d}};
static const IID RS_IID_IAsyncInfo =
    {0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const IID RS_IID_IMemoryBuffer =
    {0xfbc4dd2a, 0x245b, 0x11e4, {0xaf, 0x98, 0x68, 0x94, 0x23, 0x26, 0x0c, 0xf8}};
static const IID RS_IID_IClosable =
    {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};

typedef struct IMemoryBufferByteAccessVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **ppvObject);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG   (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetBuffer)(void *This, BYTE **value, UINT32 *capacity);
} IMemoryBufferByteAccessVtbl;

typedef struct IMemoryBufferByteAccess {
    const IMemoryBufferByteAccessVtbl *lpVtbl;
} IMemoryBufferByteAccess;

static HSTRING make_hs(const wchar_t *s) {
    HSTRING h = NULL;
    WindowsCreateString(s, (UINT32)wcslen(s), &h);
    return h;
}

typedef struct {
    uint32_t       w;
    uint32_t       h;
    const uint8_t *rgba;
    uint8_t       *out_utf8;
    size_t         out_cap;
    int32_t        out_n;
} OcrJob;

static void append_utf8_hstring(HSTRING hs, uint8_t *out, size_t cap, size_t *pos, int add_newline) {
    if (!hs || !out || !pos || *pos >= cap) return;
    UINT32 wlen = 0;
    const wchar_t *wstr = WindowsGetStringRawBuffer(hs, &wlen);
    if (!wstr || wlen == 0) return;
    if (add_newline && *pos + 2 <= cap) {
        out[(*pos)++] = '\r';
        out[(*pos)++] = '\n';
    }
    int rem = (int)(cap - *pos);
    if (rem <= 0) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, wstr, (int)wlen, (char *)(out + *pos), rem, NULL, NULL);
    if (n > 0) *pos += (size_t)n;
}

static DWORD WINAPI ocr_worker_thread(LPVOID arg) {
    OcrJob *job = (OcrJob *)arg;
    HRESULT hr_ro = RoInitialize(RO_INIT_MULTITHREADED);
    int did_ro = SUCCEEDED(hr_ro);

    HSTRING hs_sb = NULL, hs_ocr = NULL, hs_txt = NULL;
    __x_ABI_CWindows_CGraphics_CImaging_CISoftwareBitmapFactory *sb_fac = NULL;
    __x_ABI_CWindows_CGraphics_CImaging_CISoftwareBitmap *sb = NULL;
    __x_ABI_CWindows_CGraphics_CImaging_CIBitmapBuffer *bb = NULL;
    __x_ABI_CWindows_CFoundation_CIMemoryBuffer *mb = NULL;
    __x_ABI_CWindows_CFoundation_CIMemoryBufferReference *mbr = NULL;
    IMemoryBufferByteAccess *access = NULL;
    __x_ABI_CWindows_CMedia_COcr_CIOcrEngineStatics *ocr_stat = NULL;
    __x_ABI_CWindows_CMedia_COcr_CIOcrEngine *engine = NULL;
    __FIAsyncOperation_1_Windows__CMedia__COcr__COcrResult *op = NULL;
    IAsyncInfo *ainfo = NULL;
    __x_ABI_CWindows_CMedia_COcr_CIOcrResult *res = NULL;
    __FIVectorView_1_Windows__CMedia__COcr__COcrLine *lines = NULL;

    hs_sb = make_hs(L"Windows.Graphics.Imaging.SoftwareBitmap");
    HRESULT hr = RoGetActivationFactory(hs_sb, &RS_IID_ISoftwareBitmapFactory, (void **)&sb_fac);
    if (FAILED(hr) || sb_fac == NULL) goto cleanup;

    hr = sb_fac->lpVtbl->CreateWithAlpha(
        sb_fac,
        BitmapPixelFormat_Rgba8,
        (INT32)job->w,
        (INT32)job->h,
        BitmapAlphaMode_Premultiplied,
        &sb
    );
    if (FAILED(hr) || sb == NULL) goto cleanup;

    hr = sb->lpVtbl->LockBuffer(sb, BitmapBufferAccessMode_Write, &bb);
    if (FAILED(hr) || bb == NULL) goto cleanup;

    __x_ABI_CWindows_CGraphics_CImaging_CBitmapPlaneDescription plane;
    ZeroMemory(&plane, sizeof(plane));
    bb->lpVtbl->GetPlaneDescription(bb, 0, &plane);

    hr = bb->lpVtbl->QueryInterface(bb, &RS_IID_IMemoryBuffer, (void **)&mb);
    if (FAILED(hr) || mb == NULL) goto cleanup;

    hr = mb->lpVtbl->CreateReference(mb, &mbr);
    if (FAILED(hr) || mbr == NULL) goto cleanup;

    hr = mbr->lpVtbl->QueryInterface(mbr, &RS_IID_IMemoryBufferByteAccess, (void **)&access);
    if (FAILED(hr) || access == NULL) goto cleanup;

    BYTE *dst = NULL;
    UINT32 cap = 0;
    hr = access->lpVtbl->GetBuffer(access, &dst, &cap);
    if (FAILED(hr) || dst == NULL) goto cleanup;

    for (uint32_t y = 0; y < job->h; y++) {
        size_t off = (size_t)plane.StartIndex + (size_t)y * (size_t)plane.Stride;
        if (off + (size_t)job->w * 4 <= cap) {
            memcpy(dst + off, job->rgba + (size_t)y * (size_t)job->w * 4, (size_t)job->w * 4);
        }
    }

    access->lpVtbl->Release(access); access = NULL;
    __x_ABI_CWindows_CFoundation_CIClosable *cl_r = NULL;
    if (SUCCEEDED(mbr->lpVtbl->QueryInterface(mbr, &RS_IID_IClosable, (void **)&cl_r)) && cl_r) {
        cl_r->lpVtbl->Close(cl_r);
        cl_r->lpVtbl->Release(cl_r);
    }
    mbr->lpVtbl->Release(mbr); mbr = NULL;
    mb->lpVtbl->Release(mb); mb = NULL;
    __x_ABI_CWindows_CFoundation_CIClosable *cl_b = NULL;
    if (SUCCEEDED(bb->lpVtbl->QueryInterface(bb, &RS_IID_IClosable, (void **)&cl_b)) && cl_b) {
        cl_b->lpVtbl->Close(cl_b);
        cl_b->lpVtbl->Release(cl_b);
    }
    bb->lpVtbl->Release(bb); bb = NULL;

    hs_ocr = make_hs(L"Windows.Media.Ocr.OcrEngine");
    hr = RoGetActivationFactory(hs_ocr, &RS_IID_IOcrEngineStatics, (void **)&ocr_stat);
    if (FAILED(hr) || ocr_stat == NULL) goto cleanup;

    hr = ocr_stat->lpVtbl->TryCreateFromUserProfileLanguages(ocr_stat, &engine);
    if (FAILED(hr) || engine == NULL) goto cleanup;

    hr = engine->lpVtbl->RecognizeAsync(engine, sb, &op);
    if (FAILED(hr) || op == NULL) goto cleanup;

    hr = op->lpVtbl->QueryInterface(op, &RS_IID_IAsyncInfo, (void **)&ainfo);
    if (FAILED(hr) || ainfo == NULL) goto cleanup;

    // Wait up to 15 seconds on this dedicated MTA thread
    for (int wait = 0; wait < 1500; wait++) {
        AsyncStatus st = Started;
        if (FAILED(ainfo->lpVtbl->get_Status(ainfo, &st)) || st != Started) break;
        Sleep(10);
    }

    AsyncStatus final_st = Error;
    if (SUCCEEDED(ainfo->lpVtbl->get_Status(ainfo, &final_st)) && final_st == Completed) {
        if (SUCCEEDED(op->lpVtbl->GetResults(op, &res)) && res != NULL) {
            size_t pos = 0;
            // Prefer per-line extraction so multi-line captures preserve line breaks!
            if (SUCCEEDED(res->lpVtbl->get_Lines(res, &lines)) && lines != NULL) {
                unsigned int n_lines = 0;
                if (SUCCEEDED(lines->lpVtbl->get_Size(lines, &n_lines)) && n_lines > 0) {
                    for (unsigned int i = 0; i < n_lines; i++) {
                        __x_ABI_CWindows_CMedia_COcr_CIOcrLine *line = NULL;
                        if (SUCCEEDED(lines->lpVtbl->GetAt(lines, i, &line)) && line != NULL) {
                            HSTRING hs_line = NULL;
                            if (SUCCEEDED(line->lpVtbl->get_Text(line, &hs_line)) && hs_line != NULL) {
                                append_utf8_hstring(hs_line, job->out_utf8, job->out_cap, &pos, pos > 0);
                                WindowsDeleteString(hs_line);
                            }
                            line->lpVtbl->Release(line);
                        }
                    }
                }
            }
            if (pos == 0 && SUCCEEDED(res->lpVtbl->get_Text(res, &hs_txt)) && hs_txt != NULL) {
                append_utf8_hstring(hs_txt, job->out_utf8, job->out_cap, &pos, 0);
            }
            job->out_n = (int32_t)pos;
        }
    }

cleanup:
    if (lines) lines->lpVtbl->Release(lines);
    if (hs_txt) WindowsDeleteString(hs_txt);
    if (res) res->lpVtbl->Release(res);
    if (ainfo) ainfo->lpVtbl->Release(ainfo);
    if (op) op->lpVtbl->Release(op);
    if (engine) engine->lpVtbl->Release(engine);
    if (ocr_stat) ocr_stat->lpVtbl->Release(ocr_stat);
    if (access) access->lpVtbl->Release(access);
    if (mbr) mbr->lpVtbl->Release(mbr);
    if (mb) mb->lpVtbl->Release(mb);
    if (bb) bb->lpVtbl->Release(bb);
    if (sb) sb->lpVtbl->Release(sb);
    if (sb_fac) sb_fac->lpVtbl->Release(sb_fac);
    if (hs_ocr) WindowsDeleteString(hs_ocr);
    if (hs_sb) WindowsDeleteString(hs_sb);
    if (did_ro) RoUninitialize();
    return 0;
}

int32_t rs_ocr_extract_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len,
                            uint8_t *out_utf8, size_t out_cap) {
    if (rgba == NULL || w == 0 || h == 0 || out_utf8 == NULL || out_cap == 0) return 0;
    if (rgba_len < (size_t)w * (size_t)h * 4) return 0;

    OcrJob job;
    ZeroMemory(&job, sizeof(job));
    job.w = w;
    job.h = h;
    job.rgba = rgba;
    job.out_utf8 = out_utf8;
    job.out_cap = out_cap;

    HANDLE th = CreateThread(NULL, 0, ocr_worker_thread, &job, 0, NULL);
    if (th == NULL) return 0;
    WaitForSingleObject(th, 16000);
    CloseHandle(th);
    return job.out_n;
}
