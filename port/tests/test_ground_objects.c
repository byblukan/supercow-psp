#include "../sc_game.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/*
 * Regression for the "cow walks on top of the wall" bug.
 *
 * The original game (CMainHero.CheckForObstactle) collides the hero with
 * ar_obstacles built from level objects; Ground.ar_ground is only a painted
 * background.  A real .lev must therefore ignore the tile grid for physics
 * and stand on the platform objects.  Hand-made test levels keep the old
 * grid-based collision.
 */
static int test_decorative_fences(void)
{
    SCLevelObject objects[] = {
        { .name = "start", .rect = { -0.5f, 19.0f, 0.5f, 17.0f } },
        { .name = "fence1", .rect = { -4.0f, 13.0f, 4.0f, 9.0f }, .draw_layer = 0 },
        { .name = "fence2", .rect = { -4.0f, 8.0f, 4.0f, 4.0f }, .draw_layer = 2 },
        { .name = "semirigid", .rect = { -4.0f, 2.0f, 4.0f, 0.0f }, .draw_layer = 1 }
    };
    SCLevel level = { .objects = objects, .object_count = sizeof(objects) / sizeof(*objects) };
    SCGame game;
    int passed;
    if (sc_game_init(&game, &level) != 0) return 1;
    for (int i = 0; i < 120; i++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 0, 0);
    passed = game.on_ground && game.support_object == 3 && fabsf(game.y - 2.0f) < 0.01f;
    if (passed)
        puts("PASS: foreground and background fences do not support the cow");
    else
        fprintf(stderr, "FAIL: cow landed at y=%.2f on object %d instead of the floor\n",
                game.y, game.support_object);
    sc_game_free(&game);
    return !passed;
}

/*
 * Hills made of triangle slopes: the cow running uphill must be lifted
 * onto the slope (the original snaps a hero whose next position is inside
 * the triangle up to its hypotenuse), and running downhill it must track
 * the slope down instead of falling through it.  Regression: the cow
 * sank below the hill surface and fell through to the underside.
 */
static float hill_surface(float x)
{
    if (x < -2.0f || x > 10.0f) return 0.0f;
    if (x <= 4.0f) return x + 2.0f;        /* up: (-2,0) -> (4,6) */
    return 10.0f - x;                      /* down: (4,6) -> (10,0) */
}

static int test_hill_slopes(void)
{
    SCLevelObject objects[] = {
        { .name = "start", .rect = { -10.5f, 2.5f, -9.5f, 0.5f } },
        { .name = "semirigid", .rect = { -30.0f, 0.0f, -2.0f, -2.0f }, .draw_layer = 1 },
        { .name = "triangle", .rect = { -2.0f, 6.0f, 4.0f, 0.0f },
          .end_pos = { 4.0f, 6.0f }, .draw_layer = 1 },
        { .name = "triangle", .rect = { 4.0f, 6.0f, 10.0f, 0.0f },
          .end_pos = { 4.0f, 6.0f }, .draw_layer = 1 },
        { .name = "semirigid", .rect = { 10.0f, 0.0f, 200.0f, -2.0f }, .draw_layer = 1 }
    };
    SCLevel level = { .objects = objects, .object_count = sizeof(objects) / sizeof(*objects) };
    SCGame game;
    float min_clearance = 1e30f;
    int frame, passed;
    if (sc_game_init(&game, &level) != 0) return 1;
    for (frame = 0; frame < 480; frame++) {
        float clearance;
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 1, 0, 0);
        clearance = game.y - hill_surface(game.x);
        if (clearance < min_clearance) min_clearance = clearance;
    }
    passed = min_clearance > -0.55f && game.x > 12.0f &&
             game.on_ground && fabsf(game.y) < 0.01f;
    if (passed)
        printf("PASS: cow runs over hill slopes without sinking (min clearance %.2f)\n",
               min_clearance);
    else
        fprintf(stderr, "FAIL: cow sank through hill slope (min clearance %.2f, "
                        "end x=%.2f y=%.2f on_ground=%d)\n",
                min_clearance, game.x, game.y, game.on_ground);
    sc_game_free(&game);
    return !passed;
}

/* A diagonal descent can cross the incline even when the previous feet
 * position is lower than the surface at the end of the frame. */
