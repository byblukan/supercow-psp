#ifndef SC_SPRITE_H_INCLUDED
#define SC_SPRITE_H_INCLUDED

#include "sc_tex.h"

#define SC_SPRITE_MAX_ITEMS 128

typedef struct {
    char name[64];
    unsigned short page, x, y, w, h;
} SCSpriteItem;

typedef struct {
    SCTex textures[2];
    SCSpriteItem items[SC_SPRITE_MAX_ITEMS];
    int page_count;
    int count;
} SCSpriteAtlas;

int sc_sprite_atlas_load(SCSpriteAtlas *atlas, const char *index_path,
                         const char *texture_path0, const char *texture_path1);
void sc_sprite_atlas_free(SCSpriteAtlas *atlas);
const SCSpriteItem *sc_sprite_atlas_find(const SCSpriteAtlas *atlas,
                                         const char *name);

#endif
