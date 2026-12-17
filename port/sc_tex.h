#ifndef SC_TEX_H
#define SC_TEX_H
#include <psptypes.h>
typedef struct {
    unsigned short w;
    unsigned short h;
    unsigned int psm; /* GU_PSM_8888, GU_PSM_4444 or GU_PSM_5650 */
    int swizzled;
    unsigned int bufw;
    void *data; /* static VRAM/RAM pointer */
    unsigned int bytes;
} SCTex;
int sc_tex_load_rgba(const char *path, SCTex *out); /* SCPT texture */
void sc_tex_free(SCTex *t);
#endif
