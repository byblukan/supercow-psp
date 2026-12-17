#ifndef SC_CAMERA_H
#define SC_CAMERA_H

#include "sc_game.h"

#define SC_CAMERA_ZOOM 14.0f
#define SC_CAMERA_WIDTH 480.0f
#define SC_CAMERA_HEIGHT 272.0f

typedef struct {
    float x, y, zoom;           /* world-space centre and pixels per unit */
    float follow_y, look_down, shake, victory;
    int deaths, boss_seen;
    float intro_time, boss_x, boss_y;
} SCCamera;

void sc_camera_reset(SCCamera *c, const SCGame *g);
void sc_camera_follow(SCCamera *c, const SCGame *g, float dt, int down);
float sc_camera_background(const SCCamera *c, const SCGame *g);
/* Returns true while the boss introduction owns the view and physics pauses. */
int sc_camera_intro(SCCamera *c, const SCGame *g, float dt, int skip);

#endif
