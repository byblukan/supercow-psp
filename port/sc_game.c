#include "sc_game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void burst(SCGame *g, float x, float y, unsigned rgb)
{
    g->bursts[g->next_burst++ % SC_BURSTS] = (SCBurst){x,y,g->swing_time,rgb};
}

#define GAME_GROUND_LAYER 1
#define TILE_SIZE         4.0f
#define WALK_SPEED        14.0f
#define WALK_ACCEL        55.0f
#define GROUND_FRICTION   48.0f
#define GRAVITY           36.0f
#define JUMP_SPEED        24.0f
#define PLAYER_DEATH_Y   (-120.0f)
#define PLAYER_DEATH_TIME 2.0f      /* CMainHero BT_DEATH/BT_DEATHFALL: 2000 ms */
#define PLAYER_RESTART_GRACE 3.0f   /* startharmlesstimer after RestartAfterLoseLife */

/*
 * Gameplay constants measured against the decompiled original
 * (ref-xbox-recomp: CMainHero, CMonster, CPers*, CBonusObj, CLevelObj,
 * SuperCowGame.PhysicGame).  Where the original works in engine ticks the
 * values below are the port-unit equivalents of its ratios.
 */

#define SC_PI 3.14159265f

/* Monster tuning, translated from ref-xbox-recomp (CPers*, CMonster, CMainHero). */
#define SNAIL_SPEED           4.0f   /* fspeed 0.12 in the original, scaled to port units */
#define ENEMY_STOMP_BOUNCE    24.0f  /* after a stomp the hero gets a full jump (BT_JUMP) */
#define ENEMY_ATTACK_DAMAGE   25     /* hero loses 25 of 100 HP per hit (bug: 50) */
#define ENEMY_HURT_TIME       1.0f   /* beast stun, original punishtimer 1000 ms */
#define PLAYER_HURT_TIME      3.0f   /* hero invulnerability: original punishtime 3000 ms */
#define PLAYER_START_HARMLESS 3.0f   /* startharmlesstimer after a respawn */

/* Power-up durations (CBonusObj): +20 s per pickup, capped at 40 s. */
#define POWERUP_TIME       20.0f
#define POWERUP_TIME_MAX   40.0f

/* Garbage bounce when stomped (original jump_value 8 / 12 with megajump). */
#define GARBAGE_BOUNCE       18.0f
#define GARBAGE_BOUNCE_MEGA  26.0f

/* Trampoline model (CMainHero.CheckForObstactle, objID 17): the bounce grows
 * with the length of the fall and is capped at 1.55x the normal jump;
 * trampo4 (objsubtype 3) is a spring with a fixed 1.65x / 2.0x bounce. */
#define TRAMPOLINE_MIN_BOUNCE   (JUMP_SPEED * 0.6f)
#define TRAMPOLINE_MAX_BOUNCE   (JUMP_SPEED * 1.55f)
#define SPRING_BOUNCE           (JUMP_SPEED * 1.65f)
#define SPRING_BOUNCE_MEGA      (JUMP_SPEED * 2.0f)
/* CLevelObj.DrawTrampo: pressed texture shown for 300 ms after a bounce. */
#define TRAMPOLINE_PRESS_TIME   0.3f

/* Guillotine (CGuillotineObj): strike lasts 0.7 s, period = extraparam sec. */
#define GUILLOTINE_STRIKE_TIME  0.7f
#define GUILLOTINE_DAMAGE       50

/* Toilet (CLevelObj objID 16 easter egg): +10 points per ~10 ticks, 20 times. */
#define TOILET_REWARD        10
#define TOILET_REWARD_MAX    20
#define TOILET_REWARD_TIME   (1.0f / 6.0f)

/*
 * Object classification, faithful to game-data/game/data/gameobjs.txt groups
 * and CLevelObj.CreateLevelObjFromGameObj in the decompiled original.
 */

static int is_coin(const char *name)
{
    /* [bonuses/] coin1..coin3 only - everything shiny is not a coin. */
    return strncmp(name, "coin", 4) == 0;
}

static int is_gem(const char *name)
{
    /* objID 31/32 in the original: gems, gold and all treasure count as
     * "gems" for the level task and the stats screen. */
    return strncmp(name, "gem", 3) == 0 || strcmp(name, "gold") == 0 ||
           strcmp(name, "sack") == 0 || strcmp(name, "pot") == 0 ||
           strcmp(name, "nugget") == 0 || strcmp(name, "bracelet") == 0 ||
           strncmp(name, "brooch", 6) == 0 || strcmp(name, "crown") == 0 ||
           strcmp(name, "goblet") == 0 || strncmp(name, "locket", 6) == 0 ||
           strcmp(name, "perl") == 0 || strncmp(name, "rings", 5) == 0 ||
           strcmp(name, "scepter") == 0;
}

int sc_game_garbage_subtype(const char *name)
{
    /* [garbage/] (objID 8): barrel01 = 0, bag = 1, box = 2.  The subtype
       selects the sound, particle colour and bloom flower. */
    if (!name) return -1;
    if (strcmp(name, "barrel01") == 0) return 0;
    if (strcmp(name, "bag") == 0) return 1;
    if (strcmp(name, "box") == 0) return 2;
    return -1;
}

static int is_garbage(const char *name)
{
    return sc_game_garbage_subtype(name) >= 0;
}

static int is_secret(const char *name)
{
    return strcmp(name, "secret") == 0;
}

static int is_fire_hazard(const char *name)
{
    /* myid 4 (fire) and objID 13 (rake): Punish(25). */
    return strcmp(name, "fire") == 0 || strcmp(name, "rake") == 0;
}

static int is_spike_hazard(const char *name)
{
    /* myid 5/6 (picket, picket2): Punish(110) - a sure death. */
    return strcmp(name, "picket") == 0 || strcmp(name, "picket2") == 0;
}

static int is_guillotine(const char *name)
{
    return strncmp(name, "guillotine", 10) == 0;
}

static int is_exit(const char *name)
{
    /* objID 10.  "toilet" is an easter egg, not an exit, and badexit1..3 are
     * painted scenery (urban group). */
    return strcmp(name, "exit") == 0;
}

static int is_reset_hazard(const char *name)
{
    /* myid 7 (deadzone) is the only kill trigger; "chasm" is painted
     * background on draw plane 3 and never collides in the original. */
    return strcmp(name, "deadzone") == 0;
}

static int is_checkpoint(const char *name)
{
    return strcmp(name, "checkpoint") == 0 || strcmp(name, "checkpoint2") == 0;
}

static int is_toilet(const char *name)
{
    return strcmp(name, "toilet") == 0;
}

static int is_cloud(const char *name)
{
    /* Xbox object 2 has two one-way platform variants. */
    return strcmp(name, "cloud1") == 0 || strcmp(name, "cloud2") == 0;
}

static int is_liana(const char *name)
{
    return strcmp(name, "liana") == 0;
}

int sc_tree_fruit_index(const char *name)
{
    if (!strcmp(name, "apple-tree")) return 0;
    if (!strcmp(name, "plum-tree")) return 1;
    if (!strcmp(name, "pear-tree")) return 2;
    return -1;
}

static int is_fruit_tree(const char *name)
{
    return sc_tree_fruit_index(name) >= 0;
}

/* Three groups of five, scattered across the crown. The position is the
   bottom centre used by both the hanging sprite and the falling bonus. */
void sc_tree_fruit_position(const SCLevelObject *tree, int slot, float *x, float *y)
{
    static const unsigned char positions[SC_TREE_FRUITS][2] = {
        {22,63},{73,71},{43,79},{59,49},{35,50},
        {52,68},{28,74},{81,59},{61,81},{49,42},
        {17,53},{68,42},{38,57},{51,74},{66,60}
    };
    const float *r = tree->rect;
    float u = positions[slot][0] * 0.01f;
    if (tree->inverted) u = 1 - u;
    *x = fminf(r[0],r[2]) + u * fabsf(r[2]-r[0]);
    *y = fminf(r[1],r[3]) + positions[slot][1] * 0.01f * fabsf(r[1]-r[3]);
}

static SCProjectile *spawn_projectile(SCGame *game, int kind, float x, float y,
                             float vx, float vy)
{
    int i;
    for (i = 0; i < SC_MAX_PROJECTILES; i++) {
        if (!game->projectiles[i].active) {
            SCProjectile *p = &game->projectiles[i];
            p->active = 1;
            p->resting = 0;
            p->kind = kind;
            p->x = x; p->y = y; p->vx = vx; p->vy = vy;
            p->life = 0.0f;
            if (kind == SC_PROJECTILE_FRUIT) game->sound_events |= SC_EVENT(FRUIT_DOWN);
            return p;
        }
    }
    return NULL;
}

static int is_dynamic_platform(const char *name)
{
    /* [platforms dynamic/]: only dynplatform1..4 and elevator1/2 move. */
    return strncmp(name, "dynplatform", 11) == 0 ||
           strncmp(name, "elevator", 8) == 0;
}

/* SuperCowGame.InitGame skips every object with draw_plane > 2: those
   are painted background layers with no gameplay state (no obstacle,
   monster, pickup, secret or checkpoint). */
static int object_in_play(const SCLevelObject *obj)
{
    return obj->draw_layer <= 2;
}

/* Xbox CGuillotineObj/CDynPlatformObj.Init keep only the decimal digits
   of extraparam before parsing it ("2.5s" -> 25, "3.0" -> 30). */
static float parse_seconds_digits(const char *extra, float fallback)
{
    char digits[32];
    int n = 0, i;
    if (!extra) return fallback;
    for (i = 0; extra[i] && n < (int)sizeof(digits) - 1; ++i)
        if (extra[i] >= '0' && extra[i] <= '9') digits[n++] = extra[i];
    if (n == 0) return fallback;
    digits[n] = '\0';
    return strtof(digits, NULL);
}

/* CDynPlatformObj.Init: exact special cases first, then digits-only. */
static float parse_dynamic_speed(const char *extra)
{
    if (!extra || !extra[0]) return 1.0f;
    if (!strcmp(extra, "0.2m")) return 0.2f;
    if (!strcmp(extra, "0.5")) return 0.5f;
    if (!strcmp(extra, "0.3m")) return 0.3f;
    if (!strcmp(extra, "0.1m")) return 0.1f;
    if (!strcmp(extra, "1.5")) return 1.5f;
    if (!strcmp(extra, "2s")) return 2.0f;
    if (!strcmp(extra, "3s")) return 3.0f;
    if (!strcmp(extra, "4s")) return 4.0f;
    if (!strcmp(extra, "6s")) return 6.0f;
    if (!strcmp(extra, "2.5s")) return 2.5f;
    if (!strcmp(extra, "2.5")) return 2.5f;
    return parse_seconds_digits(extra, 0.0f);
}

static int is_ice(const char *name)
{
    return strcmp(name, "ice1") == 0 || strcmp(name, "ice2") == 0;
}

/* SuperCowGame.InitGame case 0: static platform-group objects (platform*,
   ice1/ice2) with rotation != 0 create no obstacle in the original.  They
   are decorative tilted planks/ice near exits (e.g. the giant tilted ice1
   over the 10-5 portal). */
static int is_rotated_platform(const SCLevelObject *obj)
{
    return obj->rotation != 0.0f &&
           (strncmp(obj->name, "platform", 8) == 0 || is_ice(obj->name));
}

static int is_trampoline(const char *name)
{
    return strncmp(name, "trampo", 6) == 0;
}

/* trampo4 is objsubtype 3: a spring that always bounces. */
static int is_spring_trampoline(const char *name)
{
    return strcmp(name, "trampo4") == 0;
}

static int is_platform(const char *name)
{
    /* fence1/2 share the platform artwork group, but create no obstacle.
     * SEMITRANS objects include platforms, ice, semirigid
     * steps, bridges, trampolines, dynamic platforms.  RIGID objects (rigid
     * blocks, garbage and toilets) are full solids on top of that - they are
     * listed in both helpers, like the RIGID_OBF branch in CheckForObstactle
     * which both blocks and carries the hero. */
    return strncmp(name, "platform", 8) == 0 || strncmp(name, "trampo", 6) == 0 ||
           is_dynamic_platform(name) || is_ice(name) || is_cloud(name) ||
           strcmp(name, "rigid") == 0 ||
           strcmp(name, "semirigid") == 0 || strcmp(name, "bridge") == 0 ||
           is_garbage(name) || is_toilet(name);
}

static int is_rigid_block(const char *name)
{
    /* RIGID_OBF: full solid boxes - rigid terrain and garbage (until
     * stomped) block horizontal movement.  Bridges and toilets are SEMITRANS
     * in practice: the original puts only small seat slabs on a toilet, so
     * the port treats it as a walk-up surface and never as a wall. */
    return strcmp(name, "rigid") == 0 || is_garbage(name);
}

/* Per-object role cache, computed once in sc_game_init (obj_role).
 * The per-frame update used to re-run these strcmp/strncmp predicates
 * for every object in ~8 full scans (build75 HW profile: upd
 * 17-22 ms/frame on PSP-1000). Bits are exact equivalents of the name
 * predicates; obj_role_has falls back to the predicate if the cache
 * is absent (manually built SCGame without init). */
#define ROLE_RIGID       0x01u
#define ROLE_PLATFORM    0x02u
#define ROLE_TRIANGLE    0x04u
#define ROLE_LIANA       0x08u
#define ROLE_FRUIT       0x10u
#define ROLE_CLOUD       0x20u
#define ROLE_GUILLOTINE  0x40u
#define ROLE_INTERACTIVE 0x80u

static int is_triangle_name(const char *name)
{
    return strcmp(name, "triangle") == 0;
}

/* Exactly the kinds collect_and_check_exit dispatches on (in order):
 * secret, garbage, exit, reset/fire/spike hazards, guillotine,
 * checkpoint, toilet, then touch-collected coin/gem/aid/pack/life/
 * key/megajump/horseshoe/firmness. Anything else is inert there. */
static int is_interactive_name(const char *name)
{
    return !strcmp(name, "tablet") || is_secret(name) || is_garbage(name) || is_exit(name) ||
           is_reset_hazard(name) || is_fire_hazard(name) ||
           is_spike_hazard(name) || is_guillotine(name) ||
           is_checkpoint(name) || is_toilet(name) || is_coin(name) ||
           is_gem(name) || strcmp(name, "aid") == 0 ||
           strcmp(name, "pack") == 0 || strcmp(name, "life") == 0 ||
           strcmp(name, "key") == 0 || strcmp(name, "megajump") == 0 ||
           strcmp(name, "horseshoe") == 0 || strcmp(name, "firmness") == 0;
}

/* Objects created as CBonusObj (objID 28..33): their extraparam is the
   reanimation (respawn) delay in seconds, see CBonusObj.Init/Physics. */
static int is_bonus_object(const char *name)
{
    return is_coin(name) || is_gem(name) ||
           strcmp(name, "aid") == 0 || strcmp(name, "pack") == 0 ||
           strcmp(name, "life") == 0 || strcmp(name, "key") == 0 ||
           strcmp(name, "megajump") == 0 || strcmp(name, "horseshoe") == 0 ||
           strcmp(name, "firmness") == 0;
}

typedef int (*sc_name_pred)(const char *name);

static inline int obj_role_has(const SCGame *game, const SCLevelObject *obj,
                               int i, unsigned char bit, sc_name_pred pred)
{
    if (game->obj_role) return (game->obj_role[i] & bit) != 0;
    return pred(obj->name);
}

typedef struct {
    const char *name;
    int   kind;
    int   hp;                /* stomps needed (normal monsters: 1) */
    float speed;             /* world units per second */
    float width;
    float height;
    int   damage;            /* HP taken from the hero on contact */
    int   hit_score;
    int   spiky;             /* hedgehog: stomp-proof without hypershoes */
} SCEnemySpec;

/*
 * The 16 monster types of the original (monsterID_t / CPersHost):
 * snail, mole, dog, bird, spider, spider2, hedgehog, boss_pig, frog, goat,
 * bat, wasp, bug, bird2, flycatcher, prof.  Sizes come from each CPers*.Load,
 * bosses carry their real hit points (pig 50, goat 100, prof 100 vs. a 10 HP
 * stomp).  "mummy" is NOT a monster - gameobjs.txt files it under decor.
 */
static const SCEnemySpec ENEMY_SPECS[] = {
    { "snail",     SC_ENEMY_GROUND,   1,  SNAIL_SPEED,     3.0f, 1.5f, 25,   50, 0 },
    { "mole",      SC_ENEMY_GROUND,   1,  5.3f,            3.0f, 2.7f, 25,  100, 0 },
    { "dog",       SC_ENEMY_GROUND,   1,  9.0f,            3.5f, 1.5f, 25,   80, 0 },
    { "bird",      SC_ENEMY_FLYING,   1,  9.0f,            2.7f, 1.5f, 25,  150, 0 },
    { "spider",    SC_ENEMY_VERTICAL, 1,  4.0f,            2.0f, 2.0f, 25,  130, 0 },
    { "spider2",   SC_ENEMY_VERTICAL, 1,  4.0f,            2.0f, 2.0f, 25,  130, 0 },
    { "hedgehog",  SC_ENEMY_GROUND,   1,  4.0f,            1.8f, 0.9f, 25,  150, 1 },
    { "boss_pig",  SC_ENEMY_BOSS,     5,  3.5f,            3.4f, 4.6f, 30, 2000, 0 },
    { "frog",      SC_ENEMY_GROUND,   1,  4.0f,            3.0f, 1.5f, 25,  150, 0 },
    { "goat",      SC_ENEMY_BOSS,     10, 5.0f,            2.7f, 4.2f, 25, 3000, 0 },
    { "bat",       SC_ENEMY_FLYING,   1,  9.0f,            3.5f, 1.8f, 25,  200, 0 },
    { "wasp",      SC_ENEMY_FLYING,   1,  9.0f,            2.0f, 1.5f, 25,  250, 0 },
    { "bug",       SC_ENEMY_GROUND,   1,  4.0f,            3.0f, 0.7f, 50,   80, 0 },
    { "bird2",     SC_ENEMY_FLYING,   1,  9.0f,            2.5f, 1.5f, 25,  300, 0 },
    { "flycatcher",SC_ENEMY_STATIC,   1,  0.0f,            2.0f, 3.0f, 25,  100, 0 },
    { "prof",      SC_ENEMY_BOSS,     10, 6.0f,            2.0f, 4.0f, 25, 5000, 0 },
};

static const SCEnemySpec *find_enemy_spec(const char *name)
{
    size_t i;
    if (!name) return NULL;
    for (i = 0; i < sizeof(ENEMY_SPECS) / sizeof(ENEMY_SPECS[0]); i++) {
        if (strcmp(name, ENEMY_SPECS[i].name) == 0)
            return &ENEMY_SPECS[i];
    }
    return NULL;
}

int sc_game_enemy_type_count(void)
{
    return (int)(sizeof(ENEMY_SPECS) / sizeof(ENEMY_SPECS[0]));
}

const char *sc_game_enemy_type_name(int type_id)
{
    if (type_id < 0 || type_id >= sc_game_enemy_type_count()) return NULL;
    return ENEMY_SPECS[type_id].name;
}

int sc_game_is_enemy_name(const char *name)
{
    return find_enemy_spec(name) != NULL;
}

static int world_column(float x)
{
    return (int)floorf(x / TILE_SIZE) + 128;
}

static int world_row(float y)
{
    /* A level cell runs from y=(row-33)*4 through y=(row-32)*4. */
    return (int)floorf(y / TILE_SIZE) + 33;
}

static int solid_at(const SCLevel *level, int column, int row)
{
    if (column < 0 || column >= SC_LEVEL_W || row < 0 || row >= SC_LEVEL_H)
        return 0;
    /* The exported text .lev uses 0 for an empty cell and positive tile IDs. */
    return level->ground[GAME_GROUND_LAYER][row][column] > 0;
}

static int solid_at_point(const SCLevel *level, float x, float y)
{
    return solid_at(level, world_column(x), world_row(y));
}

static void triangle_endpoints(const SCLevelObject *obj,
                               float *ax, float *ay, float *bx, float *by)
{
    *ax = obj->end_pos[0]; *ay = obj->end_pos[1];
    *bx = obj->rect[2]; *by = obj->rect[3];
    if (*bx == *ax) *bx = obj->rect[0];
    if (*by == *ay) *by = obj->rect[1];
}

static int triangle_surface_at(const SCLevelObject *obj, float x, float *surface_y)
{
    float ax, ay, bx, by;
    float min_x, max_x;
    triangle_endpoints(obj, &ax, &ay, &bx, &by);
    if (fabsf(bx - ax) < 0.0001f) return 0;
    min_x = fminf(ax, bx);
    max_x = fmaxf(ax, bx);
    if (x < min_x || x > max_x) return 0;
    *surface_y = ay + (by - ay) * ((x - ax) / (bx - ax));
    return isfinite(*surface_y);
}

static int rect_overlaps_player(const SCGame *game, const float rect[4])
{
    float left = fminf(rect[0], rect[2]);
    float right = fmaxf(rect[0], rect[2]);
    float bottom = fminf(rect[1], rect[3]);
    float top = fmaxf(rect[1], rect[3]);
    float player_left = game->x - SC_PLAYER_HALF_WIDTH;
    float player_right = game->x + SC_PLAYER_HALF_WIDTH;
    float player_top = game->y + SC_PLAYER_HEIGHT;

    return player_left < right && player_right > left &&
           game->y < top && player_top > bottom;
}

/* Fire, spikes and the deadzone test the hero's feet point, like the
 * original's isPointInRect(hero.position). */
static int feet_in_rect(const SCGame *game, const float rect[4])
{
    float left = fminf(rect[0], rect[2]);
    float right = fmaxf(rect[0], rect[2]);
    float bottom = fminf(rect[1], rect[3]);
    float top = fmaxf(rect[1], rect[3]);
    return game->x >= left && game->x <= right &&
           game->y >= bottom && game->y <= top;
}

/* Xbox SuperCowGame case 8: the loose top and edges of trash are
   outside its solid core. Keep rendering and respawn coordinates intact. */
static void obstacle_rect(const SCGame *game, const SCLevel *level, int i, float r[4])
{
    const char *name = level->objects[i].name;
    sc_game_get_object_rect(game, level, i, r);
    if (strncmp(name, "elevator", 8) == 0) {
        /* CDynPlatformObj.Physics (objsubtype 4): an elevator's obstacle
           is only its floor slab at the bottom of the sprite rect
           (rect.y0 = rect.y1 + 1.7), not the whole 4x4/8x8 cage. */
        float bottom = fminf(r[1], r[3]);
        float top = fmaxf(r[1], r[3]);
        float floor_top = bottom + 1.7f;
        if (floor_top > top) floor_top = top;
        if (r[1] >= r[3]) r[1] = floor_top;
        else r[3] = floor_top;
        return;
    }
    if (!is_garbage(name)) return;
    float inset = fminf(0.3f, fabsf(r[2] - r[0]) * 0.25f);
    if (r[0] > r[2]) inset = -inset;
    r[0] += inset;
    r[2] -= inset;
    r[r[1] > r[3] ? 1 : 3] -= fminf(1.0f, fabsf(r[1]-r[3]) * 0.5f);
}

