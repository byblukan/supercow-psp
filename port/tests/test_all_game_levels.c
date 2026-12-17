#include "playthrough_bot.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Scripted playthrough of every level under game-data/game/data/levels.
 *
 * For each level the bot plays until it wins, gives up as stuck, or runs out
 * of time; one PTReport row is printed per level.  The test fails on broken
 * simulation state or on a level that no longer reaches the state recorded in
 * PT_EXPECT (the playability regression gate).  Pass --report-only to print
 * the table without gating.
 */

/* Playability expectations after the gameplay audit (see
 * reports/gameplay-audit.md): every level the scripted player can finish must
 * stay finishable.  expect=1 marks those; the gate fails when one of them is
 * no longer won.  Winning MORE levels than listed is fine (and means the bot
 * or the engine improved - please update the table).
 *
 * expect=0 rows are limits of the scripted player, not of the engine: long
 * levels where the bot runs out of its 15000-frame budget, task levels where
 * it misses the last key/monster, and 10/level06.lev which is a cut "bonus
 * garden" scene without a start object or any ground (it kills the hero
 * instantly in the original too). */
static const struct { const char *path; int expect_won; } PT_EXPECT[] = {
    { "1/level01.lev", 1 },  /* task=0 */
    { "1/level02.lev", 1 },  /* task=0 */
    { "1/level03.lev", 0 },  /* task=0 */
    { "2/level01.lev", 1 },  /* task=0 */
    { "2/level02.lev", 0 },  /* task=0 */
    { "2/level03.lev", 0 },  /* task=2 */
    { "2/level04.lev", 0 },  /* task=0; BUILD56: bot loses to diving birds (CPersBird) */
    { "3/level01.lev", 0 },  /* task=0 */
    { "3/level02.lev", 0 },  /* task=1 */
    { "3/level03.lev", 0 },  /* task=0 */
    { "3/level04.lev", 1 },  /* task=0 */
    { "3/level05.lev", 0 },  /* task=2 */
    { "4/level01.lev", 0 },  /* task=0 */
    { "4/level02.lev", 1 },  /* task=0 */
    { "4/level03.lev", 0 },  /* task=0 */
    { "4/level04.lev", 0 },  /* task=1; BUILD68: bot misses the last key at x=-275
                               * after the Xbox ground-row fix corrected monster
                               * patrol bounds from the grid (won total 13->15) */
    { "4/level05.lev", 0 },  /* task=5 */
    { "5/level01.lev", 1 },  /* task=1 */
    { "5/level02.lev", 0 },  /* task=0 */
    { "5/level03.lev", 0 },  /* task=1 */
    { "5/level04.lev", 0 },  /* task=0 */
    { "5/level05.lev", 1 },  /* task=0; BUILD56 bot route improvements */
    { "6/level01.lev", 0 },  /* task=0 */
    { "6/level02.lev", 0 },  /* task=2 */
    { "6/level03.lev", 1 },  /* task=0; BUILD56 bot route improvements */
    { "6/level04.lev", 0 },  /* task=0 */
    { "6/level05.lev", 0 },  /* task=5 */
    { "7/level01.lev", 0 },  /* task=2 */
    { "7/level02.lev", 0 },  /* task=0 */
    { "7/level03.lev", 0 },  /* task=0 */
    { "7/level04.lev", 0 },  /* task=0 */
    { "7/level05.lev", 0 },  /* task=0 */
    { "8/level01.lev", 0 },  /* task=0 */
    { "8/level02.lev", 0 },  /* task=0 */
    { "8/level03.lev", 0 },  /* task=0 */
    { "8/level04.lev", 1 },  /* task=0 */
    { "8/level05.lev", 0 },  /* task=1 */
    { "9/level01.lev", 0 },  /* task=1 */
    { "9/level02.lev", 1 },  /* task=0 */
    { "9/level03.lev", 0 },  /* task=2 */
    { "9/level04.lev", 0 },  /* task=0; BUILD56: bot loses to diving birds */
    { "9/level05.lev", 0 },  /* task=1; BUILD56: bot loses to diving birds */
    { "10/level01.lev", 0 },  /* task=0 */
    { "10/level02.lev", 0 },  /* task=0 */
    { "10/level03.lev", 0 },  /* task=4 */
    { "10/level04.lev", 0 },  /* task=5 */
    { "10/level05.lev", 0 },  /* task=0 */
    { "10/level06.lev", 0 },  /* task=0 */
};

