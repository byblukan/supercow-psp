/*
 * xnb_lzx.c - XNA XNB (Xbox 360 / 'x' platform) LZX decompressor
 *
 * Decompresses one XNB file (compressed flag 0x80) to its payload
 * (the decompressed stream, i.e. without the 10/14-byte XNB header),
 * or copies the payload verbatim for uncompressed XNB files.
 *
 * LZX decoding is done by libmspack's lzxd.c (Stuart Caie, LGPL-2.1),
 * fetched from https://github.com/kyz/libmspack (see libmspack/libmspack/mspack/,
 * retained in ./libmspack/; the six headers it needs are vendored in ./mspack/).
 * We compile lzxd_xnb.c: a vendored copy of lzxd.c with one local patch
 * (lzxd_decompress stops once the requested bytes are produced, instead of
 * pre-decoding one extra frame past the next XNB frame header; see the
 * comment at the top of lzxd_xnb.c).  This harness implements the
 * mspack_system callbacks over stdio FILEs and drives
 * lzxd_decompress() once per XNB frame.
 *
 * XNB framing (per MonoGame/FNA ContentManager / LzxDecoderStream):
 *   header: "XNB" + platform byte + version byte + flags byte
 *           + u32LE total file size            (10 bytes)
 *   if flags & 0x80: + u32LE decompressed size (4 bytes, offset 10)
 *   then LZX frames from offset 14:
 *     hi = byte; if hi == 0xFF:
 *         frame_size = BE16, block_size = BE16        (5-byte header)
 *       else:
 *         block_size = BE16(hi, next byte), frame_size = 0x8000 (2-byte header)
 *     block_size bytes of LZX data follow, decoding to frame_size bytes.
 *   After each frame the input is sought to
 *       frame_start + header_len + block_size
 *   because the LZX bit buffer may have read ahead into the next header.
 *   A block_size of 0 marks the end (trailing zero padding in some files).
 *
 * Decoder state (window, R0/R1/R2, Huffman lengths, header_read) persists
 * across frames in one file, window_bits = 16.  The *bit buffer* does not:
 * MonoGame constructs a fresh BitBuffer per Decompress() call and seeks
 * the input, so we likewise reset lzxd_stream's i_ptr/i_end/bit_buffer/
 * bits_left/input_end between frames and fseek() to the next frame header.
 * (libmspack's own per-32k-frame realign is then harmless discarded state.)
 *
 * Usage: xnb_lzx <in.xnb> [out]    out omitted or "-" = stdout (binary)
 * Exit: 0 on success (output size verified against header), 1 on error.
 * Diagnostics go to stderr only.
 */
#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#include <mspack.h>
#include <lzx.h>

/* ---- minimal mspack_system over FILE* ---- */
struct wrap_file {
    struct mspack_file base; /* must be first */
    FILE *f;
    int is_stdio;            /* stdout/stdin: don't fclose */
};

static struct mspack_file *wrap_open(struct mspack_system *self,
                                     const char *filename, int mode)
{
    (void)self;
    struct wrap_file *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    const char *m = "rb";
    if (mode == MSPACK_SYS_OPEN_WRITE) m = "wb";
    else if (mode == MSPACK_SYS_OPEN_UPDATE) m = "r+b";
    else if (mode == MSPACK_SYS_OPEN_APPEND) m = "ab";
    if (strcmp(filename, "-") == 0) {
        w->f = (mode == MSPACK_SYS_OPEN_WRITE || mode == MSPACK_SYS_OPEN_APPEND)
               ? stdout : stdin;
        w->is_stdio = 1;
    } else {
        w->f = fopen(filename, m);
    }
    if (!w->f) { free(w); return NULL; }
    return (struct mspack_file *)w;
}
static void wrap_close(struct mspack_file *file)
{
    struct wrap_file *w = (struct wrap_file *)file;
    if (!w) return;
    if (w->f && !w->is_stdio) fclose(w->f);
    free(w);
}
static int wrap_read(struct mspack_file *file, void *buffer, int bytes)
{
    struct wrap_file *w = (struct wrap_file *)file;
    if (!w || !w->f) return -1;
    return (int)fread(buffer, 1, (size_t)bytes, w->f);
}
static int wrap_write(struct mspack_file *file, void *buffer, int bytes)
{
    struct wrap_file *w = (struct wrap_file *)file;
    if (!w || !w->f) return -1;
    return (int)fwrite(buffer, 1, (size_t)bytes, w->f);
}
static int wrap_seek(struct mspack_file *file, off_t offset, int mode)
{
    struct wrap_file *w = (struct wrap_file *)file;
    if (!w || !w->f) return -1;
    return fseeko(w->f, offset, mode) == 0 ? 0 : -1;
}
static off_t wrap_tell(struct mspack_file *file)
{
    struct wrap_file *w = (struct wrap_file *)file;
    if (!w || !w->f) return -1;
    return ftello(w->f);
}
static void wrap_message(struct mspack_file *file, const char *format, ...)
{
    (void)file;
    va_list ap; va_start(ap, format);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}
