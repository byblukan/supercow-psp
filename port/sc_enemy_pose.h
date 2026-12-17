#ifndef SC_ENEMY_POSE_H
#define SC_ENEMY_POSE_H

#include "sc_game.h"
#include "sc_character.h"
#include <string.h>

/* Loops use the monster's own clock. One-shot clips use the fraction of
 * the corresponding action, so the last pose coincides with landing. */
typedef struct {
    SCAnimationSlot slot;
    float time;
} SCEnemyPose;

static inline SCEnemyPose sc_enemy_pose(const SCGameEnemy *e)
{
    const char *name = e->name;
    if (!strcmp(name, "mole")) {
        float age = e->surface_time;
        if (age < SC_MOLE_RISE)
            return (SCEnemyPose){SC_ANIM_WALK, age};
        if (e->behavior_timer < SC_MOLE_DIVE)
            return (SCEnemyPose){SC_ANIM_FALL, 1 - e->behavior_timer / SC_MOLE_DIVE};
        if (e->behavior_timer < SC_MOLE_DIVE + 0.75f)
            return (SCEnemyPose){SC_ANIM_JUMP, 1 - (e->behavior_timer - SC_MOLE_DIVE) / 0.75f};
        return (SCEnemyPose){SC_ANIM_STAND, age - SC_MOLE_RISE};
    }
    if (!strcmp(name, "prof")) {
        if (e->behavior_state == 2) {
            float f = 1.0f - e->behavior_timer / 2.0f;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            return (SCEnemyPose){SC_ANIM_JUMP, f};
        }
        return (SCEnemyPose){SC_ANIM_STAND, e->anim_time};
    }
    if (!strcmp(name, "goat")) {
        if (e->behavior_state == 2 || e->behavior_state == 3) {
            float duration = e->behavior_state == 3 ? 1.025f : 0.82f;
            float f = 1.0f - e->behavior_timer / duration;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            /* state 2 melee -> SC_ANIM_FALL slot (goat_attack clip),
               state 3 throw -> SC_ANIM_JUMP slot (goat_throw clip). */
            return (SCEnemyPose){e->behavior_state == 3 ?
                                 SC_ANIM_JUMP : SC_ANIM_FALL, f};
        }
        if (e->behavior_state == 1)
            return (SCEnemyPose){SC_ANIM_WALK, e->anim_time};
        return (SCEnemyPose){SC_ANIM_STAND, e->anim_time};
    }
    if (e->attack_timer > 0) {
        float duration = 0.6f;
        return (SCEnemyPose){SC_ANIM_JUMP, 1 - e->attack_timer / duration};
    }
    if (e->behavior_state == 1) {
        if (!strcmp(name, "frog"))
            return (SCEnemyPose){SC_ANIM_JUMP, (15.f - e->vy) / 30.f};
        if (!strcmp(name, "bird")) {
            float f = 1.0f - e->behavior_timer / 5.0f;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            return (SCEnemyPose){SC_ANIM_JUMP, f};
        }
        if (!strcmp(name, "boss_pig")) {
            float f = 1.0f - e->behavior_timer / 1.2f;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            return (SCEnemyPose){SC_ANIM_JUMP, f};
        }
    }
    if ((!strcmp(name, "snail") && e->direction < 0) ||
        (!strcmp(name, "dog") && e->max_x <= e->min_x))
        return (SCEnemyPose){SC_ANIM_WALK, e->anim_time};
    return (SCEnemyPose){SC_ANIM_STAND, e->anim_time};
}
#endif
