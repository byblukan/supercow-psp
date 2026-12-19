#include "sc_audio.h"
#include "sc_voice.h"
#include "sc_ima.h"

#include <pspkernel.h>
#include <pspaudio.h>
#include <pspthreadman.h>
#include <vorbis/vorbisfile.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#define AUDIO_FRAMES     512
#define AUDIO_BUFFERS    16
#define MAX_VOICES       8
#define SFX_FADE_SAMPLES 96
#define AUDIO_RATE       44100

/* Volume buses in Q8 (256 = unity); sliders 0..10 map to 0..256. */
static volatile int music_vol_q8 = 128;
static volatile int sfx_vol_q8 = 128;

void sc_audio_set_music_volume(int volume_0_10)
{
    if (volume_0_10 < 0) volume_0_10 = 0;
    if (volume_0_10 > 10) volume_0_10 = 10;
    music_vol_q8 = volume_0_10 * 256 / 10;
}

void sc_audio_set_sfx_volume(int volume_0_10)
{
    if (volume_0_10 < 0) volume_0_10 = 0;
    if (volume_0_10 > 10) volume_0_10 = 10;
    sfx_vol_q8 = volume_0_10 * 256 / 10;
}

static void audio_log(const char *fmt, ...)
{
    FILE *f = fopen("supercow_audio.log", "a");
    va_list ap;
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

typedef struct {
    union {
        short *pcm;
        unsigned char *ima;
    };
    int frames;    /* sample frames per channel */
    int channels;  /* 0 = mono IMA, 1 or 2 = PCM */
} SfxClip;

typedef struct {
    int active;
    int sfx_id;
    int pos; /* sample-frame cursor */
    unsigned int requested_us;
    short decoded[SC_IMA_FRAMES];
} SfxVoice;

static const char *sfx_filenames[SC_SFX_COUNT] = {
#define SC_SOUND(id, file) [SC_SFX_##id] = "audio/sounds/" #file ".ima",
#include "sc_sounds.def"
#undef SC_SOUND
    "audio/sounds/menu.ogg",
    "audio/sounds/stats0.ogg",
    "audio/sounds/stats1.ogg",
    "audio/sounds/stats2.ogg",
    "audio/sounds/stats3.ogg",
    "audio/sounds/stats4.ogg",
    "audio/sounds/stats5.ogg",
    "audio/sounds/camera.ogg",
    "audio/sounds/levelcomplete.ogg",
    "audio/sounds/mapopenlevel.ogg",
    "audio/sounds/ExpSalute1.ogg",
    "audio/sounds/ExpSalute2.ogg"
};

static char audio_base_dir[256];
static SfxClip sfx_clips[SC_SFX_COUNT];
static SfxVoice voices[MAX_VOICES];
static unsigned int voice_requested_us;
static volatile unsigned int max_sfx_us, max_voice_us;

/* Request to first mix, excluding the hardware output queue. */
static void record_start(unsigned int requested, volatile unsigned int *peak)
{
    unsigned int elapsed = sceKernelGetSystemTimeLow() - requested;
    if (elapsed > *peak) *peak = elapsed;
}

void sc_audio_start_stats(unsigned int *sfx, unsigned int *voice)
{
    *sfx = max_sfx_us;
    *voice = max_voice_us;
}

/* A ring of buffers: sceAudioOutputBlocking may still be draining a buffer
   when the next one is queued.  Reusing only two caused audible crackle. */
static short mix_buf[AUDIO_BUFFERS][AUDIO_FRAMES * 2] __attribute__((aligned(64)));
static int mix_sum[AUDIO_FRAMES * 2];

/* Diagnostics (audio thread only): production overruns past one buffer
   period and music decode underfills. Logged when the track changes. */
static unsigned int audio_late_buffers = 0;
static unsigned int audio_music_underruns = 0;
static unsigned int audio_max_produce_us = 0;
static int audio_ch = -1;
static SceUID audio_thid = -1;
static SceUID audio_sema = -1;

static volatile int audio_running = 0;

/* Main thread loads the three clips. Only the mixer advances the
   dedicated cursor, so a busy effects pool cannot steal praise. */
#define VOICE_CACHE_MAX 3
typedef struct {
    char path[320];
    SfxClip clip;
} VoiceCacheEntry;
static VoiceCacheEntry voice_cache[VOICE_CACHE_MAX];
static SfxVoice praise;

static void build_audio_path(char *dst, size_t dst_sz, const char *rel)
{
    snprintf(dst, dst_sz, "%s/%s", audio_base_dir, rel);
}

static void music_filename(int music_id, char *dst, size_t dst_sz)
{
    if (music_id == 8) {
        build_audio_path(dst, dst_sz, "audio/music/boss.ogg");
    } else if (music_id == 9) {
        build_audio_path(dst, dst_sz, "audio/music/credits.ogg");
    } else if (music_id == 10) {
        build_audio_path(dst, dst_sz, "audio/music/menu.ogg");
    } else if (music_id >= 0 && music_id <= 4) {
        char rel[64];
        snprintf(rel, sizeof(rel), "audio/music/game%d.ogg", music_id + 1);
        build_audio_path(dst, dst_sz, rel);
    } else {
        /* SuperCowGame.StartMusic: curlevelmusic is clamped to 5 and played as
           (Sounds)(2 + num) == Sounds.map == map.ogg.  Ids 5..7 (and the map
           screen's explicit id 7/11) therefore map to map.ogg, not game1.ogg. */
        build_audio_path(dst, dst_sz, "audio/music/map.ogg");
    }
}

static long read_ogg_pcm(OggVorbis_File *decoder, void *data, int bytes)
{
    int link;
    /* PSP audio takes signed 16-bit little-endian PCM. */
    return ov_read(decoder, data, bytes, 0, 2, 1, &link);
}

static void resample_clip(const short *src, int frames, int channels, long rate,
                          short *dst, int out_frames)
{
    unsigned long long step = ((unsigned long long)rate << 32) / AUDIO_RATE;
    unsigned long long pos = 0;
    for (int i = 0; i < out_frames; i++, pos += step) {
        int base = (int)(pos >> 32);
        unsigned long long fraction = pos & 0xFFFFFFFFu;
        int next = base + 1 < frames ? base + 1 : base;
        for (int channel = 0; channel < channels; channel++) {
            long long a = src[base * channels + channel];
            long long b = src[next * channels + channel];
            dst[i * channels + channel] =
                (short)(a + ((b - a) * (long long)fraction >> 32));
        }
    }
}

static int load_ima_clip(const char *path, SfxClip *clip)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    long bytes = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (bytes <= 0 || bytes > 512 * 1024 || bytes % SC_IMA_BYTES ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    unsigned char *data = malloc(bytes);
    int ok = data && fread(data, 1, bytes, f) == (size_t)bytes;
    fclose(f);
    if (!ok) {
        free(data);
        return -1;
    }
    clip->ima = data;
    clip->frames = (int)(bytes / SC_IMA_BYTES) * SC_IMA_FRAMES;
    clip->channels = 0;
    return 0;
}

static int load_ogg_clip(const char *path, SfxClip *clip)
{
    FILE *f;
    OggVorbis_File vf;
    vorbis_info *vi;
    ogg_int64_t total_pcm;
    short *buf;
    int channels, frames_read = 0;
    long native_rate = 44100;

    memset(clip, 0, sizeof(*clip));
    f = fopen(path, "rb");
    if (!f) return -1;
    if (ov_open(f, &vf, NULL, 0) < 0) {
        fclose(f);
        return -1;
    }
    vi = ov_info(&vf, -1);
    total_pcm = ov_pcm_total(&vf, -1);
    if (!vi || (vi->channels != 1 && vi->channels != 2) ||
        vi->rate < 8000 || vi->rate > 192000 ||
        total_pcm <= 0 || total_pcm > vi->rate * 20L || ov_streams(&vf) != 1) {
        ov_clear(&vf);
        return -1;
    }
    channels = vi->channels;
    native_rate = vi->rate;
    /* Mono clips are kept mono (1 short per frame); stereo stay interleaved.
       This halves the heap for the (mostly mono) effect library. */
    buf = (short *)malloc((size_t)total_pcm * (size_t)(channels == 2 ? 2 : 1) * sizeof(short));
    if (!buf) {
        ov_clear(&vf);
        return -1;
    }

    if (channels == 2) {
        int bytes_total = (int)total_pcm * 4;
        int off = 0;
        while (off < bytes_total) {
            long r = read_ogg_pcm(&vf, (char *)buf + off, bytes_total - off);
            if (r <= 0) break;
            off += (int)r;
        }
        frames_read = off / 4;
    } else {
        while (frames_read < (int)total_pcm) {
            int want = (int)total_pcm - frames_read;
            long r;
            if (want > 2048) want = 2048;
            r = read_ogg_pcm(&vf, buf + frames_read, want * 2);
            if (r <= 0) break;
            frames_read += (int)r / 2;
        }
    }

    ov_clear(&vf);
    if (frames_read <= 0) {
        free(buf);
        return -1;
    }
    if (native_rate != AUDIO_RATE) {
        int out_frames = (int)(((long long)frames_read * AUDIO_RATE) / native_rate);
        short *rs = out_frames > 0 ?
            (short *)malloc((size_t)out_frames * channels * sizeof(short)) : NULL;
        if (!rs) {
            free(buf);
            return -1;
        }
        resample_clip(buf, frames_read, channels, native_rate, rs, out_frames);
        free(buf);
        buf = rs;
        frames_read = out_frames;
    }
    clip->pcm = buf;
    clip->frames = frames_read;
    clip->channels = channels;
    audio_log("sfx %s channels=%d frames=%d bytes=%d", path, channels,
              frames_read, frames_read * 2 * (channels == 2 ? 2 : 1));
    return 0;
}

/* The whole track is cached in RAM and decoded from memory: streaming
   reads from the Memory Stick inside the audio thread stall on FAT
   latency spikes (exactly when the game also reads level files) and the
   output underruns audibly.  A 1-3 MB ogg in RAM decodes stall-free. */
typedef struct {
    const unsigned char *data;
    size_t len;
    size_t pos;
} MemSrc;

typedef struct {
    OggVorbis_File decoder;
    MemSrc source;
    int channels;
    int first_frames;
    short first_block[AUDIO_FRAMES * 2];
    unsigned char data[];
} MusicTrack;

static MusicTrack *pending_music;
static int music_change_pending;
static volatile int music_switch_ack = 1;

/* Decoupled music pipeline: a low-priority decoder thread decodes Vorbis
   blocks into this PCM ring, while the high-priority mixer thread only
   pops ready blocks and mixes voices/SFX.  Decoding inline in the mixer
   thread (as before) either preempted the main thread for 10-25 ms or,
   with a lower priority, produced late buffers and audible crackle. */
#define MUSIC_RING_BLOCKS (24576 / AUDIO_FRAMES)
typedef struct { short pcm[AUDIO_FRAMES * 2]; } MusicPcmBlock;
static MusicPcmBlock music_ring[MUSIC_RING_BLOCKS];
static int music_ring_head, music_ring_tail, music_ring_count;
static int music_ring_active;
static unsigned int mixer_max_wait_us;
static unsigned int music_decode_max_us;
static SceUID decoder_thid = -1;
static SceUID decoder_wake = -1;

static size_t mem_read(void *ptr, size_t size, size_t nmemb, void *ds)
{
    MemSrc *m = (MemSrc *)ds;
    size_t want = size * nmemb;
    if (size == 0 || m->pos >= m->len) return 0;
    if (want > m->len - m->pos) want = m->len - m->pos;
    memcpy(ptr, m->data + m->pos, want);
    m->pos += want;
    return want / size;
}

static int mem_seek(void *ds, ogg_int64_t offset, int whence)
{
    MemSrc *m = (MemSrc *)ds;
    long long np;
    if (whence == SEEK_SET) np = (long long)offset;
    else if (whence == SEEK_CUR) np = (long long)m->pos + (long long)offset;
    else if (whence == SEEK_END) np = (long long)m->len + (long long)offset;
    else return -1;
    if (np < 0) np = 0;
    if (np > (long long)m->len) np = (long long)m->len;
    m->pos = (size_t)np;
    return 0;
}

static int mem_close(void *ds)
{
    (void)ds;
    return 0;
}

static long mem_tell(void *ds)
{
    return (long)((MemSrc *)ds)->pos;
}

static void close_music(MusicTrack *track)
{
    if (!track) return;
    ov_clear(&track->decoder);
    free(track);
}

/* Open and prime the decoder on the game thread while the old track plays. */
static MusicTrack *open_music(int music_id)
{
    char path[320];
    FILE *f;
    MusicTrack *track;
    vorbis_info *vi;
    long size;
    ov_callbacks callbacks = { mem_read, mem_seek, mem_close, mem_tell };

    music_filename(music_id, path, sizeof(path));
    f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0 ||
        size > 8 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }

    track = malloc(sizeof(*track) + (size_t)size);
    if (!track) {
        fclose(f);
        return NULL;
    }
    if (fread(track->data, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(track);
        return NULL;
    }
    fclose(f);

    track->source = (MemSrc){ track->data, (size_t)size, 0 };
    if (ov_open_callbacks(&track->source, &track->decoder, NULL, 0, callbacks) < 0) {
        free(track);
        return NULL;
    }
    vi = ov_info(&track->decoder, -1);
    if (!vi || (vi->channels != 1 && vi->channels != 2) ||
        vi->rate != AUDIO_RATE || ov_streams(&track->decoder) != 1) {
        close_music(track);
        return NULL;
    }
    track->channels = vi->channels;
    audio_log("music open id=%d path=%s channels=%d rate=%ld",
              music_id, path, track->channels, vi->rate);
    return track;
}

static int decode_music_stereo(MusicTrack *track, short *dst, int frames)
{
    int filled = 0;
    int eof_retries = 0;
    if (!track) return 0;
    OggVorbis_File *vf = &track->decoder;

    while (filled < frames) {
        if (track->channels == 2) {
            int need_bytes = (frames - filled) * 4;
            long r = read_ogg_pcm(vf, dst + filled * 2, need_bytes);
            if (r > 0) {
                filled += (int)r / 4;
                continue;
            }
        } else {
            short tmp[1024];
            int want = frames - filled;
            long r;
            if (want > 1024) want = 1024;
            r = read_ogg_pcm(vf, tmp, want * 2);
            if (r > 0) {
                int n = (int)r / 2;
                for (int i = 0; i < n; i++) {
                    short s = tmp[i];
                    dst[(filled + i) * 2 + 0] = s;
                    dst[(filled + i) * 2 + 1] = s;
                }
                filled += n;
                continue;
            }
        }
        /* EOF or transient read end: loop back to start of track */
        if (++eof_retries > 2) break;
        if (ov_pcm_seek(vf, 0) < 0) break;
    }
    return filled;
}

static inline short clamp_s16(int v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (short)v;
}

/* Soft knee instead of hard clipping: music + sfx can exceed full scale, and
   clamping that sum square-wave style is what produced the crackling. */
static inline short soft_limit(int v)
{
    if (v > 24000)  v = 24000 + (v - 24000) / 8;
    if (v < -24000) v = -24000 + (v + 24000) / 8;
    return clamp_s16(v);
}

/* Two-millisecond fade so a voice never starts or stops on a discontinuity. */
static inline int sfx_envelope(const SfxClip *clip, int frame)
{
    int gain = 256;
    if (frame < SFX_FADE_SAMPLES)
        gain = (frame * 256) / SFX_FADE_SAMPLES;
    if (frame > clip->frames - SFX_FADE_SAMPLES)
        gain = ((clip->frames - frame) * 256) / SFX_FADE_SAMPLES;
    if (gain < 0) gain = 0;
    if (gain > 256) gain = 256;
    return gain;
}

static void mix_clip(int *sum, const SfxClip *clip, SfxVoice *voice, int count,
                     int bus_gain)
{
    int pos = voice->pos;
    if (!clip->channels) {
        /* Mixer and IMA block boundaries differ. Retain the
           partly consumed block on this voice between mixer calls. */
        int offset = pos % SC_IMA_FRAMES;
        for (int f = 0; f < count; f++) {
            if (offset == 0)
                sc_ima_decode(clip->ima + ((pos + f) / SC_IMA_FRAMES) * SC_IMA_BYTES,
                              voice->decoded);
            int gain = (sfx_envelope(clip, pos + f) * bus_gain) >> 8;
            int sample = voice->decoded[offset++] * gain / 256;
            sum[2*f] += sample;
            sum[2*f+1] += sample;
            if (offset == SC_IMA_FRAMES) offset = 0;
        }
        return;
    }
    for (int f = 0; f < count; f++) {
        int frame = pos + f;
        int gain = (sfx_envelope(clip, frame) * bus_gain) >> 8;
        int left = clip->pcm[frame * clip->channels];
        int right = clip->channels == 2 ? clip->pcm[frame * 2 + 1] : left;
        sum[f * 2] += left * gain / 256;
        sum[f * 2 + 1] += right * gain / 256;
    }
}

/* One producer, one mixer. Only indices, the request and a single
   block copy are protected by audio_sema. Never decode or read under it.
   A generation change cancels even a read already in flight. */
#define VOICE_BLOCKS (16384 / AUDIO_FRAMES)
typedef struct {
    short samples[AUDIO_FRAMES + 1];
    int frames;
} VoiceBlock;
static VoiceBlock narration[VOICE_BLOCKS];
static unsigned voice_epoch;
static int voice_eof, voice_start_pending;
static int voice_head, voice_count, voice_ready;
static char voice_path[320];
static SceUID voice_wake = -1, voice_thid = -1;

static int voice_cache_find(const char *path)
{
    for (int i = 0; i < VOICE_CACHE_MAX; ++i)
        if (voice_cache[i].clip.ima && !strcmp(voice_cache[i].path, path))
            return i;
    return -1;
}

int sc_audio_voice_cache_load(const char *rel_path)
{
    char path[320];
    if (!rel_path || !*rel_path) return -1;
    build_audio_path(path, sizeof(path), rel_path);
    if (voice_cache_find(path) >= 0) return 0;
    char *ext = strrchr(path, '.');
    if (!ext || strcmp(ext, ".ogg")) return -1;
    memcpy(ext, ".ima", 5);
    for (int i = 0; i < VOICE_CACHE_MAX; ++i) {
        VoiceCacheEntry *entry = &voice_cache[i];
        if (entry->clip.ima) continue;
        if (load_ima_clip(path, &entry->clip)) {
            audio_log("praise fallback to Vorbis: %s", path);
            return -1;
        }
        build_audio_path(entry->path, sizeof(entry->path), rel_path);
        audio_log("praise resident %s frames=%d", path, entry->clip.frames);
        return 0;
    }
    return -1;
}

void sc_audio_voice_cache_free(void)
{
    /* Stop under audio_sema before freeing. The streaming worker never
       references this cache, and only the main thread issues requests. */
    if (audio_sema >= 0) sc_audio_stop_voice();
    for (int i = 0; i < VOICE_CACHE_MAX; ++i) {
        free(voice_cache[i].clip.ima);
        voice_cache[i].clip.ima = NULL;
    }
}

static int narration_thread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    while (audio_running) {
        char path[sizeof(voice_path)];
        SCVoiceReader reader;
        sceKernelWaitSema(voice_wake, 1, NULL);
        sceKernelWaitSema(audio_sema, 1, NULL);
        unsigned epoch = voice_epoch;
        memcpy(path, voice_path, sizeof(path));
        voice_path[0] = 0;
        sceKernelSignalSema(audio_sema, 1);
        if (!audio_running || !path[0]) continue;
        if (sc_voice_open(&reader, path)) continue;
        int first = 1;
        while (audio_running) {
            VoiceBlock block;
            block.frames = sc_voice_read(&reader, block.samples, AUDIO_FRAMES);
            int last = !reader.have;
            int fade = block.frames < SFX_FADE_SAMPLES ? block.frames : SFX_FADE_SAMPLES;
            for (int i = 0; i < fade; ++i) {
                if (first) block.samples[i] = block.samples[i] * i / fade;
                if (last) block.samples[block.frames-1-i] = block.samples[block.frames-1-i] * i / fade;
            }
            first = 0;
            sceKernelWaitSema(audio_sema, 1, NULL);
            while (audio_running && epoch == voice_epoch && voice_count == VOICE_BLOCKS) {
                sceKernelSignalSema(audio_sema, 1);
                sceKernelWaitSema(voice_wake, 1, NULL);
                sceKernelWaitSema(audio_sema, 1, NULL);
            }
            int cancelled = !audio_running || epoch != voice_epoch;
            if (!cancelled && last) voice_eof = 1;
            if (!cancelled && block.frames) {
                VoiceBlock *out = &narration[(voice_head + voice_count) % VOICE_BLOCKS];
                out->frames = block.frames;
                memcpy(out->samples, block.samples, block.frames * sizeof(short));
                voice_count++;
                if (voice_count >= 2 || last) voice_ready = 1;
            }
            sceKernelSignalSema(audio_sema, 1);
            if (cancelled || last) break;
        }
        ov_clear(&reader.file);
        /* A full queue and a replacement request share a wakeup. */
        sceKernelWaitSema(audio_sema, 1, NULL);
        if (voice_path[0]) sceKernelSignalSema(voice_wake, 1);
        sceKernelSignalSema(audio_sema, 1);
    }
    return 0;
}

