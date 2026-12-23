#include "sc_enemy_pose.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static const struct {
    const char *name, *model, *clips[SC_ENEMY_ANIM_COUNT];
} models[] = {
#define SC_MODEL(id, file, base, loop, action, fall) \
    { #id, #file, {#base, #loop, #action, #fall} },
#include "sc_enemy_models.def"
#undef SC_MODEL
};

int main(int argc, char **argv)
{
    char path[512];
    int tested = 0;
    assert(argc == 2);
    SCGameEnemy bird = {.name="bird", .behavior_state=1, .behavior_timer=3};
    SCEnemyPose chase = sc_enemy_pose(&bird);
    assert(chase.slot == SC_ANIM_WALK && chase.time == 2.0f);
    for (unsigned i = 0; i < sizeof(models)/sizeof(models[0]); ++i) {
        SCCharacter c = {0};
        assert(sc_game_is_enemy_name(models[i].name));
        snprintf(path, sizeof(path), "%s/%s.skl", argv[1], models[i].model);
        assert(sc_character_load_skeleton(&c, path) == 0);
        size_t bytes = c.num_faces * 3 * sizeof(*c.corners);
        SCCharVertex *first = malloc(bytes);
        assert(first);
        for (int j = 0; j < SC_ENEMY_ANIM_COUNT; ++j) {
            if (!strcmp(models[i].clips[j], "none")) continue;
            snprintf(path, sizeof(path), "%s/%s.anm", argv[1], models[i].clips[j]);
            assert(sc_character_load_animation(&c, path, j) == 0);
            sc_character_sample_pose(&c, j, 0);
            memcpy(first, c.corners, bytes);
            sc_character_sample_pose(&c, j, 0.37f);
            assert(c.animation_state == j);
            assert(memcmp(first, c.corners, bytes) != 0);
            for (int k = 0; k < c.num_faces * 3; ++k)
                assert(isfinite(c.corners[k].x + c.corners[k].y + c.corners[k].z));
            /* Reusing the skeleton for another instance must not advance its clock. */
            sc_character_sample_pose(&c, j, 0);
            assert(memcmp(first, c.corners, bytes) == 0);
            ++tested;
        }
        free(first);
        sc_character_free(&c);
    }
    printf("PASS: %d enemy clips including shared models\n", tested);
    return 0;
}