static int test_airborne_slope(void)
{
    SCLevelObject objects[] = {
        { .name = "start", .rect = {-60, 19, -58, 17} },
        /* Stage 1, level 1. Mirror it for leftward jumps. */
        { .name = "triangle", .rect = {-61.59f, 17.68f, -55.99f, 12.72f},
          .end_pos = {-55.99f, 17.68f} }
    };
    SCLevel level = { .objects = objects, .object_count = 2 };
    SCGame game;
    const float steps[] = {1.f/60, 1.f/30, 1.f/20};
    for (int dir = 1; dir >= -1; dir -= 2) {
        objects[1].end_pos[0] = objects[1].rect[dir > 0 ? 2 : 0];
        if (sc_game_init(&game, &level)) return 1;
        for (int j = 0; j < 3; ++j) {
            sc_game_reset(&game);
            game.x = -58.79f;
            game.y = 15.25f; /* 0.05 above the midpoint */
            game.vx = dir * 14.f;
            game.vy = -9.f;
            sc_game_update(&game, &level, steps[j], dir < 0, dir > 0, 0, 0);
            float surface = 15.2f + dir * (game.x + 58.79f) * 4.96f / 5.6f;
            if (!game.on_ground || fabsf(game.y - surface) > 0.001f) {
                fprintf(stderr, "FAIL: slope landing at %.3f, expected %.3f\n", game.y, surface);
                sc_game_free(&game);
                return 1;
            }
            sc_game_update(&game, &level, steps[j], 0, 0, 1, 0);
            if (game.on_ground || game.vy <= 0) {
                sc_game_free(&game);
                return 1;
            }
        }
        /* Enter from the low edge above the slope, then repeat below
         * its base. Only the first trajectory intersects the surface. */
        for (int above = 0; above <= 1; ++above) {
            sc_game_reset(&game);
            game.x = objects[1].rect[dir > 0 ? 0 : 2] - dir * 0.1f;
            game.y = above ? 12.95f : 12.5f;
            game.vx = dir * 14.f;
            game.vy = -5.f;
            sc_game_update(&game, &level, 0.05f, dir < 0, dir > 0, 0, 0);
            if (game.on_ground != above) {
                fprintf(stderr, "FAIL: slope edge approach from %s\n", above ? "above" : "below");
                sc_game_free(&game);
                return 1;
            }
        }
        sc_game_free(&game);
    }
    puts("PASS: airborne slope landings and jumps in both directions");
    return 0;
}

