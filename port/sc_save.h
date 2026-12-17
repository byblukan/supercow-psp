#ifndef SC_SAVE_H
#define SC_SAVE_H
#include <stddef.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "sc_game.h"

#define MAX_LEVEL_PATHS 64
#define SC_SAVE_MAGIC 0x53435356u
typedef struct {
    unsigned int magic;
    unsigned int version;
    int last_index;
    int total_score;
    unsigned char completed[MAX_LEVEL_PATHS];
    /* BUILD 56 (v2): settings volumes (0..10) + trophy state. */
    unsigned char sound_vol;
    unsigned char music_vol;
    unsigned char trophies[13];         /* earned (presented) */
    unsigned char trophies_pending[13]; /* earned, presentation queued */
    int lives; /* v3: total shown on PSP, including the current life */
    /* Appended after the v3 prefix so older saves still load (zeroed). */
    unsigned char completion[MAX_LEVEL_PATHS]; /* best completeness % per level */
    unsigned char intro_seen;                  /* prologue already shown */
} SCSaveData;

/* v1 layout for migration of existing save files. */
typedef struct {
    unsigned int magic;
    unsigned int version;
    int last_index;
    int total_score;
    unsigned char completed[MAX_LEVEL_PATHS];
} SCSaveDataV1;

static SCSaveData save_data;

static void save_load(void)
{
    FILE *f = fopen("supercow_save.bin", "rb");
    memset(&save_data, 0, sizeof(save_data));
    save_data.magic = SC_SAVE_MAGIC;
    save_data.version = 3;
    save_data.lives = SC_INITIAL_LIVES;
    save_data.sound_vol = 5;
    save_data.music_vol = 5;
    if (f) {
        SCSaveData tmp = {0};
        size_t bytes = fread(&tmp, 1, sizeof(tmp), f);
        size_t lives_end = offsetof(SCSaveData, lives) + sizeof(tmp.lives);
        /* v2 is the unchanged prefix. Recover it even if the v3 tail is short. */
        if (bytes >= offsetof(SCSaveData, lives) && tmp.magic == SC_SAVE_MAGIC &&
            (tmp.version == 2 || tmp.version == 3)) {
            if (tmp.version == 2 || bytes < lives_end || tmp.lives < 1 ||
                tmp.lives > INT_MAX - SC_LEVEL_MAX_OBJECTS)
                tmp.lives = SC_INITIAL_LIVES;
            tmp.version = 3;
            save_data = tmp;
            if (save_data.sound_vol > 10) save_data.sound_vol = 5;
            if (save_data.music_vol > 10) save_data.music_vol = 5;
            {
                int i, progress = save_data.total_score > 0;
                for (i = 0; i < MAX_LEVEL_PATHS; i++)
                    if (save_data.completed[i]) progress = 1;
                if (bytes <= offsetof(SCSaveData, intro_seen) && progress)
                    save_data.intro_seen = 1;
                for (i = 0; i < MAX_LEVEL_PATHS; i++)
                    if (save_data.completion[i] > 100) save_data.completion[i] = 100;
            }
        } else {
            /* v1 migration: volumes default, trophies derived from progress */
            SCSaveDataV1 old;
            rewind(f);
            if (fread(&old, sizeof(old), 1, f) == 1 &&
                old.magic == SC_SAVE_MAGIC && old.version == 1) {
                save_data.last_index = old.last_index;
                save_data.total_score = old.total_score;
                memcpy(save_data.completed, old.completed, sizeof(save_data.completed));
                if (old.completed[0]) save_data.trophies[4] = 1;  /* boss 1 */
                if (save_data.total_score >= 100000) save_data.trophies[2] = 1;
                if (save_data.total_score >= 500000) save_data.trophies[6] = 1;
                if (old.total_score > 0 || old.completed[0]) save_data.intro_seen = 1;
            }
        }
        fclose(f);
    }
}

static void save_write(void)
{
    FILE *f;
    save_data.magic = SC_SAVE_MAGIC;
    save_data.version = 3;
    f = fopen("supercow_save.bin", "wb");
    if (f) {
        fwrite(&save_data, sizeof(save_data), 1, f);
        fclose(f);
    }
}

#endif