static int garbage_collected(const SCGame *game, int index)
{
    return game->platforms && index >= 0 && index < game->object_count &&
           game->platforms[index].used;
}

/*
 * Where may a monster walk? The original looks up the obstacle the beast stands
 * on and patrols from its left edge +1 to its right edge -1 (SuperCowGame.cs
 * SetupMonster, monsterID 0). Only grid-based maps use this
 * fallback. In authored levels the painted ground is scenery.
 */
static void find_patrol_bounds(const SCLevel *level, float x, float feet,
                               float fallback_min, float fallback_max,
                               float *out_min, float *out_max)
{
    int column, row, best_row = -1, left, right;
    float best_surface = -100000.0f;
    float min_x, max_x;

    column = world_column(x);
    if (column < 0 || column >= SC_LEVEL_W) {
        *out_min = fallback_min;
        *out_max = fallback_max;
        return;
    }
    for (row = 0; row < SC_LEVEL_H; row++) {
        float surface;
        if (!solid_at(level, column, row)) continue;
        surface = ((float)row - 32.0f) * TILE_SIZE;
        if (surface <= feet + 0.5f && surface > best_surface) {
            best_surface = surface;
            best_row = row;
        }
    }
    if (best_row < 0) {
        *out_min = fallback_min;
        *out_max = fallback_max;
        return;
    }
    left = column;
    right = column;
    while (left > 0 && solid_at(level, left - 1, best_row) &&
           !solid_at(level, left - 1, best_row + 1))
        left--;
    while (right < SC_LEVEL_W - 1 && solid_at(level, right + 1, best_row) &&
           !solid_at(level, right + 1, best_row + 1))
        right++;
    min_x = (float)(left - 128) * TILE_SIZE + 1.0f;
    max_x = (float)(right - 127) * TILE_SIZE - 1.0f;
    if (!isfinite(min_x) || !isfinite(max_x) || max_x - min_x < 1.0f) {
        *out_min = fallback_min;
        *out_max = fallback_max;
        return;
    }
    *out_min = min_x;
    *out_max = max_x;
}

/* Platforms count as ground too: a snail patrolling a beam uses the beam rect. */
static int platform_bounds_at(const SCGame *game, const SCLevel *level,
                              float x, float feet,
                              float *out_min, float *out_max)
{
    int k, n = game->platform_ids ? game->platform_count : level->object_count;
    for (k = 0; k < n; k++) {
        int i = game->platform_ids ? game->platform_ids[k] : k;
        const SCLevelObject *obj = &level->objects[i];
        float left, right, top, bottom;
        if (!game->platform_ids &&
            (!is_platform(obj->name) || is_rotated_platform(obj))) continue;
        left = fminf(obj->rect[0], obj->rect[2]);
        right = fmaxf(obj->rect[0], obj->rect[2]);
        top = fmaxf(obj->rect[1], obj->rect[3]);
        bottom = fminf(obj->rect[1], obj->rect[3]);
        if (x < left || x > right) continue;
        if (feet < bottom - 0.5f || fabsf(feet - top) > 0.5f || right <= left) continue;
        float inset = fminf(1.0f, (right - left) * 0.25f);
        *out_min = left + inset;
        *out_max = right - inset;
        return 1;
    }
    return 0;
}

/*
 * Top of the obstacle a ground/boss monster stands on, mirroring the
 * original's SetupMonster: GetObstacleByPoint(spawn point) then
 * position.y = obstacle.rect.y0 (the obstacle TOP).  A monster's level
 * rect is only a 4x4 spawn marker whose bottom sits well inside the
 * platform/ground the beast stands on, so anchoring the feet to the
 * rect bottom buried ground monsters up to their shell in the floor.
 */
static int enemy_surface_top(const SCGame *game, const SCLevel *level,
                             float x, float rect_bottom, float rect_top,
                             float *out_top)
{
    float center_y = (rect_bottom + rect_top) * 0.5f;
    float best = -100000.0f;
    int found = 0, i, k;
    int pn = game->platform_ids ? game->platform_count : level->object_count;
    for (k = 0; k < pn; k++) {
        i = game->platform_ids ? game->platform_ids[k] : k;
        const SCLevelObject *obj = &level->objects[i];
        float left, right, top, bottom;
        if (!game->platform_ids &&
            (!is_platform(obj->name) || is_rotated_platform(obj))) continue;
        left = fminf(obj->rect[0], obj->rect[2]);
        right = fmaxf(obj->rect[0], obj->rect[2]);
        top = fmaxf(obj->rect[1], obj->rect[3]);
        bottom = fminf(obj->rect[1], obj->rect[3]);
        if (x < left || x > right) continue;
        if (top < rect_bottom - 0.5f || top > rect_top + 0.5f) continue;
        if (center_y < bottom || center_y > top) continue;
        if (!found || top > best) { best = top; found = 1; }
    }
    if (!found) {
        for (k = 0; k < pn; k++) {
            i = game->platform_ids ? game->platform_ids[k] : k;
            const SCLevelObject *obj = &level->objects[i];
            float left, right, top;
            if (!game->platform_ids &&
                (!is_platform(obj->name) || is_rotated_platform(obj))) continue;
            left = fminf(obj->rect[0], obj->rect[2]);
            right = fmaxf(obj->rect[0], obj->rect[2]);
            top = fmaxf(obj->rect[1], obj->rect[3]);
            if (x < left || x > right) continue;
            if (top < rect_bottom - 0.5f || top > rect_top) continue;
            if (!found || top > best) { best = top; found = 1; }
        }
    }
    if (found) *out_top = best;
    return found;
}

/* Stationary rigid walls can shorten the route. Resolve them once, not
   by scanning every object for every monster on every frame. */
static void clip_patrol_walls(const SCGame *game, const SCLevel *level,
                              const SCGameEnemy *e, float *lo, float *hi)
{
    float half = e->width * 0.5f;
    int k, n = game->rigid_ids ? game->rigid_count : level->object_count;
    for (k = 0; k < n; k++) {
        int i = game->rigid_ids ? game->rigid_ids[k] : k;
        const SCLevelObject *o = &level->objects[i];
        if ((!game->rigid_ids && !(game->obj_role[i] & ROLE_RIGID)) ||
            strcmp(o->name, "rigid")) continue;
        if (fmaxf(o->rect[1], o->rect[3]) <= e->y + 0.05f ||
            fminf(o->rect[1], o->rect[3]) >= e->y + e->height) continue;
        float l = fminf(o->rect[0], o->rect[2]), r = fmaxf(o->rect[0], o->rect[2]);
        if (r <= e->x && r > *lo - half)
            *lo = fminf(e->x, r + half);
        if (l >= e->x && l < *hi + half)
            *hi = fmaxf(e->x, l - half);
    }
}

static int spawn_enemies(SCGame *game, const SCLevel *level)
{
    int i, count = 0;
    for (i = 0; i < level->object_count; i++)
        if (object_in_play(&level->objects[i]) &&
            sc_game_is_enemy_name(level->objects[i].name)) count++;
    if (count == 0) return 0;
    game->enemies = (SCGameEnemy *)calloc((size_t)count, sizeof(*game->enemies));
    if (!game->enemies) return -1;
    game->enemy_count = count;
    count = 0;
    for (i = 0; i < level->object_count; i++) {
        const SCLevelObject *obj = &level->objects[i];
        const SCEnemySpec *spec = find_enemy_spec(obj->name);
        SCGameEnemy *enemy;
        float min_x, max_x;
        if (!spec || !object_in_play(obj)) continue;
        enemy = &game->enemies[count];
        snprintf(enemy->name, sizeof(enemy->name), "%s", spec->name);
        enemy->type_id = (int)(spec - ENEMY_SPECS);
        enemy->kind = spec->kind;
        /* SuperCowGame loads the tier from extratextparam. Health
           scales linearly, while the model and collision box grow less. */
        int tier = !strcmp(obj->extra, "3") ? 3 : !strcmp(obj->extra, "2") ? 2 : 1;
        enemy->size_scale = tier == 3 ? 1.8f : tier == 2 ? 1.4f : 1.0f;
        enemy->hp = enemy->max_hp = spec->hp * tier;
        enemy->spiky = spec->spiky;
        enemy->damage = spec->damage;
        enemy->anim_time = (float)count * 0.7f;
        enemy->spawn_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
        enemy->spawn_y = fminf(obj->rect[1], obj->rect[3]);
        if (enemy->kind == SC_ENEMY_VERTICAL) {
            /* CPersSpider.Setup: the rect centre (level object startpos)
               and endpos are the two ends of the thread.  The higher one
               is the anchor; setup swaps them when startpos.y < endpos.y. */
            float start_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
            float start_y = (obj->rect[1] + obj->rect[3]) * 0.5f;
            float end_x = obj->end_pos[0], end_y = obj->end_pos[1];
            float dx, dy, radius, ratio, angle, len, num;
            if (start_y < end_y) {
                float t = start_x; start_x = end_x; end_x = t;
                t = start_y; start_y = end_y; end_y = t;
            }
            dx = end_x - start_x;
            dy = end_y - start_y;
            radius = sqrtf(dx * dx + dy * dy);
            if (radius < 0.001f) {
                /* Degenerate marker: hang straight down inside the rect. */
                end_x = start_x;
                end_y = start_y - fabsf(obj->rect[1] - obj->rect[3]);
                dx = 0.0f;
                radius = fabsf(end_y - start_y);
            }
            ratio = radius > 0.0f ? fabsf(dx) * 0.5f / radius : 0.0f;
            if (ratio > 1.0f) ratio = 1.0f;
            enemy->spider_ax = start_x;
            enemy->spider_ay = start_y;
            enemy->spider_radius = radius;
            enemy->spider_amp = 2.0f * asinf(ratio);
            enemy->spider_phi0 = (start_x > end_x) ? -1.5707964f : 1.5707964f;
            enemy->flytime = 0.0f;
            /* spider (monsterID 4) stays at full web radius and swings;
               spider2 (monsterID 5) starts near the anchor (radius 2.5)
               and climbs up/down the thread. */
            num = !strcmp(spec->name, "spider2") ? 0.0f : 1.0f;
            angle = -1.5707964f +
                    enemy->spider_amp * sinf(enemy->spider_phi0);
            len = (radius - 2.5f) * num + 2.5f;
            enemy->spawn_x = start_x + cosf(angle) * len;
            enemy->spawn_y = start_y + sinf(angle) * len;
        }
        enemy->fly_seed = (unsigned int)count * 2654435761u +
                          (unsigned int)i * 97u + 12345u;
        if (enemy->kind == SC_ENEMY_FLYING) {
            /* CPersBird/Wasp/Bat/Bird2: the 4x4 rect centre is startpos
               and the level endpos is the opposite corner of the patrol
               box ("cage").  Flying monsters never chase the hero outside
               it.  Degenerate start==end boxes get the original defaults. */
            float pos_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
            float pos_y = (obj->rect[1] + obj->rect[3]) * 0.5f;
            float sx = pos_x, sy = pos_y;
            float ex = obj->end_pos[0], ey = obj->end_pos[1];
            if (fabsf(ex - sx) < 0.001f && fabsf(ey - sy) < 0.001f) {
                if (!strcmp(spec->name, "bat")) {
                    sx = pos_x - 6.0f; sy = pos_y + 6.0f;
                    ex = pos_x + 6.0f; ey = pos_y - 6.0f;
                } else if (!strcmp(spec->name, "bird")) {
                    sx = pos_x - 10.0f; sy = pos_y + 5.0f;
                    ex = pos_x + 10.0f; ey = pos_y - 5.0f;
                } else if (!strcmp(spec->name, "wasp")) {
                    sx = pos_x - 10.0f; sy = pos_y + 10.0f;
                    ex = pos_x + 10.0f; ey = pos_y - 10.0f;
                } else {
                    sx = pos_x - 10.0f; sy = pos_y + 5.0f;
                    ex = pos_x + 10.0f; ey = pos_y - 5.0f;
                }
            }
            enemy->fly_sx = sx; enemy->fly_sy = sy;
            enemy->fly_ex = ex; enemy->fly_ey = ey;
            enemy->flytime = 0.0f;
            enemy->behavior_state = 0;
            enemy->behavior_timer = 0.0f;
            enemy->fly_tx = enemy->fly_ty = 0.0f;
            enemy->fly_dist = 0.0f;
            if (!strcmp(spec->name, "wasp")) {
                /* CPersWasp.Setup: starts at the box centre. */
                enemy->spawn_x = (sx + ex) * 0.5f;
                enemy->spawn_y = (sy + ey) * 0.5f;
                enemy->behavior_timer = 1.0f;
            } else if (!strcmp(spec->name, "bird2")) {
                enemy->spawn_x = pos_x;
                enemy->spawn_y = pos_y;
                enemy->behavior_timer = 0.4f;
            } else if (!strcmp(spec->name, "bat")) {
                /* CPersBat.SetBehavior(BT_STAND) places the perched bat at
                   startpos; it takes off when the hero comes within 5. */
                enemy->spawn_x = sx;
                enemy->spawn_y = sy;
            } else {
                /* CPersBird: initial position is the rect centre, then it
                   drifts onto the ellipse inside the box. */
                enemy->spawn_x = pos_x;
                enemy->spawn_y = pos_y;
            }
        }
        if (enemy->kind == SC_ENEMY_GROUND || enemy->kind == SC_ENEMY_BOSS ||
            enemy->kind == SC_ENEMY_STATIC) {
            float surface_top;
            if (enemy_surface_top(game, level, enemy->spawn_x, enemy->spawn_y,
                                  fmaxf(obj->rect[1], obj->rect[3]), &surface_top)) {
                /* CPersFrog (monsterID 8) rests 0.3 below the obstacle top. */
                enemy->spawn_y = surface_top -
                    (strcmp(enemy->name, "frog") == 0 ? 0.3f : 0.0f);
            }
        }
        enemy->x = enemy->spawn_x;
        enemy->y = enemy->spawn_y;
        enemy->direction = (count & 1) ? -1.0f : 1.0f;
        if (enemy->kind == SC_ENEMY_FLYING) enemy->direction = 1.0f;
        enemy->speed = spec->speed;
        enemy->width = spec->width * enemy->size_scale;
        enemy->height = spec->height * enemy->size_scale;
        enemy->object_index = i;
        enemy->alive = 1;
        enemy->hurt_timer = 0.0f;
        enemy->invuln_timer = 0.0f;
        if (enemy->kind == SC_ENEMY_STATIC) {
            min_x = enemy->spawn_x;
            max_x = enemy->spawn_x;
        } else if (enemy->kind == SC_ENEMY_FLYING) {
            min_x = fminf(enemy->fly_sx, enemy->fly_ex);
            max_x = fmaxf(enemy->fly_sx, enemy->fly_ex);
        } else if (enemy->kind == SC_ENEMY_VERTICAL) {
            min_x = enemy->spawn_x;
            max_x = enemy->spawn_x;
        } else {
            float half_fallback = (enemy->kind == SC_ENEMY_BOSS) ? 10.0f : 2.0f;
            min_x = enemy->spawn_x - half_fallback;
            max_x = enemy->spawn_x + half_fallback;
            if (!platform_bounds_at(game, level, enemy->x, enemy->y, &min_x, &max_x) &&
                game->ground_grid_collision)
                find_patrol_bounds(level, enemy->x, enemy->y, min_x, max_x, &min_x, &max_x);
        }
        if (!game->ground_grid_collision && min_x < max_x &&
            (enemy->kind == SC_ENEMY_GROUND || enemy->kind == SC_ENEMY_BOSS))
            clip_patrol_walls(game, level, enemy, &min_x, &max_x);
        enemy->min_x = min_x;
        enemy->max_x = max_x;
        if (enemy->x < enemy->min_x) enemy->x = enemy->min_x;
        if (enemy->x > enemy->max_x) enemy->x = enemy->max_x;
        enemy->spawn_x = enemy->x; /* restart on the same valid route */
        if (enemy->kind == SC_ENEMY_BOSS) {
            enemy->engaged = 0;
            enemy->behavior_state = 0;
            enemy->behavior_timer = !strcmp(spec->name, "prof") ? 0.7f : 0.0f;
            enemy->target_x = enemy->x;
            enemy->target_y = enemy->y;
            enemy->move_x = enemy->move_y = 0.0f;
            enemy->throw_timer = 0.0f;
        }
        count++;
    }
    return 0;
}

static int enemy_audible(const SCGame *game, const SCGameEnemy *enemy)
{
    return fabsf(enemy->x - game->x) < 16.f && fabsf(enemy->y - game->y) < 10.f;
}

/* Type ids follow ENEMY_SPECS order.  The fallback keeps tests that
   construct SCGameEnemy literals (type_id == 0) working by name. */
static inline int enemy_is_type(const SCGameEnemy *enemy, int type_id,
                                const char *name)
{
    return enemy->type_id == type_id ||
           (enemy->type_id == 0 && strcmp(enemy->name, name) == 0);
}

/* Rotate through nearby enemies so a crowd shares one ambient voice slot. */
static void monster_voices(SCGame *game, float dt)
{
    static const struct { const char *name; unsigned long long event; } voices[] = {
        {"dog", SC_EVENT(DOGVOICE)}, {"bat", SC_EVENT(BATVOICE)},
        {"bird", SC_EVENT(RAVENVOICE)}, {"bird2", SC_EVENT(RAVENVOICE)},
        {"spider", SC_EVENT(SPIDER)}, {"spider2", SC_EVENT(SPIDER)},
        {"wasp", SC_EVENT(WASP)}, {"bug", SC_EVENT(BUG)},
        {"hedgehog", SC_EVENT(HEDGEHOG)}, {"goat", SC_EVENT(GOAT)},
        {"boss_pig", SC_EVENT(PIGVOICE)}, {"flycatcher", SC_EVENT(FLYCATCHER)}
    };
    game->monster_voice_delay -= dt;
    if (game->monster_voice_delay > 0) return;
    game->monster_voice_delay = 0.25f;
    for (int n = 0; n < game->enemy_count; ++n) {
        int i = (game->next_voice_enemy + n) % game->enemy_count;
        const SCGameEnemy *e = &game->enemies[i];
        if (!e->alive || e->hurt_timer > 0 || e->attack_timer > 0 || !enemy_audible(game, e)) continue;
        for (unsigned j = 0; j < sizeof(voices)/sizeof(voices[0]); ++j) {
            if (strcmp(e->name, voices[j].name)) continue;
            game->sound_events |= voices[j].event;
            game->next_voice_enemy = i + 1;
            game->monster_voice_delay = voices[j].event == SC_EVENT(WASP) ? 5.f : 3.5f;
            return;
        }
    }
}

static int punish_hero(SCGame *game, int damage);

/* Flying enemy helpers: hero box overlap with a patrol box and the
   original point-in-hero test used by CPersBird/Wasp attacks. */
static int hero_overlaps_fly_box(const SCGame *game,
                                 float ax, float ay, float bx, float by)
{
    float left = fminf(ax, bx), right = fmaxf(ax, bx);
    float bottom = fminf(ay, by), top = fmaxf(ay, by);
    return game->x + SC_PLAYER_HALF_WIDTH > left &&
           game->x - SC_PLAYER_HALF_WIDTH < right &&
           game->y + SC_PLAYER_HEIGHT > bottom &&
           game->y < top;
}

static int point_in_hero(const SCGame *game, float x, float y)
{
    return x >= game->x - SC_PLAYER_HALF_WIDTH &&
           x <= game->x + SC_PLAYER_HALF_WIDTH &&
           y >= game->y && y <= game->y + SC_PLAYER_HEIGHT;
}

static int point_in_fly_box(const SCGameEnemy *e, float x, float y)
{
    return x >= fminf(e->fly_sx, e->fly_ex) && x <= fmaxf(e->fly_sx, e->fly_ex) &&
           y >= fminf(e->fly_sy, e->fly_ey) && y <= fmaxf(e->fly_sy, e->fly_ey);
}

static int hero_punishable(const SCGame *game)
{
    return game->hurt_timer <= 0.0f && game->shield_timer <= 0.0f;
}

/* CPersBird.Walk / CPersBat.Walk: figure-eight ellipse inside the
   startpos..endpos box.  flytime advances by physics_speed (one unit
   per 33 ms tick); the steered move is capped at 0.3 units per 60 Hz
   frame when farther than 0.7 from the target, as in the original. */
static void fly_ellipse_step(SCGameEnemy *enemy, float dt)
{
    float rx = fabsf(enemy->fly_sx - enemy->fly_ex) * 0.5f;
    float ry = fabsf(enemy->fly_sy - enemy->fly_ey) * 0.5f;
    float mx = (enemy->fly_sx + enemy->fly_ex) * 0.5f;
    float my = (enemy->fly_sy + enemy->fly_ey) * 0.5f;
    float denom = rx + ry;
    float num5, tx, ty, dx, dy, len, scale;
    enemy->flytime += dt / 0.033f;
    if (denom < 0.001f) denom = 0.001f;
    num5 = enemy->flytime / denom * 0.3f;
    /* CPersBird / CPersBat vary wing speed along the flight ellipse.
       The common update has already advanced the clock at 1x. */
    enemy->anim_time += dt * (enemy_is_type(enemy, 3, "bird") ?
        0.6f + 0.7f*sinf(2*num5) : 0.4f + 0.5f*cosf(2*num5));
    tx = mx + rx * cosf(3.14159265f + num5);
    ty = my + ry * sinf(3.14159265f + 2.0f * num5);
    dx = tx - enemy->x;
    dy = ty - enemy->y;
    len = sqrtf(dx * dx + dy * dy);
    scale = dt * 60.0f;
    if (len > 0.0001f) {
        if (len > 0.7f * scale) {
            dx = dx / len * 0.3f * scale;
            dy = dy / len * 0.3f * scale;
        }
        enemy->x += dx;
        enemy->y += dy;
        if (dx > 0.0001f) enemy->direction = 1.0f;
        else if (dx < -0.0001f) enemy->direction = -1.0f;
    }
}

static float fly_next_rand(SCGameEnemy *enemy)
{
    unsigned int s = enemy->fly_seed * 1664525u + 1013904223u;
    enemy->fly_seed = s;
    return (float)((s >> 8) & 0xFFFFu) / 65535.0f;
}

static void wasp_pick_target(SCGameEnemy *enemy)
{
    float u = fly_next_rand(enemy);
    float v = fly_next_rand(enemy);
    float dx, dy;
    enemy->fly_tx = enemy->fly_sx + u * (enemy->fly_ex - enemy->fly_sx);
    enemy->fly_ty = enemy->fly_sy + v * (enemy->fly_ey - enemy->fly_sy);
    dx = enemy->fly_tx - enemy->x;
    dy = enemy->fly_ty - enemy->y;
    enemy->fly_dist = sqrtf(dx * dx + dy * dy);
}

/* SuperCowGame.PhysicGame boss trigger: camerabossrect centred on the
   boss with size GRID_SIZE_X+2 by GRID_SIZE_Y (the same rectangle the
   camera intro uses).  CPersProf only acts while b_bossfight is set. */
