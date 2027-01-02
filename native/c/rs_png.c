// rs_png.c — Fast Multi-Threaded Lossless RGB24 PNG Encoder (RFC 2083 / 1950 / 1951)
// Encodes screenshots directly from RGBA8, BGRA8, or HDR FP16+LUT mapped textures in ~12-18ms
// at 2560x1392 using Sub filtering, 4-byte hash LZ77 + zero-run RLE, Fixed Huffman deflate
// blocks joined via standard RFC 1951 Z_SYNC_FLUSH boundaries, and exact adler32_combine.

#include "rs_png.h"
#include "rs_native.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <intrin.h>
#else
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#endif

static uint32_t g_crc_table[256];
static uint16_t g_lit_code[288];
static uint8_t  g_lit_bits[288];
static uint8_t  g_dist_rev5[32];
static uint16_t g_len_sym[259];
static uint8_t  g_len_eb[259];
static uint16_t g_len_base[259];

static uint16_t png_bitrev(uint16_t v, int n) {
    uint16_t r = 0;
    for (int i = 0; i < n; i++) {
        r = (uint16_t)((r << 1) | (v & 1u));
        v >>= 1;
    }
    return r;
}

static void png_build_tables_once(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        g_crc_table[i] = c;
    }
    for (int s = 0; s <= 143; s++) {
        g_lit_code[s] = png_bitrev((uint16_t)(0x30 + s), 8);
        g_lit_bits[s] = 8;
    }
    for (int s = 144; s <= 255; s++) {
        g_lit_code[s] = png_bitrev((uint16_t)(0x190 + (s - 144)), 9);
        g_lit_bits[s] = 9;
    }
    for (int s = 256; s <= 279; s++) {
        g_lit_code[s] = png_bitrev((uint16_t)(s - 256), 7);
        g_lit_bits[s] = 7;
    }
    for (int s = 280; s <= 287; s++) {
        g_lit_code[s] = png_bitrev((uint16_t)(0xC0 + (s - 280)), 8);
        g_lit_bits[s] = 8;
    }
    for (int d = 0; d < 32; d++) {
        g_dist_rev5[d] = (uint8_t)png_bitrev((uint16_t)d, 5);
    }

    static const uint16_t lb[29] = {
        3,4,5,6,7,8,9,10, 11,13,15,17, 19,23,27,31,
        35,43,51,59, 67,83,99,115, 131,163,195,227, 258
    };
    static const uint8_t le[29] = {
        0,0,0,0,0,0,0,0, 1,1,1,1, 2,2,2,2,
        3,3,3,3, 4,4,4,4, 5,5,5,5, 0
    };
    for (int i = 0; i < 29; i++) {
        int start = lb[i];
        int end = (i == 28) ? 258 : (lb[i + 1] - 1);
        for (int l = start; l <= end; l++) {
            g_len_sym[l] = (uint16_t)(257 + i);
            g_len_eb[l] = le[i];
            g_len_base[l] = lb[i];
        }
    }
}

#ifdef _WIN32
static INIT_ONCE g_png_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK png_init_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    png_build_tables_once();
    return TRUE;
}
static void ensure_png_tables(void) {
    InitOnceExecuteOnce(&g_png_once, png_init_once_cb, NULL, NULL);
}
#else
static pthread_once_t g_png_once = PTHREAD_ONCE_INIT;
static void ensure_png_tables(void) {
    pthread_once(&g_png_once, png_build_tables_once);
}
#endif

