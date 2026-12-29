// rs_linux_io.c — Native Linux PNG/BMP encoder (zero external link deps!),
// Clipboard (wl-copy / xclip / xsel), Save As dialog (zenity / kdialog), and Local OCR (tesseract).

#include "rs_native.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// ============================================================================
// Pure-C PNG Writer (uses libz.so.1 compress2 via dlopen if present, else valid
// uncompressed RFC-1950 zlib blocks — 100% spec compliant on every Linux distro!)
// ============================================================================

static uint32_t crc32_buf(const uint8_t *buf, size_t len) {
    static uint32_t tbl[256];
    static int init = 0;
    if (!init) {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
            tbl[n] = c;
        }
        init = 1;
    }
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < len; i++) c = tbl[(c ^ buf[i]) & 0xffu] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

static uint32_t adler32_buf(const uint8_t *buf, size_t len) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; i++) {
        a = (a + buf[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static int write_chunk(uint8_t **out, size_t *out_len, size_t *out_cap,
                       const char tag[4], const uint8_t *data, uint32_t len) {
    size_t need = *out_len + 12 + (size_t)len;
    if (need > *out_cap) {
        size_t nc = (*out_cap == 0) ? (need + 4096) : (*out_cap * 2 + need);
        uint8_t *nb = (uint8_t *)realloc(*out, nc);
        if (!nb) return 0;
        *out = nb;
        *out_cap = nc;
    }
    uint8_t *p = *out + *out_len;
    put_be32(p, len);
    memcpy(p + 4, tag, 4);
    if (len > 0 && data) memcpy(p + 8, data, len);
    uint32_t crc = crc32_buf(p + 4, (size_t)len + 4);
    put_be32(p + 8 + len, crc);
    *out_len += 12 + (size_t)len;
    return 1;
}

typedef int (*PfnCompress2)(uint8_t *, unsigned long *, const uint8_t *, unsigned long, int);
typedef unsigned long (*PfnCompressBound)(unsigned long);

static int encode_png_mem(uint32_t w, uint32_t h, const uint8_t *rgba,
                          uint8_t **out_png, size_t *out_len) {
    if (!rgba || w == 0 || h == 0) return 0;
    size_t row_bytes = (size_t)w * 4;
    size_t raw_len = ((size_t)row_bytes + 1) * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) return 0;
    for (uint32_t y = 0; y < h; y++) {
        raw[(size_t)y * (row_bytes + 1)] = 0; // filter None
        memcpy(raw + (size_t)y * (row_bytes + 1) + 1, rgba + (size_t)y * row_bytes, row_bytes);
    }

    // Try runtime libz.so.1 for fast deflate compression, else stored RFC-1950 blocks
    uint8_t *zbuf = NULL;
    size_t zlen = 0;
    static void *z_lib = NULL;
    static PfnCompress2 z_comp2 = NULL;
    static PfnCompressBound z_bound = NULL;
    static int z_tried = 0;
    if (!z_tried) {
        z_tried = 1;
        z_lib = dlopen("libz.so.1", RTLD_LAZY);
        if (!z_lib) z_lib = dlopen("libz.so", RTLD_LAZY);
        if (z_lib) {
            z_comp2 = (PfnCompress2)dlsym(z_lib, "compress2");
            z_bound = (PfnCompressBound)dlsym(z_lib, "compressBound");
        }
    }
    if (z_comp2 && z_bound) {
        unsigned long cap = z_bound((unsigned long)raw_len);
        zbuf = (uint8_t *)malloc((size_t)cap);
        if (zbuf) {
            unsigned long dl = cap;
            if (z_comp2(zbuf, &dl, raw, (unsigned long)raw_len, 3) == 0) {
                zlen = (size_t)dl;
            } else {
                free(zbuf);
                zbuf = NULL;
            }
        }
    }
    if (!zbuf) {
        // Fallback: valid uncompressed RFC-1950 zlib stream (works with zero zlib!)
        size_t nblocks = (raw_len + 65534) / 65535;
        if (nblocks == 0) nblocks = 1;
        zbuf = (uint8_t *)malloc(2 + raw_len + nblocks * 5 + 4);
        if (!zbuf) { free(raw); return 0; }
        size_t pos = 0;
        zbuf[pos++] = 0x78;
        zbuf[pos++] = 0x01;
        size_t off = 0;
        while (off < raw_len) {
            size_t chunk = raw_len - off;
            if (chunk > 65535) chunk = 65535;
            uint8_t final = (off + chunk >= raw_len) ? 1 : 0;
            uint16_t len16 = (uint16_t)chunk;
            uint16_t nlen16 = (uint16_t)(~len16);
            zbuf[pos++] = final;
            zbuf[pos++] = (uint8_t)(len16 & 0xffu);
            zbuf[pos++] = (uint8_t)((len16 >> 8) & 0xffu);
            zbuf[pos++] = (uint8_t)(nlen16 & 0xffu);
            zbuf[pos++] = (uint8_t)((nlen16 >> 8) & 0xffu);
            memcpy(zbuf + pos, raw + off, chunk);
            pos += chunk;
            off += chunk;
        }
        uint32_t ad = adler32_buf(raw, raw_len);
        put_be32(zbuf + pos, ad);
        pos += 4;
        zlen = pos;
    }
    free(raw);

    uint8_t *png = NULL;
    size_t plen = 0, pcap = 0;
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    png = (uint8_t *)malloc(zlen + 128);
    if (!png) { free(zbuf); return 0; }
    pcap = zlen + 128;
    memcpy(png, sig, 8);
    plen = 8;

    uint8_t ihdr[13];
    put_be32(ihdr + 0, w);
    put_be32(ihdr + 4, h);
    ihdr[8] = 8;  // 8-bit
    ihdr[9] = 6;  // RGBA
    ihdr[10] = 0; // deflate
    ihdr[11] = 0; // filter
    ihdr[12] = 0; // no interlace
    if (!write_chunk(&png, &plen, &pcap, "IHDR", ihdr, 13) ||
        !write_chunk(&png, &plen, &pcap, "IDAT", zbuf, (uint32_t)zlen) ||
        !write_chunk(&png, &plen, &pcap, "IEND", NULL, 0)) {
        free(zbuf);
        free(png);
        return 0;
    }
    free(zbuf);
    *out_png = png;
    *out_len = plen;
    return 1;
}

static int save_bmp_file(const char *path, uint32_t w, uint32_t h, const uint8_t *rgba) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    uint32_t row_raw = w * 3;
    uint32_t row_pad = (row_raw + 3) & ~3u;
    uint32_t img_sz = row_pad * h;
    uint32_t file_sz = 54 + img_sz;

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = (uint8_t)(file_sz & 0xff); hdr[3] = (uint8_t)((file_sz >> 8) & 0xff);
    hdr[4] = (uint8_t)((file_sz >> 16) & 0xff); hdr[5] = (uint8_t)((file_sz >> 24) & 0xff);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (uint8_t)(w & 0xff); hdr[19] = (uint8_t)((w >> 8) & 0xff);
    hdr[20] = (uint8_t)((w >> 16) & 0xff); hdr[21] = (uint8_t)((w >> 24) & 0xff);
    hdr[22] = (uint8_t)(h & 0xff); hdr[23] = (uint8_t)((h >> 8) & 0xff);
    hdr[24] = (uint8_t)((h >> 16) & 0xff); hdr[25] = (uint8_t)((h >> 24) & 0xff);
    hdr[26] = 1;
    hdr[28] = 24;
    hdr[34] = (uint8_t)(img_sz & 0xff); hdr[35] = (uint8_t)((img_sz >> 8) & 0xff);
    hdr[36] = (uint8_t)((img_sz >> 16) & 0xff); hdr[37] = (uint8_t)((img_sz >> 24) & 0xff);
    fwrite(hdr, 1, 54, f);

    uint8_t *row = (uint8_t *)calloc(1, row_pad);
    if (!row) { fclose(f); return 0; }
    for (int y = (int)h - 1; y >= 0; y--) {
        const uint8_t *src = rgba + (size_t)y * (size_t)w * 4;
        for (uint32_t x = 0; x < w; x++) {
            row[x * 3 + 0] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 0];
        }
        fwrite(row, 1, row_pad, f);
    }
    free(row);
    fclose(f);
    return 1;
}

