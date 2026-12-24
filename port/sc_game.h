#ifndef SC_GAME_H_INCLUDED
#define SC_GAME_H_INCLUDED

#include "sc_level.h"
#include "sc_audio.h"

#define SC_TREE_FRUITS 15
int sc_tree_fruit_index(const char *name);
void sc_tree_fruit_position(const SCLevelObject *tree, int slot, float *x, float *y);

#define SC_INITIAL_LIVES 3
#define SC_PLAYER_HALF_WIDTH 1.0f
/* One-shot UI events after a death animation (SuperCowGame b_maindeath /
   RestartAfterLoseLife): DEATH starts the "loselife" caption, RESPAWN adds
   "onemorelife"/"lastlife", GAMEOVER switches to the Game Over screen. */
#define SC_LIFE_EVENT_DEATH    0x01u
#define SC_LIFE_EVENT_RESPAWN  0x02u
#define SC_LIFE_EVENT_GAMEOVER 0x04u
#define SC_PLAYER_HEIGHT     4.5f
#define SC_PLAYER_MAX_HEALTH 100

typedef enum {
    SC_ENEMY_GROUND = 0,
    SC_ENEMY_FLYING,
    SC_ENEMY_VERTICAL,
    SC_ENEMY_BOSS,
    SC_ENEMY_STATIC     /* flycatcher: rooted in place, snaps at passers-by */
} SCEnemyKind;

/* The mole clears the ground, crests and lands, then dives back in. */
#define SC_MOLE_EXPOSED 2.2f
#define SC_MOLE_RISE    0.55f
#define SC_MOLE_DIVE    0.45f
#define SC_MOLE_HIDDEN  1.7f

/* Runtime state of one patrolling monster spawned from a level object. */
typedef struct {
    char  name[32];
    int   kind;
    int   hp, max_hp;
    float size_scale;           /* CMonster.Setup, level parameter 1..3 */
    float anim_time;
    float spawn_x, spawn_y;     /* where the beast starts, restored on reset */
    float x, y;                 /* x center, y at the feet */
    float min_x, max_x;         /* patrol bounds, taken from the ground it stands on */
    float direction;            /* -1 left, +1 right */
    float speed;                /* world units per second */
    float width, height;        /* contact box */
    float hurt_timer;           /* seconds left until it may act again */
    float invuln_timer;         /* boss only: seconds of stomp immunity after a hit */
    int   spiky;                /* hedgehog: cannot be stomped without hypershoes */
    int   damage;               /* hit points taken from the hero on contact */
    int   alive;
    int   object_index;         /* index of the level object that spawned it */
    /* --- BUILD 56 per-type behaviours (CPers* in the original) --- */
    float vx, vy;               /* frog hops / bird dives */
    float behavior_timer;       /* generic state timer (stand/hop/cooldown) */
    float attack_timer;         /* boss throw/charge stand pause */
    int   behavior_state;       /* 0 patrol, 1 attack/hop/dive, 2 return */
    int   generation;           /* boss_pig: 0 = mother, 1 = after the split */
    float surface_time;         /* seconds since the mole started emerging */
    int   underground;          /* mole hidden below ground: no contact */
    /* CPersSpider: the web anchor is the higher of the rect centre and
       endpos; the spider swings on a thread of spider_radius. */
    float spider_ax, spider_ay;
    float spider_radius, spider_amp, spider_phi0;
    float flytime;              /* 33 ms engine ticks (physics_speed) */
    /* CPersBird/Wasp/Bat/Bird2: patrol box from level startpos..endpos. */
    float fly_sx, fly_sy, fly_ex, fly_ey;
    float fly_tx, fly_ty;       /* wasp random walk target */
    float fly_dist;             /* wasp initial distance to target */
    unsigned int fly_seed;      /* deterministic wasp target RNG */
    /* Index into the fixed enemy type table (renderer lookup cache). */
    int type_id;
    /* Boss state machines (CPersPig / CPersGoat / CPersProf). */
    float target_x, target_y;   /* CPersProf flight target */
    float move_x, move_y;       /* CPersProf smoothed velocity (units/s) */
    float throw_timer;          /* CPersGoat throw charge timer (s) */
    int   engaged;              /* hero entered the boss encounter trigger */
} SCGameEnemy;

