#include "../sc_game.h"
#include "../sc_enemy_pose.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define DT (1.0f / 60.0f)

/*
 * BUILD 56 behaviour regression tests (per-type CPers* patterns and the
 * new mechanics: boss throws/teleport, pig split, burrowing mole,
 * diving birds, storm clouds, fruit trees, lianas, ice, bonus level).
 * Synthetic flat levels only; the hero is teleported next to the beast
 * under test and kept alive by resetting health.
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

/* start at x=3 (falls to y=4), enemy object inserted by the test. */
static void build_base(SCLevel *level, SCLevelObject *objects, int count)
{
    memset(level, 0, sizeof(*level));
    memset(objects, 0, (size_t)count * sizeof(*objects));
    level->objects = objects;
    level->object_count = count;
    set_obj(&objects[0], "start", 2.0f, 12.0f, 4.0f, 8.0f);
    fill_ground(level, 110, 160);   /* x approx -72 .. 128 */
}

static void settle(SCGame *game, const SCLevel *level)
{
    int i;
    for (i = 0; i < 30; i++) sc_game_update(game, level, DT, 0, 0, 0, 0);
}

static void test_frog_hops(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    const SCGameEnemy *e;
    float max_y = -1e9f;
    int i;
    build_base(&level, objects, 2);
    set_obj(&objects[1], "frog", -2.0f, 8.0f, 2.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    for (i = 0; i < 600; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        if (e->y > max_y) max_y = e->y;
    }
    assert(max_y > sc_game_enemy(&game, 0)->spawn_y + 1.5f);  /* airborne hop */
    sc_game_free(&game);
    printf("frog hops OK\n");
}

static void test_bird_dives(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    int i, dived = 0;
    build_base(&level, objects, 2);
    /* rect centre (-10,10) is startpos, endpos (0,4) the opposite corner
       of the CPersBird patrol box: x [-10,0], y [4,10]. */
    set_obj(&objects[1], "bird", -12.0f, 12.0f, -8.0f, 8.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 4.0f;
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    /* hero stands on the ground inside the bird's box */
    game.x = sc_game_enemy(&game, 0)->spawn_x + 2.0f;
    game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f; game.on_ground = 1;
    for (i = 0; i < 900; i++) {
        const SCGameEnemy *e;
        game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        if (e->behavior_state == 1) dived = 1;
    }
    assert(dived);
    sc_game_free(&game);
    printf("bird dives OK\n");
}

static void test_flying_bounds(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    const SCGameEnemy *e;
    int i, attacked;

    /* bird: CPersBird orbits the startpos..endpos ellipse and only enters
       BT_ATTACK when the hero bound_rect intersects that box.  Hero far
       below the box: the bird must stay inside its cage, never attack. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "bird", -12.0f, 22.0f, -8.0f, 18.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 12.0f;
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    attacked = 0;
    for (i = 0; i < 1200; i++) {
        game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(e->x >= -10.001f && e->x <= 0.001f);
        assert(e->y >= 11.999f && e->y <= 20.001f);
        if (e->behavior_state == 1) attacked = 1;
    }
    assert(!attacked);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    sc_game_free(&game);

    /* bat: CPersBat stays perched on startpos until the hero comes within
       5 units horizontally, then flies the ellipse inside the box forever
       and never chases the hero. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "bat", -22.0f, 22.0f, -18.0f, 18.0f);
    objects[1].end_pos[0] = -10.0f;
    objects[1].end_pos[1] = 12.0f;
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    e = sc_game_enemy(&game, 0);
    assert(e->behavior_state == 0);
    for (i = 0; i < 300; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(e->behavior_state == 0);
        assert(fabsf(e->x - (-20.0f)) < 0.001f);
        assert(fabsf(e->y - 20.0f) < 0.001f);
    }
    /* hero passes under/next to the perch (not inside the box) */
    game.x = -17.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
    game.on_ground = 1;
    for (i = 0; i < 900; i++) {
        game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        if (e->behavior_state == 1) break;
    }
    assert(e->behavior_state == 1);
    for (i = 0; i < 900; i++) {
        game.x = -17.0f; game.y = 4.0f; game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(e->x >= -20.001f && e->x <= -10.0f + 0.001f);
        assert(e->y >= 11.999f && e->y <= 20.001f);
    }
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    sc_game_free(&game);

    /* wasp: CPersWasp wanders inside startpos..endpos and only attacks
       from BT_STAND when the hero overlaps the box. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "wasp", -12.0f, 22.0f, -8.0f, 18.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 12.0f;
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    attacked = 0;
    for (i = 0; i < 2400; i++) {
        game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(e->x >= -10.001f && e->x <= 0.001f);
        assert(e->y >= 11.999f && e->y <= 20.001f);
        if (e->behavior_state == 2) attacked = 1;
    }
    assert(!attacked);
    assert(game.health == SC_PLAYER_MAX_HEALTH);
    /* hero inside the box: wasp attacks and deals 25 damage on contact */
    {
        int hit = 0;
        for (i = 0; i < 900 && !hit; i++) {
            int hp = game.health;
            game.x = -6.0f; game.y = 13.0f;
            game.vx = 0.0f; game.vy = 0.0f; game.on_ground = 0;
            game.hurt_timer = 0.0f; game.shield_timer = 0.0f;
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            e = sc_game_enemy(&game, 0);
            if (e->behavior_state == 2) attacked = 1;
            if (game.health < hp) {
                hit = 1;
                assert(hp - game.health == 25);
            }
            game.health = SC_PLAYER_MAX_HEALTH;
        }
        assert(attacked && hit);
    }
    sc_game_free(&game);

    /* bird2: CPersBird2 walks horizontally inside its box, turns around at
       the edges and fires egg bullets, never diving at the hero. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "bird2", -12.0f, 22.0f, -8.0f, 18.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 12.0f;
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    {
        int shots = 0;
        for (i = 0; i < 1200; i++) {
            int pi, pn;
            game.health = SC_PLAYER_MAX_HEALTH;
            game.hurt_timer = 0.0f;
            pn = sc_game_projectile_count(&game);
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            e = sc_game_enemy(&game, 0);
            assert(e->x >= -10.001f && e->x <= 0.001f);
            assert(fabsf(e->y - 20.0f) < 0.001f);
            for (pi = 0; pi < sc_game_projectile_count(&game); pi++) {
                const SCProjectile *p = sc_game_projectile(&game, pi);
                if (p->kind == SC_PROJECTILE_EGG && p->life <= DT) {
                    shots++;
                    assert(fabsf(fabsf(p->vx) - 14.4f) < 0.01f);
                }
            }
            (void)pn;
        }
        assert(shots >= 1);
        assert(game.health == SC_PLAYER_MAX_HEALTH);
    }
    sc_game_free(&game);
    printf("flying bounds OK\n");
}

static void test_mole_burrows(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    int i, buried = 0;
    build_base(&level, objects, 2);
    /* far from the hero start so the settle fall cannot stomp it dead */
    set_obj(&objects[1], "mole", 30.0f, 8.0f, 34.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    for (i = 0; i < 900 && !buried; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        if (sc_game_enemy(&game, 0)->underground) buried = 1;
    }
    assert(buried);
    /* falling onto the buried mole must neither hurt nor kill */
    {
        const SCGameEnemy *e = sc_game_enemy(&game, 0);
        int hp_before = game.health;
        game.x = e->x; game.y = e->spawn_y + 3.0f; game.vy = -12.0f;
        game.on_ground = 0; game.hurt_timer = 0.0f;
        for (i = 0; i < 30; i++) sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(sc_game_enemy(&game, 0)->alive);
        assert(game.health >= hp_before - 25);  /* no buried contact damage */
    }
    sc_game_reset(&game);
    unsigned poses = 0;
    int rose = 0, hidden = 0, returned = 0;
    for (i = 0; i < 270; ++i) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        const SCGameEnemy *e = sc_game_enemy(&game, 0);
        if (e->underground) {
            hidden = 1;
            assert(e->y + e->height <= e->spawn_y + 0.001f);
            continue;
        }
        poses |= 1u << sc_enemy_pose(e).slot;
        if (e->y > e->spawn_y + 0.5f) {
            rose = 1;
            if (hidden) returned = 1;
        }
    }
    assert(rose && returned && poses == (1u << SC_ENEMY_ANIM_COUNT) - 1);
    for (int dir = -1; dir <= 1; dir += 2) {
        sc_game_reset(&game);
        const SCGameEnemy *e = sc_game_enemy(&game, 0);
        float hole = e->x;
        game.x = hole + dir*12;
        game.y = e->spawn_y;
        int hp = game.health, shots = 0;
        for (i = 0; i < 150; ++i) {
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            assert(e->x == hole);
            const SCProjectile *p = sc_game_projectile(&game, 0);
            if (p) {
                assert(p->kind == SC_PROJECTILE_STONE && p->vx*dir > 0);
                if (p->life <= DT) ++shots;
            }
        }
        assert(shots == 1 && game.health == hp - 34);
    }
    sc_game_free(&game);
    printf("mole burrows OK\n");
}

static void test_pig_split(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    int i, split_seen = 0;
    build_base(&level, objects, 2);
    set_obj(&objects[1], "boss_pig", -2.0f, 10.0f, 2.0f, 4.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_game_enemy_count(&game) == 1);
    for (i = 0; i < 6000; i++) {
        int any_alive = 0, bi;
        if ((i % 40) == 0) {
            const SCGameEnemy *boss = NULL;
            for (bi = 0; bi < sc_game_enemy_count(&game); bi++) {
                const SCGameEnemy *e = sc_game_enemy(&game, bi);
                if (e->alive) { boss = e; break; }
            }
            if (!boss) break;
            game.x = boss->x;
            game.y = boss->y + boss->height * 0.5f + 1.5f;
            game.vy = -10.0f; game.on_ground = 0;
            game.health = SC_PLAYER_MAX_HEALTH;
        }
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        if (sc_game_enemy_count(&game) == 2) split_seen = 1;
        for (bi = 0; bi < sc_game_enemy_count(&game); bi++)
            if (sc_game_enemy(&game, bi)->alive) any_alive = 1;
        if (split_seen && !any_alive) break;
    }
    assert(split_seen);
    assert(sc_game_enemy_count(&game) == 2);
    assert(sc_game_enemy(&game, 0)->generation == 1);
    assert(sc_game_enemy(&game, 1)->generation == 1);
    assert(!sc_game_enemy(&game, 0)->alive);
    assert(!sc_game_enemy(&game, 1)->alive);
    sc_game_reset(&game);
    assert(game.enemy_count == 1 && game.enemies[0].generation == 0);
    assert(game.enemies[0].width == 3.4f && game.enemies[0].speed == 3.5f);
    sc_game_free(&game);
    printf("pig split OK\n");
}

static void test_goat_throws_and_prof_flight(void)
{
    /* goat: projectile spawns after the 3 s throw timer and can hit */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        int i, threw = 0;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "goat", -2.0f, 10.0f, 2.0f, 4.0f);
        assert(sc_game_init(&game, &level) == 0);
        settle(&game, &level);
        game.x = sc_game_enemy(&game, 0)->x + 12.0f;
        game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f; game.on_ground = 1;
        for (i = 0; i < 600; i++) {
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            if (sc_game_projectile_count(&game) > 0) { threw = 1; break; }
        }
        assert(threw);
        assert(game.sound_events & SC_EVENT(CABBAGE));
        assert(sc_game_projectile(&game, 0));
        assert(sc_game_projectile(&game, 0)->kind == SC_PROJECTILE_CABBAGE);
        sc_game_free(&game);
    }
    /* boss bullets deal the original AddBullet power 34 */
    {
        static const int kinds[2] = {
            SC_PROJECTILE_CABBAGE, SC_PROJECTILE_RETORT
        };
        SCLevel level; SCLevelObject objects[1]; SCGame game;
        int k, i;
        build_base(&level, objects, 1);
        assert(sc_game_init(&game, &level) == 0);
        game.x = 20.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.on_ground = 1;
        for (k = 0; k < 2; k++) {
            SCProjectile *p = &game.projectiles[0];
            game.health = SC_PLAYER_MAX_HEALTH;
            game.hurt_timer = 0.0f; game.shield_timer = 0.0f;
            *p = (SCProjectile){.active = 1, .kind = kinds[k],
                                .x = 20.0f, .y = 5.0f};
            for (i = 0; i < 4 && p->active; i++)
                sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            assert(!p->active);
            assert(game.health == SC_PLAYER_MAX_HEALTH - 34);
        }
        sc_game_free(&game);
    }
    /* prof: dormant until the hero enters the boss trigger (frozen at
       spawn, no flight before the boss fight starts). */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        const SCGameEnemy *e;
        int i;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "prof", 58.0f, 10.0f, 62.0f, 4.0f);
        assert(sc_game_init(&game, &level) == 0);
        settle(&game, &level);
        e = sc_game_enemy(&game, 0);
        assert(!e->engaged);
        for (i = 0; i < 120; i++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(!e->engaged);
        assert(e->x == e->spawn_x && e->y == e->spawn_y);
        sc_game_free(&game);
    }
    /* prof: no contact damage (CPersProf.CheckAtaka only tracks timers;
       damage comes from retorts). */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        const SCGameEnemy *e;
        int i;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "prof", -2.0f, 10.0f, 2.0f, 4.0f);
        assert(sc_game_init(&game, &level) == 0);
        game.x = 0.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.on_ground = 1; game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        for (i = 0; i < 10; i++) {
            game.x = 0.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
            game.on_ground = 1; game.hurt_timer = 0.0f;
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        }
        e = sc_game_enemy(&game, 0);
        assert(e->alive && game.health == SC_PLAYER_MAX_HEALTH);
        sc_game_free(&game);
    }
    /* prof: hovers, then flies smoothly above the hero, attacks for 2 s
       and throws a retort (never teleports across the arena). */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        const SCGameEnemy *e;
        int i, flew = 0, approached = 0, attacked = 0, high_attack = 0;
        int threw = 0;
        float max_step = 0.0f;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "prof", 28.0f, 10.0f, 32.0f, 4.0f);
        assert(sc_game_init(&game, &level) == 0);
        settle(&game, &level);
        e = sc_game_enemy(&game, 0);
        assert(!e->engaged);
        game.x = 40.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.on_ground = 1; game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
        for (i = 0; i < 1800; i++) {
            float prev_x = e->x, prev_y = e->y;
            float step;
            int pi, pn;
            game.x = 40.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
            game.on_ground = 1; game.health = SC_PLAYER_MAX_HEALTH;
            game.hurt_timer = 0.0f;
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            e = sc_game_enemy(&game, 0);
            step = sqrtf((e->x - prev_x) * (e->x - prev_x) +
                         (e->y - prev_y) * (e->y - prev_y));
            if (step > max_step) max_step = step;
            assert(step < 2.0f);       /* continuous flight, no teleport */
            if (e->y > e->spawn_y + 2.0f) flew = 1;
            if (e->x > e->spawn_x + 2.0f) approached = 1;
            if (e->behavior_state == 2) {
                attacked = 1;
                /* CPersProf: the first attack happens near the spawn
                   point, later ones from 5..8.75 units above the hero. */
                if (flew && e->y > game.y + 3.0f && e->y < game.y + 16.0f)
                    high_attack = 1;
            }
            pn = sc_game_projectile_count(&game);
            for (pi = 0; pi < pn; pi++) {
                const SCProjectile *p = sc_game_projectile(&game, pi);
                if (p->kind == SC_PROJECTILE_RETORT && p->life <= DT * 1.5f) {
                    float v = sqrtf(p->vx * p->vx + p->vy * p->vy);
                    assert(fabsf(v - 18.0f) < 0.1f);
                    assert(game.sound_events & SC_EVENT(RETORT));
                    threw = 1;
                }
            }
            if (flew && approached && high_attack && threw) break;
        }
        assert(max_step > 0.02f);  /* really flies */
        assert(flew && approached && attacked && high_attack && threw);
        sc_game_free(&game);
    }
    printf("goat throws / prof flies and throws OK\n");
}