static int boss_trigger_contains(const SCGame *game, const SCGameEnemy *enemy)
{
    const float half_w = 480.0f / (2.0f * 14.0f) + 1.0f;
    const float half_h = 272.0f / (2.0f * 14.0f);
    return fabsf(game->x - enemy->x) <= half_w &&
           fabsf(game->y - enemy->y) <= half_h;
}

/* CMonster.GetDistToMainX: vertical mismatch hides the hero from ground
   charges (above 1.5x height or more than 2 below the monster's feet). */
static float boss_dist_to_main_x(const SCGame *game, const SCGameEnemy *enemy)
{
    float dy = game->y - enemy->y;
    if (dy > enemy->height * 1.5f || dy < -2.0f) return 1000000.0f;
    return game->x - enemy->x;
}

static void update_enemies(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    for (i = 0; i < game->enemy_count; i++) {
        SCGameEnemy *enemy = &game->enemies[i];
        float front;
        float speed_mult = 1.0f;
        if (!enemy->alive) continue;
        if (enemy->invuln_timer > 0.0f) enemy->invuln_timer -= dt;
        if (enemy->kind == SC_ENEMY_BOSS && !enemy->engaged &&
            boss_trigger_contains(game, enemy)) {
            enemy->engaged = 1;
            enemy->behavior_state = 0;
            /* CPersProf.SetBehavior(BT_STAND): p_stand.iStageTime / 10 *
               (5 + rand(5)) with prof_walk.anm = 1000 ms -> 0.5..0.9 s. */
            enemy->behavior_timer = enemy_is_type(enemy, 15, "prof") ?
                                    0.5f + 0.4f * fly_next_rand(enemy) : 0.0f;
            enemy->attack_timer = 0.0f;
            enemy->target_x = enemy->x;
            enemy->target_y = enemy->y;
            enemy->move_x = enemy->move_y = 0.0f;
        }
        /* Stunned by a stomp or a hit: the beast holds still. */
        if (enemy->hurt_timer > 0.0f) {
            enemy->hurt_timer -= dt;
            continue;
        }
        if (enemy->attack_timer > 0.0f) enemy->attack_timer -= dt;
        enemy->anim_time += dt * ((enemy_is_type(enemy, 6, "hedgehog") ||
                                   enemy_is_type(enemy, 11, "wasp") ||
                                   enemy_is_type(enemy, 14, "flycatcher")) ? 2 : 1);
        if (enemy->kind == SC_ENEMY_STATIC) continue;

        /* --- BUILD 56 per-type behaviours (from CPers* in the original) --- */
        if (enemy_is_type(enemy, 8, "frog")) {
            /* CPersFrog: stand, then a parabolic hop (BT_WALK anim frog_jump). */
            if (enemy->behavior_state == 0) {
                enemy->behavior_timer -= dt;
                enemy->y = enemy->spawn_y;
                if (enemy->behavior_timer <= 0.0f) {
                    float dx = game->x - enemy->x;
                    if (fabsf(dx) < 9.0f && fabsf(game->y - enemy->y) < 5.0f)
                        enemy->direction = (dx >= 0.0f) ? 1.0f : -1.0f;
                    enemy->vx = enemy->direction * 6.5f;
                    if (enemy_audible(game, enemy)) game->sound_events |= SC_EVENT(FROG);
                    enemy->vy = 15.0f;
                    enemy->behavior_state = 1;
                }
            } else {
                enemy->vy -= GRAVITY * dt;
                enemy->x += enemy->vx * dt;
                enemy->y += enemy->vy * dt;
                if (enemy->x <= enemy->min_x) { enemy->x = enemy->min_x; enemy->direction = 1.0f; }
                if (enemy->x >= enemy->max_x) { enemy->x = enemy->max_x; enemy->direction = -1.0f; }
                if (enemy->y <= enemy->spawn_y && enemy->vy < 0.0f) {
                    enemy->y = enemy->spawn_y;
                    enemy->vx = 0.0f; enemy->vy = 0.0f;
                    enemy->behavior_state = 0;
                    enemy->behavior_timer = 0.8f;
                }
            }
            continue;
        }
        if (enemy_is_type(enemy, 1, "mole")) {
            /* Attack once from the same burrow, 300 ms before falling. */
            float release = SC_MOLE_DIVE + 0.30f;
            float previous = enemy->behavior_timer;
            enemy->behavior_timer -= dt;
            if (enemy->behavior_state == 0) {
                float dx = game->x - enemy->x;
                enemy->y = enemy->spawn_y;
                if (enemy->behavior_timer <= SC_MOLE_DIVE + 0.75f)
                    enemy->direction = dx < 0 ? -1 : 1;
                if (previous > release && enemy->behavior_timer <= release && fabsf(dx) <= 34.0f) {
                    float dy = game->y + 5.0f - enemy->y;
                    float len = sqrtf(dx*dx + dy*dy);
                    float sy = len > 0 ? fmaxf(-0.8f, fminf(0.8f, dy/len)) : 0;
                    float vx = enemy->direction * 18.0f * sqrtf(1 - sy*sy);
                    if (spawn_projectile(game, SC_PROJECTILE_STONE, enemy->x,
                                         enemy->spawn_y + 1, vx, 18.0f * sy) && enemy_audible(game, enemy))
                        game->sound_events |= SC_EVENT(MOLESTONE);
                }
                if (enemy->behavior_timer <= 0.0f) {
                    enemy->behavior_state = 1;
                    if (enemy_audible(game, enemy)) game->sound_events |= SC_EVENT(MOLEDIG);
                    enemy->underground = 1;
                    enemy->behavior_timer = SC_MOLE_HIDDEN;
                }
            } else {
                if (enemy->behavior_timer <= 0.0f) {
                    enemy->behavior_state = 0;
                    enemy->underground = 0;
                    enemy->y = enemy->spawn_y;
                    enemy->behavior_timer = SC_MOLE_EXPOSED;
                }
            }
            /* Move the contact box with the visible body. A short arc
             * takes it from below the floor to a peak and back to ground. */
            enemy->surface_time = enemy->underground ? 0.0f : enemy->surface_time + dt;
            float age = enemy->surface_time;
            if (enemy->underground) {
                enemy->y = enemy->spawn_y - enemy->height;
            } else if (age < SC_MOLE_RISE) {
                float t = age / SC_MOLE_RISE;
                enemy->y = enemy->spawn_y + enemy->height * (1.0f - t) * (4.0f * t - 1.0f);
            } else if (enemy->behavior_timer < SC_MOLE_DIVE) {
                float t = 1.0f - enemy->behavior_timer / SC_MOLE_DIVE;
                enemy->y = enemy->spawn_y + enemy->height * t * (0.6f - 1.6f * t);
            }
            if (enemy->x <= enemy->min_x) { enemy->x = enemy->min_x; enemy->direction = 1.0f; }
            if (enemy->x >= enemy->max_x) { enemy->x = enemy->max_x; enemy->direction = -1.0f; }
            continue;
        }
        if (enemy->kind == SC_ENEMY_VERTICAL) {
            /* CPersSpider.Walk: the spider only swings on its thread
               around the anchor (it never drops toward the hero).
               flytime advances by SCGlobals.physics_speed, one unit per
               33 ms ENGINE_FREQ tick.  spider2 (monsterID 5) also
               climbs from radius 2.5 down to the full web length and
               back: num = (1 - cos(flytime*0.1)) / 2. */
            float flytime = (enemy->flytime += dt / 0.033f);
            float num = 1.0f;
            float angle, len;
            if (enemy_is_type(enemy, 5, "spider2"))
                num = (1.0f - cosf(flytime * 0.1f)) * 0.5f;
            angle = -1.5707964f + enemy->spider_amp *
                    sinf(enemy->spider_phi0 + flytime * 0.05f);
            len = (enemy->spider_radius - 2.5f) * num + 2.5f;
            enemy->x = enemy->spider_ax + cosf(angle) * len;
            enemy->y = enemy->spider_ay + sinf(angle) * len;
            continue;
        }
        if (enemy->kind == SC_ENEMY_FLYING) {
            if (enemy_is_type(enemy, 3, "bird")) {
                /* CPersBird: orbit the cage box; only attack while the hero
                   overlaps that box (CheckAtaka), chase for 5 s at most. */
                if (enemy->behavior_state == 1) {
                    enemy->behavior_timer -= dt;
                    if (enemy->behavior_timer <= 0.0f || !hero_punishable(game)) {
                        enemy->behavior_state = 0;
                    } else {
                        float dx = game->x - enemy->x;
                        float dy = (game->y + 1.5f) - enemy->y;
                        float len = sqrtf(dx * dx + dy * dy);
                        if (len > 0.0001f) {
                            float ux = dx / len, uy = dy / len;
                            /* CPersBird.Attack checks the point one unit
                               towards the hero, then moves 0.23/frame. */
                            enemy->direction = ux >= 0.0f ? 1.0f : -1.0f;
                            if (point_in_hero(game, enemy->x + ux,
                                              enemy->y + uy)) {
                                punish_hero(game, enemy->damage);
                                enemy->behavior_state = 0;
                            } else {
                                float step = 0.23f * 60.0f * dt;
                                enemy->x += ux * step;
                                enemy->y += uy * step;
                            }
                        }
                    }
                } else {
                    fly_ellipse_step(enemy, dt);
                    if (hero_punishable(game) &&
                        hero_overlaps_fly_box(game, enemy->fly_sx,
                                              enemy->fly_sy, enemy->fly_ex,
                                              enemy->fly_ey)) {
                        enemy->behavior_state = 1;
                        enemy->behavior_timer = 5.0f;
                    }
                }
            } else if (enemy_is_type(enemy, 10, "bat")) {
                /* CPersBat: perched on startpos until the hero comes within
                   5 units horizontally, then flies the box ellipse forever
                   (it never chases; contact damage only). */
                if (enemy->behavior_state == 0) {
                    enemy->x = enemy->fly_sx;
                    enemy->y = enemy->fly_sy;
                    if (fabsf(game->x - enemy->x) < 5.0f) {
                        enemy->behavior_state = 1;
                        enemy->flytime = 0.0f;
                    }
                } else {
                    fly_ellipse_step(enemy, dt);
                }
            } else if (enemy_is_type(enemy, 11, "wasp")) {
                /* CPersWasp: stand for 1 s, fly to a random point inside the
                   box, repeat; only attack from BT_STAND when the hero
                   overlaps the box (5 s chase, 25 damage). */
                if (enemy->behavior_state == 2) {
                    enemy->behavior_timer -= dt;
                    if (enemy->behavior_timer <= 0.0f || !hero_punishable(game)) {
                        enemy->behavior_state = 0;
                        enemy->behavior_timer = 1.0f;
                    } else if (point_in_hero(game, enemy->x, enemy->y - 1.0f)) {
                        punish_hero(game, enemy->damage);
                        enemy->behavior_state = 0;
                        enemy->behavior_timer = 1.0f;
                    } else {
                        float dx = game->x - enemy->x;
                        float dy = (game->y + 1.5f) - enemy->y;
                        float len = sqrtf(dx * dx + dy * dy);
                        if (len > 0.0001f) {
                            float step = 0.25f * 60.0f * dt;
                            enemy->x += dx / len * step;
                            enemy->y += dy / len * step;
                            enemy->direction = dx >= 0.0f ? 1.0f : -1.0f;
                        }
                    }
                } else if (enemy->behavior_state == 1) {
                    float dx = enemy->fly_tx - enemy->x;
                    float dy = enemy->fly_ty - enemy->y;
                    float len = sqrtf(dx * dx + dy * dy);
                    if (len < 0.5f) {
                        enemy->behavior_state = 0;
                        enemy->behavior_timer = 1.0f;
                    } else {
                        /* CPersWasp.Walk: move = normalize(target-pos) *
                           (0.1 + num2*(1-num2)) per 60 Hz frame. */
                        float num2 = enemy->fly_dist > 0.2f ?
                                     len / enemy->fly_dist : 0.0f;
                        float step = (0.1f + num2 * (1.0f - num2)) *
                                     60.0f * dt;
                        if (step > len) step = len;
                        enemy->x += dx / len * step;
                        enemy->y += dy / len * step;
                        enemy->direction = dx >= 0.0f ? 1.0f : -1.0f;
                    }
                } else {
                    enemy->behavior_timer -= dt;
                    if (enemy->behavior_timer <= 0.0f) {
                        wasp_pick_target(enemy);
                        enemy->behavior_state = 1;
                    } else if (hero_punishable(game) &&
                               hero_overlaps_fly_box(game, enemy->fly_sx,
                                                     enemy->fly_sy,
                                                     enemy->fly_ex,
                                                     enemy->fly_ey)) {
                        enemy->behavior_state = 2;
                        enemy->behavior_timer = 5.0f;
                    }
                }
            } else {
                /* CPersBird2: walk horizontally inside the box, pause 0.4 s
                   at each edge, never chase or dive at the hero. */
                if (enemy->behavior_state == 0) {
                    enemy->behavior_timer -= dt;
                    if (enemy->behavior_timer <= 0.0f) {
                        enemy->behavior_state = 1;
                        enemy->behavior_timer = fly_next_rand(enemy) * 0.8f;
                    }
                } else {
                    float step = 0.3f * 60.0f * dt;
                    float nx = enemy->x + enemy->direction * step;
                    if (!point_in_fly_box(enemy, nx, enemy->y)) {
                        enemy->direction = -enemy->direction;
                        enemy->behavior_state = 0;
                        enemy->behavior_timer = 0.4f;
                    } else {
                        enemy->x = nx;
                        enemy->behavior_timer += dt;
                        if (enemy->behavior_timer > 0.8f) {
                            enemy->behavior_timer -= 0.8f;
                            /* CPersBird2.Walk: Weapons.AddBullet with
                               direction*0.08 and power 34. */
                            spawn_projectile(game, SC_PROJECTILE_EGG,
                                             enemy->x, enemy->y,
                                             enemy->direction * 14.4f, 0.0f);
                        }
                    }
                }
            }
            continue;
        }
        if (enemy_is_type(enemy, 7, "boss_pig")) {
            /* CPersPig.CheckAtaka: charge when the hero is inside the
               patrol span and within 8 units horizontally; Attack moves at
               four times walking speed until it reaches the arena edge
               (the patrol turn below ends the charge). */
            float dx = boss_dist_to_main_x(game, enemy);
            if (!enemy->behavior_state && fabsf(dx) > 0.5f && fabsf(dx) < 8.0f &&
                game->x > enemy->min_x && game->x < enemy->max_x) {
                enemy->direction = (dx >= 0.0f) ? 1.0f : -1.0f;
                enemy->behavior_state = 1;
                enemy->behavior_timer = 0.0f;
            }
            if (enemy->behavior_state == 1) speed_mult = 4.0f;
        } else if (enemy_is_type(enemy, 9, "goat")) {
            /* CPersGoat state machine:
                 0 Walk patrol, 1 BT_RUN after the hero, 2 melee attack
                 (goat_attack, 820 ms), 3 throw attack (goat_throw, 1025 ms).
               throw_timer accumulates every tick; once it passes 3 s the
               goat starts a throw attack (the cabbage is released 250 ms
               before the animation ends, only during the boss fight). */
            float dx = boss_dist_to_main_x(game, enemy);
            float dist_x = fabsf(dx);
            float dir = (game->x >= enemy->x) ? 1.0f : -1.0f;
            enemy->throw_timer += dt;
            if (enemy->behavior_state == 3) {
                float prev = enemy->behavior_timer;
                enemy->behavior_timer -= dt;
                if (enemy->behavior_timer < 0.0f) {
                    enemy->behavior_timer = 0.0f;
                    enemy->behavior_state = 0; /* BT_WALK */
                } else {
                    float pdx = game->x - enemy->x;
                    enemy->direction = (pdx >= 0.0f) ? 1.0f : -1.0f;
                    if (prev > 0.25f && enemy->behavior_timer <= 0.25f &&
                        enemy->engaged) {
                        float t = fabsf(pdx) / 12.0f;
                        float vy = t > 0.01f ?
                            ((game->y + 2.0f - (enemy->y + enemy->height)) / t) +
                            0.5f * GRAVITY * t : 7.0f;
                        if (vy < 6.0f) vy = 6.0f;
                        if (vy > 16.0f) vy = 16.0f;
                        if (spawn_projectile(game, SC_PROJECTILE_CABBAGE,
                                             enemy->x, enemy->y + enemy->height,
                                             (pdx >= 0.0f ? 1.0f : -1.0f) * 12.0f, vy))
                            game->sound_events |= SC_EVENT(CABBAGE);
                    }
                }
                continue; /* rooted while throwing */
            }
            if (enemy->behavior_state == 2) {
                /* CPersGoat.Attack (melee): root in place with a tiny
                   forward lunge during the first 30% of the 820 ms clip:
                   move = dir * fspeed * speed * 2*u*(1-u), u=f/0.3. */
                enemy->behavior_timer -= dt;
                if (enemy->behavior_timer < 0.0f) {
                    enemy->behavior_timer = 0.0f;
                    enemy->behavior_state = 0; /* BT_WALK */
                } else {
                    float progress = 1.0f - enemy->behavior_timer / 0.82f;
                    float u = progress <= 0.3f ? progress / 0.3f : 1.0f;
                    /* fspeed 0.15 at the original 33 ms tick = 4.545 u/s. */
                    float lunge = 9.09f * u * (1.0f - u);
                    float nx = enemy->x + enemy->direction * lunge * dt;
                    if (nx < enemy->min_x || nx > enemy->max_x) {
                        enemy->direction = nx < enemy->min_x ? 1.0f : -1.0f;
                        enemy->behavior_state = 0;
                    } else {
                        enemy->x = nx;
                    }
                }
                continue; /* rooted while attacking */
            }
            if (enemy->hurt_timer <= 0.0f && hero_punishable(game)) {
                if (dist_x < 3.0f) {
                    /* attack_radius = 3; only inside the arena bounds. */
                    if (game->x > enemy->min_x && game->x < enemy->max_x) {
                        enemy->direction = (dx >= 0.0f) ? 1.0f : -1.0f;
                        enemy->behavior_state = 2;
                        enemy->behavior_timer = 0.82f; /* goat_attack: 20*41 ms */
                        continue;
                    }
                } else if (dist_x < 20.0f && enemy->behavior_state != 1 &&
                           enemy->throw_timer <= 3.0f) {
                    enemy->direction = dir;
                    enemy->behavior_state = 1;
                    speed_mult = 3.0f; /* CPersGoat.Run: 3 * fspeed */
                } else if (enemy->throw_timer > 3.0f) {
                    enemy->throw_timer -= 3.0f;
                    enemy->direction = dir;
                    enemy->behavior_state = 3;
                    enemy->behavior_timer = 1.025f; /* goat_throw: 25*41 ms */
                    continue;
                }
            }
            if (enemy->behavior_state == 1) speed_mult = 3.0f;
        } else if (enemy_is_type(enemy, 15, "prof")) {
            /* CPersProf: only active during the boss fight.  He never
               teleports: he hovers (Stand), flies (Walk) toward a target
               point 5..8.75 units above the hero with the original smoothed
               velocity, attacks from the air (prof_attack, 2000 ms), throws
               a retort when 200 ms remain, and resumes flying. */
            if (!enemy->engaged) continue;
            if (enemy->behavior_state == 0) {
                /* BT_STAND: hover bob, then start flying. */
                enemy->y += 6.0f * sinf(enemy->behavior_timer * 4.0f) * dt;
                enemy->behavior_timer -= dt;
                if (enemy->behavior_timer <= 0.0f) {
                    enemy->behavior_state = 1; /* BT_WALK */
                    enemy->behavior_timer = 0.0f;
                    enemy->move_x = enemy->move_y = 0.0f;
                }
            } else if (enemy->behavior_state == 1) {
                float dx = enemy->target_x - enemy->x;
                float dy = enemy->target_y - enemy->y;
                float dist = sqrtf(dx * dx + dy * dy);
                if (dist < 1.0f) {
                    enemy->move_x = enemy->move_y = 0.0f;
                    if (!game->game_over) {
                        if (enemy->hurt_timer <= 0.0f && hero_punishable(game)) {
                            enemy->behavior_state = 2; /* BT_ATTACK */
                            enemy->behavior_timer = 2.0f; /* prof_attack: 20*100 ms */
                        }
                        /* Pick the next point near the hero (original:
                           hero.x + 3*(1 - rand(100)/50),
                           hero.y + 5 + rand(16)/4). */
                        enemy->target_x = game->x + 3.0f * (1.0f - 2.0f *
                                            fly_next_rand(enemy));
                        enemy->target_y = game->y + 5.0f + 3.75f *
                                            fly_next_rand(enemy);
                    }
                    if (enemy->behavior_state == 2) continue;
                } else {
                    float nx = dx / dist, ny = dy / dist;
                    /* CMonster.Walk: move = (move + dir*(fspeed+dist/40)*
                       physics_speed*0.1)*0.9 each 60 Hz frame.  Steady-state
                       speed is 27.27*(0.18+dist/40) u/s; 0.9 retention per
                       1/60 s corresponds to exp(-6.32*dt). */
                    float speed = 27.27f * (0.18f + dist / 40.0f);
                    float want_x = nx * speed;
                    float want_y = ny * speed;
                    float k = 1.0f - expf(-6.32f * dt);
                    enemy->move_x += (want_x - enemy->move_x) * k;
                    enemy->move_y += (want_y - enemy->move_y) * k;
                    enemy->x += enemy->move_x * dt;
                    enemy->y += enemy->move_y * dt;
                    enemy->direction = enemy->move_x >= 0.0f ? 1.0f : -1.0f;
                }
            } else if (enemy->behavior_state == 2) {
                /* CPersProf.Attack: hold position with the same vertical
                   bob, aim at the hero (y clamped to +-0.8) and release a
                   retort bullet (type 4, subtype 2, power 34, 0.1*3 units
                   per 60 Hz frame = 18 u/s) when 200 ms remain. */
                float prev = enemy->behavior_timer;
                enemy->behavior_timer -= dt;
                if (enemy->behavior_timer < 0.0f) {
                    enemy->behavior_timer = 0.0f;
                    enemy->behavior_state = 1; /* BT_WALK */
                    enemy->move_x = enemy->move_y = 0.0f;
                } else {
                    float pdx = game->x - enemy->x;
                    float pdy = game->y - enemy->y;
                    float plen = sqrtf(pdx * pdx + pdy * pdy);
                    float ax = 0.0f, ay = -1.0f;
                    if (plen > 0.0001f) { ax = pdx / plen; ay = pdy / plen; }
                    if (ay > 0.8f || ay < -0.8f) {
                        float sx = ax > 0.0f ? 1.0f : (ax < 0.0f ? -1.0f : 0.0f);
                        ax = sx * sqrtf(1.0f - 0.8f * 0.8f);
                        ay = ay > 0.0f ? 0.8f : -0.8f;
                        plen = sqrtf(ax * ax + ay * ay);
                        if (plen > 0.0001f) { ax /= plen; ay /= plen; }
                    }
                    enemy->y += 6.0f * sinf(enemy->behavior_timer * 4.0f) * dt;
                    if (prev > 0.2f && enemy->behavior_timer <= 0.2f) {
                        if (spawn_projectile(game, SC_PROJECTILE_RETORT,
                                             enemy->x, enemy->y + enemy->height,
                                             ax * 18.0f, ay * 18.0f))
                            game->sound_events |= SC_EVENT(RETORT);
                    }
                    enemy->direction = (pdx >= 0.0f) ? 1.0f : -1.0f;
                }
            }
            continue;
        }
        float span = enemy->max_x - enemy->min_x;
        if (span < 0.01f) continue;
        /* On a tiny ledge allow at least 0.35 s to cross. Test a move
           before committing it and resolve at most one turn per tick. */
        float step = fminf(enemy->speed * speed_mult, span / 0.35f) * dt;
        float next = enemy->x + enemy->direction * step;
        int turn = next <= enemy->min_x || next >= enemy->max_x;
        next = fminf(enemy->max_x, fmaxf(enemy->min_x, next));
        if (game->ground_grid_collision) {
            front = next + enemy->direction * (enemy->width * 0.5f + 0.1f);
            float mid = enemy->y + enemy->height * 0.5f;
            if (solid_at_point(level, front, mid)) {
                if (solid_at_point(level, enemy->x - enemy->direction *
                                   (enemy->width * 0.5f + 0.1f), mid)) continue;
                next = enemy->x;
                turn = 1;
            }
        }
        enemy->x = next;
        if (turn) {
            enemy->direction = -enemy->direction;
            if (enemy->behavior_state == 1) enemy->behavior_state = 0;
        }
    }
}