static void mix_narration(int gain)
{
    if (!praise.active && (!voice_ready || !voice_count)) return;
    if (voice_start_pending) {
        record_start(voice_requested_us, &max_voice_us);
        voice_start_pending = 0;
    }
    if (praise.active) {
        const SfxClip *clip = &voice_cache[praise.sfx_id].clip;
        int n = clip->frames - praise.pos;
        if (n > AUDIO_FRAMES) n = AUDIO_FRAMES;
        mix_clip(mix_sum, clip, &praise, n, gain);
        praise.pos += n;
        if (praise.pos == clip->frames) {
            praise.active = 0;
            voice_eof = voice_ready = 1;
        }
        return;
    }
    const VoiceBlock *b = &narration[voice_head];
    for (int i = 0; i < b->frames; ++i) {
        int sample = b->samples[i] * gain / 256;
        mix_sum[2*i] += sample;
        mix_sum[2*i+1] += sample;
    }
    voice_head = (voice_head+1) % VOICE_BLOCKS;
    if (voice_count-- == VOICE_BLOCKS) sceKernelSignalSema(voice_wake, 1);
}

/* Only the higher-priority mixer changes decoder priority. Never demote
   a running decoder while it owns audio_sema: main can preempt it there
   and leave the mixer blocked until the next idle period. */
