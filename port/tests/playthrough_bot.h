#ifndef PLAYTHROUGH_BOT_H
#define PLAYTHROUGH_BOT_H

/*
 * Scripted level runner shared by test_playthrough.c and
 * test_all_game_levels.c.
 *
 * The bot holds right, bunny-hops, jumps over gaps and walls, hunts enemies
 * and retries when it gets stuck.  It only talks to the stable sc_game API
 * (SCGame position/won/coins/coins_total/kills/lives) plus its own geometry
 * helpers, so the same sources run against any build of sc_game.c and the
 * before/after audit tables stay comparable.
 *
 * Collection columns for gems/keys/garbage/secrets are geometric: the hero
 * touched the object at least once.  Coins and monsters use the engine's own
 * counters.  "won" is the engine's level-complete flag (in builds with level
 * tasks it also requires the task to be finished).
 */

#include "../sc_game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PT_DT          (1.0f / 60.0f)
#ifndef PT_JUMP_INTERVAL
#define PT_JUMP_INTERVAL 45
#endif
#ifndef PT_RESPAWN_GRACE
#define PT_RESPAWN_GRACE 8
#endif
#define PT_MAX_FRAMES  15000     /* 2.5 game minutes per level */

/* Compile with -DPT_TRACE to log the bot state every 300 frames. */
#ifdef PT_TRACE
#define PT_LOG(...) printf(__VA_ARGS__)
#else
#define PT_LOG(...) ((void)0)
#endif

/* Object classes for reporting; mirrors gameobjs.txt / sc_game.c. */
static int pt_is_coin(const char *n)    { return strncmp(n, "coin", 4) == 0; }
static int pt_is_gem(const char *n)
{
    return strncmp(n, "gem", 3) == 0 || strcmp(n, "gold") == 0 ||
           strcmp(n, "sack") == 0 || strcmp(n, "pot") == 0 ||
           strcmp(n, "nugget") == 0 || strcmp(n, "bracelet") == 0 ||
           strncmp(n, "brooch", 6) == 0 || strcmp(n, "crown") == 0 ||
           strcmp(n, "goblet") == 0 || strncmp(n, "locket", 6) == 0 ||
           strcmp(n, "perl") == 0 || strncmp(n, "rings", 5) == 0 ||
           strcmp(n, "scepter") == 0;
}
static int pt_is_key(const char *n)     { return strcmp(n, "key") == 0; }
static int pt_is_garbage(const char *n)
{
    return strcmp(n, "barrel01") == 0 || strcmp(n, "bag") == 0 ||
           strcmp(n, "box") == 0;
}
static int pt_is_secret(const char *n)  { return strcmp(n, "secret") == 0; }
static int pt_is_exit(const char *n)    { return strcmp(n, "exit") == 0; }

/* Anything the hero can stand on or bump into. */
static int pt_is_solid(const char *n)
{
    return strncmp(n, "platform", 8) == 0 || strncmp(n, "trampo", 6) == 0 ||
           strncmp(n, "dynplatform", 11) == 0 || strncmp(n, "elevator", 8) == 0 ||
           strncmp(n, "fence", 5) == 0 || strncmp(n, "ice", 3) == 0 ||
           strcmp(n, "rigid") == 0 || strcmp(n, "semirigid") == 0 ||
           strcmp(n, "bridge") == 0 || strcmp(n, "triangle") == 0 ||
           pt_is_garbage(n) || strcmp(n, "toilet") == 0;
}

typedef struct {
    char  level[128];       /* "<stage>/<file>.lev" relative to the root */
    int   task;
    int   frames;
    int   won;
    int   reached_exit;     /* hero touched the exit object */
    float exit_x;           /* x of the exit object center (0 = none) */
    float exit_y;           /* y of the exit object center */
    int   stuck;            /* gave up without progress */
    int   stuck_events;
    int   deaths;           /* observed life losses */
    float max_x;            /* rightmost progress */
    int   coins, coin_total;
    int   gems, gem_total;
    int   keys, key_total;
    int   garbage, garbage_total;
    int   monsters, monster_total;
    int   secrets, secret_total;
} PTReport;

static void pt_rect_of(const SCLevelObject *obj, float out[4])
{
    out[0] = fminf(obj->rect[0], obj->rect[2]);
    out[1] = fmaxf(obj->rect[1], obj->rect[3]);
    out[2] = fmaxf(obj->rect[0], obj->rect[2]);
    out[3] = fminf(obj->rect[1], obj->rect[3]);
}