static void finish_death(SCGame *game)
{
    int over = game->lives <= 1;
    game->death_timer = 0.0f;
    game->death_fall = 0;
    game->death_dx = game->death_dy = 0;
    game->deaths++;
    if (over) {
        /* Last life spent: SuperCowGame.GameOver() opens the Game Over
         * screen and resets the profile lives.  The port still restores
         * the simulation state as an arcade wrap so headless scripted
         * runs can continue after flagging game_over for the UI. */
        game->lives = SC_INITIAL_LIVES;
        game->game_over = 1;
        game->life_event |= SC_LIFE_EVENT_GAMEOVER;
    } else {
        game->lives--;
        game->life_event |= SC_LIFE_EVENT_RESPAWN;
    }
    /* SuperCowGame.RestartAfterLoseLife: hero.Refresh + safeposition,
     * full health, 3 s startharmlesstimer, projectiles cleared;
     * collected items and dead monsters are kept. */
    game->combo = game->jump_pickups = game->landed_combo = 0;
    game->praise_time = 0.0f;
    game->x = game->spawn_x;
    game->y = game->spawn_y;
    game->vx = 0.0f;
    game->vy = 0.0f;
    game->facing = 1;
    game->on_ground = 0;
    game->support_object = -1;
    game->on_liana = 0;
    game->liana_index = -1;
    game->regrab_delay = 0.0f;
    game->health = SC_PLAYER_MAX_HEALTH;
    game->hurt_timer = PLAYER_RESTART_GRACE;
    game->spark_time = 0.0f;
    game->megajump_timer = 0.0f;
    game->hypershoes_timer = 0.0f;
    game->shield_timer = 0.0f;
    memset(game->projectiles, 0, sizeof(game->projectiles));
}

static void hero_die(SCGame *game, int fell)
{
    /* CMainHero.Punish -> BT_DEATH / level bounds -> BT_DEATHFALL:
     * play the 2 s death animation first; SuperCowGame.PhysicGame
     * processes b_maindeath afterwards (finish_death). */
    if (game->death_timer > 0.0f) return;
    game->death_timer = PLAYER_DEATH_TIME;
    game->death_fall = fell;
    /* The world clock stops until respawn. Discard transient sparks. */
    memset(game->bursts, 0, sizeof(game->bursts));
    game->health = 0;
    game->vx = 0.0f;
    game->vy = 0.0f;
    if (fell) game->on_ground = 0;
    game->support_object = -1;
    game->sound_events |= SC_EVENT(HURT);
    game->life_event |= SC_LIFE_EVENT_DEATH;
}

static int punish_hero(SCGame *game, int damage)
{
    /* CMainHero.Punish: subtract hit points, 3 s of invulnerability; no
     * knock-back in the original.  Returns 1 when the hero died. */
    if (game->death_timer > 0.0f) return 0;
    if (game->hurt_timer > 0.0f || game->shield_timer > 0.0f) return 0;
    game->took_damage = 1;
    game->health -= damage;
    game->sound_events |= SC_EVENT(HURT);
    game->hurt_timer = PLAYER_HURT_TIME;
    if (game->health <= 0) {
        hero_die(game, 0);
        return 1;
    }
    return 0;
}

static void check_enemy_contact(SCGame *game, float prev_feet_y)
{
    int i;
    float player_top = game->y + SC_PLAYER_HEIGHT;
    for (i = 0; i < game->enemy_count; i++) {
        SCGameEnemy *enemy = &game->enemies[i];
        float half = enemy->width * 0.5f;
        float top = enemy->y + enemy->height;
        int overlaps;
        if (!enemy->alive) continue;
        if (enemy->underground) continue;
        /* CPersGoat.CheckAtaka extends bound_rect.y0 upward by 2. */
        if (enemy_is_type(enemy, 9, "goat")) top += 2.0f;
        float bottom = enemy->y;
        if (bottom < enemy->spawn_y && enemy_is_type(enemy, 1, "mole")) {
            bottom = enemy->spawn_y;
            if (top <= bottom) continue;
        }
        overlaps = game->x + SC_PLAYER_HALF_WIDTH > enemy->x - half &&
                   game->x - SC_PLAYER_HALF_WIDTH < enemy->x + half &&
                   game->y < top && player_top > bottom;
        if (!overlaps) continue;
        /* A long fall step may cross the whole shell and land on the
         * floor, where move_vertical already cleared the falling speed. */
        if ((game->vy < 0.0f && game->y >= (bottom + top) * 0.5f) ||
            (prev_feet_y >= top && (game->vy < 0.0f || game->on_ground))) {
            if (enemy->hurt_timer <= 0.0f && enemy->invuln_timer <= 0.0f) {
                /* Hedgehogs are spiky: only hypershoes let you stomp them
                 * (CMainHero.CheckAttackMonster, monsterID 6). */
                if (enemy->spiky && game->hypershoes_timer <= 0.0f) {
                    game->vy = ENEMY_STOMP_BOUNCE;
                    game->on_ground = 0;
                    game->support_object = -1;
                    continue;
                }
                game->combo++;
                /* One unit is 10 HP. Spines halve the doubled stomp,
                   and CPersProf.Punish always subtracts exactly 10. */
                int boosted = game->hypershoes_timer > 0 && !enemy->spiky &&
                              !enemy_is_type(enemy, 15, "prof");
                enemy->hp -= boosted ? 2 : 1;
                if (enemy->generation == 1) {
                    /* CPersPig returns before awarding the final hit. */
                    if (enemy->hp > 0) game->score += 1000;
                } else {
                    game->score += find_enemy_spec(enemy->name)->hit_score;
                }
                if (enemy->hp <= 0 && enemy_is_type(enemy, 7, "boss_pig") &&
                    enemy->generation == 0) {
                    /* CPersPig.Punish: the mother pig shrinks to 0.7x, heals
                       fully and a brother pig spawns beside her; only the
                       generation-1 pigs die for good. */
                    SCGameEnemy brother;
                    SCGameEnemy *nb;
                    int old_count = game->enemy_count;
                    game->sound_events |= SC_EVENT(THUNDER);
                    enemy->generation = 1;
                    enemy->hp = enemy->max_hp;
                    enemy->width *= 0.7f;
                    enemy->height *= 0.7f;
                    enemy->speed *= 0.77f;
                    enemy->hurt_timer = ENEMY_HURT_TIME;
                    enemy->invuln_timer = PLAYER_HURT_TIME;
                    enemy->behavior_state = 0;
                    brother = *enemy;
                    brother.direction = -enemy->direction;
                    brother.invuln_timer = PLAYER_HURT_TIME;
                    brother.hurt_timer = 0.0f;
                    nb = (SCGameEnemy *)realloc(game->enemies,
                        (size_t)(old_count + 1) * sizeof(*nb));
                    if (nb) {
                        game->enemies = nb;
                        game->enemies[old_count] = brother;
                        game->enemy_count = old_count + 1;
                    }
                } else if (enemy->hp <= 0) {
                    game->sound_events |= SC_EVENT(MONSTERDEATH);
                    enemy->alive = 0;
                    enemy->hurt_timer = 0.0f;
                    game->kills++;
                    /* Killing the boss opens the exit on task 5 levels
                     * (SuperCowGame: p_bossmonster.b_alive -> b_switchexit). */
                } else {
                    enemy->hurt_timer = ENEMY_HURT_TIME * 0.6f;
                    if (enemy->kind == SC_ENEMY_BOSS)
                        enemy->invuln_timer = PLAYER_HURT_TIME;
                }
                burst(game, game->x, game->y, 0x80eaff);
                game->sound_events |= SC_EVENT(KILL) | SC_EVENT(JUMP);
            }
            game->vy = ENEMY_STOMP_BOUNCE;
            game->on_ground = 0;
            game->support_object = -1;
            continue;
        }
        /* Boss contact damage follows the original CPers* classes:
           pig hurts only during its charge, goat's CheckAtaka hurts on
           contact unless physpunishtimer is active, and the Professor's
           CheckAtaka does not touch the hero at all (only his retorts). */
        if (enemy->kind == SC_ENEMY_BOSS) {
            if (enemy->invuln_timer > 0.0f) continue;
            if (enemy_is_type(enemy, 15, "prof")) continue;
            if (enemy_is_type(enemy, 7, "boss_pig") &&
                enemy->behavior_state != 1) continue;
        }
        if (enemy->attack_timer <= 0.0f &&
            (enemy_is_type(enemy, 2, "dog") ||
             enemy_is_type(enemy, 0, "snail") ||
             enemy_is_type(enemy, 12, "bug") ||
             enemy_is_type(enemy, 14, "flycatcher"))) {
            enemy->attack_timer = 0.6f;
            if (enemy_is_type(enemy, 14, "flycatcher"))
                game->sound_events |= SC_EVENT(FLYCATCHERBITE);
        }
        if (punish_hero(game, enemy->damage)) return; /* hero respawned */
    }
}

#define SOLID_BRIDGE    0x01u
#define SOLID_GARBAGE   0x02u
#define SOLID_ELEVATOR  0x04u
#define SOLID_DYNAMIC   0x08u
#define SOLID_COLS      256
#define SOLID_COL_SIZE  4.0f
#define SOLID_WORLD_X0  (-512.0f)

static inline int solid_entry_hits(const SCGame *game, const SCLevel *level,
                                   int k, float x, float y)
{
    int si = game->solid_ids[k];
    unsigned char f = game->solid_flags[k];
    const SCLevelObject *obj = &level->objects[si];
    SCGamePlatform *pl = &game->platforms[si];
    float x0, y0, x1, y1, left, right, bottom, top;
    if ((f & SOLID_GARBAGE) && pl->used) return 0;
    x0 = obj->rect[0] + pl->offset_x;
    y0 = obj->rect[1] + pl->offset_y;
    x1 = obj->rect[2] + pl->offset_x;
    y1 = obj->rect[3] + pl->offset_y;
    if (f & SOLID_ELEVATOR) {
        bottom = fminf(y0, y1);
        top = fmaxf(y0, y1);
        float ft = bottom + 1.7f;
        if (ft > top) ft = top;
        top = ft;
    } else if (f & SOLID_GARBAGE) {
        float inset = fminf(0.3f, fabsf(x1 - x0) * 0.25f);
        if (x0 > x1) inset = -inset;
        x0 += inset;
        x1 -= inset;
        if (y0 > y1) y0 -= fminf(1.0f, fabsf(y1 - y0) * 0.5f);
        else y1 -= fminf(1.0f, fabsf(y1 - y0) * 0.5f);
        bottom = fminf(y0, y1);
        top = fmaxf(y0, y1);
    } else {
        bottom = fminf(y0, y1);
        top = fmaxf(y0, y1);
    }
    left = fminf(x0, x1);
    right = fmaxf(x0, x1);
    if (f & SOLID_BRIDGE) { top -= 1.2f; bottom -= 1.2f; }
    return x >= left && x <= right && y >= bottom && y <= top;
}

/* Weapons.PhysicsBullets tests the bullet point against every non-TRANS
   obstacle, not the painted ground grid (which is scenery in real .lev
   levels). Synthetic grid-only test levels keep the old tile test.
   The candidate list is compacted at init and bucketed by X columns: a
   3000-object level only has a few hundred actual obstacles and bird2
   eggs can keep all 32 bullet slots alive, so scanning every object per
   bullet stalled the PSP-1000. */
static int projectile_hits_solid(const SCGame *game, const SCLevel *level,
                                 float x, float y)
{
    int i, limit;
    if (game->ground_grid_collision)
        return solid_at_point(level, x, y);
    if (game->solid_ids && game->solid_flags && game->platforms) {
        int k;
        if (game->proj_offsets && game->proj_ids &&
            x >= SOLID_WORLD_X0 &&
            x < SOLID_WORLD_X0 + SOLID_COLS * SOLID_COL_SIZE) {
            int col = (int)((x - SOLID_WORLD_X0) / SOLID_COL_SIZE);
            int begin = game->proj_offsets[col];
            int end = game->proj_offsets[col + 1];
            for (k = begin; k < end; ++k) {
                int s = game->proj_ids[k];
                if (solid_entry_hits(game, level, s, x, y)) return 1;
            }
            return 0;
        }
        for (k = 0; k < game->solid_count; ++k)
            if (solid_entry_hits(game, level, k, x, y)) return 1;
        return 0;
    }
    limit = level->object_count < game->object_count ?
            level->object_count : game->object_count;
    for (i = 0; i < limit; ++i) {
        const SCLevelObject *obj = &level->objects[i];
        float rect[4], left, right, top, bottom;
        if (!obj_role_has(game, obj, i, ROLE_PLATFORM, is_platform)) continue;
        if (is_garbage(obj->name) && garbage_collected(game, i)) continue;
        if (is_rotated_platform(obj)) continue;
        obstacle_rect(game, level, i, rect);
        left = fminf(rect[0], rect[2]);
        right = fmaxf(rect[0], rect[2]);
        bottom = fminf(rect[1], rect[3]);
        top = fmaxf(rect[1], rect[3]);
        if (!strcmp(obj->name, "bridge")) { top -= 1.2f; bottom -= 1.2f; }
        if (x < left || x > right || y < bottom || y > top) continue;
        return 1;
    }
    return 0;
}

/* Boss throws (harmful) and shaken fruit-tree bonuses. */
static void update_projectiles(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    for (i = 0; i < SC_MAX_PROJECTILES; i++) {
        SCProjectile *p = &game->projectiles[i];
        if (!p->active) continue;
        float previous_life = p->life;
        p->life += dt;
        if (p->kind == SC_PROJECTILE_FRUIT || p->kind == SC_PROJECTILE_COIN) {
            if (!p->resting) {
                p->vy -= 30.0f * dt;
                p->x += p->vx * dt;
                p->y += p->vy * dt;
                /* Like Bonus.endy, keep the target for the entire vertical
                   drop. Use the first simulated position for edge cases. */
                if (previous_life == 0.0f || p->vx != 0.0f) {
                    p->ground_y = -1.0e9f;
                    {
                        int n = game->platform_ids ? game->platform_count
                                                   : level->object_count;
                        for (int j = 0; j < n; j++) {
                            int oi = game->platform_ids ? game->platform_ids[j] : j;
                            const SCLevelObject *o = &level->objects[oi];
                            if (!game->platform_ids &&
                                (!obj_role_has(game, o, oi, ROLE_PLATFORM, is_platform) ||
                                 is_rotated_platform(o))) continue;
                            const float *r = o->rect;
                            if (p->x < fminf(r[0], r[2]) || p->x > fmaxf(r[0], r[2])) continue;
                            float t = fmaxf(r[1], r[3]);
                            if (t < p->y + 1.0f && t > p->ground_y) p->ground_y = t;
                        }
                    }
                }
                if ((p->ground_y > -1.0e8f && p->y <= p->ground_y + 0.6f) ||
                    projectile_hits_solid(game, level, p->x, p->y - 0.6f)) {
                    if (p->ground_y > -1.0e8f) p->y = p->ground_y + 0.6f;
                    p->resting = 1;
                    p->vy = 0.0f;
                    p->vx = 0.0f;
                    p->life = 0.0f;   /* rest timer starts */
                }
            }
            if (fabsf(game->x - p->x) < 1.3f &&
                game->y < p->y + 1.0f && game->y + SC_PLAYER_HEIGHT > p->y - 1.0f) {
                game->score += (p->kind == SC_PROJECTILE_COIN) ? 20 : 50;
                burst(game,p->x,p->y,0x68eaff);
                game->jump_pickups++;
                if (p->kind == SC_PROJECTILE_COIN) game->coins++;
                game->sound_events |= p->kind == SC_PROJECTILE_COIN ? SC_EVENT(COIN) : SC_EVENT(FRUIT_EAT);
                p->active = 0;
                continue;
            }
            if (p->kind == SC_PROJECTILE_COIN) {
                if (p->life > 6.0f || p->y < game->spawn_y - 90.0f) p->active = 0;
            } else if (p->life > 3.0f) p->active = 0;
            continue;
        }
        if (p->kind == SC_PROJECTILE_EGG) {
            /* Weapons.PhysicsBullets type EGG_BULLID: 0.24 units/frame
               horizontal, dir.y -= 0.01*physics_speed per frame (~18.18
               units/s^2 at 60 Hz). */
            p->vy -= 18.18f * dt;
            p->x += p->vx * dt;
            p->y += p->vy * dt;
            if (projectile_hits_solid(game, level, p->x, p->y) ||
                p->life > 3.5f) {
                p->active = 0;
                continue;
            }
            if (hero_punishable(game) &&
                p->x >= game->x - SC_PLAYER_HALF_WIDTH &&
                p->x <= game->x + SC_PLAYER_HALF_WIDTH &&
                p->y >= game->y &&
                p->y <= game->y + SC_PLAYER_HEIGHT) {
                punish_hero(game, 34);
                p->active = 0;
            }
            continue;
        }
        /* harmful throw: goat cabbage type 1 (0.02*physics_speed per
           frame = 36.36 u/s^2), professor retort type 4 (0.01 -> 18.18
           u/s^2); the mole stone keeps its existing tuning. */
        p->vy -= (p->kind == SC_PROJECTILE_STONE ? 12.0f :
                  p->kind == SC_PROJECTILE_RETORT ? 18.18f : GRAVITY) * dt;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (projectile_hits_solid(game, level, p->x, p->y) ||
            p->life > (p->kind == SC_PROJECTILE_STONE ? 34.0f/18.0f : 3.5f)) {
            p->active = 0;
            continue;
        }
        if (fabsf(game->x - p->x) < 1.0f &&
            game->y < p->y + 0.8f && game->y + SC_PLAYER_HEIGHT > p->y - 0.8f) {
            /* Weapons.AddBullet: power 34 for every monster bullet
               (frog, cabbage, egg, mole stone, professor retort). */
            punish_hero(game, 34);
            p->active = 0;
        }
    }
}

static float garbage_rand(SCGame *game);
static float garbage_srand(SCGame *game);
static void garbage_fx_add(SCGame *game, unsigned char sheet, unsigned char frame,
                           float x, float y, float vx, float vy,
                           float size0, float size1, float life,
                           float rot, float drot, float gravity,
                           float alpha0, float alpha1, unsigned int rgb);
static void cloud_fx_burst(SCGame *game, float x, float y, int tile, int count);

/* CCloudObj.Init links a storm cloud to the nearest objID 0 platform
 * (or objID 2 cloud) below its centre containing its x; only the
 * overlapping span can be struck. */
static void link_cloud(SCGame *game, const SCLevel *level, int index)
{
    const SCLevelObject *cloud = &level->objects[index];
    const float *r = cloud->rect;
    float cx = (r[0] + r[2]) * 0.5f, cy = (r[1] + r[3]) * 0.5f;
    const SCLevelObject *target = NULL;
    float target_top = -1e30f;
    int i;
    for (i = 0; i < level->object_count; ++i) {
        const SCLevelObject *o = &level->objects[i];
        const float *t = o->rect;
        float left = fminf(t[0], t[2]), right = fmaxf(t[0], t[2]);
        float top = fmaxf(t[1], t[3]);
        if (i == index || cx < left || cx > right || top > cy) continue;
        if (!is_cloud(o->name) && strncmp(o->name, "platform", 8) &&
            !is_ice(o->name)) continue;
        if (!target || top > target_top) { target = o; target_top = top; }
    }
    if (target) {
        SCLightning *bolt = &game->bolts[game->bolt_count++];
        const float *t = target->rect;
        bolt->layer = cloud->draw_layer;
        bolt->cloud_index = index;
        bolt->left = fmaxf(fminf(r[0], r[2]), fminf(t[0], t[2]));
        bolt->right = fminf(fmaxf(r[0], r[2]), fmaxf(t[0], t[2]));
        bolt->top = cy;
        bolt->top_x = cx;
        bolt->bottom = (fminf(t[1], t[3]) + fmaxf(t[1], t[3])) * 0.5f;
        bolt->x = bolt->left;
    }
}

