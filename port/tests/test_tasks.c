#include "../sc_game.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

/*
 * Regression tests for level tasks (curleveltask) and the exit, verified
 * against the decompiled original (SuperCowGame.PhysicGame b_switchexit and
 * CMainHero.CheckForObstactle objID 10):
 *   - task 0: the exit is open from the start;
 *   - task 1/2/4/5: the exit only switches on when all keys are taken / all
 *     monsters are killed / all garbage is stomped / the boss is dead;
 *   - the hero must stand in the shrunk exit box to finish the level;
 *   - the toilet is an easter egg, not an exit;
 *   - checkpoints trigger once and keep their respawn point.
 */

static void fill_ground(SCLevel *level, int first, int last)
{
    int i;
    for (i = first; i <= last; i++) level->ground[1][33][i] = 3;
}

static void set_obj(SCLevelObject *obj, const char *name,
                    float x0, float y0, float x1, float y1)
{
    memset(obj, 0, sizeof(*obj));
    snprintf(obj->name, sizeof(obj->name), "%s", name);
    obj->rect[0] = x0; obj->rect[1] = y0;
    obj->rect[2] = x1; obj->rect[3] = y1;
}

static void walk_right(SCGame *game, const SCLevel *level, int frames)
{
    /* The exit only counts the hero standing in it (BT_STAND): walk to
       just before the exit box (cx=40, box 39.6..40.4; friction stops
       the hero ~2 units past release), then release the key. */
    int i;
    for (i = 0; i < frames && !game->won && game->x < 37.8f; i++)
        sc_game_update(game, level, DT, 0, 1, 0, 0);
    for (i = 0; i < 240 && !game->won; i++)
        sc_game_update(game, level, DT, 0, 0, 0, 0);
}

/* One shared layout: floor, hero start at x=3, exit at x=40. */
static void build_base(SCLevel *level, SCLevelObject *objects, int count,
                       int task)
{
    memset(level, 0, sizeof(*level));
    memset(objects, 0, (size_t)count * sizeof(*objects));
    level->objects = objects;
    level->object_count = count;
    level->task = task;
    set_obj(&objects[0], "start", 2.0f, 12.0f, 4.0f, 8.0f);
    set_obj(&objects[1], "exit", 38.0f, 12.0f, 42.0f, 4.0f);
    fill_ground(level, 120, 150);   /* x from -80 to 120 */
}

static void test_task0_exit_open(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;

    build_base(&level, objects, 2, SC_TASK_NONE);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.exit_open);
    walk_right(&game, &level, 1200);
    assert(game.won);
    assert(game.reached_exit);
    sc_game_free(&game);
}

static void test_task1_needs_key(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;

    build_base(&level, objects, 3, SC_TASK_KEYS);
    set_obj(&objects[2], "key", -20.0f, 10.0f, -18.0f, 8.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.keys_total == 1);
    assert(!game.exit_open);

    /* Reaching the exit without the key must not finish the level. */
    game.x = 40.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.won);
    assert(game.reached_exit);
    assert(game.exit_open == 0);

    /* Take the key, then the exit switches on and works. */
    game.x = -19.0f;
    game.y = 8.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.keys == 1);
    assert(game.exit_open);
    assert(game.sound_events == (SC_EVENT(KEY) | SC_EVENT(TASK)));
    game.x = 40.0f;
    game.y = 4.0f;
    game.vy = 0.0f;
    game.on_ground = 0;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.won);
    assert(game.sound_events == (SC_EVENT(OPENEXIT) | SC_EVENT(APPLAUSE)));
    sc_game_free(&game);
}

static void test_task2_needs_monsters(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;

    build_base(&level, objects, 3, SC_TASK_MONSTERS);
    set_obj(&objects[2], "snail", -10.0f, 8.0f, -6.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.monster_total == 1);
    assert(!game.exit_open);

    game.x = 40.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.won);

    /* Stomp the snail: task done, exit opens. */
    game.x = sc_game_enemy(&game, 0)->x;
    game.y = sc_game_enemy(&game, 0)->y + 2.0f;
    game.vy = -12.0f;
    game.on_ground = 0;
    {
        int i;
        for (i = 0; i < 5 && sc_game_enemy(&game, 0)->alive; i++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    }
    assert(game.kills == 1);
    assert(game.exit_open);
    game.x = 40.0f;
    game.y = 4.0f;
    game.vy = 0.0f;
    game.on_ground = 0;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.won);
    sc_game_free(&game);
}

static void test_task4_needs_garbage(void)
{
    SCLevel level;
    SCLevelObject objects[4];
    SCGame game;
    int i;

    build_base(&level, objects, 4, SC_TASK_GARBAGE);
    set_obj(&objects[2], "bag", 10.0f, 8.0f, 14.0f, 4.0f);
    set_obj(&objects[3], "box", 20.0f, 8.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.garbage_total == 2);
    assert(!game.exit_open);

    /* Stomp the first piece of trash: the task is not finished yet. */
    game.x = 12.0f; game.y = 12.0f;
    game.vx = 0.0f; game.vy = 0.0f; game.on_ground = 0;
    for (i = 0; i < 80 && game.garbage == 0; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.garbage == 1);
    assert(!game.exit_open);

    /* Stomp the second one: the exit opens and both gave +50. */
    game.x = 22.0f; game.y = 12.0f;
    game.vx = 0.0f; game.vy = 0.0f; game.on_ground = 0;
    for (i = 0; i < 80 && game.garbage < 2; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.garbage == 2);
    assert(game.exit_open);
    assert(game.score == 100);
    sc_game_free(&game);
}