static uint32_t png_crc32(const uint8_t *buf, size_t len) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c = g_crc_table[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static uint32_t png_adler32(const uint8_t *buf, size_t len) {
    uint32_t s1 = 1u, s2 = 0u;
    size_t i = 0;
    while (i < len) {
        size_t n = len - i;
        if (n > 5552) n = 5552;
        const uint8_t *p = buf + i;
        size_t k = 0;
        for (; k + 8 <= n; k += 8) {
            s1 += p[k + 0]; s2 += s1; s1 += p[k + 1]; s2 += s1;
            s1 += p[k + 2]; s2 += s1; s1 += p[k + 3]; s2 += s1;
            s1 += p[k + 4]; s2 += s1; s1 += p[k + 5]; s2 += s1;
            s1 += p[k + 6]; s2 += s1; s1 += p[k + 7]; s2 += s1;
        }
        for (; k < n; k++) { s1 += p[k]; s2 += s1; }
        s1 %= 65521u;
        s2 %= 65521u;
        i += n;
    }
    return (s2 << 16) | s1;
}

static uint32_t png_adler32_combine(uint32_t adler1, uint32_t adler2, size_t len2) {
    uint32_t rem = (uint32_t)(len2 % 65521u);
    uint32_t sum1 = adler1 & 0xFFFFu;
    uint32_t sum2 = (uint32_t)(((uint64_t)rem * (uint64_t)sum1) % 65521u);
    sum1 += (adler2 & 0xFFFFu) + 65521u - 1u;
    sum2 += ((adler1 >> 16) & 0xFFFFu) + ((adler2 >> 16) & 0xFFFFu) + 65521u - rem;
    if (sum1 >= 65521u) sum1 -= 65521u;
    if (sum1 >= 65521u) sum1 -= 65521u;
    if (sum2 >= (65521u << 1)) sum2 -= (65521u << 1);
    if (sum2 >= 65521u) sum2 -= 65521u;
    return sum1 | (sum2 << 16);
}

static inline int png_bsr32(uint32_t x) {
#ifdef _WIN32
    unsigned long idx = 0;
    _BitScanReverse(&idx, (unsigned long)x);
    return (int)idx;
#else
    return 31 - __builtin_clz(x);
#endif
}

static inline void png_dist_encode(int dist, int *sym, int *eb, int *ev) {
    static const uint16_t db[30] = {
        1,2,3,4, 5,7,9,13, 17,25,33,49, 65,97,129,193,
        257,385,513,769, 1025,1537,2049,3073, 4097,6145,8193,12289, 16385,24577
    };
    static const uint8_t de[30] = {
        0,0,0,0, 1,1,2,2, 3,3,4,4, 5,5,6,6,
        7,7,8,8, 9,9,10,10, 11,11,12,12, 13,13
    };
    int d = dist - 1;
    int s;
    if (d < 4) {
        s = d;
    } else {
        int idx = png_bsr32((uint32_t)d);
        s = (idx << 1) + ((d >> (idx - 1)) & 1);
    }
    *sym = s;
    *eb = de[s];
    *ev = dist - db[s];
}

typedef struct {
    const uint8_t *src;
    size_t         src_pitch;
    int            w;
    int            y0;
    int            y1;
    int            fmt_kind;
    const uint8_t *hdr_lut;
    int            is_last;
    uint8_t       *out_buf;
    size_t         out_len;
    size_t         raw_len;
    uint32_t       adler;
    int            ok;
} PngChunkTask;

#define PNG_PUT_BITS(val, nbits) do { \
    bb |= ((uint64_t)(val) << bc); \
    bc += (nbits); \
    while (bc >= 8) { \
        if (op < op_end) *op++ = (uint8_t)(bb & 0xFFu); \
        bb >>= 8; \
        bc -= 8; \
    } \
} while (0)

