#include "playthrough_bot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Scripted smoke playthrough of a single level (default: stage 1 level01).
 * Contract kept for rebuild.sh: one optional argument - the .lev path - and
 * exit code 0 only when the cow reaches the exit.
 */
int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "game-data/game/data/levels/1/level01.lev";
    int max_frames = PT_MAX_FRAMES;
    SCLevel level;
    SCGame game;
    PTReport rep;
    int i;

    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--fast") == 0) max_frames = 3600;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            max_frames = atoi(argv[++i]);
    }

    if (sc_level_load(&level, path) != 0) {
        fprintf(stderr, "level load failed: %s\n", sc_level_error());
        return 2;
    }
    if (sc_game_init(&game, &level) != 0) {
        fprintf(stderr, "game initialization failed\n");
        sc_level_free(&level);
        return 2;
    }

    pt_run(&level, &game, &rep, path, max_frames);
    pt_print_row(&rep);
    printf("level=%s objects=%d coins=%d/%d won=%d\n",
           level.name, level.object_count, rep.coins, rep.coin_total, rep.won);

    sc_game_free(&game);
    sc_level_free(&level);
    if (!rep.won) {
        fprintf(stderr, "scripted smoke playthrough did not reach the exit\n");
        return 1;
    }
    printf("PASS: %s reached the exit (jump interval %d)\n", path, PT_JUMP_INTERVAL);
    return 0;
}