static void music_priority(int active, int queued, int *boosted)
{
    int boost = active && queued * AUDIO_FRAMES < (*boosted ? 14336 : 8192);
    if (boost != *boosted && decoder_thid >= 0 &&
        sceKernelChangeThreadPriority(decoder_thid, boost ? 0x13 : 0x18) >= 0)
        *boosted = boost;
}

unsigned int sc_audio_max_wait_us(void)
{
    return mixer_max_wait_us;
}

static int music_decoder_thread(SceSize args, void *argp)
{
    MusicTrack *music = NULL;
    int prime = 0;
    (void)args;
    (void)argp;
    while (audio_running) {
        int switched;
        MusicTrack *next = NULL;
        sceKernelWaitSema(audio_sema, 1, NULL);
        switched = music_change_pending;
        if (switched) {
            next = pending_music;
            pending_music = NULL;
            music_change_pending = 0;
        }
        sceKernelSignalSema(audio_sema, 1);
        if (switched) {
            if (music) {
                close_music(music);
                music = NULL;
            }
            sceKernelWaitSema(audio_sema, 1, NULL);
            music_ring_head = music_ring_tail = music_ring_count = 0;
            music_ring_active = (next != NULL);
            music_switch_ack = 1;
            sceKernelSignalSema(audio_sema, 1);
            music = next;
            prime = (music != NULL);
            if (!music) continue;
        }
        if (!music) {
            if (decoder_wake >= 0) sceKernelWaitSema(decoder_wake, 1, NULL);
            continue;
        }
        {
            int count, space, tail;
            sceKernelWaitSema(audio_sema, 1, NULL);
            count = music_ring_count;
            space = MUSIC_RING_BLOCKS - count;
            tail = music_ring_tail;
            sceKernelSignalSema(audio_sema, 1);
            if (space <= 0) {
                if (decoder_wake >= 0) sceKernelWaitSema(decoder_wake, 1, NULL);
                continue;
            }
            if (prime) {
                memcpy(music_ring[tail].pcm, music->first_block,
                       AUDIO_FRAMES * 2 * sizeof(short));
                prime = 0;
            } else {
                unsigned int t0 = sceKernelGetSystemTimeLow();
                int frames = decode_music_stereo(music, music_ring[tail].pcm,
                                                 AUDIO_FRAMES);
                unsigned int dt = sceKernelGetSystemTimeLow() - t0;
                if (dt > music_decode_max_us) music_decode_max_us = dt;
                if (frames < AUDIO_FRAMES)
                    memset(music_ring[tail].pcm + frames * 2, 0,
                           (size_t)(AUDIO_FRAMES - frames) * 2 * sizeof(short));
            }
            sceKernelWaitSema(audio_sema, 1, NULL);
            if (!music_change_pending) {
                music_ring_tail = (tail + 1) % MUSIC_RING_BLOCKS;
                if (music_ring_count < MUSIC_RING_BLOCKS) music_ring_count++;
            }
            sceKernelSignalSema(audio_sema, 1);
        }
    }
    if (music) close_music(music);
    return 0;
}