static void test_spider_thread(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    const SCGameEnemy *e;
    float radius, min_x = 1e9f, max_x = -1e9f, rest_x, rest_y;
    int i;
    build_base(&level, objects, 2);
    /* CPersSpider: rect centre (0,20) is the anchor, endpos (2,10)
       the far end of the thread.  The higher point is the anchor. */
    set_obj(&objects[1], "spider", -2.0f, 22.0f, 2.0f, 18.0f);
    objects[1].end_pos[0] = 2.0f;
    objects[1].end_pos[1] = 10.0f;
    assert(sc_game_init(&game, &level) == 0);
    e = sc_game_enemy(&game, 0);
    assert(e->kind == SC_ENEMY_VERTICAL);
    radius = (float)sqrt(2.0 * 2.0 + 10.0 * 10.0);
    assert(fabsf(e->spider_radius - radius) < 0.001f);
    /* Initial position is on the web circle near endpos (2,10), not at
       the bottom edge of the editor rect (y=18). */
    assert(fabsf(e->spawn_x - 2.0f) < 0.05f);
    assert(fabsf(e->spawn_y - 10.0f) < 0.05f);
    /* The hero below the spider must not pull it down; the spider
       keeps swinging on the same circle centered at (0,20). */
    game.x = 0.0f; game.y = 4.0f; game.vx = 0.0f; game.vy = 0.0f;
    for (i = 0; i < 300; i++) {
        float dx, dy;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        dx = e->x - 0.0f; dy = e->y - 20.0f;
        assert(fabsf(sqrtf(dx * dx + dy * dy) - radius) < 0.01f);
        if (e->x < min_x) min_x = e->x;
        if (e->x > max_x) max_x = e->x;
        game.x = 0.0f; game.y = 4.0f; game.health = SC_PLAYER_MAX_HEALTH;
        game.hurt_timer = 0.0f;
    }
    assert(max_x - min_x > 1.5f);          /* full pendulum swing >= 2|dx| */
    assert(max_x > 1.5f && min_x < -1.5f);
    /* Reset restores the starting point of the swing. */
    sc_game_reset(&game);
    e = sc_game_enemy(&game, 0);
    rest_x = e->spawn_x; rest_y = e->spawn_y;
    assert(fabsf(e->x - rest_x) < 0.001f && fabsf(e->y - rest_y) < 0.001f);
    sc_game_free(&game);

    /* Level data where endpos is above the rect centre is swapped by
       CPersSpider.Setup: endpos becomes the anchor, the rect centre
       the lower end.  Also the spider never drops toward a hero below. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "spider", -2.0f, 12.0f, 2.0f, 8.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 20.0f;
    assert(sc_game_init(&game, &level) == 0);
    e = sc_game_enemy(&game, 0);
    assert(fabsf(e->spider_ay - 20.0f) < 0.001f);
    assert(fabsf(e->spawn_y - 10.0f) < 0.01f);
    game.x = 0.0f; game.y = 4.0f;
    for (i = 0; i < 300; i++) {
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        e = sc_game_enemy(&game, 0);
        assert(fabsf(e->x) < 0.001f);
        assert(fabsf(e->y - 10.0f) < 0.001f);
        game.health = SC_PLAYER_MAX_HEALTH; game.hurt_timer = 0.0f;
    }
    sc_game_free(&game);

    /* spider2 (monsterID 5) starts near the anchor (radius 2.5) and
       climbs down to the full web radius and back: num = (1-cos)/2. */
    build_base(&level, objects, 2);
    set_obj(&objects[1], "spider2", -2.0f, 22.0f, 2.0f, 18.0f);
    objects[1].end_pos[0] = 0.0f;
    objects[1].end_pos[1] = 6.0f;
    assert(sc_game_init(&game, &level) == 0);
    e = sc_game_enemy(&game, 0);
    assert(fabsf(e->spawn_y - 17.5f) < 0.01f);
    game.x = 50.0f; game.y = 4.0f;
    {
        float low = 1e9f, high = -1e9f;
        for (i = 0; i < 150; i++) {
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            e = sc_game_enemy(&game, 0);
            assert(fabsf(e->x) < 0.001f);
            if (e->y < low) low = e->y;
            if (e->y > high) high = e->y;
        }
        assert(low < 6.05f && low > 5.9f);   /* reaches endpos y=6 */
        assert(high > 17.45f);               /* climbs back to 2.5 radius */
    }
    sc_game_free(&game);
    printf("spider thread/swing/spider2 OK\n");
}