static void run_png_chunk(PngChunkTask *t) {
    int rows = t->y1 - t->y0;
    if (rows <= 0) return;
    size_t row_raw = 1 + (size_t)t->w * 3;
    size_t raw_len = (size_t)rows * row_raw;
    t->raw_len = raw_len;

    uint8_t *raw = (uint8_t *)malloc(raw_len + 16);
    if (!raw) return;

    // 1. Convert RGBA8 / BGRA8 / HDR FP16+LUT -> PNG Sub-filtered RGB24
    if (t->fmt_kind == RS_PNG_FMT_FP16_LUT && t->hdr_lut != NULL) {
        const uint8_t *lut = t->hdr_lut;
        for (int r = 0; r < rows; r++) {
            const uint16_t *sp = (const uint16_t *)(t->src + (size_t)(t->y0 + r) * t->src_pitch);
            uint8_t *dp = raw + (size_t)r * row_raw;
            *dp++ = 1; // Sub filter
            uint8_t pr = lut[sp[0]], pg = lut[sp[1]], pb = lut[sp[2]];
            dp[0] = pr; dp[1] = pg; dp[2] = pb;
            dp += 3; sp += 4;
            for (int x = 1; x < t->w; x++) {
                uint8_t cr = lut[sp[0]], cg = lut[sp[1]], cb = lut[sp[2]];
                dp[0] = (uint8_t)(cr - pr);
                dp[1] = (uint8_t)(cg - pg);
                dp[2] = (uint8_t)(cb - pb);
                pr = cr; pg = cg; pb = cb;
                dp += 3; sp += 4;
            }
        }
    } else {
        const int r_off = (t->fmt_kind == RS_PNG_FMT_BGRA8) ? 2 : 0;
        const int b_off = (t->fmt_kind == RS_PNG_FMT_BGRA8) ? 0 : 2;
        for (int r = 0; r < rows; r++) {
            const uint8_t *sp = t->src + (size_t)(t->y0 + r) * t->src_pitch;
            uint8_t *dp = raw + (size_t)r * row_raw;
            *dp++ = 1; // Sub filter
            uint8_t pr = sp[r_off], pg = sp[1], pb = sp[b_off];
            dp[0] = pr; dp[1] = pg; dp[2] = pb;
            dp += 3; sp += 4;
            for (int x = 1; x < t->w; x++) {
                uint8_t cr = sp[r_off], cg = sp[1], cb = sp[b_off];
                dp[0] = (uint8_t)(cr - pr);
                dp[1] = (uint8_t)(cg - pg);
                dp[2] = (uint8_t)(cb - pb);
                pr = cr; pg = cg; pb = cb;
                dp += 3; sp += 4;
            }
        }
    }
    memset(raw + raw_len, 0, 16);

    t->adler = png_adler32(raw, raw_len);

    size_t out_cap = raw_len + (raw_len / 65535 + 2) * 8 + 64;
    uint8_t *out = (uint8_t *)malloc(out_cap);
    if (!out) { free(raw); return; }

    // 2. Fast LZ77 + Fixed Huffman deflate (BTYPE=01)
    uint32_t htab[8192];
    memset(htab, 0xFF, sizeof(htab));

    uint8_t *op = out;
    uint8_t *op_limit = out + raw_len;
    uint8_t *op_end = out + out_cap;
    uint64_t bb = 0;
    int bc = 0;

    // Header: BFINAL = is_last, BTYPE = 01 (fixed Huffman) -> value (is_last ? 3 : 2)
    PNG_PUT_BITS(t->is_last ? 3u : 2u, 3);

    size_t pos = 0;
    int overflow = 0;
    while (pos < raw_len) {
        if (op >= op_limit) { overflow = 1; break; }
        size_t rem = raw_len - pos;
        if (rem >= 4) {
            uint32_t v;
            memcpy(&v, raw + pos, 4);
            // Fast zero-run RLE (dominant pattern in Sub-filtered desktop UI)
            if (v == 0 && pos >= 1 && raw[pos - 1] == 0) {
                size_t maxm = rem < 258 ? rem : 258;
                size_t mlen = 4;
                while (mlen + 8 <= maxm) {
                    uint64_t z;
                    memcpy(&z, raw + pos + mlen, 8);
                    if (z != 0) break;
                    mlen += 8;
                }
                while (mlen < maxm && raw[pos + mlen] == 0) mlen++;
                int lsym = g_len_sym[mlen];
                PNG_PUT_BITS(g_lit_code[lsym], g_lit_bits[lsym]);
                if (g_len_eb[mlen]) PNG_PUT_BITS(mlen - g_len_base[mlen], g_len_eb[mlen]);
                PNG_PUT_BITS(g_dist_rev5[0], 5); // distance = 1
                pos += mlen;
                continue;
            }
            uint32_t h = (v * 2654435761u) >> 19;
            uint32_t prev = htab[h];
            htab[h] = (uint32_t)pos;
            if (prev != 0xFFFFFFFFu && pos > prev && (pos - prev) <= 32768) {
                uint32_t pv;
                memcpy(&pv, raw + prev, 4);
                if (pv == v) {
                    size_t maxm = rem < 258 ? rem : 258;
                    size_t mlen = 4;
                    while (mlen + 8 <= maxm) {
                        uint64_t a, b;
                        memcpy(&a, raw + pos + mlen, 8);
                        memcpy(&b, raw + prev + mlen, 8);
                        if (a != b) break;
                        mlen += 8;
                    }
                    while (mlen < maxm && raw[pos + mlen] == raw[prev + mlen]) mlen++;
                    int dist = (int)(pos - prev);
                    int lsym = g_len_sym[mlen];
                    PNG_PUT_BITS(g_lit_code[lsym], g_lit_bits[lsym]);
                    if (g_len_eb[mlen]) PNG_PUT_BITS(mlen - g_len_base[mlen], g_len_eb[mlen]);
                    int dsym, deb, dev;
                    png_dist_encode(dist, &dsym, &deb, &dev);
                    PNG_PUT_BITS(g_dist_rev5[dsym], 5);
                    if (deb) PNG_PUT_BITS(dev, deb);
                    pos += mlen;
                    continue;
                }
            }
        }
        uint8_t lit = raw[pos++];
        PNG_PUT_BITS(g_lit_code[lit], g_lit_bits[lit]);
    }

    if (!overflow) {
        // End-of-block symbol (256)
        PNG_PUT_BITS(g_lit_code[256], g_lit_bits[256]);
        if (!t->is_last) {
            // RFC 1951 Z_SYNC_FLUSH: empty stored block (BFINAL=0, BTYPE=00), byte align, 00 00 FF FF
            PNG_PUT_BITS(0u, 3);
            if (bc > 0) { *op++ = (uint8_t)(bb & 0xFFu); bb = 0; bc = 0; }
            *op++ = 0x00; *op++ = 0x00; *op++ = 0xFF; *op++ = 0xFF;
        } else {
            if (bc > 0) { *op++ = (uint8_t)(bb & 0xFFu); bb = 0; bc = 0; }
        }
        t->out_buf = out;
        t->out_len = (size_t)(op - out);
    } else {
        // Incompressible fallback: standard RFC 1951 stored blocks (always byte-aligned!)
        op = out;
        size_t off = 0;
        while (off < raw_len) {
            size_t blen = raw_len - off;
            if (blen > 65535) blen = 65535;
            int last_blk = (t->is_last && (off + blen == raw_len)) ? 1 : 0;
            *op++ = (uint8_t)last_blk;
            uint16_t len16 = (uint16_t)blen;
            uint16_t nlen16 = (uint16_t)(~len16);
            *op++ = (uint8_t)(len16 & 0xFFu);
            *op++ = (uint8_t)(len16 >> 8);
            *op++ = (uint8_t)(nlen16 & 0xFFu);
            *op++ = (uint8_t)(nlen16 >> 8);
            memcpy(op, raw + off, blen);
            op += blen;
            off += blen;
        }
        t->out_buf = out;
        t->out_len = (size_t)(op - out);
    }

    free(raw);
    t->ok = 1;
}