static int audio_thread(SceSize args, void *argp)
{
    int buf_idx = 0, fade_in = 1, boosted = 0;
    (void)args;
    (void)argp;

    audio_log("audio thread started");

    while (audio_running) {
        unsigned int produce_start = sceKernelGetSystemTimeLow();
        short *out = mix_buf[buf_idx];
        int music_frames = 0, fade_out = 0;
        int i, v, music_gain, sound_gain, active, queued;
        unsigned int wait_us, wait_start;

        sceKernelWaitSema(audio_sema, 1, NULL);
        wait_us = sceKernelGetSystemTimeLow() - produce_start;
        if (music_ring_count > 0) {
            memcpy(out, music_ring[music_ring_head].pcm,
                   AUDIO_FRAMES * 2 * sizeof(short));
            music_ring_head = (music_ring_head + 1) % MUSIC_RING_BLOCKS;
            music_ring_count--;
            fade_out = !music_ring_count || music_change_pending;
            music_frames = AUDIO_FRAMES;
            if (decoder_wake >= 0) sceKernelSignalSema(decoder_wake, 1);
        } else if (music_ring_active) {
            audio_music_underruns++;
        }
        active = music_ring_active;
        queued = music_ring_count;
        sceKernelSignalSema(audio_sema, 1);
        music_priority(active, queued, &boosted);
        if (music_frames < AUDIO_FRAMES)
            memset(out + music_frames * 2, 0,
                   (size_t)(AUDIO_FRAMES - music_frames) * 2 * sizeof(short));

        music_gain = music_vol_q8;
        sound_gain = sfx_vol_q8;
        for (i = 0; i < AUDIO_FRAMES * 2; i++)
            mix_sum[i] = (int)out[i] * music_gain / 256;

        /* Ramp only the music bus at a gap, leaving speech and effects intact. */
        if (music_frames && (fade_in || fade_out)) {
            for (i = 0; i < SFX_FADE_SAMPLES * 2; ++i) {
                int j = AUDIO_FRAMES * 2 - 1 - i;
                if (fade_in) mix_sum[i] = mix_sum[i] * (i / 2) / SFX_FADE_SAMPLES;
                if (fade_out) mix_sum[j] = mix_sum[j] * (i / 2) / SFX_FADE_SAMPLES;
            }
        }
        fade_in = !music_frames || fade_out;
        wait_start = sceKernelGetSystemTimeLow();
        sceKernelWaitSema(audio_sema, 1, NULL);
        wait_us += sceKernelGetSystemTimeLow() - wait_start;
        if (wait_us > mixer_max_wait_us) mixer_max_wait_us = wait_us;
        mix_narration(sound_gain);
        for (v = 0; v < MAX_VOICES; v++) {
            const SfxClip *clip;
            int avail, n;
            if (!voices[v].active) continue;
            clip = &sfx_clips[voices[v].sfx_id];
            if (!clip->pcm || voices[v].pos >= clip->frames) {
                voices[v].active = 0;
                continue;
            }
            if (!voices[v].pos) record_start(voices[v].requested_us, &max_sfx_us);
            avail = clip->frames - voices[v].pos;
            n = avail < AUDIO_FRAMES ? avail : AUDIO_FRAMES;
            mix_clip(mix_sum, clip, &voices[v], n, sound_gain);
            voices[v].pos += n;
            if (voices[v].pos >= clip->frames)
                voices[v].active = 0;
        }
        if (audio_sema >= 0) sceKernelSignalSema(audio_sema, 1);
        for (i = 0; i < AUDIO_FRAMES * 2; i++)
            out[i] = soft_limit(mix_sum[i]);

        {
            unsigned int prod = sceKernelGetSystemTimeLow() - produce_start;
            if (prod > audio_max_produce_us) audio_max_produce_us = prod;
            if (prod > AUDIO_FRAMES * 1000000u / AUDIO_RATE)
                audio_late_buffers++;
        }
        sceKernelDcacheWritebackRange(out, AUDIO_FRAMES * 2 * sizeof(short));
        sceAudioOutputBlocking(audio_ch, PSP_AUDIO_VOLUME_MAX, out);
        buf_idx = (buf_idx + 1) % AUDIO_BUFFERS;
    }

    audio_log("audio stop late=%u under=%u maxprod_us=%u maxwait_us=%u",
              audio_late_buffers, audio_music_underruns, audio_max_produce_us, mixer_max_wait_us);
    return 0;
}