static int cloud_fx_count(const SCGame *game)
{
    int i, n = 0;
    for (i = 0; i < SC_MAX_GARBAGE_FX; ++i)
        if (game->garbage_fx[i].active && game->garbage_fx[i].sheet == 1) n++;
    return n;
}

static void test_cloud_lightning(void)
{
    SCLevel level; SCLevelObject objects[3]; SCGame game;
    build_base(&level, objects, 3);
    set_obj(&objects[2], "platform1", 0, 4, 40, 2);
    for (int storm = 0; storm <= 1; ++storm) {
        set_obj(&objects[1], storm ? "cloud1" : "cloud2", 30, 12, 38, 10);
        assert(sc_game_init(&game, &level) == 0);
        assert(game.bolt_count == storm);
        game.x = 34; game.y = 4; game.on_ground = 1;
        sc_game_update(&game, &level, DT, 0, 0, 1, 0);
        assert(game.vy > 0);
        int landed = 0;
        for (int i = 0; i < 120; ++i) {
            int before = cloud_fx_count(&game);
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            if (game.on_ground) {
                /* Original cloud obstacles do not snap the hero to the
                   lowered top; landing stays inside the cloud band. */
                assert(game.support_object == 1);
                assert(game.y <= 11.8001f && game.y > 11.5f);
                assert(cloud_fx_count(&game) >= before + 3);
                landed = 1;
                break;
            }
        }
        assert(landed);
        /* CCloudObj.Physics forcedmove: standing in the cloud sinks
           0.02 units per 60 Hz tick; jumping ignores the drag. */
        {
            float before_y = game.y;
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            assert(game.on_ground && game.support_object == 1);
            assert(fabsf((before_y - game.y) - 0.02f) < 0.001f);
            before_y = game.y;
            sc_game_update(&game, &level, DT, 0, 0, 1, 0);
            assert(!game.on_ground && game.vy > 0.0f && game.y > before_y);
        }
        /* Pass-through puffs: one particle per fifth tick while the feet
           are inside the raw cloud rect and the hero is not standing. */
        sc_game_reset(&game);
        assert(cloud_fx_count(&game) == 0);
        game.x = 34; game.y = 11.0f; game.vy = 8.0f;
        game.on_ground = 0; game.support_object = -1;
        for (int i = 0; i < 5; ++i) {
            int before = cloud_fx_count(&game);
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            assert(cloud_fx_count(&game) == before + (i == 0 ? 1 : 0));
        }
        assert(game.platforms[1].cloud_tick == 0);

        /* Lightning cycle: cloud1 strikes its linked platform after
           0.8 s and damages 30 on overlap; cloud2 is inert. */
        sc_game_reset(&game);
        game.x = 30; game.y = 4; game.on_ground = 1;
        int heard = 0;
        for (int i = 0; i < 50; ++i) {
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
            if (game.sound_events & SC_EVENT(LIGHTNING)) heard = 1;
        }
        if (storm) {
            assert(game.bolts[0].time >= 0.8f && game.bolts[0].x == 30);
            assert(game.bolts[0].top_x >= game.bolts[0].left &&
                   game.bolts[0].top_x <= game.bolts[0].right);
            assert(game.health < SC_PLAYER_MAX_HEALTH);
            assert(game.spark_time > 0.0f);
            assert(heard);
        } else {
            assert(game.health == SC_PLAYER_MAX_HEALTH);
            assert(!heard);
        }
        sc_game_free(&game);
    }
    printf("cloud lightning OK\n");
}

