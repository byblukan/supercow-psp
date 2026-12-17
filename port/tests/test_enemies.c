#include "../sc_game.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

/*
 * Regression tests for the monster roster, checked against monsterID_t,
 * CPersHost and game-data/game/data/gameobjs.txt:
 *   - the 16 monster types are snail, mole, dog, bird, spider, spider2,
 *     hedgehog, boss_pig, frog, goat, bat, wasp, bug, bird2, flycatcher,
 *     prof; "mummy" is a decor object and must never spawn as a monster;
 *   - hedgehogs cannot be stomped unless hypershoes are active;
 *   - bugs take 50 HP (CPersBug), other contact 25;
 *   - goat/boss_pig/prof are bosses.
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

static void build_level(SCLevel *level, SCLevelObject *objects, int count,
                        const char *enemy_name)
{
    memset(level, 0, sizeof(*level));
    memset(objects, 0, (size_t)count * sizeof(*objects));
    level->objects = objects;
    level->object_count = count;
    set_obj(&objects[0], "start", 2.0f, 12.0f, 4.0f, 8.0f);
    if (count > 1) set_obj(&objects[1], enemy_name, -2.0f, 8.0f, 2.0f, 4.0f);
    fill_ground(level, 120, 150);
}

static void test_roster(void)
{
    static const char *monsters[16] = {
        "snail", "mole", "dog", "bird", "spider", "spider2", "hedgehog",
        "boss_pig", "frog", "goat", "bat", "wasp", "bug", "bird2",
        "flycatcher", "prof"
    };
    static const char *not_monsters[] = {
        "mummy", "coin1", "bag", "danger", "toilet", "badexit1", "kennel",
        "waspnest", "colb_full", "clothes01"
    };
    size_t i;
    for (i = 0; i < 16; i++)
        assert(sc_game_is_enemy_name(monsters[i]));
    for (i = 0; i < sizeof(not_monsters) / sizeof(not_monsters[0]); i++)
        assert(!sc_game_is_enemy_name(not_monsters[i]));
}

static void test_mummy_is_decor(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;

    /* 8 "mummy" statues exist in the game data (decor in 2) - they must not
     * spawn patrolling monsters. */
    build_level(&level, objects, 2, "mummy");
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_game_enemy_count(&game) == 0);
    sc_game_free(&game);
}