static int expected_won(const char *rel)
{
    size_t i, n = sizeof(PT_EXPECT) / sizeof(PT_EXPECT[0]);
    for (i = 0; i < n; i++)
        if (strcmp(PT_EXPECT[i].path, rel) == 0) return PT_EXPECT[i].expect_won;
    return 1;
}

static int path_compare(const void *a, const void *b)
{
    const char *pa = *(const char *const *)a;
    const char *pb = *(const char *const *)b;
    long sa = strtol(pa, NULL, 10), sb = strtol(pb, NULL, 10);
    if (sa != sb) return (sa < sb) ? -1 : 1;
    return strcmp(pa, pb);
}

int main(int argc, char **argv)
{
    const char *root = "game-data/game/data/levels";
    int report_only = 0, max_frames = PT_MAX_FRAMES;
    char *labels[64];
    int label_count = 0;
    DIR *stages;
    struct dirent *stage;
    int levels = 0, sim_failures = 0, won_count = 0, stuck_count = 0;
    int death_total = 0, mismatch = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--report-only") == 0) report_only = 1;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atoi(argv[++i]);
        else root = argv[i];
    }

    stages = opendir(root);
    if (!stages) { perror(root); return 2; }
    while ((stage = readdir(stages)) != NULL && label_count < 64) {
        char probe[1024];
        DIR *dir;
        struct dirent *entry;
        if (stage->d_name[0] == '.') continue;
        snprintf(probe, sizeof(probe), "%s/%s", root, stage->d_name);
        dir = opendir(probe);
        if (!dir) continue;
        while ((entry = readdir(dir)) != NULL && label_count < 64) {
            char label[530];
            if (!strstr(entry->d_name, ".lev")) continue;
            snprintf(label, sizeof(label), "%s/%s", stage->d_name, entry->d_name);
            labels[label_count] = strdup(label);
            label_count++;
        }
        closedir(dir);
    }
    closedir(stages);
    qsort(labels, (size_t)label_count, sizeof(labels[0]), path_compare);

    for (i = 0; i < label_count; i++) {
        char path[1280];
        SCLevel level;
        SCGame game;
        PTReport rep;
        int frame, rc, game_initialized = 0;

        snprintf(path, sizeof(path), "%s/%s", root, labels[i]);
        rc = sc_level_load(&level, path);
        if (rc == 0) {
            rc = sc_game_init(&game, &level);
            game_initialized = rc == 0;
        }
        if (rc == 0) {
            /* short smoke sim first: catch NaN blowups cheaply */
            for (frame = 0; frame < 5; frame++)
                sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 0, 0);
            if (!isfinite(game.x) || !isfinite(game.y) ||
                !isfinite(game.vx) || !isfinite(game.vy))
                rc = -1;
        }
        if (rc == 0) {
            sc_game_reset(&game);
            pt_run(&level, &game, &rep, labels[i], max_frames);
            if (!isfinite(game.x) || !isfinite(game.y) ||
                !isfinite(game.vx) || !isfinite(game.vy))
                rc = -1;
        }
        if (game_initialized) sc_game_free(&game);
        if (level.objects) sc_level_free(&level);
        levels++;
        if (rc != 0) {
            fprintf(stderr, "FAIL %s: %s\n", path,
                    game_initialized ? "invalid simulation state" : sc_level_error());
            sim_failures++;
            continue;
        }
        pt_print_row(&rep);
        if (rep.won) won_count++;
        stuck_count += rep.stuck;
        death_total += rep.deaths;
        if (!report_only && !rep.won && expected_won(labels[i])) {
            fprintf(stderr, "FAIL %s: level is no longer winnable by the "
                    "scripted player\n", labels[i]);
            mismatch++;
        }
        free(labels[i]);
    }

    printf("levels=%d sim-failures=%d won=%d/%d stuck=%d deaths=%d mismatches=%d\n",
           levels, sim_failures, won_count, levels, stuck_count, death_total,
           mismatch);
    return (sim_failures || mismatch) ? 1 : 0;
}
