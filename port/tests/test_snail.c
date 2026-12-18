#include "../sc_game.h"

#include <assert.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

static void fill_ground(SCLevel *level, int row, int first, int last)
{
    int i;
    for (i = first; i <= last; i++) level->ground[1][row][i] = 3;
}

static void build_level(SCLevel *level, SCLevelObject *objects)
{
    memset(level, 0, sizeof(*level));
    memset(objects, 0, 3 * sizeof(*objects));
    level->objects = objects;
    level->object_count = 3;

    strcpy(objects[0].name, "start");
    objects[0].rect[0] = -6.0f; objects[0].rect[1] = 8.0f;
    objects[0].rect[2] = -4.0f; objects[0].rect[3] = 4.0f;
    strcpy(objects[1].name, "coin1");
    objects[1].rect[0] = 30.0f; objects[1].rect[1] = 9.0f;
    objects[1].rect[2] = 32.0f; objects[1].rect[3] = 7.0f;
    strcpy(objects[2].name, "snail");
    objects[2].rect[0] = -2.0f; objects[2].rect[1] = 8.0f;
    objects[2].rect[2] = 2.0f;  objects[2].rect[3] = 4.0f;
    /* One flat run of tiles from x=-8 to x=64, surface at y=4. */
    fill_ground(level, 33, 126, 143);
}

static void test_spawn_and_patrol(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    const SCGameEnemy *enemy;
    int i, turned = 0;

    build_level(&level, objects);
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_game_is_enemy_name("snail"));
    assert(!sc_game_is_enemy_name("coin1"));
    assert(sc_game_enemy_count(&game) == 1);

    enemy = sc_game_enemy(&game, 0);
    assert(enemy != NULL);
    assert(enemy->alive);
    assert(enemy->spawn_x == 0.0f && enemy->spawn_y == 4.0f);
    /* The beast patrols the walkable run: x0+1 .. x1-1. */
    assert(enemy->min_x == -7.0f);
    assert(enemy->max_x == 63.0f);
    assert(enemy->speed > 0.0f);

    /* Keep the hero well clear of the patrol path. */
    for (i = 0; i < 1400; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        enemy = sc_game_enemy(&game, 0);
        assert(enemy->alive);
        assert(isfinite(enemy->x));
        assert(enemy->x >= enemy->min_x && enemy->x <= enemy->max_x);
        if (enemy->direction < 0.0f) turned = 1;
    }
    assert(turned);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    assert(game.kills == 0);
    sc_game_free(&game);
}

static void test_stomp(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;

    build_level(&level, objects);
    assert(sc_game_init(&game, &level) == 0);

    /* Drop right onto the shell (snail is 1.5 tall in the original). */
    game.x = 0.0f;
    game.y = sc_game_enemy(&game, 0)->y + sc_game_enemy(&game, 0)->height + 0.5f;
    game.vx = 0.0f;
    game.vy = -10.0f;
    game.on_ground = 0;
    for (i = 0; i < 5 && sc_game_enemy(&game, 0)->alive; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);

    assert(!sc_game_enemy(&game, 0)->alive);
    assert(game.kills == 1);
    assert(game.vy > 0.0f);           /* the hero bounces off the shell */
    assert(game.health == SC_PLAYER_MAX_HEALTH);

    /* A stomp must not cost health and must not fire twice. */
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.kills == 1);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    sc_game_free(&game);
}

static void test_fast_stomp(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    const float speeds[] = {-24.0f, -36.0f};
    unsigned i;

    build_level(&level, objects);
    for (i = 0; i < sizeof(speeds) / sizeof(speeds[0]); ++i) {
        assert(sc_game_init(&game, &level) == 0);
        game.x = game.enemies[0].x;
        game.y = game.enemies[0].y + game.enemies[0].height + 0.05f;
        game.vy = speeds[i];
        game.on_ground = 0;
        game.hurt_timer = 0.0f;
        /* One long frame can carry the feet below mid-shell or to the floor. */
        sc_game_update(&game, &level, 0.05f, 0, 0, 0, 0);
        assert(game.kills == 1 && !game.enemies[0].alive);
        assert(game.vy > 0.0f && !game.on_ground);
        assert(game.health == SC_PLAYER_MAX_HEALTH);
        sc_game_free(&game);
    }
}