static void test_flycatcher_spawns(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    const SCGameEnemy *enemy;

    build_level(&level, objects, 3, "flycatcher");
    set_obj(&objects[2], "platform1", -4.0f, 4.25f, 4.0f, 2.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_game_enemy_count(&game) == 1);
    enemy = sc_game_enemy(&game, 0);
    assert(enemy->kind == SC_ENEMY_STATIC);
    assert(enemy->spawn_y == 4.25f && enemy->y == enemy->spawn_y);
    /* CPersFlyCatcher never leaves its spot. */
    {
        int i;
        for (i = 0; i < 600; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    }
    enemy = sc_game_enemy(&game, 0);
    assert(enemy->alive);
    assert(enemy->x == enemy->spawn_x);
    assert(enemy->y == 4.25f);
    sc_game_free(&game);
}

static void test_boss_kinds(void)
{
    static const char *bosses[3] = { "boss_pig", "goat", "prof" };
    int i;
    for (i = 0; i < 3; i++) {
        SCLevel level;
        SCLevelObject objects[2];
        SCGame game;
        build_level(&level, objects, 2, bosses[i]);
        assert(sc_game_init(&game, &level) == 0);
        assert(sc_game_enemy_count(&game) == 1);
        assert(sc_game_enemy(&game, 0)->kind == SC_ENEMY_BOSS);
        assert(sc_game_enemy(&game, 0)->max_hp == 5 ||
               sc_game_enemy(&game, 0)->max_hp == 10);
        sc_game_free(&game);
    }
}

static void test_hedgehog_spiky(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;

    build_level(&level, objects, 2, "hedgehog");
    assert(sc_game_init(&game, &level) == 0);

    /* Without hypershoes the stomp bounces off without damage (monsterID 6
     * in CMainHero.CheckAttackMonster). */
    for (i = 0; i < 3; i++) {
        game.x = sc_game_enemy(&game, 0)->x;
        game.y = sc_game_enemy(&game, 0)->y + 1.5f;
        game.vy = -12.0f;
        game.on_ground = 0;
        {
            int f;
            for (f = 0; f < 20; f++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        }
    }
    assert(sc_game_enemy(&game, 0)->alive);
    assert(game.kills == 0);

    assert(game.combo == 0 && game.max_combo == 0);

    /* Double damage cancels the spines' 50% reduction. */
    game.hypershoes_timer = 10.0f;
    for (i = 0; i < 4 && sc_game_enemy(&game, 0)->alive; i++) {
        game.x = sc_game_enemy(&game, 0)->x;
        game.y = sc_game_enemy(&game, 0)->y + 1.5f;
        game.vy = -12.0f;
        game.on_ground = 0;
        {
            int f;
            for (f = 0; f < 20; f++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        }
        game.hypershoes_timer = 10.0f;
    }
    assert(!sc_game_enemy(&game, 0)->alive);
    assert(game.kills == 1);
    for (i = 0; i < 120 && !game.on_ground; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.on_ground && game.max_combo == 1);
    assert(game.landed_combo == 0 && game.score == 150);
    sc_game_free(&game);
}

static void stomp(SCGame *g, SCLevel *l, int index)
{
    SCGameEnemy *e = &g->enemies[index];
    g->x = e->x;
    g->y = e->y + e->height + 0.05f;
    g->vy = -12;
    g->on_ground = 0;
    sc_game_update(g, l, DT, 0, 0, 0, 0);
}

static void test_stomp_scores(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    build_level(&level, objects, 3, "snail");
    set_obj(&objects[2], "dog", 10, 8, 14, 4);
    assert(!sc_game_init(&game, &level));
    stomp(&game, &level, 0);
    stomp(&game, &level, 1);
    assert(game.kills == 2 && game.combo == 2 && game.score == 130);
    for (int i = 0; i < 120 && !game.on_ground; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.on_ground && game.landed_combo == 2 && game.score == 330);
    sc_game_free(&game);

    build_level(&level, objects, 2, "snail");
    strcpy(objects[1].extra, "3");
    assert(!sc_game_init(&game, &level));
    assert(game.enemies[0].max_hp == 3 && game.enemies[0].size_scale == 1.8f);
    game.hypershoes_timer = 2;
    stomp(&game, &level, 0);
    assert(game.enemies[0].hp == 1 && game.score == 50 && !game.kills);
    sc_game_free(&game);

    const char *boss[] = {"boss_pig", "goat", "prof"};
    const int points[] = {2000, 3000, 5000};
    for (int i = 0; i < 3; i++) {
        build_level(&level, objects, 2, boss[i]);
        assert(!sc_game_init(&game, &level));
        game.hypershoes_timer = 2;
        stomp(&game, &level, 0);
        assert(game.score == points[i] && game.combo == 1);
        assert(game.enemies[0].hp == game.enemies[0].max_hp - (i == 2 ? 1 : 2));
        stomp(&game, &level, 0);
        assert(game.score == points[i] && game.combo == 1);
        sc_game_free(&game);
    }
}

static void test_contact_damage(void)
{
    SCLevel level;
    SCLevelObject objects[2];
    SCGame game;
    int i;

    /* snail: the standard 25 HP bite */
    build_level(&level, objects, 2, "snail");
    assert(sc_game_init(&game, &level) == 0);
    game.x = sc_game_enemy(&game, 0)->x + 2.0f;
    game.y = 4.0f;
    for (i = 0; i < 6; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 25);
    sc_game_free(&game);

    /* bug: CPersBug.Punish(50) */
    build_level(&level, objects, 2, "bug");
    assert(sc_game_init(&game, &level) == 0);
    game.x = sc_game_enemy(&game, 0)->x + 2.0f;
    game.y = 4.0f;
    for (i = 0; i < 6; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.health == SC_PLAYER_MAX_HEALTH - 50);
    sc_game_free(&game);
}

int main(void)
{
    test_roster();
    test_mummy_is_decor();
    test_flycatcher_spawns();
    test_boss_kinds();
    test_hedgehog_spiky();
    test_stomp_scores();
    test_contact_damage();
    puts("PASS: 16 monster types, mummy decor, flycatcher, hedgehog spikes, damage");
    return 0;
}
