#include "../sc_game.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

/*
 * Regression tests for bonuses and collectibles, classified exactly like
 * game-data/game/data/gameobjs.txt and CBonusObj/Bonus in the decompiled
 * original:
 *   - coins: coin1..coin3 only (20/30/50 points);
 *   - gems: gem1..gem3, gold, sack, pot, nugget, bracelet, brooch1, crown,
 *     goblet, locket1, perl, rings1..3, scepter - they all count towards the
 *     "gems" task and stat;
 *   - garbage: barrel01, bag, box - collected only by stomping them;
 *   - power-ups: life (+1 life, full heal), pack (+15 HP), aid (+30 HP),
 *     key, megajump/horseshoe/firmness (+20 s, capped at 40 s).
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
    fill_ground(level, 110, 160);
}

static void touch_at(SCGame *game, const SCLevel *level, float x, float y)
{
    game->x = x;
    game->y = y;
    game->vx = 0.0f;
    game->vy = 0.0f;
    sc_game_update(game, level, DT, 0, 0, 0, 0);
}

static void test_coins_are_not_gems(void)
{
    SCLevel level;
    SCLevelObject objects[8];
    SCGame game;

    build_base(&level, objects, 8);
    set_obj(&objects[1], "coin1", 10.0f, 8.0f, 12.0f, 6.0f);
    set_obj(&objects[2], "coin2", 20.0f, 8.0f, 22.0f, 6.0f);
    set_obj(&objects[3], "coin3", 30.0f, 8.0f, 32.0f, 6.0f);
    set_obj(&objects[4], "gold", 40.0f, 8.0f, 42.0f, 6.0f);
    set_obj(&objects[5], "gem1", 50.0f, 8.0f, 52.0f, 6.0f);
    set_obj(&objects[6], "sack", 60.0f, 8.0f, 62.0f, 6.0f);
    set_obj(&objects[7], "rings1", 70.0f, 8.0f, 72.0f, 6.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.coin_total == 3);      /* coin1..3 only */
    assert(game.gem_total == 4);       /* gold, gem1, sack, rings1 */

    touch_at(&game, &level, 11.0f, 6.0f);
    touch_at(&game, &level, 21.0f, 6.0f);
    touch_at(&game, &level, 31.0f, 6.0f);
    assert(game.coins == 3 && game.gems == 0);
    assert(game.score == 20 + 30 + 50);

    touch_at(&game, &level, 41.0f, 6.0f);
    touch_at(&game, &level, 51.0f, 6.0f);
    touch_at(&game, &level, 61.0f, 6.0f);
    touch_at(&game, &level, 71.0f, 6.0f);
    assert(game.coins == 3);           /* gems must not leak into coins */
    assert(game.gems == 4);
    sc_game_free(&game);
}

