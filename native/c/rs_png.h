#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RS_PNG_FMT_RGBA8     0
#define RS_PNG_FMT_BGRA8     1
#define RS_PNG_FMT_FP16_LUT  2

// Fast parallel lossless RGB24 PNG encoder (RFC 2083 + RFC 1950 + RFC 1951).
// Writes directly from RGBA8, BGRA8, or FP16+LUT staging rows without intermediate full-frame copies.
// Returns 1 on success, 0 on failure.
int rs_png_save_pixels(const uint8_t *path_utf8, size_t path_len,
                       const uint8_t *src, size_t src_pitch,
                       int w, int h, int fmt_kind, const uint8_t *hdr_lut);

#ifdef __cplusplus
}
#endif
