#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// OS pump command IDs
#define RS_CMD_NONE                 0
#define RS_CMD_CAPTURE_REGION       1
#define RS_CMD_CAPTURE_WINDOW       2
#define RS_CMD_CAPTURE_FULLSCREEN   3
#define RS_CMD_CAPTURE_LAST_REGION  4
#define RS_CMD_OPEN_EDITOR          5
#define RS_CMD_OPEN_FOLDER          6
#define RS_CMD_QUIT                 7
#define RS_CMD_SET_POST_ACTION      8
#define RS_CMD_CAPTURE_OCR          9

// Post-capture popup destination results
#define RS_DEST_CANCEL              0
#define RS_DEST_EDITOR              1
#define RS_DEST_CLIPBOARD           2
#define RS_DEST_QUICKSAVE           3
#define RS_DEST_SAVE_AS             4
#define RS_DEST_COPY_AND_SAVE       5
#define RS_DEST_SAVE_OPEN_FOLDER    6
#define RS_DEST_OCR_CLIPBOARD       7
#define RS_DEST_PIN_TO_SCREEN       8

// Image format IDs for WIC save
#define RS_FMT_PNG                  0
#define RS_FMT_JPG                  1
#define RS_FMT_BMP                  2

// Vulkan Editor Event IDs returned by rs_editor_wait_event
#define RS_EV_NONE                  0
#define RS_EV_CLOSED                1
#define RS_EV_QUIT                  2
#define RS_EV_CAP_REGION            3
#define RS_EV_CAP_WINDOW            4
#define RS_EV_CAP_FULL              5
#define RS_EV_CAP_LAST              6
#define RS_EV_COPY                  7
#define RS_EV_QUICKSAVE             8
#define RS_EV_SAVE_AS               9
#define RS_EV_UNDO                  10
#define RS_EV_REDO                  11
#define RS_EV_CLEAR                 12
#define RS_EV_BEAUTIFY              13
#define RS_EV_OCR                   14
#define RS_EV_PIN                   15
#define RS_EV_OPEN_FOLDER           16
#define RS_EV_SELECT_TOOL           17
#define RS_EV_SELECT_COLOR          18
#define RS_EV_SET_STROKE            19
#define RS_EV_SET_STRENGTH          20
#define RS_EV_ZOOM_FIT              21
#define RS_EV_ZOOM_100              22
#define RS_EV_ZOOM_IN               23
#define RS_EV_ZOOM_OUT              24
#define RS_EV_DRAG_COMMIT           25
#define RS_EV_TOGGLE_CURSOR         26
#define RS_EV_TOGGLE_SOUND          27
#define RS_EV_TOGGLE_AUTOSTART      28
#define RS_EV_SET_POST_ACTION       29
#define RS_EV_SET_FORMAT            30
#define RS_EV_TEXT_CHANGE           31
#define RS_EV_CLAIM_PRTSCN          32

// Capture handle API (rs_capture.c)
void     rs_init_dpi_awareness(void);
uint64_t rs_capture_region_interactive(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len);
uint64_t rs_capture_active_window(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len);
uint64_t rs_capture_fullscreen(int32_t include_cursor, int32_t *out_rect, size_t out_rect_len);
uint64_t rs_capture_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t include_cursor);
int32_t  rs_cap_get_dims(uint64_t handle, uint32_t *out_wh, size_t out_wh_len);
int32_t  rs_cap_get_title(uint64_t handle, uint8_t *out_buf, size_t out_len);
uint64_t rs_cap_copy_rgba(uint64_t handle, uint8_t *out_buf, size_t out_len);
void     rs_cap_free(uint64_t handle);
int32_t  rs_show_post_capture_menu(int32_t width, int32_t height);
int32_t  rs_bench_region_overlay(double *out_ms, size_t out_len);

// WIC save, clipboard, and file dialog API (rs_wic.c)
int32_t  rs_wic_save_rgba(const uint8_t *path, size_t path_len, int32_t fmt, uint32_t jpeg_quality,
                          uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
int32_t  rs_clipboard_set_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
int32_t  rs_clipboard_set_text(const uint8_t *utf8, size_t len);
int32_t  rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                           const uint8_t *default_name, size_t name_len,
                           uint8_t *out_path, size_t out_cap);

// Native Windows 11 Offline WinRT OCR (rs_ocr.c)
int32_t  rs_ocr_extract_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len,
                             uint8_t *out_utf8, size_t out_cap);

// Floating Pin-to-Screen Always-on-Top Window (rs_pin.c)
int32_t  rs_pin_spawn_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
void     rs_pin_close_all(void);

// Lazy Tray Daemon + Hotkeys + OS Utilities (rs_os.c)
int32_t  rs_os_single_instance_acquire(const uint8_t *mutex_name, size_t mlen,
                                       const uint8_t *win_title, size_t tlen);
void     rs_os_single_instance_release(void);
int32_t  rs_os_tray_start(void);
void     rs_os_tray_stop(void);
int32_t  rs_os_wait_command(int32_t *out_arg, size_t out_arg_len, uint32_t timeout_ms);
int32_t  rs_os_poll_command(int32_t *out_arg, size_t out_arg_len);
void     rs_os_tray_notify(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen);
int32_t  rs_os_prtscn_registered(void);
int32_t  rs_os_claim_prtscn(void);
int32_t  rs_os_local_appdata(uint8_t *out_buf, size_t out_cap);
int32_t  rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap);
uint64_t rs_os_local_unix_secs(void);
void     rs_os_open_folder(const uint8_t *path, size_t len);
void     rs_os_set_autostart(int32_t enabled);
void     rs_os_play_shutter(void);

// Lazy Native Vulkan 1.3 Editor Window (rs_editor.c + rs_vulkan.c)
int32_t  rs_editor_open(int32_t x, int32_t y, int32_t w, int32_t h, int32_t maximized, int32_t hidden_smoke);
void     rs_editor_close(void);
int32_t  rs_editor_is_open(void);
int32_t  rs_editor_get_placement(int32_t *out_vals, size_t len);
int32_t  rs_editor_gpu_name(uint8_t *out_buf, size_t out_cap);
void     rs_editor_set_image(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
void     rs_editor_sync_ui(int32_t tool_id, uint32_t color_rgba, int32_t stroke_w, int32_t censor_str,
                           int32_t can_undo, int32_t can_redo, int32_t has_anns,
                           int32_t zoom_fit, int32_t zoom_pct, int32_t post_act, int32_t fmt_id,
                           int32_t inc_cur, int32_t play_snd, int32_t autostart, int32_t prtscn_ok,
                           const uint8_t *status_utf8, size_t status_len,
                           const uint8_t *text_draft, size_t text_len);
int32_t  rs_editor_wait_event(int32_t *out_i32, size_t out_i32_len);
int32_t  rs_editor_get_freehand_pts(int32_t *out_xy, size_t out_xy_len);
int32_t  rs_editor_get_text_draft(uint8_t *out_buf, size_t out_cap);
int32_t  rs_editor_save_window_png(const uint8_t *path, size_t path_len);

#ifdef __cplusplus
}
#endif
