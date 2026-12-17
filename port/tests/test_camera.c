#include "../sc_camera.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void check_view(const SCCamera *c, const SCGame *g)
{
    float feet = 136 + (c->y - g->y) * c->zoom;
    float x = 240 + (g->x - c->x) * c->zoom;
    assert(isfinite(feet) && isfinite(x));
    assert(feet - SC_PLAYER_HEIGHT * c->zoom > 24 && feet < 234);
    assert(x > 40 && x < 440);
    assert(fabsf(sc_camera_background(c, g)) <= 0.5f);
}

static void test_follow(float dt)
{
    SCGame g = {0};
    SCCamera c;
    g.bounds.left = -80; g.bounds.right = 100;
    g.bounds.bottom = 0; g.bounds.top = 40;
    g.on_ground = 1;
    sc_camera_reset(&c, &g);
    float start = c.y;
    g.x = 10;
    sc_camera_follow(&c, &g, dt, 0);
    assert(c.x == 10);
    g.x = -76;
    sc_camera_follow(&c, &g, dt, 0);
    assert(fabsf(c.x - 240 / c.zoom + 80) < 0.001f);
    g.x = 96;
    sc_camera_follow(&c, &g, dt, 0);
    assert(fabsf(c.x + 240 / c.zoom - 100) < 0.001f);
    g.x = 0;
    for (int i = 0; i * dt < 1.5f; i++) sc_camera_follow(&c, &g, dt, 1);
    assert(c.y < start - 4.8f);
    for (int i = 0; i * dt < 2; i++) sc_camera_follow(&c, &g, dt, 0);
    assert(fabsf(c.y - start) < 0.01f);
    g.on_ground = 0;
    g.vy = 12;
    g.y = 6;
    sc_camera_follow(&c, &g, dt, 0);
    assert(c.y == start);
    for (int i = 0; i < 50; i++) {
        g.y += 0.5f;
        sc_camera_follow(&c, &g, dt, 0);
        check_view(&c, &g);
    }
    g.vy = -20;
    float high = c.y;
    g.y -= 2;
    sc_camera_follow(&c, &g, dt, 0);
    assert(c.y == high);
    for (int i = 0; i < 60; i++) {
        g.y -= 1;
        sc_camera_follow(&c, &g, dt, 0);
        check_view(&c, &g);
    }
    g.deaths++; g.x = 40; g.y = 10;
    sc_camera_follow(&c, &g, dt, 0);
    assert(c.x == g.x && c.y >= g.y);
    check_view(&c, &g);
    SCGameEnemy boss = {.kind=SC_ENEMY_BOSS, .x=52, .y=10, .height=6, .alive=1};
    g.enemies = &boss; g.enemy_count = g.has_boss = 1;
    int frames = 0;
    float zoom = c.zoom;
    while (sc_camera_intro(&c, &g, dt, 0)) {
        zoom = fmaxf(zoom, c.zoom);
        ++frames;
        assert(frames * dt < 3.1f);
    }
    assert(frames * dt >= 2.99f && zoom > 18 && c.x == g.x && c.zoom == SC_CAMERA_ZOOM);
    sc_camera_reset(&c, &g);
    assert(sc_camera_intro(&c, &g, dt, 0));
    assert(sc_camera_intro(&c, &g, dt, 1));
    assert(!sc_camera_intro(&c, &g, dt, 0) && c.zoom == SC_CAMERA_ZOOM);
}

int main(int argc, char **argv)
{
    test_follow(1.f/60);
    test_follow(1.f/30);
    test_follow(1.f/20);
    int bosses = 0;
    assert(argc > 1);
    for (int i = 1; i < argc; i++) {
        SCLevel l;
        SCGame g;
        SCCamera c;
        assert(!sc_level_load(&l, argv[i]));
        assert(!sc_game_init(&g, &l));
        sc_camera_reset(&c, &g);
        assert(g.bounds.top - g.bounds.bottom >= 19.99f);
        printf("%s start %.1f,%.1f bounds %.1f..%.1f/%.1f..%.1f camera %.1f,%.1f\n",
               argv[i],g.x,g.y,g.bounds.left,g.bounds.right,g.bounds.bottom,g.bounds.top,c.x,c.y);
        check_view(&c, &g);
        for (int f = 0; f < 240; f++) {
            if (sc_camera_intro(&c, &g, 1.f/30, 0)) continue;
            sc_game_update(&g, &l, 1.f/30, 0, f > 60, f % 55 == 40, 0);
            sc_camera_follow(&c, &g, 1.f/30, f < 30);
            check_view(&c, &g);
        }
        for (int j = 0; j < g.enemy_count; ++j) {
            const SCGameEnemy *e = &g.enemies[j];
            if (e->kind != SC_ENEMY_BOSS) continue;
            ++bosses;
            g.x = e->x - 12;
            g.y = e->y;
            sc_camera_reset(&c, &g);
            float x0 = c.x, y0 = c.y;
            for (int f = 0; f < 45; ++f)
                assert(sc_camera_intro(&c, &g, 1.f/30, 0));
            assert(fabsf(c.x - e->x) < 0.1f);
            assert(fabsf(c.y - e->y - e->height * 0.5f) < 0.1f);
            assert(sc_camera_intro(&c, &g, 1.f/30, 1));
            assert(c.x == x0 && c.y == y0 && c.zoom == SC_CAMERA_ZOOM);
            assert(!sc_camera_intro(&c, &g, 1.f/30, 0));
        }
        sc_game_free(&g);
        sc_level_free(&l);
    }
    printf("PASS: camera bounds, jumps, falls, look-down, respawn, %d boss encounters, %d levels\n", bosses, argc-1);
}
