#ifndef SC_VOICE_H
#define SC_VOICE_H

#include <stdio.h>
#include <string.h>
#include <vorbis/vorbisfile.h>

/* All packaged narration is mono at 44.1 or 22.05 kHz. Keep one
   lookahead sample for interpolation across mixer block boundaries. */
typedef struct {
    OggVorbis_File file;
    const unsigned char *mem;
    size_t mem_size, mem_pos;
    int factor, have;
    short next;
} SCVoiceReader;

static size_t sc_voice_mem_read(void *ptr, size_t size, size_t nmemb, void *ds)
{
    SCVoiceReader *r = (SCVoiceReader *)ds;
    size_t want = size * nmemb;
    if (size == 0 || r->mem_pos >= r->mem_size) return 0;
    if (want > r->mem_size - r->mem_pos) want = r->mem_size - r->mem_pos;
    memcpy(ptr, r->mem + r->mem_pos, want);
    r->mem_pos += want;
    return want / size;
}

static int sc_voice_mem_close(void *ds)
{
    (void)ds;
    return 0;
}

static int __attribute__((unused))
sc_voice_open_memory(SCVoiceReader *r, const unsigned char *data, size_t size)
{
    ov_callbacks cb = { sc_voice_mem_read, NULL, sc_voice_mem_close, NULL };
    memset(r, 0, sizeof(*r));
    r->mem = data;
    r->mem_size = size;
    r->mem_pos = 0;
    if (ov_open_callbacks(r, &r->file, NULL, 0, cb) < 0) return -1;
    vorbis_info *info = ov_info(&r->file, -1);
    if (!info || info->channels != 1 || (info->rate != 22050 && info->rate != 44100)) {
        ov_clear(&r->file);
        return -1;
    }
    r->factor = 44100 / info->rate;
    r->have = 0;
    return 0;
}

static int sc_voice_open(SCVoiceReader *r, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (ov_open_callbacks(f, &r->file, NULL, 0, OV_CALLBACKS_STREAMONLY) < 0) {
        fclose(f);
        return -1;
    }
    vorbis_info *info = ov_info(&r->file, -1);
    if (!info || info->channels != 1 || (info->rate != 22050 && info->rate != 44100)) {
        ov_clear(&r->file);
        return -1;
    }
    r->factor = 44100 / info->rate;
    r->have = 0;
    return 0;
}

/* dst has room for frames + 1 samples; frames is even. */
static int sc_voice_read(SCVoiceReader *r, short *dst, int frames)
{
    int want = frames / r->factor, n = r->have, link;
    if (n) dst[0] = r->next;
    while (n <= want) {
        long bytes = ov_read(&r->file, (char *)(dst+n), (want+1-n)*2, 0, 2, 1, &link);
        if (bytes <= 0) break;
        n += bytes / 2;
    }
    r->have = n > want;
    if (r->have) r->next = dst[--n];
    if (r->factor == 2 && n) {
        if (!r->have) dst[n] = dst[n-1];
        for (int i = n-1; i >= 0; --i) {
            short a = dst[i], b = dst[i+1];
            dst[2*i+1] = (short)(a + ((b-a) >> 1));
            dst[2*i] = a;
        }
    }
    return n * r->factor;
}
#endif