static void test_garbage_stomped_only(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;

    build_base(&level, objects, 3);
    set_obj(&objects[1], "bag", 20.0f, 8.0f, 24.0f, 4.0f);
    set_obj(&objects[2], "box", 40.0f, 8.0f, 44.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.garbage_total == 2);

    /* Walking into the bag from the side does not collect it (it is a
     * RIGID obstacle until stomped). */
    game.x = 15.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 1, 0, 0);
    assert(game.garbage == 0);

    /* Falling onto it collects it and bounces the hero off. */
    game.x = 22.0f;
    game.y = 12.0f;
    game.vy = -12.0f;
    game.on_ground = 0;
    for (i = 0; i < 60 && game.garbage == 0; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.garbage == 1);
    assert(game.vy > 0.0f);            /* bounce off the crushed trash */
    /* DrawGarbage: +50 score popup, dust burst and the 1 s bloom timer. */
    assert(game.score == 50);
    assert(game.platforms[1].obj_time > 0.0f &&
           game.platforms[1].obj_time < 0.2f);
    {
        int fx = 0, popups = 0;
        for (i = 0; i < SC_MAX_GARBAGE_FX; i++)
            if (game.garbage_fx[i].active) fx++;
        for (i = 0; i < SC_SCORE_POPUPS; i++)
            if (game.score_popups[i].active &&
                game.score_popups[i].amount == 50) popups++;
        assert(fx >= 10);             /* bag subtype emits 10 dust puffs */
        assert(popups >= 1);
    }

    /* The stomped bag is gone: the hero can now pass where it stood. */
    game.x = 22.0f;
    game.y = 4.0f;
    game.vy = 0.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.y == 4.0f);

    /* The bloom finishes in 1 s; petals keep falling after the dust
       puffs expired, and the flower state is clamped at 1.0. */
    game.x = 60.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
    game.on_ground = 1;
    for (i = 0; i < 70; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.platforms[1].obj_time >= 0.999f);
    assert(game.score == 50);
    {
        int fx = 0;
        for (i = 0; i < SC_MAX_GARBAGE_FX; i++)
            if (game.garbage_fx[i].active &&
                game.garbage_fx[i].frame == 2) fx++; /* bag petals */
        assert(fx >= 2);
    }
    /* A full level reset clears the crush effect and popup state. */
    sc_game_reset(&game);
    assert(game.garbage == 0 && game.platforms[1].obj_time == 0.0f);
    {
        int i2;
        for (i2 = 0; i2 < SC_MAX_GARBAGE_FX; i2++)
            assert(!game.garbage_fx[i2].active);
        for (i2 = 0; i2 < SC_SCORE_POPUPS; i2++)
            assert(!game.score_popups[i2].active);
    }
    sc_game_free(&game);
}

static void test_powerups(void)
{
    SCLevel level;
    SCLevelObject objects[9];
    SCGame game;

    build_base(&level, objects, 9);
    set_obj(&objects[1], "aid", 10.0f, 8.0f, 12.0f, 6.0f);
    set_obj(&objects[2], "pack", 20.0f, 8.0f, 22.0f, 6.0f);
    set_obj(&objects[3], "life", 30.0f, 8.0f, 32.0f, 6.0f);
    set_obj(&objects[4], "key", 40.0f, 8.0f, 42.0f, 6.0f);
    set_obj(&objects[5], "megajump", 50.0f, 8.0f, 52.0f, 6.0f);
    set_obj(&objects[6], "horseshoe", 60.0f, 8.0f, 62.0f, 6.0f);
    set_obj(&objects[7], "firmness", 70.0f, 8.0f, 72.0f, 6.0f);
    set_obj(&objects[8], "horseshoe", 80.0f, 8.0f, 82.0f, 6.0f);
    assert(sc_game_init(&game, &level) == 0);

    game.health = 20;
    touch_at(&game, &level, 11.0f, 6.0f);
    assert(game.health == 50);                     /* aid heals 30 */
    touch_at(&game, &level, 21.0f, 6.0f);
    assert(game.health == 65);                     /* pack heals 15 */
    touch_at(&game, &level, 31.0f, 6.0f);
    assert(game.lives == 4);
    assert(game.health == SC_PLAYER_MAX_HEALTH);   /* life heals fully */
    touch_at(&game, &level, 41.0f, 6.0f);
    assert(game.keys == 1);

    touch_at(&game, &level, 51.0f, 6.0f);
    assert(game.megajump_timer > 19.0f && game.megajump_timer <= 20.0f);
    touch_at(&game, &level, 61.0f, 6.0f);
    assert(game.hypershoes_timer > 19.0f);
    touch_at(&game, &level, 71.0f, 6.0f);
    assert(game.shield_timer > 19.0f);
    touch_at(&game, &level, 81.0f, 6.0f);
    /* Second horseshoe stacks but the cap is 40 s (CBonusObj). */
    assert(game.hypershoes_timer > 39.0f && game.hypershoes_timer <= 40.0f);
    sc_game_free(&game);
}