static int pt_body_touches(const SCGame *game, const float r[4])
{
    return game->x - SC_PLAYER_HALF_WIDTH < r[2] &&
           game->x + SC_PLAYER_HALF_WIDTH > r[0] &&
           game->y < r[1] && game->y + SC_PLAYER_HEIGHT > r[3];
}

/* Is there something to stand on / bump into at (px, py)? */
static int pt_solid_at(const SCLevel *level, const SCGame *game, float px, float py)
{
    int i;
    if (game->ground_grid_collision) {
        int col = (int)floorf(px / 4.0f) + 128;
        int row = (int)floorf(py / 4.0f) + 33;
        if (col >= 0 && col < SC_LEVEL_W && row >= 0 && row < SC_LEVEL_H &&
            level->ground[1][row][col] > 0)
            return 1;
    }
    for (i = 0; i < level->object_count; i++) {
        const SCLevelObject *obj = &level->objects[i];
        float r[4];
        if (!pt_is_solid(obj->name)) continue;
        pt_rect_of(obj, r);
        if (px >= r[0] && px <= r[2] && py >= r[3] && py <= r[1]) return 1;
    }
    return 0;
}

static int pt_wall_ahead(const SCLevel *level, const SCGame *game, float dx)
 {
    return pt_solid_at(level, game, game->x + dx, game->y + 2.6f) ||
           pt_solid_at(level, game, game->x + dx, game->y + 4.2f);
}

static int pt_gap_ahead(const SCLevel *level, const SCGame *game, float dx)
 {
    return !pt_solid_at(level, game, game->x + dx, game->y - 1.0f);
}

static int pt_enemy_ahead(const SCGame *game, float dx)
{
    int i;
    for (i = 0; i < sc_game_enemy_count(game); i++) {
        const SCGameEnemy *e = sc_game_enemy(game, i);
        if (!e || !e->alive) continue;
        if (dx > 0.0f ? (e->x > game->x && e->x - game->x < dx)
                      : (e->x < game->x && game->x - e->x < -dx)) {
            if (fabsf(e->y - game->y) < 3.0f) return 1;
        }
    }
    return 0;
}

/*
 * Run the scripted player over one level.  Fills *rep; only the fields listed
 * at the top of PTReport are guaranteed to be build-independent.
 */
