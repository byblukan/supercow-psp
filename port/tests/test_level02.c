#include "../sc_game.h"
#include "../sc_tips.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    SCLevel level = {0};
    SCGame game;
    const float dt = 1.f / 60;
    assert(argc == 2 && !sc_level_load(&level, argv[1]));
    assert(!sc_game_init(&game, &level));
    game.x = -369;
    game.y = -9.7f;
    for (int k = 0; k < 120; k++)
        sc_game_update(&game, &level, dt, 1, 0, k % 20 == 1, 0);
    assert(game.coins == 4 && game.garbage >= 1 && game.x < -384);
    for (int k = 0; k < 150; k++)
        sc_game_update(&game, &level, dt, 0, 1, k % 20 == 1, 0);
    assert(game.x > -371 && !game.deaths);

    int ledges = 0, signs = 0, checkpoints = 0;
    for (int i = 0; i < level.object_count; i++) {
        const SCLevelObject *o = &level.objects[i];
        sc_game_reset(&game);
        game.x = (o->rect[0] + o->rect[2]) * 0.5f;
        game.y = o->rect[3];
        if (!strcmp(o->name, "platform5") && o->draw_layer == 2) {
            game.x = -356;
            game.y = o->rect[1] + 1;
            for (int k = 0; k < 30; k++)
                sc_game_update(&game, &level, dt, 0, 0, 0, 0);
            assert(game.support_object == i && fabsf(game.y - o->rect[1]) < 0.01f);
            ledges++;
        } else if (!strcmp(o->name, "tablet")) {
            sc_game_update(&game, &level, dt, 0, 0, 0, 0);
            assert(game.tip_object == i && game.tip_time > 0 && sc_tablet_text(o->extra));
            signs++;
        } else if (!strcmp(o->name, "checkpoint")) {
            for (int k = 0; k < 130; k++)
                sc_game_update(&game, &level, dt, 0, 0, 0, 0);
            assert(game.platforms[i].used && game.platforms[i].obj_time > 2);
            assert(game.spawn_x == o->rect[0] && game.checkpoint_time <= 0);
            checkpoints++;
        }
    }
    assert(ledges == 2 && signs == 5 && checkpoints == 1);
    sc_game_free(&game);
    sc_level_free(&level);
    puts("PASS: coin tunnel and return, two ledges, five tips and mushroom activation");
}
