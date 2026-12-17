#include "../sc_sprite.h"

#include <stdio.h>

int main(int argc, char **argv)
{
    const char *index_path = argc > 1 ? argv[1] : "dist/PSP/GAME/SUPERCOW/sprites/levelobj_atlas.idx";
    const char *texture0 = argc > 2 ? argv[2] : "dist/PSP/GAME/SUPERCOW/sprites/levelobj_atlas0.4444";
    const char *texture1 = argc > 3 ? argv[3] : "dist/PSP/GAME/SUPERCOW/sprites/levelobj_atlas1.4444";
    SCSpriteAtlas atlas;
    const SCSpriteItem *house, *bush, *decor;
    int count = sc_sprite_atlas_load(&atlas, index_path, texture0, texture1);
    if (count <= 0) { fprintf(stderr, "sprite atlas failed to load\n"); return 1; }
    if (atlas.page_count < 1 || atlas.page_count > 2 ||
        atlas.textures[0].w != 512 || atlas.textures[0].h != 512 ||
        !atlas.textures[0].data ||
        (atlas.page_count == 2 && (!atlas.textures[1].data ||
                                   atlas.textures[1].w != 512 || atlas.textures[1].h != 512))) {
        fprintf(stderr, "sprite atlas texture has unexpected dimensions or no data\n");
        sc_sprite_atlas_free(&atlas);
        return 1;
    }
    house = sc_sprite_atlas_find(&atlas, "house1");
    bush = sc_sprite_atlas_find(&atlas, "bush3");
    decor = sc_sprite_atlas_find(&atlas, "decor14");
    if (!house || !house->w || !house->h || !bush || !bush->w || !bush->h ||
        !decor || !decor->w || !decor->h ||
        sc_sprite_atlas_find(&atlas, "missing-sprite") != NULL) {
        fprintf(stderr, "sprite atlas lookup failed\n");
        sc_sprite_atlas_free(&atlas);
        return 1;
    }
    printf("PASS: %d level sprites, %d pages (house, bush, decor found)\n",
           count, atlas.page_count);
    sc_sprite_atlas_free(&atlas);
    return 0;
}
