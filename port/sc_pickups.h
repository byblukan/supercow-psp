#ifndef SC_PICKUPS_H
#define SC_PICKUPS_H
#include <string.h>

/* Order shared with tools/build_pickups.py. Each strip uses 16 cells. */
static const char *const sc_pickups[] = {
    "gold", "gem1", "gem2", "gem3", "sack", "pot", "nugget",
    "bracelet", "brooch1", "crown", "goblet", "locket1", "perl",
    "rings1", "rings2", "rings3", "scepter", "life", "pack", "aid", "key"
};
#define SC_PICKUP_COUNT ((int)(sizeof(sc_pickups) / sizeof(sc_pickups[0])))
#define SC_PICKUP_CELL 26
#define SC_PICKUP_COLS (512 / SC_PICKUP_CELL)

/* sprites/garbage.4444 layout (256x256, built by tools/build_pickups.py):
   3 flower cells of 128x128 at (0,0),(128,0),(0,128) for barrel/bag/box,
   then four 64x64 particle cells in the bottom-right 128x128 quadrant:
   dust cloud (particles.tga frame 25) and petals (frames 24,16,12). */
#define SC_GARBAGE_TEX_SIZE 256
#define SC_GARBAGE_FLOWER_CELL 128
#define SC_GARBAGE_PARTICLE_CELL 64

static inline int sc_pickup_index(const char *name)
{
    for (int i = 0; i < SC_PICKUP_COUNT; i++)
        if (!strcmp(name, sc_pickups[i])) return i;
    return -1;
}

static inline int sc_pickup_cell(int index, unsigned int ms, unsigned int seed)
{
    /* Every other 40 ms frame, retaining the original 1.28 s period. */
    return index * 16 + ((ms / 80u + seed * 7u) & 15u);
}
#endif