#ifdef _WIN32
static DWORD WINAPI png_chunk_thread_proc(LPVOID arg) {
    run_png_chunk((PngChunkTask *)arg);
    return 0;
}
#else
static void *png_chunk_thread_proc(void *arg) {
    run_png_chunk((PngChunkTask *)arg);
    return NULL;
}
#endif

static void png_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static int png_write_file_utf8(const uint8_t *path_utf8, size_t path_len, const uint8_t *data, size_t len) {
    if (!path_utf8 || path_len == 0 || !data || len == 0) return 0;
#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)path_len, NULL, 0);
    if (wn <= 0) return 0;
    wchar_t *wpath = (wchar_t *)malloc(((size_t)wn + 1) * sizeof(wchar_t));
    if (!wpath) return 0;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)path_len, wpath, wn);
    wpath[wn] = L'\0';

    HANDLE hf = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (hf == INVALID_HANDLE_VALUE) return 0;

    int ok = 1;
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 0x40000000u) chunk = 0x40000000u;
        DWORD nw = 0;
        if (!WriteFile(hf, data + off, (DWORD)chunk, &nw, NULL) || nw != (DWORD)chunk) {
            ok = 0;
            break;
        }
        off += nw;
    }
    CloseHandle(hf);
    return ok;
#else
    char *cpath = (char *)malloc(path_len + 1);
    if (!cpath) return 0;
    memcpy(cpath, path_utf8, path_len);
    cpath[path_len] = '\0';
    FILE *f = fopen(cpath, "wb");
    free(cpath);
    if (!f) return 0;
    int ok = (fwrite(data, 1, len, f) == len) ? 1 : 0;
    if (fclose(f) != 0) ok = 0;
    return ok;
#endif
}

