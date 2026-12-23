#include "../sc_game.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

/*
 * Regression tests for hazards, verified against CLevelObj.Physics in the
 * decompiled original:
 *   - fire and rake: Punish(25) while the hero's feet are in the rect;
 *   - picket/picket2: Punish(110) - a certain death;
 *   - guillotine: Punish(50) only while the blade sweeps down (0.7 s strike
 *     every extraparam seconds);
 *   - deadzone: BT_DEATHFALL - respawn at the checkpoint keeping the level
 *     state;
 *   - danger, badwc and chasm are scenery and must NOT hurt (they used to).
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

static void build_base(SCLevel *level, SCLevelObject *objects, int count)
{
    memset(level, 0, sizeof(*level));
    memset(objects, 0, (size_t)count * sizeof(*objects));
    level->objects = objects;
    level->object_count = count;
    set_obj(&objects[0], "start", 2.0f, 12.0f, 4.0f, 8.0f);
    fill_ground(level, 120, 150);
}

static void test_fire_and_rake(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;

    build_base(&level, objects, 3);
    set_obj(&objects[1], "fire", 20.0f, 8.0f, 24.0f, 4.0f);
    set_obj(&objects[2], "rake", 40.0f, 6.0f, 44.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.x = 22.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 25);
    assert(game.hurt_timer > 2.5f);        /* 3 s of invulnerability */
    for (i = 0; i < 60; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 25);   /* still protected */

    game.hurt_timer = 0.0f;
    game.x = 42.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 50);   /* rake: 25 more */
    assert(game.platforms[2].obj_time > 0);
    assert(game.next_burst == 2);
    game.x = 10;
    for (i = 0; i < 80; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.platforms[2].obj_time == 0);
    sc_game_reset(&game);
    assert(game.next_burst == 0);
    for (i = 0; i < SC_BURSTS; ++i) assert(!game.bursts[i].color);
    sc_game_free(&game);
}

static void test_picket_kills(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;

    build_base(&level, objects, 2);
    set_obj(&objects[1], "picket", 20.0f, 8.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.x = 22.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    /* Punish(110): BT_DEATH for 2000 ms before b_maindeath. */
    assert(game.health == 0);
    assert(game.death_timer > 1.9f);
    assert(game.life_event & SC_LIFE_EVENT_DEATH);
    assert(game.deaths == 0 && game.lives == 3);
    assert(!game.death_fall);
    for (i = 0; i < SC_BURSTS; ++i) assert(!game.bursts[i].color);
    /* The death animation freezes controls and ignores hits. */
    sc_game_update(&game, &level, DT, 1, 1, 0, 0);
    assert(game.deaths == 0 && game.x == 22.0f && game.y == 4.0f);
    while (game.death_timer > 1.6f)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.death_dy > 0);
    while (game.death_timer > 0.6f)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.death_dy < -10 && game.death_dx > 0);
    for (i = 0; i < 130 && game.death_timer > 0.0f; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.death_timer == 0.0f && !game.death_dx && !game.death_dy);
    assert(game.life_event & SC_LIFE_EVENT_RESPAWN);
    assert(game.deaths == 1);
    assert(game.lives == 2);   /* one life lost at b_maindeath */
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    assert(game.x == game.spawn_x && game.y == game.spawn_y);
    assert(game.hurt_timer > 2.5f); /* 3 s RestartAfterLoseLife grace */
    sc_game_free(&game);
}

static void test_last_life_game_over(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;

    build_base(&level, objects, 2);
    set_obj(&objects[1], "picket", 20.0f, 8.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    game.lives = 1;
    game.x = 22.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.life_event & SC_LIFE_EVENT_DEATH);
    for (i = 0; i < 130 && game.death_timer > 0.0f; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.game_over);
    assert(game.life_event & SC_LIFE_EVENT_GAMEOVER);
    assert(!(game.life_event & SC_LIFE_EVENT_RESPAWN));
    assert(game.deaths == 1);
    sc_game_free(&game);
}

static void test_guillotine_strikes(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;

    build_base(&level, objects, 2);
    set_obj(&objects[1], "guillotine", 20.0f, 12.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.x = 22.0f;
    game.y = 4.0f;
    /* The blade is parked up top for the first second: no damage. */
    for (i = 0; i < 30; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    assert(sc_blade_extension(&game.platforms[1]) == 0);
    for (i = 0; i < 51; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(sc_blade_extension(&game.platforms[1]) > 0.98f);
    /* The 0.7 s strike sweeps through the hero: 50 HP (CGuillotineObj). */
    for (i = 0; i < 69; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(sc_blade_extension(&game.platforms[1]) == 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 50);
    sc_game_free(&game);
}

static void test_guillotine_extraparam_parse(void)
{
    /* CGuillotineObj.Init strips non-digits: "1.5" means 15 seconds. */
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;
    build_base(&level, objects, 2);
    set_obj(&objects[1], "guillotine", 20.0f, 12.0f, 24.0f, 4.0f);
    snprintf(objects[1].extra, sizeof(objects[1].extra), "1.5");
    assert(sc_game_init(&game, &level) == 0);
    for (i = 0; i < 180; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(sc_blade_extension(&game.platforms[1]) == 0);
    }
    sc_game_free(&game);
}

static void test_scenery_never_hurts(void)
{
    SCLevel level;
    SCLevelObject objects[4];
    SCGame game;
    int i;

    build_base(&level, objects, 4);
    set_obj(&objects[1], "danger", 20.0f, 12.0f, 24.0f, 4.0f);
    set_obj(&objects[2], "badwc", 22.0f, 12.0f, 26.0f, 4.0f);
    set_obj(&objects[3], "chasm", 24.0f, 20.0f, 32.0f, -20.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.x = 24.0f;
    game.y = 4.0f;
    for (i = 0; i < 120; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    /* danger/badwc are warning signs and a flushing toilet, chasm is painted
     * background on draw plane 3: none of them may hurt the hero. */
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    assert(game.deaths == 0);
    assert(game.x == 24.0f);
    sc_game_free(&game);
}

static void test_deadzone_respawn_keeps_state(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;

    build_base(&level, objects, 3);
    set_obj(&objects[1], "coin1", 10.0f, 8.0f, 12.0f, 6.0f);
    set_obj(&objects[2], "deadzone", 20.0f, 12.0f, 24.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.x = 11.0f;
    game.y = 6.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.coins == 1);

    game.x = 22.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.death_timer > 1.9f);
    assert(game.life_event & SC_LIFE_EVENT_DEATH);
    assert(game.deaths == 0 && game.death_fall);
    for (int i = 0; i < 130 && game.death_timer > 0.0f; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    /* Death respawns at the checkpoint and keeps the collected state -
     * SuperCowGame.RestartAfterLoseLife. */
    assert(game.life_event & SC_LIFE_EVENT_RESPAWN);
    assert(game.deaths == 1);
    assert(game.coins == 1);
    assert(game.x == game.spawn_x && game.y == game.spawn_y);
    sc_game_free(&game);
}

int main(void)
{
    test_fire_and_rake();
    test_picket_kills();
    test_last_life_game_over();
    test_guillotine_strikes();
    test_guillotine_extraparam_parse();
    test_scenery_never_hurts();
    test_deadzone_respawn_keeps_state();
    puts("PASS: fire/rake 25, picket lethal, guillotine strike, scenery safe, deadzone");
    return 0;
}