static void update_clouds_and_trees(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    int limit = level->object_count < game->object_count ?
                level->object_count : game->object_count;
    for (i = 0; i < game->bolt_count; ++i) {
        SCLightning *bolt = &game->bolts[i];
        const SCLevelObject *cloud =
            (bolt->cloud_index >= 0 && bolt->cloud_index < level->object_count)
            ? &level->objects[bolt->cloud_index] : NULL;
        float prev = bolt->time;
        bolt->time += dt;
        if (bolt->time >= 1.3f) bolt->time -= 1.3f;
        if (bolt->time < 0.8f) continue;
        if (prev < 0.8f) {
            bolt->x = bolt->left + (bolt->right - bolt->left) *
                     ((float)bolt->step / 3.0f);
            {
                float sign = garbage_rand(game) < 0.5f ? -1.0f : 1.0f;
                float tx = bolt->x + sign * 1.5f * garbage_rand(game);
                if (tx < bolt->left) tx = bolt->left;
                if (tx > bolt->right) tx = bolt->right;
                bolt->top_x = tx;
            }
            bolt->step = (bolt->step + 1) % 4;
            if (cloud) {
                const float *r = cloud->rect;
                float cl = fminf(r[0], r[2]), cr = fmaxf(r[0], r[2]);
                float cb = fminf(r[1], r[3]), ct = fmaxf(r[1], r[3]);
                /* CCloudObj.b_offscreen: cloud rect expanded by 3 does
                   not touch the viewport.  The camera follows the hero;
                   18 x 11 units covers the 480x272 view plus margin. */
                if (cr + 3.0f >= game->x - 18.0f && cl - 3.0f <= game->x + 18.0f &&
                    ct + 3.0f >= game->y - 11.0f && cb - 3.0f <= game->y + 11.0f)
                    game->sound_events |= SC_EVENT(LIGHTNING);
            }
        }
        /* CCloudObj.Physics: rc = light2 + (0, hero_h/2), width =
           hero_width*0.6, height = hero_h; touch hero.bound_rect and
           hero.punishtime <= 0.  Port halves: half width = 1.0,
           so the overlap reach is (1.0 + 0.6) = 1.6. */
        if (fabsf(game->x - bolt->x) <= 1.6f * SC_PLAYER_HALF_WIDTH &&
            game->y <= bolt->bottom + SC_PLAYER_HEIGHT &&
            game->y + SC_PLAYER_HEIGHT >= bolt->bottom &&
            game->hurt_timer <= 0.0f && game->shield_timer <= 0.0f) {
            game->spark_time = 2.0f;
            punish_hero(game, 30);
        }
    }
    if (!game->platforms) return;
    {
        int k, n = game->cloudtree_ids ? game->cloudtree_count : limit;
        for (k = 0; k < n; k++) {
            int oi = game->cloudtree_ids ? game->cloudtree_ids[k] : k;
            const SCLevelObject *obj = &level->objects[oi];
            SCGamePlatform *pl = &game->platforms[oi];
            if (obj_role_has(game, obj, oi, ROLE_CLOUD, is_cloud)) {
                float left = fminf(obj->rect[0], obj->rect[2]);
                float right = fmaxf(obj->rect[0], obj->rect[2]);
                float bottom = fminf(obj->rect[1], obj->rect[3]);
                float top = fmaxf(obj->rect[1], obj->rect[3]);
                /* CCloudObj.Physics: while the feet are inside the raw
                   cloud rect, every fifth tick emits one puff unless the
                   hero is standing (BT_STAND). */
                if (game->x >= left && game->x <= right &&
                    game->y >= bottom && game->y <= top) {
                    int standing = game->on_ground && game->input_idle;
                    if (!standing && pl->cloud_tick == 0) {
                        int tile = !strcmp(obj->name, "cloud1") ? 0 : 1;
                        cloud_fx_burst(game, game->x, game->y, tile, 1);
                    }
                    pl->cloud_tick = (pl->cloud_tick + 1) % 5;
                }
            } else if (obj_role_has(game, obj, oi, ROLE_FRUIT, is_fruit_tree)) {
                if (pl->strike_time > 0.0f) pl->strike_time -= dt;
            }
        }
    }
}

/* Number of clouds whose raw rect touches the hero bound rect: each
   CCloudObj.Physics adds forcedmove (0, -0.02) per 60 Hz frame, applied
   to the hero on its next move. */
static int cloud_overlap_count(const SCGame *game, const SCLevel *level)
{
    int k, n = game->cloudtree_ids ? game->cloudtree_count :
                (level->object_count < game->object_count ?
                 level->object_count : game->object_count);
    int count = 0;
    for (k = 0; k < n; k++) {
        int oi = game->cloudtree_ids ? game->cloudtree_ids[k] : k;
        const SCLevelObject *obj = &level->objects[oi];
        float left, right, bottom, top;
        if (!obj_role_has(game, obj, oi, ROLE_CLOUD, is_cloud)) continue;
        left = fminf(obj->rect[0], obj->rect[2]);
        right = fmaxf(obj->rect[0], obj->rect[2]);
        bottom = fminf(obj->rect[1], obj->rect[3]);
        top = fmaxf(obj->rect[1], obj->rect[3]);
        if (game->x - SC_PLAYER_HALF_WIDTH < right &&
            game->x + SC_PLAYER_HALF_WIDTH > left &&
            game->y < top && game->y + SC_PLAYER_HEIGHT > bottom)
            count++;
    }
    return count;
}

int sc_game_enemy_count(const SCGame *game)
{
    return (game && game->enemies) ? game->enemy_count : 0;
}

const SCGameEnemy *sc_game_enemy(const SCGame *game, int index)
{
    if (!game || !game->enemies || index < 0 || index >= game->enemy_count)
        return NULL;
    return &game->enemies[index];
}

int sc_game_projectile_count(const SCGame *game)
{
    int i, n = 0;
    if (!game) return 0;
    for (i = 0; i < SC_MAX_PROJECTILES; i++)
        if (game->projectiles[i].active) n++;
    return n;
}

const SCProjectile *sc_game_projectile(const SCGame *game, int index)
{
    int i;
    if (!game || index < 0) return NULL;
    for (i = 0; i < SC_MAX_PROJECTILES; i++) {
        if (!game->projectiles[i].active) continue;
        if (index == 0) return &game->projectiles[i];
        index--;
    }
    return NULL;
}

static float garbage_rand(SCGame *game)
{
    unsigned int x = game->garbage_seed;
    if (!x) x = 0x2545f491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    game->garbage_seed = x;
    return (float)((x >> 8) & 0xffffu) / 65535.0f;
}

static float garbage_srand(SCGame *game)
{
    return garbage_rand(game) * 2.0f - 1.0f;
}

static SCGarbageFx *garbage_fx_alloc(SCGame *game)
{
    int i;
    for (i = 0; i < SC_MAX_GARBAGE_FX; ++i) {
        if (!game->garbage_fx[i].active) {
            game->next_garbage_fx = (unsigned char)((i + 1) % SC_MAX_GARBAGE_FX);
            return &game->garbage_fx[i];
        }
    }
    i = game->next_garbage_fx % SC_MAX_GARBAGE_FX;
    game->next_garbage_fx = (unsigned char)((i + 1) % SC_MAX_GARBAGE_FX);
    return &game->garbage_fx[i];
}

static void garbage_fx_add(SCGame *game, unsigned char sheet, unsigned char frame,
                           float x, float y, float vx, float vy,
                           float size0, float size1, float life,
                           float rot, float drot, float gravity,
                           float alpha0, float alpha1, unsigned int rgb)
{
    SCGarbageFx *p = garbage_fx_alloc(game);
    *p = (SCGarbageFx){
        .x = x, .y = y, .vx = vx, .vy = vy, .age = 0.0f, .life = life,
        .size0 = size0, .size1 = size1, .rot = rot, .drot = drot,
        .gravity = gravity, .alpha0 = alpha0, .alpha1 = alpha1,
        .rgb = rgb, .frame = frame, .sheet = sheet, .active = 1
    };
}

/* Particles.AddDynamicParticle(hero.position, 17, count, 22|43):
   puff texture tile 0 (cloud1) or 1 (cloud2) in effects.4444. */
static void cloud_fx_burst(SCGame *game, float x, float y, int tile, int count)
{
    int i;
    for (i = 0; i < count; ++i) {
        float size0 = 2.5f + garbage_rand(game) * 0.5f;
        garbage_fx_add(game, 1, (unsigned char)(tile & 1),
                       x + garbage_srand(game) * 0.5f,
                       y + garbage_srand(game) * 0.5f,
                       garbage_srand(game) * 1.0f,
                       2.0f + garbage_rand(game) * 2.0f,
                       size0, size0 * 0.5f, 1.5f,
                       garbage_srand(game) * 3.14159265f,
                       garbage_srand(game) * 1.7453293f,
                       -2.5f, 1.0f, 0.0f, 0xffffffu);
    }
}

/* CLevelObj.DrawGarbage: 1 - |(1-n)^2 * cos(4*pi*n^3)|. */
static float garbage_growth(float age)
{
    float t = age < 1.0f ? age : 1.0f;
    if (t < 0.0f) t = 0.0f;
    return 1.0f - fabsf((1.0f - t) * (1.0f - t) *
                        cosf(12.5663706f * t * t * t));
}

static void garbage_begin_crush(SCGame *game, const SCLevelObject *obj,
                                int subtype, int index)
{
    float l = fminf(obj->rect[0], obj->rect[2]);
    float r = fmaxf(obj->rect[0], obj->rect[2]);
    float b = fminf(obj->rect[1], obj->rect[3]);
    float t = fmaxf(obj->rect[1], obj->rect[3]);
    float cx = (l + r) * 0.5f, cy = (b + t) * 0.5f;
    float w = r - l, h = t - b;
    int amount = subtype == 0 ? 7 : 10;
    int i;

    /* Particles.AddDynamicParticle(pos - (rand(w/2), h/2), 3, 7|10). */
    {
        float px = cx - garbage_srand(game) * (w * 0.5f);
        float py = cy - h * 0.5f;
        for (i = 0; i < amount; ++i) {
            float size0 = 1.0f + garbage_rand(game) * 0.5f;
            garbage_fx_add(game, 0, 0, px, py,
                           garbage_srand(game) * 4.0f,
                           garbage_srand(game) * 2.0f,
                           size0, size0 + 1.0f, 0.75f,
                           garbage_rand(game) * 6.2831853f,
                           garbage_srand(game) * 17.0f, 0.0f,
                           0.5f, 0.0f, 0xffffffu);
        }
    }
    /* AddScore(position, 50): floating "+50" text (0.7 -> 0.35 world size,
       1300 ms, rising at 6..8 u/s with -5 u/s^2, drifting +-2 u/s). */
    {
        SCScorePopup *sp = &game->score_popups[game->next_score_popup];
        game->next_score_popup =
            (unsigned char)((game->next_score_popup + 1) % SC_SCORE_POPUPS);
        *sp = (SCScorePopup){
            cx, cy, garbage_srand(game) * 2.0f,
            6.0f + garbage_rand(game) * 2.0f,
            0.0f, 1.3f, 50, 1
        };
    }
    (void)index;
}

static void garbage_emit_petals(SCGame *game, const SCLevelObject *obj,
                                int index, int subtype, float num4)
{
    float l = fminf(obj->rect[0], obj->rect[2]);
    float r = fmaxf(obj->rect[0], obj->rect[2]);
    float b = fminf(obj->rect[1], obj->rect[3]);
    float t = fmaxf(obj->rect[1], obj->rect[3]);
    float cx = (l + r) * 0.5f, cy = (b + t) * 0.5f;
    float w = r - l, h = t - b;
    int i;

    for (i = 0; i < 2; ++i) {
        float x = cx + garbage_srand(game) * (w * 0.5f);
        float y = cy + h * (num4 - 0.6f);
        if (subtype < 2) {
            /* types 7/8: petals shrink from 0.6..0.7 to 0, lifetime 1.5 s,
               gravity -5 u/s^2. */
            float size0 = 0.6f + garbage_rand(game) * 0.1f;
            garbage_fx_add(game, 0, (unsigned char)(1 + subtype), x, y,
                           garbage_srand(game) * 2.0f,
                           3.0f + garbage_rand(game) * 1.0f,
                           size0, 0.0f, 1.5f,
                           garbage_rand(game) * 6.2831853f,
                           garbage_srand(game) * 17.0f, -5.0f,
                           1.0f, 1.0f, 0xffffffu);
        } else {
            /* type 9 (box/tomato): coloured constant-size petals fading
               out, faster launch, gravity -7.5 u/s^2. */
            float size0 = 0.8f + garbage_rand(game) * 0.8f;
            unsigned int rgb =
                ((unsigned int)(255.0f * garbage_rand(game)) << 16) |
                ((unsigned int)(255.0f * garbage_rand(game)) << 8) |
                 (unsigned int)(255.0f * garbage_rand(game));
            garbage_fx_add(game, 0, 3, x + garbage_srand(game), y,
                           garbage_srand(game) * 2.0f,
                           4.0f + garbage_rand(game) * 3.0f,
                           size0, size0, 1.5f,
                           garbage_rand(game) * 6.2831853f,
                           garbage_srand(game) * 17.0f, -7.5f,
                           1.0f, 0.0f, rgb);
        }
    }
    (void)index;
}

static void update_garbage_effects(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    if (!game) return;
    if (game->platforms && game->garbage_ids) {
        for (i = 0; i < game->garbage_count; ++i) {
            int idx = game->garbage_ids[i];
            SCGamePlatform *pl = &game->platforms[idx];
            float prev, next;
            if (!pl->used || pl->obj_time <= 0.0f) continue;
            prev = pl->obj_time;
            if (prev >= 1.0f) continue;
            next = prev + dt;
            if (next > 1.0f) next = 1.0f;
            pl->obj_time = next;
            /* DrawGarbage emits two petals around 0.1, 0.2, 0.3, 0.4 s. */
            if (prev < 0.5f && next <= 0.5f) {
                int a = (int)(prev * 10.0f);
                int b = (int)(next * 10.0f);
                int step;
                const SCLevelObject *obj = &level->objects[idx];
                int subtype = sc_game_garbage_subtype(obj->name);
                float raw = garbage_growth(prev);
                float fx2 = subtype == 0 ?
                            1.0f + 0.5f * sc_garbage_rand(idx, 3) : 1.5f;
                float num4 = raw * (fx2 / 1.5f);
                for (step = a + 1; step <= b && step <= 4; ++step)
                    if (subtype >= 0)
                        garbage_emit_petals(game, obj, idx, subtype, num4);
            }
        }
    }
    for (i = 0; i < SC_MAX_GARBAGE_FX; ++i) {
        SCGarbageFx *p = &game->garbage_fx[i];
        if (!p->active) continue;
        p->age += dt;
        if (p->age >= p->life) { p->active = 0; continue; }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->vy += p->gravity * dt;
        p->rot += p->drot * dt;
    }
    for (i = 0; i < SC_SCORE_POPUPS; ++i) {
        SCScorePopup *p = &game->score_popups[i];
        if (!p->active) continue;
        p->age += dt;
        if (p->age >= p->life) { p->active = 0; continue; }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->vy -= 5.0f * dt;
    }
}

static void collect_garbage(SCGame *game, const SCLevel *level, int index)
{
    SCGamePlatform *pl;
    if (!game->platforms || index < 0 || index >= game->object_count) return;
    pl = &game->platforms[index];
    if (pl->used) return;
    pl->used = 1;
    pl->obj_time = 0.001f;              /* 1 ms: DrawGarbage bloom starts */
    if (game->collected) game->collected[index] = 1;
    game->garbage++;
    game->score += 50;                  /* DrawGarbage: AddScore(position, 50) */
    {
        int subtype = sc_game_garbage_subtype(level->objects[index].name);
        game->sound_events |= subtype == 1 ? SC_EVENT(BAG) : SC_EVENT(GARBAGE);
        garbage_begin_crush(game, &level->objects[index], subtype, index);
    }
}

float sc_blade_extension(const SCGamePlatform *state)
{
    return sinf(SC_PI * state->strike_time / GUILLOTINE_STRIKE_TIME);
}

static void update_guillotines(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    int limit = level->object_count < game->object_count ?
                level->object_count : game->object_count;
    if (!game->platforms) return;
    {
    int k, n = game->guillotine_ids ? game->guillotine_count : limit;
    for (k = 0; k < n; k++) {
        int i2 = game->guillotine_ids ? game->guillotine_ids[k] : k;
        const SCLevelObject *obj = &level->objects[i2];
        SCGamePlatform *pl = &game->platforms[i2];
        float left, right, top, bottom, width, period, t, blade_bottom;
        if (!game->guillotine_ids &&
            !obj_role_has(game, obj, i2, ROLE_GUILLOTINE, is_guillotine)) continue;
        (void)i;
        /* CGuillotineObj.Init: digits-only parse ("1.5" -> 15 s). */
        period = parse_seconds_digits(obj->extra, 1.0f);
        if (!isfinite(period) || period <= 0.0f)
            period = 1.0f;
        if (pl->strike_time > 0.0f) {
            /* The blade sweeps down and back up over 0.7 s and only hurts
             * while it is on the way (CGuillotineObj.Physics).  The cycle
             * timer is frozen while the blade moves, like the original. */
            pl->strike_time += dt;
            t = pl->strike_time / GUILLOTINE_STRIKE_TIME;
            if (t >= 1.0f) {
                pl->strike_time = 0.0f;
            } else {
                float strike[4];
                left = fminf(obj->rect[0], obj->rect[2]);
                right = fmaxf(obj->rect[0], obj->rect[2]);
                top = fmaxf(obj->rect[1], obj->rect[3]);
                bottom = fminf(obj->rect[1], obj->rect[3]);
                width = right - left;
                left += width * 0.2f;
                right -= width * 0.2f;
                blade_bottom = top - (top - bottom) * sc_blade_extension(pl);
                strike[0] = left;
                strike[2] = right;
                strike[1] = top;
                strike[3] = blade_bottom;
                if (rect_overlaps_player(game, strike))
                    punish_hero(game, GUILLOTINE_DAMAGE);
            }
        } else {
            pl->obj_time += dt;
            if (pl->obj_time > period) {
                pl->obj_time = 0.0f;
                pl->strike_time = 0.001f;
            }
        }
    }
    }
}

static void update_task(SCGame *game)
{
    int done = 0;
    switch (game->level_task) {
    case SC_TASK_NONE:
        done = 1;
        break;
    case SC_TASK_KEYS:
        done = game->keys >= game->keys_total;
        break;
    case SC_TASK_MONSTERS:
        done = game->kills >= game->monster_total;
        break;
    case SC_TASK_GEMS:
        done = game->gems >= game->gem_total;
        break;
    case SC_TASK_GARBAGE:
        done = game->garbage >= game->garbage_total;
        break;
    case SC_TASK_BOSS: {
        int i, boss_present = 0, boss_alive = 0;
        for (i = 0; i < game->enemy_count; i++)
            if (game->enemies[i].kind == SC_ENEMY_BOSS) {
                boss_present = 1;
                if (game->enemies[i].alive) boss_alive = 1;
            }
        done = boss_present && !boss_alive;
        break;
    }
    default:
        done = 0;   /* unknown task id: fail closed, exit stays shut */
        break;
    }
    if (done && !game->exit_open) {
        game->exit_open = 1;
        game->sound_events |= SC_EVENT(TASK);
    }
}

static void collect_and_check_exit(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    int object_limit = level->object_count < game->object_count ?
                       level->object_count : game->object_count;
    int k, n = game->interactive_ids ? game->interactive_count : object_limit;
    for (k = 0; k < n; k++) {
        const SCLevelObject *obj;
        const char *name;
        int touched;
        int collected_already;
        if (game->interactive_ids && game->interactive_info) {
            const SCInteractiveInfo *inf = &game->interactive_info[k];
            if (!inf->always &&
                (inf->x1 < game->x - SC_PLAYER_HALF_WIDTH - 1.0f ||
                 inf->x0 > game->x + SC_PLAYER_HALF_WIDTH + 1.0f ||
                 inf->y1 < game->y - 1.0f ||
                 inf->y0 > game->y + SC_PLAYER_HEIGHT + 1.0f))
                continue;
        }
        i = game->interactive_ids ? game->interactive_ids[k] : k;
        obj = &level->objects[i];
        name = obj->name;
        collected_already = game->collected && game->collected[i];
        /* Inert here (decor/platforms/enemies/...): every dispatch
           below is name-gated on interactive kinds only, so skipping
           preserves behavior and the old ~9-predicate chain. */
        if (!game->interactive_ids &&
            game->obj_role && !(game->obj_role[i] & ROLE_INTERACTIVE)) continue;
        if (!object_in_play(obj)) continue;
        /* Coins have no timer or proximity logic. Reject distant coins
           before the full overlap test and hazard name dispatch. */
        if (name[0] == 'c' && is_coin(name)) {
            float l = game->x - SC_PLAYER_HALF_WIDTH, r = game->x + SC_PLAYER_HALF_WIDTH;
            if (collected_already || (obj->rect[0] <= l && obj->rect[2] <= l) ||
                (obj->rect[0] >= r && obj->rect[2] >= r)) continue;
        }
        touched = rect_overlaps_player(game, obj->rect);
        if (!strcmp(name, "tablet")) {
            if (touched && obj->extra[0]) {
                if (game->tip_object != i || game->tip_time <= 0)
                    game->sound_events |= SC_EVENT(TIP);
                game->tip_object = i;
                game->tip_time = 4.0f;
            }
            continue;
        }
        if (is_secret(name)) {
            if (game->platforms && !game->platforms[i].used && touched) {
                game->platforms[i].used = 1;
                game->secrets++;
                game->secret_time = 3.0f; /* CLevelObj secretfound event */
                game->sound_events |= SC_EVENT(SECRET);
            }
            continue;
        }
        if (is_garbage(name)) {
            float core[4];
            obstacle_rect(game, level, i, core);
            touched = rect_overlaps_player(game, core);
            /* Only stomping collects the trash (CMainHero: BT_FALL touch). */
            if (!garbage_collected(game, i) && touched &&
                !game->on_ground && game->vy < 0.0f) {
                collect_garbage(game, level, i);
                game->vy = (game->megajump_timer > 0.0f) ?
                           GARBAGE_BOUNCE_MEGA : GARBAGE_BOUNCE;
            }
            continue;
        }
        if (is_exit(name)) {
            float cx = (obj->rect[0] + obj->rect[2]) * 0.5f;
            float cy = (obj->rect[1] + obj->rect[3]) * 0.5f - 1.0f;
            float w = fabsf(obj->rect[2] - obj->rect[0]) * 0.2f;
            float h = fabsf(obj->rect[3] - obj->rect[1]);
            /* CLevelObj.DrawExit plays once when the open exit comes into view. */
            if (game->exit_open && !game->exit_sound_played &&
                fabsf(cx - game->x) < 18 && fabsf(cy - game->y) < 12) {
                game->sound_events |= SC_EVENT(OPENEXIT);
                game->exit_sound_played = 1;
            }
            if (touched) game->reached_exit = 1;
            /* Original: the feet must stand inside the shrunk exit box and
             * the hero must be idle on the ground (BT_STAND) with the exit
             * switched on by the level task. */
            if (!game->won && game->exit_open && game->on_ground &&
                game->input_idle &&
                game->x >= cx - w && game->x <= cx + w &&
                game->y >= cy - h * 0.5f && game->y <= cy + h * 0.5f) {
                game->won = 1;
                game->sound_events |= SC_EVENT(APPLAUSE);
            }
            continue;
        }
        if (is_reset_hazard(name)) {
            if (feet_in_rect(game, obj->rect)) {
                hero_die(game, 1);
                return;
            }
            continue;
        }
        if (is_fire_hazard(name)) {
            if (game->platforms && game->platforms[i].obj_time > 0) {
                game->platforms[i].obj_time += dt;
                if (game->platforms[i].obj_time >= 1.2f) game->platforms[i].obj_time = 0;
            }
            if (feet_in_rect(game, obj->rect)) {
                if (!strcmp(name, "rake") && game->hurt_timer <= 0 && game->shield_timer <= 0) {
                    if (game->platforms) game->platforms[i].obj_time = 0.001f;
                    game->sound_events |= SC_EVENT(RAKE);
                }
                punish_hero(game, 25);
            }
            continue;
        }
        if (is_spike_hazard(name)) {
            if (feet_in_rect(game, obj->rect)) punish_hero(game, 110);
            continue;
        }
        if (is_guillotine(name)) continue;    /* handled in update_guillotines */
        if (is_checkpoint(name)) {
            if (game->platforms && game->platforms[i].used)
                game->platforms[i].obj_time += dt;
            if (game->platforms && !game->platforms[i].used && touched) {
                burst(game,game->x,game->y+2,0xffff80);
                game->checkpoint_time = 2.0f;
                /* safeposition = left edge of the checkpoint, at its bottom */
                game->platforms[i].used = 1;
                game->spawn_x = fminf(obj->rect[0], obj->rect[2]);
                game->spawn_y = fminf(obj->rect[1], obj->rect[3]);
                if (!strcmp(name, "checkpoint")) game->sound_events |= SC_EVENT(CHECKPOINT);
                game->sound_events |= SC_EVENT(CHECKPOINT2);
            }
            continue;
        }
        if (is_toilet(name)) {
            /* objID 16 easter egg: the cow sits on the toilet and scores.
             * The original triggers on the seat trigger-zone with the hero's
             * feet point; standing on top of the bowl counts. */
            if (feet_in_rect(game, obj->rect) && game->platforms && !game->won) {
                SCGamePlatform *pl = &game->platforms[i];
                pl->obj_time += dt;
                if (pl->obj_time >= TOILET_REWARD_TIME &&
                    pl->toilet_rewards < TOILET_REWARD_MAX) {
                    pl->obj_time = 0.0f;
                    pl->toilet_rewards++;
                    game->score += TOILET_REWARD;
                }
            }
            continue;
        }
        if (!touched || collected_already) continue;

        SCGamePlatform *pl = game->platforms ? &game->platforms[i] : NULL;
        int repeat = pl && pl->reanimated; /* CBonusObj.mReanimated */
        if (is_coin(name)) {
            if (game->collected) game->collected[i] = 1;
            if (!repeat) {
                game->coins++;
                /* Bonus.AddScoreFromBonus: coin1=20, coin2=30, coin3=50. */
                if (name[4] == '2') game->score += 30;
                else if (name[4] == '3') game->score += 50;
                else game->score += 20;
            }
            game->sound_events |= name[4] == '3' ? SC_EVENT(COIN3) :
                                  name[4] == '2' ? SC_EVENT(COIN2) : SC_EVENT(COIN);
        } else if (is_gem(name)) {
            if (game->collected) game->collected[i] = 1;
            if (!repeat) {
                game->gems++;
                /* gem1=350, gem2=300, gem3=250, other treasure 200. */
                if (strncmp(name, "gem", 3) == 0 && name[3] >= '1' && name[3] <= '3')
                    game->score += 350 - 50 * (name[3] - '1');
                else
                    game->score += 200;
            }
            game->sound_events |= !strncmp(name, "gem", 3) ? SC_EVENT(GEM) : SC_EVENT(TREASURE);
        } else if (strcmp(name, "aid") == 0 || strcmp(name, "pack") == 0) {
            /* aid heals 30 HP, pack (kefir) 15 HP; both are consumed on touch
             * and pay 10 points per healed point (CBonusObj.Physics). */
            int heal = (name[0] == 'a') ? 30 : 15;
            int before = game->health;
            if (game->collected) game->collected[i] = 1;
            game->health += heal;
            if (game->health > SC_PLAYER_MAX_HEALTH)
                game->health = SC_PLAYER_MAX_HEALTH;
            if (!repeat)
                game->score += 50 + (game->health - before) * 10;
            game->sound_events |= name[0] == 'a' ? SC_EVENT(HEALTH) : SC_EVENT(KEFIR);
        } else if (strcmp(name, "life") == 0) {
            if (game->collected) game->collected[i] = 1;
            game->lives++;
            game->health = SC_PLAYER_MAX_HEALTH;
            if (!repeat) game->score += 50;
            game->sound_events |= SC_EVENT(LIFE);
        } else if (strcmp(name, "key") == 0) {
            if (game->collected) game->collected[i] = 1;
            game->keys++;
            if (!repeat) game->score += 50;
            game->sound_events |= SC_EVENT(KEY);
        } else if (strcmp(name, "megajump") == 0) {
            if (game->collected) game->collected[i] = 1;
            game->megajump_timer += POWERUP_TIME;
            if (game->megajump_timer > POWERUP_TIME_MAX)
                game->megajump_timer = POWERUP_TIME_MAX;
            if (!repeat) game->score += 50;
            game->sound_events |= SC_EVENT(MEGAJUMP);
        } else if (strcmp(name, "horseshoe") == 0) {
            if (game->collected) game->collected[i] = 1;
            game->hypershoes_timer += POWERUP_TIME;
            if (game->hypershoes_timer > POWERUP_TIME_MAX)
                game->hypershoes_timer = POWERUP_TIME_MAX;
            if (!repeat) game->score += 50;
            game->sound_events |= SC_EVENT(SHOE);
        } else if (strcmp(name, "firmness") == 0) {
            if (game->collected) game->collected[i] = 1;
            game->shield_timer += POWERUP_TIME;
            if (game->shield_timer > POWERUP_TIME_MAX)
                game->shield_timer = POWERUP_TIME_MAX;
            if (!repeat) game->score += 50;
            game->sound_events |= SC_EVENT(SHIELD);
        } else {
            continue;
        }
        if (pl && pl->reanimate_time > 0.0f)
            pl->reanimate_timer = pl->reanimate_time;
        burst(game,(obj->rect[0]+obj->rect[2])*0.5f,(obj->rect[1]+obj->rect[3])*0.5f,
              is_coin(name) ? 0x47eaff : 0xffeaae);
        game->jump_pickups++;
    }
}