/* Thrown boss projectiles (goat/prof) and falling fruit-tree bonuses. */
#define SC_PROJECTILE_STONE 3
#define SC_PROJECTILE_CABBAGE 0
#define SC_PROJECTILE_RETORT  4
#define SC_PROJECTILE_FRUIT   1
#define SC_PROJECTILE_COIN    2   /* bonus-level rain coins (+20) */
#define SC_PROJECTILE_EGG     5   /* CPersBird2 egg bullet (Weapons type 2) */
#define SC_BURSTS 8
typedef struct { float x, y, start; unsigned color; } SCBurst;

/* Garbage crush effect (CLevelObj.Touch/DrawGarbage): dust bursts,
   flower petals and the "+50" score popup.  Rendering consumes these
   records; the simulation owns their timers so reset clears them. */
#define SC_MAX_GARBAGE_FX 64
typedef struct {
    float x, y, vx, vy;
    float age, life;
    float size0, size1;        /* start/end world size */
    float rot, drot;           /* radians, radians/s */
    float gravity;             /* units/s^2 on vy */
    float alpha0, alpha1;
    unsigned int rgb;
    unsigned char frame;       /* sheet 0: 0 dust, 1..3 petals; sheet 1: cloud tile */
    unsigned char sheet;       /* 0 garbage.4444, 1 effects.4444 */
    int active;
} SCGarbageFx;
#define SC_SCORE_POPUPS 8
typedef struct {
    float x, y, vx, vy;
    float age, life;
    int amount;
    int active;
} SCScorePopup;
#define SC_MAX_PROJECTILES    32
/* Compact world-space bounds parallel to SCGame.interactive_ids so the
   per-frame collection pass can reject distant objects without touching
   their 228-byte SCLevelObject slots. */
typedef struct {
    float x0, x1, y0, y1;
    unsigned char always;
} SCInteractiveInfo;
typedef struct {
    int   active;
    int   kind;
    int   fruit_index; /* apple, plum, pear */
    float x, y, vx, vy;
    float life;
    float ground_y; /* fixed landing surface for vertical bonus drops */
    int resting;
} SCProjectile;

typedef struct {
    int layer, step;
    int cloud_index;           /* cloud1 object that owns this discharge */
    float left, right;         /* intersection span of cloud and linked target */
    float top, top_x;          /* CPers/compositing lightning start (cloud side) */
    float bottom, x;           /* hit point at the linked target's centre */
    float time;
} SCLightning;

/* Runtime ping-pong state for a moving level object. */
typedef struct {
    /* A bridge never uses the moving platform's ping-pong state. */
    union {
        struct { float phase, direction, speed; };
        struct { float bridge_last, bridge_start, bridge_load; };
    };
    float offset_x, offset_y;
    float delta_x, delta_y;
    int moving;
    int active;
    int start_active;
    int activate_on_touch;
    /* --- gameplay-audit additions, per level object --- */
    int used;             /* garbage stomped / checkpoint triggered / secret found */
    int hidden;           /* secret objects stay invisible (see sc_game_init) */
    int cloud_tick;       /* CCloudObj.iauxvar 0..4: pass-through puff cadence */
    float obj_time;       /* garbage bloom age (0..1 s), guillotine/checkpoint timer */
    float strike_time;    /* guillotine: > 0 while the blade sweeps down */
    float tramp_time;     /* CLevelObj.DrawTrampo: pressed anim timer (300 ms) */
    int fruit_dropped;    /* first remaining slot in the canopy */
    int toilet_rewards;   /* score rewards already given by this toilet */
    /* CBonusObj: extraparam is a respawn delay in seconds (> 0). */
    float reanimate_time;
    float reanimate_timer;
    int reanimated;       /* respawned: repeat pickups give no score/counters */
} SCGamePlatform;

/* Level tasks (curleveltask in the .lev header). */
#define SC_TASK_NONE     0
#define SC_TASK_KEYS     1
#define SC_TASK_MONSTERS 2
#define SC_TASK_GEMS     3
#define SC_TASK_GARBAGE  4
#define SC_TASK_BOSS     5