int sc_audio_init(const char *base_dir)
{
    int i;
    if (!base_dir || !base_dir[0]) return -1;
    snprintf(audio_base_dir, sizeof(audio_base_dir), "%s", base_dir);
    memset(sfx_clips, 0, sizeof(sfx_clips));
    memset(voices, 0, sizeof(voices));

    for (i = 0; i <= SC_SFX_MENU; i++) {
        char path[320];
        build_audio_path(path, sizeof(path), sfx_filenames[i]);
        if ((i < SC_SFX_MENU ? load_ima_clip : load_ogg_clip)(path, &sfx_clips[i]) != 0)
            audio_log("sfx %s FAILED to load", sfx_filenames[i]);
    }

    audio_ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, AUDIO_FRAMES,
                                 PSP_AUDIO_FORMAT_STEREO);
    audio_log("init ch=%d sema_pending free=%d", audio_ch,
              sceKernelTotalFreeMemSize());
    if (audio_ch < 0) goto fail;

    audio_sema = sceKernelCreateSema("sc_audio_mtx", 0, 1, 1, NULL);
    if (audio_sema < 0) goto fail;
    max_sfx_us = max_voice_us = 0;
    mixer_max_wait_us = 0;
    audio_running = 1;
    /* Mixer thread (0x11) sits just above the main thread (0x14): it
       only pops a pre-decoded PCM block and mixes voices (every 11.6 ms), so it never causes long frame spikes.  The heavy Vorbis
       decoder runs in its own thread at 0x18 (below main) and fills the
       PCM ring during main-thread GE/vblank waits.  64 KB stacks. */
    decoder_wake = sceKernelCreateSema("sc_music_fill", 0, 0, 1, NULL);
    decoder_thid = sceKernelCreateThread("sc_music_dec", music_decoder_thread,
                                         0x18, 64 * 1024, 0, NULL);
    audio_thid = sceKernelCreateThread("sc_audio_thread", audio_thread,
                                       0x11, 64 * 1024, 0, NULL);
    audio_log("init sema=%d thread=%d dec=%d", audio_sema, audio_thid,
              decoder_thid);
    if (audio_thid < 0 || decoder_thid < 0) goto fail;
    if (sceKernelStartThread(decoder_thid, 0, NULL) < 0) {
        sceKernelDeleteThread(decoder_thid);
        decoder_thid = -1;
        goto fail;
    }
    if (sceKernelStartThread(audio_thid, 0, NULL) < 0) {
        sceKernelDeleteThread(audio_thid);
        audio_thid = -1;
        goto fail;
    }
    voice_wake = sceKernelCreateSema("sc_narration", 0, 0, 1, NULL);
    if (voice_wake >= 0) {
        voice_thid = sceKernelCreateThread("sc_voice", narration_thread, 0x18, 64*1024, 0, NULL);
        if (voice_thid >= 0 && sceKernelStartThread(voice_thid, 0, NULL) < 0) {
            sceKernelDeleteThread(voice_thid);
            voice_thid = -1;
        }
    }
    if (voice_thid < 0) audio_log("voice worker unavailable");
    return 0;

