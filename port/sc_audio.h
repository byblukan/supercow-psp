#ifndef SC_AUDIO_H_INCLUDED
#define SC_AUDIO_H_INCLUDED

#if SC_PROFILE
unsigned int sc_audio_thread_ticks(void);
#endif

typedef enum {
#define SC_SOUND(id, file) SC_SFX_##id,
#include "sc_sounds.def"
#undef SC_SOUND
    SC_SFX_MENU,        /* menu / intro page click (resident) */
    SC_SFX_STATS0,      /* stats rows 1..6 (loaded on the stats screen) */
    SC_SFX_STATS1,
    SC_SFX_STATS2,
    SC_SFX_STATS3,
    SC_SFX_STATS4,
    SC_SFX_STATS5,
    SC_SFX_CAMERA,      /* finale camera flash (loaded on the ending screen) */
    SC_SFX_LEVELCOMPLETE, /* level-end sting (loaded at completion) */
    SC_SFX_MAPOPENLEVEL,  /* level-open sting from the map */
    SC_SFX_EXPSALUTE1,    /* stats 100% flourish (loaded on the stats screen) */
    SC_SFX_EXPSALUTE2,
    SC_SFX_COUNT
} SCSfxId;

/* Gameplay flags and playback indices share the same source of truth. */
#define SC_EVENT(id) (1ULL << SC_SFX_##id)
#define SC_EVENT_PRAISE (1ULL << 63)
_Static_assert(SC_SFX_MENU < 63, "gameplay sound mask is full");

int  sc_audio_init(const char *base_dir);
int  sc_audio_play_music(int music_id);
/* Stop the current track and wait until the audio thread has released it. */
void sc_audio_stop_music(void);
void sc_audio_play_sfx(SCSfxId sfx);
/* Load / free a single SFX clip on demand (UI screen SFX).  Resident clips
   (SC_SFX_JUMP..SC_SFX_MENU) are loaded by sc_audio_init; the rest are loaded
   when their screen appears and freed when it leaves. */
/* Volume buses (GameSettingsMenu sliders, 0..10, default 5): the music
   bus is separate; the sound bus covers SFX and voices together. */
void sc_audio_set_music_volume(int volume_0_10);
void sc_audio_set_sfx_volume(int volume_0_10);
int  sc_audio_sfx_load(SCSfxId sfx);
void sc_audio_sfx_unload(SCSfxId sfx);
/* Queue a streamed narration clip by relative path. A new request
   cancels the previous clip. Missing files produce silence. */
int  sc_audio_play_voice_file(const char *rel_path);
int  sc_audio_voice_finished(void);
void sc_audio_stop_voice(void);
void sc_audio_shutdown(void);
/* Preload IMA versions of the three praise clips so
   praise voice lines start on time without Memory Stick I/O stalls. */
int  sc_audio_voice_cache_load(const char *rel_path);
void sc_audio_voice_cache_free(void);
/* Diagnostics (profiler/summary): late buffers, decode underruns, worst
   buffer production time in microseconds. */
void sc_audio_start_stats(unsigned int *sfx, unsigned int *voice);
unsigned int sc_audio_max_wait_us(void);
void sc_audio_get_stats(unsigned int *late, unsigned int *underruns,
                        unsigned int *max_produce_us);

#endif