static void test_fruit_shake(const char *tree, int expected)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    int i, fruited = 0;
    build_base(&level, objects, 2);
    set_obj(&objects[1], tree, 10.0f, 20.0f, 18.0f, 8.0f);
    assert(sc_game_init(&game, &level) == 0);
    assert(sc_tree_fruit_index(tree) == expected);
    assert(game.platforms[1].fruit_dropped == 0);
    for (int j = 0; j < SC_TREE_FRUITS; ++j) {
        float x, y;
        sc_tree_fruit_position(&objects[1], j, &x, &y);
        assert(x > 10 && x < 18 && y > 8 && y < 20);
    }
    /* fall fast through the canopy top (y=20) */
    game.x = 14.0f; game.y = 26.0f; game.vy = -20.0f; game.on_ground = 0;
    for (i = 0; i < 300; i++) {
        int pi, pn = sc_game_projectile_count(&game);
        for (pi = 0; pi < pn; pi++)
            if (sc_game_projectile(&game, pi)->kind == SC_PROJECTILE_FRUIT) {
                const SCProjectile *p = sc_game_projectile(&game, pi);
                assert(p->fruit_index == expected);
                float x, y;
                sc_tree_fruit_position(&objects[1], pi, &x, &y);
                assert(p->x == x && p->y == y);
                assert(pn == 5 && game.platforms[1].fruit_dropped == pn);
                fruited = 1;
            }
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        if (fruited) break;
    }
    assert(fruited);
    sc_game_reset(&game);
    assert(game.platforms[1].fruit_dropped == 0);
    assert(sc_game_projectile_count(&game) == 0);
    sc_game_free(&game);
    printf("fruit shake OK\n");
}