fail:
    sc_audio_shutdown();
    return -1;
}

int sc_audio_play_music(int music_id)
{
    MusicTrack *track = NULL, *replaced;
    if (!audio_running) return -1;
    if (music_id >= 0) {
        track = open_music(music_id);
        if (!track) {
            audio_log("music id=%d FAILED to load", music_id);
            return -1;
        }
        /* Warm up the decoder before handing it to the real-time thread. */
        track->first_frames = decode_music_stereo(track, track->first_block, AUDIO_FRAMES);
        if (track->first_frames != AUDIO_FRAMES) {
            audio_log("music id=%d FAILED to prime", music_id);
            close_music(track);
            return -1;
        }
    }

    sceKernelWaitSema(audio_sema, 1, NULL);
    replaced = pending_music;
    pending_music = track;
    music_change_pending = 1;
    music_switch_ack = 0;
    sceKernelSignalSema(audio_sema, 1);
    if (decoder_wake >= 0) sceKernelSignalSema(decoder_wake, 1);
    close_music(replaced);
    return 0;
}

void sc_audio_stop_music(void)
{
    MusicTrack *replaced;
    int i;
    if (!audio_running || audio_sema < 0) return;
    sceKernelWaitSema(audio_sema, 1, NULL);
    replaced = pending_music;
    pending_music = NULL;
    music_change_pending = 1;
    music_switch_ack = (decoder_thid < 0) ? 1 : 0;
    sceKernelSignalSema(audio_sema, 1);
    if (decoder_wake >= 0) sceKernelSignalSema(decoder_wake, 1);
    close_music(replaced);
    /* The decoder thread closes the live track when it handles the
       stop request. Wait so the heap is actually freed before the
       caller reloads big screen assets / opens the next track. */
    for (i = 0; decoder_thid >= 0 && i < 400 && !music_switch_ack; ++i)
        sceKernelDelayThread(1000);
}