/* CBonusObj.Physics: a collected bonus with reanimation_time > 0 stays
   hidden for that long, then reappears (mReanimated suppresses score). */
static void update_reanimating_bonuses(SCGame *game, const SCLevel *level, float dt)
{
    int i;
    int limit;
    if (!game->platforms || !game->collected) return;
    limit = level->object_count < game->object_count ?
            level->object_count : game->object_count;
    {
        int k, n = game->bonus_ids ? game->bonus_count : limit;
        for (k = 0; k < n; ++k) {
            int i2 = game->bonus_ids ? game->bonus_ids[k] : k;
            SCGamePlatform *pl = &game->platforms[i2];
            if (pl->reanimate_timer <= 0.0f) continue;
            pl->reanimate_timer -= dt;
            if (pl->reanimate_timer > 0.0f) continue;
            pl->reanimate_timer = 0.0f;
            pl->reanimated = 1;
            game->collected[i2] = 0;
        }
    }
    (void)i;
}

static void include_surface(SCGame *g, float left, float right, float height)
{
    g->bounds.left = fminf(g->bounds.left, left);
    g->bounds.right = fmaxf(g->bounds.right, right);
    g->bounds.bottom = fminf(g->bounds.bottom, height);
    g->bounds.top = fmaxf(g->bounds.top, height);
}

/* SuperCowGame computes these limits once from collision geometry.
   The painted ground and distant scenery can extend far beyond play. */
static void measure_bounds(SCGame *g, const SCLevel *level)
{
    g->bounds.left = g->bounds.bottom = 1e9f;
    g->bounds.right = g->bounds.top = -1e9f;
    for (int i = 0; i < g->object_count; ++i) {
        if (!(g->obj_role[i] & (ROLE_PLATFORM | ROLE_TRIANGLE))) continue;
        const SCLevelObject *o = &level->objects[i];
        float r[4];
        obstacle_rect(g, level, i, r);
        float left = fminf(r[0], r[2]), right = fmaxf(r[0], r[2]);
        float top = fmaxf(r[1], r[3]);
        if (!strcmp(o->name, "bridge")) top -= 1.2f;
        include_surface(g, left, right, top);
        if (is_dynamic_platform(o->name)) {
            float half = (right - left) * 0.5f;
            include_surface(g, o->end_pos[0] - half, o->end_pos[0] + half,
                            o->end_pos[1] + fabsf(r[1] - r[3]) * 0.5f);
        }
    }
    if (g->ground_grid_collision) {
        for (int x = 0; x < SC_LEVEL_W; x++)
            for (int y = 0; y < SC_LEVEL_H; y++)
                if (solid_at(level, x, y) && !solid_at(level, x, y + 1))
                    include_surface(g, (x-128)*TILE_SIZE, (x-127)*TILE_SIZE, (y-32)*TILE_SIZE);
    }
    if (g->bounds.left > g->bounds.right)
        include_surface(g, g->start_x - 20, g->start_x + 20, g->start_y);
    g->bounds.top = fmaxf(g->bounds.top, g->bounds.bottom + 20);
}

int sc_game_init(SCGame *game, const SCLevel *level)
{
    int i, has_start = 0;
    if (!game || !level) return -1;
    /* Callers that re-init a used SCGame must sc_game_free() it first
       (main.c does; the struct may hold uninitialized pointers here). */
    memset(game, 0, sizeof(*game));
    game->facing = 1;
    game->lives = SC_INITIAL_LIVES;
    game->support_object = -1;
    game->object_count = level->object_count;
    game->level_task = level->task;
    if (game->object_count > 0) {
        int storms = 0;
        for (i = 0; i < game->object_count; ++i)
            if (!strcmp(level->objects[i].name, "cloud1")) ++storms;
        if (storms) {
            game->bolts = calloc((size_t)storms, sizeof(*game->bolts));
            if (!game->bolts) return -1;
        }
        game->collected = (unsigned char *)calloc((size_t)game->object_count, 1);
        game->platforms = (SCGamePlatform *)calloc((size_t)game->object_count,
                                                    sizeof(*game->platforms));
        game->obj_role = (unsigned char *)calloc((size_t)game->object_count, 1);
        game->solid_ids = (short *)calloc((size_t)game->object_count,
                                          sizeof(*game->solid_ids));
        game->solid_flags = (unsigned char *)calloc((size_t)game->object_count, 1);
        if (!game->collected || !game->platforms || !game->obj_role ||
            !game->solid_ids || !game->solid_flags) {
            sc_game_free(game);
            return -1;
        }
        /*
         * In the original game the tile grid (Ground.ar_ground) is only a
         * painted background layer: the hero collides with ar_obstacles,
         * built from rigid/semirigid/platform/triangle objects
         * (CMainHero.CheckForObstactle). Real .lev files contain those
         * objects, so the grid must NOT become a floor - otherwise the cow
         * climbs onto the top of the stone wall. Hand-made test levels have
         * no such objects, so they keep the old grid-based collision.
         */
        game->ground_grid_collision = 1;
        for (i = 0; i < game->object_count; i++) {
            const char *n = level->objects[i].name;
            if (!object_in_play(&level->objects[i])) continue;
            if (strncmp(n, "semirigid", 9) == 0 ||
                strcmp(n, "triangle") == 0 ||
                strncmp(n, "platform", 8) == 0 ||
                strncmp(n, "trampo", 6) == 0 ||
                strcmp(n, "bridge") == 0 ||
                is_dynamic_platform(n) || is_ice(n)) {
                game->ground_grid_collision = 0;
                break;
            }
        }
        for (i = 0; i < game->object_count; i++) {
            const SCLevelObject *obj = &level->objects[i];
            SCGamePlatform *platform = &game->platforms[i];
            unsigned char role = 0;
            if (!object_in_play(obj)) {
                game->obj_role[i] = 0;
                continue;
            }
            if (is_rigid_block(obj->name)) role |= ROLE_RIGID;
            if (is_platform(obj->name)) role |= ROLE_PLATFORM;
            if (is_triangle_name(obj->name)) role |= ROLE_TRIANGLE;
            if (is_liana(obj->name)) role |= ROLE_LIANA;
            if (is_fruit_tree(obj->name)) role |= ROLE_FRUIT;
            if (is_cloud(obj->name)) role |= ROLE_CLOUD;
            if (is_guillotine(obj->name)) role |= ROLE_GUILLOTINE;
            if (is_interactive_name(obj->name)) role |= ROLE_INTERACTIVE;
            game->obj_role[i] = role;
            if ((role & ROLE_PLATFORM) && !is_rotated_platform(obj) &&
                game->solid_count < game->object_count) {
                unsigned char sf = 0;
                if (!strcmp(obj->name, "bridge")) sf |= SOLID_BRIDGE;
                if (is_garbage(obj->name)) sf |= SOLID_GARBAGE;
                if (!strncmp(obj->name, "elevator", 8)) sf |= SOLID_ELEVATOR;
                if (is_dynamic_platform(obj->name)) sf |= SOLID_DYNAMIC;
                game->solid_ids[game->solid_count] = (short)i;
                game->solid_flags[game->solid_count] = sf;
                game->solid_count++;
            }
            if ((role & ROLE_CLOUD) && !strcmp(obj->name, "cloud1"))
                link_cloud(game, level, i);
            if (is_dynamic_platform(obj->name)) {
                float start_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
                float start_y = (obj->rect[1] + obj->rect[3]) * 0.5f;
                float dx = obj->end_pos[0] - start_x;
                float dy = obj->end_pos[1] - start_y;
                float distance = sqrtf(dx * dx + dy * dy);
                float speed = parse_dynamic_speed(obj->extra);
                if (distance > 0.001f && isfinite(distance) && isfinite(speed)) {
                    if (speed < 0.0f) speed = 0.0f;
                    if (speed > 20.0f) speed = 20.0f;
                    if (speed > 0.0f) {
                        platform->moving = 1;
                        platform->direction = 1.0f;
                        platform->speed = speed * 3.0f;
                        platform->activate_on_touch = strchr(obj->extra, 's') != NULL;
                        platform->active = !platform->activate_on_touch;
                        platform->start_active = platform->active;
                    }
                }
            }
            if (is_bonus_object(obj->name) && obj->extra[0]) {
                char *end;
                float delay = strtof(obj->extra, &end);
                if (end != obj->extra && isfinite(delay) && delay > 0.0f)
                    platform->reanimate_time = delay;
            }
            /* Secrets are never drawn in the original - hide them from the
             * renderer from the start, detection uses platforms[i].used. */
            if (is_secret(obj->name)) {
                platform->hidden = 1;
                if (game->collected) game->collected[i] = 1;
            }
        }
        /* Build compact per-role index lists once.  Every per-frame
           update loop below uses these instead of scanning all level
           objects / the whole platform array. */
        {
            int c_rigid = 0, c_plat = 0, c_tri = 0, c_inter = 0;
            int c_cloudtree = 0, c_fruit = 0, c_guil = 0, c_liana = 0;
            int c_bonus = 0, c_moving = 0, c_tramp = 0, c_garbage = 0;
            int w_rigid = 0, w_plat = 0, w_tri = 0, w_inter = 0;
            int w_cloudtree = 0, w_fruit = 0, w_guil = 0, w_liana = 0;
            int w_bonus = 0, w_moving = 0, w_tramp = 0, w_garbage = 0;
            for (i = 0; i < game->object_count; i++) {
                const SCLevelObject *obj = &level->objects[i];
                const SCGamePlatform *pl = &game->platforms[i];
                unsigned char role = game->obj_role[i];
                if (role & ROLE_RIGID) c_rigid++;
                if ((role & ROLE_PLATFORM) && !is_rotated_platform(obj)) c_plat++;
                if (role & ROLE_TRIANGLE) c_tri++;
                if (role & ROLE_INTERACTIVE) c_inter++;
                if (role && is_garbage(obj->name)) c_garbage++;
                if (role & (ROLE_CLOUD | ROLE_FRUIT)) c_cloudtree++;
                if (role & ROLE_FRUIT) c_fruit++;
                if (role & ROLE_GUILLOTINE) c_guil++;
                if (role & ROLE_LIANA) c_liana++;
                if (pl->reanimate_time > 0.0f) c_bonus++;
                if (pl->moving) c_moving++;
                if ((role & ROLE_PLATFORM) && is_trampoline(obj->name)) c_tramp++;
            }
#define SC_ALLOC_ID_LIST(field, count) do { \
                if ((count) > 0) { \
                    game->field = (short *)malloc((size_t)(count) * sizeof(short)); \
                    if (!game->field) { sc_game_free(game); return -1; } \
                } \
            } while (0)
            SC_ALLOC_ID_LIST(rigid_ids, c_rigid);
            SC_ALLOC_ID_LIST(platform_ids, c_plat);
            SC_ALLOC_ID_LIST(triangle_ids, c_tri);
            SC_ALLOC_ID_LIST(interactive_ids, c_inter);
            if (c_inter > 0) {
                game->interactive_info = (SCInteractiveInfo *)calloc(
                    (size_t)c_inter, sizeof(*game->interactive_info));
                if (!game->interactive_info) { sc_game_free(game); return -1; }
            }
            SC_ALLOC_ID_LIST(cloudtree_ids, c_cloudtree);
            SC_ALLOC_ID_LIST(fruit_ids, c_fruit);
            SC_ALLOC_ID_LIST(guillotine_ids, c_guil);
            SC_ALLOC_ID_LIST(liana_ids, c_liana);
            SC_ALLOC_ID_LIST(bonus_ids, c_bonus);
            SC_ALLOC_ID_LIST(moving_ids, c_moving);
            SC_ALLOC_ID_LIST(tramp_ids, c_tramp);
            SC_ALLOC_ID_LIST(garbage_ids, c_garbage);
#undef SC_ALLOC_ID_LIST
            for (i = 0; i < game->object_count; i++) {
                const SCLevelObject *obj = &level->objects[i];
                const SCGamePlatform *pl = &game->platforms[i];
                unsigned char role = game->obj_role[i];
                if (role & ROLE_RIGID) game->rigid_ids[w_rigid++] = (short)i;
                if ((role & ROLE_PLATFORM) && !is_rotated_platform(obj))
                    game->platform_ids[w_plat++] = (short)i;
                if (role & ROLE_TRIANGLE) game->triangle_ids[w_tri++] = (short)i;
                if (role & ROLE_INTERACTIVE) {
                    int slot = w_inter++;
                    game->interactive_ids[slot] = (short)i;
                    if (game->interactive_info) {
                        SCInteractiveInfo *inf = &game->interactive_info[slot];
                        inf->x0 = fminf(obj->rect[0], obj->rect[2]);
                        inf->x1 = fmaxf(obj->rect[0], obj->rect[2]);
                        inf->y0 = fminf(obj->rect[1], obj->rect[3]);
                        inf->y1 = fmaxf(obj->rect[1], obj->rect[3]);
                        inf->always = (unsigned char)(
                            is_fire_hazard(obj->name) ||
                            is_checkpoint(obj->name) ||
                            is_exit(obj->name));
                    }
                }
                if (role & (ROLE_CLOUD | ROLE_FRUIT))
                    game->cloudtree_ids[w_cloudtree++] = (short)i;
                if (role & ROLE_FRUIT) game->fruit_ids[w_fruit++] = (short)i;
                if (role & ROLE_GUILLOTINE) game->guillotine_ids[w_guil++] = (short)i;
                if (role & ROLE_LIANA) game->liana_ids[w_liana++] = (short)i;
                if (role && is_garbage(obj->name))
                    game->garbage_ids[w_garbage++] = (short)i;
                if (pl->reanimate_time > 0.0f) game->bonus_ids[w_bonus++] = (short)i;
                if (pl->moving) game->moving_ids[w_moving++] = (short)i;
                if ((role & ROLE_PLATFORM) && is_trampoline(obj->name))
                    game->tramp_ids[w_tramp++] = (short)i;
            }
            game->rigid_count = c_rigid;
            game->platform_count = c_plat;
            game->triangle_count = c_tri;
            game->interactive_count = c_inter;
            game->cloudtree_count = c_cloudtree;
            game->fruit_count = c_fruit;
            game->guillotine_count = c_guil;
            game->liana_count = c_liana;
            game->bonus_count = c_bonus;
            game->moving_count = c_moving;
            game->tramp_count = c_tramp;
            game->garbage_count = c_garbage;
        }
        /* Bucket the compact solid list by 4-unit X columns for bullets. */
        if (game->solid_count > 0) {
            int k, c, c0, c1, total;
            int counts[SOLID_COLS];
            int starts[SOLID_COLS + 1];
            memset(counts, 0, sizeof(counts));
            for (k = 0; k < game->solid_count; ++k) {
                const SCLevelObject *o = &level->objects[game->solid_ids[k]];
                float left = fminf(o->rect[0], o->rect[2]);
                float right = fmaxf(o->rect[0], o->rect[2]);
                if (game->solid_flags[k] & SOLID_DYNAMIC) {
                    float half = (right - left) * 0.5f;
                    float el = o->end_pos[0] - half;
                    float er = o->end_pos[0] + half;
                    if (el < left) left = el;
                    if (er > right) right = er;
                }
                if (right < SOLID_WORLD_X0 ||
                    left >= SOLID_WORLD_X0 + SOLID_COLS * SOLID_COL_SIZE)
                    continue;
                c0 = (int)((left - SOLID_WORLD_X0) / SOLID_COL_SIZE);
                c1 = (int)((right - SOLID_WORLD_X0) / SOLID_COL_SIZE);
                if (c0 < 0) c0 = 0;
                if (c1 >= SOLID_COLS) c1 = SOLID_COLS - 1;
                if (c0 > c1) c1 = c0;
                for (c = c0; c <= c1; ++c) counts[c]++;
            }
            starts[0] = 0;
            for (c = 0; c < SOLID_COLS; ++c) starts[c + 1] = starts[c] + counts[c];
            total = starts[SOLID_COLS];
            if (total > 0) {
                game->proj_offsets = (int *)malloc((size_t)(SOLID_COLS + 1) * sizeof(int));
                game->proj_ids = (int *)malloc((size_t)total * sizeof(int));
            }
            if (game->proj_offsets && game->proj_ids) {
                int cursor[SOLID_COLS];
                memcpy(game->proj_offsets, starts, sizeof(starts));
                memcpy(cursor, starts, (size_t)SOLID_COLS * sizeof(int));
                for (k = 0; k < game->solid_count; ++k) {
                    const SCLevelObject *o = &level->objects[game->solid_ids[k]];
                    float left = fminf(o->rect[0], o->rect[2]);
                    float right = fmaxf(o->rect[0], o->rect[2]);
                    if (game->solid_flags[k] & SOLID_DYNAMIC) {
                        float half = (right - left) * 0.5f;
                        float el = o->end_pos[0] - half;
                        float er = o->end_pos[0] + half;
                        if (el < left) left = el;
                        if (er > right) right = er;
                    }
                    if (right < SOLID_WORLD_X0 ||
                        left >= SOLID_WORLD_X0 + SOLID_COLS * SOLID_COL_SIZE)
                        continue;
                    c0 = (int)((left - SOLID_WORLD_X0) / SOLID_COL_SIZE);
                    c1 = (int)((right - SOLID_WORLD_X0) / SOLID_COL_SIZE);
                    if (c0 < 0) c0 = 0;
                    if (c1 >= SOLID_COLS) c1 = SOLID_COLS - 1;
                    if (c0 > c1) c1 = c0;
                    for (c = c0; c <= c1; ++c)
                        game->proj_ids[cursor[c]++] = k;
                }
            } else {
                free(game->proj_offsets);
                free(game->proj_ids);
                game->proj_offsets = NULL;
                game->proj_ids = NULL;
            }
        }
    }

    game->spawn_x = -276.0f;
    game->spawn_y = 0.0f;
    for (i = 0; i < level->object_count; i++) {
        const SCLevelObject *obj = &level->objects[i];
        const char *name = obj->name;
        if (!object_in_play(obj)) continue;
        if (is_coin(name)) game->coin_total++;
        if (is_gem(name)) game->gem_total++;
        if (strcmp(name, "key") == 0) game->keys_total++;
        if (is_garbage(name)) game->garbage_total++;
        if (is_secret(name)) game->secret_total++;
        if (strcmp(name, "start") == 0) {
            game->spawn_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
            game->spawn_y = fminf(obj->rect[1], obj->rect[3]);
            has_start = 1;
        }
    }

    if (!has_start) {
        int row, column;
        for (row = 0; row < SC_LEVEL_H && !has_start; row++) {
            for (column = 0; column < SC_LEVEL_W; column++) {
                if (solid_at(level, column, row)) {
                    game->spawn_x = ((float)column - 128.0f) * TILE_SIZE + TILE_SIZE * 0.5f;
                    game->spawn_y = ((float)row - 32.0f) * TILE_SIZE;
                    has_start = 1;
                    break;
                }
            }
        }
    }
    if (!has_start) {
        /* Cut bonus scene (10/level06 "garden"): no start, no solid
           ground - in the original the hero falls forever and the
           b_bonuslevel coin rain is dead code.  Playable version: the
           hero hovers at the exit and coins rain around them. */
        int i;
        for (i = 0; i < level->object_count; i++) {
            if (is_exit(level->objects[i].name)) {
                const SCLevelObject *o = &level->objects[i];
                game->spawn_x = (o->rect[0] + o->rect[2]) * 0.5f;
                game->spawn_y = fminf(o->rect[1], o->rect[3]);
                break;
            }
        }
        game->bonus_level = 1;
    }
    game->start_x = game->spawn_x;
    game->start_y = game->spawn_y;
    measure_bounds(game, level);

    if (spawn_enemies(game, level) != 0) {
        sc_game_free(game);
        return -1;
    }
    game->monster_total = game->enemy_count;
    game->enemy_spawn_count = game->enemy_count;
    {
        int bi;
        for (bi = 0; bi < game->enemy_count; bi++)
            if (game->enemies[bi].kind == SC_ENEMY_BOSS) game->has_boss = 1;
    }

    sc_game_reset(game);
    return 0;
}