typedef struct {
    float x, y;                 /* x center, y at the feet */
    float vx, vy;
    struct { float left, right, bottom, top; } bounds; /* walkable surfaces */
    float spawn_x, spawn_y;     /* respawn point: level start or last checkpoint */
    int facing;                 /* -1 left, +1 right */
    int on_ground;
    int jump_was_down;
    int tip_object;
    float tip_time, checkpoint_time, secret_time;
    int won;
    int game_over;               /* last life lost (screen integration) */
    int coins;
    int coin_total;
    unsigned char *collected;
    SCGamePlatform *platforms;
    SCLightning *bolts;
    int bolt_count;
    /* Per-object role bitflags computed once in sc_game_init from the
     * object name (ROLE_* bits in sc_game.c); NULL only if init was
     * bypassed, in which case update paths fall back to name checks. */
    unsigned char *obj_role;
    /* Compact list of objects with projectile-collision rects (platforms,
       bridges, garbage...), built once in sc_game_init; avoids scanning
       every level object for each live egg/cabbage bullet on the PSP. */
    short *solid_ids;
    unsigned char *solid_flags;
    int solid_count;
    /* Uniform 4-unit column buckets over world x [-512,512): each entry
       is an index into solid_ids, so a bullet checks ~4 obstacles instead
       of all ~400. proj_offsets has 257 entries. */
    int *proj_offsets;
    int *proj_ids;
    /* Compact per-role index lists built once in sc_game_init.  The
       per-frame update loops used to scan all ~3000 level objects (and
       the 84-byte-per-entry platform array) several times a frame, which
       streamed hundreds of KB through the PSP's 16 KB D-cache.  NULL
       means init was bypassed: callers fall back to the full scan. */
    short *rigid_ids;
    int rigid_count;
    short *platform_ids;         /* ROLE_PLATFORM, rotated platforms excluded */
    int platform_count;
    short *triangle_ids;
    int triangle_count;
    short *interactive_ids;
    SCInteractiveInfo *interactive_info;
    int interactive_count;
    short *cloudtree_ids;        /* ROLE_CLOUD | ROLE_FRUIT */
    int cloudtree_count;
    short *fruit_ids;
    int fruit_count;
    short *guillotine_ids;
    int guillotine_count;
    short *liana_ids;
    int liana_count;
    short *bonus_ids;            /* bonus objects with reanimation_time > 0 */
    int bonus_count;
    short *moving_ids;           /* dynamic platforms that actually move */
    int moving_count;
    short *tramp_ids;            /* trampolines (for tramp_time countdown) */
    int tramp_count;
    short *garbage_ids;          /* trash objects (task 4 / crush effects) */
    int garbage_count;
    SCGameEnemy *enemies;
    int support_object;          /* index of the solid currently carrying the player, or -1 */
    int object_count;
    int enemy_count;
    int health;                  /* player hit points, SC_PLAYER_MAX_HEALTH when fresh */
    float hurt_timer;            /* seconds of invulnerability left after a hit */
    int death_fall;
    float death_dx, death_dy;   /* visual offset, camera stays at impact */
    float death_timer;           /* >0: 2 s BT_DEATH/BT_DEATHFALL before respawn */
    unsigned char life_event;    /* SC_LIFE_EVENT_* raised by this update */
    int kills;                   /* monsters stomped since the last reset */
    int score;
    int lives;
    int keys;
    float megajump_timer;
    float shield_timer;
    float monster_voice_delay;
    int next_voice_enemy;
    unsigned long long sound_events; /* one bit per distinct effect this frame */
    unsigned char jump_sound, hurt_sound;
    float spark_time;            /* CMainHero.sparkstime: 2 s sparks after a lightning hit */
    int exit_sound_played;
    float portal_age;
    int ground_grid_collision;   /* 1 = synthetic levels: the tile grid is the floor */
    /* --- gameplay-audit additions (BUILD 53+) --- */
    float start_x, start_y;      /* level start position, restored by sc_game_reset */
    int level_task;              /* curleveltask, see SC_TASK_* */
    int exit_open;               /* task finished: the exit is switched on */
    int reached_exit;            /* hero stood inside the exit trigger at least once */
    int gems, gem_total;         /* gold/gem/treasure objects (task 3) */
    int keys_total;
    int garbage, garbage_total;  /* stomped trash objects (task 4) */
    int monster_total;           /* monsters placed in the level (task 2) */
    int secrets, secret_total;
    int deaths;                  /* lives lost since the level started */
    float hypershoes_timer;      /* horseshoe power-up: double stomp power */
    /* --- BUILD 56 additions --- */
    SCProjectile projectiles[SC_MAX_PROJECTILES];
    int enemy_spawn_count;       /* enemies at spawn (pig split may add) */
    int input_idle;              /* no left/right held this frame (BT_STAND) */
    int bonus_level;             /* cut bonus scene (no start, no ground) */
    float bonus_timer;           /* coin-rain timer for bonus levels */
    int took_damage;             /* any successful punish this run (trophy) */
    int combo;                   /* successful stomps since landing */
    int max_combo;
    int jump_pickups;
    int landed_combo, praise_level;
    float praise_time;
    int has_boss;                /* level spawned at least one boss */
    SCBurst bursts[SC_BURSTS];
    unsigned next_burst;
    SCGarbageFx garbage_fx[SC_MAX_GARBAGE_FX];
    unsigned char next_garbage_fx;
    SCScorePopup score_popups[SC_SCORE_POPUPS];
    unsigned char next_score_popup;
    unsigned int garbage_seed;
    float swing_time, grip_distance, regrab_delay;
    int on_liana;                /* hero hanging on a liana */
    int liana_index;             /* object index of the current liana */
    float fall_speed_before_land;/* vy just before touchdown (fruit trees) */
} SCGame;