static void request_voice(const char *rel_path)
{
    if (voice_thid < 0) return;
    sceKernelWaitSema(audio_sema, 1, NULL);
    voice_epoch++;
    voice_requested_us = sceKernelGetSystemTimeLow();
    voice_start_pending = rel_path != NULL;
    voice_eof = 0;
    voice_ready = voice_count = voice_head = 0;
    voice_path[0] = 0;
    praise.active = 0;
    if (rel_path) {
        build_audio_path(voice_path, sizeof(voice_path), rel_path);
        int slot = voice_cache_find(voice_path);
        if (slot >= 0) {
            praise.sfx_id = slot;
            praise.pos = 0;
            praise.active = 1;
            voice_path[0] = 0;
        }
    }
    sceKernelSignalSema(audio_sema, 1);
    sceKernelSignalSema(voice_wake, 1);
}

int sc_audio_voice_finished(void)
{
    if (voice_thid < 0) return 0;
    sceKernelWaitSema(audio_sema, 1, NULL);
    int done = voice_eof && voice_ready && !voice_count;
    sceKernelSignalSema(audio_sema, 1);
    return done;
}

void sc_audio_stop_voice(void)
{
    request_voice(NULL);
}

int sc_audio_play_voice_file(const char *rel_path)
{
    if (!rel_path || !rel_path[0] || voice_thid < 0) return -1;
    request_voice(rel_path);
    return 0;
}