void sc_game_free(SCGame *game)
{
    if (!game) return;
    free(game->collected);
    free(game->bolts);
    free(game->platforms);
    free(game->obj_role);
    free(game->solid_ids);
    free(game->solid_flags);
    free(game->proj_offsets);
    free(game->proj_ids);
    free(game->rigid_ids);
    free(game->platform_ids);
    free(game->triangle_ids);
    free(game->interactive_ids);
    free(game->interactive_info);
    free(game->cloudtree_ids);
    free(game->fruit_ids);
    free(game->guillotine_ids);
    free(game->liana_ids);
    free(game->bonus_ids);
    free(game->moving_ids);
    free(game->tramp_ids);
    free(game->garbage_ids);
    free(game->enemies);
    memset(game, 0, sizeof(*game));
}

void sc_game_reset(SCGame *game)
{
    if (!game) return;
    for (int i = 0; i < game->bolt_count; ++i) {
        game->bolts[i].time = (i * 37 % 80) * 0.01f;
        game->bolts[i].step = i % 4;
    }
    /* Full level restart (SuperCowGame.InitGame): back to the level start
     * with fresh pickups and respawned monsters. */
    game->spawn_x = game->start_x;
    game->spawn_y = game->start_y;
    game->x = game->spawn_x;
    game->y = game->spawn_y;
    game->vx = 0.0f;
    game->vy = 0.0f;
    game->facing = 1;
    game->on_ground = 0;
    game->jump_was_down = 0;
    game->tip_object = -1;
    game->tip_time = game->checkpoint_time = game->secret_time = 0;
    game->won = 0;
    game->game_over = 0;
    game->reached_exit = 0;
    game->exit_sound_played = 0;
    game->portal_age = 0;
    memset(game->bursts, 0, sizeof(game->bursts));
    game->next_burst = 0;
    memset(game->garbage_fx, 0, sizeof(game->garbage_fx));
    game->next_garbage_fx = 0;
    memset(game->score_popups, 0, sizeof(game->score_popups));
    game->next_score_popup = 0;
    game->garbage_seed = 0x2545f491u;
    game->jump_sound = game->hurt_sound = 0;
    game->monster_voice_delay = 0.5f;
    game->next_voice_enemy = 0;
    game->sound_events = 0;
    game->coins = 0;
    game->gems = 0;
    game->keys = 0;
    game->garbage = 0;
    game->secrets = 0;
    game->deaths = 0;
    game->support_object = -1;
    game->health = SC_PLAYER_MAX_HEALTH;
    game->hurt_timer = 0.0f;
    game->death_timer = 0.0f;
    game->death_fall = 0;
    game->death_dx = game->death_dy = 0;
    game->life_event = 0;
    game->spark_time = 0.0f;
    game->kills = 0;
    game->megajump_timer = 0.0f;
    game->hypershoes_timer = 0.0f;
    game->shield_timer = 0.0f;
    game->exit_open = (game->level_task == SC_TASK_NONE) ? 1 : 0;
    game->on_liana = 0;
    game->liana_index = -1;
    game->swing_time = game->grip_distance = game->regrab_delay = 0;
    game->took_damage = 0;
    game->combo = 0;
    game->max_combo = 0;
    game->jump_pickups = game->landed_combo = game->praise_level = 0;
    game->praise_time = 0;
    game->bonus_timer = 0.0f;
    game->fall_speed_before_land = 0.0f;
    memset(game->projectiles, 0, sizeof(game->projectiles));
    if (game->enemies) {
        int i;
        /* A split pig brother dies with the restart: back to spawn count. */
        if (game->enemy_spawn_count > 0)
            game->enemy_count = game->enemy_spawn_count;
        for (i = 0; i < game->enemy_count; i++) {
            SCGameEnemy *enemy = &game->enemies[i];
            enemy->x = enemy->spawn_x;
            enemy->y = enemy->spawn_y;
            enemy->direction = (i & 1) ? -1.0f : 1.0f;
            enemy->hp = enemy->max_hp;
            enemy->anim_time = (float)i * 0.7f;
            enemy->alive = 1;
            enemy->hurt_timer = 0.0f;
            enemy->invuln_timer = 0.0f;
            enemy->vx = 0.0f;
            enemy->vy = 0.0f;
            enemy->behavior_state = 0;
            enemy->attack_timer = 0.0f;
            enemy->behavior_timer = 0.0f;
            enemy->target_x = enemy->spawn_x;
            enemy->target_y = enemy->spawn_y;
            enemy->move_x = enemy->move_y = 0.0f;
            enemy->throw_timer = 0.0f;
            enemy->engaged = 0;
            enemy->underground = 0;
            enemy->flytime = 0.0f;
            enemy->fly_seed = (unsigned int)i * 2654435761u +
                              (unsigned int)enemy->object_index * 97u + 12345u;
            if (!strcmp(enemy->name, "mole")) {
                enemy->behavior_timer = 2.0f; /* shorter first cycle */
                enemy->surface_time = 0.0f;
                enemy->y -= enemy->height;
            } else if (!strcmp(enemy->name, "frog")) enemy->behavior_timer = 0.8f;
            else if (!strcmp(enemy->name, "prof")) enemy->behavior_timer = 0.7f;
            else if (enemy->kind == SC_ENEMY_FLYING) {
                /* Restore the same initial patrol state as spawn_enemies:
                   birds/wasps/bird2 walk (BT_WALK/BT_STAND), bats perch. */
                enemy->direction = 1.0f;
                enemy->fly_tx = enemy->fly_ty = 0.0f;
                enemy->fly_dist = 0.0f;
                if (!strcmp(enemy->name, "wasp")) enemy->behavior_timer = 1.0f;
                else if (!strcmp(enemy->name, "bird2")) enemy->behavior_timer = 0.4f;
            }
            if (enemy->generation) {
                const SCEnemySpec *spec = find_enemy_spec(enemy->name);
                enemy->width = spec->width * enemy->size_scale;
                enemy->height = spec->height * enemy->size_scale;
                enemy->speed = spec->speed;
            }
            enemy->generation = 0;
        }
    }
    if (game->collected && game->object_count > 0)
        memset(game->collected, 0, (size_t)game->object_count);
    if (game->platforms) {
        int i;
        for (i = 0; i < game->object_count; i++) {
            SCGamePlatform *platform = &game->platforms[i];
            if (platform->moving) {
                platform->phase = 0.0f;
                platform->direction = 1.0f;
            } else {
                platform->bridge_last = platform->bridge_start = platform->bridge_load = 0;
            }
            platform->offset_x = 0.0f;
            platform->offset_y = 0.0f;
            platform->delta_x = 0.0f;
            platform->delta_y = 0.0f;
            platform->active = platform->start_active;
            platform->used = 0;
            platform->cloud_tick = 0;
            platform->obj_time = 0.0f;
            platform->strike_time = 0.0f;
            platform->tramp_time = 0.0f;
            platform->toilet_rewards = 0;
            platform->fruit_dropped = 0;
            platform->reanimate_timer = 0.0f;
            platform->reanimated = 0;
            /* Keep secrets hidden from the renderer (see sc_game_init). */
            if (platform->hidden && game->collected)
                game->collected[i] = 1;
        }
    }
}

int sc_game_object_collected(const SCGame *game, int object_index)
{
    return game && game->collected && object_index >= 0 &&
           object_index < game->object_count && game->collected[object_index] != 0;
}

void sc_game_get_object_rect(const SCGame *game, const SCLevel *level,
                             int object_index, float out_rect[4])
{
    int i;
    if (!out_rect) return;
    if (!level || object_index < 0 || object_index >= level->object_count) {
        memset(out_rect, 0, 4 * sizeof(*out_rect));
        return;
    }
    for (i = 0; i < 4; i++) out_rect[i] = level->objects[object_index].rect[i];
    if (game && game->platforms && object_index < game->object_count) {
        out_rect[0] += game->platforms[object_index].offset_x;
        out_rect[2] += game->platforms[object_index].offset_x;
        out_rect[1] += game->platforms[object_index].offset_y;
        out_rect[3] += game->platforms[object_index].offset_y;
    }
}

static void update_dynamic_platforms(SCGame *game, const SCLevel *level, float dt)
{
    int i, k, n;
    if (!game->platforms) return;
    /* Count down pressed-trampoline timers only on actual trampolines. */
    n = game->tramp_ids ? game->tramp_count :
        (game->object_count < level->object_count ? game->object_count
                                                  : level->object_count);
    for (k = 0; k < n; k++) {
        SCGamePlatform *platform;
        i = game->tramp_ids ? game->tramp_ids[k] : k;
        platform = &game->platforms[i];
        if (platform->tramp_time > 0.0f) {
            platform->tramp_time -= dt;
            if (platform->tramp_time < 0.0f) platform->tramp_time = 0.0f;
        }
    }
    /* Move only platforms that actually move (usually a handful). */
    n = game->moving_ids ? game->moving_count :
        (game->object_count < level->object_count ? game->object_count
                                                  : level->object_count);
    for (k = 0; k < n; k++) {
        const SCLevelObject *obj;
        SCGamePlatform *platform;
        float start_x, start_y, dx, dy, distance, unfolded;
        i = game->moving_ids ? game->moving_ids[k] : k;
        obj = &level->objects[i];
        platform = &game->platforms[i];
        if (!game->moving_ids && !platform->moving) continue;
        platform->delta_x = 0.0f;
        platform->delta_y = 0.0f;
        if (!platform->active) continue;
        start_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
        start_y = (obj->rect[1] + obj->rect[3]) * 0.5f;
        dx = obj->end_pos[0] - start_x;
        dy = obj->end_pos[1] - start_y;
        distance = sqrtf(dx * dx + dy * dy);
        if (distance <= 0.001f || !isfinite(distance)) continue;
        unfolded = (platform->direction >= 0.0f) ? platform->phase : 2.0f - platform->phase;
        /* NOTE: b_stand ("s") platforms currently keep cycling once touched;
           stopping at home changes the jump timing the 7-5 playthrough bot
           relies on (route75 regression). */
        unfolded = fmodf(unfolded + platform->speed * dt / distance, 2.0f);
        if (unfolded <= 1.0f) {
            platform->phase = unfolded;
            platform->direction = 1.0f;
        } else {
            platform->phase = 2.0f - unfolded;
            platform->direction = -1.0f;
        }
        {
            float new_x = dx * platform->phase;
            float new_y = dy * platform->phase;
            platform->delta_x = new_x - platform->offset_x;
            platform->delta_y = new_y - platform->offset_y;
            platform->offset_x = new_x;
            platform->offset_y = new_y;
        }
    }
    if (game->on_ground && game->support_object >= 0 &&
        game->support_object < game->object_count) {
        const SCGamePlatform *support = &game->platforms[game->support_object];
        game->x += support->delta_x;
        game->y += support->delta_y;
    }
}

static float approach(float value, float target, float amount)
{
    if (value < target) {
        value += amount;
        if (value > target) value = target;
    } else if (value > target) {
        value -= amount;
        if (value < target) value = target;
    }
    return value;
}

static void move_horizontal(SCGame *game, const SCLevel *level, float dt)
{
    float target_vx = game->vx;
    float next_x;
    float edge, y_samples[3];
    int column, i;

    next_x = game->x;
    if (game->vx != 0.0f) next_x += game->vx * dt;
    edge = next_x + ((game->vx >= 0.0f) ? SC_PLAYER_HALF_WIDTH : -SC_PLAYER_HALF_WIDTH);
    if (game->vx > 0.0f) edge -= 0.02f;
    else if (game->vx < 0.0f) edge += 0.02f;
    column = world_column(edge);
    y_samples[0] = game->y + 0.2f;
    y_samples[1] = game->y + SC_PLAYER_HEIGHT * 0.5f;
    y_samples[2] = game->y + SC_PLAYER_HEIGHT - 0.2f;

    if (game->ground_grid_collision) {
        for (i = 0; i < 3; i++) {
            if (solid_at_point(level, edge, y_samples[i])) {
                if (game->vx > 0.0f)
                    next_x = ((float)(column - 128) * TILE_SIZE) - SC_PLAYER_HALF_WIDTH - 0.02f;
                else if (game->vx < 0.0f)
                    next_x = ((float)(column - 127) * TILE_SIZE) + SC_PLAYER_HALF_WIDTH + 0.02f;
                target_vx = 0.0f;
                break;
            }
        }
    }
    {
    int k, n_rigid = game->rigid_ids ? game->rigid_count : level->object_count;
    for (k = 0; k < n_rigid; k++) {
        i = game->rigid_ids ? game->rigid_ids[k] : k;
        const SCLevelObject *obj = &level->objects[i];
        float rect[4];
        float left, right, bottom, top;
        int overlaps_y;
        if (!game->rigid_ids &&
            !obj_role_has(game, obj, i, ROLE_RIGID, is_rigid_block)) continue;
        if (is_garbage(obj->name) && garbage_collected(game, i)) continue;
        obstacle_rect(game, level, i, rect);
        left = fminf(rect[0], rect[2]);
        right = fmaxf(rect[0], rect[2]);
        bottom = fminf(rect[1], rect[3]);
        top = fmaxf(rect[1], rect[3]);
        overlaps_y = game->y < top && game->y + SC_PLAYER_HEIGHT > bottom;
        if (!overlaps_y) continue;
        if (game->vx > 0.0f && game->x + SC_PLAYER_HALF_WIDTH <= left &&
            next_x + SC_PLAYER_HALF_WIDTH > left) {
            next_x = left - SC_PLAYER_HALF_WIDTH - 0.02f;
            target_vx = 0.0f;
        } else if (game->vx < 0.0f && game->x - SC_PLAYER_HALF_WIDTH >= right &&
                   next_x - SC_PLAYER_HALF_WIDTH < right) {
            next_x = right + SC_PLAYER_HALF_WIDTH + 0.02f;
            target_vx = 0.0f;
        }
    }
    }
    const float limit = SC_LEVEL_W * TILE_SIZE * 0.5f - SC_PLAYER_HALF_WIDTH;
    if (fabsf(next_x) > limit) {
        next_x = copysignf(limit, next_x);
        target_vx = 0.0f;
    }
    game->x = next_x;
    game->vx = target_vx;
}

static float solid_ceiling(const SCGame *game, const SCLevel *level, int object_limit)
{
    float old_head = game->y + SC_PLAYER_HEIGHT;
    float ceiling_y = SC_LEVEL_H * TILE_SIZE * 0.5f;
    /* Sweep the head against solid undersides. One-way platforms and
       triangles remain accessible from below. */
    {
        int k, n = game->rigid_ids ? game->rigid_count : object_limit;
        for (k = 0; k < n; ++k) {
            int i = game->rigid_ids ? game->rigid_ids[k] : k;
            const SCLevelObject *obj = &level->objects[i];
            float rect[4];
            if (!game->rigid_ids &&
                !obj_role_has(game, obj, i, ROLE_RIGID, is_rigid_block)) continue;
            if (is_garbage(obj->name) && garbage_collected(game, i)) continue;
            obstacle_rect(game, level, i, rect);
            if (game->x + SC_PLAYER_HALF_WIDTH <= fminf(rect[0], rect[2]) ||
                game->x - SC_PLAYER_HALF_WIDTH >= fmaxf(rect[0], rect[2])) continue;
            float underside = fminf(rect[1], rect[3]);
            if (old_head <= underside + 0.001f && underside < ceiling_y)
                ceiling_y = underside;
        }
    }
    return ceiling_y;
}

/* CBridgeObj.Physics: base sag = span / 30, 8 rad/s oscillation,
   two-second linear decay. Evaluate only on contact or while visible.
   Use continuous X so the last fractional plank meets the fixed cap. */
SCBridge sc_bridge_profile(const SCGamePlatform *p, float width, float now)
{
    SCBridge b = { width - 2 * SC_BRIDGE_CAP, 0 };
    if (b.span <= 0) return b;
    float scale = 1.0f;
    if (p && p->bridge_load > 0) {
        float age = now - p->bridge_last;
        if (age < 2.0f)
            scale += p->bridge_load * (1.0f - age * 0.5f) *
                     (0.5f - 0.5f * sinf((now - p->bridge_start) * 8.0f));
    }
    b.curvature = (4.0f / 30.0f) * scale / b.span;
    return b;
}

static float bridge_contact(SCGamePlatform *p, float width, float x,
                            float now, int excite)
{
    float span = width - 2 * SC_BRIDGE_CAP;
    x -= SC_BRIDGE_CAP;
    if (x <= 0 || x >= span) return 0;
    if (excite) {
        if (p->bridge_load == 0 || now - p->bridge_last > 1.0f)
            p->bridge_start = now;
        p->bridge_last = now;
        p->bridge_load = 2.0f * fminf(x, span - x) / span;
    }
    return sc_bridge_drop(sc_bridge_profile(p, width, now), x);
}

