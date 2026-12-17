#include "sc_camera.h"
#include <math.h>

#define PI 3.14159265f

static float clamp(float x, float lo, float hi)
{
    return fmaxf(lo, fminf(hi, x));
}

static float centre_x(const SCGame *g, float x, float zoom)
{
    float half = SC_CAMERA_WIDTH / (2 * zoom);
    float left = g->bounds.left + half, right = g->bounds.right - half;
    if (left > right) return (left + right) * 0.5f;
    return clamp(x, left, right);
}

/* SuperCowGame.GameCalculateCamera uses the hero's altitude relative to
   the obstacle tops. At 14 px/unit reserve space for the PSP's lower HUD. */
static float ground_bias(const SCGame *g)
{
    float altitude = (g->y - g->bounds.bottom) / (g->bounds.top - g->bounds.bottom);
    return clamp(6.5f * (1 - altitude), 1.5f, 5.0f);
}

static void track_x(SCCamera *c, const SCGame *g)
{
    float margin = SC_CAMERA_WIDTH / (2 * SC_CAMERA_ZOOM) - 3.0f;
    /* Allow the hero to step past the last solid tile without disappearing. */
    c->x = clamp(centre_x(g, g->x, SC_CAMERA_ZOOM), g->x - margin, g->x + margin);
}

void sc_camera_reset(SCCamera *c, const SCGame *g)
{
    *c = (SCCamera){.zoom = SC_CAMERA_ZOOM, .deaths = g->deaths};
    track_x(c, g);
    c->y = c->follow_y = g->y + ground_bias(g);
}

void sc_camera_follow(SCCamera *c, const SCGame *g, float dt, int down)
{
    if (g->deaths != c->deaths) {
        int seen = c->boss_seen;
        sc_camera_reset(c, g);
        c->boss_seen = seen;
        return;
    }
    dt = clamp(dt, 0, 0.05f);
    track_x(c, g);
    float half = SC_CAMERA_HEIGHT / (2 * SC_CAMERA_ZOOM);
    float bias = ground_bias(g);
    int looking = down && g->on_ground && !g->on_liana && !g->won;
    c->look_down = clamp(c->look_down + dt * (looking ? 15 : -12), 0, 5);
    float target = g->y + bias - c->look_down;
    if (g->won) {
        c->victory = fminf(1, c->victory + dt / 5.5f);
        target += (g->y + 2.5f - target) * c->victory;
    }
    if (g->on_ground || g->on_liana || g->won) {
        float d = target - c->follow_y;
        float rate = (looking || c->look_down > 0) ? 5.0f : 2.0f;
        float step = fmaxf(4.0f, fabsf(d) * rate) * dt;
        c->follow_y += clamp(d, -step, step);
    } else if (g->vy < 0) {
        /* Stay at the apex until the falling hero reaches the normal offset. */
        c->follow_y = fminf(c->follow_y, target);
    }
    /* The original lets the feet rise four units above centre. Reserve
       another two units above the head for the short PSP viewport. */
    float rise = fminf(4.0f, half - SC_PLAYER_HEIGHT - 2.0f);
    c->follow_y = clamp(c->follow_y, g->y - rise, g->y + half - 3.0f);
    if (!g->won && ((g->sound_events & SC_EVENT(HARD_LANDING)) ||
        ((g->sound_events & SC_EVENT(KILL)) && g->hypershoes_timer > 0)))
        c->shake = 0.2f;
    c->y = c->follow_y;
    if (c->shake > 0) {
        c->y -= 0.12f * sinf(5 * PI * (1 - c->shake * 5)) * (c->shake * 5);
        c->shake = fmaxf(0, c->shake - dt);
    }
}

float sc_camera_background(const SCCamera *c, const SCGame *g)
{
    float h = (c->y - g->bounds.bottom - 6.5f) / (g->bounds.top - g->bounds.bottom - 13);
    return clamp(h, 0, 1) - 0.5f;
}

int sc_camera_intro(SCCamera *c, const SCGame *g, float dt, int skip)
{
    if (!g->has_boss || (c->boss_seen && c->intro_time <= 0)) return 0;
    if (!c->boss_seen) {
        for (int i = 0; i < g->enemy_count; i++) {
            const SCGameEnemy *e = &g->enemies[i];
            if (e->kind != SC_ENEMY_BOSS || !e->alive ||
                fabsf(e->x - g->x) > SC_CAMERA_WIDTH / (2 * SC_CAMERA_ZOOM) + 1 ||
                fabsf(e->y - g->y) > SC_CAMERA_HEIGHT / (2 * SC_CAMERA_ZOOM)) continue;
            c->boss_seen = 1;
            c->boss_x = e->x;
            c->boss_y = e->y + e->height * 0.5f;
            c->intro_time = 3;
            break;
        }
        if (!c->boss_seen) return 0;
    }
    c->intro_time = skip ? 0 : fmaxf(0, c->intro_time - clamp(dt, 0, 0.05f));
    /* Ease into the close-up and back. Limit magnification for tall bosses. */
    float t = sinf(PI * (c->intro_time / 3));
    float a = t * t;
    c->zoom = SC_CAMERA_ZOOM / (1 - 0.24f * a);
    track_x(c, g);
    c->x += (centre_x(g, c->boss_x, c->zoom) - c->x) * a;
    c->y = c->follow_y + (c->boss_y - c->follow_y) * a;
    return 1;
}
