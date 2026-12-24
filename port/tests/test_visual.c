#include "sc_visual.h"
#include "sc_pickups.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    int cycle = 0;
    assert(!sc_salute_ready(5, 100) && !sc_salute_ready(6, 99));
    assert(sc_salute_ready(6, 100));
    assert(sc_salute_age(0, 0, &cycle) == 0 && cycle == 0);
    assert(sc_salute_age(0.49f, 1, &cycle) < 0);
    assert(sc_salute_age(0.5f, 1, &cycle) == 0);
    assert(sc_salute_age(1.4f, 0, &cycle) == 0 && cycle == 1);
    /* Rightward travel increases U and decreases sprite screen X.
       Wind also moves both kinds of plane when the camera is still. */
    for (int dir = -1; dir <= 1; dir += 2) {
        float scroll = sc_bg_scroll(dir * 2, 0.5f, 256, 0, 0);
        assert(scroll == dir * 32);
        assert(sc_bg_first(1000, 256, 500, scroll) == -128 - scroll);
        assert(sc_bg_first(1000, 256, 500, scroll + 500) == -128 - scroll);
    }
    assert(sc_bg_scroll(0, 0, 256, 10, 5) == 128);
    assert(sc_bg_scroll(0, 0, 256, 10, -5) == -128);
    assert(sc_bg_scroll(30, 0, 256, 0, 0) == 0);
    /* The same crest moves downward at two speeds, with no phase
       reset when the camera clips the top of a tall stream. */
    SCWaterQuad q;
    const float fall[4] = {-2, 20, 2, -60};
    for (int pass = 0; pass < 2; ++pass) {
        float speed = pass ? 2.5f : 1.2f;
        assert(sc_water_quad(&q, fall, pass, 0.1f, -1, -8, 3, 8));
        assert(fabsf(q.v1 - (1 - 0.1f * speed)) < 0.0001f);
        assert(fabsf(q.v0 - q.v1 - 4) < 0.0001f);
        assert(q.u0 == 0.25f && q.u1 == 1);
        assert(sc_water_quad(&q, fall, pass, 0.1f, -1, -8, 3, 4));
        assert(fabsf(q.v1 - (1 - 0.1f * speed)) < 0.0001f);
    }
    assert(!sc_water_quad(&q, fall, 2, 0, -3, -8, 3, 8));
    assert(sc_water_quad(&q, fall, 2, 0, -3, 16, 3, 22));
    assert(q.y1 == 20.5f && q.y0 == 18.5f && q.v1 == 0 && q.v0 == 1);
    assert(sc_water_quad(&q, fall, 3, 0, -3, 16, 3, 22));
    assert(q.u0 == 1 && q.u1 == 0);
    const int sections[] = {0, 1, 2, 2, 1, 2, 1, 3};
    assert(sc_span_section(0, 1) == 3);
    assert(sc_span_section(0, 2) == 0);
    assert(sc_span_section(1, 2) == 3);
    for (int i = 0; i < 8; i++)
        assert(sc_span_section(i, 8) == sections[i]);
    assert(sc_hint_visibility(6, -8) == 1);
    assert(sc_hint_visibility(-11, 0) == 0.5f);
    assert(sc_hint_visibility(0, 12) == 0);
    assert(sc_hint_visibility(9, 9) == 0);
    assert(sc_foliage_opacity(0, -2, 4, 4) == 0.18f);
    assert(sc_foliage_opacity(7, 0, 4, 4) == 1);
    assert(fabsf(sc_foliage_opacity(-5.5f, 0, 4, 4) - 0.59f) < 0.001f);
    for (int i = 0; i < SC_PICKUP_COUNT; i++) {
        assert(sc_pickup_index(sc_pickups[i]) == i);
        assert(sc_pickup_cell(i, 0, 0) == i * 16);
        assert(sc_pickup_cell(i, 1279, 0) == i * 16 + 15);
        assert(sc_pickup_cell(i, 1280, 0) == i * 16);
    }
    assert(sc_pickup_index("coin1") == -1);
    assert(sc_pickup_index("key") >= 0);
    assert(SC_PICKUP_COUNT * 16 + 6 <= SC_PICKUP_COLS * (512 / SC_PICKUP_CELL));
    puts("PASS: waterfalls, background scrolling, platform sections, hint visibility, foliage and pickup frames");
}