static void move_vertical(SCGame *game, const SCLevel *level, float dt, float old_x)
{
    float old_y = game->y;
    int was_on_ground = game->on_ground;
    float next_y;
    int col0, col1, col, row;
    int object_limit = level->object_count < game->object_count ?
                       level->object_count : game->object_count;

    game->vy -= GRAVITY * dt;
    next_y = old_y + game->vy * dt;
    if (game->vy <= 0.0f) {
        int clouds = cloud_overlap_count(game, level);
        if (clouds > 0) next_y -= 1.2f * (float)clouds * dt;
    }
    col0 = world_column(game->x - SC_PLAYER_HALF_WIDTH + 0.02f);
    col1 = world_column(game->x + SC_PLAYER_HALF_WIDTH - 0.02f);
    game->on_ground = 0;

    if (game->vy <= 0.0f) {
        float landing_y = -100000.0f;
        int landed_on_trampoline = 0;
        int landed_on_garbage = 0;
        int landed_platform = -1;
        int i;
        /* Real levels: the painted tile grid is background, not collision. */
        if (game->ground_grid_collision) {
            for (col = col0; col <= col1; col++) {
                for (row = 0; row < SC_LEVEL_H; row++) {
                    float surface_y;
                    if (!solid_at(level, col, row)) continue;
                    surface_y = ((float)row - 32.0f) * TILE_SIZE;
                    if (old_y + 0.001f >= surface_y && next_y <= surface_y + 0.001f &&
                        surface_y > landing_y)
                        landing_y = surface_y;
                }
            }
        }
        {
        int k, n = game->triangle_ids ? game->triangle_count : object_limit;
        for (k = 0; k < n; k++) {
            i = game->triangle_ids ? game->triangle_ids[k] : k;
            const SCLevelObject *obj = &level->objects[i];
            float slope_y, tax, tay, tbx, tby, tri_bottom;
            if ((!game->triangle_ids &&
                 !obj_role_has(game, obj, i, ROLE_TRIANGLE, is_triangle_name)) ||
                !triangle_surface_at(obj, game->x, &slope_y))
                continue;
            triangle_endpoints(obj, &tax, &tay, &tbx, &tby);
            /* Compare each end of the feet trajectory with the slope at
             * that same X. If we entered the span this frame, start the
             * test at its edge so falling past a cliff cannot lift us. */
            float entry_x = fminf(fmaxf(old_x, fminf(tax, tbx)), fmaxf(tax, tbx));
            float entry_y = old_y;
            if (entry_x != old_x)
                entry_y += (next_y - old_y) * ((entry_x - old_x) / (game->x - old_x));
            float entry_surface = tay + (tby - tay) * ((entry_x - tax) / (tbx - tax));
            tri_bottom = fminf(tay, tby);
            /* Crossing from above, tracking the support slope downhill, or
               running into the slope side while grounded (feet end the
               move inside the triangle): the original
               (CMainHero.CheckForObstactle, b_triangle branch) snaps a
               hero whose next position is inside the triangle up to the
               hypotenuse - without the last case the grounded cow sinks
               through hills.  The inside snap is limited to a hero who
               was on the ground last frame: snapping a hero who is merely
               falling past a slope face teleports it onto the hill (and
               strands it in pockets like 6/level03's exit wall). */
            if (((entry_y + 0.001f >= entry_surface && next_y <= slope_y + 0.001f) ||
                 (was_on_ground && game->support_object == i &&
                  fabsf(old_y - slope_y) <= SC_PLAYER_HEIGHT) ||
                 (was_on_ground && next_y < slope_y &&
                  old_y >= entry_surface - 0.5f &&
                  next_y >= tri_bottom - 0.5f &&
                  old_y >= tri_bottom - SC_PLAYER_HEIGHT)) &&
                slope_y > landing_y) {
                landing_y = slope_y;
                landed_platform = i;
            }
        }
        }
        {
        int k, n = game->platform_ids ? game->platform_count : object_limit;
        for (k = 0; k < n; k++) {
            i = game->platform_ids ? game->platform_ids[k] : k;
            const SCLevelObject *obj = &level->objects[i];
            float rect[4], left, right, bottom, top;
            int overlaps_x;
            if (!game->platform_ids &&
                !obj_role_has(game, obj, i, ROLE_PLATFORM, is_platform)) continue;
            if (is_garbage(obj->name) && garbage_collected(game, i)) continue;
            if (!game->platform_ids && is_rotated_platform(obj)) continue;
            obstacle_rect(game, level, i, rect);
            left = fminf(rect[0], rect[2]);
            right = fmaxf(rect[0], rect[2]);
            bottom = fminf(rect[1], rect[3]);
            top = fmaxf(rect[1], rect[3]);
            if (obj_role_has(game, obj, i, ROLE_CLOUD, is_cloud)) {
                /* SuperCowGame case 2: cloud obstacle top is lowered by
                   10% and widened by 1 on each side.  CCloudObj does not
                   snap the hero to its top: landing inside the band sets
                   BT_STAND, standing sinks 0.02 units per 60 Hz frame
                   (cloud rain forcedmove) and jumping ignores the drag. */
                float ctop = top - 0.1f * (top - bottom);
                if (game->x >= left - 1.0f && game->x <= right + 1.0f) {
                    if (was_on_ground && game->support_object == i &&
                        old_y <= ctop + 0.001f && old_y >= bottom - 0.001f) {
                        float ny = old_y - 1.2f * dt;
                        if (ny >= bottom - 0.0001f) {
                            if (ny > landing_y + 0.001f) {
                                landing_y = ny;
                                landed_platform = i;
                                landed_on_trampoline = 0;
                                landed_on_garbage = 0;
                            } else if (fabsf(ny - landing_y) <= 0.001f) {
                                landed_platform = i;
                            }
                        }
                        continue;
                    }
                    if (game->vy <= 0.0f &&
                        next_y <= ctop + 0.001f && next_y >= bottom - 0.001f) {
                        float land = next_y;
                        if (land > ctop) land = ctop;
                        if (land > landing_y + 0.001f) {
                            landing_y = land;
                            landed_platform = i;
                            landed_on_trampoline = 0;
                            landed_on_garbage = 0;
                        } else if (fabsf(land - landing_y) <= 0.001f) {
                            landed_platform = i;
                        }
                    }
                }
                continue;
            }
            /* CMainHero tests the foot point on semirigid ledges.
               Using the body width here nearly closes the well in 1-1. */
            int bridge = !strcmp(obj->name, "bridge");
            if (bridge || !strcmp(obj->name, "semirigid"))
                overlaps_x = game->x >= left && game->x <= right;
            else
                overlaps_x = game->x + SC_PLAYER_HALF_WIDTH > left &&
                             game->x - SC_PLAYER_HALF_WIDTH < right;
            /* Xbox SuperCowGame case 24 offsets the obstacle, leaving
               the rail above the walking surface. */
            if (bridge) {
                top -= SC_BRIDGE_DECK;
                bottom -= SC_BRIDGE_DECK;
                /* Keep contact as the deck rises, even on shallow bridges. */
                if (was_on_ground && game->support_object == i && old_y < bottom)
                    bottom = old_y;
            }
            if (overlaps_x &&
                ((old_y + 0.001f >= top && next_y <= top + 0.001f) ||
                 (old_y >= bottom - 0.001f && old_y <= top + 0.001f &&
                  (!obj_role_has(game, obj, i, ROLE_RIGID, is_rigid_block) ||
                   old_y >= top - 0.5f ||
                   (old_y == game->spawn_y && old_x == game->spawn_x &&
                    top - old_y <= SC_PLAYER_HEIGHT))))) {
                if (bridge)
                    top -= bridge_contact(&game->platforms[i], right - left,
                                          game->x - left, game->swing_time,
                                          !was_on_ground || game->x != old_x);
                int trampoline = is_trampoline(obj->name);
                if (top > landing_y + 0.001f) {
                    landing_y = top;
                    landed_on_trampoline = trampoline;
                    landed_on_garbage = is_garbage(obj->name);
                    landed_platform = i;
                } else if (fabsf(top - landing_y) <= 0.001f) {
                    if (trampoline) landed_on_trampoline = 1;
                    if (is_garbage(obj->name)) landed_on_garbage = 1;
                    if (game->platforms && game->platforms[i].moving)
                        landed_platform = i;
                }
            }
        }
        }
        if (landing_y > -99999.0f) {
            /* A ramp or step must not push the head through an overhang.
               Keep the previous foothold so the player can back out. */
            if (was_on_ground && landing_y > old_y + 0.001f &&
                landing_y + SC_PLAYER_HEIGHT > solid_ceiling(game, level, object_limit) + 0.001f) {
                game->x = old_x;
                game->vx = game->vy = 0.0f;
                game->on_ground = 1;
                return;
            }
            game->y = landing_y;
            if (landed_on_garbage) {
                /* Stomping trash: it is collected and the hero bounces off
                 * (CMainHero.CheckForObstactle, objID 8). */
                if (landed_platform >= 0) collect_garbage(game, level, landed_platform);
                game->vy = (game->megajump_timer > 0.0f) ?
                           GARBAGE_BOUNCE_MEGA : GARBAGE_BOUNCE;
                game->on_ground = 0;
                game->support_object = -1;
            } else if (landed_on_trampoline) {
                /* Bounce grows with the fall; trampo4 is a fixed spring. */
                float impact = -game->vy;
                if (landed_platform >= 0 &&
                    is_spring_trampoline(level->objects[landed_platform].name)) {
                    game->vy = (game->megajump_timer > 0.0f) ?
                               SPRING_BOUNCE_MEGA : SPRING_BOUNCE;
                    game->sound_events |= SC_EVENT(SPRING);
                    if (game->platforms)
                        game->platforms[landed_platform].tramp_time =
                            TRAMPOLINE_PRESS_TIME;
                } else if (impact >= JUMP_SPEED * 0.35f) {
                    float bounce = impact * 0.8f + JUMP_SPEED * 0.5f;
                    if (bounce < TRAMPOLINE_MIN_BOUNCE) bounce = TRAMPOLINE_MIN_BOUNCE;
                    if (bounce > TRAMPOLINE_MAX_BOUNCE) bounce = TRAMPOLINE_MAX_BOUNCE;
                    game->vy = bounce;
                    game->sound_events |= landed_platform >= 0 &&
                        !strcmp(level->objects[landed_platform].name, "trampo3") ?
                        SC_EVENT(MATTRESS) : SC_EVENT(TRAMPOLINE);
                    if (game->platforms)
                        game->platforms[landed_platform].tramp_time =
                            TRAMPOLINE_PRESS_TIME;
                } else {
                    /* A short hop on a trampoline just lands on it. */
                    game->vy = 0.0f;
                    game->on_ground = 1;
                    game->support_object = landed_platform;
                }
                if (game->vy > 0.0f) {
                    game->on_ground = 0;
                    game->support_object = -1;
                }
            } else {
                game->vy = 0.0f;
                game->on_ground = 1;
                game->support_object = landed_platform;
                if (!was_on_ground && landed_platform >= 0 &&
                    is_cloud(level->objects[landed_platform].name)) {
                    /* CCloudObj.Touch: landing on a cloud puffs 3 particles. */
                    int tile = !strcmp(level->objects[landed_platform].name, "cloud1")
                               ? 0 : 1;
                    cloud_fx_burst(game, game->x, game->y, tile, 3);
                }
                if (landed_platform >= 0 && landed_platform < game->object_count &&
                    game->platforms && game->platforms[landed_platform].activate_on_touch)
                    game->platforms[landed_platform].active = 1;
            }
        } else {
            game->y = next_y;
            game->support_object = -1;
        }
    } else {
        float old_head = old_y + SC_PLAYER_HEIGHT;
        float next_head = next_y + SC_PLAYER_HEIGHT;
        float ceiling_y = solid_ceiling(game, level, object_limit);
        if (game->ground_grid_collision) {
            for (col = col0; col <= col1; col++) {
                for (row = 0; row < SC_LEVEL_H; row++) {
                    float underside_y;
                    if (!solid_at(level, col, row)) continue;
                    underside_y = ((float)row - 33.0f) * TILE_SIZE;
                    if (old_head <= underside_y + 0.001f && next_head >= underside_y - 0.001f &&
                        underside_y < ceiling_y)
                        ceiling_y = underside_y;
                }
            }
        }
        if (next_head >= ceiling_y - 0.001f) {
            game->y = ceiling_y - SC_PLAYER_HEIGHT;
            game->vy = 0.0f;
        } else {
            game->y = next_y;
        }
        /* Near the apex the ramp can rise faster than the feet. Follow
           the incline instead of slipping through until the next fall.
           Approaches from underneath still pass through one-way slopes. */
        if (game->x != old_x) {
            for (int i = 0; i < object_limit; ++i) {
                const SCLevelObject *obj = &level->objects[i];
                float surface, start, ax, ay, bx, by;
                if (!obj_role_has(game, obj, i, ROLE_TRIANGLE, is_triangle_name) ||
                    !triangle_surface_at(obj, game->x, &surface) ||
                    surface <= game->y + 0.001f) continue;
                triangle_endpoints(obj, &ax, &ay, &bx, &by);
                float entry = fminf(fmaxf(old_x, fminf(ax, bx)), fmaxf(ax, bx));
                if (!triangle_surface_at(obj, entry, &start) || old_y < start - 0.001f ||
                    surface <= start) continue;
                if (surface + SC_PLAYER_HEIGHT <= ceiling_y &&
                    surface - game->y <= fabsf(game->x - old_x) * 2.0f) {
                    game->y = surface;
                    continue;
                }
                float fraction = fmaxf(0.0f, (game->y - start) / (surface - start));
                game->x = entry + fraction * (game->x - entry);
                game->vx = 0.0f;
            }
        }
    }
}

int sc_game_task_done(const SCGame *game)
{
    return game && game->exit_open;
}

const char *sc_game_task_text(int task)
{
    switch (task) {
    case SC_TASK_NONE:     return "none";
    case SC_TASK_KEYS:     return "keys";
    case SC_TASK_MONSTERS: return "monsters";
    case SC_TASK_GEMS:     return "gems";
    case SC_TASK_GARBAGE:  return "garbage";
    case SC_TASK_BOSS:     return "boss";
    default:               return "unknown";
    }
}

/* CLianaObj uses the centre of the editor marker as the pivot. */
SCLiana sc_liana_pose(const SCLevelObject *obj, float time)
{
    const float *r = obj->rect;
    SCLiana v = { (r[0]+r[2])*0.5f, (r[1]+r[3])*0.5f, 0, 0 };
    float dx = obj->end_pos[0]-v.x, dy = obj->end_pos[1]-v.y;
    if (!obj->end_pos[0] && !obj->end_pos[1]) {
        v.y = fmaxf(r[1], r[3]);
        v.length = fabsf(r[1]-r[3]);
        return v;
    }
    v.length = sqrtf(dx*dx + dy*dy);
    float speed = strtof(obj->extra, NULL);
    if (!(speed > 0) || !isfinite(speed)) speed = 1;
    float amplitude = fminf(0.9424779f, atan2f(fabsf(dx), fabsf(dy)));
    v.angle = copysignf(amplitude, dx) * cosf(time * (0.05f/0.033f) * speed);
    return v;
}

#define GRIP_HEIGHT (SC_PLAYER_HEIGHT - 1.35f)

static void follow_liana(SCGame *game, SCLiana v)
{
    game->x = v.x + sinf(v.angle)*game->grip_distance;
    game->y = v.y - cosf(v.angle)*game->grip_distance - GRIP_HEIGHT;
    game->on_ground = 0;
    game->support_object = -1;
    game->vx = game->vy = 0;
}

void sc_game_update_ex(SCGame *game, const SCLevel *level, float dt,
                       int left, int right, int up, int down,
                       int jump_down, int restart)
{
    int jump_pressed, started_grounded;
    float target_vx;
    float vy_before_vertical = 0.0f;
    float prev_feet_y = game ? game->y : 0.0f;
    if (!game || !level) return;
    game->sound_events = 0;
    game->life_event = 0;
    if (restart) {
        sc_game_reset(game);
        return;
    }
    if (game->won) return;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;
    if (game->death_timer > 0.0f) {
        /* BT_DEATH / BT_DEATHFALL: controls and collisions are frozen
           until Death() reports b_maindeath to SuperCowGame. */
        if (!game->death_fall) {
            /* CMainHero.Death supplies motion per 33 ms physics tick. */
            float t = 1 - game->death_timer / PLAYER_DEATH_TIME;
            float ticks = dt / 0.033f;
            game->death_dx += t * 0.1f * ticks;
            game->death_dy += t * (0.2f - t) * 5 * ticks;
        }
        game->death_timer -= dt;
        if (game->death_timer <= 0.0f) finish_death(game);
        return;
    }
    if (game->hurt_timer > 0.0f) game->hurt_timer -= dt;
    if (game->spark_time > 0.0f) game->spark_time -= dt;
    if (game->megajump_timer > 0.0f) game->megajump_timer -= dt;
    if (game->hypershoes_timer > 0.0f) game->hypershoes_timer -= dt;
    if (game->shield_timer > 0.0f) game->shield_timer -= dt;
    if (game->praise_time > 0) game->praise_time -= dt;
    if (game->tip_time > 0) game->tip_time -= dt;
    if (game->checkpoint_time > 0) game->checkpoint_time -= dt;
    if (game->secret_time > 0) game->secret_time = fmaxf(0, game->secret_time - dt);
    update_dynamic_platforms(game, level, dt);

    started_grounded = game->on_ground;
    jump_pressed = jump_down && !game->jump_was_down;
    game->jump_was_down = jump_down;
    game->input_idle = (!left && !right);

    game->swing_time += dt;
    if (game->exit_sound_played) game->portal_age = fminf(3, game->portal_age + dt);
    game->regrab_delay = fmaxf(0, game->regrab_delay - dt);
    if (game->on_liana && game->liana_index >= 0 &&
        game->liana_index < level->object_count) {
        SCLiana v = sc_liana_pose(&level->objects[game->liana_index], game->swing_time);
        float old_x = game->x;
        game->grip_distance = fminf(v.length, fmaxf(0, game->grip_distance +
                                      (up ? -9.0f : 9.0f)*dt));
        follow_liana(game, v);
        if (jump_pressed || down) {
            game->on_liana = 0;
            game->regrab_delay = 0.3f;
            float vx = dt > 0 ? (game->x-old_x)/dt : 0;
            game->vx = left != right ? (right ? WALK_SPEED : -WALK_SPEED) :
                       fmaxf(-WALK_SPEED, fminf(WALK_SPEED, vx));
            if (jump_pressed) {
                game->vy = JUMP_SPEED;
                game->sound_events |= SC_EVENT(JUMP);
            }
        }
    } else {
        game->on_liana = 0;
        target_vx = (right != left) ? (right ? WALK_SPEED : -WALK_SPEED) : 0.0f;
        if (target_vx != 0.0f) {
            game->vx = approach(game->vx, target_vx, WALK_ACCEL * dt);
            game->facing = target_vx > 0.0f ? 1 : -1;
        } else {
            float friction = GROUND_FRICTION;
            if (game->on_ground && game->support_object >= 0 &&
                game->support_object < level->object_count &&
                is_ice(level->objects[game->support_object].name))
                friction *= 0.12f;   /* b_sliding: ice keeps you sliding */
            game->vx = approach(game->vx, 0.0f, friction * dt);
        }

        if (jump_pressed && game->on_ground) {
            game->vy = (game->megajump_timer > 0.0f) ? (JUMP_SPEED * 1.27f) : JUMP_SPEED;
            game->on_ground = 0;
            game->support_object = -1;
            game->sound_events |= SC_EVENT(JUMP);
        }

        vy_before_vertical = game->vy;
        prev_feet_y = game->y;
        float old_x = game->x;
        move_horizontal(game, level, dt);
        move_vertical(game, level, dt, old_x);

        /* Catch the swinging segment at hand height, including crossings
           between physics steps (CMainHero.CheckForObstactle). */
        if (!down && (!game->on_ground || up) && game->regrab_delay <= 0) {
            int limit = level->object_count < game->object_count ?
                        level->object_count : game->object_count;
            int ln = game->liana_ids ? game->liana_count : limit;
            for (int lk = 0; lk < ln; lk++) {
                int i = game->liana_ids ? game->liana_ids[lk] : lk;
                const SCLevelObject *obj = &level->objects[i];
                if (!game->liana_ids &&
                    !obj_role_has(game, obj, i, ROLE_LIANA, is_liana)) continue;
                SCLiana v = sc_liana_pose(obj, game->swing_time);
                float dx = game->x-v.x, dy = v.y-game->y-GRIP_HEIGHT;
                float sn = sinf(v.angle), cs = cosf(v.angle);
                float d = dx*sn + dy*cs;
                if (d < 0 || d > v.length+1 || dy < 0) continue;
                float gap = dx*cs - dy*sn;
                if (fabsf(gap) > 1) {
                    SCLiana prev = sc_liana_pose(obj, game->swing_time-dt);
                    if (gap*(dx*cosf(prev.angle)-dy*sinf(prev.angle)) > 0 ||
                        dx*dx+dy*dy > v.length*v.length) continue;
                }
                {
                    game->on_liana = 1;
                    game->liana_index = i;
                    game->grip_distance = fminf(d, v.length);
                    follow_liana(game, v);
                    break;
                }
            }
        }
    }

    update_enemies(game, level, dt);
    monster_voices(game, dt);
    check_enemy_contact(game, prev_feet_y);
    update_projectiles(game, level, dt);
    if (game->bonus_level) {
        game->bonus_timer += dt;
        if (game->bonus_timer >= 0.7f) {
            static int bonus_seed = 0;
            float off;
            bonus_seed = (bonus_seed * 37 + 11) % 71;
            off = (float)bonus_seed - 35.0f;
            spawn_projectile(game, SC_PROJECTILE_COIN,
                             game->x + off, game->y + 35.0f, 0.0f, 0.0f);
            game->bonus_timer = 0.0f;
        }
    }

    update_reanimating_bonuses(game, level, dt);
    collect_and_check_exit(game, level, dt);
    update_garbage_effects(game, level, dt);
    update_task(game);
    update_guillotines(game, level, dt);
    update_clouds_and_trees(game, level, dt);

    /* Xbox CFruitTree.Physics and SuperCowGame case 15: landing in
       the widened tree obstacle. Also allow a jump into the crown. */
    int landed = !started_grounded && game->on_ground && vy_before_vertical < -10;
    int rising = vy_before_vertical > 0 && game->y > prev_feet_y;
    if ((landed || rising || vy_before_vertical <= -14) && game->platforms) {
        int si;
        int limit = level->object_count < game->object_count ?
                    level->object_count : game->object_count;
        int fn = game->fruit_ids ? game->fruit_count : limit;
        for (si = 0; si < fn; si++) {
            int fi = game->fruit_ids ? game->fruit_ids[si] : si;
            const SCLevelObject *obj = &level->objects[fi];
            float top, l, r;
            SCGamePlatform *pl;
            if (!game->fruit_ids &&
                !obj_role_has(game, obj, fi, ROLE_FRUIT, is_fruit_tree)) continue;
            top = fmaxf(obj->rect[1], obj->rect[3]);
            l = fminf(obj->rect[0], obj->rect[2]);
            r = fmaxf(obj->rect[0], obj->rect[2]);
            pl = &game->platforms[fi];
            if (pl->strike_time > 0.0f || pl->fruit_dropped >= SC_TREE_FRUITS) continue;
            float bottom = fminf(obj->rect[1], obj->rect[3]);
            float crown = bottom + 0.42f*(top-bottom);
            float margin = (r-l)*0.5f;
            int in_tree = game->x >= l && game->x <= r;
            if ((landed && game->x >= l-margin && game->x <= r+margin &&
                 game->y >= bottom-1 && game->y <= top) ||
                (in_tree && rising && prev_feet_y+SC_PLAYER_HEIGHT < crown &&
                 game->y+SC_PLAYER_HEIGHT >= crown) ||
                (in_tree && vy_before_vertical <= -14 &&
                 prev_feet_y >= top - 0.5f && game->y <= top + 0.5f)) {
                int k;
                int fruit = sc_tree_fruit_index(obj->name);
                for (k = 0; k < 5 && pl->fruit_dropped < SC_TREE_FRUITS; ++k) {
                    float x, y;
                    sc_tree_fruit_position(obj, pl->fruit_dropped, &x, &y);
                    SCProjectile *p = spawn_projectile(game, SC_PROJECTILE_FRUIT,
                                                       x, y, 0.0f, -0.5f);
                    if (!p) break;
                    p->fruit_index = fruit;
                    pl->fruit_dropped++;
                }
                pl->strike_time = 1.2f;
            }
        }
    }
    /* CMainHero.CheckForWowFactor. A stomp on the landing frame
       bounces the hero back up, so settle only after contact handling. */
    if (game->on_ground && !game->on_liana) {
        int hits = game->combo;
        if (!started_grounded && vy_before_vertical < -3.0f)
            game->sound_events |= vy_before_vertical < -30.0f ?
                                  SC_EVENT(HARD_LANDING) : SC_EVENT(LANDING);
        if (hits > game->max_combo) game->max_combo = hits;
        if (hits >= 2 || game->jump_pickups >= 4) {
            /* The shared voice channel gives the combo priority. */
            int rank = hits >= 2 ? hits - 1 : game->jump_pickups - 3;
            game->praise_level = rank > 3 ? 3 : rank;
            game->landed_combo = hits >= 2 ? hits : 0;
            game->praise_time = 2.2f;
            game->sound_events |= SC_EVENT_PRAISE;
            if (hits >= 2) game->score += 50 * hits * hits;
        }
        game->combo = game->jump_pickups = 0;
    }
    if (game->bonus_level) {
        /* no ground in the cut bonus scene: hover at the exit height */
        game->y = game->spawn_y;
        game->vy = 0.0f;
        game->on_ground = 1;
    }
    if (game->y < PLAYER_DEATH_Y || game->x < -520.0f || game->x > 520.0f)
        hero_die(game, 1);

    /* Rotate exactly once per audible event, including lethal damage,
       which can pass through both punish_hero and hero_die. */
    if (game->sound_events & (SC_EVENT(SPRING)|SC_EVENT(TRAMPOLINE)|SC_EVENT(MATTRESS)))
        burst(game,game->x,game->y,0x88ffb0);
    if (!game->death_timer && (game->sound_events & SC_EVENT(HURT)))
        burst(game,game->x,game->y+3,0x5959ff);
    if (game->sound_events & SC_EVENT(JUMP)) {
        game->sound_events &= ~SC_EVENT(JUMP);
        game->sound_events |= SC_EVENT(JUMP) << game->jump_sound;
        game->jump_sound = (game->jump_sound + 1) % 3;
    }
    if (game->sound_events & SC_EVENT(HURT)) {
        game->sound_events &= ~SC_EVENT(HURT);
        game->sound_events |= SC_EVENT(HURT) << game->hurt_sound;
        game->hurt_sound = (game->hurt_sound + 1) % 7;
    }
}

void sc_game_update(SCGame *game, const SCLevel *level, float dt,
                    int left, int right, int jump_down, int restart)
{
    sc_game_update_ex(game, level, dt, left, right, 0, 0, jump_down, restart);
}