static void test_side_attack(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    float start_x;
    int i;

    build_level(&level, objects);
    assert(sc_game_init(&game, &level) == 0);

    /* Walk into the snail from the side: 25 of 100 HP, then a grace period. */
    game.x = sc_game_enemy(&game, 0)->x + 2.0f;
    game.y = 4.0f;
    game.vx = 0.0f;
    game.vy = 0.0f;
    start_x = game.x;
    for (i = 0; i < 6; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 25);
    assert(game.hurt_timer > 0.0f);
    /* CMainHero.Punish does not push the hero away - no knock-back. */
    assert(game.x == start_x);

    /* Invulnerability lasts 3 s (original punishtime 3000 ms). */
    for (i = 0; i < 30; i++) {
        assert(game.hurt_timer > 0.0f);
        game.x = sc_game_enemy(&game, 0)->x + 2.0f;
        game.y = 4.0f;
        game.vy = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    }
    assert(game.health == SC_PLAYER_MAX_HEALTH - 25);
    sc_game_free(&game);
}

static void test_death_respawn(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int hit, i;

    build_level(&level, objects);
    assert(sc_game_init(&game, &level) == 0);

    /* Four hits with the grace period expired kill the hero.  The original
     * (BT_DEATH 2 s, then RestartAfterLoseLife) respawns at the checkpoint
     * with a full heal and keeps the level state: dead monsters stay dead,
     * alive ones keep patrolling where they are. */
    for (hit = 0; hit < 4; hit++) {
        game.hurt_timer = 0.0f;
        game.x = sc_game_enemy(&game, 0)->x + 2.0f;
        game.y = 4.0f;
        game.vx = 0.0f;
        game.vy = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        if (hit < 3)
            assert(game.health == SC_PLAYER_MAX_HEALTH - 25 * (hit + 1));
    }
    assert(game.health == 0 && game.death_timer > 1.9f);
    assert(game.life_event & SC_LIFE_EVENT_DEATH);
    for (i = 0; i < 130 && game.death_timer > 0.0f; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.life_event & SC_LIFE_EVENT_RESPAWN);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    assert(game.x == game.spawn_x && game.y == game.spawn_y);
    assert(game.deaths == 1 && game.lives == 2);
    assert(sc_game_enemy(&game, 0)->alive);   /* the snail keeps patrolling */
    sc_game_free(&game);
}

static void test_real_levels(const char *root)
{
    static const char *expected[] = {"1/level02.lev", "1/level03.lev"};
    static const int wanted[] = {4, 9};
    int t, checked = 0;
    for (t = 0; t < 2; t++) {
        char path[1024];
        SCLevel level;
        SCGame game;
        int i, frame;
        snprintf(path, sizeof(path), "%s/%s", root, expected[t]);
        if (sc_level_load(&level, path) != 0) continue;
        assert(sc_game_init(&game, &level) == 0);
        if (sc_game_enemy_count(&game) != wanted[t])
            fprintf(stderr, "FAIL %s: enemies=%d expected=%d\n",
                    path, sc_game_enemy_count(&game), wanted[t]);
        assert(sc_game_enemy_count(&game) == wanted[t]);
        for (i = 0; i < sc_game_enemy_count(&game); i++) {
            const SCGameEnemy *e = sc_game_enemy(&game, i);
            assert(isfinite(e->x) && isfinite(e->min_x) && isfinite(e->max_x));
            assert(e->max_x >= e->min_x);
            assert(e->x >= e->min_x && e->x <= e->max_x);
        }
        for (frame = 0; frame < 600; frame++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        for (i = 0; i < sc_game_enemy_count(&game); i++) {
            const SCGameEnemy *e = sc_game_enemy(&game, i);
            assert(isfinite(e->x));
            assert(e->x >= e->min_x && e->x <= e->max_x);
        }
        checked++;
        sc_game_free(&game);
        sc_level_free(&level);
    }
    printf("real levels checked=%d\n", checked);
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : "game-data/game/data/levels";
    test_spawn_and_patrol();
    test_stomp();
    test_fast_stomp();
    test_side_attack();
    test_death_respawn();
    if (argc > 1) test_real_levels(root);
    printf("PASS: snail spawn, patrol bounds, stomp, side attack, respawn\n");
    return 0;
}