static void *wrap_alloc(struct mspack_system *self, size_t bytes)
{
    (void)self; return malloc(bytes);
}
static void wrap_free(void *ptr) { free(ptr); }
static void wrap_copy(void *src, void *dest, size_t bytes)
{
    memcpy(dest, src, bytes); /* mspack copy() args are (src, dest) */
}

static struct mspack_system sys = {
    .open    = wrap_open,
    .close   = wrap_close,
    .read    = wrap_read,
    .write   = wrap_write,
    .seek    = wrap_seek,
    .tell    = wrap_tell,
    .message = wrap_message,
    .alloc   = wrap_alloc,
    .free    = wrap_free,
    .copy    = wrap_copy,
    .null_ptr = NULL,
};

/* ---- helpers ---- */
static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int read_exact(FILE *f, unsigned char *buf, size_t n)
{
    return fread(buf, 1, n, f) == n ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: %s <in.xnb> [out|-]\n", argv[0]);
        return 1;
    }
    const char *in_path  = argv[1];
    const char *out_path = (argc == 3) ? argv[2] : "-";

    struct mspack_file *in_mf  = sys.open(&sys, in_path, MSPACK_SYS_OPEN_READ);
    if (!in_mf) { fprintf(stderr, "xnb_lzx: cannot open '%s'\n", in_path); return 1; }
    struct wrap_file *inw = (struct wrap_file *)in_mf;
    FILE *in = inw->f;

    struct mspack_file *out_mf = sys.open(&sys, out_path, MSPACK_SYS_OPEN_WRITE);
    if (!out_mf) {
        fprintf(stderr, "xnb_lzx: cannot open output '%s'\n", out_path);
        sys.close(in_mf); return 1;
    }
    struct wrap_file *outw = (struct wrap_file *)out_mf;
    FILE *out = outw->f;

    unsigned char hdr[14];
    if (read_exact(in, hdr, 10) != 0) {
        fprintf(stderr, "xnb_lzx: %s: truncated header\n", in_path);
        return 1;
    }
    if (memcmp(hdr, "XNB", 3) != 0) {
        fprintf(stderr, "xnb_lzx: %s: not an XNB file\n", in_path);
        return 1;
    }
    char platform = (char)hdr[3];
    int version   = hdr[4];
    int flags     = hdr[5];
    uint32_t total_size = le32(hdr + 6);
    int compressed = (flags & 0x80) != 0;
    fprintf(stderr, "xnb_lzx: %s: platform='%c' version=%d flags=0x%02x "
                    "total=%u compressed=%d\n",
            in_path, platform, version, flags, total_size, compressed);

    if (!compressed) {
        if (total_size < 10) { fprintf(stderr, "xnb_lzx: bad total size\n"); return 1; }
        uint32_t remain = total_size - 10;
        unsigned char buf[65536];
        while (remain) {
            size_t want = remain < sizeof(buf) ? remain : sizeof(buf);
            size_t got = fread(buf, 1, want, in);
            if (got == 0) { fprintf(stderr, "xnb_lzx: unexpected EOF\n"); return 1; }
            fwrite(buf, 1, got, out);
            remain -= (uint32_t)got;
        }
        fflush(out);
        sys.close(out_mf); sys.close(in_mf);
        return 0;
    }

    if (read_exact(in, hdr + 10, 4) != 0) {
        fprintf(stderr, "xnb_lzx: truncated compressed header\n"); return 1;
    }
    uint32_t decompressed_size = le32(hdr + 10);
    fprintf(stderr, "xnb_lzx: decompressed_size=%u\n", decompressed_size);

    struct lzxd_stream *lzx = lzxd_init(&sys, in_mf, out_mf,
                                        16 /*window_bits*/, 0 /*reset_interval*/,
                                        4096 /*input_buffer_size*/,
                                        (off_t)decompressed_size, 0 /*is_delta*/);
    if (!lzx) { fprintf(stderr, "xnb_lzx: lzxd_init failed\n"); return 1; }

    uint64_t out_total = 0;
    int frame_no = 0;
    int rc = 1;
    while (out_total < decompressed_size) {
        off_t frame_start = ftello(in);
        if (frame_start < 0) { fprintf(stderr, "xnb_lzx: tell failed\n"); break; }
        int hi = fgetc(in);
        if (hi == EOF) {
            fprintf(stderr, "xnb_lzx: EOF at frame %d (offset %lld), %llu/%u bytes out\n",
                    frame_no, (long long)frame_start,
                    (unsigned long long)out_total, decompressed_size);
            break;
        }
        uint32_t frame_size, block_size;
        long hdr_len;
        if (hi == 0xFF) {
            unsigned char b[4];
            if (read_exact(in, b, 4) != 0) { fprintf(stderr, "xnb_lzx: truncated FF frame header\n"); break; }
            frame_size = ((uint32_t)b[0] << 8) | b[1];
            block_size = ((uint32_t)b[2] << 8) | b[3];
            hdr_len = 5;
        } else {
            int lo = fgetc(in);
            if (lo == EOF) { fprintf(stderr, "xnb_lzx: truncated frame header\n"); break; }
            block_size = ((uint32_t)hi << 8) | (uint32_t)lo;
            frame_size = 0x8000;
            hdr_len = 2;
        }
        if (block_size == 0 || frame_size == 0) {
            fprintf(stderr, "xnb_lzx: frame %d: zero block/frame size at %lld (end marker)\n",
                    frame_no, (long long)frame_start);
            break;
        }
        if (frame_size > decompressed_size - out_total) {
            fprintf(stderr, "xnb_lzx: frame %d: frame_size %u exceeds remaining %llu; clamping\n",
                    frame_no, frame_size,
                    (unsigned long long)(decompressed_size - out_total));
            frame_size = decompressed_size - (uint32_t)out_total;
        }
        off_t data_start = frame_start + hdr_len;
        off_t next_frame = data_start + (off_t)block_size;
        fprintf(stderr, "xnb_lzx: frame %d at=%lld hdr=%ld block=%u -> out=%u (cumulative %llu)\n",
                frame_no, (long long)frame_start, hdr_len, block_size, frame_size,
                (unsigned long long)(out_total + frame_size));

        int err = lzxd_decompress(lzx, (off_t)frame_size);
        if (err != MSPACK_ERR_OK) {
            fprintf(stderr, "xnb_lzx: frame %d: lzxd_decompress failed err=%d "
                            "(1=args 3=read 4=write 8=dataformat-ish 11=decrunch)\n",
                    frame_no, err);
            break;
        }
        out_total += frame_size;
        frame_no++;

        /* Fresh bit buffer for next frame (MonoGame parity) + seek input
         * to next frame header, discarding any read-ahead in lzx->inbuf. */
        lzx->i_ptr = &lzx->inbuf[0];
        lzx->i_end = &lzx->inbuf[0];
        lzx->bit_buffer = 0;
        lzx->bits_left = 0;
        lzx->input_end = 0;

        if (fseeko(in, next_frame, SEEK_SET) != 0) {
            fprintf(stderr, "xnb_lzx: seek to next frame %lld failed\n",
                    (long long)next_frame);
            break;
        }
        if (out_total == decompressed_size) rc = 0;
    }
    if (out_total != decompressed_size) {
        fprintf(stderr, "xnb_lzx: FAILED: produced %llu of %u bytes\n",
                (unsigned long long)out_total, decompressed_size);
        rc = 1;
    } else {
        rc = 0;
        fprintf(stderr, "xnb_lzx: OK: %llu bytes in %d frames\n",
                (unsigned long long)out_total, frame_no);
    }
    fflush(out);
    lzxd_free(lzx);
    sys.close(out_mf);
    sys.close(in_mf);
    return rc;
}
