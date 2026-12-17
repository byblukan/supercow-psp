#include "sc_tex.h"
#include <pspgu.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int valid_texture_dimension(unsigned int dimension)
{
    return dimension > 0 && dimension <= 512 &&
           (dimension & (dimension - 1)) == 0;
}

int sc_tex_load_rgba(const char *path, SCTex *out)
{
    FILE *f;
    char magic[4];
    unsigned short w, h;
    unsigned int fmt = 0, bytes_per_pixel, size;
    long file_size;

    if (!out) return -1;
    /* Re-loading into a used struct must not leak the previous pixels
       (level reloads reuse the same SCTex slots; ~1.5 MB per entry). */
    free(out->data);
    memset(out, 0, sizeof(*out));
    f = fopen(path, "rb");
    if (!f) return -2;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCPT", 4) != 0 ||
        fread(&w, sizeof(w), 1, f) != 1 ||
        fread(&h, sizeof(h), 1, f) != 1 ||
        fread(&fmt, sizeof(fmt), 1, f) != 1) {
        fclose(f);
        return -3;
    }
    if (fmt > 3) { fclose(f); return -4; }
    if (!valid_texture_dimension(w) || !valid_texture_dimension(h)) {
        fclose(f);
        return -7;
    }

    bytes_per_pixel = fmt == 0 ? 4u : 2u;
    size = (unsigned int)w * (unsigned int)h * bytes_per_pixel;
    if (fmt >= 2 && (((unsigned int)w * bytes_per_pixel) & 15u) != 0) {
        fclose(f);
        return -7;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (file_size = ftell(f)) < 0 ||
        file_size != 12L + (long)size || fseek(f, 12, SEEK_SET) != 0) {
        fclose(f);
        return -8;
    }

    out->w = w;
    out->h = h;
    out->psm = fmt == 0 ? GU_PSM_8888 : (fmt == 3 ? GU_PSM_5650 : GU_PSM_4444);
    out->swizzled = fmt >= 2;
    out->bufw = w;
    out->bytes = size;
    out->data = malloc(size);
    if (!out->data) { fclose(f); memset(out, 0, sizeof(*out)); return -5; }
    if (fread(out->data, 1, size, f) != size) {
        free(out->data);
        memset(out, 0, sizeof(*out));
        fclose(f);
        return -6;
    }
    fclose(f);
    return 0;
}

void sc_tex_free(SCTex *t)
{
    if (!t) return;
    if (t->data) free(t->data);
    memset(t, 0, sizeof(*t));
}