static void pt_run(const SCLevel *level, SCGame *game, PTReport *rep,
                   const char *label, int max_frames)
{
    unsigned char *seen = NULL;
    int frame, i;
    int last_progress = 0;
    int unstick_left = 0, unstick_mode = 0, stuck_events = 0;
    int jump_down = 0, jump_cooldown = 0, last_jump = -100;
    int drift_dir = 1, drift_until = -1;
    int respawn_grace = 0;
    float best_x = game->x;
    float anchor_x = game->x;
    float prev_x = game->x, prev_y = game->y;
    float target_x = 0.0f, target_y = 0.0f;
    int have_target = 0;

    memset(rep, 0, sizeof(*rep));
    snprintf(rep->level, sizeof(rep->level), "%s", label ? label : level->name);
    rep->task = level->task;

    if (level->object_count > 0)
        seen = (unsigned char *)calloc((size_t)level->object_count, 1);

    for (i = 0; i < level->object_count; i++) {
        const SCLevelObject *obj = &level->objects[i];
        if (pt_is_coin(obj->name)) rep->coin_total++;
        else if (pt_is_gem(obj->name)) rep->gem_total++;
        else if (pt_is_key(obj->name)) rep->key_total++;
        else if (pt_is_garbage(obj->name)) rep->garbage_total++;
        else if (pt_is_secret(obj->name)) rep->secret_total++;
        else if (sc_game_is_enemy_name(obj->name)) rep->monster_total++;
        else if (pt_is_exit(obj->name)) {
            rep->exit_x = (obj->rect[0] + obj->rect[2]) * 0.5f;
            rep->exit_y = (obj->rect[1] + obj->rect[3]) * 0.5f;
        }
    }

    for (frame = 0; frame < max_frames && !game->won; frame++) {
        int left = 0, right = 1, want_jump = 0;

        /* --- progress / stuck bookkeeping: displacement from an anchor
           point, not mere proximity to the rightmost x (a hero pinned at
           a wall by repeated jumps is NOT making progress) --- */
        if (game->x > best_x) best_x = game->x;
        /* The 2 s BT_DEATH/BT_DEATHFALL pause is not being stuck. */
        if (game->death_timer > 0.0f) last_progress = frame;
        if (fabsf(game->x - anchor_x) > 2.0f) {
            anchor_x = game->x;
            last_progress = frame;
        }
        rep->max_x = best_x;
        /* Respawn teleports are the build-independent death signal: both the
         * old full-reset and the new checkpoint respawn move the hero more
         * than 25 units in one frame, which no legal move can do. */
        if (frame > 0 && (fabsf(game->x - prev_x) > 25.0f ||
                          game->y - prev_y > 25.0f)) {
            rep->deaths++;
            /* Release all controls on the respawn frame; this stops the
               retry from repeating the exact jump phase that just died
               and keeps the scripted route deterministic across enemy AI
               changes. */
            respawn_grace = PT_RESPAWN_GRACE;
            last_progress = frame;
            anchor_x = game->x;
        }
        prev_x = game->x;
        prev_y = game->y;

        /* --- anti-stuck state machine --- */
        if (frame - last_progress > 200 && unstick_left <= 0) {
            stuck_events++;
            unstick_mode = (stuck_events - 1) % 4;
            unstick_left = 90 + 30 * unstick_mode;
            if (stuck_events > 25) {
                rep->stuck = 1;
                break;
            }
        }
        if (unstick_left > 0) {
            unstick_left--;
            switch (unstick_mode) {
            case 0:                     /* leap forward */
                right = 1;
                want_jump = (unstick_left % 25) == 0;
                break;
            case 1:                     /* back up and try again */
                right = 0; left = 1;
                want_jump = (unstick_left % 30) == 0;
                break;
            case 2:                     /* hop in place */
                right = 0;
                want_jump = (unstick_left % 18) == 0;
                break;
            default:                    /* long backtrack, no jumps: drop
                                           off upper routes to the ground
                                           route under platforms */
                right = 0; left = 1;
                want_jump = 0;
                break;
            }
            if (unstick_left == 0) last_progress = frame - 100;
        } else {
            /* --- task target seeking (task ids: 1 keys, 2 monsters,
             * 4 garbage, 5 boss; see curleveltask) --- */
            if (level->task == 1 || level->task == 4 ||
                level->task == 2 || level->task == 5) {
                if ((frame % 30) == 0) {
                    float best_d = 1e9f;
                    have_target = 0;
                    if (level->task == 2 || level->task == 5) {
                        for (i = 0; i < sc_game_enemy_count(game); i++) {
                            const SCGameEnemy *e = sc_game_enemy(game, i);
                            float d;
                            if (!e || !e->alive) continue;
                            d = fabsf(e->x - game->x) + fabsf(e->y - game->y);
                            if (d < best_d) {
                                best_d = d; target_x = e->x; target_y = e->y;
                                have_target = 1;
                            }
                        }
                    } else {
                        for (i = 0; i < level->object_count; i++) {
                            const SCLevelObject *obj = &level->objects[i];
                            float cx, cy, d;
                            int wanted = (level->task == 1) ?
                                         pt_is_key(obj->name) : pt_is_garbage(obj->name);
                            if (!wanted || (seen && seen[i])) continue;
                            cx = (obj->rect[0] + obj->rect[2]) * 0.5f;
                            cy = (obj->rect[1] + obj->rect[3]) * 0.5f;
                            d = fabsf(cx - game->x) + fabsf(cy - game->y);
                            if (d < best_d) {
                                best_d = d; target_x = cx; target_y = cy;
                                have_target = 1;
                            }
                        }
                    }
                }
                if (have_target && fabsf(game->y - target_y) > 3.0f &&
                    fabsf(game->x - target_x) <= 6.0f) {
                    /* Above/below the target but not aligned in y: drift
                     * persistently one way to walk off a ledge / bounce pad
                     * and drop to the target's level.  (Alternating every
                     * 90 frames parked the bot forever on a narrow block
                     * above a key in 4/level04.) */
                    if (frame >= drift_until) {
                        drift_dir = (frame / 180) & 1 ? -1 : 1;
                        drift_until = frame + 180;
                    }
                    right = drift_dir > 0;
                    left = !right;
                } else if (have_target && fabsf(game->x - target_x) > 1.5f) {
                    right = target_x > game->x;
                    left = !right;
                } else if (have_target) {
                    right = 0; left = 0;
                }
            }

            /* --- normal drive: hold right, jump for obstacles --- */
            if (game->on_ground) {
                if (pt_wall_ahead(level, game, 2.4f)) want_jump = 1;
                else if (pt_gap_ahead(level, game, 3.2f)) want_jump = 1;
                else if (pt_enemy_ahead(game, 5.0f)) want_jump = 1;
                else if (frame - last_jump >= PT_JUMP_INTERVAL) want_jump = 1;
            }
        }

        /* Target (key/trash) is below and nearly aligned: walk/drop toward
           it instead of bunny-hopping. A storm/cloud above the ledge caught
           the jump and kept the bot oscillating in 5/level01 once clouds
           stopped being solid one-way platforms (CCloudObj sinks 0.02/frame). */
        if (unstick_left <= 0 && have_target &&
            target_y < game->y - 3.0f &&
            fabsf(game->x - target_x) < 12.0f)
            want_jump = 0;

        /* --- final approach: the exit only opens for a cow standing in it,
         * so stop hopping and dock in the trigger box. Only dock when the
         * hero's feet are near the exit box height - on a ledge above the
         * exit the bot must keep moving and drop in. --- */
        if ((rep->exit_x != 0.0f || rep->exit_y != 0.0f) &&
            fabsf(game->x - rep->exit_x) < 12.0f &&
            game->y > rep->exit_y - 5.0f && game->y < rep->exit_y + 5.0f) {
            float d = game->x - rep->exit_x;
            want_jump = 0;
            if (d > 0.25f) { right = 0; left = 1; }
            else if (d < -0.25f) { right = 1; left = 0; }
            else { right = 0; left = 0; }
            /* (No unstick override here: forcing right while d > 6 parked
               the bot against the wall right of 6/level03's exit forever -
               docking idle inside the box is the win, from either side.) */
        }

        /* Bouncing on a trampoline: do not jump, just hold right and let
           the bounce carry the hero out of the pad's rect. */
        {
            int ti;
            for (ti = 0; ti < level->object_count; ti++) {
                const SCLevelObject *obj = &level->objects[ti];
                float r[4];
                if (strncmp(obj->name, "trampo", 6) != 0) continue;
                pt_rect_of(obj, r);
                if (pt_body_touches(game, r)) {
                    right = 1; left = 0; want_jump = 0;
                    break;
                }
            }
        }

        if (respawn_grace > 0) {
            respawn_grace--;
            right = 0; left = 0; want_jump = 0;
        }

        /* Pulse the jump key: the engine edge-triggers it. */
        if (want_jump && jump_cooldown <= 0) {
            jump_down = 1;
            jump_cooldown = 4;
            last_jump = frame;
        } else {
            jump_down = 0;
            if (jump_cooldown > 0) jump_cooldown--;
        }

        sc_game_update(game, level, PT_DT, left, right, jump_down, 0);
        if ((frame % 60) == 0)
            PT_LOG("[%s] f=%d x=%.1f y=%.1f vx=%.1f vy=%.1f og=%d hp=%d tgt=%.0f%d\n",
                   rep->level, frame, game->x, game->y, game->vx, game->vy,
                   game->on_ground, game->health, target_x, have_target);

        /* --- touch bookkeeping (before the won check so the last frame of a
         * winning run is counted too) --- */
        if (seen) {
            for (i = 0; i < level->object_count; i++) {
                const SCLevelObject *obj = &level->objects[i];
                float r[4];
                int interesting;
                if (seen[i]) continue;
                interesting = pt_is_gem(obj->name) || pt_is_key(obj->name) ||
                              pt_is_garbage(obj->name) || pt_is_secret(obj->name) ||
                              pt_is_exit(obj->name);
                if (!interesting) continue;
                pt_rect_of(obj, r);
                if (!pt_body_touches(game, r)) continue;
                seen[i] = 1;
                if (pt_is_gem(obj->name)) rep->gems++;
                else if (pt_is_key(obj->name)) rep->keys++;
                else if (pt_is_garbage(obj->name)) rep->garbage++;
                else if (pt_is_secret(obj->name)) rep->secrets++;
                else if (pt_is_exit(obj->name)) rep->reached_exit = 1;
            }
        }
        if (game->won) break;
    }

    rep->frames = frame;
    rep->stuck_events = stuck_events;
    rep->won = game->won;
    rep->coins = game->coins;
    if (game->coin_total > 0) rep->coin_total = game->coin_total;
    rep->monsters = game->kills;
    free(seen);
}

static void pt_print_row(const PTReport *r)
{
    printf("%-18s task=%d won=%d exit=%s coins=%d/%d gems=%d/%d keys=%d/%d "
           "garbage=%d/%d monsters=%d/%d secrets=%d/%d deaths=%d stuck=%d "
           "frames=%d max_x=%.0f\n",
           r->level, r->task, r->won, r->reached_exit ? "reached" : "missing",
           r->coins, r->coin_total, r->gems, r->gem_total,
           r->keys, r->key_total, r->garbage, r->garbage_total,
           r->monsters, r->monster_total, r->secrets, r->secret_total,
           r->deaths, r->stuck_events, r->frames, r->max_x);
}

#endif /* PLAYTHROUGH_BOT_H */
