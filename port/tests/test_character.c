#include "../sc_character.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static void assert_pose_is_anchored(const SCCharacter *character)
{
    float min_x = 1e30f, max_x = -1e30f, min_y = 1e30f;
    int i;
    for (i = 0; i < character->num_faces * 3; i++) {
        if (character->corners[i].x < min_x) min_x = character->corners[i].x;
        if (character->corners[i].x > max_x) max_x = character->corners[i].x;
        if (character->corners[i].y < min_y) min_y = character->corners[i].y;
    }
    assert(fabsf((min_x + max_x) * 0.5f) < 0.001f);
    assert(fabsf(min_y) < 0.001f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 2 ? argv[2] : "game-data/game/data/characters";
    const char *path = argc > 1 ? argv[1] : "../../game-data/game/data/characters/cow.skl";
    char stand_path[1024], beg_path[1024];
    SCCharacter cow = {0};
    float pose_min_x = 1e30f, pose_max_x = -1e30f;
    float pose_min_y = 1e30f, pose_max_y = -1e30f;
    int i;
    assert(sc_character_load_skeleton(&cow, path) == 0);
    assert(cow.num_vertices == 393);
    assert(cow.num_bones == 42);
    assert(cow.num_faces == 756);
    assert(cow.max_x > cow.min_x && cow.max_y > cow.min_y);
    snprintf(stand_path, sizeof(stand_path), "%s/cow_stand.anm", dir);
    snprintf(beg_path, sizeof(beg_path), "%s/cow_beg.anm", dir);
    assert(sc_character_load_animation(&cow, stand_path, 0) == 0);
    assert(sc_character_load_animation(&cow, beg_path, 1) == 0);
    sc_character_update_animation(&cow, 0, 0.016f);
    assert_pose_is_anchored(&cow);
    sc_character_update_animation(&cow, 1, 0.25f);
    assert_pose_is_anchored(&cow);
    for (i = 0; i < cow.num_faces * 3; i++) {
        if (cow.corners[i].x < pose_min_x) pose_min_x = cow.corners[i].x;
        if (cow.corners[i].x > pose_max_x) pose_max_x = cow.corners[i].x;
        if (cow.corners[i].y < pose_min_y) pose_min_y = cow.corners[i].y;
        if (cow.corners[i].y > pose_max_y) pose_max_y = cow.corners[i].y;
        assert(isfinite(cow.corners[i].x) && isfinite(cow.corners[i].y) && isfinite(cow.corners[i].z));
        assert(cow.corners[i].u >= 0.0f && cow.corners[i].u <= 1.0f);
        assert(cow.corners[i].v >= 0.0f && cow.corners[i].v <= 1.0f);
    }
    printf("PASS: %d skinned vertices, %d bones, %d triangles, bind %.3f x %.3f pose %.3f x %.3f\n",
           cow.num_vertices, cow.num_bones, cow.num_faces,
           cow.max_x - cow.min_x, cow.max_y - cow.min_y,
           pose_max_x - pose_min_x, pose_max_y - pose_min_y);
    const char *extra[] = {"jump_up", "jump_down", "liana", "lookdown", "shock", "death"};
    for (int j = SC_ANIM_JUMP; j < SC_ANIM_COUNT; ++j) {
        snprintf(beg_path, sizeof(beg_path), "%s/cow_%s.anm", dir, extra[j-SC_ANIM_JUMP]);
        assert(sc_character_load_animation(&cow, beg_path, j) == 0);
    }
    /* Feet should stay near the ground while the torso bobs. */
    for (int j = 0; j < 7; ++j) {
        sc_character_sample_pose(&cow, SC_ANIM_STAND, j * 0.1f);
        float floor = cow.corners[0].z;
        for (int k = 1; k < cow.num_faces*3; ++k)
            floor = fminf(floor, cow.corners[k].z);
        assert(fabsf(floor) < 0.1f);
    }
    sc_character_sample_pose(&cow, SC_ANIM_STAND, 0);
    sc_character_update_depth_pose(&cow, SC_ANIM_STAND, 0);
    float start = cow.pose_z;
    assert(fabsf(start - 1.41f) < 0.01f);
    sc_character_update_depth_pose(&cow, SC_ANIM_WALK, 0.1f);
    float middle = cow.pose_z;
    assert(middle > start && cow.animation_time_ms == 0);
    sc_character_update_depth_pose(&cow, SC_ANIM_JUMP, 0);
    assert(fabsf(middle - cow.pose_z) < 0.0001f);
    for (int j = SC_ANIM_JUMP; j < SC_ANIM_COUNT; ++j) {
        for (int k = 0; k < 30; ++k)
            sc_character_update_depth_pose(&cow, j, 1.0f/30);
        assert(cow.animation_state == j && isfinite(cow.pose_z));
    }
    sc_character_free(&cow);
    return 0;
}
