#ifndef SC_VISUAL_H
#define SC_VISUAL_H
#include <math.h>

static inline int sc_salute_ready(int rows, int percent)
{
    return rows >= 6 && percent == 100;
}

/* Left and right volleys start with the two results-screen cues. */
static inline float sc_salute_age(float elapsed, int side, int *cycle)
{
    float local = elapsed - 0.5f * side;
    if (local < 0) return -1;
    *cycle = (int)(local / 1.4f);
    return local - 1.4f * *cycle;
}

/* Xbox CLevelObj.DrawWaterfall. UVs are measured from the top of
   the original stream, even when only its lower part is on screen. */
typedef struct {
    float x0, y0, x1, y1, u0, v0, u1, v1;
} SCWaterQuad;

static inline int sc_water_quad(SCWaterQuad *q, const float rect[4], int pass,
                                float seconds, float left, float bottom,
                                float right, float top)
{
    float l = fminf(rect[0], rect[2]), r = fmaxf(rect[0], rect[2]);
    float b = fminf(rect[1], rect[3]), t = fmaxf(rect[1], rect[3]);
    if (pass >= 2) {
        b = t - 1.5f;
        t += 0.5f;
        if (pass == 3) {
            float dx = 0.05f * sinf(seconds * 2.1f);
            float dy = 0.05f * cosf(seconds * 3.8f);
            l += dx; r += dx; b += dy; t += dy;
        }
    }
    q->x0 = fmaxf(l, left); q->x1 = fminf(r, right);
    q->y0 = fmaxf(b, bottom); q->y1 = fminf(t, top);
    if (q->x0 >= q->x1 || q->y0 >= q->y1) return 0;
    q->u0 = (q->x0 - l) / (r - l);
    q->u1 = (q->x1 - l) / (r - l);
    if (pass == 3) {
        q->u0 = 1 - q->u0;
        q->u1 = 1 - q->u1;
    }
    if (pass < 2) {
        /* 128 texels at 32 texels per unit. Keep UVs small on tall falls. */
        float start = (t - q->y1) * 0.25f - seconds * (pass ? 2.5f : 1.2f);
        q->v1 = start - floorf(start);
        q->v0 = q->v1 + (q->y1 - q->y0) * 0.25f;
    } else {
        q->v1 = (t - q->y1) * 0.5f;
        q->v0 = (t - q->y0) * 0.5f;
    }
    return 1;
}

/* Xbox camerapos.x is the view translation (-camera_x). Advancing U
   moves the sampled scenery left as the player travels right. */
static inline float sc_bg_scroll(float camera_x, float speed, float width,
                                 float seconds, float wind)
{
    return camera_x * 32.0f * speed + seconds * wind * 0.01f * width;
}

/* Return the left edge of the first visible copy, including partial
   sprites when their centres are already off the left of the screen. */
static inline float sc_bg_first(float viewport, float width, float step, float scroll)
{
    float right = fmodf((viewport + width) * 0.5f - scroll, step);
    if (right <= 0.0f) right += step;
    return right - width;
}

/* SuperCowGame.DrawPlatform and DrawDynPlatform use four square
   sections. Only the interior sections repeat. */
static inline int sc_span_section(int i, int count) {
    if (i == count - 1) return 3;
    return i <= 2 ? i : 1 + i % 2;
}

static inline float sc_hint_visibility(float dx, float dy) {
    float d2 = dx*dx + dy*dy;
    if (d2 >= 144.0f) return 0;
    if (d2 <= 100.0f) return 1;
    return (12.0f - sqrtf(d2)) * 0.5f;
}
/* Keep the player readable even behind several overlapping bushes. */
static inline float sc_foliage_opacity(float dx, float dy, float hw, float hh) {
    float gap = fmaxf(fabsf(dx) - hw, fabsf(dy) - hh);
    return 0.18f + 0.82f * fminf(1, fmaxf(0, gap / 3.0f));
}
#endif