static void test_bonus_landing(void)
{
    SCLevel level; SCLevelObject objects[4]; SCGame game;
    build_base(&level, objects, 4);
    set_obj(&objects[1], "platform", -5, 4, 25, 3);
    set_obj(&objects[2], "platform", 20, 9, 10, 8);
    set_obj(&objects[3], "platform", 10, 22, 20, 21);
    assert(sc_game_init(&game, &level) == 0);
    SCProjectile *p = &game.projectiles[0];
    *p = (SCProjectile){.active=1, .kind=SC_PROJECTILE_FRUIT, .x=14, .y=16, .vy=-0.5f};
    for (int i = 0; i < 90; ++i)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(p->active && p->resting && p->ground_y == 9);
    assert(fabsf(p->y - 9.6f) < 0.001f && p->life > 0.5f);
    game.x = 14; game.y = 9;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!p->active && (game.sound_events & SC_EVENT(FRUIT_EAT)));
    sc_game_free(&game);
}

static void test_jump_and_swing(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    build_base(&level, objects, 2);
    set_obj(&objects[1], "apple-tree", 16, 20, 24, 4);
    assert(sc_game_init(&game, &level) == 0);
    settle(&game, &level);
    game.x = 20;
    assert(game.platforms[1].fruit_dropped == 0);
    for (int i = 0; i < 30; i++)
        sc_game_update(&game, &level, DT, 0, 0, i == 0, 0);
    assert(game.platforms[1].fruit_dropped == 5);
    sc_game_reset(&game);
    game.x = 26; /* outside the crown, inside the widened landing area */
    settle(&game, &level);
    assert(game.platforms[1].fruit_dropped == 5);
    sc_game_free(&game);

    set_obj(&objects[1], "liana", 19.5f, 20.5f, 20.5f, 19.5f);
    objects[1].end_pos[0] = 26;
    objects[1].end_pos[1] = 12;
    assert(sc_game_init(&game, &level) == 0);
    game.x = 23; game.y = 13;
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.on_liana);
    for (int i = 0; i < 60; i++)
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(game.on_liana && game.x < 22);
    sc_game_update(&game, &level, DT, 0, 1, 1, 0);
    assert(!game.on_liana && game.vx > 0 && game.vy > 0);
    sc_game_update(&game, &level, DT, 0, 0, 0, 0);
    assert(!game.on_liana);
    sc_game_free(&game);
}

