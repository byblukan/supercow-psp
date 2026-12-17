/* Exercise the enemy tick in isolation so the hero cannot influence
   pursuit, stomps or deaths during the patrol measurement. */
#include "../sc_game.c"
#include <assert.h>

int main(int argc, char **argv)
{
    int checked = 0, failures = 0;
    assert(argc > 1);
    for (int l = 1; l < argc; ++l) {
        SCLevel level = {0};
        SCGame g = {0};
        assert(sc_level_load(&level, argv[l]) == 0);
        assert(sc_game_init(&g, &level) == 0);
        g.x = -10000;
        g.y = 500;
        for (int i = 0; i < g.enemy_count; ++i) {
            SCGameEnemy *e = &g.enemies[i];
            if (e->kind != SC_ENEMY_GROUND && e->kind != SC_ENEMY_BOSS) continue;
            SCGame solo = g;
            solo.enemies = e;
            solo.enemy_count = 1;
            float lo = e->x, hi = e->x;
            int turns = 0;
            for (int f = 0; f < 180; ++f) {
                float dir = e->direction;
                update_enemies(&solo, &level, 1.0f / 60);
                turns += dir != e->direction;
                assert(isfinite(e->x) && e->x >= e->min_x && e->x <= e->max_x);
                lo = fminf(lo, e->x);
                hi = fmaxf(hi, e->x);
            }
            int burrow = !strcmp(e->name, "mole");
            /* CPersProf is frozen until the boss fight triggers, so with
               the hero far away he must stay put instead of patrolling. */
            int dormant = !strcmp(e->name, "prof");
            if (turns > 10 ||
                (dormant ? hi != lo : (burrow ? hi != lo : hi - lo < 0.2f))) {
                fprintf(stderr, "%s #%d %s turns=%d travel=%.2f\n",
                        argv[l], i, e->name, turns, hi - lo);
                failures++;
            }
            checked++;
        }
        sc_game_free(&g);
        sc_level_free(&level);
    }
    printf("Patrol: levels=%d enemies=%d failures=%d\n", argc-1, checked, failures);
    return failures || !checked;
}