static void mkdir_p_parent(const char *path) {
    char buf[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return;
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
}

int32_t rs_wic_save_rgba(const uint8_t *path, size_t path_len, int32_t fmt, uint32_t jpeg_quality,
                         uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    (void)jpeg_quality;
    if (!path || path_len == 0 || !rgba || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;
    char pbuf[1024];
    size_t n = path_len < sizeof(pbuf) - 1 ? path_len : sizeof(pbuf) - 1;
    memcpy(pbuf, path, n);
    pbuf[n] = '\0';
    mkdir_p_parent(pbuf);

    if (fmt == RS_FMT_BMP) {
        return save_bmp_file(pbuf, w, h, rgba);
    }

    uint8_t *png = NULL;
    size_t plen = 0;
    if (!encode_png_mem(w, h, rgba, &png, &plen)) return 0;

    // For JPG requested on Linux, write PNG directly or transcode if ImageMagick/ffmpeg isn't used
    FILE *f = fopen(pbuf, "wb");
    if (!f) { free(png); return 0; }
    size_t wr = fwrite(png, 1, plen, f);
    fclose(f);
    free(png);
    return (wr == plen) ? 1 : 0;
}

// Helper: pipe bytes into a clipboard utility (wl-copy / xclip / xsel)
static int pipe_to_cmd(const char *const argv[], const uint8_t *data, size_t len) {
    int fds[2];
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]); close(fds[1]);
        return 0;
    }
    if (pid == 0) {
        close(fds[1]);
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(fds[0]);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fds[1], data + off, len - off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
    close(fds[1]);
    int status = 0;
    waitpid(pid, &status, 0);
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
}