static void test_liana_and_ice(void)
{
    /* liana: attach with up, climb, jump off */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        int i;
        float y0;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "liana", 20.0f, 26.0f, 22.0f, 6.0f);
        assert(sc_game_init(&game, &level) == 0);
        settle(&game, &level);
        game.x = 21.0f; game.y = 10.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.on_ground = 0;
        for (i = 0; i < 5; i++)
            sc_game_update_ex(&game, &level, DT, 0, 0, 1, 0, 0, 0);
        assert(game.on_liana);
        y0 = game.y;
        for (i = 0; i < 60; i++)
            sc_game_update_ex(&game, &level, DT, 0, 0, 1, 0, 0, 0);
        assert(game.y > y0 + 3.0f);
        sc_game_update_ex(&game, &level, DT, 0, 0, 0, 0, 1, 0);
        assert(!game.on_liana);
        assert(game.vy > 0.0f);
        sc_game_free(&game);
    }
    /* ice: friction is much lower than on normal ground */
    {
        SCLevel level; SCLevelObject objects[2]; SCGame game;
        int i;
        build_base(&level, objects, 2);
        set_obj(&objects[1], "ice1", 0.0f, 8.0f, 60.0f, 4.0f);
        assert(sc_game_init(&game, &level) == 0);
        settle(&game, &level);
        game.x = 10.0f; game.y = 8.0f; game.vx = 14.0f; game.vy = 0.0f;
        game.on_ground = 1; game.support_object = 1;
        for (i = 0; i < 30; i++)
            sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        assert(game.vx > 8.0f);   /* still sliding after 0.5 s */
        sc_game_free(&game);
    }
    printf("liana + ice OK\n");
}