/* bridge0 is 64 px and bridge1 is 32 px at 32 px per world unit. */
#define SC_BRIDGE_CAP 2.0f
#define SC_BRIDGE_DECK 1.2f
typedef struct { float span, curvature; } SCBridge;
SCBridge sc_bridge_profile(const SCGamePlatform *p, float width, float now);
static inline float sc_bridge_drop(SCBridge b, float x)
{
    return x > 0 && x < b.span ? b.curvature * x * (b.span - x) : 0.0f;
}

typedef struct {
    float x, y, length, angle;
} SCLiana;

SCLiana sc_liana_pose(const SCLevelObject *obj, float time);
float sc_blade_extension(const SCGamePlatform *state);

int  sc_game_init(SCGame *game, const SCLevel *level);
void sc_game_free(SCGame *game);
void sc_game_reset(SCGame *game);
void sc_game_update(SCGame *game, const SCLevel *level, float dt,
                    int left, int right, int jump_down, int restart);
/* Full input version (liana climbing needs up/down). sc_game_update is
   this with up = down = 0, kept for existing callers and tests. */
void sc_game_update_ex(SCGame *game, const SCLevel *level, float dt,
                       int left, int right, int up, int down,
                       int jump_down, int restart);
int sc_game_projectile_count(const SCGame *game);
const SCProjectile *sc_game_projectile(const SCGame *game, int index);
int  sc_game_object_collected(const SCGame *game, int object_index);
void sc_game_get_object_rect(const SCGame *game, const SCLevel *level,
                             int object_index, float out_rect[4]);

/* Garbage helpers shared with tests/renderer. */
int sc_game_garbage_subtype(const char *name); /* -1 none, 0 barrel, 1 bag, 2 box */
/* Deterministic per-object values matching CLevelObj.DrawGarbage's
   frandom1/frandom2 so simulation and renderer agree without storing them. */
static inline float sc_garbage_rand(int index, unsigned int salt)
{
    unsigned int x = (unsigned int)index * 747796405u +
                     salt * 2891336453u + 0x9e3779b9u;
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    x ^= x >> 16;
    return (float)(x & 0xffffu) / 65535.0f;
}

/* Monster helpers shared with the renderer. */
int sc_game_is_enemy_name(const char *name);
int sc_game_enemy_count(const SCGame *game);
const SCGameEnemy *sc_game_enemy(const SCGame *game, int index);
int sc_game_enemy_type_count(void);
const char *sc_game_enemy_type_name(int type_id);

/* Level task helpers shared with tests and the HUD. */
int  sc_game_task_done(const SCGame *game);
const char *sc_game_task_text(int task);

#endif