int32_t rs_clipboard_set_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len) {
    if (!rgba || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;
    uint8_t *png = NULL;
    size_t plen = 0;
    if (!encode_png_mem(w, h, rgba, &png, &plen)) return 0;

    int ok = 0;
    if (getenv("WAYLAND_DISPLAY") != NULL) {
        const char *argv[] = { "wl-copy", "--type", "image/png", NULL };
        ok = pipe_to_cmd(argv, png, plen);
    }
    if (!ok) {
        const char *argv[] = { "xclip", "-selection", "clipboard", "-t", "image/png", NULL };
        ok = pipe_to_cmd(argv, png, plen);
    }
    free(png);
    return ok;
}

int32_t rs_clipboard_set_text(const uint8_t *utf8, size_t len) {
    if (!utf8 || len == 0) return 0;
    int ok = 0;
    if (getenv("WAYLAND_DISPLAY") != NULL) {
        const char *argv[] = { "wl-copy", NULL };
        ok = pipe_to_cmd(argv, utf8, len);
    }
    if (!ok) {
        const char *argv[] = { "xclip", "-selection", "clipboard", NULL };
        ok = pipe_to_cmd(argv, utf8, len);
    }
    if (!ok) {
        const char *argv[] = { "xsel", "--clipboard", "--input", NULL };
        ok = pipe_to_cmd(argv, utf8, len);
    }
    return ok;
}

static int run_capture_stdout(const char *const argv[], uint8_t *out, size_t cap) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(fds[1]);
    size_t total = 0;
    while (total < cap) {
        ssize_t r = read(fds[0], out + total, cap - total);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            break;
        }
        total += (size_t)r;
    }
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return -1;
    return (int)total;
}

int32_t rs_dialog_save_as(const uint8_t *default_dir, size_t dir_len,
                          const uint8_t *default_name, size_t name_len,
                          uint8_t *out_path, size_t out_cap) {
    if (!out_path || out_cap == 0) return 0;
    char def_full[1024];
    size_t dn = dir_len < 700 ? dir_len : 700;
    size_t nn = name_len < 250 ? name_len : 250;
    char dpart[704], npart[256];
    memcpy(dpart, default_dir ? (const char *)default_dir : "", dn); dpart[dn] = '\0';
    memcpy(npart, default_name ? (const char *)default_name : "redshot.png", nn); npart[nn] = '\0';
    if (dn > 0) snprintf(def_full, sizeof(def_full), "%s/%s", dpart, npart);
    else snprintf(def_full, sizeof(def_full), "%s", npart);

    const char *z_argv[] = { "zenity", "--file-selection", "--save", "--confirm-overwrite", "--filename", def_full, NULL };
    int n = run_capture_stdout(z_argv, out_path, out_cap);
    if (n < 0) {
        const char *k_argv[] = { "kdialog", "--getsavefilename", def_full, "*.png *.bmp", NULL };
        n = run_capture_stdout(k_argv, out_path, out_cap);
    }
    if (n <= 0) return 0;
    while (n > 0 && (out_path[n - 1] == '\n' || out_path[n - 1] == '\r')) n--;
    return n;
}

int32_t rs_ocr_extract_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, size_t rgba_len,
                            uint8_t *out_utf8, size_t out_cap) {
    if (!rgba || !out_utf8 || out_cap == 0 || w == 0 || h == 0 || rgba_len < (size_t)w * (size_t)h * 4) return 0;
    char tmp_path[128];
    snprintf(tmp_path, sizeof(tmp_path), "/tmp/redshot-ocr-%d.png", (int)getpid());
    if (!rs_wic_save_rgba((const uint8_t *)tmp_path, strlen(tmp_path), RS_FMT_PNG, 95, w, h, rgba, rgba_len)) {
        return 0;
    }
    const char *argv[] = { "tesseract", tmp_path, "stdout", "--psm", "6", NULL };
    int n = run_capture_stdout(argv, out_utf8, out_cap);
    unlink(tmp_path);
    if (n <= 0) return 0;
    while (n > 0 && (out_utf8[n - 1] == '\n' || out_utf8[n - 1] == '\r' || out_utf8[n - 1] == ' ')) n--;
    return n;
}
