#ifndef SC_CHARACTER_H_INCLUDED
#define SC_CHARACTER_H_INCLUDED

typedef struct {
    float x, y, z;
    float u, v;
} SCCharVertex;

typedef enum {
    SC_ANIM_STAND,
    SC_ANIM_WALK,
    SC_ANIM_JUMP,
    SC_ANIM_FALL,
    SC_ANIM_COUNT
} SCAnimationSlot;

typedef struct {
    int num_vertices;
    int num_bones;
    int num_faces;
    SCCharVertex *corners; /* expanded triangle list, three vertices per face */
    float min_x, max_x, min_y, max_y;
    float animation_time_ms;
    int animation_state;
    float pose_center_x;    /* centering of the last posed mesh (corners space) */
    float pose_min_y;
    void *runtime_data;
} SCCharacter;

int sc_character_load_skeleton(SCCharacter *character, const char *path);
int sc_character_load_animation(SCCharacter *character, const char *path, SCAnimationSlot slot);
/* Advance by dt without painter sorting when the GE depth test is enabled. */
void sc_character_update_depth_pose(SCCharacter *character, SCAnimationSlot slot, float dt);
void sc_character_update_animation(SCCharacter *character, SCAnimationSlot slot, float dt);
/* Shared depth-tested meshes: seconds for loops, 0..1 for jump/fall. */
void sc_character_sample_pose(SCCharacter *character, SCAnimationSlot slot, float time);
/* World position of a bone after the last update_animation call, in
   the same centered space as character->corners (x centered on the
   pose, y grounded at the pose minimum).  Returns 0 on success. */
int sc_character_bone_position(const SCCharacter *character, int bone, float out[3]);
void sc_character_free(SCCharacter *character);
const char *sc_character_error(void);

#endif