static void test_bonus_level(void)
{
    SCLevel level; SCLevelObject objects[2]; SCGame game;
    int i, rained = 0;
    memset(&level, 0, sizeof(level));
    memset(objects, 0, sizeof(objects));
    level.objects = objects;
    level.object_count = 2;
    set_obj(&objects[0], "exit", 38.0f, 12.0f, 42.0f, 4.0f);
    set_obj(&objects[1], "coin1", 44.0f, 10.0f, 46.0f, 8.0f);
    /* no start object, no solid ground anywhere */
    assert(sc_game_init(&game, &level) == 0);
    assert(game.bonus_level);
    assert(game.spawn_x == 40.0f);
    for (i = 0; i < 600; i++) {
        int pi, pn;
        sc_game_update(&game, &level, DT, 0, 0, 0, 0);
        if (game.y < game.spawn_y - 1.0f) break;   /* must hover, not fall */
        pn = sc_game_projectile_count(&game);
        for (pi = 0; pi < pn; pi++)
            if (sc_game_projectile(&game, pi)->kind == SC_PROJECTILE_COIN)
                rained = 1;
        if (rained && i > 200) break;
    }
    assert(game.y == game.spawn_y);
    assert(rained);
    assert(!game.game_over);
    sc_game_free(&game);
    printf("bonus level OK\n");
}

int main(void)
{
    test_frog_hops();
    test_bird_dives();
    test_flying_bounds();
    test_mole_burrows();
    test_pig_split();
    test_goat_throws_and_prof_flight();
    test_spider_thread();
    test_cloud_lightning();
    test_fruit_shake("apple-tree", 0);
    test_fruit_shake("plum-tree", 1);
    test_fruit_shake("pear-tree", 2);
    test_bonus_landing();
    test_jump_and_swing();
    test_liana_and_ice();
    test_bonus_level();
    printf("PASS: behaviours (frog/bird/mole/pig/goat/prof/spider/cloud/fruit/liana/ice/bonus)\n");
    return 0;
}
