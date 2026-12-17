#include "sc_sprite.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SC_SPRITE_INDEX_HEADER_SIZE 14
#define SC_SPRITE_INDEX_RECORD_SIZE 74

static unsigned short read_u16(const unsigned char *p)
{
    return (unsigned short)(p[0] | ((unsigned short)p[1] << 8));
}

void sc_sprite_atlas_free(SCSpriteAtlas *atlas)
{
    int i;
    if (!atlas) return;
    for (i = 0; i < 2; i++) sc_tex_free(&atlas->textures[i]);
    memset(atlas, 0, sizeof(*atlas));
}

int sc_sprite_atlas_load(SCSpriteAtlas *atlas, const char *index_path,
                         const char *texture_path0, const char *texture_path1)
{
    const char *texture_paths[2] = {texture_path0, texture_path1};
    unsigned char header[SC_SPRITE_INDEX_HEADER_SIZE];
    unsigned char record[SC_SPRITE_INDEX_RECORD_SIZE];
    FILE *file;
    unsigned short version, count, width, height, page_count;
    int i;

    if (!atlas || !index_path || !texture_path0) return -1;
    memset(atlas, 0, sizeof(*atlas));
    file = fopen(index_path, "rb");
    if (!file) return -1;
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "SCSI", 4) != 0) {
        fclose(file);
        return -1;
    }
    version = read_u16(header + 4);
    count = read_u16(header + 6);
    width = read_u16(header + 8);
    height = read_u16(header + 10);
    page_count = read_u16(header + 12);
    if (version != 1 || count > SC_SPRITE_MAX_ITEMS || width == 0 || height == 0 ||
        page_count == 0 || page_count > 2 || !texture_paths[page_count - 1]) {
        fclose(file);
        return -1;
    }
    for (i = 0; i < count; i++) {
        SCSpriteItem *item = &atlas->items[i];
        if (fread(record, 1, sizeof(record), file) != sizeof(record)) {
            fclose(file);
            sc_sprite_atlas_free(atlas);
            return -1;
        }
        memcpy(item->name, record, sizeof(item->name));
        item->name[sizeof(item->name) - 1] = '\0';
        item->page = read_u16(record + 64);
        item->x = read_u16(record + 66);
        item->y = read_u16(record + 68);
        item->w = read_u16(record + 70);
        item->h = read_u16(record + 72);
        if (!item->name[0] || item->page >= page_count || !item->w || !item->h ||
            (unsigned int)item->x + item->w > width ||
            (unsigned int)item->y + item->h > height) {
            fclose(file);
            sc_sprite_atlas_free(atlas);
            return -1;
        }
        atlas->count++;
    }
    if (fgetc(file) != EOF) {
        fclose(file);
        sc_sprite_atlas_free(atlas);
        return -1;
    }
    fclose(file);
    atlas->page_count = page_count;
    for (i = 0; i < page_count; i++) {
        if (sc_tex_load_rgba(texture_paths[i], &atlas->textures[i]) != 0 ||
            atlas->textures[i].w != width || atlas->textures[i].h != height) {
            sc_sprite_atlas_free(atlas);
            return -1;
        }
    }
    return atlas->count;
}

const SCSpriteItem *sc_sprite_atlas_find(const SCSpriteAtlas *atlas,
                                         const char *name)
{
    int i;
    if (!atlas || !name) return NULL;
    for (i = 0; i < atlas->count; i++)
        if (strcmp(atlas->items[i].name, name) == 0)
            return &atlas->items[i];
    return NULL;
}
