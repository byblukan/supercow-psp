#include "../sc_game.h"

#include <math.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    SCLevel level;
    SCLevelObject objects[3];
    SCGame game;
    SCLevel empty_level;
    SCLevelObject empty_start;
    SCGame empty_game;
    SCLevel platform_level;
    SCLevelObject platform_objects[2];
    SCGame platform_game;
    SCLevel triangle_level;
    SCLevelObject triangle_objects[2];
    SCGame triangle_game;
    SCLevel moving_level;
    SCLevelObject moving_objects[2];
    SCGame moving_game;
    SCLevel hazard_level;
    SCLevelObject hazard_objects[2];
    SCGame hazard_game;
    SCLevel checkpoint_level;
    SCLevelObject checkpoint_objects[2];
    SCGame checkpoint_game;
    SCLevel wall_level;
    SCLevelObject wall_objects[2];
    SCGame wall_game;
    SCLevel elevator_level;
    SCLevelObject elevator_objects[2];
    SCGame elevator_game;
    float moving_rect[4];
    int i;

    memset(&level, 0, sizeof(level));
    memset(objects, 0, sizeof(objects));
    level.objects = objects;
    level.object_count = 3;

    strcpy(objects[0].name, "start");
    objects[0].rect[0] = 2.0f; objects[0].rect[1] = 12.0f;
    objects[0].rect[2] = 4.0f; objects[0].rect[3] = 8.0f;
    strcpy(objects[1].name, "coin1");
    objects[1].rect[0] = 5.0f; objects[1].rect[1] = 9.0f;
    objects[1].rect[2] = 7.0f; objects[1].rect[3] = 7.0f;
    strcpy(objects[2].name, "exit");
    objects[2].rect[0] = 12.0f; objects[2].rect[1] = 10.0f;
    objects[2].rect[2] = 14.0f; objects[2].rect[3] = 4.0f;

    /* Positive tile values are solid; zero-filled cells are empty in exported .lev files. */
    for (i = 126; i < 144; i++) level.ground[1][33][i] = 3;

    assert(sc_game_init(&game, &level) == 0);
    assert(game.coin_total == 1);
    assert(game.x == 3.0f && game.y == 8.0f);

    for (i = 0; i < 90; i++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(game.on_ground);
    assert(game.y == 4.0f);

    sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 1, 0);
    assert(!game.on_ground && game.vy > 0.0f);
    for (i = 0; i < 24; i++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 1, 0, 1, 0);
    assert(game.coins == 0); /* held jump does not retrigger */
    /* Exit trigger needs the hero standing in it (BT_STAND): walk to just
       before the box (cx=13, box 12.8..13.2), then release and stop. */
    for (i = 0; i < 240 && game.x < 11.0f; i++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 1, 0, 0);
    for (i = 0; i < 120 && !game.won; i++)
        sc_game_update(&game, &level, 1.0f / 60.0f, 0, 0, 0, 0);

    assert(game.coins == 1);
    assert(sc_game_object_collected(&game, 1));
    assert(game.won);
    sc_game_reset(&game);
    assert(!game.won && game.coins == 0 && !sc_game_object_collected(&game, 1));

    sc_game_free(&game);

    memset(&empty_level, 0, sizeof(empty_level));
    memset(&empty_start, 0, sizeof(empty_start));
    strcpy(empty_start.name, "start");
    empty_start.rect[0] = 71.0f; empty_start.rect[1] = 12.0f;
    empty_start.rect[2] = 73.0f; empty_start.rect[3] = 8.0f;
    empty_level.objects = &empty_start;
    empty_level.object_count = 1;
    empty_level.ground[1][33][128] = 3; /* solid elsewhere; spawn is over an empty zero cell */
    assert(sc_game_init(&empty_game, &empty_level) == 0);
    for (i = 0; i < 90; i++)
        sc_game_update(&empty_game, &empty_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(!empty_game.on_ground && empty_game.y < 4.0f);
    sc_game_free(&empty_game);

    memset(&platform_level, 0, sizeof(platform_level));
    memset(platform_objects, 0, sizeof(platform_objects));
    strcpy(platform_objects[0].name, "start");
    platform_objects[0].rect[0] = 2.0f; platform_objects[0].rect[1] = 12.0f;
    platform_objects[0].rect[2] = 4.0f; platform_objects[0].rect[3] = 8.0f;
    strcpy(platform_objects[1].name, "platform6");
    platform_objects[1].rect[0] = 0.0f; platform_objects[1].rect[1] = 10.0f;
    platform_objects[1].rect[2] = 8.0f; platform_objects[1].rect[3] = 8.0f;
    platform_level.objects = platform_objects;
    platform_level.object_count = 2;
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.on_ground && platform_game.y == 10.0f);
    sc_game_free(&platform_game);

    strcpy(platform_objects[1].name, "platform3");
    platform_objects[1].rotation = 1.0f;
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    for (i = 0; i < 60; i++)
        sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(!platform_game.on_ground && platform_game.y < 8.0f);
    sc_game_free(&platform_game);
    /* Rotated static ice1/ice2 are decorative too (SuperCowGame case 0):
       the tilted ice1 over the 10-5 exit must not be a collision wall. */
    strcpy(platform_objects[1].name, "ice1");
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    for (i = 0; i < 60; i++)
        sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(!platform_game.on_ground && platform_game.y < 8.0f);
    sc_game_free(&platform_game);
    platform_objects[1].rotation = 0.0f;

    strcpy(platform_objects[1].name, "rigid");
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.on_ground && platform_game.y == 10.0f);
    sc_game_free(&platform_game);

    strcpy(platform_objects[1].name, "semirigid");
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.on_ground && platform_game.y == 10.0f);
    sc_game_free(&platform_game);

    strcpy(platform_objects[1].name, "bridge");
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    /* Four-unit span at quarter length: 0.1 units of settled sag. */
    for (i = 0; i < 180; i++)
        sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.on_ground && fabsf(platform_game.y - 8.7f) < 0.001f);
    sc_game_free(&platform_game);

    strcpy(platform_objects[1].name, "trampo4");
    assert(sc_game_init(&platform_game, &platform_level) == 0);
    assert(platform_game.platforms[1].tramp_time == 0.0f);
    sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.y == 10.0f);
    assert(!platform_game.on_ground && platform_game.vy > 0.0f);
    /* DrawTrampo pressed animation: 300 ms after the bounce. */
    assert(fabsf(platform_game.platforms[1].tramp_time - 0.3f) < 0.001f);
    sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.platforms[1].tramp_time > 0.28f &&
           platform_game.platforms[1].tramp_time < 0.29f);
    for (i = 0; i < 20; i++)
        sc_game_update(&platform_game, &platform_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(platform_game.platforms[1].tramp_time == 0.0f);
    sc_game_reset(&platform_game);
    assert(platform_game.platforms[1].tramp_time == 0.0f);
    sc_game_free(&platform_game);

    /* Elevator (CDynPlatformObj, objsubtype 4): collision is the 1.7-unit
       floor slab at the bottom of the cage sprite (rect.y0 = rect.y1 +
       1.7), not the roof of the 4x4 sprite rect. */
    memset(&elevator_level, 0, sizeof(elevator_level));
    memset(elevator_objects, 0, sizeof(elevator_objects));
    strcpy(elevator_objects[0].name, "start");
    elevator_objects[0].rect[0] = -1.0f; elevator_objects[0].rect[1] = 20.0f;
    elevator_objects[0].rect[2] = 1.0f;  elevator_objects[0].rect[3] = 16.0f;
    strcpy(elevator_objects[1].name, "elevator2");
    elevator_objects[1].rect[0] = -2.0f; elevator_objects[1].rect[1] = 10.0f;
    elevator_objects[1].rect[2] = 2.0f;  elevator_objects[1].rect[3] = 6.0f;
    strcpy(elevator_objects[1].extra, "0m");
    elevator_level.objects = elevator_objects;
    elevator_level.object_count = 2;
    assert(sc_game_init(&elevator_game, &elevator_level) == 0);
    for (i = 0; i < 120; i++)
        sc_game_update(&elevator_game, &elevator_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(elevator_game.on_ground && elevator_game.support_object == 1);
    assert(fabsf(elevator_game.y - 7.7f) < 0.01f); /* floor slab top, not roof 10.0 */
    sc_game_free(&elevator_game);

    /* Touching a "2s" elevator floor starts it and carries the hero. */
    elevator_objects[0].rect[3] = 7.7f;
    strcpy(elevator_objects[1].extra, "2s");
    elevator_objects[1].end_pos[0] = 10.0f;
    elevator_objects[1].end_pos[1] = 18.0f;
    assert(sc_game_init(&elevator_game, &elevator_level) == 0);
    assert(elevator_game.platforms[1].moving && !elevator_game.platforms[1].active);
    sc_game_update(&elevator_game, &elevator_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(elevator_game.on_ground && elevator_game.support_object == 1);
    assert(elevator_game.platforms[1].active);
    for (i = 0; i < 60; i++)
        sc_game_update(&elevator_game, &elevator_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(elevator_game.platforms[1].offset_x > 3.0f);
    assert(elevator_game.platforms[1].offset_y > 3.0f);
    assert(fabsf(elevator_game.x - elevator_game.platforms[1].offset_x) < 0.05f);
    assert(fabsf(elevator_game.y - (7.7f + elevator_game.platforms[1].offset_y)) < 0.05f);
    sc_game_free(&elevator_game);

    memset(&triangle_level, 0, sizeof(triangle_level));
    memset(triangle_objects, 0, sizeof(triangle_objects));
    strcpy(triangle_objects[0].name, "start");
    triangle_objects[0].rect[0] = 2.0f; triangle_objects[0].rect[1] = 7.5f;
    triangle_objects[0].rect[2] = 4.0f; triangle_objects[0].rect[3] = 5.5f;
    strcpy(triangle_objects[1].name, "triangle");
    triangle_objects[1].rect[0] = 0.0f; triangle_objects[1].rect[1] = 10.0f;
    triangle_objects[1].rect[2] = 8.0f; triangle_objects[1].rect[3] = 2.0f;
    triangle_objects[1].end_pos[0] = 8.0f; triangle_objects[1].end_pos[1] = 10.0f;
    triangle_level.objects = triangle_objects;
    triangle_level.object_count = 2;
    assert(sc_game_init(&triangle_game, &triangle_level) == 0);
    for (i = 0; i < 30; i++)
        sc_game_update(&triangle_game, &triangle_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(triangle_game.on_ground && triangle_game.y == 5.0f);
    for (i = 0; i < 5; i++)
        sc_game_update(&triangle_game, &triangle_level, 1.0f / 60.0f, 0, 1, 0, 0);
    assert(triangle_game.on_ground && triangle_game.y > 5.0f);
    sc_game_free(&triangle_game);

    memset(&moving_level, 0, sizeof(moving_level));
    memset(moving_objects, 0, sizeof(moving_objects));
    strcpy(moving_objects[0].name, "start");
    moving_objects[0].rect[0] = 2.0f; moving_objects[0].rect[1] = 12.0f;
    moving_objects[0].rect[2] = 4.0f; moving_objects[0].rect[3] = 8.0f;
    strcpy(moving_objects[1].name, "dynplatform1");
    moving_objects[1].rect[0] = 0.0f; moving_objects[1].rect[1] = 10.0f;
    moving_objects[1].rect[2] = 8.0f; moving_objects[1].rect[3] = 8.0f;
    moving_objects[1].end_pos[0] = 20.0f; moving_objects[1].end_pos[1] = 9.0f;
    strcpy(moving_objects[1].extra, "1s");
    moving_level.objects = moving_objects;
    moving_level.object_count = 2;
    assert(sc_game_init(&moving_game, &moving_level) == 0);
    for (i = 0; i < 60; i++)
        sc_game_update(&moving_game, &moving_level, 1.0f / 60.0f, 0, 0, 0, 0);
    sc_game_get_object_rect(&moving_game, &moving_level, 1, moving_rect);
    assert(moving_game.on_ground && moving_rect[0] > 2.8f);
    assert(moving_game.x > 5.5f); /* the player rides the platform */
    for (i = 0; i < 300; i++)
        sc_game_update(&moving_game, &moving_level, 1.0f / 60.0f, 0, 0, 0, 0);
    sc_game_get_object_rect(&moving_game, &moving_level, 1, moving_rect);
    assert(moving_rect[0] > 13.0f && moving_rect[0] < 15.0f); /* endpoint and return */
    sc_game_reset(&moving_game);
    sc_game_get_object_rect(&moving_game, &moving_level, 1, moving_rect);
    assert(moving_rect[0] == 0.0f);
    sc_game_free(&moving_game);

    strcpy(moving_objects[1].extra, "0m");
    assert(sc_game_init(&moving_game, &moving_level) == 0);
    for (i = 0; i < 60; i++)
        sc_game_update(&moving_game, &moving_level, 1.0f / 60.0f, 0, 0, 0, 0);
    sc_game_get_object_rect(&moving_game, &moving_level, 1, moving_rect);
    assert(moving_rect[0] == 0.0f);
    sc_game_free(&moving_game);

    strcpy(moving_objects[1].name, "coin1");
    moving_level.object_count = 1;
    assert(sc_game_init(&moving_game, &moving_level) == 0);
    moving_level.object_count = 2;
    sc_game_update(&moving_game, &moving_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(moving_game.coins == 0);
    sc_game_free(&moving_game);

    memset(&hazard_level, 0, sizeof(hazard_level));
    memset(hazard_objects, 0, sizeof(hazard_objects));
    strcpy(hazard_objects[0].name, "start");
    hazard_objects[0].rect[0] = 2.0f; hazard_objects[0].rect[1] = 12.0f;
    hazard_objects[0].rect[2] = 4.0f; hazard_objects[0].rect[3] = 8.0f;
    strcpy(hazard_objects[1].name, "deadzone");
    hazard_objects[1].rect[0] = 0.0f; hazard_objects[1].rect[1] = 12.0f;
    hazard_objects[1].rect[2] = 8.0f; hazard_objects[1].rect[3] = 4.0f;
    hazard_level.objects = hazard_objects;
    hazard_level.object_count = 2;
    assert(sc_game_init(&hazard_game, &hazard_level) == 0);
    sc_game_update(&hazard_game, &hazard_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(hazard_game.death_timer > 1.9f);
    assert(hazard_game.life_event & SC_LIFE_EVENT_DEATH);
    for (i = 0; i < 130 && hazard_game.death_timer > 0.0f; i++)
        sc_game_update(&hazard_game, &hazard_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(hazard_game.x == hazard_game.spawn_x && hazard_game.y == hazard_game.spawn_y);
    sc_game_free(&hazard_game);

    memset(&checkpoint_level, 0, sizeof(checkpoint_level));
    memset(checkpoint_objects, 0, sizeof(checkpoint_objects));
    strcpy(checkpoint_objects[0].name, "start");
    checkpoint_objects[0].rect[0] = 2.0f; checkpoint_objects[0].rect[1] = 12.0f;
    checkpoint_objects[0].rect[2] = 4.0f; checkpoint_objects[0].rect[3] = 8.0f;
    strcpy(checkpoint_objects[1].name, "checkpoint");
    checkpoint_objects[1].rect[0] = 8.0f; checkpoint_objects[1].rect[1] = 12.0f;
    checkpoint_objects[1].rect[2] = 12.0f; checkpoint_objects[1].rect[3] = 8.0f;
    checkpoint_level.objects = checkpoint_objects;
    checkpoint_level.object_count = 2;
    assert(sc_game_init(&checkpoint_game, &checkpoint_level) == 0);
    checkpoint_game.x = 10.0f;
    checkpoint_game.y = 8.0f;
    sc_game_update(&checkpoint_game, &checkpoint_level, 1.0f / 60.0f, 0, 0, 0, 0);
    /* CLevelObj Physics (myid 9/10): safeposition = left edge of the
     * checkpoint rect at its bottom. */
    assert(checkpoint_game.spawn_x == 8.0f && checkpoint_game.spawn_y == 8.0f);
    /* Death (falling out of the world) respawns at the checkpoint and keeps
     * the collected state - SuperCowGame.RestartAfterLoseLife. */
    checkpoint_game.coins = 5;
    checkpoint_game.x = 100.0f;
    checkpoint_game.y = -200.0f;
    sc_game_update(&checkpoint_game, &checkpoint_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(checkpoint_game.death_timer > 1.9f);
    assert(checkpoint_game.life_event & SC_LIFE_EVENT_DEATH);
    for (i = 0; i < 130 && checkpoint_game.death_timer > 0.0f; i++)
        sc_game_update(&checkpoint_game, &checkpoint_level, 1.0f / 60.0f, 0, 0, 0, 0);
    assert(checkpoint_game.x == 8.0f && checkpoint_game.y == 8.0f);
    assert(checkpoint_game.coins == 5 && checkpoint_game.deaths == 1);
    /* A full restart (InitGame semantics) returns to the level start. */
    sc_game_reset(&checkpoint_game);
    assert(checkpoint_game.x == 3.0f && checkpoint_game.y == 8.0f);
    assert(checkpoint_game.coins == 0 && checkpoint_game.deaths == 0);
    assert(checkpoint_game.death_timer == 0.0f && checkpoint_game.life_event == 0);
    sc_game_free(&checkpoint_game);

    memset(&wall_level, 0, sizeof(wall_level));
    memset(wall_objects, 0, sizeof(wall_objects));
    strcpy(wall_objects[0].name, "start");
    wall_objects[0].rect[0] = 1.0f; wall_objects[0].rect[1] = 8.0f;
    wall_objects[0].rect[2] = 3.0f; wall_objects[0].rect[3] = 4.0f;
    strcpy(wall_objects[1].name, "rigid");
    wall_objects[1].rect[0] = 4.0f; wall_objects[1].rect[1] = 12.0f;
    wall_objects[1].rect[2] = 8.0f; wall_objects[1].rect[3] = 4.0f;
    wall_level.objects = wall_objects;
    wall_level.object_count = 2;
    for (i = 126; i <= 132; i++) wall_level.ground[1][33][i] = 3;
    assert(sc_game_init(&wall_game, &wall_level) == 0);
    for (i = 0; i < 60; i++)
        sc_game_update(&wall_game, &wall_level, 1.0f / 60.0f, 0, 1, 0, 0);
    assert(wall_game.on_ground && wall_game.x < 3.1f);
    sc_game_free(&wall_game);

    puts("PASS: solids/slope/moving-platform collision, trampoline, checkpoint, deadzone, wall, jump, coins, exit, reset");
    return 0;
}
