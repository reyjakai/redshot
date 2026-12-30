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
#define RS_CMD_CHECK_UPDATE         10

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

// Raw OS window event IDs returned by rs_win_wait_event (handled in pure Blood EditorUi)
#define RS_WIN_EV_NONE              0
#define RS_WIN_EV_CLOSE             1
#define RS_WIN_EV_RESIZE            2
#define RS_WIN_EV_PAINT             3
#define RS_WIN_EV_MOUSE_MOVE        4
#define RS_WIN_EV_MOUSE_DOWN        5
#define RS_WIN_EV_MOUSE_UP          6
#define RS_WIN_EV_KEY_DOWN          7
#define RS_WIN_EV_CHAR              8
#define RS_WIN_EV_ENTER_SIZEMOVE    9
#define RS_WIN_EV_EXIT_SIZEMOVE     10

#define RS_MOD_CTRL                 1
#define RS_MOD_SHIFT                2
#define RS_MOD_ALT                  4

// Capture handle API (rs_capture.c / linux/rs_linux_capture.c)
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

// Win32 Clipboard (receives Blood-encoded CF_DIB + PNG bytes) & Save As dialog
int32_t  rs_clipboard_set_dib_and_png(const uint8_t *dib, size_t dib_len,
                                      const uint8_t *png, size_t png_len);
int32_t  rs_clipboard_set_text(const uint8_t *utf8, size_t len);
int32_t  rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                           const uint8_t *default_name, size_t name_len,
                           uint8_t *out_path, size_t out_cap);

// Native Windows 11 Offline WinRT OCR (rs_ocr.c; Linux runs tesseract in pure Blood)
int32_t  rs_ocr_extract_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len,
                             uint8_t *out_utf8, size_t out_cap);

// Floating Pin-to-Screen Always-on-Top Window (rs_pin.c / linux/rs_linux_capture.c)
int32_t  rs_pin_spawn_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
void     rs_pin_close_all(void);

// Lazy Tray Daemon + Global Hotkeys + Minimal OS Utilities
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
int32_t  rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap);
int32_t  rs_os_self_exe(uint8_t *out_buf, size_t out_cap);
int32_t  rs_os_confirm_dialog(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen);
void     rs_os_open_folder(const uint8_t *path, size_t len);
void     rs_os_set_autostart(int32_t enabled);
void     rs_os_play_shutter(void);

// Thin Native Window + Lazy Vulkan 1.3 Surface Presenter (rs_window.c / linux/rs_linux_window.c)
int32_t  rs_win_open(int32_t x, int32_t y, int32_t w, int32_t h,
                     int32_t maximized, int32_t hidden_smoke,
                     const uint8_t *title, size_t title_len);
void     rs_win_close(void);
int32_t  rs_win_is_open(void);
int32_t  rs_win_get_size(int32_t *out_wh, size_t len);
int32_t  rs_win_get_placement(int32_t *out_vals, size_t len);
int32_t  rs_win_gpu_name(uint8_t *out_buf, size_t out_cap);
int32_t  rs_win_present_bgra(uint32_t w, uint32_t h, const uint8_t *bgra, size_t bgra_len);
int32_t  rs_win_wait_event(int32_t *out_args, size_t out_args_len);

#ifdef __cplusplus
}
#endif
