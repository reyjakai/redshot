#pragma once

#include <stddef.h>
#include <stdint.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RsWgcSession RsWgcSession;

// Fast SSE2 BGRA8 -> opaque RGBA8 row converter
void rs_bgra_to_rgba_rows(const uint8_t *src, size_t src_pitch, uint8_t *dst, int w, int h);

// Fast cached 64 KiB LUT for HDR scRGB FP16 -> sRGB 8-bit tone mapping
int   rs_hdr_query_monitor(HMONITOR hmon, float *out_sdr_scale);
int   rs_hdr_any_active_display(void);
float rs_hdr_get_sdr_white_scale(HMONITOR hmon);
const uint8_t *rs_hdr_get_fp16_lut(float sdr_scale);

// Computes DWM visible frame bounds (unclamped) for a window
int rs_get_window_frame_rect(HWND hwnd, RECT *out_ext, RECT *out_win);

// Computes crop sub-rect inside a captured window texture of size (tex_w, tex_h)
void rs_wgc_compute_window_crop(HWND hwnd, int tex_w, int tex_h,
                                int *out_cx, int *out_cy, int *out_w, int *out_h);

// Interior near-uniform blank-frame detector (fmt_kind: RS_PNG_FMT_RGBA8/BGRA8/FP16_LUT)
int rs_pixels_interior_is_uniform(const uint8_t *data, size_t pitch, int w, int h,
                                  int fmt_kind, const uint8_t *hdr_lut);

// Window visibility / occlusion / locked-session helpers
int rs_is_rect_completely_offscreen(const RECT *ext);
int rs_is_window_covered(HWND hwnd, const RECT *ext);
int rs_is_session_locked_or_disconnected(void);

// Internal screen-rect RGBA helper provided by rs_capture.c (used by visible blank fallback)
int rs_capture_screen_rect_rgba(int x, int y, int w, int h, int include_cursor, uint8_t **out_rgba);

// Single-shot per-window capture via Windows.Graphics.Capture (CreateForWindow)
// Returns malloc'd RGBA8 buffer in *out_rgba on success (returns 1), 0 on failure.
int rs_wgc_capture_window_rgba(HWND hwnd, int include_cursor,
                               uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h);

// Zero-copy single-shot WGC capture: keeps staging texture mapped until copy_rgba/save_png + release
typedef struct RsWgcMapped RsWgcMapped;
RsWgcMapped *rs_wgc_capture_window_mapped(HWND hwnd, int include_cursor,
                                          uint32_t *out_w, uint32_t *out_h);
int          rs_wgc_mapped_is_uniform(RsWgcMapped *m);
size_t       rs_wgc_mapped_copy_rgba(RsWgcMapped *m, uint8_t *dst_rgba, size_t dst_cap);
int          rs_wgc_mapped_save_png(RsWgcMapped *m, const uint8_t *path_utf8, size_t path_len);
void         rs_wgc_mapped_free(RsWgcMapped *m);

// Warm persistent WGC capture daemon client hooks (reuses D3D11 device + WinRT factories + cached sessions).
// Return codes:
//   1 = succeeded (filled outputs)
//  -1 = window is minimized
//  -2 = definitive capture error (e.g. covered blank frame; message written to out_err)
//   0 = daemon unavailable (async spawn kicked off; caller should run local in-process capture)
int rs_wgc_daemon_shot_png(HWND hwnd, int include_cursor,
                           const uint8_t *path_utf8, size_t path_len,
                           int32_t *out_rect, uint32_t *out_wh, int32_t *out_method,
                           char *out_title, size_t title_cap,
                           char *out_err, size_t err_cap);
int rs_wgc_daemon_shot_rgba(HWND hwnd, int include_cursor,
                            uint8_t **out_rgba, int32_t *out_rect, uint32_t *out_wh, int32_t *out_method,
                            char *out_title, size_t title_cap,
                            char *out_err, size_t err_cap);

// Single-shot per-window capture via PrintWindow(PW_RENDERFULLCONTENT, with legacy fallback)
// Returns malloc'd RGBA8 buffer in *out_rgba on success (returns 1), 0 on failure.
int rs_printwindow_capture_window_rgba(HWND hwnd, int include_cursor,
                                       uint8_t **out_rgba, uint32_t *out_w, uint32_t *out_h);

// Persistent streaming WGC session for video recording (free-threaded, double-buffered, HDR-aware)
// prefer_warp=1 uses WARP first (~20ms init, ideal for cold single-shot);
// prefer_warp=0 uses Hardware GPU first (2.5ms/frame, ideal for 60fps video).
int  rs_wgc_session_open(RsWgcSession **out_sess, HWND hwnd, int include_cursor,
                         int max_buffers, int prefer_warp, int *out_w, int *out_h, int *out_is_hdr);
// Returns: 1 = new frame copied into dst_bgra (top-down, stride dst_w*4),
//          0 = no new frame arrived within timeout_ms (unchanged),
//         -1 = fatal error or window closed/minimized.
int  rs_wgc_session_grab_bgra(RsWgcSession *sess, uint8_t *dst_bgra, int dst_w, int dst_h,
                              uint32_t timeout_ms);
void rs_wgc_session_close(RsWgcSession *sess);

// Persistent PrintWindow context for video recording fallback (reuses DIB across frames)
typedef struct {
    HDC      mem_dc;
    HBITMAP  dib;
    HGDIOBJ  old_bmp;
    uint8_t *bits;
    int      dib_w;
    int      dib_h;
} RsPrintWinCtx;

void rs_printwin_ctx_init(RsPrintWinCtx *ctx);
void rs_printwin_ctx_close(RsPrintWinCtx *ctx);
int  rs_printwin_ctx_grab_bgra(RsPrintWinCtx *ctx, HWND hwnd, uint8_t *dst_bgra, int dst_w, int dst_h);

#ifdef __cplusplus
}
#endif