static void test_secret_counts(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;

    build_base(&level, objects, 2);
    set_obj(&objects[1], "secret", 20.0f, 12.0f, 30.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(game.secret_total == 1);

    game.x = 25.0f;
    game.y = 4.0f;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.secrets == 1);
    assert(game.secret_time == 3 && (game.sound_events & SC_EVENT(SECRET)));
    for (int i = 0; i < 181; ++i) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(!(game.sound_events & SC_EVENT(SECRET)));
        if (i == 89) assert(game.secret_time > 1.49f && game.secret_time < 1.51f);
    }
    game.x = 10;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    game.x = 25;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.secrets == 1 && game.secret_time == 0);
    sc_game_reset(&game);
    game.x = 25;
    game.y = 4;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.secret_time == 3);
    sc_game_reset(&game);
    assert(game.secret_time == 0);
    sc_game_free(&game);
}

static void test_landing_rewards(void)
{
    SCLevel level;
    SCLevelObject objects[7];
    SCGame game;
    for (int n = 1; n <= 6; n++) {
        build_base(&level, objects, n + 1);
        for (int i = 1; i <= n; i++)
            set_obj(&objects[i], "coin1", 10, 12, 12, 10);
        assert(sc_game_init(&game, &level) == 0);
        touch_at(&game, &level, 11, 10);
        assert(game.jump_pickups == n && game.praise_time == 0);
        for (int i = 0; i < 100 && !game.on_ground; i++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(game.on_ground && !game.jump_pickups);
        assert(game.praise_level == (n >= 4 ? n - 3 : 0));
        assert(game.score == n * 20);
        game.combo = n;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        int expected = n * 20 + (n >= 2 ? 50 * n * n : 0);
        assert(game.score == expected && game.max_combo == n && !game.combo);
        assert(!!(game.sound_events & SC_EVENT_PRAISE) == (n >= 2));
        for (int i = 0; i < 140; i++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(game.score == expected && game.praise_time <= 0);
        sc_game_free(&game);
    }
}

static void test_bonus_reanimation(void)
{
    /* CBonusObj.Init/Physics: extraparam is a respawn delay in seconds;
       mReanimated suppresses score/counter rewards on repeat pickups. */
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    int i;
    build_base(&level, objects, 3);
    set_obj(&objects[1], "coin1", 10.0f, 8.0f, 12.0f, 6.0f);
    snprintf(objects[1].extra, sizeof(objects[1].extra), "0.1");
    set_obj(&objects[2], "horseshoe", 20.0f, 8.0f, 22.0f, 6.0f);
    snprintf(objects[2].extra, sizeof(objects[2].extra), "0.1");
    assert(sc_game_init(&game, &level) == 0);
    touch_at(&game, &level, 11.0f, 6.0f);
    assert(game.coins == 1 && game.score == 20);
    assert(sc_game_object_collected(&game, 1));
    game.x = 60.0f; game.y = 4.0f; game.vx = game.vy = 0.0f;
    for (i = 0; i < 10; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!sc_game_object_collected(&game, 1));
    touch_at(&game, &level, 11.0f, 6.0f);
    assert(game.coins == 1 && game.score == 20);   /* no repeat reward */
    touch_at(&game, &level, 21.0f, 6.0f);
    assert(game.score == 70 && game.hypershoes_timer > 19.0f);
    game.x = 60.0f; game.y = 4.0f; game.vx = game.vy = 0.0f;
    for (i = 0; i < 10; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!sc_game_object_collected(&game, 2));
    game.hypershoes_timer = 10.0f;
    touch_at(&game, &level, 21.0f, 6.0f);
    assert(game.hypershoes_timer > 29.0f && game.score == 70);
    sc_game_free(&game);
}

int main(void)
{
    test_landing_rewards();
    test_coins_are_not_gems();
    test_garbage_stomped_only();
    test_powerups();
    test_secret_counts();
    test_bonus_reanimation();
    puts("PASS: coins vs gems, garbage stomp, power-ups, secrets, reanimation");
    return 0;
}