static int test_collision_limits(void)
{
    SCLevelObject objects[] = {
        { .name = "start", .rect = {-5, 2, -3, 0} },
        { .name = "semirigid", .rect = {-12, 0, 0, -2} },
        { .name = "triangle", .rect = {0, 8, 8, 0}, .end_pos = {8, 8} },
        { .name = "rigid", .rect = {-8, 8, 3, 6} }
    };
    SCLevel level = { .objects = objects, .object_count = 4 };
    SCGame game;
    if (sc_game_init(&game, &level)) return 1;
    for (int fps = 20; fps <= 60; fps += 10) {
        float dt = 1.f / fps;
        sc_game_reset(&game);
        sc_game_update(&game, &level, dt, 0, 0, 0, 0);
        float highest = 0;
        for (int k = 0; k < fps; k++) {
            sc_game_update(&game, &level, dt, 0, 0, k == 0, 0);
            highest = fmaxf(highest, game.y);
        }
        if (fabsf(highest - 1.5f) > 0.001f || !game.on_ground) goto fail;
        for (int k = 0; k < fps; k++)
            sc_game_update(&game, &level, dt, 0, 1, 0, 0);
        if (game.x < 0 || game.y > 1.501f || !game.on_ground) goto fail;
        for (int k = 0; k < fps; k++)
            sc_game_update(&game, &level, dt, 1, 0, 0, 0);
        if (game.x >= 0 || !game.on_ground) goto fail;

        /* Near the apex, horizontal travel overtakes vertical rise. */
        game.x = 5; game.y = 5.02f; game.vx = 14; game.vy = 3;
        game.on_ground = 0;
        sc_game_update(&game, &level, dt, 0, 1, 0, 0);
        if (game.y < game.x - 0.001f || game.x < 5) goto fail;
        for (int dir = -1; dir <= 1; dir += 2) {
            game.x = dir * 510.99f; game.y = 123.49f;
            game.vx = dir * 14; game.vy = 24;
            sc_game_update(&game, &level, dt, dir < 0, dir > 0, 0, 0);
            if (fabsf(game.x) > 511 || game.y > 123.5f || game.vy > 0) goto fail;
        }
    }
    sc_game_free(&game);
    puts("PASS: ceiling, ramp clearance, retreat, jump apex and map limits");
    return 0;
fail:
    fprintf(stderr, "FAIL: collision at x=%.3f y=%.3f vy=%.3f\n", game.x, game.y, game.vy);
    sc_game_free(&game);
    return 1;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "game-data/game/data/levels/1/level01.lev";
    SCLevel level;
    SCGame game;
    int frame;

    memset(&level, 0, sizeof(level));
    if (sc_level_load(&level, path) != 0) {
        fprintf(stderr, "level load failed: %s\n", sc_level_error());
        return 2;
    }
    if (sc_game_init(&game, &level) != 0) {
        fprintf(stderr, "game init failed\n");
        sc_level_free(&level);
        return 2;
    }

    if (game.ground_grid_collision != 0) {
        fprintf(stderr, "FAIL: real level still uses the tile grid as a floor\n");
        sc_game_free(&game);
        sc_level_free(&level);
        return 1;
    }
    for (frame = 0; frame < 120; frame++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 0, 0);

    if (!game.on_ground) {
        fprintf(stderr, "FAIL: cow is not standing on an object surface\n");
        sc_game_free(&game);
        sc_level_free(&level);
        return 1;
    }
    /* level01's start platform is at y=14.4; the painted grid top is y=4. */
    if (fabsf(game.y - 14.39f) > 1.0f) {
        fprintf(stderr, "FAIL: cow landed at y=%.2f instead of the platform\n", game.y);
        sc_game_free(&game);
        sc_level_free(&level);
        return 1;
    }
    printf("PASS: real level uses object collision, cow stands at y=%.2f\n", game.y);

    /* The bridge near the first tutorial sign has a second walkway
       underneath. Check deck contact with the actual level geometry. */
    for (int i = 0; i < level.object_count; ++i) {
        const SCLevelObject *o = &level.objects[i];
        if (strcmp(o->name, "bridge") != 0) continue;
        sc_game_reset(&game);
        game.x = (o->rect[0] + o->rect[2]) * 0.5f;
        game.y = o->rect[1] + 2.0f;
        float span = o->rect[2] - o->rect[0] - 4.0f;
        float rest = o->rect[1] - 1.2f - span / 30.0f;
        float lowest = rest;
        int landed = 0;
        for (frame = 0; frame < 180; frame++) {
            sc_game_update(&game, &level, 1.f/60, 0, 0, 0, 0);
            if (!landed && !game.on_ground) continue;
            landed = 1;
            SCBridge b = sc_bridge_profile(&game.platforms[i], span + 4, game.swing_time);
            float deck = o->rect[1] - 1.2f - sc_bridge_drop(b, span * 0.5f);
            if (!game.on_ground || game.support_object != i ||
                fabsf(game.y - deck) > 0.001f || sc_bridge_drop(b, 0) != 0 ||
                sc_bridge_drop(b, span) != 0) {
                fprintf(stderr, "FAIL: bridge support frame %d y=%.3f\n", frame, game.y);
                return 1;
            }
            if (game.y < lowest) lowest = game.y;
        }
        if (!landed || lowest > rest - 0.5f || fabsf(game.y - rest) > 0.001f) {
            fprintf(stderr, "FAIL: bridge oscillation or decay at %.3f\n", game.y);
            return 1;
        }
        printf("PASS: real bridge low=%.2f settled=%.2f\n", lowest, game.y);
        /* Cross the span from the left anchor without jumping. */
        game.x = o->rect[0] + 1.5f;
        game.y = o->rect[1] - SC_BRIDGE_DECK;
        for (frame = 0; frame < 300 && game.x < o->rect[2] - 1.5f; frame++) {
            sc_game_update(&game, &level, 1.f/60, 0, 1, 0, 0);
            if (game.x > o->rect[0] + 7 && game.x < o->rect[2] - 4 &&
                (!game.on_ground || game.support_object != i)) {
                fprintf(stderr, "FAIL: bridge walk lost support x=%.3f y=%.3f\n", game.x, game.y);
                return 1;
            }
        }
        if (game.x < o->rect[2] - 1.5f || game.platforms[i].bridge_last < game.swing_time - 0.2f) {
            fprintf(stderr, "FAIL: walking did not excite the bridge\n");
            return 1;
        }
        sc_game_reset(&game);
        game.x = (o->rect[0] + o->rect[2]) * 0.5f;
        game.y = o->rect[3] - 1.5f;
        sc_game_update(&game, &level, 1.f/60, 0, 0, 0, 0);
        if (game.support_object == i || game.platforms[i].bridge_load != 0) {
            fprintf(stderr, "FAIL: bridge caught player below deck\n");
            return 1;
        }
    }
    /* Level 1-1 well. Drop just inside each lip, then through the gap
       off center on both sides. The spring is under the right side. */
    const float drops[] = { -286.34f, -283.61f, -286.14f, -283.81f };
    for (int i = 0; i < 4; ++i) {
        sc_game_reset(&game);
        game.x = drops[i];
        game.y = 6.0f;
        int entered = 0, exited = 0;
        for (frame = 0; frame < 120; ++frame) {
            sc_game_update(&game, &level, 1.f/60, 0, 0, 0, 0);
            if (game.y < 3.5f) entered = 1;
            if (entered && game.y > 4.33f) exited = 1;
        }
        if (i < 2 ? (entered || !game.on_ground || fabsf(game.y - 4.33f) > 0.001f)
                  : (!entered || (i == 3 && !exited))) {
            fprintf(stderr, "FAIL: well x=%.2f y=%.2f entered=%d exited=%d\n",
                    drops[i], game.y, entered, exited);
            sc_game_free(&game);
            sc_level_free(&level);
            return 1;
        }
    }
    puts("PASS: well rims, off-center entry and spring exit");
    sc_game_free(&game);
    sc_level_free(&level);
    if (test_collision_limits()) return 1;
    if (test_hill_slopes() != 0) return 1;
    if (test_airborne_slope()) return 1;
    return test_decorative_fences();
}
