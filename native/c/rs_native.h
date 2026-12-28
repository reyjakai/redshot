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

// Post-capture popup destination results
#define RS_DEST_CANCEL              0
#define RS_DEST_EDITOR              1
#define RS_DEST_CLIPBOARD           2
#define RS_DEST_QUICKSAVE           3
#define RS_DEST_SAVE_AS             4
#define RS_DEST_COPY_AND_SAVE       5
#define RS_DEST_SAVE_OPEN_FOLDER    6

// Image format IDs for WIC save
#define RS_FMT_PNG                  0
#define RS_FMT_JPG                  1
#define RS_FMT_BMP                  2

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

// WIC save, clipboard, and file dialog API (rs_wic.c)
int32_t  rs_wic_save_rgba(const uint8_t *path, size_t path_len, int32_t fmt, uint32_t jpeg_quality,
                          uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
int32_t  rs_clipboard_set_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len);
int32_t  rs_clipboard_set_text(const uint8_t *utf8, size_t len);
int32_t  rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                           const uint8_t *default_name, size_t name_len,
                           uint8_t *out_path, size_t out_cap);

// OS, tray, hotkeys, paths, notifications (rs_os.c)
int32_t  rs_os_single_instance_acquire(const uint8_t *mutex_name, size_t mlen,
                                       const uint8_t *win_title, size_t tlen);
void     rs_os_single_instance_release(void);
int32_t  rs_os_attach_window(const uint8_t *win_title, size_t tlen);
void     rs_os_shutdown(void);
void     rs_os_set_minimize_to_tray(int32_t enabled);
void     rs_os_allow_quit(int32_t allow);
void     rs_os_show_window(void);
void     rs_os_hide_window(void);
int32_t  rs_os_is_window_visible(void);
int32_t  rs_os_get_window_placement(int32_t *out_vals, size_t len);
void     rs_os_restore_window_placement(int32_t x, int32_t y, int32_t w, int32_t h);
void     rs_os_maximize_window(void);
int32_t  rs_os_poll_command(int32_t *out_arg, size_t out_arg_len);
void     rs_os_wake_ui(void);
void     rs_os_tray_notify(const uint8_t *title, size_t tlen, const uint8_t *body, size_t blen);
int32_t  rs_os_prtscn_registered(void);
int32_t  rs_os_local_appdata(uint8_t *out_buf, size_t out_cap);
int32_t  rs_os_pictures_dir(uint8_t *out_buf, size_t out_cap);
uint64_t rs_os_local_unix_secs(void);
void     rs_os_open_folder(const uint8_t *path, size_t len);
void     rs_os_set_autostart(int32_t enabled);
void     rs_os_play_shutter(void);

#ifdef __cplusplus
}
#endif