int rs_png_save_pixels(const uint8_t *path_utf8, size_t path_len,
                       const uint8_t *src, size_t src_pitch,
                       int w, int h, int fmt_kind, const uint8_t *hdr_lut) {
    if (!path_utf8 || path_len == 0 || !src || w <= 0 || h <= 0) return 0;
    if ((uint64_t)w * (uint64_t)h > 67108864ULL) return 0;
    ensure_png_tables();

    int n_threads = 1;
    if ((uint64_t)w * (uint64_t)h >= 120000ULL && h >= 32) {
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        n_threads = (int)si.dwNumberOfProcessors;
#else
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        n_threads = (ncpu > 0) ? (int)ncpu : 1;
#endif
        if (n_threads > 8) n_threads = 8;
        if (n_threads > h / 16) n_threads = h / 16;
        if (n_threads < 1) n_threads = 1;
    }

    PngChunkTask tasks[8];
    memset(tasks, 0, sizeof(tasks));

#ifdef _WIN32
    HANDLE threads[8];
    memset(threads, 0, sizeof(threads));
#else
    pthread_t threads[8];
    int thread_ok[8];
    memset(thread_ok, 0, sizeof(thread_ok));
#endif

    for (int i = 0; i < n_threads; i++) {
        tasks[i].src = src;
        tasks[i].src_pitch = src_pitch;
        tasks[i].w = w;
        tasks[i].y0 = (h * i) / n_threads;
        tasks[i].y1 = (h * (i + 1)) / n_threads;
        tasks[i].fmt_kind = fmt_kind;
        tasks[i].hdr_lut = hdr_lut;
        tasks[i].is_last = (i == n_threads - 1) ? 1 : 0;
        if (i > 0) {
#ifdef _WIN32
            threads[i] = CreateThread(NULL, 0, png_chunk_thread_proc, &tasks[i], 0, NULL);
#else
            thread_ok[i] = (pthread_create(&threads[i], NULL, png_chunk_thread_proc, &tasks[i]) == 0) ? 1 : 0;
#endif
        }
    }

    run_png_chunk(&tasks[0]);

    for (int i = 1; i < n_threads; i++) {
#ifdef _WIN32
        if (threads[i]) {
            WaitForSingleObject(threads[i], INFINITE);
            CloseHandle(threads[i]);
        } else {
            run_png_chunk(&tasks[i]);
        }
#else
        if (thread_ok[i]) {
            pthread_join(threads[i], NULL);
        } else {
            run_png_chunk(&tasks[i]);
        }
#endif
    }

    int all_ok = 1;
    size_t zdata_len = 2 + 4; // zlib header (2) + adler32 (4)
    uint32_t total_adler = 1u;
    for (int i = 0; i < n_threads; i++) {
        if (!tasks[i].ok || !tasks[i].out_buf) { all_ok = 0; break; }
        zdata_len += tasks[i].out_len;
        total_adler = png_adler32_combine(total_adler, tasks[i].adler, tasks[i].raw_len);
    }

    int wrote = 0;
    if (all_ok && zdata_len <= 0x7FFFFFFFu) {
        size_t file_len = 8 + (12 + 13) + (12 + zdata_len) + 12;
        uint8_t *file = (uint8_t *)malloc(file_len);
        if (file) {
            uint8_t *p = file;
            static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
            memcpy(p, sig, 8); p += 8;

            // IHDR
            png_put_be32(p, 13u); p += 4;
            uint8_t *ihdr = p;
            memcpy(p, "IHDR", 4); p += 4;
            png_put_be32(p, (uint32_t)w); p += 4;
            png_put_be32(p, (uint32_t)h); p += 4;
            *p++ = 8; // bit depth
            *p++ = 2; // Truecolor RGB24
            *p++ = 0; *p++ = 0; *p++ = 0;
            png_put_be32(p, png_crc32(ihdr, 17)); p += 4;

            // IDAT
            png_put_be32(p, (uint32_t)zdata_len); p += 4;
            uint8_t *idat = p;
            memcpy(p, "IDAT", 4); p += 4;
            *p++ = 0x78; *p++ = 0x01; // zlib header (deflate, 32K window, fast)
            for (int i = 0; i < n_threads; i++) {
                memcpy(p, tasks[i].out_buf, tasks[i].out_len);
                p += tasks[i].out_len;
            }
            png_put_be32(p, total_adler); p += 4;
            png_put_be32(p, png_crc32(idat, 4 + zdata_len)); p += 4;

            // IEND
            static const uint8_t iend[12] = {0,0,0,0, 'I','E','N','D', 0xAE,0x42,0x60,0x82};
            memcpy(p, iend, 12); p += 12;

            wrote = png_write_file_utf8(path_utf8, path_len, file, (size_t)(p - file));
            free(file);
        }
    }

    for (int i = 0; i < n_threads; i++) free(tasks[i].out_buf);
    return wrote;
}

int32_t rs_save_rgba_png(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len,
                         const uint8_t *path_utf8, size_t path_len) {
    if (w == 0 || h == 0 || !rgba || !path_utf8 || path_len == 0) return 0;
    size_t need = (size_t)w * (size_t)h * 4;
    if (rgba_len < need) return 0;
    return rs_png_save_pixels(path_utf8, path_len, rgba, (size_t)w * 4, (int)w, (int)h, RS_PNG_FMT_RGBA8, NULL);
}