void sc_audio_play_sfx(SCSfxId sfx)
{
    int v, oldest = 0, max_pos = -1;
    if (sfx < 0 || sfx >= SC_SFX_COUNT || !sfx_clips[sfx].pcm) return;
    unsigned int requested = sceKernelGetSystemTimeLow();
    if (audio_sema >= 0) sceKernelWaitSema(audio_sema, 1, NULL);
    for (v = 0; v < MAX_VOICES; v++) {
        if (!voices[v].active) {
            oldest = v;
            break;
        }
        if (voices[v].pos > max_pos) {
            max_pos = voices[v].pos;
            oldest = v;
        }
    }
    voices[oldest].active = 1;
    voices[oldest].sfx_id = sfx;
    voices[oldest].requested_us = requested;
    voices[oldest].pos = 0;
    if (audio_sema >= 0) sceKernelSignalSema(audio_sema, 1);
}

int sc_audio_sfx_load(SCSfxId sfx)
{
    char path[320];
    SfxClip fresh;
    if (sfx < 0 || sfx >= SC_SFX_COUNT) return -1;
    if (sfx_clips[sfx].pcm) return 0;
    build_audio_path(path, sizeof(path), sfx_filenames[sfx]);
    /* Decode into a temp clip first, then swap under the mixer semaphore:
       publishing the clip field-by-field raced with the audio thread and
       could hand it a torn (pcm, frames, channels) triple = garbage bursts. */
    /* Prefer packed stings. Older installations only have the Ogg files. */
    int loaded = -1;
    if (sfx >= SC_SFX_LEVELCOMPLETE && sfx <= SC_SFX_EXPSALUTE2) {
        char *ext = strrchr(path, '.');
        if (ext && !strcmp(ext, ".ogg")) {
            memcpy(ext, ".ima", 5);
            loaded = load_ima_clip(path, &fresh);
            memcpy(ext, ".ogg", 5);
        }
    }
    if (loaded && (sfx < SC_SFX_MENU ? load_ima_clip : load_ogg_clip)(path, &fresh) != 0) {
        audio_log("sfx %s FAILED to load (on demand)", sfx_filenames[sfx]);
        return -1;
    }
    if (audio_sema >= 0) sceKernelWaitSema(audio_sema, 1, NULL);
    if (sfx_clips[sfx].pcm) {
        free(fresh.pcm);
    } else {
        sfx_clips[sfx] = fresh;
    }
    if (audio_sema >= 0) sceKernelSignalSema(audio_sema, 1);
    return 0;
}

void sc_audio_sfx_unload(SCSfxId sfx)
{
    int v;
    if (sfx < 0 || sfx >= SC_SFX_COUNT) return;
    if (audio_sema >= 0) sceKernelWaitSema(audio_sema, 1, NULL);
    /* Silence any voice still playing this clip before freeing its PCM. */
    for (v = 0; v < MAX_VOICES; v++)
        if (voices[v].active && voices[v].sfx_id == sfx)
            voices[v].active = 0;
    free(sfx_clips[sfx].pcm);
    sfx_clips[sfx].pcm = NULL;
    sfx_clips[sfx].frames = 0;
    sfx_clips[sfx].channels = 0;
    if (audio_sema >= 0) sceKernelSignalSema(audio_sema, 1);
}

void sc_audio_get_stats(unsigned int *late, unsigned int *underruns,
                        unsigned int *max_produce_us)
{
    if (late) *late = audio_late_buffers;
    if (underruns) *underruns = audio_music_underruns;
    if (max_produce_us) *max_produce_us = audio_max_produce_us;
}

void sc_audio_shutdown(void)
{
    int i;
    audio_running = 0;
    if (decoder_wake >= 0) sceKernelSignalSema(decoder_wake, 1);
    if (voice_thid >= 0) {
        sc_audio_stop_voice();
        sceKernelWaitThreadEnd(voice_thid, NULL);
        sceKernelDeleteThread(voice_thid);
        voice_thid = -1;
    }
    if (decoder_thid >= 0) {
        sceKernelWaitThreadEnd(decoder_thid, NULL);
        sceKernelDeleteThread(decoder_thid);
        decoder_thid = -1;
    }
    if (audio_thid >= 0) {
        sceKernelWaitThreadEnd(audio_thid, NULL);
        sceKernelDeleteThread(audio_thid);
        audio_thid = -1;
    }
    close_music(pending_music);
    pending_music = NULL;
    music_change_pending = 0;
    sc_audio_voice_cache_free();
    if (decoder_wake >= 0) {
        sceKernelDeleteSema(decoder_wake);
        decoder_wake = -1;
    }
    if (voice_wake >= 0) {
        sceKernelDeleteSema(voice_wake);
        voice_wake = -1;
    }
    if (audio_ch >= 0) {
        sceAudioChRelease(audio_ch);
        audio_ch = -1;
    }
    if (audio_sema >= 0) {
        sceKernelDeleteSema(audio_sema);
        audio_sema = -1;
    }
    for (i = 0; i < SC_SFX_COUNT; i++) {
        free(sfx_clips[i].pcm);
        sfx_clips[i].pcm = NULL;
        sfx_clips[i].frames = 0;
    }
}

#if SC_PROFILE
unsigned int sc_audio_thread_ticks(void)
{
    SceKernelThreadInfo info;
    unsigned int total = 0;
    info.size = sizeof(info);
    if (audio_thid >= 0 && sceKernelReferThreadStatus(audio_thid, &info) >= 0)
        total += info.runClocks.low;
    info.size = sizeof(info);
    if (decoder_thid >= 0 && sceKernelReferThreadStatus(decoder_thid, &info) >= 0)
        total += info.runClocks.low;
    return total;
}
#endif
