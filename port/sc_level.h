#ifndef SC_LEVEL_H_INCLUDED
#define SC_LEVEL_H_INCLUDED

#include <stdint.h>

/* Supercow .lev ground grid: 6 layers, 256 columns, 64 rows. */
#define SC_LEVEL_W      256
#define SC_LEVEL_H      64
#define SC_LEVEL_LAYERS 6
#define SC_LEVEL_MAX_OBJECTS 4096

typedef struct {
    char         name[64];
    float        rect[4];   /* left, top, right, bottom */
    int          draw_layer;
    float        rotation;
    float        end_pos[2];
    int          inverted;
    char         extra[128];
} SCLevelObject;

typedef struct {
    char          name[128];
    int           background;
    int           task;
    int           music;
    int           object_count;
    SCLevelObject *objects;

    /* [layer][row y][column x]; row 0 is the BOTTOM cell (Xbox
     * Ground.ar_ground num 0, world y=(row-32)*4).  The text .lev stores
     * rows top-first; sc_level_load reverses them into this layout. */
    int16_t ground[SC_LEVEL_LAYERS][SC_LEVEL_H][SC_LEVEL_W];
} SCLevel;

/* Returns 0 on success, -1 on error. Use sc_level_error() for details. */
int  sc_level_load(SCLevel *level, const char *path);
void sc_level_free(SCLevel *level);
const char *sc_level_error(void);

#endif /* SC_LEVEL_H_INCLUDED */