static void test_task5_needs_boss(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;

    build_base(&level, objects, 3, SC_TASK_BOSS);
    set_obj(&objects[2], "boss_pig", -12.0f, 10.0f, -4.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_game_enemy_count(&game) == 1);
    assert(sc_game_enemy(&game, 0)->kind == SC_ENEMY_BOSS);
    assert(!game.exit_open);

    game.x = 40.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.won);

    /* Bosses take several stomps (50 HP vs a 10 HP stomp in the original)
     * and are immune for 3 s after each hit (physpunishtimer). The pig
     * splits at zero HP (generation 0 -> brother pig): every boss must die
     * before the exit switches on. */
    for (i = 0; i < 6000; i++) {
        int bi, any_alive = 0;
        const SCGameEnemy *boss = NULL;
        for (bi = 0; bi < sc_game_enemy_count(&game); bi++) {
            const SCGameEnemy *e = sc_game_enemy(&game, bi);
            if (e->alive && e->kind == SC_ENEMY_BOSS) { any_alive = 1; boss = e; break; }
        }
        if (!any_alive) break;
        if ((i % 40) == 0 && boss) {
            game.x = boss->x;
            game.y = boss->y + boss->height * 0.5f + 1.5f;
            game.vy = -10.0f;
            game.on_ground = 0;
            game.health = SC_PLAYER_MAX_HEALTH;
        }
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    }
    assert(!sc_game_enemy(&game, 0)->alive);
    assert(sc_game_enemy(&game, 1) && !sc_game_enemy(&game, 1)->alive);
    assert(game.exit_open);
    game.x = 40.0f;
    game.y = 4.0f;
    game.vy = 0.0f;
    game.on_ground = 0;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.won);
    sc_game_free(&game);
}

static void test_exit_needs_feet_on_ground(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;

    build_base(&level, objects, 2, SC_TASK_NONE);
    assert(sc_game_init(&game, &level) == 0);

    /* Flying over the trigger box must not finish the level - the original
     * only checks when the hero stands (BT_STAND). */
    game.x = 40.0f;
    game.y = 20.0f;          /* feet above the exit box */
    game.vy = 0.0f;
    game.on_ground = 0;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.won);

    /* Landed inside the box: level complete. */
    game.x = 40.0f;
    game.y = 4.0f;
    game.vy = 0.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.won);
    sc_game_free(&game);
}

static void test_toilet_is_not_an_exit(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;

    build_base(&level, objects, 3, SC_TASK_NONE);
    set_obj(&objects[2], "toilet", 20.0f, 12.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);

    /* Sitting on the toilet scores points but never wins the level. */
    game.x = 22.0f;
    game.y = 4.0f;
    for (i = 0; i < 300; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.won);
    assert(game.score > 0);
    sc_game_free(&game);
}

static void test_checkpoint_once(void)
{
    SCLevel level;
    SCLevelObject objects[4];
    SCGame game;

    build_base(&level, objects, 4, SC_TASK_NONE);
    set_obj(&objects[2], "checkpoint", 10.0f, 12.0f, 14.0f, 8.0f);
    set_obj(&objects[3], "checkpoint2", 30.0f, 12.0f, 34.0f, 8.0f);
    assert(sc_game_init(&game, &level) == 0);

    /* Touch the first checkpoint. */
    game.x = 12.0f;
    game.y = 8.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.spawn_x == 10.0f);

    /* Touch the second: the respawn point moves forward. */
    game.x = 32.0f;
    game.y = 8.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.spawn_x == 30.0f);

    /* Walking back over the first checkpoint must not move the respawn
     * point backwards - each checkpoint triggers exactly once. */
    game.x = 12.0f;
    game.y = 8.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.spawn_x == 30.0f);
    sc_game_free(&game);
}

static void test_background_layer_ignored(void)
{
    /* SuperCowGame.InitGame skips objects with draw_plane > 2. */
    SCLevel level;
    SCLevelObject objects[4];
    SCGame game;
    build_base(&level, objects, 4, SC_TASK_NONE);
    set_obj(&objects[2], "coin1", 10.0f, 8.0f, 12.0f, 6.0f);
    objects[2].draw_layer = 3;
    set_obj(&objects[3], "checkpoint", 20.0f, 12.0f, 24.0f, 4.0f);
    objects[3].draw_layer = 3;
    assert(sc_game_init(&game, &level) == 0);
    assert(game.coin_total == 0);
    game.x = 11.0f; game.y = 6.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.coins == 0);
    game.x = 22.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.spawn_x == 3.0f);
    sc_game_free(&game);
}

int main(void)
{
    test_task0_exit_open();
    test_task1_needs_key();
    test_task2_needs_monsters();
    test_task4_needs_garbage();
    test_task5_needs_boss();
    test_exit_needs_feet_on_ground();
    test_toilet_is_not_an_exit();
    test_checkpoint_once();
    test_background_layer_ignored();
    puts("PASS: level tasks gate the exit, toilet easter egg, checkpoint once, background layer");
    return 0;
}
