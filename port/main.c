#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspdebug.h>
#include <pspthreadman.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspge.h>
#include <psputils.h>
#include <pspgum.h>
#include <psppower.h>

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <malloc.h>
#include <dirent.h>
#include <unistd.h>

#include "sc_level.h"
#include "sc_tex.h"
#include "sc_game.h"
#include "sc_camera.h"
#include "sc_visual.h"
#include "sc_text.h"
#include "sc_pickups.h"
#include "sc_tips.h"
#include "sc_character.h"
#include "sc_enemy_pose.h"
#include "sc_sprite.h"
#include "sc_audio.h"
#include "sc_prof.h"

#ifndef BUILD_NUM
#define BUILD_NUM 0
#endif

PSP_MODULE_INFO("SupercowPSP", PSP_MODULE_USER, 1, 0);
/* newlib's default main-thread priority is 0x20; the audio (0x15) and
   narration (0x18) workers were therefore ABOVE the main thread and
   preempted it mid-frame for 10-25 ms Vorbis decode bursts.  Pin the
   main thread at 0x14 so worker threads only run while it waits on GE
   or vblank. */
PSP_MAIN_THREAD_PRIORITY(0x14);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define BUF_WIDTH  (512)
#define SCR_WIDTH  (480)
#define SCR_HEIGHT (272)
/* Dynamic resolution for the level screen (build79): the world
   renders into a 352x200 VRAM target through a scaled GE viewport
   (all drawing code stays in 480x272 space), then blits upscale
   strips + native-res HUD. Framebuffers are 5650 (build79) which
   also frees the VRAM the target lives in. NULL target (alloc fail)
   falls back to the native single-pass path. */
#define DYN_W (352)
#define DYN_H (200)
/* build80: dynres reverted - viewport-scaled target rendered
   zoomed/cropped on hardware (PPSSPP masked it). FB back to 8888. */
#define FB_PSM GU_PSM_8888
#define MAX_VERTS  (65536)
#define MAX_TVERTS (131072)
#define MAX_COW_TVERTS (4096)
#define MAX_SPRITE_TVERTS (4096)
#define MAX_OBJECT_SPRITE_TVERTS (2048)
#define COW_FALLBACK_SCALE (0.95f)

typedef struct {
    unsigned int color;
    float x, y, z;
} CVertex;

typedef struct {
    float u, v;
    float x, y, z;
} TVertex;

static unsigned int gu_list[262144] __attribute__((aligned(16)));
static CVertex verts[MAX_VERTS] __attribute__((aligned(16)));
static TVertex tverts[MAX_TVERTS] __attribute__((aligned(16)));
static int world_vertex_count;
static void *fbp0 = NULL, *fbp1 = NULL, *zbp = NULL;
static void *dyn_target = NULL; /* DYN_W x DYN_H x 4 VRAM, at boot */
static SCLevel level;
static SCGame game;
static SCCharacter cow;
static float cow_shock_time;
static float cow_center_y, cow_floor_z, cow_scale;
typedef struct {
    const char *name;
    SCCharacter character;
    SCTex tex;          /* native character texture from <name>.chr */
    int tex_ok;
    float center, floor, width, height;
    const char *manifest;
    const char *clips[SC_ENEMY_ANIM_COUNT];
    int frontal;
} EnemyModel;
static EnemyModel enemy_models[] = {
#define SC_MODEL(id, file, base, loop, action, fall) \
    { .name = #id, .manifest = #file, .clips = {#base, #loop, #action, #fall} },
#include "sc_enemy_models.def"
#undef SC_MODEL
};
static SCSpriteAtlas level_sprites;
static int level_sprites_ok;

/* Per-level object classification, computed ONCE in
 * classify_level_objects() (called from load_level_setup). Measured
 * build71: re-deriving these from obj->name every frame (strcmp /
 * strncmp / atoi chains + linear atlas searches, repeated over up to
 * 16 platform types x 6 layers) cost 96 ms of the 99 ms level draw
 * budget on PSP-1000. BSS arrays (no malloc: the level heap is tight),
 * indexed by level-object index, rebuilt on every level load. */
#define OBJC_START    0x01u
#define OBJC_ENEMY    0x02u
#define OBJC_BRIDGE   0x04u
#define OBJC_EXIT     0x08u
#define OBJC_DEDICATED 0x10u /* start | coin | platform | trampoline | bridge */
#define OBJC_FOLIAGE  0x80u
#define OBJC_HAND     0x40u
#define OBJC_FENCE    0x20u
static short obj_atlas_idx[SC_LEVEL_MAX_OBJECTS];      /* sprite item or -1 */
static signed char obj_coin_type[SC_LEVEL_MAX_OBJECTS];     /* -1..2 */
static signed char obj_platform_type[SC_LEVEL_MAX_OBJECTS]; /* -1..15 */
static signed char obj_tramp_type[SC_LEVEL_MAX_OBJECTS];    /* -1..3 */
static unsigned char obj_flags[SC_LEVEL_MAX_OBJECTS];
/* Compact per-object draw metadata: avoids touching the 228-byte
 * SCLevelObject stride for layer checks and string dispatches on every
 * frame/layer (PSP D-cache is 16 KB). */
static unsigned char obj_layer[SC_LEVEL_MAX_OBJECTS];
static unsigned char obj_xflags[SC_LEVEL_MAX_OBJECTS];
#define OBJX_LIGHT     0x01u
#define OBJX_WATER3    0x02u
#define OBJX_RAKE      0x04u
#define OBJX_CHASM     0x08u
#define OBJX_WATERFALL 0x10u
#define OBJX_CLOUD2    0x20u
/* Objects that may emit fallback geometry in build_objects(): exit,
 * bridge, or trampoline.  Everything else was skipped after reading
 * the full 228-byte object; pre-filter once at level load. */
static short obj_fallback_ids[SC_LEVEL_MAX_OBJECTS];
static int obj_fallback_count;
/* Object indices grouped by draw kind, in one arena (the kinds are
 * disjoint by name, so total entries <= object_count): platforms by
 * texture type, then coins, trampolines, bridges. */
static short obj_list[SC_LEVEL_MAX_OBJECTS];
/* Cached goal candidates for the original compass/task arrow: the exit
   object (shown as the end-of-level pointer once the exit is open or on
   taskless levels) and key/gem/garbage objects selected by the level task. */
static int exit_object_index = -1;
static short task_goal_ids[SC_LEVEL_MAX_OBJECTS];
static int task_goal_count;
static short obj_plat_off[17], obj_coin_off[4], obj_tramp_off[5], obj_bridge_off[2];
/* Atlas-sprite candidates per draw layer (disjoint from the lists
 * above: dedicated/enemy objects are excluded), same arena. The
 * sprite layer used to rescan every object once per layer (6x the
 * object array streamed through the 16 KB D-cache every frame). */
static short obj_sprite_off[7]; /* SC_LEVEL_LAYERS + 1 entries */
/* Indexed by draw-list slot, so the horizontal cull reads sequentially. */
static struct { float x, y, radius; } sprite_span[SC_LEVEL_MAX_OBJECTS];
static SCTex ground_tex[5];
static SCTex cow_tex;
static SCTex platform_tex[16];
static SCTex trampoline_tex[4];
static SCTex trampoline_pressed_tex[4];
static SCTex bridge_tex[2];
static SCTex coin_tex[3];
#define UI_HEART 13
#define UI_TEX_COUNT (UI_HEART + 1)
static SCTex ui_tex[UI_TEX_COUNT];
static int ui_tex_ok[UI_TEX_COUNT];
/* ui_tex indices: 0 scorebar, 1 lifebar, 2 levelbar, 3 taskbar, 4 button,
   5 lifebar2 (HP fill), 6..9 taskicon1..4, 10 jump, 11 horseshoe, 12 firmness */
static int ground_tex_ok[5];
static int platform_tex_ok[16];
static int trampoline_tex_ok[4];
static int trampoline_pressed_tex_ok[4];
static int bridge_tex_ok[2];
static int coin_tex_ok[3];
static int cow_ok;
static const char *startup_error;
static TVertex cow_tverts[MAX_COW_TVERTS] __attribute__((aligned(16)));
/* Menu hero orientation (original MenuScreen zrot_delta(160) with
   facing-camera default): front 3/4 view, ~110 deg yaw around the
   model up axis in the port's side-projection terms.  The banjo
   (model space, drum head on the -Y face) takes the same yaw. */
#define MENU_YAW_CA (-0.3420f)   /* cos(110 deg) */
#define MENU_YAW_SA (0.9397f)    /* sin(110 deg) */
/* Rotate the banjo around its drum. Keep the grip offset in model
   units so it scales with the hands (previously 0.55 at 1.30x). */
#define BANJO_TILT_CA (0.9925f)  /* cos(7 deg) */
#define BANJO_TILT_SA (0.1219f)  /* sin(7 deg) */
#define BANJO_OFF_X (0.423077f)
static SCCharVertex *banjo_corners;
static int banjo_count;
static SCTex banjo_tex;
static int banjo_ok;
static TVertex banjo_tverts[MAX_COW_TVERTS] __attribute__((aligned(16)));
static TVertex object_sprite_tverts[MAX_OBJECT_SPRITE_TVERTS] __attribute__((aligned(16)));
static float screen_time;   /* defined with the screen machine below */
/* draw_world_batch copies submitted vertices, so these sequential
   renderers can share staging storage even while the GE is busy. */
static TVertex strip_vertices[MAX_SPRITE_TVERTS] __attribute__((aligned(16)));
static SCTex pickup_tex, checkpoint_tex, effects_tex, garbage_tex;
static short cloud_ids[SC_LEVEL_MAX_OBJECTS];
static int cloud_count, glow_count;
static int ambient_count;
static short ambient_ids[SC_LEVEL_MAX_OBJECTS];
static short glow_ids[SC_LEVEL_MAX_OBJECTS];
static SCTex water_tex[3];
static int water_present, water_ready;
static signed char pickup_index[SC_LEVEL_MAX_OBJECTS];
static unsigned int pickup_ms;
#define PICKUP_PAGE 2
#define CHECKPOINT_PAGE 3
/* Negative pickup_index values share the per-level sprite classification. */
#define SPRITE_LIANA (-8)
#define SPRITE_BLADE (-7)
#define SPRITE_FRUIT_TREE (-6)
#define SPRITE_WATERFALL (-5)
#define SPRITE_TABLET (-2)
#define SPRITE_CHECKPOINT (-3)
#define SPRITE_CHECKPOINT_EVIL (-4)
static TVertex coin_tverts[3][MAX_SPRITE_TVERTS] __attribute__((aligned(16)));

static SCCamera level_camera;
static float cam_x, cam_y, cam_zoom = SC_CAMERA_ZOOM;
static int boss_music_active; /* boss.ogg owns the music bus during the fight */

/* The renderer temporarily substitutes coordinates for parallax layers
   and menu portraits. Keep those separate from the gameplay camera. */
static void apply_level_camera(void)
{
    cam_x = level_camera.x;
    cam_y = level_camera.y;
    cam_zoom = level_camera.zoom;
}

static void reset_level_camera(void)
{
    sc_camera_reset(&level_camera, &game);
    apply_level_camera();
}

static int exit_callback(int arg1, int arg2, void *common)
{
    (void)arg1; (void)arg2; (void)common;
    sceKernelExitGame();
    return 0;
}

static int callback_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    int cbid = sceKernelCreateCallback("ExitCallback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void)
{
    int thid = sceKernelCreateThread("UpdateThread", callback_thread, 0x11, 0xFA0,
                                     PSP_THREAD_ATTR_USER, NULL);
    if (thid >= 0) sceKernelStartThread(thid, 0, NULL);
}

static void log_line(const char *path, const char *fmt, ...)
{
    FILE *f = fopen(path, "a");
    va_list ap;
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* =====================================================================
 * BUILD 54: screen layer - proportional bitmap font (assets-psp/font),
 * menu / world-map textures (assets-psp/menu) and menu strings.
 * ===================================================================== */

#define ABGR(r, g, b, a) \
    (((unsigned int)(a) << 24) | ((unsigned int)(b) << 16) | \
     ((unsigned int)(g) << 8) | (unsigned int)(r))

typedef struct {
    float u, v;
    unsigned int color;
    float x, y, z;
} TVertexC;
static TVertexC garbage_fx_tverts[SC_MAX_GARBAGE_FX * 6] __attribute__((aligned(16)));
/* Cloud puffs (particles.tga frames 22/43) live in effects.4444; keep
   their own batch so the garbage atlas and the cloud atlas never share
   one GE draw call. */
static TVertexC cloud_fx_tverts[SC_MAX_GARBAGE_FX * 6] __attribute__((aligned(16)));

typedef struct {
    SCTex tex;
    int ok;
    int vram;
} MTex;

/* --- VRAM arena -------------------------------------------------------
 * Framebuffers and the depth buffer come from guGetStaticVramBuffer (a
 * monotonic offset counter inside libpspgu).  Everything above that
 * offset we manage ourselves with stack discipline: only one big VRAM
 * texture is alive at a time (either the 512x512 world map or font
 * page 0). */
#define VRAM_TOTAL_BYTES 2097152u
static unsigned int vram_free_base = 1392640u; /* 2x framebuffer + depth */
static unsigned int vram_used = 0;

static void vram_arena_init(void)
{
    unsigned int probe = (unsigned int)(size_t)guGetStaticVramBuffer(0, 0, GU_PSM_T8);
    if (probe >= 1392640u && probe < VRAM_TOTAL_BYTES) vram_free_base = probe;
    vram_used = 0;
    log_line("supercow_boot.log", "vram arena base=%u free=%u",
             vram_free_base, VRAM_TOTAL_BYTES - vram_free_base);
}

static void *vram_alloc(unsigned int bytes)
{
    void *p;
    bytes = (bytes + 15u) & ~15u;
    if (vram_used + bytes > VRAM_TOTAL_BYTES - vram_free_base) return NULL;
    p = (char *)sceGeEdramGetAddr() + vram_free_base + vram_used;
    vram_used += bytes;
    return p;
}

static void vram_release_all(void) { vram_used = 0; }

/* SCPT loader for menu/font textures.  want_vram puts the pixels into the
   VRAM arena (never free()d - recycled via vram_release_all). */
static int mtex_load(MTex *mt, const char *path, int want_vram)
{
    FILE *f;
    char magic[4];
    unsigned short w = 0, h = 0;
    unsigned int fmt = 0, size;
    long file_size;

    memset(mt, 0, sizeof(*mt));
    f = fopen(path, "rb");
    if (!f) return -2;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCPT", 4) != 0 ||
        fread(&w, sizeof(w), 1, f) != 1 || fread(&h, sizeof(h), 1, f) != 1 ||
        fread(&fmt, sizeof(fmt), 1, f) != 1) {
        fclose(f);
        return -3;
    }
    if (fmt > 2 || !w || !h) { fclose(f); return -4; }
    size = (unsigned int)w * (unsigned int)h * (fmt == 0 ? 4u : 2u);
    if (fseek(f, 0, SEEK_END) != 0 || (file_size = ftell(f)) < 0 ||
        file_size != 12L + (long)size || fseek(f, 12, SEEK_SET) != 0) {
        fclose(f);
        return -8;
    }
    if (want_vram) {
        mt->tex.data = vram_alloc(size);
        mt->vram = 1;
    } else {
        mt->tex.data = malloc(size);
        mt->vram = 0;
    }
    if (!mt->tex.data) {
        fclose(f);
        memset(mt, 0, sizeof(*mt));
        return -5;
    }
    if (fread(mt->tex.data, 1, size, f) != size) {
        fclose(f);
        if (mt->vram) vram_release_all();
        else free(mt->tex.data);
        memset(mt, 0, sizeof(*mt));
        return -6;
    }
    fclose(f);
    mt->tex.w = w;
    mt->tex.h = h;
    mt->tex.psm = (fmt == 0) ? GU_PSM_8888 : GU_PSM_4444;
    mt->tex.swizzled = (fmt == 2);
    mt->tex.bufw = w;
    mt->tex.bytes = size;
    mt->ok = 1;
    return 0;
}

static void mtex_free(MTex *mt)
{
    if (!mt) return;
    if (mt->ok && !mt->vram && mt->tex.data) free(mt->tex.data);
    /* VRAM slots are recycled through vram_release_all(), never free()d */
    memset(mt, 0, sizeof(*mt));
}

static void draw_textured_quad(const SCTex *t, float x0, float y0, float x1, float y1,
                               float u0, float v0, float u1, float v1,
                               unsigned int color, int filter)
{
    TVertexC *v;
    if (!t || !t->data) return;
    v = sceGuGetMemory(6 * sizeof(*v));
    v[0] = (TVertexC){u0, v0, color, x0, y0, 0.0f};
    v[1] = (TVertexC){u1, v0, color, x1, y0, 0.0f};
    v[2] = (TVertexC){u1, v1, color, x1, y1, 0.0f};
    v[3] = (TVertexC){u0, v0, color, x0, y0, 0.0f};
    v[4] = (TVertexC){u1, v1, color, x1, y1, 0.0f};
    v[5] = (TVertexC){u0, v1, color, x0, y1, 0.0f};
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(filter ? GU_LINEAR : GU_NEAREST,
                   filter ? GU_LINEAR : GU_NEAREST);
    sceGuTexMode(t->psm, 0, 0, t->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, t->w, t->h, t->bufw, t->data);
    sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES,
                    GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    6, 0, v);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

/* Defined further below; immediate-mode draws flush pending font quads
   first so the text z-order matches the call order. */
static void font_flush(void);

static void mtex_draw(const MTex *mt, float x0, float y0, float x1, float y1,
                      float u0, float v0, float u1, float v1, unsigned int color)
{
    if (!mt || !mt->ok) return;
    font_flush();
    draw_textured_quad(&mt->tex, x0, y0, x1, y1, u0, v0, u1, v1, color, 1);
}

/* Additive textured quad (Xbox SetBlend(1) glow masks: trN.jpg). */
static void draw_additive_tex(const MTex *mt, float x0, float y0, float x1, float y1,
                              unsigned int color)
{
    TVertexC *v;
    if (!mt || !mt->ok) return;
    font_flush();
    v = sceGuGetMemory(6 * sizeof(*v));
    if (!v) return;
    v[0] = (TVertexC){0.0f, 0.0f, color, x0, y0, 0.0f};
    v[1] = (TVertexC){1.0f, 0.0f, color, x1, y0, 0.0f};
    v[2] = (TVertexC){1.0f, 1.0f, color, x1, y1, 0.0f};
    v[3] = (TVertexC){0.0f, 0.0f, color, x0, y0, 0.0f};
    v[4] = (TVertexC){1.0f, 1.0f, color, x1, y1, 0.0f};
    v[5] = (TVertexC){0.0f, 1.0f, color, x0, y1, 0.0f};
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFF);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(mt->tex.psm, 0, 0, mt->tex.swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, mt->tex.w, mt->tex.h, mt->tex.bufw, mt->tex.data);
    sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES,
                    GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    6, 0, v);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void draw_flat_rect(float x0, float y0, float x1, float y1, unsigned int color)
{
    CVertex *v;
    font_flush();
    v = sceGuGetMemory(6 * sizeof(*v));
    v[0] = (CVertex){color, x0, y0, 0.0f};
    v[1] = (CVertex){color, x1, y0, 0.0f};
    v[2] = (CVertex){color, x1, y1, 0.0f};
    v[3] = (CVertex){color, x0, y0, 0.0f};
    v[4] = (CVertex){color, x1, y1, 0.0f};
    v[5] = (CVertex){color, x0, y1, 0.0f};
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    6, 0, v);
    sceGuDisable(GU_BLEND);
}

/* Small filled heart (two discs + tip triangle) for the lives pill; the
   font has no U+2665 glyph.  Batched in one transient buffer. */
static void draw_heart(float cx, float cy, float size, unsigned int color)
{
    CVertex *v;
    int n = 0, i;
    float r = size * 0.5f;
    font_flush();
    v = sceGuGetMemory(128 * sizeof(*v));
    if (!v) return;
    /* left and right lobes as triangle fans */
    for (i = 0; i < 2; i++) {
        float ox = cx + (i ? r * 0.55f : -r * 0.55f);
        float oy = cy - r * 0.35f;
        int k;
        for (k = 0; k < 10; k++) {
            float a0 = (float)k / 10.0f * 6.2831853f;
            float a1 = (float)(k + 1) / 10.0f * 6.2831853f;
            v[n++] = (CVertex){color, ox, oy, 0.0f};
            v[n++] = (CVertex){color, ox + cosf(a0) * r, oy + sinf(a0) * r, 0.0f};
            v[n++] = (CVertex){color, ox + cosf(a1) * r, oy + sinf(a1) * r, 0.0f};
        }
    }
    /* tip */
    v[n++] = (CVertex){color, cx - size * 0.95f, cy};
    v[n++] = (CVertex){color, cx + size * 0.95f, cy};
    v[n++] = (CVertex){color, cx, cy + size * 1.05f};
    (void)0;
    for (i = 0; i < n; i++) v[i].z = 0.0f;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceKernelDcacheWritebackRange(v, (unsigned int)n * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    n, 0, v);
    sceGuDisable(GU_BLEND);
}

/* The PC menutex has four corner tiles and two planks. Distribute
   whole planks evenly so the last segment never collapses to a sliver. */
static void draw_wood_frame(const MTex *t, float x0, float y0, float x1, float y1)
{
    const float tw = 38.4f, th = 29.0f;   /* 64px MI tile on the PSP frame */
    const float i4 = 0.004f;
    float cx, cy, w, h;
    if (!t || !t->ok) return;
    /* horizontal planks (MI4: u 0..0.25, v 0.25..0.375) */
    int cols = (int)ceilf((x1 - x0) / tw);
    int rows = (int)ceilf((y1 - y0) / th);
    if (cols <= 0 || rows <= 0) return;
    w = (x1 - x0) / cols;
    h = (y1 - y0) / rows;
    for (int col = 0; col < cols; col++) {
        cx = x0 + col * w;
        mtex_draw(t, cx, y0 - th * 0.5f, cx + w, y0 + th * 0.5f,
                  i4, 0.25f + i4, 0.25f - i4, 0.375f - i4, 0xFFFFFFFF);
        mtex_draw(t, cx, y1 - th * 0.5f, cx + w, y1 + th * 0.5f,
                  i4, 0.25f + i4, 0.25f - i4, 0.375f - i4, 0xFFFFFFFF);
    }
    /* vertical planks (MI5: u 0.25..0.5, v 0.25..0.375) */
    for (int row = 0; row < rows; row++) {
        cy = y0 + row * h;
        mtex_draw(t, x0 - tw * 0.5f, cy, x0 + tw * 0.5f, cy + h,
                  0.25f + i4, 0.25f + i4, 0.5f - i4, 0.375f - i4, 0xFFFFFFFF);
        mtex_draw(t, x1 - tw * 0.5f, cy, x1 + tw * 0.5f, cy + h,
                  0.25f + i4, 0.25f + i4, 0.5f - i4, 0.375f - i4, 0xFFFFFFFF);
    }
    /* corners centred on the frame corners (MI0..3) */
    mtex_draw(t, x0 - tw * 0.5f, y0 - th * 0.5f, x0 + tw * 0.5f, y0 + th * 0.5f,
              i4, i4, 0.25f - i4, 0.125f - i4, 0xFFFFFFFF);
    mtex_draw(t, x1 - tw * 0.5f, y0 - th * 0.5f, x1 + tw * 0.5f, y0 + th * 0.5f,
              0.25f + i4, i4, 0.5f - i4, 0.125f - i4, 0xFFFFFFFF);
    mtex_draw(t, x0 - tw * 0.5f, y1 - th * 0.5f, x0 + tw * 0.5f, y1 + th * 0.5f,
              i4, 0.125f + i4, 0.25f - i4, 0.25f - i4, 0xFFFFFFFF);
    mtex_draw(t, x1 - tw * 0.5f, y1 - th * 0.5f, x1 + tw * 0.5f, y1 + th * 0.5f,
              0.25f + i4, 0.125f + i4, 0.5f - i4, 0.25f - i4, 0xFFFFFFFF);
}

/* --- Proportional bitmap font ---------------------------------------- */

typedef struct {
    unsigned short cp, x, y, w, h;
    short bx, by;
    unsigned short adv;
    unsigned char page;
    unsigned char reserved[3];
} FontGlyph;

static FontGlyph *font_glyphs;
/* ASCII and Cyrillic are used on nearly every HUD frame. */
static const FontGlyph *font_common[128 + 256];

static inline unsigned font_slot(unsigned cp)
{
    if (cp < 128) return cp;
    if (cp >= 0x400 && cp < 0x500) return 128 + cp - 0x400;
    return 384;
}
static unsigned int font_glyph_count;
static float font_line_height = 47.0f;
static MTex font_page[2];
static int font_page_count;
static unsigned short font_page_w[2], font_page_h[2];
static int font_ok;

static int font_index_load(void)
{
    FILE *f = fopen("font/font.bin", "rb");
    char magic[4];
    unsigned short version = 0, line_height = 0, page_count = 0, reserved = 0;
    unsigned int count = 0;
    int i;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCFN", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&line_height, 2, 1, f) != 1 ||
        fread(&page_count, 2, 1, f) != 1 || fread(&reserved, 2, 1, f) != 1 ||
        version != 1 || page_count < 1 || page_count > 2) {
        fclose(f);
        return -2;
    }
    font_line_height = (float)line_height;
    font_page_count = page_count;
    for (i = 0; i < page_count; i++) {
        if (fread(&font_page_w[i], 2, 1, f) != 1 ||
            fread(&font_page_h[i], 2, 1, f) != 1) {
            fclose(f);
            return -3;
        }
    }
    if (fread(&count, 4, 1, f) != 1 || count == 0 || count > 65536) {
        fclose(f);
        return -4;
    }
    font_glyphs = (FontGlyph *)malloc(count * sizeof(FontGlyph));
    if (!font_glyphs) { fclose(f); return -5; }
    if (fread(font_glyphs, sizeof(FontGlyph), count, f) != count) {
        fclose(f);
        free(font_glyphs);
        font_glyphs = NULL;
        return -6;
    }
    fclose(f);
    font_glyph_count = count;
    for (unsigned j = 0; j < count; ++j) {
        unsigned slot = font_slot(font_glyphs[j].cp);
        if (slot < 384) font_common[slot] = &font_glyphs[j];
    }
    font_ok = 1;
    log_line("supercow_boot.log", "font glyphs=%u pages=%d line=%.0f",
             count, page_count, font_line_height);
    return 0;
}

static void font_pages_load(int page0_vram)
{
    int i;
    for (i = 0; i < 2; i++) mtex_free(&font_page[i]);
    if (page0_vram) vram_release_all();
    for (i = 0; i < font_page_count; i++) {
        const char *path = (i == 0) ? "font/font_atlas.4444"
                                    : "font/font_atlas1.4444";
        int rc = mtex_load(&font_page[i], path, page0_vram && i == 0);
        if (rc != 0)
            log_line("supercow_boot.log", "font page%d load rc=%d vram=%d",
                     i, rc, page0_vram && i == 0);
    }
}

static void font_pages_free(void)
{
    int i;
    for (i = 0; i < 2; i++) mtex_free(&font_page[i]);
    vram_release_all();
}

static const FontGlyph *font_find(int cp)
{
    unsigned slot = font_slot(cp);
    if (slot < 384) return font_common[slot];
    unsigned int lo = 0, hi = font_glyph_count;
    while (lo < hi) {
        unsigned int mid = (lo + hi) / 2;
        if (font_glyphs[mid].cp < (unsigned short)cp) lo = mid + 1;
        else if (font_glyphs[mid].cp > (unsigned short)cp) hi = mid;
        else return &font_glyphs[mid];
    }
    return NULL;
}

static float glyph_advance(int cp)
{
    const FontGlyph *g = font_find(cp);
    return g ? g->adv : 0;
}

#define FONT_QUAD_MAX 768
static TVertexC font_quads[FONT_QUAD_MAX] __attribute__((aligned(16)));
static int font_quad_n;
static int font_quad_page = -1;

static void font_flush(void)
{
    const MTex *mt;
    TVertexC *vertices;
    if (font_quad_n <= 0) return;
    if (font_quad_page < 0 || font_quad_page >= font_page_count ||
        !font_page[font_quad_page].ok) {
        font_quad_n = 0;
        return;
    }
    mt = &font_page[font_quad_page];
    vertices = sceGuGetMemory(font_quad_n * sizeof(*vertices));
    memcpy(vertices, font_quads, font_quad_n * sizeof(*vertices));
    sceKernelDcacheWritebackRange(vertices, font_quad_n * sizeof(*vertices));
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(mt->tex.psm, 0, 0, mt->tex.swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, mt->tex.w, mt->tex.h, mt->tex.bufw, mt->tex.data);
    sceGumDrawArray(GU_TRIANGLES,
                    GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    font_quad_n, 0, vertices);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
    font_quad_n = 0;
}

static float font_span_width(const char *text, const char *end, float size)
{
    float width = 0;
    while (text < end && *text != '\n') width += glyph_advance(sc_decode(&text));
    return width * size / font_line_height;
}

static float font_text_width(const char *text, float size)
{
    return font_span_width(text, text + strlen(text), size);
}

static float font_fit(const char *text, float size, float width)
{
    float w = font_text_width(text, size);
    return w > width ? size * width / w : size;
}

/* Draw one line of UTF-8 text.  x/y = pen start (y = top of the line).
   align: 0 = left, 1 = center, 2 = right. */
static void font_draw_span(const char *text, const char *end, float x, float y, float size,
                           unsigned int color, int align)
{
    const char *p = text;
    float s = size / font_line_height;
    float pen_x = x;
    int cp;
    if (!font_ok || !text) return;
    if (align == 1) pen_x -= font_span_width(text, end, size) * 0.5f;
    else if (align == 2) pen_x -= font_span_width(text, end, size);
    while (p < end && (cp = sc_decode(&p)) != 0) {
        const FontGlyph *g;
        float u0, v0, u1, v1, gx, gy, gw, gh;
        if (cp == '\n') break;
        if (cp == '\r') continue;
        g = font_find(cp);
        if (!g) continue;
        if (g->w && g->h && g->page < font_page_count && font_page[g->page].ok) {
            if (font_quad_page != (int)g->page) {
                font_flush();
                font_quad_page = (int)g->page;
            }
            if (font_quad_n + 6 > FONT_QUAD_MAX) font_flush();
            u0 = (float)g->x / (float)font_page_w[g->page];
            v0 = (float)g->y / (float)font_page_h[g->page];
            u1 = (float)(g->x + g->w) / (float)font_page_w[g->page];
            v1 = (float)(g->y + g->h) / (float)font_page_h[g->page];
            gx = floorf(pen_x + g->bx * s + 0.5f);
            gy = floorf(y + g->by * s + 0.5f);
            gw = g->w * s;
            gh = g->h * s;
            font_quads[font_quad_n + 0] = (TVertexC){u0, v0, color, gx, gy, 0.0f};
            font_quads[font_quad_n + 1] = (TVertexC){u1, v0, color, gx + gw, gy, 0.0f};
            font_quads[font_quad_n + 2] = (TVertexC){u1, v1, color, gx + gw, gy + gh, 0.0f};
            font_quads[font_quad_n + 3] = (TVertexC){u0, v0, color, gx, gy, 0.0f};
            font_quads[font_quad_n + 4] = (TVertexC){u1, v1, color, gx + gw, gy + gh, 0.0f};
            font_quads[font_quad_n + 5] = (TVertexC){u0, v1, color, gx, gy + gh, 0.0f};
            font_quad_n += 6;
        }
        pen_x += g->adv * s;
    }
}

static void font_draw_line(const char *text, float x, float y, float size,
                           unsigned int color, int align)
{
    if (text) font_draw_span(text, text + strlen(text), x, y, size, color, align);
}

static int font_wrap_lines(const char *text, float width, float size)
{
    int lines = 0;
    if (!text || width <= 0 || size <= 0) return 1;
    while (text) {
        text = sc_next_line(text, width * font_line_height / size, glyph_advance).next;
        lines++;
    }
    return lines;
}

static void font_draw_visible(const char *text, const char *visible_end,
                              float x, float y, float width, float size,
                              unsigned int color, int align, float step)
{
    if (!font_ok || !text || size <= 0) return;
    if (width <= 0) {
        font_draw_span(text, visible_end, x, y, size, color, align);
        return;
    }
    while (text && text < visible_end) {
        SCTextLine ln = sc_next_line(text, width * font_line_height / size, glyph_advance);
        const char *end = ln.end < visible_end ? ln.end : visible_end;
        if (end > ln.begin) font_draw_span(ln.begin, end, x, y, size, color, align);
        y += step;
        text = ln.next;
    }
}

static void font_draw_ex(const char *text, float x, float y, float width, float size,
                         unsigned int color, int align, float step)
{
    if (text) font_draw_visible(text, text + strlen(text), x, y, width, size, color, align, step);
}

static void font_draw(const char *text, float x, float y, float width, float size,
                      unsigned int color, int align)
{
    font_draw_ex(text, x, y, width, size, color, align, size);
}

static float font_box_size(const char *text, float width, float height, float size, float gap)
{
    while (size > 8 && font_wrap_lines(text, width, size) * (size + gap) - gap > height)
        size -= 0.5f;
    return size;
}

/* --- Text.AddFunnyText / DrawFunnyTexts (original per-character wave) ---
   CCloudObj/hero messages use 256 reusable character slots.  Each glyph
   waits index*40 ms, pops in oversized (2x -> 1x, fading in over 1/6 of
   totaltime), wobbles with 1 +/- 8% scale and +/-2 design-unit vertical
   sine, then shrinks away in the last 1.5/6 of totaltime.  Coordinates
   and sizes preserve the original y-up 1067x600 design space. */
#define FUNNY_TEXT_CHARS 256
#define FUNNY_TEXT_TIME  6.0f
#define FUNNY_NATIVE_SCALE 0.87f
typedef struct {
    unsigned short cp;
    float offset_x;      /* advance origin relative to screen centre, px */
    float center_y;      /* screen-space line centre, px (y down) */
    float size;          /* rendered px at animation scale 1 */
    float timer;         /* milliseconds (including queue delay) */
    float totaltime;     /* milliseconds */
    unsigned char active;
} SCFunnyChar;
static SCFunnyChar funny_chars[FUNNY_TEXT_CHARS];
static int funny_next;

static void funny_text_clear(void)
{
    memset(funny_chars, 0, sizeof(funny_chars));
    funny_next = 0;
}

static void funny_text_update(float dt)
{
    float ms = dt * 1000.0f;
    int i;
    for (i = 0; i < FUNNY_TEXT_CHARS; ++i) {
        SCFunnyChar *f = &funny_chars[i];
        if (!f->active) continue;
        f->timer -= ms;
        if (f->timer <= 0.0f) f->active = 0;
    }
}

/* Add one string in the original coordinate convention: y_up is screen
   units above centre in the 600-high design (loselife +30, restart -30). */
static void funny_text_add(const char *text, float y_up, float design_size,
                           float totaltime)
{
    int cps[FUNNY_TEXT_CHARS];
    float adv[FUNNY_TEXT_CHARS];
    int n = 0, i;
    const char *p = text;
    float size, total = 0.0f, pen, center_y;
    if (!text || !text[0] || totaltime <= 0.0f) return;
    size = design_size * FUNNY_NATIVE_SCALE;
    while (*p && n < FUNNY_TEXT_CHARS) {
        int cp = sc_decode(&p);
        if (cp == '\r' || cp == '\n') continue;
        cps[n] = cp;
        adv[n] = glyph_advance(cp) * size / font_line_height;
        total += adv[n];
        n++;
    }
    pen = -total * 0.5f;
    center_y = SCR_HEIGHT * 0.5f - y_up * (SCR_HEIGHT / 600.0f);
    for (i = 0; i < n; ++i) {
        SCFunnyChar *f = &funny_chars[funny_next];
        funny_next = (funny_next + 1) % FUNNY_TEXT_CHARS;
        memset(f, 0, sizeof(*f));
        f->cp = (unsigned short)cps[i];
        f->offset_x = pen;
        f->center_y = center_y;
        f->size = size;
        f->totaltime = totaltime;
        f->timer = totaltime + (float)i * 40.0f;
        f->active = 1;
        pen += adv[i];
    }
}

static void funny_add_glyph_quad(const FontGlyph *g, float gx, float gy,
                                 float gw, float gh, unsigned int color)
{
    float u0, v0, u1, v1;
    if (!g || !g->w || !g->h || g->page >= font_page_count ||
        !font_page[g->page].ok) return;
    if (font_quad_page != (int)g->page) {
        font_flush();
        font_quad_page = (int)g->page;
    }
    if (font_quad_n + 6 > FONT_QUAD_MAX) font_flush();
    u0 = (float)g->x / (float)font_page_w[g->page];
    v0 = (float)g->y / (float)font_page_h[g->page];
    u1 = (float)(g->x + g->w) / (float)font_page_w[g->page];
    v1 = (float)(g->y + g->h) / (float)font_page_h[g->page];
    font_quads[font_quad_n + 0] = (TVertexC){u0, v0, color, gx, gy, 0.0f};
    font_quads[font_quad_n + 1] = (TVertexC){u1, v0, color, gx + gw, gy, 0.0f};
    font_quads[font_quad_n + 2] = (TVertexC){u1, v1, color, gx + gw, gy + gh, 0.0f};
    font_quads[font_quad_n + 3] = (TVertexC){u0, v0, color, gx, gy, 0.0f};
    font_quads[font_quad_n + 4] = (TVertexC){u1, v1, color, gx + gw, gy + gh, 0.0f};
    font_quads[font_quad_n + 5] = (TVertexC){u0, v1, color, gx, gy + gh, 0.0f};
    font_quad_n += 6;
}

static void funny_text_draw(void)
{
    int pass, i;
    if (!font_ok) return;
    font_flush();
    for (pass = 0; pass < 2; ++pass) {
        for (i = 0; i < FUNNY_TEXT_CHARS; ++i) {
            const SCFunnyChar *f = &funny_chars[i];
            const FontGlyph *g;
            float unit, scale, alpha, yoff, size, s, gw, gh, x, y;
            unsigned int color;
            if (!f->active || f->timer <= 0.0f) continue;
            unit = f->totaltime / FUNNY_TEXT_TIME;
            if (f->timer > 6.0f * unit) continue;       /* per-character delay */
            if (f->timer >= 5.0f * unit) {
                float k = (6.0f * unit - f->timer) / unit;
                alpha = k;
                scale = 2.0f - k;
                yoff = 0.0f;
            } else if (f->timer <= 1.5f * unit) {
                float k = f->timer / (1.5f * unit);
                alpha = k;
                scale = k;
                yoff = 0.0f;
            } else {
                float k = (f->timer - 1.5f * unit) / (3.5f * unit) *
                          (3.14159265f * 3.0f);
                alpha = 1.0f;
                scale = 1.0f + 0.08f * sinf(k);
                yoff = 2.0f * sinf(k + k);
            }
            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;
            if (alpha <= 0.001f) continue;
            scale *= scale;
            g = font_find(f->cp);
            if (!g || !g->w || !g->h) continue;
            size = f->size * scale;
            if (size < 0.5f) continue;
            s = size / font_line_height;
            gw = g->w * s;
            gh = g->h * s;
            x = SCR_WIDTH * 0.5f + f->offset_x * scale + g->bx * s;
            y = f->center_y - yoff * (f->size / 25.0f) - gh * 0.5f;
            if (pass == 0) {
                x += 1.5f;
                y += 1.5f;
                color = ABGR(16, 10, 6, (int)(alpha * 180.0f + 0.5f));
            } else {
                color = ABGR(255, 255, 255, (int)(alpha * 255.0f + 0.5f));
            }
            funny_add_glyph_quad(g, x, y, gw, gh, color);
        }
        font_flush();
    }
}

/* --- Menu strings and world-map data (menu/menu.bin) ------------------ */

enum {
    SC_STR_MAIN = 0, SC_STR_NEW_GAME, SC_STR_TROPHY, SC_STR_INFO, SC_STR_EXIT,
    SC_STR_INTRODUCTION, SC_STR_HISCORE, SC_STR_CREDITS, SC_STR_BACK,
    SC_STR_STAGE, SC_STR_LEVEL, SC_STR_START, SC_STR_LEVELNUMBER,
    SC_STR_TASKTITLE, SC_STR_TASK1, SC_STR_TASK2, SC_STR_TASK3, SC_STR_TASK4,
    SC_STR_TASK5, SC_STR_TASK6,
    SC_STR_DONETASK1, SC_STR_DONETASK2, SC_STR_DONETASK3, SC_STR_DONETASK4,
    SC_STR_DONETASK5, SC_STR_DONETASK6, SC_STR_OPENEXIT, SC_STR_BOSSFIGHT,
    SC_STR_STATS, SC_STR_YOURSCORE, SC_STR_COINSTAT, SC_STR_GEMSTAT,
    SC_STR_MONSTERSTAT, SC_STR_SECRETSTAT, SC_STR_COMPLETENESS,
    SC_STR_GAMEOVER, SC_STR_DONTBESAD, SC_STR_LOSELASTLIFE,
    SC_STR_LOSELIFE, SC_STR_ONEMORELIFE, SC_STR_LASTLIFE,
    SC_STR_CONTINUE, SC_STR_INTRONAME,
    SC_STR_INTRO1, SC_STR_INTRO2, SC_STR_INTRO3, SC_STR_INTRO4, SC_STR_INTRO5,
    SC_STR_RUNKEY, SC_STR_JUMPKEY, SC_STR_LEVELCOMPLETE, SC_STR_MENU,
    SC_STR_RESTART,
    /* BUILD 56: settings + pause options + trophy room (tips.txt) */
    SC_STR_SFXVOLUME, SC_STR_MUSICVOLUME, SC_STR_OPTIONS, SC_STR_RESUMEGAME,
    SC_STR_PRESSANYKEY, SC_STR_MAINATGAME, SC_STR_NEWTROPHY, SC_STR_CONGRAT,
    SC_STR_YOUHAVEGOT, SC_STR_WILLGETTROPHY, SC_STR_HAVEGOTTROPHY,
    SC_STR_TROPHYNAME1, SC_STR_TROPHYNAME2, SC_STR_TROPHYNAME3, SC_STR_TROPHYNAME4,
    SC_STR_TROPHYNAME5, SC_STR_TROPHYNAME6, SC_STR_TROPHYNAME7, SC_STR_TROPHYNAME8,
    SC_STR_TROPHYNAME9, SC_STR_TROPHYNAME10, SC_STR_TROPHYNAME11, SC_STR_TROPHYNAME12,
    SC_STR_TROPHYNAME13,
    SC_STR_TROPHYSUB1, SC_STR_TROPHYSUB2, SC_STR_TROPHYSUB3, SC_STR_TROPHYSUB4,
    SC_STR_TROPHYSUB5, SC_STR_TROPHYSUB6, SC_STR_TROPHYSUB7, SC_STR_TROPHYSUB8,
    SC_STR_TROPHYSUB9, SC_STR_TROPHYSUB10, SC_STR_TROPHYSUB11, SC_STR_TROPHYSUB12,
    SC_STR_TROPHYSUB13,
    SC_STR_TROPHYTIP1, SC_STR_TROPHYTIP2, SC_STR_TROPHYTIP3, SC_STR_TROPHYTIP4,
    SC_STR_TROPHYTIP5, SC_STR_TROPHYTIP6, SC_STR_TROPHYTIP7, SC_STR_TROPHYTIP8,
    SC_STR_TROPHYTIP9, SC_STR_TROPHYTIP10, SC_STR_TROPHYTIP11, SC_STR_TROPHYTIP12,
    SC_STR_TROPHYTIP13,
    SC_STR_COUNT
};

static char *menu_str[SC_STR_COUNT];
static float map_stage_pos[11][2];
static int map_stage_count;

static const char *sstr(int id)
{
    if (id < 0 || id >= SC_STR_COUNT || !menu_str[id]) return "";
    return menu_str[id];
}

static int menu_data_load(void)
{
    FILE *f = fopen("menu/menu.bin", "rb");
    char magic[4];
    unsigned short version = 0, string_count = 0, stage_count = 0, reserved = 0;
    int i;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCMB", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&string_count, 2, 1, f) != 1 ||
        fread(&stage_count, 2, 1, f) != 1 || fread(&reserved, 2, 1, f) != 1 ||
        version != 1 || string_count != SC_STR_COUNT || stage_count > 11) {
        fclose(f);
        log_line("supercow_boot.log", "menu.bin bad header str=%u", string_count);
        return -2;
    }
    map_stage_count = stage_count;
    for (i = 0; i < stage_count; i++) {
        float pos[2];
        if (fread(pos, sizeof(pos), 1, f) != 1) { fclose(f); return -3; }
        map_stage_pos[i][0] = pos[0];
        map_stage_pos[i][1] = pos[1];
    }
    for (i = 0; i < SC_STR_COUNT; i++) {
        unsigned short len = 0;
        if (fread(&len, 2, 1, f) != 1 || len > 512) { fclose(f); return -4; }
        menu_str[i] = (char *)malloc((size_t)len + 1);
        if (!menu_str[i]) { fclose(f); return -5; }
        if (fread(menu_str[i], 1, len, f) != len) { fclose(f); return -6; }
        menu_str[i][len] = '\0';
    }
    fclose(f);
    log_line("supercow_boot.log", "menu.bin ok strings=%d stages=%d",
             SC_STR_COUNT, stage_count);
    return 0;
}

/* Stage-comic script (menu/comics.bin). */
typedef struct {
    int kind;   /* 0 = hero line (h=), 1 = character line (v=) */
    int side;   /* 0 = left, 1 = right (the character portrait side) */
    int pers;   /* -1 = none, else index into comic_pers_names */
    char *text; /* UTF-8, owned */
} ComicLine;

static ComicLine *comic_lines[10];
static int comic_line_count[10];
static char *comic_pers_names[10];
static int comic_pers_count;

/* Stage-comic script loader (menu/comics.bin, generated by build_menu_assets.py
   from the original txt/ru/comics.txt + pers.txt). */
static int comics_data_load(void)
{
    FILE *f = fopen("menu/comics.bin", "rb");
    char magic[4];
    unsigned short version = 0, stage_count = 0, pers_count = 0, reserved = 0;
    int s, p;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCBC", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&stage_count, 2, 1, f) != 1 ||
        fread(&pers_count, 2, 1, f) != 1 || fread(&reserved, 2, 1, f) != 1 ||
        version != 1 || stage_count > 10 || pers_count > 10) {
        fclose(f);
        return -2;
    }
    comic_pers_count = pers_count;
    for (p = 0; p < pers_count; p++) {
        unsigned char len = 0;
        if (fread(&len, 1, 1, f) != 1 || len > 64) { fclose(f); return -3; }
        comic_pers_names[p] = (char *)malloc((size_t)len + 1);
        if (!comic_pers_names[p]) { fclose(f); return -4; }
        if (fread(comic_pers_names[p], 1, len, f) != len) { fclose(f); return -5; }
        comic_pers_names[p][len] = '\0';
    }
    for (s = 0; s < stage_count; s++) {
        unsigned short count = 0;
        int i;
        if (fread(&count, 2, 1, f) != 1 || count > 1024) { fclose(f); return -6; }
        comic_line_count[s] = count;
        if (count == 0) { comic_lines[s] = NULL; continue; }
        comic_lines[s] = (ComicLine *)malloc((size_t)count * sizeof(ComicLine));
        if (!comic_lines[s]) { fclose(f); return -7; }
        for (i = 0; i < count; i++) {
            unsigned char kind = 0, side = 0;
            signed char pers = -1;
            unsigned short len = 0;
            if (fread(&kind, 1, 1, f) != 1 || fread(&side, 1, 1, f) != 1 ||
                fread(&pers, 1, 1, f) != 1 || fread(&len, 2, 1, f) != 1 ||
                len > 1024) {
                fclose(f);
                return -8;
            }
            comic_lines[s][i].kind = kind;
            comic_lines[s][i].side = side;
            comic_lines[s][i].pers = pers;
            comic_lines[s][i].text = (char *)malloc((size_t)len + 1);
            if (!comic_lines[s][i].text) { fclose(f); return -9; }
            if (fread(comic_lines[s][i].text, 1, len, f) != len) {
                fclose(f);
                return -10;
            }
            comic_lines[s][i].text[len] = '\0';
        }
    }
    fclose(f);
    log_line("supercow_boot.log", "comics.bin ok stages=%d pers=%d lines=%d",
             stage_count, pers_count, comic_line_count[0]);
    return 0;
}

/* World-map diary entries (menu/diary.bin, generated by build_menu_assets.py
   from the original txt/ru/diary.txt; 60 entries stage-major, index
   (stage-1)*6 + (level-1), empty string for levels without an entry). */
static char *diary_str[60];
static int diary_count;

static int diary_data_load(void)
{
    FILE *f = fopen("menu/diary.bin", "rb");
    char magic[4];
    unsigned short version = 0, count = 0;
    int i;
    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCDB", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&count, 2, 1, f) != 1 ||
        version != 1 || count > 60) {
        fclose(f);
        return -2;
    }
    diary_count = count;
    for (i = 0; i < count; i++) {
        unsigned short len = 0;
        if (fread(&len, 2, 1, f) != 1 || len > 1024) { fclose(f); return -3; }
        diary_str[i] = (char *)malloc((size_t)len + 1);
        if (!diary_str[i]) { fclose(f); return -4; }
        if (fread(diary_str[i], 1, len, f) != len) { fclose(f); return -5; }
        diary_str[i][len] = '\0';
    }
    fclose(f);
    log_line("supercow_boot.log", "diary.bin ok entries=%d", count);
    return 0;
}

static const char *diary_text_for(int stage, int level_no)
{
    int idx;
    if (stage < 1 || stage > 10 || level_no < 1 || level_no > 6) return "";
    idx = (stage - 1) * 6 + (level_no - 1);
    if (idx < 0 || idx >= diary_count || !diary_str[idx]) return "";
    return diary_str[idx];
}

/* Credits slideshow records (menu/credits.bin, SCCR). */
typedef struct {
    int pers;        /* -1 none, else index into comic pers portraits */
    char *position;  /* gold role line (gamecredits_t.position) */
    char *name;      /* white name/credit block (gamecredits_t.name) */
    char *text;      /* unused role line kept from the PC script */
} CreditRecord;

static CreditRecord *credit_records;
static int credit_record_count;

static char *read_bin_string(FILE *f)
{
    unsigned short len = 0;
    char *s;
    if (fread(&len, 2, 1, f) != 1) return NULL;
    s = (char *)malloc((size_t)len + 1);
    if (!s) return NULL;
    if (len && fread(s, 1, len, f) != len) { free(s); return NULL; }
    s[len] = '\0';
    return s;
}

static int credits_data_load(void)
{
    FILE *f = fopen("menu/credits.bin", "rb");
    char magic[4];
    unsigned short version = 0, count = 0;
    int i;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCCR", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&count, 2, 1, f) != 1 ||
        version != 2 || count > 64) {
        fclose(f);
        return -2;
    }
    credit_records = (CreditRecord *)calloc((size_t)count + 1,
                                             sizeof(CreditRecord));
    if (!credit_records) { fclose(f); return -3; }
    credit_record_count = count;
    for (i = 0; i < count; i++) {
        signed char pers = -1;
        if (fread(&pers, 1, 1, f) != 1) { fclose(f); return -4; }
        credit_records[i].pers = pers;
        credit_records[i].position = read_bin_string(f);
        credit_records[i].name = read_bin_string(f);
        credit_records[i].text = read_bin_string(f);
        if (!credit_records[i].position || !credit_records[i].name ||
            !credit_records[i].text) {
            fclose(f);
            return -5;
        }
    }
    fclose(f);
    /* Port credit: the last card before the happy-end splash. */
    credit_records[count].pers = -1;
    credit_records[count].position = (char *)"Портировал игру Byblukan,";
    credit_records[count].name = (char *)"vibe-коддингом с помощью ChatGPT Astra 6.3 и Deepseek Flash V4.1 Flash 1214";
    credit_records[count].text = (char *)"";
    credit_record_count = count + 1;
    log_line("supercow_boot.log", "credits.bin ok records=%d", count);
    return 0;
}


/* Level backgrounds (menu/levelbacks/backgrounds.bin, SCBG): 20 sets of
   2..8 scrolling planes from the original backgrounds.txt. */
typedef struct {
    int tex;
    float speed, vertical, wind, vertdelta, width, height, distance;
    int flags;   /* bit0 single, bit1 noblend */
    unsigned char r, g, b, a;
    int zastup_up, zastup_down;
} BgPlane;

typedef struct {
    BgPlane *planes;
    int count;
} BgSet;

static BgSet bg_sets[20];
static int bg_set_count;
static char *bg_tex_names[32];
static int bg_tex_name_count;
static SCTex bg_pool[32];
static int bg_pool_ok[32];
static int bg_current_set = -1;
static float bg_seconds;

static int backgrounds_data_load(void)
{
    FILE *f = fopen("levelbacks/backgrounds.bin", "rb");
    char magic[4];
    unsigned short version = 0, set_count = 0, tex_count = 0;
    int i, s, p;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCBG", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&set_count, 2, 1, f) != 1 ||
        fread(&tex_count, 2, 1, f) != 1 ||
        version != 1 || set_count > 20 || tex_count > 32) {
        fclose(f);
        return -2;
    }
    bg_set_count = set_count;
    bg_tex_name_count = tex_count;
    for (i = 0; i < tex_count; i++) {
        bg_tex_names[i] = read_bin_string(f);
        if (!bg_tex_names[i]) { fclose(f); return -3; }
    }
    for (s = 0; s < set_count; s++) {
        unsigned char pcnt = 0;
        BgSet *set = &bg_sets[s];
        if (fread(&pcnt, 1, 1, f) != 1 || pcnt > 16) { fclose(f); return -4; }
        set->count = pcnt;
        set->planes = (BgPlane *)calloc(pcnt ? pcnt : 1, sizeof(BgPlane));
        if (!set->planes) { fclose(f); return -5; }
        for (p = 0; p < pcnt; p++) {
            BgPlane *pl = &set->planes[p];
            unsigned short tex = 0, zu = 0, zd = 0;
            unsigned char flags = 0, pad = 0, rgba[4] = { 255, 255, 255, 255 };
            if (fread(&tex, 2, 1, f) != 1 ||
                fread(&pl->speed, 4, 1, f) != 1 ||
                fread(&pl->vertical, 4, 1, f) != 1 ||
                fread(&pl->wind, 4, 1, f) != 1 ||
                fread(&pl->vertdelta, 4, 1, f) != 1 ||
                fread(&pl->width, 4, 1, f) != 1 ||
                fread(&pl->height, 4, 1, f) != 1 ||
                fread(&pl->distance, 4, 1, f) != 1 ||
                fread(&flags, 1, 1, f) != 1 || fread(&pad, 1, 1, f) != 1 ||
                fread(rgba, 1, 4, f) != 4 ||
                fread(&zu, 2, 1, f) != 1 || fread(&zd, 2, 1, f) != 1) {
                fclose(f);
                return -6;
            }
            pl->tex = tex;
            pl->flags = flags;
            pl->r = rgba[0]; pl->g = rgba[1]; pl->b = rgba[2]; pl->a = rgba[3];
            pl->zastup_up = zu;
            pl->zastup_down = zd;
        }
    }
    fclose(f);
    log_line("supercow_boot.log", "backgrounds.bin ok sets=%d textures=%d",
             set_count, tex_count);
    return 0;
}


/* Animated menu background (AnimateBack: animback0 base + scrolling
   sky/water/waterfall quads from level0.lev + falling leaves). */
typedef struct {
    int tex;
    int type;   /* 0 static, 1 sky, 2 water, 3 waterfall, 4 spray, 5 leaves */
    float rect[4];
    float rot;
    float dtpos[2];
    int flip;
    int laver;
} AnimQuad;

static AnimQuad *anim_quads;
static int anim_quad_count;
static char *anim_tex_names[16];
static int anim_tex_count;
static unsigned short anim_tex_dw[16], anim_tex_dh[16];
static MTex t_animtex[16];
static int t_animtex_ok[16];
static int anim_leaf_tex[4];
static MTex t_animback0;

static int animback_data_load(void)
{
    FILE *f = fopen("menu/animback.bin", "rb");
    char magic[4];
    unsigned short version = 0, tex_count = 0, quad_count = 0;
    int i, q;

    if (!f) return -1;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "SCAB", 4) != 0 ||
        fread(&version, 2, 1, f) != 1 || fread(&tex_count, 2, 1, f) != 1 ||
        fread(&quad_count, 2, 1, f) != 1 ||
        version != 1 || tex_count > 16 || quad_count > 256) {
        fclose(f);
        return -2;
    }
    anim_tex_count = tex_count;
    anim_quad_count = quad_count;
    for (i = 0; i < tex_count; i++) {
        unsigned char len = 0;
        if (fread(&len, 1, 1, f) != 1) { fclose(f); return -3; }
        anim_tex_names[i] = (char *)malloc((size_t)len + 1);
        if (!anim_tex_names[i]) { fclose(f); return -3; }
        if ((len && fread(anim_tex_names[i], 1, len, f) != len) ||
            fread(&anim_tex_dw[i], 2, 1, f) != 1 ||
            fread(&anim_tex_dh[i], 2, 1, f) != 1) {
            fclose(f);
            return -4;
        }
        anim_tex_names[i][len] = '\0';
    }
    anim_quads = (AnimQuad *)calloc(quad_count ? quad_count : 1, sizeof(AnimQuad));
    if (!anim_quads) { fclose(f); return -5; }
    for (q = 0; q < quad_count; q++) {
        AnimQuad *qd = &anim_quads[q];
        unsigned char tb[2] = { 0, 0 }, flip = 0;
        int laver = 0;
        if (fread(tb, 1, 2, f) != 2 ||
            fread(qd->rect, 4, 4, f) != 4 ||
            fread(&qd->rot, 4, 1, f) != 1 ||
            fread(qd->dtpos, 4, 2, f) != 2 ||
            fread(&flip, 1, 1, f) != 1 ||
            fread(&laver, 4, 1, f) != 1) {
            fclose(f);
            return -6;
        }
        qd->tex = tb[0];
        qd->type = tb[1];
        qd->flip = flip;
        qd->laver = laver;
    }
    fclose(f);
    for (i = 0; i < 4; i++) anim_leaf_tex[i] = -1;
    for (i = 0; i < tex_count; i++) {
        char want[16];
        int k;
        snprintf(want, sizeof(want), "animleaf%d", i + 1);
        for (k = 0; k < tex_count; k++)
            if (!strcmp(anim_tex_names[k], want)) anim_leaf_tex[i] = k;
    }
    log_line("supercow_boot.log", "animback.bin ok quads=%d textures=%d",
             quad_count, tex_count);
    return 0;
}

static __attribute__((unused)) void draw_animback(unsigned int tint)
{
    int i;
    if (t_animback0.ok)
        mtex_draw(&t_animback0, 0, 0, SCR_WIDTH, SCR_HEIGHT, 0, 0, 1, 1, tint);
    sceGuTexWrap(GU_REPEAT, GU_REPEAT);
    for (i = 0; i < anim_quad_count; i++) {
        const AnimQuad *qd = &anim_quads[i];
        float sx0, sx1, sy0, sy1, top, bot, u0 = 0.0f, v0 = 0.0f, du, dv;
        if (qd->type == 4 || qd->type == 5) continue;   /* emitters only */
        if (qd->tex < 0 || qd->tex >= anim_tex_count || !t_animtex_ok[qd->tex])
            continue;
        sx0 = 240.0f + qd->rect[0] * 0.6f;
        sx1 = 240.0f + qd->rect[2] * 0.6f;
        sy0 = 136.0f - qd->rect[1] * 0.45333f;
        sy1 = 136.0f - qd->rect[3] * 0.45333f;
        top = sy0 < sy1 ? sy0 : sy1;
        bot = sy0 < sy1 ? sy1 : sy0;
        du = fabsf(qd->rect[2] - qd->rect[0]) /
             (float)(anim_tex_dw[qd->tex] ? anim_tex_dw[qd->tex] : 1);
        dv = fabsf(qd->rect[3] - qd->rect[1]) /
             (float)(anim_tex_dh[qd->tex] ? anim_tex_dh[qd->tex] : 1);
        switch (qd->type) {
        case 1: u0 = -screen_time * 0.003f; break;
        case 2:
            u0 = -qd->dtpos[0] * screen_time * 0.002f;
            v0 = -qd->dtpos[1] * screen_time * 0.002f;
            break;
        case 3:
            u0 = -qd->dtpos[0] * screen_time * 0.01f;
            v0 = -qd->dtpos[1] * screen_time * 0.01f;
            break;
        default: break;
        }
        if (qd->flip) {
            mtex_draw(&t_animtex[qd->tex], sx0, top, sx1, bot,
                      u0 + du, v0, u0, v0 + dv, tint);
        } else {
            mtex_draw(&t_animtex[qd->tex], sx0, top, sx1, bot,
                      u0, v0, u0 + du, v0 + dv, tint);
        }
    }
    /* falling leaves (analytic cycles, no particle state) */
    for (i = 0; i < 24; i++) {
        int li = anim_leaf_tex[i & 3];
        const MTex *mt;
        float cycle, phase, x, y, w, h, fade, a;
        unsigned int col;
        if (li < 0 || !t_animtex_ok[li]) continue;
        mt = &t_animtex[li];
        cycle = 7.0f + (float)(i & 3) * 1.3f;
        phase = fmodf(screen_time + (float)i * 1.618f, cycle) / cycle;
        x = 16.0f + fmodf((float)i * 97.0f + screen_time * (10.0f + (float)(i % 3) * 4.0f),
                          448.0f);
        x += sinf(screen_time * 1.3f + (float)i) * 6.0f;
        y = -16.0f + phase * 300.0f;
        w = 20.0f;
        h = mt->tex.w ? w * (float)mt->tex.h / (float)mt->tex.w : w;
        fade = sinf(phase * 3.14159265f);
        a = ((tint >> 24) & 0xFFu) * (fade > 0.0f ? fade : 0.0f);
        col = ((unsigned int)a << 24) | (tint & 0x00FFFFFFu);
        mtex_draw(mt, x, y, x + w, y + h, 0, 0, 1, 1, col);
    }
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
}

static void comics_data_free(void)
{
    int s, i;
    for (s = 0; s < 10; s++) {
        if (!comic_lines[s]) continue;
        for (i = 0; i < comic_line_count[s]; i++)
            free(comic_lines[s][i].text);
        free(comic_lines[s]);
        comic_lines[s] = NULL;
        comic_line_count[s] = 0;
    }
    for (i = 0; i < 10; i++) {
        free(comic_pers_names[i]);
        comic_pers_names[i] = NULL;
    }
    comic_pers_count = 0;
}

/* Replace the first %i/%d with a and the second with b ("Этап %i  Уровень %i"). */
static void fmt_i2(const char *fmt, int a, int b, char *out, size_t out_sz)
{
    size_t o = 0;
    const char *p = fmt;
    int which = 0;
    if (!out_sz) return;
    while (*p && o + 16 < out_sz) {
        if (p[0] == '%' && (p[1] == 'i' || p[1] == 'd')) {
            int v = (which == 0) ? a : b;
            which++;
            o += (size_t)snprintf(out + o, out_sz - o, "%d", v);
            p += 2;
        } else {
            out[o++] = *p++;
        }
    }
    out[o] = '\0';
}

static void load_ground_texture(int i)
{
    char path[128];
    snprintf(path, sizeof(path),
             "levelobjs/_a_ground%d.4444", i + 1);
    int rc = sc_tex_load_rgba(path, &ground_tex[i]);
    ground_tex_ok[i] = (rc == 0);
    log_line("supercow_level.log", "tex ground%d rc=%d bytes=%u psm=%u sw=%d",
             i + 1, rc, ground_tex[i].bytes, ground_tex[i].psm, ground_tex[i].swizzled);
    if (!rc) sceKernelDcacheWritebackRange(ground_tex[i].data, ground_tex[i].bytes);
}

static void load_ground_textures(void)
{
    for (int i = 0; i < 5; i++) load_ground_texture(i);
}

static void load_background_textures(void)
{
    int i, p;
    for (i = 0; i < bg_tex_name_count; i++) {
        if (bg_pool_ok[i]) {
            sc_tex_free(&bg_pool[i]);
            bg_pool_ok[i] = 0;
        }
    }
    bg_current_set = -1;
    if (!bg_set_count) return;
    bg_seconds = 0.0f;
    bg_current_set = (level.background >= 0 && level.background < bg_set_count)
                     ? level.background : 0;
    for (p = 0; p < bg_sets[bg_current_set].count; p++) {
        int ti = bg_sets[bg_current_set].planes[p].tex;
        char path[160];
        if (ti < 0 || ti >= bg_tex_name_count || bg_pool_ok[ti]) continue;
        snprintf(path, sizeof(path),
                 "levelbacks/%s.4444", bg_tex_names[ti]);
        bg_pool_ok[ti] = sc_tex_load_rgba(path, &bg_pool[ti]) == 0;
        if (!bg_pool_ok[ti])
            log_line("supercow_level.log", "bg tex %s FAILED", bg_tex_names[ti]);
    }
    sceKernelDcacheWritebackAll();
}

static int platform_texture_index(const char *name);
static int trampoline_texture_index(const char *name);
static int coin_texture_index(const char *name);
static void classify_level_objects(void);
static int enemy_draw_cache_ready;

static void load_platform_textures_for_level(void)
{
    static const char * const names[16] = {
        "platform1", "platform2", "platform3", "platform4", "platform5",
        "platform6", "platform7", "platform8", "platform9", "platform10",
        "dynplatform1", "dynplatform2", "dynplatform3", "dynplatform4",
        "elevator1", "elevator2"
    };
    int needed[16];
    int i;
    memset(needed, 0, sizeof(needed));
    for (i = 0; i < level.object_count; i++) {
        int idx = platform_texture_index(level.objects[i].name);
        if (idx >= 0 && idx < 16) needed[idx] = 1;
    }
    for (i = 0; i < 16; i++) {
        if (!needed[i]) {
            if (platform_tex_ok[i]) {
                sc_tex_free(&platform_tex[i]);
                platform_tex_ok[i] = 0;
            }
            continue;
        }
        if (!platform_tex_ok[i]) {
            char path[128];
            int rc;
            snprintf(path, sizeof(path), "levelobjs/%s.4444", names[i]);
            rc = sc_tex_load_rgba(path, &platform_tex[i]);
            if (rc != 0) {
                snprintf(path, sizeof(path), "levelobjs/platform3.4444");
                rc = sc_tex_load_rgba(path, &platform_tex[i]);
            }
            platform_tex_ok[i] = rc == 0;
        }
    }
    sceKernelDcacheWritebackAll();
}

static void load_object_textures(void)
{
    int i;
    static const char *const water_paths[] = {
        "levelobjs/waterfall.4444", "levelobjs/waterfall2.4444", "levelobjs/waterup.4444"
    };
    water_ready = water_present;
    for (i = 0; i < 3 && water_ready; ++i) {
        if (sc_tex_load_rgba(water_paths[i], &water_tex[i]) ||
            water_tex[i].w != 128 || water_tex[i].h != (i == 2 ? 64 : 128))
            water_ready = 0;
    }
    /* Older packages can still use the static atlas image. */
    if (!water_ready)
        for (i = 0; i < 3; ++i) sc_tex_free(&water_tex[i]);
    /* Platform textures for this level are loaded by load_level_data(). */
    for (i = 0; i < 4; i++) {
        char path[128];
        int rc;
        snprintf(path, sizeof(path), "levelobjs/trampoline%d.4444", i + 1);
        rc = sc_tex_load_rgba(path, &trampoline_tex[i]);
        trampoline_tex_ok[i] = rc == 0;
        log_line("supercow_level.log", "trampoline tex%d rc=%d bytes=%u",
                 i + 1, rc, trampoline_tex[i].bytes);
    }
    {
        /* CLevelObj.DrawTrampo overlays the pressed atlas when obj_time > 0
           (trampopressed*.tga in the original). Load only the types used by
           this level to keep the PSP heap free. */
        int needed[4] = { 0, 0, 0, 0 };
        for (i = 0; i < level.object_count; i++) {
            int t = trampoline_texture_index(level.objects[i].name);
            if (t >= 0 && t < 4) needed[t] = 1;
        }
        for (i = 0; i < 4; i++) {
            char path[128];
            int rc;
            if (!needed[i] || !trampoline_tex_ok[i]) continue;
            snprintf(path, sizeof(path), "levelobjs/trampopressed%d.4444", i + 1);
            rc = sc_tex_load_rgba(path, &trampoline_pressed_tex[i]);
            trampoline_pressed_tex_ok[i] = rc == 0;
            log_line("supercow_level.log", "trampoline pressed tex%d rc=%d bytes=%u",
                     i + 1, rc, trampoline_pressed_tex[i].bytes);
        }
    }
    for (i = 0; i < 2; i++) {
        char path[128];
        int rc;
        snprintf(path, sizeof(path), "levelobjs/bridge%d.4444", i);
        rc = sc_tex_load_rgba(path, &bridge_tex[i]);
        bridge_tex_ok[i] = rc == 0;
        log_line("supercow_level.log", "bridge tex%d rc=%d bytes=%u",
                 i, rc, bridge_tex[i].bytes);
    }
    for (i = 0; i < 3; i++) {
        char path[128];
        int rc;
        snprintf(path, sizeof(path), "sprites/coin%d.4444", i + 1);
        rc = sc_tex_load_rgba(path, &coin_tex[i]);
        coin_tex_ok[i] = rc == 0;
        log_line("supercow_level.log", "coin tex%d rc=%d bytes=%u", i + 1, rc, coin_tex[i].bytes);
    }
    if (!sc_tex_load_rgba("sprites/checkpoints.4444", &checkpoint_tex) &&
        (checkpoint_tex.w != 256 || checkpoint_tex.h != 128))
        sc_tex_free(&checkpoint_tex);
    sc_tex_load_rgba("sprites/effects.4444", &effects_tex);
    int rc = sc_tex_load_rgba("sprites/pickups.4444", &pickup_tex);
    if (!rc && (pickup_tex.w != 512 || pickup_tex.h != 512)) {
        sc_tex_free(&pickup_tex);
        rc = -1;
    }
    /* Build-126 garbage crush/bloom atlas (flower cells + particle cells). */
    {
        int grc = sc_tex_load_rgba("sprites/garbage.4444", &garbage_tex);
        if (!grc && (garbage_tex.w != SC_GARBAGE_TEX_SIZE ||
                     garbage_tex.h != SC_GARBAGE_TEX_SIZE)) {
            sc_tex_free(&garbage_tex);
            grc = -1;
        }
        log_line("supercow_level.log", "garbage tex rc=%d bytes=%u",
                 grc, garbage_tex.bytes);
    }
    log_line("supercow_level.log", "pickups rc=%d bytes=%u", rc, pickup_tex.bytes);
    sceKernelDcacheWritebackAll();
}

static void banjo_free(void)
{
    free(banjo_corners);
    banjo_corners = NULL;
    banjo_count = 0;
    sc_tex_free(&banjo_tex);
    banjo_ok = 0;
}

static int banjo_rd_i32(const unsigned char *d, size_t size, size_t *off, int32_t *out)
{
    uint32_t v;
    if (*off + 4 > size) return -1;
    memcpy(&v, d + *off, 4);
    *off += 4;
    *out = (int32_t)v;
    return 0;
}

static int banjo_rd_f32(const unsigned char *d, size_t size, size_t *off, float *out)
{
    int32_t bits;
    if (banjo_rd_i32(d, size, off, &bits) != 0) return -1;
    memcpy(out, &bits, sizeof(bits));
    return isfinite(*out) ? 0 : -1;
}

/* banjo.msh (CMeshHost.LoadFromMemory): "MSH", smooth flag, translate
   and euler vec3s, a byte, vertex/face counts, verts, face indices,
   per-corner UVs (v flipped by the host loader). */
static void load_banjo(void)
{
    FILE *f;
    unsigned char *data;
    float *verts = NULL, *uvs = NULL;
    int32_t *idx = NULL;
    int32_t nv = 0, nf = 0;
    size_t size, off;
    int tex_ok, i, rc = -1;

    banjo_free();
    tex_ok = sc_tex_load_rgba(
        "characters/banjo.4444", &banjo_tex) == 0;
    f = fopen("characters/banjo.msh", "rb");
    if (!f) return;
    data = (unsigned char *)malloc(65536);
    if (!data) { fclose(f); return; }
    size = fread(data, 1, 65536, f);
    fclose(f);
    off = 0;
    if (size < 3 || memcmp(data, "MSH", 3) != 0) goto done;
    off = 3 + 1 + 12 + 12 + 1;   /* smooth, translate, euler, pad byte */
    if (banjo_rd_i32(data, size, &off, &nv) != 0 ||
        banjo_rd_i32(data, size, &off, &nf) != 0) goto done;
    if (nv <= 0 || nv > 8192 || nf <= 0 || nf > 4096) goto done;
    if (off + (size_t)nv * 12 + (size_t)nf * 36 > size) goto done;
    verts = (float *)malloc((size_t)nv * 3 * sizeof(float));
    idx = (int32_t *)malloc((size_t)nf * 3 * sizeof(int32_t));
    uvs = (float *)malloc((size_t)nf * 3 * 2 * sizeof(float));
    banjo_corners = (SCCharVertex *)malloc((size_t)nf * 3 * sizeof(SCCharVertex));
    if (!verts || !idx || !uvs || !banjo_corners) goto done;
    for (i = 0; i < nv * 3; i++)
        if (banjo_rd_f32(data, size, &off, &verts[i]) != 0) goto done;
    for (i = 0; i < nf * 3; i++)
        if (banjo_rd_i32(data, size, &off, &idx[i]) != 0) goto done;
    for (i = 0; i < nf * 3 * 2; i++)
        if (banjo_rd_f32(data, size, &off, &uvs[i]) != 0) goto done;
    for (i = 0; i < nf * 3; i++) {
        int32_t vi = idx[i];
        if (vi < 0 || vi >= nv) goto done;
        banjo_corners[i].x = verts[vi * 3 + 0];
        banjo_corners[i].y = verts[vi * 3 + 1];
        banjo_corners[i].z = verts[vi * 3 + 2];
        banjo_corners[i].u = uvs[i * 2 + 0];
        banjo_corners[i].v = 1.0f - uvs[i * 2 + 1];
    }
    banjo_count = nf * 3;
    banjo_ok = tex_ok && banjo_count <= MAX_COW_TVERTS;
    rc = banjo_ok ? 0 : -1;
done:
    free(verts);
    free(idx);
    free(uvs);
    free(data);
    if (rc != 0) banjo_free();
    log_line("supercow_level.log", "banjo ok=%d tex=%d count=%d",
             banjo_ok, tex_ok, banjo_count);
}

static void load_cow(int gameplay)
{
    int model_rc = sc_character_load_skeleton(&cow,
        "characters/cow.skl");
    int tex_rc = sc_tex_load_rgba(
        "characters/korova.4444", &cow_tex);
    int stand_rc = -1, walk_rc = -1, jump_rc = -1, fall_rc = -1;
    if (model_rc == 0) {
        stand_rc = sc_character_load_animation(&cow,
            "characters/cow_stand.anm", SC_ANIM_STAND);
        if (!gameplay) {
            /* Menu hero (MenuScreen): the cow plays the banjo (prop mesh
               geomobjs/banjo.* drawn by draw_banjo).  The pose clip is
               stored in the WALK slot, which only the menu preview
               uses here. */
            walk_rc = sc_character_load_animation(&cow,
                "characters/cow_banjo.anm", SC_ANIM_WALK);
            load_banjo();
        }
        if (gameplay) {
            cow_shock_time = 0;
            /* CMainHero BT_WALK plays cow_beg.anm; cow_walk.anm is a
               different (all-fours) clip whose legs fold under the body. */
            walk_rc = sc_character_load_animation(&cow,
                "characters/cow_beg.anm", SC_ANIM_WALK);
            jump_rc = sc_character_load_animation(&cow,
                "characters/cow_jump_up.anm", SC_ANIM_JUMP);
            fall_rc = sc_character_load_animation(&cow,
                "characters/cow_jump_down.anm", SC_ANIM_FALL);
            sc_character_load_animation(&cow, "characters/cow_liana.anm", SC_ANIM_LIANA);
            sc_character_load_animation(&cow, "characters/cow_lookdown.anm", SC_ANIM_LOOKDOWN);
            sc_character_load_animation(&cow, "characters/cow_shock.anm", SC_ANIM_SHOCK);
            sc_character_load_animation(&cow, "characters/cow_death.anm", SC_ANIM_DEATH);
        }
        if (gameplay) sc_character_update_depth_pose(&cow, SC_ANIM_STAND, 0);
        else sc_character_update_animation(&cow, SC_ANIM_STAND, 0.0f);
    }
    cow_ok = model_rc == 0 && tex_rc == 0 && cow.num_faces > 0 && cow.num_faces * 3 <= MAX_COW_TVERTS;
    if (cow_ok) {
        float min_y = cow.corners[0].y, max_y = min_y;
        float min_z = cow.corners[0].z, max_z = min_z;
        int i;
        /* Fit the neutral pose once. Use one scale for both screen axes
           across all clips so poses retain their authored proportions. */
        for (i = 1; i < cow.num_faces * 3; i++) {
            min_y = fminf(min_y, cow.corners[i].y);
            max_y = fmaxf(max_y, cow.corners[i].y);
            min_z = fminf(min_z, cow.corners[i].z);
            max_z = fmaxf(max_z, cow.corners[i].z);
        }
        cow_center_y = (min_y + max_y) * 0.5f;
        cow_floor_z = min_z;
        cow_scale = max_z - min_z > 0.5f ?
                           SC_PLAYER_HEIGHT / (max_z - min_z) : COW_FALLBACK_SCALE;
    }
    else log_line("supercow_level.log", "cow model rc=%d err=%s tex rc=%d faces=%d",
                  model_rc, sc_character_error(), tex_rc, cow.num_faces);
    log_line("supercow_level.log", "cow model rc=%d tex rc=%d stand=%d walk=%d jump=%d fall=%d verts=%d bones=%d faces=%d",
             model_rc, tex_rc, stand_rc, walk_rc, jump_rc, fall_rc,
             cow.num_vertices, cow.num_bones, cow.num_faces);
}

/* Panels from the original game's ui/ folder, converted by tools/build_ui.py. */
static void load_ui_textures(void)
{
    static const char * const names[UI_TEX_COUNT] = {
        "ui/scorebar", "ui/lifebar", "ui/levelbar", "ui/taskbar", "ui/button",
        "ui/lifebar2", "ui/taskicon1", "ui/taskicon2", "ui/taskicon3", "ui/taskicon4",
        "levelobjs/jump", "levelobjs/horseshoe", "levelobjs/firmness", [UI_HEART] = "ui/heart"
    };
    int i;
    for (i = 0; i < UI_TEX_COUNT; i++) {
        char path[160];
        snprintf(path, sizeof(path), "%s.4444", names[i]);
        ui_tex_ok[i] = sc_tex_load_rgba(path, &ui_tex[i]) == 0;
    }
    sceKernelDcacheWritebackAll();
    log_line("supercow_boot.log", "ui panels=%d%d%d%d%d",
             ui_tex_ok[0], ui_tex_ok[1], ui_tex_ok[2], ui_tex_ok[3], ui_tex_ok[4]);
}

/* One textured screen-space quad, drawn immediately in the current GU list. */
static void draw_ui_panel_uv(int index, float x0, float y0, float x1, float y1,
                             float u0, float v0, float u1, float v1)
{
    TVertex *v;
    const SCTex *t;
    font_flush();
    if (index < 0 || index >= UI_TEX_COUNT || !ui_tex_ok[index]) return;
    t = &ui_tex[index];
    v = sceGuGetMemory(6 * sizeof(*v));
    v[0] = (TVertex){u0, v0, x0, y0, 0.0f};
    v[1] = (TVertex){u1, v0, x1, y0, 0.0f};
    v[2] = (TVertex){u1, v1, x1, y1, 0.0f};
    v[3] = (TVertex){u0, v0, x0, y0, 0.0f};
    v[4] = (TVertex){u1, v1, x1, y1, 0.0f};
    v[5] = (TVertex){u0, v1, x0, y1, 0.0f};
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(t->psm, 0, 0, t->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, t->w, t->h, t->bufw, t->data);
    sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES,
                    GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    6, 0, v);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void draw_ui_panel(int index, float x0, float y0, float x1, float y1)
{
    draw_ui_panel_uv(index, x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f);
}

static void recalculate_ground(void);

#include "sc_save.h"

typedef struct {
    int  stage;
    int  map_stage;     /* 1..10 for the world map */
    int  map_level_no;  /* 1-based level number inside the stage */
    int  task;          /* curleveltask from the .lev header (map column) */
    float map_x, map_y; /* world-map node position at zero scroll */
    char name[256];
    char path[640];
} SCLevelEntry;

static SCLevelEntry level_entries[MAX_LEVEL_PATHS];
static int level_entry_count;
static int level_entry_index;

static int win_recorded = 0;

static int compare_levels(const void *a, const void *b)
{
    const SCLevelEntry *x = (const SCLevelEntry *)a;
    const SCLevelEntry *y = (const SCLevelEntry *)b;
    if (x->stage != y->stage) return x->stage - y->stage;
    return strcmp(x->name, y->name);
}

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

/* The PSP FAT layer hands back DOS 8.3 names (LEVEL02.LEV), so the extension
   check and the name we use to build atlas paths must be case-insensitive. */
static int is_lev_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot || dot[1] == '\0' || dot[2] == '\0' || dot[3] == '\0' || dot[4] != '\0')
        return 0;
    return ascii_lower(dot[1]) == 'l' && ascii_lower(dot[2]) == 'e' &&
           ascii_lower(dot[3]) == 'v';
}

static void normalize_level_name(char *dst, size_t dst_size, const char *src)
{
    size_t i;
    for (i = 0; i + 1 < dst_size && src[i]; i++)
        dst[i] = ascii_lower(src[i]);
    dst[i] = '\0';
}

/* curleveltask sits in the first kilobyte of every .lev header. */
static int level_task_of(const char *path)
{
    char buf[1024];
    FILE *f = fopen(path, "rb");
    size_t n;
    char *p;
    if (!f) return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    p = strstr(buf, "curleveltask=");
    return p ? atoi(p + 13) : 0;
}

static void collect_levels(void)
{
    static const char *levels_root = "levels";
    static const char *first = "levels/" START_STAGE "/" START_LEVEL;
    static int collected_once;   /* the card contents cannot change mid-run */
    DIR *stages;
    struct dirent *stage;

    if (collected_once) return;
    collected_once = 1;

    /* Keep save slot zero for the selected start level, using its actual
       stage path so the level and its sprite atlas stay together. */
    level_entry_index = 0;
    snprintf(level_entries[0].path, sizeof(level_entries[0].path), "%s", first);
    level_entries[0].stage = atoi(START_STAGE);
    normalize_level_name(level_entries[0].name, sizeof(level_entries[0].name), START_LEVEL);
    level_entries[0].task = level_task_of(first);
    level_entry_count = 1;

    stages = opendir(levels_root);
    if (stages) {
        while ((stage = readdir(stages)) != NULL && level_entry_count < MAX_LEVEL_PATHS) {
            char stage_path[320];
            DIR *files;
            struct dirent *entry;
            if (stage->d_name[0] == '.') continue;
            snprintf(stage_path, sizeof(stage_path), "%s/%s", levels_root, stage->d_name);
            files = opendir(stage_path);
            if (!files) continue;
            while ((entry = readdir(files)) != NULL && level_entry_count < MAX_LEVEL_PATHS) {
                SCLevelEntry *slot = &level_entries[level_entry_count];
                char entry_name[256];
                if (!is_lev_name(entry->d_name)) continue;
                normalize_level_name(entry_name, sizeof(entry_name), entry->d_name);
                /* Xbox stages.txt: numstages=10, stage0..stage9 sum to 47
                   campaign levels (stage 10 has 5). level06.lev in stage 10
                   is cut bonus content, not a map level. */
                if (!strcmp(stage->d_name, "10") &&
                    !strcmp(entry_name, "level06.lev")) continue;
                snprintf(slot->name, sizeof(slot->name), "%s", entry_name);
                snprintf(slot->path, sizeof(slot->path), "%s/%s", stage_path, entry_name);
                if (strcmp(stage->d_name, START_STAGE) == 0 &&
                    strcmp(entry_name, level_entries[0].name) == 0) continue;
                slot->stage = atoi(stage->d_name);
                slot->task = level_task_of(slot->path);
                level_entry_count++;
            }
            closedir(files);
        }
        closedir(stages);
    }
    if (level_entry_count > 2)
        qsort(level_entries + 1, (size_t)(level_entry_count - 1),
              sizeof(SCLevelEntry), compare_levels);
    /* Resume at the last level the player reached (the save is written on
       every level switch and on completion). */
    if (save_data.last_index >= 0 && save_data.last_index < level_entry_count)
        level_entry_index = save_data.last_index;
    else
        level_entry_index = 0;
    log_line("supercow_boot.log", "build=%d levels=%d start=%d",
             BUILD_NUM, level_entry_count, level_entry_index);
}

/* Keep route coordinates and artwork at the same zoom. */
#define MAP_DRAW_SIZE 608.0f
static const float map_units_to_pixels = MAP_DRAW_SIZE / 1024.0f;

/* The route starts at node 0. Stage s ends at node s. */
static void compute_map_positions(void)
{
    int counts[11] = {0}, seen[11] = {0};
    int i, s;
    for (i = 0; i < level_entry_count; i++) {
        s = level_entries[i].stage > 0 ? level_entries[i].stage : 1;
        if (s > 10) s = 10;
        counts[s]++;
    }
    for (i = 0; i < level_entry_count; i++) {
        SCLevelEntry *entry = &level_entries[i];
        float ax, ay, bx, by, p, px, py;
        s = level_entries[i].stage > 0 ? level_entries[i].stage : 1;
        if (s > 10) s = 10;
        entry->map_stage = s;
        entry->map_level_no = ++seen[s];
        p = (float)seen[s] / (float)(counts[s] + 1);
        ax = map_stage_pos[s - 1][0];
        ay = map_stage_pos[s - 1][1];
        bx = map_stage_pos[s][0];
        by = map_stage_pos[s][1];
        px = ax + (bx - ax) * p;
        py = ay + (by - ay) * p;
        entry->map_x = (512.0f + px) * map_units_to_pixels;
        entry->map_y = (512.0f - py) * map_units_to_pixels;
    }
}

/* Defined with the screen layer below. */
static void play_music(int id);

/* Load the current level file and rebuild the simulation, keeping all textures. */
static int enemy_model_index(const char *name)
{
    for (unsigned int i = 0; i < sizeof(enemy_models) / sizeof(*enemy_models); i++)
        if (strcmp(enemy_models[i].name, name) == 0) return (int)i;
    return -1;
}

static void free_enemy_models(void)
{
    for (unsigned int i = 0; i < sizeof(enemy_models) / sizeof(*enemy_models); i++) {
        sc_character_free(&enemy_models[i].character);
        sc_tex_free(&enemy_models[i].tex);
        enemy_models[i].tex_ok = 0;
    }
}

static void load_enemy_model_at(unsigned int i)
{
    EnemyModel *model = &enemy_models[i];
    SCCharacter *character = &model->character;
    char path[128];
    float min_y, max_y, min_z, max_z;

    snprintf(path, sizeof(path), "characters/%s.skl", model->manifest);
    if (sc_character_load_skeleton(character, path) != 0) return;
    for (int slot = 0; slot < SC_ENEMY_ANIM_COUNT; ++slot) {
        if (!strcmp(model->clips[slot], "none")) continue;
        snprintf(path, sizeof(path), "characters/%s.anm", model->clips[slot]);
        if (sc_character_load_animation(character, path, slot) != 0) {
            log_line("supercow_level.log", "animation %s: %s", path, sc_character_error());
            if (slot == SC_ANIM_STAND) {
                sc_character_free(character);
                return;
            }
        }
    }
    /* Use the native UV layout. If a texture is unavailable, the caller
       can still draw the original sprite from the level atlas. */
    snprintf(path, sizeof(path), "characters/%s_tex.4444",
             model->manifest);
    model->tex_ok = sc_tex_load_rgba(path, &model->tex) == 0;
    log_line("supercow_level.log", "enemy tex %s ok=%d",
             model->name, model->tex_ok);
    sc_character_sample_pose(character, SC_ANIM_STAND, 0);
    /* Hanging spiders and the rooted flycatcher face the camera. */
    model->frontal = !strcmp(model->manifest, "spider") || !strcmp(model->name, "flycatcher");
    min_y = max_y = model->frontal ? character->corners[0].x : character->corners[0].y;
    min_z = max_z = character->corners[0].z;
    for (int j = 1; j < character->num_faces * 3; j++) {
        float side = model->frontal ? character->corners[j].x : character->corners[j].y;
        min_y = fminf(min_y, side);
        max_y = fmaxf(max_y, side);
        min_z = fminf(min_z, character->corners[j].z);
        max_z = fmaxf(max_z, character->corners[j].z);
    }
    model->center = (min_y + max_y) * 0.5f;
    model->floor = min_z;
    model->width = max_y - min_y;
    model->height = max_z - min_z;
    if (model->width <= 0.01f || model->height <= 0.01f) {
        sc_character_free(character);
        sc_tex_free(&model->tex);
        model->tex_ok = 0;
        return;
    }
    log_line("supercow_level.log", "enemy mesh %s faces=%d",
             model->name, character->num_faces);
}

static void load_enemy_models(void)
{
    unsigned int needed = 0;
    free_enemy_models();
    for (int i = 0; i < level.object_count; i++) {
        int index = enemy_model_index(level.objects[i].name);
        if (index >= 0) needed |= 1u << index;
    }

    for (unsigned int i = 0; i < sizeof(enemy_models) / sizeof(*enemy_models); i++) {
        if (!(needed & (1u << i))) continue;
        load_enemy_model_at(i);
    }
}

static void load_level_sprites_for_current(void)
{
    int sprite_count = 0;
    if (level_sprites_ok) {
        sc_sprite_atlas_free(&level_sprites);
        level_sprites_ok = 0;
    }
    if (level_entry_index >= 0 && level_entry_index < level_entry_count &&
        level_entries[level_entry_index].stage > 0) {
        char stem[64], idx_path[256], tex0_path[256], tex1_path[256];
        const char *dot;
        snprintf(stem, sizeof(stem), "%s", level_entries[level_entry_index].name);
        dot = strrchr(stem, '.');
        if (dot) stem[dot - stem] = '\0';
        snprintf(idx_path, sizeof(idx_path),
                 "sprites/s%d_%s_atlas.idx",
                 level_entries[level_entry_index].stage, stem);
        snprintf(tex0_path, sizeof(tex0_path),
                 "sprites/s%d_%s_atlas0.4444",
                 level_entries[level_entry_index].stage, stem);
        snprintf(tex1_path, sizeof(tex1_path),
                 "sprites/s%d_%s_atlas1.4444",
                 level_entries[level_entry_index].stage, stem);
        sprite_count = sc_sprite_atlas_load(&level_sprites, idx_path, tex0_path, tex1_path);
    }
    if (sprite_count <= 0) {
        sprite_count = sc_sprite_atlas_load(&level_sprites,
            "sprites/levelobj_atlas.idx",
            "sprites/levelobj_atlas0.4444",
            "sprites/levelobj_atlas1.4444");
    }
    level_sprites_ok = sprite_count > 0;
    log_line("supercow_level.log", "level sprites count=%d", sprite_count);
    if (level_sprites_ok) sceKernelDcacheWritebackAll();
}

/* Staged level loading (BUILD 56): parse / setup / finish split so the
   LOADING screen can advance one step per frame with a progress bar. */
static int load_level_parse(void)
{
    SCLevel fresh;
    const char *paths[3];
    int i, rc = -1;

    memset(&fresh, 0, sizeof(fresh));
    paths[0] = level_entries[level_entry_index].path;
    paths[1] = level_entries[0].path;
    paths[2] = NULL;
    for (i = 0; paths[i]; i++) {
        if (i == 1 && level_entry_index == 0) continue;
        rc = sc_level_load(&fresh, paths[i]);
        log_line("supercow_level.log", "build=%d try=%s rc=%d err=%s", BUILD_NUM, paths[i], rc, sc_level_error());
        if (rc == 0) break;
    }
    if (rc != 0) return rc;

    sc_level_free(&level);
    level = fresh;
    return 0;
}

static int load_level_finish(void)
{
    /* SuperCowGame.StartMusic: curlevelmusic > 4 clamps to the map track. */
    play_music(level.music > 5 ? 5 : level.music);
    recalculate_ground();
    sc_game_free(&game);   /* release the previous level's game buffers */
    if (sc_game_init(&game, &level) != 0) {
        startup_error = "game initialization failed";
        log_line("supercow_level.log", "%s", startup_error);
        return -1;
    }
    funny_text_clear();
    /* The sprite list is built before platform state is initialized.
       Leave one extra world unit beyond the exact cull for rounding. */
    for (int k = obj_sprite_off[0]; k < obj_sprite_off[SC_LEVEL_LAYERS]; ++k) {
        int i = obj_list[k];
        const float *r = level.objects[i].rect;
        sprite_span[k].x = (r[0] + r[2]) * 0.5f;
        sprite_span[k].radius = (pickup_index[i] == SPRITE_LIANA ||
            pickup_index[i] == SPRITE_BLADE || (game.platforms && game.platforms[i].moving))
            ? -1.0f : (fabsf(r[2]-r[0]) + fabsf(r[3]-r[1])) * 0.5f + 2.0f;
    }
    game.lives = save_data.lives;
    boss_music_active = 0;
    reset_level_camera();
    log_line("supercow_level.log",
             "name=%s objs=%d back=%d task=%d music=%d enemies=%d cam=%.2f,%.2f",
             level.name, level.object_count, level.background, level.task, level.music,
             sc_game_enemy_count(&game), cam_x, cam_y);
    return 0;
}

static int load_level_setup(void)
{
    load_background_textures();
    load_platform_textures_for_level();
    load_level_sprites_for_current();
    load_enemy_models();
    /* Atlas is ready: classify every object once (see obj_* cache). */
    classify_level_objects();
    return load_level_finish();
}

static int load_level_data(void)
{
    if (load_level_parse() != 0) return -1;
    return load_level_setup();
}

static int load_level(void)
{
    startup_error = NULL;
    collect_levels();
    if (load_level_data() != 0) return -1;

    load_ground_textures();
    if (!ground_tex_ok[0]) {
        startup_error = "ground texture missing";
        log_line("supercow_level.log", "%s", startup_error);
        return -1;
    }
    /* Backgrounds were already loaded by load_level_data() above. */
    load_object_textures();
    load_cow(1);
    load_ui_textures();
    log_line("supercow_boot.log", "build=%d loaded free=%d largest=%d",
             BUILD_NUM, sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize());
    return 0;
}

static void gu_init(void)
{
    fbp0 = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_8888);
    fbp1 = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_8888);
    zbp  = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_4444);

    sceGuInit();
    sceGuStart(GU_DIRECT, gu_list);
    sceGuDrawBuffer(FB_PSM, fbp0, BUF_WIDTH);
    sceGuDispBuffer(SCR_WIDTH, SCR_HEIGHT, fbp1, BUF_WIDTH);
    sceGuDepthBuffer(zbp, BUF_WIDTH);
    sceGuOffset(2048 - (SCR_WIDTH / 2), 2048 - (SCR_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCR_WIDTH, SCR_HEIGHT);
    sceGuDepthRange(65535, 0);
    sceGuClearDepth(0);
    sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuFrontFace(GU_CW);
    sceGuShadeModel(GU_FLAT);
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static void world_to_screen(float wx, float wy, float *sx, float *sy)
{
    *sx = (wx - cam_x) * cam_zoom + SCR_WIDTH * 0.5f;
    *sy = (cam_y - wy) * cam_zoom + SCR_HEIGHT * 0.5f; /* world Y up, screen Y down */
}

static void draw_bg_quad(float x0, float y0, float x1, float y1,
                         float u0, float v0, float u1, float v1)
{
    /* Bound texture-cache traffic on wide parallax planes. Keep the
       original normalized UVs and share edges across 32-pixel strips. */
    if (x1 <= x0 || x1 <= 0 || x0 >= SCR_WIDTH ||
        y1 <= 0 || y0 >= SCR_HEIGHT || y1 <= y0) return;
    float left = x0 < 0 ? 0 : x0;
    float right = x1 > SCR_WIDTH ? SCR_WIDTH : x1;
    float du = (u1 - u0) / (x1 - x0);
    int strips = (int)ceilf((right - left) / 32.0f);
    int count = 2 * (strips + 1);
    TVertex *q = sceGuGetMemory(count * sizeof(*q));
    for (int i = 0; i <= strips; ++i) {
        float x = i == strips ? right : left + 32.0f * i;
        float u = x == x1 ? u1 : u0 + (x - x0) * du;
        q[2*i] = (TVertex){u, v0, x, y0, 0.0f};
        q[2*i+1] = (TVertex){u, v1, x, y1, 0.0f};
    }
    sceKernelDcacheWritebackRange(q, count * sizeof(*q));
    sceGumDrawArray(GU_TRIANGLE_STRIP,
                    GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, q);
}

/* DrawBackground2 uses horizontal wrap and stretched vertical edges. */
static void draw_background(void)
{
    const float S = 272.0f / 600.0f;
    BgSet *set;
    int pi;

    if (bg_current_set < 0 || bg_current_set >= bg_set_count) return;
    set = &bg_sets[bg_current_set];
    float altitude = sc_camera_background(&level_camera, &game);

    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexWrap(GU_REPEAT, GU_CLAMP);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    for (pi = 0; pi < set->count; pi++) {
        const BgPlane *pl = &set->planes[pi];
        const SCTex *tex;
        float w, h, hh, cy, top, bot;
        if (pl->tex < 0 || pl->tex >= bg_tex_name_count || !bg_pool_ok[pl->tex])
            continue;
        tex = &bg_pool[pl->tex];
        w = pl->width > 0.0f ? pl->width : (float)tex->w;
        h = pl->height > 0.0f ? pl->height : (float)tex->h;
        /* Some full-screen base layers omit height and use a 512px
           texture for the 600px canvas. Cover both viewport edges. */
        if (pi == 0 && pl->height <= 0)
            h = fmaxf(h, 600 + 2*fabsf(pl->vertical + pl->vertdelta * altitude));
        hh = h * S;
        cy = 136.0f - (pl->vertical + pl->vertdelta * altitude) * S;
        top = cy - hh * 0.5f;
        bot = cy + hh * 0.5f;
        /* 5650 textures have no alpha channel (treated as 1.0 by the
           GE), so with a fully opaque vertex colour blending is a no-op.
           Several full-screen background sets use such planes with the
           blend flag unset; skipping the blend pass saves fill work. */
        if ((pl->flags & 2) || (tex->psm == GU_PSM_5650 && pl->a == 255)) {
            sceGuDisable(GU_BLEND);
        } else {
            sceGuEnable(GU_BLEND);
            sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        }
        sceGuColor(ABGR(pl->r, pl->g, pl->b, pl->a));
        sceGuTexMode(tex->psm, 0, 0, tex->swizzled ? GU_TRUE : GU_FALSE);
        sceGuTexImage(0, tex->w, tex->h, tex->bufw, tex->data);
        float scroll = sc_bg_scroll(cam_x, pl->speed, w, bg_seconds, pl->wind);
        if (pl->flags & 1) {
            float step = pl->distance > 0.0f ? pl->distance : w;
            float first = sc_bg_first(SCR_WIDTH / S, w, step, scroll);
            for (float x = first; x < SCR_WIDTH / S; x += step)
                draw_bg_quad(x * S, top, (x + w) * S, bot, 0, 0, 1, 1);
        } else {
            float u0 = fmodf(scroll / w, 1.0f);
            float u1 = u0 + (SCR_WIDTH / S) / w;
            draw_bg_quad(0, top, SCR_WIDTH, bot, u0, 0, u1, 1);
            if (pl->zastup_down && bot < SCR_HEIGHT)
                draw_bg_quad(0, bot - 2 * S, SCR_WIDTH, bot + pl->zastup_down * S,
                             u0, 1.0f - 2.0f / h, u1, 1);
            if (pl->zastup_up && top > 0)
                draw_bg_quad(0, top - pl->zastup_up * S, SCR_WIDTH, top + 2 * S,
                             u0, 0, u1, 2.0f / h);
        }
    }
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuColor(0xFFFFFFFFu);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static int push_rect(float x0, float y0, float x1, float y1, unsigned int color, int n)
{
    float sx0, sy0, sx1, sy1;
    if (n + 6 > MAX_VERTS) return n;
    world_to_screen(x0, y0, &sx0, &sy0);
    world_to_screen(x1, y1, &sx1, &sy1);
    verts[n+0].color=color; verts[n+0].x=sx0; verts[n+0].y=sy0; verts[n+0].z=0;
    verts[n+1].color=color; verts[n+1].x=sx1; verts[n+1].y=sy0; verts[n+1].z=0;
    verts[n+2].color=color; verts[n+2].x=sx1; verts[n+2].y=sy1; verts[n+2].z=0;
    verts[n+3].color=color; verts[n+3].x=sx0; verts[n+3].y=sy0; verts[n+3].z=0;
    verts[n+4].color=color; verts[n+4].x=sx1; verts[n+4].y=sy1; verts[n+4].z=0;
    verts[n+5].color=color; verts[n+5].x=sx0; verts[n+5].y=sy1; verts[n+5].z=0;
    return n + 6;
}

static int push_rect_outline(float x0, float y0, float x1, float y1, unsigned int color, float t, int n)
{
    /* 4 thin border rects, thickness t in world units */
    n = push_rect(x0, y1-t, x1, y1, color, n); /* top */
    n = push_rect(x0, y0, x1, y0+t, color, n); /* bottom */
    n = push_rect(x0, y0, x0+t, y1, color, n); /* left */
    n = push_rect(x1-t, y0, x1, y1, color, n); /* right */
    return n;
}

static int g_visible_ground = 0;
static signed char recalculated_ground[SC_LEVEL_LAYERS][SC_LEVEL_W][SC_LEVEL_H];
/* Per-cell groundtype (PC digit - 1, clamped 0..4) -> ground atlas. */
static signed char recalculated_ground_type[SC_LEVEL_LAYERS][SC_LEVEL_W][SC_LEVEL_H];

/* ar_grounditemmask[gi, -(dy-1), 1+dx] from Ground.cs, expressed as 13 masks. */
static const signed char ground_mask[13][3][3] = {
    {{1,1,1},{1,1,1},{1,1,1}},
    {{0,1,1},{1,1,1},{1,1,1}},
    {{1,1,0},{1,1,1},{1,1,1}},
    {{1,1,1},{1,1,1},{0,1,1}},
    {{1,1,1},{1,1,1},{1,1,0}},
    {{2,1,1},{0,1,1},{2,1,1}},
    {{1,1,2},{1,1,0},{1,1,2}},
    {{1,1,1},{1,1,1},{2,0,2}},
    {{2,0,2},{1,1,1},{1,1,1}},
    {{2,1,1},{0,1,1},{3,0,2}},
    {{1,1,2},{1,1,0},{2,0,3}},
    {{3,0,2},{0,1,1},{2,1,1}},
    {{2,0,3},{1,1,0},{1,1,2}}
};

static void recalculate_ground(void)
{
    int l, x, y, gi, dx, dy;
    memset(recalculated_ground, -1, sizeof(recalculated_ground));
    memset(recalculated_ground_type, 0, sizeof(recalculated_ground_type));
    for (l = 0; l < SC_LEVEL_LAYERS; l++) {
        for (x = 1; x < SC_LEVEL_W - 1; x++) {
            for (y = 1; y < SC_LEVEL_H - 1; y++) {
                int occupied = level.ground[l][y][x] > 0;
                if (!occupied) continue;
                {
                    int gt = level.ground[l][y][x] - 1;
                    if (gt < 0 || gt > 4) gt = 0;   /* Ground.cs fallback */
                    recalculated_ground_type[l][x][y] = (signed char)gt;
                }
                for (gi = 0; gi < 13; gi++) {
                    int match = 1;
                    for (dy = -1; dy <= 1 && match; dy++) {
                        for (dx = -1; dx <= 1 && match; dx++) {
                            int mask = ground_mask[gi][1-dy][1+dx];
                            int neighbor = level.ground[l][y+dy][x+dx] > 0;
                            if (mask == 1 && !neighbor) match = 0;
                            if (mask == 0 && neighbor) match = 0;
                        }
                    }
                    if (match) { recalculated_ground[l][x][y] = (signed char)gi; break; }
                }
                if (recalculated_ground[l][x][y] < 0)
                    recalculated_ground[l][x][y] = 1;
            }
        }
    }
}

/* Ground texcoords from Ground.cs (256x256 atlas, 4x4 tiles of 64px with half-texel inset). */
static const float GTC[13][4] = {
    {0.001953125f,0.001953125f,0.24804688f,0.24804688f},
    {0.5019531f,0.001953125f,0.7480469f,0.24804688f},
    {0.7519531f,0.001953125f,0.9980469f,0.24804688f},
    {0.5019531f,0.25195312f,0.7480469f,0.49804688f},
    {0.7519531f,0.25195312f,0.9980469f,0.49804688f},
    {0.5019531f,0.5019531f,0.7480469f,0.7480469f},
    {0.7519531f,0.5019531f,0.9980469f,0.7480469f},
    {0.7519531f,0.7519531f,0.9980469f,0.9980469f},
    {0.5019531f,0.7519531f,0.7480469f,0.9980469f},
    {0.001953125f,0.7519531f,0.24804688f,0.9980469f},
    {0.25195312f,0.7519531f,0.49804688f,0.9980469f},
    {0.001953125f,0.5019531f,0.24804688f,0.7480469f},
    {0.25195312f,0.5019531f,0.49804688f,0.7480469f},
};
static const float GTCC[4][4] = {
    {0.001953125f,0.001953125f,0.24804688f,0.24804688f},
    {0.25195312f,0.001953125f,0.49804688f,0.24804688f},
    {0.001953125f,0.25195312f,0.24804688f,0.49804688f},
    {0.25195312f,0.25195312f,0.49804688f,0.49804688f},
};

static int __attribute__((unused)) build_ground_debug(int n)
{
    int l, y, x;
    unsigned int colors[6] = {
        0xFF40A040, 0xFF50B050, 0xFF60C060, 0xFF70D070, 0xFF80E080, 0xFF90F090
    };
    float wx0 = cam_x - (SCR_WIDTH * 0.5f) / cam_zoom - 2.0f;
    float wx1 = cam_x + (SCR_WIDTH * 0.5f) / cam_zoom + 2.0f;
    float wy0 = cam_y - (SCR_HEIGHT * 0.5f) / cam_zoom - 2.0f;
    float wy1 = cam_y + (SCR_HEIGHT * 0.5f) / cam_zoom + 2.0f;
    g_visible_ground = 0;
    for (l = 0; l < SC_LEVEL_LAYERS; l++) {
        for (y = 0; y < SC_LEVEL_H; y++) {
            /* Original: vc=(4*(-128+i), 4*(-32+num7), 4*(-128+i+1), 4*(-32+num7-1)). */
            float world_y_top = (float)(-32 + y) * 4.0f;
            float world_y_bot = world_y_top - 4.0f;
            if (world_y_bot > wy1 || world_y_top < wy0) continue;
            for (x = 0; x < SC_LEVEL_W; x++) {
                float world_x; unsigned int c; int gv;
                gv = level.ground[l][y][x];
                if (gv < 0 || gv > 12) continue;
                world_x = (float)(x - 128) * 4.0f;
                if (world_x + 4.0f < wx0 || world_x > wx1) continue;
                g_visible_ground++;
                c = colors[l];
                n = push_rect_outline(world_x, world_y_bot, world_x + 4.0f, world_y_top, c, 0.08f, n);
                if (n + 24 > MAX_VERTS) return n;
            }
        }
    }
    return n;
}

static int push_trect_buffer(TVertex *buffer, int capacity, float x0, float y0,
                             float x1, float y1, float u0, float v0,
                             float u1, float v1, int tn)
{
    float sx0, sy0, sx1, sy1;
    if (tn + 6 > capacity) return tn;
    world_to_screen(x0, y0, &sx0, &sy0);
    world_to_screen(x1, y1, &sx1, &sy1);
    buffer[tn+0].u=u0; buffer[tn+0].v=v0; buffer[tn+0].x=sx0; buffer[tn+0].y=sy0; buffer[tn+0].z=0;
    buffer[tn+1].u=u1; buffer[tn+1].v=v0; buffer[tn+1].x=sx1; buffer[tn+1].y=sy0; buffer[tn+1].z=0;
    buffer[tn+2].u=u1; buffer[tn+2].v=v1; buffer[tn+2].x=sx1; buffer[tn+2].y=sy1; buffer[tn+2].z=0;
    buffer[tn+3].u=u0; buffer[tn+3].v=v0; buffer[tn+3].x=sx0; buffer[tn+3].y=sy0; buffer[tn+3].z=0;
    buffer[tn+4].u=u1; buffer[tn+4].v=v1; buffer[tn+4].x=sx1; buffer[tn+4].y=sy1; buffer[tn+4].z=0;
    buffer[tn+5].u=u0; buffer[tn+5].v=v1; buffer[tn+5].x=sx0; buffer[tn+5].y=sy1; buffer[tn+5].z=0;
    return tn + 6;
}

static int push_trect(float x0, float y0, float x1, float y1,
                      float u0, float v0, float u1, float v1, int tn)
{
    return push_trect_buffer(tverts, MAX_TVERTS, x0, y0, x1, y1,
                             u0, v0, u1, v1, tn);
}

static void draw_ground_textured(int layer)
{
    int y, x, tn = world_vertex_count;
    float wx0 = cam_x - (SCR_WIDTH * 0.5f) / cam_zoom - 2.0f;
    float wx1 = cam_x + (SCR_WIDTH * 0.5f) / cam_zoom + 2.0f;
    float wy0 = cam_y - (SCR_HEIGHT * 0.5f) / cam_zoom - 2.0f;
    float wy1 = cam_y + (SCR_HEIGHT * 0.5f) / cam_zoom + 2.0f;

    if (!ground_tex_ok[0]) return;

    sceGuEnable(GU_TEXTURE_2D);
    /* build78 tried alpha-test here: measured no GE gain on hardware
       (build79 revert) - GE cost is texture fetch/fill, not blending. */
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    /* Xbox DrawGround tints each plane (b,b,b,255) with b = 255,255,220,
     * 170,140,100 for planes 0..5 - far dirt is progressively darker. */
    {
        static const int plane_bright[SC_LEVEL_LAYERS] =
            { 255, 255, 220, 170, 140, 100 };
        int b = (layer >= 0 && layer < SC_LEVEL_LAYERS) ? plane_bright[layer] : 255;
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuColor(ABGR(b, b, b, 255));
    }
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);

    /* One stable vertex buffer per frame: never overwrite data still queued
       for the GE.  Only the camera-visible tile range is scanned (was all
       256 columns per row).  Texture chosen per cell by groundtype
       (Ground.ar_groundtex[0..4]); cells batch per atlas. */
    {
        int x_lo = (int)floorf(wx0 * 0.25f) + 128 - 1;
        int x_hi = (int)floorf(wx1 * 0.25f) + 128 + 1;
        int y_lo = (int)floorf(wy0 * 0.25f) + 32 - 1;
        int y_hi = (int)floorf(wy1 * 0.25f) + 32 + 1;
        int gt;
        if (x_lo < 0) x_lo = 0;
        if (y_lo < 0) y_lo = 0;
        if (x_hi > SC_LEVEL_W - 1) x_hi = SC_LEVEL_W - 1;
        if (y_hi > SC_LEVEL_H - 1) y_hi = SC_LEVEL_H - 1;
        for (gt = 0; gt < 5; gt++) {
            int pass_start = tn;
            if (!ground_tex_ok[gt]) continue;
            sceGuTexMode(ground_tex[gt].psm, 0, 0, ground_tex[gt].swizzled ? GU_TRUE : GU_FALSE);
            sceGuTexImage(0, ground_tex[gt].w, ground_tex[gt].h,
                          ground_tex[gt].bufw, ground_tex[gt].data);
            for (y = y_lo; y <= y_hi && tn < MAX_TVERTS; y++) {
                float world_y_top = (float)(-32 + y) * 4.0f;
                float world_y_bot = world_y_top - 4.0f;
                if (world_y_bot > wy1 || world_y_top < wy0) continue;
                for (x = x_lo; x <= x_hi && tn + 6 <= MAX_TVERTS; x++) {
                    int gv = recalculated_ground[layer][x][y];
                    float world_x;
                    const float *tc;
                    if (gv < 0) continue;
                    if (recalculated_ground_type[layer][x][y] != gt) continue;
                    world_x = (float)(x - 128) * 4.0f;
                    if (world_x + 4.0f < wx0 || world_x > wx1) continue;
                    g_visible_ground++;
                    if (gv == 0) tc = GTCC[(x % 2) + (y % 2) * 2];
                    else tc = GTC[gv < 13 ? gv : 12];
                    /* push_trect assigns v0 to y0 (the bottom vertex here);
                       every other caller passes v_bottom=1, v_top=0, so the
                       ground tile rect must be flipped in V too - passing
                       tc[1],tc[3] upright drew each edge tile upside down
                       (flat side down), scattering the ground. */
                    tn = push_trect(world_x, world_y_bot, world_x + 4.0f, world_y_top,
                                    tc[0], tc[3], tc[2], tc[1], tn);
                }
            }
            if (tn > pass_start) {
                sceKernelDcacheWritebackRange(tverts + pass_start,
                    (unsigned int)(tn - pass_start) * sizeof(*tverts));
                sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                                tn - pass_start, 0, tverts + pass_start);
            }
        }
    }
    world_vertex_count = tn;
    sceGuColor(0xFFFFFFFFu);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

/* Keep submitted vertices alive until the GE finishes this frame. */
static void draw_world_batch(const TVertex *vertices, int count)
{
    TVertex *batch;
    if (count <= 0 || count > MAX_TVERTS - world_vertex_count) return;
    batch = tverts + world_vertex_count;
    memcpy(batch, vertices, count * sizeof(*batch));
    world_vertex_count += count;
    sceKernelDcacheWritebackRange(batch, count * sizeof(*batch));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, batch);
}

static int coin_texture_index(const char *name);

static int platform_texture_index(const char *name)
{
    if (strncmp(name, "platform", 8) == 0) {
        int n = atoi(name + 8);
        if (n >= 1 && n <= 6) return n - 1;
        if (n >= 7 && n <= 9) return n + 1;
        if (n == 10) return 9;
        return 2;
    }
    if (strncmp(name, "dynplatform", 11) == 0) {
        int n = atoi(name + 11);
        if (n >= 1 && n <= 4) return 10 + (n - 1);
        return 10;
    }
    if (strncmp(name, "elevator", 8) == 0) {
        int n = atoi(name + 8);
        if (n >= 1 && n <= 2) return 14 + (n - 1);
        return 14;
    }
    if (strcmp(name, "ice1") == 0) return 6;
    if (strcmp(name, "ice2") == 0) return 7;
    return -1;
}

static int trampoline_texture_index(const char *name)
{
    size_t length = strlen(name);
    if (strncmp(name, "trampo", 6) != 0) return -1;
    if (length > 6 && name[length - 1] >= '1' && name[length - 1] <= '4')
        return name[length - 1] - '1';
    return 0;
}

/* Platform pieces on plane 2 are drawn after plane 1 (below) because
   several levels use them as foreground stone steps/ledges; otherwise
   plane 1 ground and foliage hide them (e.g. the 7-1 stone staircase).
   The exception is a plane-2 piece overlapping the exit portal: keep
   that one behind the plane-1 portal frame (the giant tilted ice on
   10-5), matching the Xbox draw order there. */
static int platform_overlaps_exit(const SCLevelObject *obj)
{
    const SCLevelObject *ex;
    float l, r, b, t, el, er, eb, et;
    if (exit_object_index < 0 || exit_object_index >= level.object_count)
        return 0;
    ex = &level.objects[exit_object_index];
    l = fminf(obj->rect[0], obj->rect[2]);
    r = fmaxf(obj->rect[0], obj->rect[2]);
    b = fminf(obj->rect[1], obj->rect[3]);
    t = fmaxf(obj->rect[1], obj->rect[3]);
    el = fminf(ex->rect[0], ex->rect[2]);
    er = fmaxf(ex->rect[0], ex->rect[2]);
    eb = fminf(ex->rect[1], ex->rect[3]);
    et = fmaxf(ex->rect[1], ex->rect[3]);
    return r > el - 0.5f && l < er + 0.5f &&
           t > eb - 0.5f && b < et + 0.5f;
}

#define PLAT_ALL      0
#define PLAT_L2_DEFER 1  /* plane 2 piece not over exit: draw after plane 1 */
#define PLAT_L2_BEHIND 2 /* plane 2 piece over exit: draw in plane 2 pass */

static void draw_platforms(int layer, int l2_mode)
{
    float visible_half_w = (SCR_WIDTH * 0.5f) / cam_zoom + 2.0f;
    float visible_half_h = (SCR_HEIGHT * 0.5f) / cam_zoom + 2.0f;
    int type, i;
    for (type = 0; type < 16; type++) {
        int n = 0, k;
        if (!platform_tex_ok[type]) continue;
        /* Classified at level load: only this type's objects, in the
           same order the old 16 full scans produced. */
        for (k = obj_plat_off[type]; k < obj_plat_off[type + 1]; k++) {
            i = obj_list[k];
            if (n + 6 > MAX_SPRITE_TVERTS) break;
            {
            SCLevelObject *obj = &level.objects[i];
            float rect[4];
            float left, right, bottom, top, tile_width, x;
            if (obj_layer[i] != layer) continue;
            if (layer == 2 && l2_mode != PLAT_ALL) {
                int overlaps = platform_overlaps_exit(obj);
                if (l2_mode == PLAT_L2_DEFER && overlaps) continue;
                if (l2_mode == PLAT_L2_BEHIND && !overlaps) continue;
            }
            sc_game_get_object_rect(&game, &level, i, rect);
            left = rect[0] < rect[2] ? rect[0] : rect[2];
            right = rect[0] > rect[2] ? rect[0] : rect[2];
            bottom = rect[1] < rect[3] ? rect[1] : rect[3];
            top = rect[1] > rect[3] ? rect[1] : rect[3];
            const SCTex *tex = &platform_tex[type];
            float cx = (left + right) * 0.5f, cy = (bottom + top) * 0.5f;
            float radius = (right - left + top - bottom) * 0.5f;
            if (fabsf(cx - cam_x) > visible_half_w + radius ||
                fabsf(cy - cam_y) > visible_half_h + radius) continue;
            /* Elevators have single images. Platforms and ice use 256x64 strips. */
            int strip = type < 14 && tex->w == 4 * tex->h;
            int tiles = strip ? (int)nearbyintf((right - left) * 32.0f / tex->h) : 1;
            if (tiles < 1) tiles = 1;
            tile_width = (right - left) / tiles;
            float angle = obj->rotation * 0.01745329252f;
            float c = 0.0f, sn = 0.0f;
            float px = 0.0f, py = 0.0f;
            if (angle != 0.0f) {
                c = cosf(angle);
                sn = sinf(angle);
                world_to_screen(cx, cy, &px, &py);
            }
            for (int t = 0; t < tiles && n + 6 <= MAX_SPRITE_TVERTS; t++) {
                int section = sc_span_section(t, tiles);
                float u0 = strip ? section * 0.25f + 0.5f / tex->w : 0;
                float u1 = strip ? (section + 1) * 0.25f - 0.5f / tex->w : 1;
                x = left + t * tile_width;
                int first = n;
                n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                                      x, bottom, left + (t+1)*tile_width, top,
                                      u0, 1.0f, u1, 0.0f, n);
                if (angle != 0.0f) {
                    for (int j = first; j < n; j++) {
                        TVertex *v = &strip_vertices[j];
                        float dx = v->x - px, dy = v->y - py;
                        v->x = px + dx*c + dy*sn;
                        v->y = py - dx*sn + dy*c;
                    }
                }
            }
            }
        }
        if (n <= 0) continue;
        sceGuEnable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexMode(platform_tex[type].psm, 0, 0,
                     platform_tex[type].swizzled ? GU_TRUE : GU_FALSE);
        sceGuTexImage(0, platform_tex[type].w, platform_tex[type].h,
                      platform_tex[type].bufw, platform_tex[type].data);
        draw_world_batch(strip_vertices, n);
    }
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void draw_bridges(int layer)
{
    int type, i, k;
    if (obj_bridge_off[0] == obj_bridge_off[1]) return;
    float half_view = (SCR_WIDTH * 0.5f + 12) / cam_zoom;
    float wx0 = cam_x - half_view, wx1 = cam_x + half_view;
    for (type = 0; type < 2; type++) {
        int n = 0;
        float tile_width = (float)bridge_tex[type].w / 32.0f;
        float cap_width = SC_BRIDGE_CAP;
        if (!bridge_tex_ok[type]) continue;
        for (k = obj_bridge_off[0]; k < obj_bridge_off[1]; k++) {
            i = obj_list[k];
            if (n + 6 > MAX_SPRITE_TVERTS) break;
            {
            SCLevelObject *obj = &level.objects[i];
            float left, right, bottom, top, sx0, sy0, sx1, sy1;
            if (obj_layer[i] != layer) continue;
            left = obj->rect[0] < obj->rect[2] ? obj->rect[0] : obj->rect[2];
            right = obj->rect[0] > obj->rect[2] ? obj->rect[0] : obj->rect[2];
            bottom = obj->rect[1] < obj->rect[3] ? obj->rect[1] : obj->rect[3];
            top = obj->rect[1] > obj->rect[3] ? obj->rect[1] : obj->rect[3];
            world_to_screen(left, bottom, &sx0, &sy0);
            world_to_screen(right, top, &sx1, &sy1);
            if (sx1 < -12 || sx0 > SCR_WIDTH + 12 || sy0 + (right - left) * (cam_zoom / 15.0f) < -12 || sy1 > SCR_HEIGHT + 12)
                continue;
            if (type == 0) {
                n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                                      left, bottom, left + cap_width, top,
                                      0.0f, 1.0f, 1.0f, 0.0f, n);
                if (n + 6 <= MAX_SPRITE_TVERTS)
                    n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                                          right - cap_width, bottom, right, top,
                                          1.0f, 1.0f, 0.0f, 0.0f, n);
            } else {
                SCBridge b = sc_bridge_profile(&game.platforms[i], right - left, game.swing_time);
                float drop0 = 0, x;
                for (x = left + cap_width; x < right - cap_width &&
                     n + 6 <= MAX_SPRITE_TVERTS; x += tile_width) {
                    float x1 = x + tile_width < right - cap_width ? x + tile_width : right - cap_width;
                    float drop1 = sc_bridge_drop(b, x1 - (left + cap_width));
                    if (x1 >= wx0 && x <= wx1) {
                        TVertex *v = strip_vertices + n;
                        n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                                              x, bottom - drop0, x1, top - drop1,
                                              0, 1, (x1 - x) / tile_width, 0, n);
                        /* Shear both triangles together, sharing the edge
                           height with the next plank. No extra draw calls. */
                        float dy = (drop1 - drop0) * cam_zoom;
                        v[1].y += dy;
                        v[5].y -= dy;
                    }
                    drop0 = drop1;
                }
            }
            }
        }
        if (n <= 0) continue;
        sceGuEnable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexMode(bridge_tex[type].psm, 0, 0,
                     bridge_tex[type].swizzled ? GU_TRUE : GU_FALSE);
        sceGuTexImage(0, bridge_tex[type].w, bridge_tex[type].h,
                      bridge_tex[type].bufw, bridge_tex[type].data);
        draw_world_batch(strip_vertices, n);
    }
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void draw_trampoline_quad(const SCTex *tex, const SCLevelObject *obj,
                                 unsigned int color)
{
    float left, right, bottom, top, sx0, sy0, sx1, sy1;
    if (!tex || !tex->data) return;
    left = obj->rect[0] < obj->rect[2] ? obj->rect[0] : obj->rect[2];
    right = obj->rect[0] > obj->rect[2] ? obj->rect[0] : obj->rect[2];
    bottom = obj->rect[1] < obj->rect[3] ? obj->rect[1] : obj->rect[3];
    top = obj->rect[1] > obj->rect[3] ? obj->rect[1] : obj->rect[3];
    world_to_screen(left, bottom, &sx0, &sy0);
    world_to_screen(right, top, &sx1, &sy1);
    if (sx1 < -12 || sx0 > SCR_WIDTH + 12 || sy0 < -12 || sy1 > SCR_HEIGHT + 12)
        return;
    push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                      left, bottom, right, top, obj->inverted ? 1.0f : 0.0f,
                      1.0f, obj->inverted ? 0.0f : 1.0f, 0.0f, 0);
    sceGuTexMode(tex->psm, 0, 0, tex->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, tex->w, tex->h, tex->bufw, tex->data);
    sceGuColor(color);
    draw_world_batch(strip_vertices, 6);
}

static void draw_trampoline_object(int idx)
{
    SCLevelObject *obj;
    int type;
    float timer;
    if (idx < 0 || idx >= level.object_count) return;
    obj = &level.objects[idx];
    type = obj_tramp_type[idx];
    if (type < 0 || type >= 4 || !trampoline_tex_ok[type]) return;
    timer = (game.platforms && idx < game.object_count)
            ? game.platforms[idx].tramp_time : 0.0f;
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    if (timer > 0.0f && trampoline_pressed_tex_ok[type]) {
        /* CLevelObj.DrawTrampo: base quad fades in beneath the
           fully opaque pressed texture over 300 ms. */
        float num = timer / 0.3f;
        unsigned int alpha;
        if (num > 1.0f) num = 1.0f;
        alpha = (unsigned int)(255.0f * (1.0f - num) * (1.0f - num));
        draw_trampoline_quad(&trampoline_tex[type], obj,
                             ABGR(255, 255, 255, alpha));
        draw_trampoline_quad(&trampoline_pressed_tex[type], obj,
                             0xFFFFFFFFu);
    } else {
        draw_trampoline_quad(&trampoline_tex[type], obj, 0xFFFFFFFFu);
    }
    sceGuColor(0xffffffffu);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static int coin_texture_index(const char *name)
{
    if (strcmp(name, "coin1") == 0) return 0;
    if (strcmp(name, "coin2") == 0) return 1;
    if (strcmp(name, "coin3") == 0) return 2;
    return -1;
}

/* One-time per-level classification of every object by name (the names
 * never change during a level; only collected/dynamic-rect state does,
 * and that stays per-frame). Replaces per-frame strcmp/strncmp/atoi
 * and linear atlas searches in all draw paths (build71: 96 ms/frame). */
static void classify_level_objects(void)
{
    int i, type, total;
    int plat_count[16] = {0}, coin_count[3] = {0}, tramp_count[4] = {0};
    int sprite_count[SC_LEVEL_LAYERS] = {0};
    int bridge_count = 0, atlas_hits = 0;
    int cursor[16];
    cloud_count = glow_count = ambient_count = 0;
    water_present = 0;
    exit_object_index = -1;
    task_goal_count = 0;
    obj_fallback_count = 0;
    enemy_draw_cache_ready = 0;

    for (type = 0; type < 17; type++) obj_plat_off[type] = 0;
    for (type = 0; type < 4; type++) obj_coin_off[type] = 0;
    for (type = 0; type < 5; type++) obj_tramp_off[type] = 0;
    obj_bridge_off[0] = obj_bridge_off[1] = 0;

    for (i = 0; i < level.object_count; i++) {
        const char *name = level.objects[i].name;
        unsigned char flags = 0;
        int pt = platform_texture_index(name);
        int ct = coin_texture_index(name);
        int tt = trampoline_texture_index(name);
        int at = -1;

        obj_platform_type[i] = (signed char)pt;
        obj_coin_type[i] = (signed char)ct;
        obj_tramp_type[i] = (signed char)tt;
        obj_layer[i] = (unsigned char)level.objects[i].draw_layer;
        {
            unsigned char xf = 0;
            if (strcmp(name, "Light01") == 0) xf |= OBJX_LIGHT;
            else if (strcmp(name, "water3") == 0) xf |= OBJX_WATER3;
            else if (strcmp(name, "rake") == 0) xf |= OBJX_RAKE;
            else if (strcmp(name, "chasm") == 0) xf |= OBJX_CHASM;
            else if (strcmp(name, "waterfall") == 0) xf |= OBJX_WATERFALL;
            else if (strcmp(name, "cloud2") == 0) xf |= OBJX_CLOUD2;
            obj_xflags[i] = xf;
        }
        if (pt >= 0) plat_count[pt]++;
        if (ct >= 0) coin_count[ct]++;
        if (tt >= 0) tramp_count[tt]++;
        if (strcmp(name, "start") == 0) flags |= OBJC_START;
        if (strcmp(name, "exit") == 0)
            { flags |= OBJC_EXIT; exit_object_index = i; }
        if (level.task == SC_TASK_KEYS && strcmp(name, "key") == 0 &&
            task_goal_count < SC_LEVEL_MAX_OBJECTS)
            task_goal_ids[task_goal_count++] = (short)i;
        else if (level.task == SC_TASK_GEMS) {
            int pi = sc_pickup_index(name);
            /* sc_pickups[0..16] are exactly the objID 31/32 treasures. */
            if (pi >= 0 && pi <= 16 && task_goal_count < SC_LEVEL_MAX_OBJECTS)
                task_goal_ids[task_goal_count++] = (short)i;
        } else if (level.task == SC_TASK_GARBAGE &&
                   (!strcmp(name, "barrel01") || !strcmp(name, "bag") ||
                    !strcmp(name, "box")) &&
                   task_goal_count < SC_LEVEL_MAX_OBJECTS)
            task_goal_ids[task_goal_count++] = (short)i;
        if (strcmp(name, "bridge") == 0) { flags |= OBJC_BRIDGE; bridge_count++; }
        if (strcmp(name, "fence1") == 0 || strcmp(name, "fence2") == 0)
            flags |= OBJC_FENCE;
        if (level.objects[i].draw_layer == 0 &&
            (!strncmp(name, "bush", 4) || !strncmp(name, "decor", 5)))
            flags |= OBJC_FOLIAGE;
        if (!strcmp(name, "hand1") || !strcmp(name, "hand3")) flags |= OBJC_HAND;
        if (sc_game_is_enemy_name(name)) flags |= OBJC_ENEMY;
        if (ct >= 0 || pt >= 0 || tt >= 0 ||
            (flags & OBJC_BRIDGE))
            flags |= OBJC_DEDICATED;
        if (!strcmp(name, "cloud1") || !strcmp(name, "cloud2")) {
            cloud_ids[cloud_count++] = i;
            flags |= OBJC_DEDICATED;
        }
        if (!strcmp(name,"water3") || !strcmp(name,"waterfall") ||
            !strcmp(name,"chasm") || !strcmp(name,"rake")) ambient_ids[ambient_count++] = i;
        if (!strcmp(name, "fire") || !strcmp(name,"start") || !strcmp(name, "exit")) glow_ids[glow_count++] = i;
        obj_flags[i] = flags;
        if (tt >= 0 || (flags & (OBJC_BRIDGE | OBJC_EXIT)))
            obj_fallback_ids[obj_fallback_count++] = (short)i;
        if (level_sprites_ok) {
            const SCSpriteItem *sprite = sc_sprite_atlas_find(&level_sprites, name);
            /* Older PSP atlases lack the entrance frame. */
            if (!sprite && (flags & OBJC_START))
                sprite = sc_sprite_atlas_find(&level_sprites, "exit");
            if (sprite) { at = (int)(sprite - level_sprites.items); atlas_hits++; }
        }
        obj_atlas_idx[i] = (short)at;
        pickup_index[i] = (signed char)sc_pickup_index(name);
        if (!strcmp(name, "waterfall")) {
            pickup_index[i] = SPRITE_WATERFALL;
            water_present = 1;
        }
        if (!strcmp(name, "liana")) pickup_index[i] = SPRITE_LIANA;
        if (!strncmp(name, "guillotine", 10)) pickup_index[i] = SPRITE_BLADE;
        if (sc_tree_fruit_index(name) >= 0) pickup_index[i] = SPRITE_FRUIT_TREE;
        if (!strcmp(name, "tablet")) pickup_index[i] = SPRITE_TABLET;
        if (!strcmp(name, "checkpoint")) pickup_index[i] = SPRITE_CHECKPOINT;
        if (!strcmp(name, "checkpoint2")) pickup_index[i] = SPRITE_CHECKPOINT_EVIL;
        /* Sprite-layer candidate (same predicate the draw path used):
           atlas hit, not dedicated, not enemy, valid layer. */
        {
            int layer = level.objects[i].draw_layer;
            if (at >= 0 && !(flags & (OBJC_DEDICATED | OBJC_ENEMY)) &&
                layer >= 0 && layer < SC_LEVEL_LAYERS)
                sprite_count[layer]++;
        }
    }

    /* Group indices by kind into the shared arena (object order kept). */
    total = 0;
    for (type = 0; type < 16; type++) {
        obj_plat_off[type] = (short)total;
        cursor[type] = total;
        total += plat_count[type];
    }
    obj_plat_off[16] = (short)total;
    for (type = 0; type < 3; type++) {
        obj_coin_off[type] = (short)total;
        cursor[type] = total; /* reuse low slots of cursor[] per kind */
        total += coin_count[type];
    }
    obj_coin_off[3] = (short)total;
    {
        /* Trampolines stay in level object order (not grouped by texture)
           so they can be interleaved with the sprite layer exactly like
           CGameLevel.SortDrawPlanes: a trampo3 on layer 2 must draw at its
           own object index, above the bushes/tubes placed before it. */
        int tramp_total = tramp_count[0] + tramp_count[1] +
                          tramp_count[2] + tramp_count[3];
        obj_tramp_off[0] = (short)total;
        for (type = 1; type < 5; type++) obj_tramp_off[type] = (short)total;
        total += tramp_total;
        obj_tramp_off[4] = (short)total;
    }
    obj_bridge_off[0] = (short)total;
    total += bridge_count;
    obj_bridge_off[1] = (short)total;
    for (type = 0; type < SC_LEVEL_LAYERS; type++) {
        obj_sprite_off[type] = (short)total;
        total += sprite_count[type];
    }
    obj_sprite_off[SC_LEVEL_LAYERS] = (short)total;

    /* Second pass: fill platform segment. */
    for (type = 0; type < 16; type++) cursor[type] = obj_plat_off[type];
    for (i = 0; i < level.object_count; i++)
        if (obj_platform_type[i] >= 0)
            obj_list[cursor[obj_platform_type[i]]++] = (short)i;
    for (type = 0; type < 3; type++) cursor[type] = obj_coin_off[type];
    for (i = 0; i < level.object_count; i++)
        if (obj_coin_type[i] >= 0)
            obj_list[cursor[obj_coin_type[i]]++] = (short)i;
    {
        int w = obj_tramp_off[0];
        for (i = 0; i < level.object_count; i++)
            if (obj_tramp_type[i] >= 0)
                obj_list[w++] = (short)i;
    }
    {
        int w = obj_bridge_off[0];
        for (i = 0; i < level.object_count; i++)
            if (obj_flags[i] & OBJC_BRIDGE)
                obj_list[w++] = (short)i;
    }
    for (type = 0; type < SC_LEVEL_LAYERS; type++) cursor[type] = obj_sprite_off[type];
    for (i = 0; i < level.object_count; i++) {
        int layer = level.objects[i].draw_layer;
        if (obj_atlas_idx[i] >= 0 &&
            !(obj_flags[i] & (OBJC_DEDICATED | OBJC_ENEMY)) &&
            layer >= 0 && layer < SC_LEVEL_LAYERS) {
            int slot = cursor[layer]++;
            const SCLevelObject *o = &level.objects[i];
            float l = fminf(o->rect[0], o->rect[2]);
            float r = fmaxf(o->rect[0], o->rect[2]);
            float b = fminf(o->rect[1], o->rect[3]);
            float t = fmaxf(o->rect[1], o->rect[3]);
            obj_list[slot] = (short)i;
            sprite_span[slot].x = (l + r) * 0.5f;
            sprite_span[slot].y = (b + t) * 0.5f;
            sprite_span[slot].radius = (r - l + t - b) * 0.5f;
        }
    }
    log_line("supercow_level.log",
             "classify objs=%d plat=%d coin=%d tramp=%d bridge=%d atlas=%d spr=%d",
             level.object_count, obj_plat_off[16], obj_coin_off[3],
             obj_tramp_off[4], bridge_count, atlas_hits,
             obj_sprite_off[SC_LEVEL_LAYERS] - obj_sprite_off[0]);
}

static void draw_coins(int layer)
{
    int counts[3] = {0,0,0};
    int i, type, k;
    float cull_x = (SCR_WIDTH * 0.5f + 12.0f) / cam_zoom;
    float cull_y = (SCR_HEIGHT * 0.5f + 12.0f) / cam_zoom;
    float view_l = cam_x - cull_x, view_r = cam_x + cull_x;
    float view_b = cam_y - cull_y, view_t = cam_y + cull_y;
    for (type = 0; type < 3; type++) {
    if (!coin_tex_ok[type]) continue;
    for (k = obj_coin_off[type]; k < obj_coin_off[type + 1]; k++) {
        i = obj_list[k];
        SCLevelObject *obj;
        float left, right, bottom, top;
        if (obj_layer[i] != layer) continue;
        float sx0, sy0, sx1, sy1;
        unsigned int anim_frame;
        float u0, v0;
        int tn;
        if (game.collected && i < game.object_count && game.collected[i]) continue;
        obj = &level.objects[i];
        left = obj->rect[0] < obj->rect[2] ? obj->rect[0] : obj->rect[2];
        right = obj->rect[0] > obj->rect[2] ? obj->rect[0] : obj->rect[2];
        bottom = obj->rect[1] < obj->rect[3] ? obj->rect[1] : obj->rect[3];
        top = obj->rect[1] > obj->rect[3] ? obj->rect[1] : obj->rect[3];
        if (right < view_l || left > view_r || top < view_b || bottom > view_t)
            continue;
        world_to_screen(left, bottom, &sx0, &sy0);
        world_to_screen(right, top, &sx1, &sy1);
        tn = counts[type];
        if (tn + 6 > MAX_SPRITE_TVERTS) continue;
        anim_frame = (pickup_ms / 40u + (unsigned int)i * 7u) & 15u;
        u0 = (float)(anim_frame % 4u) * 0.25f + 0.004f;
        v0 = (float)(anim_frame / 4u) * 0.25f + 0.004f;
        counts[type] = push_trect_buffer(coin_tverts[type], MAX_SPRITE_TVERTS,
                                         left, bottom, right, top,
                                         u0, v0 + 0.242f, u0 + 0.242f, v0, tn);
    }
    }

    for (type = 0; type < 3; type++) {
        int n = counts[type];
        if (n <= 0) continue;
        sceGuEnable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexMode(coin_tex[type].psm, 0, 0, coin_tex[type].swizzled ? GU_TRUE : GU_FALSE);
        sceGuTexImage(0, coin_tex[type].w, coin_tex[type].h,
                      coin_tex[type].bufw, coin_tex[type].data);
        sceKernelDcacheWritebackRange(coin_tverts[type], (unsigned int)n * sizeof(TVertex));
        sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                        n, 0, coin_tverts[type]);
    }
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static int build_objects(int n)
{
    int fi;
    /* Only exit/bridge/trampoline objects can reach the fallback path;
       obj_fallback_ids is filtered once in classify_level_objects so this
       no longer streams the 228-byte object array every frame. */
    for (fi = 0; fi < obj_fallback_count; fi++) {
        int i = obj_fallback_ids[fi];
        SCLevelObject *o = &level.objects[i];
        float x0, y0, x1, y1, ax0, ay0, ax1, ay1;
        float sx0, sy0, sx1, sy1;
        unsigned int c;
        int trampoline = obj_tramp_type[i] >= 0;
        int bridge = (obj_flags[i] & OBJC_BRIDGE) != 0;

        if (!trampoline && !bridge && !(obj_flags[i] & OBJC_EXIT)) continue;
        if ((game.collected && i < game.object_count && game.collected[i]) ||
            (obj_flags[i] & (OBJC_START | OBJC_ENEMY)) ||
            ((obj_flags[i] & OBJC_DEDICATED) && !strncmp(o->name, "cloud", 5)) ||
            obj_coin_type[i] >= 0 || obj_platform_type[i] >= 0 ||
            (trampoline && trampoline_tex_ok[obj_tramp_type[i]]) ||
            (bridge && bridge_tex_ok[0] && bridge_tex_ok[1]) ||
            (level_sprites_ok && obj_atlas_idx[i] >= 0))
            continue;
        x0 = o->rect[0]; y0 = o->rect[1]; x1 = o->rect[2]; y1 = o->rect[3];
        ax0 = x0 < x1 ? x0 : x1; ay0 = y0 < y1 ? y0 : y1;
        ax1 = x0 > x1 ? x0 : x1; ay1 = y0 > y1 ? y0 : y1;
        if (obj_flags[i] & OBJC_EXIT) c = 0xFF40FF40;
        else if (trampoline) c = 0xFFFF60D0;
        else if (bridge) c = 0xFFB08040;
        else continue; /* hide invisible collision/editor boxes (triangle, deadzone, checkpoint) */

        world_to_screen(ax0, ay0, &sx0, &sy0);
        world_to_screen(ax1, ay1, &sx1, &sy1);
        if (sx1 < -20 || sx0 > SCR_WIDTH + 20 || sy1 < -20 || sy0 > SCR_HEIGHT + 20)
            continue;
        if (trampoline) {
            float pad_h = (ay1 - ay0) * 0.14f;
            if (pad_h < 0.2f) pad_h = 0.2f;
            if (pad_h > 0.6f) pad_h = 0.6f;
            n = push_rect(ax0, ay1 - pad_h, ax1, ay1, c, n);
            n = push_rect_outline(ax0, ay0, ax1, ay1, c, 0.08f, n);
        } else if (bridge) {
            n = push_rect(ax0, ay0, ax1, ay1, c, n);
            n = push_rect_outline(ax0, ay0, ax1, ay1, 0xFF604020, 0.08f, n);
        } else {
            /* triangle/deadzone/checkpoint branches were unreachable
               here (the color selection above already continues for
               everything except exit/trampoline/bridge), so they and
               their per-object strcmp classification are gone. */
            n = push_rect_outline(ax0, ay0, ax1, ay1, c, 0.15f, n);
        }
        if (n + 30 > MAX_VERTS) break;
    }
    return n;
}

static void set_object_sprite_vertex(int dst, int point, float u, float v,
                                     const float sx[4], const float sy[4])
{
    object_sprite_tverts[dst].u = u;
    object_sprite_tverts[dst].v = v;
    object_sprite_tverts[dst].x = sx[point];
    object_sprite_tverts[dst].y = sy[point];
    object_sprite_tverts[dst].z = 0.0f;
}

static void set_atlas_quad(int n, float u0, float u1, float v0, float v1,
                           const float sx[4], const float sy[4])
{
    set_object_sprite_vertex(n + 0, 0, u0, v1, sx, sy);
    set_object_sprite_vertex(n + 1, 1, u1, v1, sx, sy);
    set_object_sprite_vertex(n + 2, 2, u1, v0, sx, sy);
    set_object_sprite_vertex(n + 3, 0, u0, v1, sx, sy);
    set_object_sprite_vertex(n + 4, 2, u1, v0, sx, sy);
    set_object_sprite_vertex(n + 5, 3, u0, v0, sx, sy);
}

static SCSpriteItem pickup_sprite(int cell)
{
    SCSpriteItem item = { .page = PICKUP_PAGE,
        .x = (cell % SC_PICKUP_COLS) * SC_PICKUP_CELL,
        .y = (cell / SC_PICKUP_COLS) * SC_PICKUP_CELL,
        .w = SC_PICKUP_CELL, .h = SC_PICKUP_CELL };
    return item;
}

static const SCTex *sprite_page(int page)
{
    if (page == CHECKPOINT_PAGE) return &checkpoint_tex;
    return page == PICKUP_PAGE ? &pickup_tex : &level_sprites.textures[page];
}

static void draw_atlas_batch(int page, int count)
{
    const SCTex *texture = sprite_page(page);
    sceGuTexMode(texture->psm, 0, 0, texture->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, texture->w, texture->h, texture->bufw, texture->data);
    draw_world_batch(object_sprite_tverts, count);
}

static void begin_atlas_draw(void)
{
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
}

/* Rotating quads from the four 64px tiles packed by build_pickups.py. */
static int effect_quad(int n, int tile, float x, float y, float size, float angle)
{
    float cx, cy, sx[4], sy[4], r = size * cam_zoom * 0.5f;
    world_to_screen(x, y, &cx, &cy);
    if (cx < -1.5f*r || cx > SCR_WIDTH+1.5f*r ||
        cy < -1.5f*r || cy > SCR_HEIGHT+1.5f*r ||
        n+6 > MAX_OBJECT_SPRITE_TVERTS) return n;
    float a = cosf(angle)*r, b = sinf(angle)*r;
    for (int i = 0; i < 4; ++i) {
        float dx = (i == 1 || i == 2) ? 1 : -1, dy = i < 2 ? 1 : -1;
        sx[i] = cx + a*dx - b*dy;
        sy[i] = cy + b*dx + a*dy;
    }
    float u = (tile&1)*0.5f, v = (tile>>1)*0.5f;
    set_atlas_quad(n, u+0.004f, u+0.496f, v+0.004f, v+0.496f, sx, sy);
    return n+6;
}

static void draw_effects(int layer)
{
    if (!effects_tex.data) return;
    int n = 0;
    float time = pickup_ms * 0.001f;
    for (int k = 0; k < cloud_count; ++k) {
        int i = cloud_ids[k];
        const SCLevelObject *co = &level.objects[i];
        const float *rect;
        if (obj_layer[i] != layer) continue;
        rect = co->rect;
        float h = fmaxf(0.5f, fabsf(rect[1]-rect[3]));
        float w = fabsf(rect[0]-rect[2]), y = (rect[1]+rect[3])*0.5f;
        int spans = (int)fminf(128, fmaxf(1, roundf(w/h)));
        /* CCloudObj interleaves a smaller staggered row between large puffs. */
        for (int j = 0; j <= spans*2; ++j) {
            float x = fminf(rect[0],rect[2]) + w*j/(2*spans);
            unsigned seed = (i*37 + j*71) % 101;
            float offset = (j&1) ? ((j&2) ? h : -h)*0.45f : 0;
            float angle = seed*0.17f + time*((seed&1) ? 0.12f : -0.09f);
            n = effect_quad(n, (obj_xflags[i] & OBJX_CLOUD2) != 0, x, y+offset,
                            h*((j&1) ? 0.9f : 1.5f)+seed*0.005f, angle);
        }
    }
    if (layer == 0) {
        for (int i = 0; i < sc_game_enemy_count(&game); ++i) {
            const SCGameEnemy *e = sc_game_enemy(&game, i);
            if (!e->alive || strcmp(e->name,"mole")) continue;
            float rise = fminf(1, e->surface_time/SC_MOLE_RISE);
            float lift = 4*rise*(1-rise);
            for (int j = -5; j <= 5; ++j) {
                float side = j*0.2f;
                float y = e->spawn_y + 0.12f + fabsf(side)*0.17f;
                if (j%2) y += lift*(0.6f + fabsf(side));
                n = effect_quad(n, 3, e->x + side*(1.25f+lift), y,
                                j%2 ? 0.57f : 0.88f, j*1.7f + rise*j);
            }
        }
        for (int i = 0; i < SC_MAX_PROJECTILES; ++i) {
            const SCProjectile *p = &game.projectiles[i];
            if (p->active && p->kind == SC_PROJECTILE_STONE)
                n = effect_quad(n, 2, p->x, p->y, 1.4f, p->life*9);
        }
    }
    if (!n) return;
    begin_atlas_draw();
    sceGuTexMode(effects_tex.psm, 0, 0, effects_tex.swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, 128, 128, effects_tex.bufw, effects_tex.data);
    draw_world_batch(object_sprite_tverts, n);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

/* Xbox CLevelObj.DrawFire / DrawExit. Use Gouraud gradients on the GE. */
static void draw_fire_and_exit(int layer, int fire_pass)
{
    float time = game.swing_time;
    int budget = 1536;
    for (int k = 0; k < glow_count; ++k) {
        int gi = glow_ids[k];
        const SCLevelObject *o = &level.objects[gi];
        if (obj_layer[gi] != layer) continue;
        int fire = o->name[0] == 'f';
        if (fire != fire_pass) continue;
        int start = o->name[0] == 's';
        if (start && time >= 4) continue;
        if (!fire && !start && (!game.exit_open || game.portal_age <= 0)) continue;
        float l, r, top, bottom;
        world_to_screen(o->rect[0], o->rect[1], &l, &top);
        world_to_screen(o->rect[2], o->rect[3], &r, &bottom);
        if (r < 0 || l > SCR_WIDTH || bottom < 0 || top > SCR_HEIGHT+4*cam_zoom ||
            r <= l || bottom <= top) continue;
        int count = (int)fminf(64, ceilf((r-l)*2/cam_zoom));
        int size = fire ? count*9 : 12+2*12*6;
        if (size > budget) continue;
        budget -= size;
        CVertex *v = sceGuGetMemory(size*sizeof(*v));
        int n = 0;
        if (fire) {
            float y = (top+bottom)*0.5f;
            for (int j = 0; j < count; ++j) {
                float x = l+(j+0.5f)*(r-l)/count;
                float phase = j*2.39f+k+time*(7+j%5);
                float drift = cam_zoom*0.28f*sinf(phase);
                float h = cam_zoom*(1.55f+0.55f*sinf(phase*1.41f));
                for (int core = 0; core < 2; ++core) {
                    float w = cam_zoom*(core ? 0.32f : 0.62f);
                    unsigned c = core ? ABGR(255,230,80,220) : ABGR(255,62,4,190);
                    v[n++] = (CVertex){c,x-w,y,0};
                    v[n++] = (CVertex){c,x+w,y,0};
                    v[n++] = (CVertex){ABGR(255,70,0,0),x+drift,y-h*(core ? 0.66f : 1.4f),0};
                }
                float t = fmodf(time*1.45f+j*0.618f,1);
                float px = x+drift*t, py = y-cam_zoom*(0.5f+2.7f*t);
                unsigned c = ABGR(255,205,60,230*(1-t));
                v[n++] = (CVertex){c,px-1,py,0};
                v[n++] = (CVertex){c,px+1,py,0};
                v[n++] = (CVertex){c,px,py-3,0};
            }
        } else {
            top += cam_zoom;
            float fade = game.portal_age/3;
            fade *= fade;
            if (start) fade = 1-time*time*time/64;
            float mid = (l+r)*0.5f;
            for (int side = -1; side <= 1; side += 2) {
                float prev = mid;
                for (int j = 0; j <= 12; ++j) {
                    float y = top+(bottom-top)*j/12;
                    float x = mid+side*(r-l)*(0.23f+0.13f*sinf(j*31.7f+floorf(time*14)+side));
                    float y0 = j ? y-(bottom-top)/12 : top;
                    float y1 = j ? y : bottom;
                    unsigned c = j ? ABGR(165,240,255,215*fade) :
                                     ABGR(60,125,255,fade*(146+30*sinf(time*6)));
                    unsigned edge = j ? c : ABGR(98,36,255,0);
                    float a = j ? prev-0.8f : mid, b = j ? prev+0.8f : mid+side*(r-l)*0.5f;
                    float d = j ? x-0.8f : a, e = j ? x+0.8f : b;
                    v[n++] = (CVertex){c,a,y0,0};
                    v[n++] = (CVertex){edge,b,y0,0};
                    v[n++] = (CVertex){c,d,y1,0};
                    v[n++] = (CVertex){edge,b,y0,0};
                    v[n++] = (CVertex){edge,e,y1,0};
                    v[n++] = (CVertex){c,d,y1,0};
                    prev = x;
                }
            }
        }
        sceGuDisable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xffffff);
        sceGuShadeModel(GU_SMOOTH);
        sceKernelDcacheWritebackRange(v,n*sizeof(*v));
        sceGumDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF |
                        GU_TRANSFORM_3D, n, 0, v);
        sceGuShadeModel(GU_FLAT);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        sceGuDisable(GU_BLEND);
    }
}

/* One bounded batch per layer. Positions are in screen pixels. */
#define FX_VERTS 1152
typedef struct { CVertex *v; int n; } FXBatch;

static void fx_line(FXBatch *b, float x, float y, float dx, float dy,
                    float radius, unsigned color)
{
    if (b->n+6 > FX_VERTS) return;
    if (!b->v) b->v = sceGuGetMemory(FX_VERTS*sizeof(CVertex));
    float scale;
    if (dx == 0.0f) {
        if (dy == 0.0f) return;
        scale = radius / fabsf(dy);
    } else if (dy == 0.0f) {
        scale = radius / fabsf(dx);
    } else {
        scale = radius/sqrtf(dx*dx+dy*dy+0.0001f);
    }
    float a = -dy*scale, c = dx*scale;
    CVertex *v = b->v+b->n;
    v[0]=(CVertex){color,x+a,y+c,0};
    v[1]=(CVertex){color,x-a,y-c,0};
    v[2]=(CVertex){color,x+dx-a,y+dy-c,0};
    v[3]=v[0]; v[4]=v[2];
    v[5]=(CVertex){color,x+dx+a,y+dy+c,0};
    b->n += 6;
}

static void fx_star(FXBatch *b, float x, float y, float r, unsigned color)
{
    fx_line(b,x-r,y,2*r,0,0.65f,color);
    fx_line(b,x,y-r,0,2*r,0.65f,color);
}

/* ---- Garbage crush effect (CLevelObj.DrawGarbage, BUILD 126) ----
   A stomped bag/box/barrel sinks downward while rotating for one second,
   bursts dust and petals, pays +50 and leaves a flower growing up from
   the spot with the original 1 - |(1-n)^2 cos(4*pi*n^3)| wobble. */
static int push_rotated_sprite(TVertex *buf, int cap, int n, float wx, float wy,
                               float w, float h, float angle,
                               float ul, float vt, float ur, float vb)
{
    float sx, sy, c = cosf(angle), s = sinf(angle);
    float hw = w * cam_zoom * 0.5f, hh = h * cam_zoom * 0.5f;
    static const int order[6] = { 0, 1, 2, 0, 2, 3 };
    float ox[4], oy[4], px[4], py[4];
    int k;
    if (n + 6 > cap) return n;
    ox[0] = -hw; oy[0] =  hh;
    ox[1] =  hw; oy[1] =  hh;
    ox[2] =  hw; oy[2] = -hh;
    ox[3] = -hw; oy[3] = -hh;
    world_to_screen(wx, wy, &sx, &sy);
    for (k = 0; k < 4; ++k) {
        px[k] = sx + ox[k] * c - oy[k] * s;
        py[k] = sy + ox[k] * s + oy[k] * c;
    }
    for (k = 0; k < 6; ++k) {
        int q = order[k];
        buf[n + k].u = (q == 1 || q == 2) ? ur : ul;
        buf[n + k].v = (q == 2 || q == 3) ? vt : vb;
        buf[n + k].x = px[q];
        buf[n + k].y = py[q];
        buf[n + k].z = 0.0f;
    }
    return n + 6;
}

static int push_rotated_fx(TVertexC *buf, int n, float wx, float wy,
                           float size, float angle,
                           float ul, float vt, float ur, float vb,
                           unsigned int color)
{
    static const int order[6] = { 0, 1, 2, 0, 2, 3 };
    float sx, sy, c = cosf(angle), s = sinf(angle);
    float r = size * cam_zoom * 0.5f;
    float ox[4], oy[4], px[4], py[4];
    int k;
    if (n + 6 > SC_MAX_GARBAGE_FX * 6) return n;
    ox[0] = -r; oy[0] =  r;
    ox[1] =  r; oy[1] =  r;
    ox[2] =  r; oy[2] = -r;
    ox[3] = -r; oy[3] = -r;
    world_to_screen(wx, wy, &sx, &sy);
    for (k = 0; k < 4; ++k) {
        px[k] = sx + ox[k] * c - oy[k] * s;
        py[k] = sy + ox[k] * s + oy[k] * c;
    }
    for (k = 0; k < 6; ++k) {
        int q = order[k];
        TVertexC *v = &buf[n + k];
        v->u = (q == 1 || q == 2) ? ur : ul;
        v->v = (q == 2 || q == 3) ? vt : vb;
        v->color = color;
        v->x = px[q];
        v->y = py[q];
        v->z = 0.0f;
    }
    return n + 6;
}

static void draw_garbage_effects(int layer)
{
    int k, n = 0;
    int count;
    float half_w, half_h;
    if (!game.platforms) return;
    count = game.garbage_ids ? game.garbage_count : level.object_count;
    half_w = SCR_WIDTH * 0.5f / cam_zoom + 2.0f;
    half_h = SCR_HEIGHT * 0.5f / cam_zoom + 2.0f;

    /* 1. Blooming flowers (CLevelObj.DrawGarbage first quad). */
    if (garbage_tex.data) {
        for (k = 0; k < count; ++k) {
            int i = game.garbage_ids ? game.garbage_ids[k] : k;
            const SCLevelObject *obj;
            const SCGamePlatform *pl;
            int subtype, cell;
            float l, r, b, t, age, f1, f2, f3, dir, scale2;
            float grow, hgt, ul, ur, vt, vb, cx, cy;
            if (i < 0 || i >= level.object_count) continue;
            obj = &level.objects[i];
            subtype = sc_game_garbage_subtype(obj->name);
            if (subtype < 0 || obj_layer[i] != layer) continue;
            pl = &game.platforms[i];
            if (!pl->used || pl->obj_time <= 0.0f) continue;
            l = fminf(obj->rect[0], obj->rect[2]);
            r = fmaxf(obj->rect[0], obj->rect[2]);
            b = fminf(obj->rect[1], obj->rect[3]);
            t = fmaxf(obj->rect[1], obj->rect[3]);
            if (r < cam_x - half_w || l > cam_x + half_w ||
                t < cam_y - half_h || b > cam_y + half_h) continue;
            age = fminf(1.0f, pl->obj_time);
            f1 = sc_garbage_rand(i, 1);
            f2 = sc_garbage_rand(i, 2);
            f3 = sc_garbage_rand(i, 3);
            dir = (f1 < 0.5f ? -1.0f : 1.0f) * (1.0f + f2);
            scale2 = subtype == 0 ? 1.0f + 0.5f * f3 : 1.5f;
            grow = 1.0f - fabsf((1.0f - age) * (1.0f - age) *
                                cosf(12.5663706f * age * age * age));
            hgt = (t - b) * (scale2 / 1.5f) * grow;
            if (hgt <= 0.001f) continue;
            cell = subtype; /* 0 sunflower/barrel, 1 romashka/bag, 2 tomato/box */
            cx = (float)(cell & 1) * 128.0f;
            cy = (float)(cell >> 1) * 128.0f;
            ul = (cx + 0.5f) / 256.0f;
            ur = (cx + 127.5f) / 256.0f;
            vt = (cy + 0.5f) / 256.0f;
            vb = (cy + 127.5f) / 256.0f;
            if (dir < 0.0f) { float tmp = ul; ul = ur; ur = tmp; }
            n = push_trect_buffer(object_sprite_tverts, MAX_OBJECT_SPRITE_TVERTS,
                                  l, b, r, b + hgt, ul, vb, ur, vt, n);
        }
        if (n > 0) {
            begin_atlas_draw();
            sceGuTexMode(garbage_tex.psm, 0, 0,
                         garbage_tex.swizzled ? GU_TRUE : GU_FALSE);
            sceGuTexImage(0, garbage_tex.w, garbage_tex.h,
                          garbage_tex.bufw, garbage_tex.data);
            draw_world_batch(object_sprite_tverts, n);
            sceGuDisable(GU_BLEND);
            sceGuDisable(GU_TEXTURE_2D);
        }
    }

    /* 2. The stomped trash itself sinks and spins for 1 s. */
    if (level_sprites_ok) {
        int page = -1, m = 0;
        for (k = 0; k < count; ++k) {
            int i = game.garbage_ids ? game.garbage_ids[k] : k;
            const SCLevelObject *obj;
            const SCGamePlatform *pl;
            const SCTex *tex;
            const SCSpriteItem *sprite;
            int subtype, pg;
            float l, r, b, t, age, f1, f2, f3, dir, scale2, cx, cy, bound;
            if (i < 0 || i >= level.object_count) continue;
            obj = &level.objects[i];
            subtype = sc_game_garbage_subtype(obj->name);
            if (subtype < 0 || obj_layer[i] != layer || obj_atlas_idx[i] < 0)
                continue;
            pl = &game.platforms[i];
            if (!pl->used || pl->obj_time <= 0.0f || pl->obj_time >= 1.0f)
                continue;
            age = pl->obj_time;
            l = fminf(obj->rect[0], obj->rect[2]);
            r = fmaxf(obj->rect[0], obj->rect[2]);
            b = fminf(obj->rect[1], obj->rect[3]);
            t = fmaxf(obj->rect[1], obj->rect[3]);
            f1 = sc_garbage_rand(i, 1);
            f2 = sc_garbage_rand(i, 2);
            f3 = sc_garbage_rand(i, 3);
            dir = (f1 < 0.5f ? -1.0f : 1.0f) * (1.0f + f2);
            scale2 = subtype == 0 ? 1.0f + 0.5f * f3 : 1.5f;
            cx = (l + r) * 0.5f;
            cy = (b + t) * 0.5f - 17.0f * scale2 * age * age;
            bound = (r - l) + (t - b) + 2.0f;
            if (cx < cam_x - half_w - bound || cx > cam_x + half_w + bound ||
                cy < cam_y - half_h - bound || cy > cam_y + half_h + bound)
                continue;
            sprite = &level_sprites.items[obj_atlas_idx[i]];
            pg = sprite->page;
            if (pg < 0 || pg >= level_sprites.page_count) continue;
            if (page < 0) {
                begin_atlas_draw();
                page = pg;
                m = 0;
            } else if (pg != page || m + 6 > MAX_OBJECT_SPRITE_TVERTS) {
                if (m > 0) draw_atlas_batch(page, m);
                page = pg;
                m = 0;
            }
            tex = &level_sprites.textures[pg];
            m = push_rotated_sprite(object_sprite_tverts, MAX_OBJECT_SPRITE_TVERTS,
                                    m, cx, cy, r - l, t - b,
                                    age * 220.0f * dir * 0.01745329252f,
                                    (sprite->x + 0.5f) / tex->w,
                                    (sprite->y + 0.5f) / tex->h,
                                    (sprite->x + sprite->w - 0.5f) / tex->w,
                                    (sprite->y + sprite->h - 0.5f) / tex->h);
        }
        if (page >= 0) {
            if (m > 0) draw_atlas_batch(page, m);
            sceGuDisable(GU_BLEND);
            sceGuDisable(GU_TEXTURE_2D);
        }
    }
}

static void draw_fx_batch(TVertexC *buf, int n, const SCTex *tex)
{
    if (n <= 0 || !tex || !tex->data) return;
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(tex->psm, 0, 0, tex->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, tex->w, tex->h, tex->bufw, tex->data);
    sceKernelDcacheWritebackRange(buf, (unsigned int)n * sizeof(*buf));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_COLOR_8888 |
                    GU_VERTEX_32BITF | GU_TRANSFORM_3D, n, 0, buf);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void draw_garbage_particles(void)
{
    int i, ng = 0, nc = 0;
    if (!garbage_tex.data && !effects_tex.data) return;
    for (i = 0; i < SC_MAX_GARBAGE_FX; ++i) {
        const SCGarbageFx *p = &game.garbage_fx[i];
        float t, size, alpha, ul, ur, vt, vb;
        unsigned int rgb, color;
        int cell;
        float x0, y0;
        if (!p->active || p->life <= 0.0f) continue;
        t = p->age / p->life;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.001f) continue;
        size = p->size0 * (1.0f - t) + p->size1 * t;
        alpha = p->alpha0 * (1.0f - t) + p->alpha1 * t;
        if (size <= 0.01f || alpha <= 0.003f) continue;
        rgb = p->rgb;
        color = ABGR((int)((rgb >> 16) & 255u), (int)((rgb >> 8) & 255u),
                     (int)(rgb & 255u), (int)(alpha * 255.0f + 0.5f));
        if (p->sheet == 1) {
            if (!effects_tex.data) continue;
            cell = p->frame & 1;
            x0 = (float)(cell & 1) * 64.0f;
            y0 = 0.0f;
            ul = (x0 + 0.5f) / (float)effects_tex.w;
            ur = (x0 + 63.5f) / (float)effects_tex.w;
            vt = (y0 + 0.5f) / (float)effects_tex.h;
            vb = (y0 + 63.5f) / (float)effects_tex.h;
            nc = push_rotated_fx(cloud_fx_tverts, nc, p->x, p->y,
                                 size, p->rot, ul, vt, ur, vb, color);
        } else {
            if (!garbage_tex.data) continue;
            cell = p->frame & 3;
            x0 = 128.0f + (float)(cell & 1) * 64.0f;
            y0 = 128.0f + (float)(cell >> 1) * 64.0f;
            ul = (x0 + 0.5f) / (float)garbage_tex.w;
            ur = (x0 + 63.5f) / (float)garbage_tex.w;
            vt = (y0 + 0.5f) / (float)garbage_tex.h;
            vb = (y0 + 63.5f) / (float)garbage_tex.h;
            ng = push_rotated_fx(garbage_fx_tverts, ng, p->x, p->y,
                                 size, p->rot, ul, vt, ur, vb, color);
        }
    }
    draw_fx_batch(garbage_fx_tverts, ng, &garbage_tex);
    draw_fx_batch(cloud_fx_tverts, nc, &effects_tex);
}

static void draw_scene_particles(int layer)
{
    FXBatch b = {0};
    float time = game.swing_time, z = cam_zoom;
    for (int k=0; k<ambient_count && b.n<FX_VERTS; ++k) {
        int i = ambient_ids[k];
        const SCLevelObject *o;
        unsigned char xf;
        if (obj_layer[i] != layer) continue;
        o = &level.objects[i];
        xf = obj_xflags[i];
        float l,t,r,d;
        world_to_screen(o->rect[0],o->rect[1],&l,&t);
        world_to_screen(o->rect[2],o->rect[3],&r,&d);
        if (r<0 || l>SCR_WIDTH || d<0 || t>SCR_HEIGHT+4*z) continue;
        if (xf & OBJX_RAKE) {
            /* Project the Xbox DrawRake swing into the gameplay plane. */
            float age = game.platforms ? game.platforms[i].obj_time : 0;
            float f = age <= 0 ? 0 : age < 0.22f ? sinf(10*age)/0.809f :
                      age < 0.65f ? 1 : 1-powf(fminf(1,(age-0.65f)/0.55f),2);
            float sign = o->inverted ? -1 : 1;
            float x = sign>0 ? l+0.5f*z : r-0.5f*z, y = d-0.55f*z;
            float dx = sign*(r-l-z)*(1-f), dy = -z*(0.2f+3*f);
            fx_line(&b,x,y,dx,dy,0.16f*z,0xff254977);
            fx_line(&b,x,y-1,dx,dy,0.07f*z,0xff7ac9f5);
            fx_line(&b,x-0.52f*z,y,z,0,0.12f*z,0xff484048);
            for (int j=-2;j<=2;j++)
                fx_line(&b,x+j*z*0.23f,y,0,-0.5f*z,0.065f*z,0xffc7cfde);
            continue;
        }
        int pit = (xf & OBJX_CHASM) != 0;
        int falls = (xf & OBJX_WATERFALL) != 0;
        if (falls && d>SCR_HEIGHT+z) continue;
        int count = falls ? 4 : 14;
        for (int j=0;j<count;j++) {
            float seed = i*0.123f+j*0.618034f;
            float u = seed-floorf(seed);
            float phase = time*(pit ? 0.48f : falls ? 1.8f : 0.65f)+seed*1.7f;
            float p = phase-floorf(phase);
            float x = l+(r-l)*u, pulse = 4*p*(1-p);
            if (pit) {
                float y = d-(d-t)*p;
                fx_line(&b,x+z*sinf(6*p+j),y,0,-0.28f*z,1,ABGR(213,174,255,190*pulse));
            } else if (falls) {
                fx_line(&b,x+(u-0.5f)*z*p,d-z*pulse,1,2,1,ABGR(210,249,255,200*(1-p)));
            } else {
                float y = t+z*(0.15f+(j%3)*0.18f+0.1f*sinf(time*4+j));
                fx_line(&b,x,y,z*pulse,0,0.75f,ABGR(189,246,255,180*pulse));
            }
        }
    }
    if (layer==0) {
        for (int i=0;i<SC_BURSTS;i++) {
            const SCBurst *s = &game.bursts[i];
            float p = (time-s->start)/0.55f;
            if (!s->color || p<0 || p>=1) continue;
            float x,y;
            world_to_screen(s->x,s->y,&x,&y);
            for (int j=0;j<6;j++) {
                float a = j*1.0472f+i;
                float r = z*(0.35f+p*(1.4f+0.4f*(j%2)));
                fx_star(&b,x+r*cosf(a),y+r*sinf(a)-z*p*(2-p),3.7f*(1-p),
                        s->color | ABGR(0,0,0,255*(1-p)));
            }
        }
        if (game.spark_time > 0.0f) {
            /* CMainHero.Draw sparkstime ring after a lightning hit. */
            float frac = 1.0f - game.spark_time / 2.0f;
            float ang0;
            int alpha;
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            ang0 = frac * 12.0f * 3.14159265f;
            alpha = (int)(255.0f * frac);
            for (int j = 0; j < 12; ++j) {
                float a = ang0 + (float)j;
                float r = (0.6f + 0.03f * (float)j) * z;
                float x, y;
                world_to_screen(game.x + sinf(a) * (0.6f + 0.03f * (float)j),
                                game.y + 3.8f + 0.1f * (float)j +
                                cosf(a) * (0.6f + 0.03f * (float)j), &x, &y);
                fx_star(&b, x, y, 2.2f + r * 0.05f,
                        ABGR(255, 240, 160, alpha));
            }
        }
        if (game.shield_timer>0 || game.megajump_timer>0 || game.hypershoes_timer>0) {
            float x,y;
            world_to_screen(game.x,game.y+SC_PLAYER_HEIGHT/2,&x,&y);
            for (int j=0;j<10;j++) {
                float a = time*2.7f+j*0.628319f;
                unsigned color = game.shield_timer>0 ? 0xd0fff385 :
                                 game.megajump_timer>0 ? 0xd080ff99 : 0xd052caff;
                fx_star(&b,x+2*z*cosf(a),y+2.55f*z*sinf(a),2.3f+sinf(a*3),color);
            }
        }
    }
    if (b.n) {
        sceGuDisable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD,GU_SRC_ALPHA,GU_ONE_MINUS_SRC_ALPHA,0,0);
        sceKernelDcacheWritebackRange(b.v,b.n*sizeof(CVertex));
        sceGumDrawArray(GU_TRIANGLES,GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D,b.n,0,b.v);
        sceGuDisable(GU_BLEND);
    }
    if (layer == 0) draw_garbage_particles();
}

/* CoolDraw.AddLightning/DrawLightning + CCloudObj.Draw: a wide cyan
   glow pass and a thin warm core from the cloud (top_x, top) to the
   linked target (x, bottom), drawn over the whole world, plus the
   yellow impact spark at light2. */
static void draw_lightning(void)
{
    for (int i = 0; i < game.bolt_count; ++i) {
        const SCLightning *bolt = &game.bolts[i];
        float sx0, sy0, sx1, sy1, dx, dy, len, nx, ny, fade;
        int segs, points, j;
        float px[101], py[101];
        unsigned int seed;
        if (bolt->time < 0.8f) continue;
        fade = sinf((bolt->time - 0.8f) / 0.5f * 3.14159265f);
        if (fade < 0.0f) fade = 0.0f;
        if (fade > 1.0f) fade = 1.0f;
        if (fade <= 0.001f) continue;
        world_to_screen(bolt->top_x, bolt->top, &sx0, &sy0);
        world_to_screen(bolt->x, bolt->bottom, &sx1, &sy1);
        dx = sx1 - sx0;
        dy = sy1 - sy0;
        len = sqrtf(dx * dx + dy * dy);
        if (len < 0.5f) continue;
        {
            float margin = 2.5f * cam_zoom + 8.0f;
            if ((sx0 + margin < 0 && sx1 + margin < 0) ||
                (sx0 - margin > SCR_WIDTH && sx1 - margin > SCR_WIDTH) ||
                (sy0 + margin < 0 && sy1 + margin < 0) ||
                (sy0 - margin > SCR_HEIGHT && sy1 - margin > SCR_HEIGHT))
                continue;
        }
        segs = (int)(len / fmaxf(1.0f, 1.5f * cam_zoom));
        if (segs < 1) segs = 1;
        if (segs > 100) segs = 100;
        points = segs + 1;
        px[0] = sx0; py[0] = sy0;
        px[segs] = sx1; py[segs] = sy1;
        nx = -dy / len;
        ny = dx / len;
        seed = (unsigned int)(bolt->time * 997.0f) + 71u * (unsigned int)i + 19u;
        for (j = 1; j < segs; ++j) {
            float u = (float)j / (float)segs;
            float dev;
            seed = seed * 1664525u + 1013904223u;
            dev = ((float)(seed & 0xffffu) / 32767.5f - 1.0f) * cam_zoom;
            px[j] = sx0 + dx * u + nx * dev;
            py[j] = sy0 + dy * u + ny * dev;
        }
        sceGuDisable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        for (int pass = 0; pass < 2; ++pass) {
            int outer = pass == 0;
            float half = (outer ? 1.8f : 0.1f) * cam_zoom;
            unsigned int color = outer
                ? ABGR(0, 255, 255, (int)(fade * 55.0f + 0.5f))
                : ABGR(255, 155, 155, (int)(fade * 155.0f + 0.5f));
            CVertex *v = sceGuGetMemory((unsigned int)(points * 2) * sizeof(*v));
            if (!v) continue;
            for (j = 0; j < points; ++j) {
                float tx, ty, tl, ox, oy;
                if (j == 0) { tx = px[1] - px[0]; ty = py[1] - py[0]; }
                else if (j == segs) { tx = px[segs] - px[segs-1]; ty = py[segs] - py[segs-1]; }
                else { tx = px[j+1] - px[j-1]; ty = py[j+1] - py[j-1]; }
                tl = sqrtf(tx * tx + ty * ty);
                if (tl < 0.0001f) { tx = 0.0f; ty = 1.0f; tl = 1.0f; }
                ox = -ty / tl * half;
                oy = tx / tl * half;
                v[2*j] = (CVertex){color, px[j] - ox, py[j] - oy, 0.0f};
                v[2*j+1] = (CVertex){color, px[j] + ox, py[j] + oy, 0.0f};
            }
            sceKernelDcacheWritebackRange(v, (unsigned int)(points * 2) * sizeof(*v));
            sceGumDrawArray(GU_TRIANGLE_STRIP,
                            GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                            points * 2, 0, v);
        }
        if (garbage_tex.data) {
            /* Particles.AddParticle(light2, 0, 3.5, yellow, blend 4, 15). */
            float cx, cy, r = 3.5f * cam_zoom * 0.5f;
            TVertexC *v;
            world_to_screen(bolt->x, bolt->bottom, &cx, &cy);
            v = sceGuGetMemory(6 * sizeof(*v));
            if (v) {
                float u0 = (128.0f + 0.5f) / (float)garbage_tex.w;
                float u1 = (128.0f + 63.5f) / (float)garbage_tex.w;
                float v0 = 0.5f / (float)garbage_tex.h;
                float v1 = 63.5f / (float)garbage_tex.h;
                unsigned int color = ABGR(255, 255, 0, (int)(fade * 75.0f + 0.5f));
                v[0] = (TVertexC){u0, v1, color, cx - r, cy - r, 0.0f};
                v[1] = (TVertexC){u1, v1, color, cx + r, cy - r, 0.0f};
                v[2] = (TVertexC){u1, v0, color, cx + r, cy + r, 0.0f};
                v[3] = (TVertexC){u0, v1, color, cx - r, cy - r, 0.0f};
                v[4] = (TVertexC){u1, v0, color, cx + r, cy + r, 0.0f};
                v[5] = (TVertexC){u0, v0, color, cx - r, cy + r, 0.0f};
                sceGuEnable(GU_TEXTURE_2D);
                sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
                sceGuTexFilter(GU_LINEAR, GU_LINEAR);
                sceGuTexMode(garbage_tex.psm, 0, 0,
                             garbage_tex.swizzled ? GU_TRUE : GU_FALSE);
                sceGuTexImage(0, garbage_tex.w, garbage_tex.h,
                              garbage_tex.bufw, garbage_tex.data);
                sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
                sceGumDrawArray(GU_TRIANGLES,
                                GU_TEXTURE_32BITF | GU_COLOR_8888 |
                                GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                                6, 0, v);
                sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
                sceGuDisable(GU_TEXTURE_2D);
            }
        }
        sceGuDisable(GU_BLEND);
    }
}

/* Batch adjacent streams without moving them across foreground objects. */
static void draw_waterfalls(const short *indices, int count)
{
    float hw = SCR_WIDTH * 0.5f / cam_zoom, hh = SCR_HEIGHT * 0.5f / cam_zoom;
    int alpha[] = {160, 200, 255, 185 - (int)(50 * sinf(bg_seconds * 3))};
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    for (int pass = 0; pass < 4; ++pass) {
        const SCTex *tex = &water_tex[pass < 2 ? pass : 2];
        int n = 0;
        for (int j = 0; j < count; ++j) {
            SCWaterQuad q;
            if (!sc_water_quad(&q, level.objects[indices[j]].rect, pass, bg_seconds,
                               cam_x - hw, cam_y - hh, cam_x + hw, cam_y + hh)) continue;
            n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                                  q.x0, q.y0, q.x1, q.y1, q.u0, q.v0, q.u1, q.v1, n);
        }
        if (!n) continue;
        sceGuTexWrap(GU_CLAMP, pass < 2 ? GU_REPEAT : GU_CLAMP);
        sceGuColor(ABGR(255,255,255,alpha[pass]));
        sceGuTexMode(tex->psm, 0, 0, tex->swizzled ? GU_TRUE : GU_FALSE);
        sceGuTexImage(0, tex->w, tex->h, tex->bufw, tex->data);
        draw_world_batch(strip_vertices, n);
    }
    sceGuColor(0xffffffffu);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
}

static void draw_level_sprite_layer(int draw_layer)
{
    short falls[64];
    int fall_count = 0;
    int i, k, n = 0, page = -1;
    int tramp_k, tramp_end;
    if (draw_layer < 0 || draw_layer >= SC_LEVEL_LAYERS) return;
    tramp_k = obj_tramp_off[0];
    tramp_end = obj_tramp_off[4];
    if (!level_sprites_ok) {
        for (; tramp_k < tramp_end; tramp_k++) {
            int ti = obj_list[tramp_k];
            if (obj_layer[ti] == draw_layer)
                draw_trampoline_object(ti);
        }
        return;
    }
    begin_atlas_draw();
    /* Classified sprite candidates for this layer only, in object
       order (same draw order/page batching as the old full scans). */
    const float half_view = (SCR_WIDTH * 0.5f) / cam_zoom;
    const float half_view_h = (SCR_HEIGHT * 0.5f) / cam_zoom;
    for (k = obj_sprite_off[draw_layer]; k < obj_sprite_off[draw_layer + 1]; k++) {
        float radius = sprite_span[k].radius;
        if (radius >= 0 &&
            (fabsf(sprite_span[k].x - cam_x) > half_view + radius ||
             fabsf(sprite_span[k].y - cam_y) > half_view_h + radius)) continue;
        i = obj_list[k];
        /* Trampolines share the plane's object order with the sprite
           layer (CGameLevel.SortDrawPlanes); flush them at their index. */
        while (tramp_k < tramp_end && obj_list[tramp_k] < i) {
            int ti = obj_list[tramp_k++];
            if (obj_layer[ti] != draw_layer) continue;
            if (n) { draw_atlas_batch(page, n); n = 0; }
            if (fall_count) { draw_waterfalls(falls, fall_count); fall_count = 0; }
            draw_trampoline_object(ti);
            begin_atlas_draw();
        }
        const SCLevelObject *obj = &level.objects[i];
        const SCSpriteItem *sprite;
        float left, right, bottom, top, center_x, center_y, angle, cosine, sine;
        float rect[4], wx[4], wy[4], sx[4], sy[4];
        const SCTex *texture;
        float u0, u1, v0, v1;
        int p, tile, fence, tiles = 1;
        if (game.collected && i < game.object_count && game.collected[i]) continue;
        SCSpriteItem animated;
        sprite = &level_sprites.items[obj_atlas_idx[i]];
        /* Atlas sprites are never dynamic platforms (those are
           dedicated), so their platform offset is always zero. */
        rect[0] = obj->rect[0]; rect[1] = obj->rect[1];
        rect[2] = obj->rect[2]; rect[3] = obj->rect[3];
        left = fminf(rect[0], rect[2]);
        right = fmaxf(rect[0], rect[2]);
        bottom = fminf(rect[1], rect[3]);
        top = fmaxf(rect[1], rect[3]);
        center_x = (left + right) * 0.5f;
        center_y = (bottom + top) * 0.5f;
        float visible = 1;
        angle = obj->rotation * 0.01745329252f;
        if (pickup_index[i] == SPRITE_LIANA) {
            SCLiana v = sc_liana_pose(obj, game.swing_time);
            angle = v.angle;
            center_x = v.x + sinf(angle)*v.length*0.5f;
            center_y = v.y - cosf(angle)*v.length*0.5f;
            left = center_x-0.5f;
            right = center_x+0.5f;
            top = center_y+v.length*0.5f;
            bottom = center_y-v.length*0.5f;
        } else if (pickup_index[i] == SPRITE_BLADE && game.platforms) {
            visible = sc_blade_extension(&game.platforms[i]);
            if (visible <= 0) continue;
            bottom = top - (top-bottom)*visible;
            center_y = (top+bottom)*0.5f;
        }
        /* Cheap center cull BEFORE trig/rotation: rotated corners stay
           within (w+h)/2 of the center, so a center farther than the
           view half-extent plus that bound (+ slack) cannot be visible.
           build73: this loop ran cosf/sinf + 4 rotations for every
           atlas sprite on the layer (~800/level), on screen or not. */
        {
            float bound = (right - left + top - bottom) * 0.5f + 1.0f;
            float vhw = (SCR_WIDTH * 0.5f) / cam_zoom;
            float vhh = (SCR_HEIGHT * 0.5f) / cam_zoom;
            if (center_x < cam_x - vhw - bound || center_x > cam_x + vhw + bound ||
                center_y < cam_y - vhh - bound || center_y > cam_y + vhh + bound)
                continue;
        }
        if (water_ready && pickup_index[i] == SPRITE_WATERFALL) {
            if (n) { draw_atlas_batch(page, n); n = 0; }
            falls[fall_count++] = (short)i;
            if (fall_count == 64) {
                draw_waterfalls(falls, fall_count);
                fall_count = 0;
            }
            continue;
        }
        float opacity = 1.0f;
        float sway = 0;
        if (obj_xflags[i] & OBJX_LIGHT)
            opacity = 0.74f + 0.25f*sinf(game.swing_time*0.942478f+i);
        if (obj_xflags[i] & OBJX_WATER3) {
            opacity = 0.42f;
            top += 0.10f*sinf(game.swing_time*3+i);
        }
        if (pickup_index[i] == SPRITE_TABLET) {
            float dy = 0.15f * sinf(pickup_ms * 0.004f);
            top += dy;
            bottom += dy;
        }
        if (checkpoint_tex.data && game.platforms &&
            (pickup_index[i] == SPRITE_CHECKPOINT || pickup_index[i] == SPRITE_CHECKPOINT_EVIL)) {
            /* Xbox CLevelObj.DrawCheckpoint: fixed root, swaying cap,
               two-second wake-up bounce and occasional blinks. */
            const SCGamePlatform *state = &game.platforms[i];
            float age = state->obj_time;
            float t = fminf(1, age * 0.5f);
            int face = 0;
            left += 0.6f;
            right -= 0.6f;
            top -= 2.4f;
            sway = 0.25f * sinf(pickup_ms * 0.002f + i);
            if (!state->used) top -= 1;
            else {
                top += (1 - t) * sinf(34.55752f * t);
                float phase = fmodf(age, 4.0f);
                face = age < 2 || phase > 3.5f ? 2 : phase < 0.1f ? 0 : 1;
            }
            int cell = face + (pickup_index[i] == SPRITE_CHECKPOINT_EVIL ? 3 : 0);
            animated = (SCSpriteItem){ .page = CHECKPOINT_PAGE, .x = 1 + cell*42,
                                       .y = 1, .w = 40, .h = 80 };
            sprite = &animated;
        }
        if (obj_flags[i] & OBJC_FOLIAGE)
            opacity = sc_foliage_opacity(center_x - game.x,
                                         center_y - game.y - SC_PLAYER_HEIGHT * 0.5f,
                                         (right - left) * 0.5f, (top - bottom) * 0.5f);
        if (obj_flags[i] & OBJC_HAND) {
            opacity = sc_hint_visibility(center_x - game.x, center_y - game.y);
            if (opacity <= 0) continue;
            float phase = (sceKernelGetSystemTimeLow() % 500000u) * 0.00001256637f;
            float shift = (0.5f + 0.5f * sinf(phase)) * opacity;
            float dx = shift, dy = 0;
            if (obj->name[4] == '3') {
                dx *= 0.34202014f;
                dy = shift * (obj->inverted ? -0.93969262f : 0.93969262f);
            }
            left += dx; right += dx;
            bottom += dy; top += dy;
        }
        wx[0] = left;  wy[0] = bottom;
        wx[1] = right; wy[1] = bottom;
        wx[2] = right + sway; wy[2] = top;
        wx[3] = left + sway;  wy[3] = top;
        if (angle != 0.0f) {
            cosine = cosf(angle);
            sine = sinf(angle);
            for (p = 0; p < 4; p++) {
                float dx = wx[p] - center_x, dy = wy[p] - center_y;
                float rx = center_x + dx * cosine - dy * sine;
                float ry = center_y + dx * sine + dy * cosine;
                world_to_screen(rx, ry, &sx[p], &sy[p]);
            }
        } else {
            for (p = 0; p < 4; p++)
                world_to_screen(wx[p], wy[p], &sx[p], &sy[p]);
        }
        if (fmaxf(fmaxf(sx[0], sx[1]), fmaxf(sx[2], sx[3])) < -8.0f ||
            fminf(fminf(sx[0], sx[1]), fminf(sx[2], sx[3])) > SCR_WIDTH + 8.0f ||
            fmaxf(fmaxf(sy[0], sy[1]), fmaxf(sy[2], sy[3])) < -8.0f ||
            fminf(fminf(sy[0], sy[1]), fminf(sy[2], sy[3])) > SCR_HEIGHT + 8.0f)
            continue;
        if (fall_count) {
            draw_waterfalls(falls, fall_count);
            fall_count = 0;
        }
        if (pickup_index[i] >= 0 && pickup_tex.data) {
            animated = pickup_sprite(sc_pickup_cell(pickup_index[i], pickup_ms, i));
            sprite = &animated;
        }
        texture = sprite_page(sprite->page);
        v0 = (sprite->y + 0.5f) / texture->h;
        v1 = (sprite->y + sprite->h - 0.5f) / texture->h;
        /* Clip the upper part inside the ceiling, keeping the tip intact. */
        v0 = v1 - (v1-v0)*visible;
        fence = (obj_flags[i] & OBJC_FENCE) != 0;
        if (fence)
            tiles = (int)fminf(256.0f, fmaxf(1.0f, roundf((right - left) * 0.25f)));
        /* A translucent sprite needs its own GE state, isolated from neighbouring sprites. */
        if (opacity < 1 && n) {
            draw_atlas_batch(page, n);
            n = 0;
        }
        for (tile = 0; tile < tiles; tile++) {
            float left_u = sprite->x, right_u = sprite->x + sprite->w;
            float x[4], y[4];
            const float *qx = sx, *qy = sy;
            if (page != sprite->page || n + 6 > MAX_OBJECT_SPRITE_TVERTS) {
                if (n > 0) draw_atlas_batch(page, n);
                page = sprite->page;
                n = 0;
            }
            if (fence) {
                /* The four atlas sections are an end cap, two spans and the other cap. */
                int section = sc_span_section(tile, tiles);
                float width = sprite->w * 0.25f;
                if (obj->inverted && tiles > 1) section = 3 - section;
                left_u += section * width;
                right_u = left_u + width;
            }
            if (tiles > 1) {
                float a = (float)tile / tiles, b = (float)(tile + 1) / tiles;
                x[0] = sx[0] + (sx[1] - sx[0]) * a;
                x[1] = sx[0] + (sx[1] - sx[0]) * b;
                x[2] = sx[3] + (sx[2] - sx[3]) * b;
                x[3] = sx[3] + (sx[2] - sx[3]) * a;
                y[0] = sy[0] + (sy[1] - sy[0]) * a;
                y[1] = sy[0] + (sy[1] - sy[0]) * b;
                y[2] = sy[3] + (sy[2] - sy[3]) * b;
                y[3] = sy[3] + (sy[2] - sy[3]) * a;
                qx = x;
                qy = y;
            }
            u0 = (left_u + 0.5f) / texture->w;
            u1 = (right_u - 0.5f) / texture->w;
            if (obj->inverted) { float temp = u0; u0 = u1; u1 = temp; }
            set_atlas_quad(n, u0, u1, v0, v1, qx, qy);
            n += 6;
        }
        if (pickup_index[i] == SPRITE_FRUIT_TREE && pickup_tex.data && game.platforms) {
            SCSpriteItem f = pickup_sprite(SC_PICKUP_COUNT*16 + sc_tree_fruit_index(obj->name));
            if (n) draw_atlas_batch(page, n);
            page = PICKUP_PAGE;
            n = 0;
            for (int j = game.platforms[i].fruit_dropped; j < SC_TREE_FRUITS; ++j) {
                float x, y;
                sc_tree_fruit_position(obj, j, &x, &y);
                n = push_trect_buffer(object_sprite_tverts, MAX_OBJECT_SPRITE_TVERTS,
                    x-0.6f, y, x+0.6f, y+1.2f,
                    (f.x+0.5f)/pickup_tex.w, (f.y+f.h-0.5f)/pickup_tex.h,
                    (f.x+f.w-0.5f)/pickup_tex.w, (f.y+0.5f)/pickup_tex.h, n);
            }
        }
        if (opacity < 1) {
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
            sceGuColor(ABGR(255, 255, 255, (unsigned int)(opacity * 255)));
            draw_atlas_batch(page, n);
            n = 0;
            sceGuColor(0xffffffffu);
            sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
        }
    }
    while (tramp_k < tramp_end) {
        int ti = obj_list[tramp_k++];
        if (obj_layer[ti] != draw_layer) continue;
        if (n) { draw_atlas_batch(page, n); n = 0; }
        if (fall_count) { draw_waterfalls(falls, fall_count); fall_count = 0; }
        draw_trampoline_object(ti);
        begin_atlas_draw();
    }
    if (n > 0) draw_atlas_batch(page, n);
    if (fall_count) draw_waterfalls(falls, fall_count);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static int draw_enemy_mesh(const SCGameEnemy *enemy, int model_index,
                           float width, float height)
{
    if (model_index < 0) return 0;
    EnemyModel *model = &enemy_models[model_index];
    SCCharacter *character = &model->character;
    int count = character->num_faces * 3;
    if (!model->tex_ok || count <= 0 || count > MAX_TVERTS - world_vertex_count) return 0;

    float center_x, feet_y;
    world_to_screen(enemy->x, enemy->y, &center_x, &feet_y);
    float scale = fminf(width / model->width, height / model->height) * cam_zoom;
    float half_width = 0.5f * model->width * scale;
    if (center_x + half_width < -8.0f || center_x - half_width > SCR_WIDTH + 8.0f ||
        feet_y < -8.0f || feet_y - model->height * scale > SCR_HEIGHT + 8.0f)
        return 1;

    /* The model is shared. Sample only visible instances and copy their
       vertices before posing the next animal of the same species. */
    SCEnemyPose pose = sc_enemy_pose(enemy);
    sc_character_sample_pose(character, pose.slot, pose.time);
    int mole = !strcmp(enemy->name, "mole");
    float ground = feet_y + (enemy->y - enemy->spawn_y) * cam_zoom;
    if (mole && ground <= 0) return 1;
    if (mole && enemy->y < enemy->spawn_y)
        feet_y = ground + (enemy->spawn_y - enemy->y) / enemy->height * model->height * scale;
    const SCTex *texture = &model->tex;
    TVertex *batch = tverts + world_vertex_count;
    world_vertex_count += count;
    for (int i = 0; i < count; i++) {
        const SCCharVertex *src = &character->corners[i];
        float u = src->u < 0 ? 0 : src->u > 1 ? 1 : src->u;
        float v = src->v < 0 ? 0 : src->v > 1 ? 1 : src->v;
        float side = model->frontal ? src->x : src->y;
        float depth = model->frontal ? src->y - (character->max_y - character->min_y) * 0.5f : src->x;
        batch[i] = (TVertex){
            u, v,
            center_x - (side - model->center) * scale * enemy->direction,
            feet_y - (src->z - model->floor) * scale,
            depth * enemy->direction * (0.25f / model->width)
        };
    }

    int clip = mole && ground < SCR_HEIGHT;
    if (clip) sceGuScissor(0, 0, SCR_WIDTH, (int)ceilf(ground));
    sceGuTexMode(texture->psm, 0, 0, texture->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, texture->w, texture->h, texture->bufw, texture->data);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_ALPHA_TEST);
    sceGuAlphaFunc(GU_GREATER, 0, 0xff);
    sceKernelDcacheWritebackRange(batch, count * sizeof(*batch));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, batch);
    sceGuDisable(GU_ALPHA_TEST);
    if (clip) sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
    sceGuDisable(GU_DEPTH_TEST);
    return 1;
}

/* CPersSpider.Draw draws the web thread from the anchor to the spider
   (startpos -> startpos2 and position -> startpos2 join into one line). */
static void draw_spider_threads(void)
{
    int i;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    for (i = 0; i < game.enemy_count; i++) {
        const SCGameEnemy *e = &game.enemies[i];
        float ax, ay, sx, sy, dx, dy, len, nx, ny;
        CVertex *v;
        if (!e->alive || e->kind != SC_ENEMY_VERTICAL) continue;
        world_to_screen(e->spider_ax, e->spider_ay, &ax, &ay);
        world_to_screen(e->x, e->y, &sx, &sy);
        dx = sx - ax; dy = sy - ay;
        len = sqrtf(dx * dx + dy * dy);
        if (len < 0.5f) continue;
        if (fmaxf(ax, sx) < -2.0f || fminf(ax, sx) > SCR_WIDTH + 2.0f ||
            fmaxf(ay, sy) < -2.0f || fminf(ay, sy) > SCR_HEIGHT + 2.0f)
            continue;
        nx = -dy / len * 0.6f;
        ny = dx / len * 0.6f;
        v = sceGuGetMemory(4 * sizeof(*v));
        if (!v) continue;
        v[0] = (CVertex){ABGR(230, 230, 230, 255), ax - nx, ay - ny, 0.0f};
        v[1] = (CVertex){ABGR(230, 230, 230, 255), ax + nx, ay + ny, 0.0f};
        v[2] = (CVertex){ABGR(230, 230, 230, 255), sx - nx, sy - ny, 0.0f};
        v[3] = (CVertex){ABGR(230, 230, 230, 255), sx + nx, sy + ny, 0.0f};
        sceKernelDcacheWritebackRange(v, 4 * sizeof(*v));
        sceGumDrawArray(GU_TRIANGLE_STRIP,
                        GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                        4, 0, v);
    }
    sceGuDisable(GU_BLEND);
}

/* Monsters are simulated in sc_game and drawn from their live state, so the
   static atlas layer must not paint their spawn boxes. */
typedef struct {
    int model_index;
    const SCSpriteItem *sprite;
} EnemyDrawInfo;
static EnemyDrawInfo enemy_draw_info[16];

static void build_enemy_draw_info(void)
{
    int count = sc_game_enemy_type_count();
    if (count > 16) count = 16;
    for (int t = 0; t < 16; ++t) {
        enemy_draw_info[t].model_index = -1;
        enemy_draw_info[t].sprite = NULL;
    }
    for (int t = 0; t < count; ++t) {
        const char *name = sc_game_enemy_type_name(t);
        if (!name) continue;
        enemy_draw_info[t].model_index = enemy_model_index(name);
        if (level_sprites_ok)
            enemy_draw_info[t].sprite = sc_sprite_atlas_find(&level_sprites, name);
    }
    enemy_draw_cache_ready = 1;
}

static void draw_enemies(void)
{
    int page;
    int type_count = sc_game_enemy_type_count();
    if (!level_sprites_ok) return;
    if (!enemy_draw_cache_ready) build_enemy_draw_info();

    draw_spider_threads();
    begin_atlas_draw();
    for (page = 0; page < level_sprites.page_count; page++) {
        const SCTex *texture = &level_sprites.textures[page];
        int i, n = 0;
        for (i = 0; i < sc_game_enemy_count(&game); i++) {
            const SCGameEnemy *enemy = sc_game_enemy(&game, i);
            const SCSpriteItem *sprite;
            int model_index;
            float sx[4], sy[4];
            float u0, u1, v0, v1;
            float width, height, aspect, scale;
            const SCLevelObject *spawn;
            if (!enemy->alive || enemy->underground) continue;
            if (enemy->type_id >= 0 && enemy->type_id < type_count &&
                enemy->type_id < 16) {
                model_index = enemy_draw_info[enemy->type_id].model_index;
                sprite = enemy_draw_info[enemy->type_id].sprite;
            } else {
                model_index = enemy_model_index(enemy->name);
                sprite = sc_sprite_atlas_find(&level_sprites, enemy->name);
            }
            if (!sprite || sprite->page != (unsigned)page) continue;
            /* Reject off-screen monsters before touching their spawn
               object (228-byte stride) or sampling a pose. */
            if (fabsf(enemy->x - cam_x) > (SCR_WIDTH * 0.5f) / cam_zoom + 16.0f ||
                fabsf(enemy->y - cam_y) > (SCR_HEIGHT * 0.5f) / cam_zoom + 16.0f)
                continue;
            spawn = &level.objects[enemy->object_index];
            width = fabsf(spawn->rect[2] - spawn->rect[0]) * enemy->size_scale;
            height = fabsf(spawn->rect[3] - spawn->rect[1]) * enemy->size_scale;
            if (width <= 0.0f || height <= 0.0f) {
                width = enemy->width;
                height = enemy->height;
            } else if (enemy->generation > 0 && enemy->type_id == 7) { /* boss_pig */
                width *= 0.7f;
                height *= 0.7f;
            }
            if (model_index >= 0 &&
                draw_enemy_mesh(enemy, model_index, width, height)) continue;
            /* Fit the sprite to its level slot without stretching it to the hitbox. */
            aspect = (float)sprite->w / (float)sprite->h;
            scale = fminf(height, width / aspect);
            width = scale * aspect * 0.5f;
            height = scale;
            world_to_screen(enemy->x - width, enemy->y, &sx[0], &sy[0]);
            world_to_screen(enemy->x + width, enemy->y, &sx[1], &sy[1]);
            world_to_screen(enemy->x + width, enemy->y + height, &sx[2], &sy[2]);
            world_to_screen(enemy->x - width, enemy->y + height, &sx[3], &sy[3]);
            if (fmaxf(fmaxf(sx[0], sx[1]), fmaxf(sx[2], sx[3])) < -8.0f ||
                fminf(fminf(sx[0], sx[1]), fminf(sx[2], sx[3])) > SCR_WIDTH + 8.0f ||
                fmaxf(fmaxf(sy[0], sy[1]), fmaxf(sy[2], sy[3])) < -8.0f ||
                fminf(fminf(sy[0], sy[1]), fminf(sy[2], sy[3])) > SCR_HEIGHT + 8.0f)
                continue;
            u0 = (sprite->x + 0.5f) / texture->w;
            u1 = (sprite->x + sprite->w - 0.5f) / texture->w;
            v0 = (sprite->y + 0.5f) / texture->h;
            v1 = (sprite->y + sprite->h - 0.5f) / texture->h;
            if (enemy->direction < 0.0f) { float swap = u0; u0 = u1; u1 = swap; }
            set_atlas_quad(n, u0, u1, v0, v1, sx, sy);
            n += 6;
            if (n + 6 > MAX_OBJECT_SPRITE_TVERTS) break;
        }
        if (n > 0) draw_atlas_batch(page, n);
    }
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);

}

static void draw_projectiles(int weapons)
{
    /* SuperCowGame.DrawGame: Bonus.DrawBonuses() (coins/fruit) is drawn
       between DrawCharacters and plane 0; Weapons.DrawBullets() (cabbage,
       retort, egg) is drawn after plane 0. */
    static const int bonus_kinds[] = { SC_PROJECTILE_COIN,
                                       SC_PROJECTILE_FRUIT };
    static const int weapon_kinds[] = { SC_PROJECTILE_CABBAGE,
                                        SC_PROJECTILE_RETORT,
                                        SC_PROJECTILE_EGG };
    const int *kinds = weapons ? weapon_kinds : bonus_kinds;
    int kind_count = weapons ? 3 : 2;
    for (int k = 0; k < kind_count; ++k) {
        int kind = kinds[k];
        int boss = kind == SC_PROJECTILE_CABBAGE || kind == SC_PROJECTILE_RETORT;
        int n = 0;
        const SCTex *tex = kind == SC_PROJECTILE_COIN ? &coin_tex[0] : &pickup_tex;
        for (int pi = 0; pi < SC_MAX_PROJECTILES; pi++) {
            const SCProjectile *p = &game.projectiles[pi];
            if (!p->active || p->kind != kind) continue;
            if (!tex->data) {
                float sx, sy, half = fmaxf(2, 0.7f * cam_zoom);
                world_to_screen(p->x, boss ? p->y : p->y + 0.6f, &sx, &sy);
                draw_flat_rect(sx-half, sy-half, sx+half, sy+half, ABGR(255,180,40,255));
                continue;
            }
            int x, y, size;
            if (kind == SC_PROJECTILE_COIN) {
                int frame = (pickup_ms / 40u + pi * 7u) & 15u;
                x = (frame % 4) * 64;
                y = (frame / 4) * 64;
                size = 64;
            } else {
                int offset = kind == SC_PROJECTILE_EGG ? 5 :
                             boss ? 3 + (kind == SC_PROJECTILE_RETORT) :
                             p->fruit_index;
                SCSpriteItem item = pickup_sprite(SC_PICKUP_COUNT * 16 + offset);
                x = item.x; y = item.y; size = item.w;
            }
            float radius = boss ? 0.8f :
                           (kind == SC_PROJECTILE_COIN ? 1.0f :
                            kind == SC_PROJECTILE_EGG ? 0.5f : 0.6f);
            float bottom = (boss || kind == SC_PROJECTILE_EGG) ?
                           p->y-radius : p->y;
            n = push_trect_buffer(strip_vertices, MAX_SPRITE_TVERTS,
                p->x-radius, bottom, p->x+radius, bottom+2*radius,
                (x+0.5f)/tex->w, (y+size-0.5f)/tex->h,
                (x+size-0.5f)/tex->w, (y+0.5f)/tex->h, n);
        }
        if (n) {
            begin_atlas_draw();
            sceGuTexMode(tex->psm, 0, 0, tex->swizzled ? GU_TRUE : GU_FALSE);
            sceGuTexImage(0, tex->w, tex->h, tex->bufw, tex->data);
            draw_world_batch(strip_vertices, n);
            sceGuDisable(GU_BLEND);
            sceGuDisable(GU_TEXTURE_2D);
        }
    }
}

static int __attribute__((unused)) push_screen_rect(float x0, float y0, float x1, float y1,
                            unsigned int color, int n)
{
    if (n + 6 > MAX_VERTS) return n;
    verts[n+0]=(CVertex){color,x0,y0,0}; verts[n+1]=(CVertex){color,x1,y0,0};
    verts[n+2]=(CVertex){color,x1,y1,0}; verts[n+3]=(CVertex){color,x0,y0,0};
    verts[n+4]=(CVertex){color,x1,y1,0}; verts[n+5]=(CVertex){color,x0,y1,0};
    return n + 6;
}

/* --- Unified menu/panel style (all screens) ----------------------------
 * One look everywhere: warm dark-brown panel fill under the wooden
 * menutex frame, gold titles, warm-white body text, gold selected row
 * on a brown highlight, muted hints.  Screens that load their own copy
 * of the frame atlas pass it to ui_panel(); the rest fall back to the
 * resident copy below (loaded once in main(), never freed), so pause /
 * task window / trophy award get the same wooden frame as the menu
 * without extra per-screen asset lifecycles. */
#define UI_GOLD     ABGR(255, 208, 112, 255)  /* titles, selected items, values */
#define UI_WHITE    ABGR(255, 255, 255, 255)
#define UI_TEXT     ABGR(246, 236, 216, 255)  /* body / unselected items */
#define UI_MUTED    ABGR(214, 198, 168, 255)  /* hints, secondary text */
#define UI_PANEL    ABGR(46, 30, 16, 242)     /* panel fill */
#define UI_PANEL_HI ABGR(140, 96, 58, 255)    /* selected-row highlight */
#define UI_SHADOW   ABGR(24, 14, 6, 255)      /* text shadow */
static MTex t_ui_frame;                      /* resident menutex copy */
static MTex t_compass;                       /* resident compass arrow, 64x64 swizzled 4444 */

static void ui_label(const char *text, float x, float y, float size,
                     unsigned int color, int align)
{
    font_draw_line(text, x + 1.0f, y + 1.0f, size, UI_SHADOW, align);
    font_draw_line(text, x, y, size, color, align);
}

static void ui_wrap(const char *text, float x, float y, float width, float size,
                    unsigned int color, int align, float step)
{
    font_draw_ex(text, x + 1.0f, y + 1.0f, width, size, UI_SHADOW, align, step);
    font_draw_ex(text, x, y, width, size, color, align, step);
}

static void ui_panel_fill(float x0, float y0, float x1, float y1)
{
    draw_flat_rect(x0, y0, x1, y1, UI_PANEL);
}

static void ui_panel(const MTex *frame, float x0, float y0, float x1, float y1)
{
    ui_panel_fill(x0, y0, x1, y1);
    if (frame && frame->ok)
        draw_wood_frame(frame, x0, y0, x1, y1);
    else if (t_ui_frame.ok)
        draw_wood_frame(&t_ui_frame, x0, y0, x1, y1);
    else { /* menutex missing: plain gold border keeps the panel readable */
        draw_flat_rect(x0, y0, x1, y0 + 2.0f, UI_GOLD);
        draw_flat_rect(x0, y1 - 2.0f, x1, y1, UI_GOLD);
        draw_flat_rect(x0, y0, x0 + 2.0f, y1, UI_GOLD);
        draw_flat_rect(x1 - 2.0f, y0, x1, y1, UI_GOLD);
    }
}

static void ui_dim(int alpha)
{
    draw_flat_rect(0, 0, SCR_WIDTH, SCR_HEIGHT, ABGR(0, 0, 0, alpha));
}

static void ui_title(const char *text, float cx, float y, float size)
{
    ui_label(text, cx, y, size, UI_GOLD, 1);
}

/* Goal selection for the original compass arrow.  While a level task is
   still unfinished it points at the nearest remaining key/gem/garbage/
   monster (SuperCowGame.GetNearestTaskPoint); afterwards, and on taskless
   levels, it points at the exit portal. */
static int goal_world_point(float *tx, float *ty)
{
    float hx = game.x, hy = game.y + 2.0f;
    float best = 1.0e30f;
    int found = 0;
    if (game.level_task != SC_TASK_NONE && !game.exit_open) {
        if (game.level_task == SC_TASK_MONSTERS ||
            game.level_task == SC_TASK_BOSS) {
            int i, n = sc_game_enemy_count(&game);
            for (i = 0; i < n; ++i) {
                const SCGameEnemy *e = sc_game_enemy(&game, i);
                float ex, ey, d;
                if (!e || !e->alive) continue;
                if (game.level_task == SC_TASK_BOSS &&
                    e->kind != SC_ENEMY_BOSS) continue;
                ex = e->x; ey = e->y + e->height * 0.5f;
                d = (ex - hx) * (ex - hx) + (ey - hy) * (ey - hy);
                if (d < best) { best = d; *tx = ex; *ty = ey; found = 1; }
            }
        } else {
            int k;
            for (k = 0; k < task_goal_count; ++k) {
                int i = task_goal_ids[k];
                float r[4], ex, ey, d;
                if (sc_game_object_collected(&game, i)) continue;
                sc_game_get_object_rect(&game, &level, i, r);
                ex = (r[0] + r[2]) * 0.5f;
                ey = (r[1] + r[3]) * 0.5f;
                d = (ex - hx) * (ex - hx) + (ey - hy) * (ey - hy);
                if (d < best) { best = d; *tx = ex; *ty = ey; found = 1; }
            }
        }
    }
    if (!found && exit_object_index >= 0 &&
        exit_object_index < level.object_count) {
        const SCLevelObject *o = &level.objects[exit_object_index];
        *tx = (o->rect[0] + o->rect[2]) * 0.5f;
        *ty = (o->rect[1] + o->rect[3]) * 0.5f;
        found = 1;
    }
    return found;
}

static void draw_goal_arrow(void)
{
    float tx, ty, hsx, hsy, tsx, tsy, dx, dy, len, edge, extra;
    float alpha, raw_far, quant, nearness, phase, pulse;
    float size = 32.0f, half = 16.0f, inset;
    float ax, ay, exx, exy, eyx, eyy;
    unsigned int color;
    TVertexC *v;
    const SCTex *t;
    if (!t_compass.ok || !t_compass.tex.data) return;
    if (!goal_world_point(&tx, &ty)) return;
    world_to_screen(game.x, game.y + 2.0f, &hsx, &hsy);
    world_to_screen(tx, ty, &tsx, &tsy);
    dx = tsx - hsx; dy = tsy - hsy;
    len = sqrtf(dx * dx + dy * dy);
    if (len < 1.0f) return;
    dx /= len; dy /= len;
    /* Distance from the hero on screen to the screen border along dir. */
    edge = 1.0e9f;
    if (dx > 1.0e-5f) edge = fminf(edge, (SCR_WIDTH - hsx) / dx);
    else if (dx < -1.0e-5f) edge = fminf(edge, (0.0f - hsx) / dx);
    if (dy > 1.0e-5f) edge = fminf(edge, (SCR_HEIGHT - hsy) / dy);
    else if (dy < -1.0e-5f) edge = fminf(edge, (0.0f - hsy) / dy);
    if (edge <= 0.0f || edge > 1.0e8f) return;
    if (len <= edge + 1.0f) return;         /* target already on-screen */
    extra = len - edge;
    alpha = extra / 80.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    if (alpha <= 0.01f) return;
    raw_far = extra / 700.0f;
    if (raw_far > 1.0f) raw_far = 1.0f;
    /* Original quantizes the distance tint in 0.2 steps. */
    if (raw_far == 0.0f) quant = 0.0f;
    else if (raw_far <= 0.2f) quant = 0.2f;
    else if (raw_far <= 0.4f) quant = 0.4f;
    else if (raw_far <= 0.6f) quant = 0.6f;
    else if (raw_far <= 0.8f) quant = 0.8f;
    else quant = 1.0f;
    nearness = 1.0f - quant;
    phase = 1.0f + 2.5f * nearness;
    pulse = 0.5f + 0.5f * sinf(phase * 6.2831853f * screen_time * 0.5f);
    inset = half + 3.0f + (3.0f + 9.0f * nearness) * pulse;
    if (inset > edge - 2.0f) inset = edge - 2.0f;
    if (inset < half + 1.0f) inset = half + 1.0f;
    ax = hsx + dx * (edge - inset);
    ay = hsy + dy * (edge - inset);
    /* R=255 near the edge (white), R=0 far away (cyan), like original. */
    color = ABGR((int)(255.0f * (1.0f - raw_far)), 255, 255,
                 (int)(255.0f * alpha));
    /* Compass texture points left. Map its local +u (tip->base) to -dir
       so the tip points along dir, with a proper screen-space rotation. */
    exx = -dx; exy = -dy;
    eyx = dy;  eyy = -dx;
    font_flush();
    v = sceGuGetMemory(6 * sizeof(*v));
    if (!v) return;
#define ARROW_VERT(ix, u, vv) do { \
        float lu = ((u) - 0.5f) * size, lv = ((vv) - 0.5f) * size; \
        v[ix] = (TVertexC){0.004f + (u) * 0.992f, 0.004f + (vv) * 0.992f, \
                           color, ax + exx * lu + eyx * lv, \
                           ay + exy * lu + eyy * lv, 0.0f}; \
    } while (0)
    ARROW_VERT(0, 0.0f, 0.0f);
    ARROW_VERT(1, 1.0f, 0.0f);
    ARROW_VERT(2, 1.0f, 1.0f);
    ARROW_VERT(3, 0.0f, 0.0f);
    ARROW_VERT(4, 1.0f, 1.0f);
    ARROW_VERT(5, 0.0f, 1.0f);
#undef ARROW_VERT
    t = &t_compass.tex;
    sceGuEnable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(t->psm, 0, 0, t->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, t->w, t->h, t->bufw, t->data);
    sceKernelDcacheWritebackRange(v, 6 * sizeof(*v));
    sceGumDrawArray(GU_TRIANGLES,
                    GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF |
                    GU_TRANSFORM_3D, 6, 0, v);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_TEXTURE_2D);
}

static void ui_hint(const char *text, float y)
{
    ui_label(text, SCR_WIDTH * 0.5f, y, 11.0f, UI_MUTED, 1);
}

/* Centered menu row: selected rows get the brown highlight pill and
   gold text, unselected rows warm-white text (both shadowed). */
static void ui_menu_row(const char *text, float cx, float y, float size,
                        int selected, float box_x0, float box_x1,
                        float box_y0, float box_y1)
{
    float fitted = font_fit(text, size, box_x1 - box_x0 - 10);
    y += (size - fitted) * 0.5f;
    size = fitted;
    if (selected)
        draw_flat_rect(box_x0, box_y0, box_x1, box_y1, UI_PANEL_HI);
    ui_label(text, cx, y, size, selected ? UI_GOLD : UI_TEXT, 1);
}

static void draw_load_error(void)
{
    ui_panel(NULL, 72, 91, 408, 185);
    ui_title("ЗАГРУЗКА НЕ УДАЛАСЬ", 240, 102, 16.0f);
    ui_label("Проверьте данные игры", 240, 128, 13.0f, UI_TEXT, 1);
    ui_hint("START - на карту", 154);
}

static int build_player(int n)
{
    float x = game.x, y = game.y, f = (float)game.facing;
    float head_x = x + f * 0.9f;
    unsigned int white = 0xFFF8F4E8;
    unsigned int black = 0xFF202020;
    unsigned int pink = 0xFFFF90B8;

    /* A small procedural cow stand-in until the original skeletal model is ported. */
    n = push_rect(x - 1.0f, y + 0.65f, x + 1.0f, y + 3.1f, white, n);
    n = push_rect(x - 0.75f, y + 2.05f, x - 0.15f, y + 2.75f, black, n);
    n = push_rect(x + 0.15f, y + 1.0f, x + 0.75f, y + 1.65f, black, n);
    n = push_rect(x - 0.45f, y + 0.55f, x + 0.45f, y + 1.0f, pink, n);
    n = push_rect(x - 0.78f, y + 0.1f, x - 0.42f, y + 1.15f, white, n);
    n = push_rect(x + 0.42f, y + 0.1f, x + 0.78f, y + 1.15f, white, n);
    n = push_rect(x - 0.84f, y, x - 0.36f, y + 0.25f, black, n);
    n = push_rect(x + 0.36f, y, x + 0.84f, y + 0.25f, black, n);
    n = push_rect(head_x - 0.55f, y + 2.55f, head_x + 0.55f, y + 4.15f, white, n);
    n = push_rect(head_x + f * 0.35f - 0.18f, y + 2.7f,
                  head_x + f * 0.35f + 0.18f, y + 3.05f, pink, n);
    n = push_rect(head_x + f * 0.1f - 0.1f, y + 3.55f,
                  head_x + f * 0.1f + 0.08f, y + 3.75f, black, n);
    n = push_rect(head_x - f * 0.28f, y + 4.1f, head_x - f * 0.08f, y + 4.45f, black, n);
    return n;
}

/* Original HUD panels, scaled to the 480x272 PSP screen.
   (UI_GOLD/UI_WHITE live in the unified style block above.) */
#define UI_DARK ABGR(24, 32, 40, 208)

/* Set by enter_screen: the level is drawn as a backdrop under STATS /
   GAMEOVER, where the in-level "level complete" banner must not show. */
static int won_overlay_suppressed;

/* HUD layout follows SuperCowGame.GameDrawInfoPannel (HDTV branch,
   design 1067x600 scaled by 272/600 from the screen centre):
   lifebar bottom-left, scorebar bottom-right, levelbar top-right,
   taskbar top-left (counter + icon only, no coin counter in the HUD),
   power-up icons with second counters above the score panel. */
static float hud_life0 = 1.0f;
static float win_banner_t0 = -1.0f;
/* Xbox SuperCowGame: 3.5 s "donetaskN + openexit" event text when a
   non-trivial task opens the exit, and 2.5 s "battle with boss" text
   during the camera intro. */
static float task_banner_time;
static int task_banner_task;
static float boss_banner_time;
static int last_exit_open;
static float screen_time;   /* defined with the screen machine below */

static int hud_i32(char *out, int v)
{
    char tmp[12];
    int n = 0, len = 0;
    unsigned int u;
    if (v < 0) {
        out[len++] = '-';
        u = (unsigned int)(-(v + 1)) + 1u;
    } else {
        u = (unsigned int)v;
    }
    do {
        tmp[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u);
    while (n > 0) out[len++] = tmp[--n];
    out[len] = '\0';
    return len;
}

static void draw_hud(void)
{
    char line[64];
    int hp = game.health;
    int task = game.level_task;
    float target, diff;

    {
        /* health panel + smoothed HP fill (lifebar2, max width 150/256) */
        /* Dim the world behind the translucent number fields. */
        const unsigned int shade = ABGR(22, 12, 27, 180);
        draw_flat_rect(63, 221, 97, 243, shade);
        draw_flat_rect(388, 237, 480, 259, shade);
        draw_flat_rect(408, 11, 480, 33, shade);
        if (task >= 1 && task <= 5) draw_flat_rect(0, 11, 81, 33, shade);
        draw_ui_panel(1, 10, 190, 151, 260);
        if (hp < 0) hp = 0;
        if (hp > SC_PLAYER_MAX_HEALTH) hp = SC_PLAYER_MAX_HEALTH;
        target = (float)hp / (float)SC_PLAYER_MAX_HEALTH;
        diff = target - hud_life0;
        if (fabsf(diff) <= 0.01f) hud_life0 = target;
        else hud_life0 += diff * 0.08f;
        if (hud_life0 > 0.001f) {
            float fw = 82.0f * hud_life0;
            draw_ui_panel_uv(5, 17, 244, 17 + fw, 262, 0, 0,
                             150.0f * hud_life0 / 256.0f, 1.0f);
            if (fabsf(diff) > 0.01f)
                draw_flat_rect(18, 250, 18 + fw, 256, ABGR(255, 90, 120, 110));
        }
        /* lives pill: red heart + counter (original HUD layout) */
        if (ui_tex_ok[UI_HEART]) {
            unsigned frame = (pickup_ms / 30u) % 32u;
            float u = (frame % 8u) * 32.0f, v = (frame / 8u) * 32.0f;
            draw_ui_panel_uv(UI_HEART, 58, 222, 78, 242,
                             (u + 0.5f) / 256, (v + 0.5f) / 128,
                             (u + 31.5f) / 256, (v + 31.5f) / 128);
        }
        else draw_heart(68.0f, 232.0f, 7.5f, ABGR(235, 45, 55, 255));
        line[0] = 'x'; line[1] = ' ';
        hud_i32(line + 2, game.lives);
        ui_label(line, 89, 225, font_fit(line, 15, 26), UI_WHITE, 1);

        /* The bars have asymmetric transparent margins. Anchor the visible
           open edge of each strip to the screen and centre its digits. */
        draw_ui_panel_uv(0, 374, 234, 480, 262, 46/256.f, 11/64.f, 224/256.f, 58/64.f);
        hud_i32(line, save_data.total_score + (win_recorded ? 0 : game.score));
        ui_label(line, 470, 240, font_fit(line, 16, 68), UI_WHITE, 2);

        draw_ui_panel_uv(2, 394, 9, 480, 36, 58/256.f, 11/64.f, 192/256.f, 54/64.f);
        {
            int o = hud_i32(line, level_entries[level_entry_index].map_stage);
            line[o++] = '-';
            hud_i32(line + o, level_entries[level_entry_index].map_level_no);
        }
        ui_label(line, 448, 15, 15, UI_WHITE, 1);

        /* task panel: "n/m" counter + task icon (no words, as original) */
        if (task >= 1 && task <= 5) {
            int n = 0, d = 0, icon = 6;
            draw_ui_panel_uv(3, 0, 9, 96, 36, 66/256.f, 12/64.f, 200/256.f, 55/64.f);
            switch (task) {
            case 1: n = game.keys; d = game.keys_total; icon = 6; break;
            case 2: n = game.kills; d = game.monster_total; icon = 7; break;
            case 3: n = game.gems; d = game.gem_total; icon = 8; break;
            case 4: n = game.garbage; d = game.garbage_total; icon = 9; break;
            default: {
                int i, alive = 0;
                for (i = 0; i < sc_game_enemy_count(&game); i++) {
                    const SCGameEnemy *e = sc_game_enemy(&game, i);
                    if (e->kind == SC_ENEMY_BOSS && e->alive) alive = 1;
                }
                n = alive ? 0 : 1; d = 1; icon = 7;
                break;
            }
            }
            {
                int o = hud_i32(line, n);
                line[o++] = '/';
                hud_i32(line + o, d);
            }
            float size = font_fit(line, 15, 57);
            ui_label(line, 36, 22 - size * 0.5f, size, UI_WHITE, 1);
            draw_ui_panel(icon, 64, 5, 98, 39);
        }
    }

    /* power-up icons with remaining seconds (slots march left) */
    {
        static const int slot_tex[3] = { 10, 11, 12 };
        float timers[3];
        float slot_x = 342.0f;
        int i;
        timers[0] = game.megajump_timer;
        timers[1] = game.hypershoes_timer;
        timers[2] = game.shield_timer;
        for (i = 0; i < 3; i++) {
            float sz;
            if (timers[i] <= 0.0f) continue;
            sz = 15.0f + sinf(screen_time * 3.0f) * 1.5f;
            draw_ui_panel(slot_tex[i], slot_x - sz * 0.5f, 238 - sz * 0.5f,
                          slot_x + sz * 0.5f, 238 + sz * 0.5f);
            hud_i32(line, (int)(timers[i] + 0.99f));
            ui_label(line, slot_x, 247, 13.0f, UI_WHITE, 1);
            slot_x -= 45.0f;
        }
    }

    if (!game.won) {
        const char *tip = NULL;
        if (game.secret_time > 0) {
            const char *message = "Вы нашли секрет!";
            ui_panel(NULL, 128, 41, 352, 72);
            ui_label(message, 240, 47, font_fit(message, 17, 204), UI_GOLD, 1);
        }
        if (game.praise_time > 0) {
            static const char *const praise[] = {"Отлично!", "Превосходно!", "Великолепно!!!"};
            static const char *const combo[] = {"Комбо!", "Отличное комбо!", "Супер комбо!!!", "МЕГА КОМБО!!!"};
            int hits = game.landed_combo;
            float y = 81 + game.praise_time * 5;
            if (game.secret_time > 0 && hits) y += 20;
            if (hits) {
                snprintf(line, sizeof(line), "%s x %d", combo[hits >= 5 ? 3 : hits - 2], hits);
                ui_label(line, 240, y, 17, UI_WHITE, 1);
                snprintf(line, sizeof(line), "+ %d", 50 * hits * hits);
                ui_label(line, 240, y - 22, 20, UI_GOLD, 1);
            } else {
                ui_label(praise[game.praise_level - 1], 240, y, 17, UI_GOLD, 1);
            }
        }
        if (game.checkpoint_time > 0) tip = "Контрольная точка сохранена!";
        else if (game.tip_time > 0 && game.tip_object >= 0 && game.tip_object < level.object_count)
            tip = sc_tablet_text(level.objects[game.tip_object].extra);
        if (tip) {
            /* Both sources are immutable literals. Reuse prepared line
               breaks for the shadow and foreground while the tip moves. */
            static const char *prepared;
            static SCTextLine lines[8];
            static int count;
            static float size, h;
            if (prepared != tip) {
                prepared = tip;
                size = font_box_size(tip, 322, 46, 13, 2);
                count = 0;
                const char *cursor = tip;
                while (cursor && count < 8) {
                    lines[count] = sc_next_line(cursor, 322 * font_line_height / size, glyph_advance);
                    cursor = lines[count++].next;
                }
                if (cursor) count = 0; /* longer translations use normal wrapping */
                h = (count ? count : font_wrap_lines(tip, 322, size)) * (size + 2) + 10;
            }
            float y = game.y - cam_y > 0 ? 201 - h : 41;
            if (game.praise_time > 0 || game.secret_time > 0) y = 201 - h;
            ui_panel(NULL, 68, y, 412, y + h);
            if (!count) ui_wrap(tip, 240, y + 6, 322, size, UI_WHITE, 1, size + 2);
            else for (int shadow = 1; shadow >= 0; --shadow) {
                float row = y + 6 + shadow;
                for (int j = 0; j < count; ++j, row += size + 2)
                    font_draw_span(lines[j].begin, lines[j].end, 240 + shadow, row,
                                   size, shadow ? UI_SHADOW : UI_WHITE, 1);
            }
        }
    }

    /* win banner: funny centred text (Text.AddFunnyText levelcomplete) */
    if (game.won && !won_overlay_suppressed) {
        float age = screen_time - win_banner_t0;
        float grow = age / 0.5f;
        float size;
        if (grow < 0.0f) grow = 0.0f;
        if (grow > 1.0f) grow = 1.0f;
        size = 26.0f * grow * (1.0f + 0.08f * sinf(age * 9.0f));
        if (size > 4.0f)
            ui_label(sstr(SC_STR_LEVELCOMPLETE), 240, 128, size, UI_GOLD, 1);
        if (age > 1.0f)
            ui_label(sstr(SC_STR_CONTINUE), 240, 156, 12.0f, UI_TEXT, 1);
    }

    if (!game.won && !game.game_over && !won_overlay_suppressed) {
        if (task_banner_time > 0.0f && task_banner_task >= 1 && task_banner_task <= 5) {
            ui_label(sstr(SC_STR_DONETASK1 + task_banner_task), 240, 108, 16.0f, UI_GOLD, 1);
            ui_label(sstr(SC_STR_OPENEXIT), 240, 130, 16.0f, UI_WHITE, 1);
        }
        if (boss_banner_time > 0.0f)
            ui_label(sstr(SC_STR_BOSSFIGHT), 240, 94, 18.0f, UI_GOLD, 1);
    }

    /* Original compass/task arrow (SuperCowGame.GameDrawInfoPannel):
       orange triangle at the screen edge pointing at the unfinished task
       target, or at the exit portal once it is open / on taskless levels.
       Hidden while the target itself is on-screen; near targets turn white,
       distant ones cyan, and the arrow bobs along its direction ray. */
    if (!game.won && !game.game_over && !won_overlay_suppressed)
        draw_goal_arrow();

}

/* Yaw around the model up axis (Z), then the usual fake projection:
   rx becomes depth, ry becomes the screen-horizontal axis.  All
   current callers use yaw 0 (side view, front at -Y), matching the
   original menu/comic hero orientations in screen terms. */
static void draw_cow_yaw(float ca, float sa)
{
    int i, count;
    float ry_center = cow_center_y * ca;
    if (!cow_ok) return;
    count = cow.num_faces * 3;
    if (count <= 0) return;
    for (i = 0; i < count; i++) {
        const SCCharVertex *src = &cow.corners[i];
        float sx, sy, sz;
        float rx = src->x * ca - src->y * sa;
        float ry = src->x * sa + src->y * ca;
        /* cow_stand/cow_walk have feet at -Z, head at +Z, front at -Y */
        float wx = game.x + game.death_dx + (-(ry - ry_center)) * cow_scale * (float)game.facing;
        float wy = game.y + game.death_dy + (src->z - cow_floor_z) * cow_scale;
        world_to_screen(wx, wy, &sx, &sy);
        sz = rx * (float)game.facing * 0.1f;
        if (sz < -0.9f) sz = -0.9f;
        if (sz > 0.9f) sz = 0.9f;
        cow_tverts[i].u = src->u;
        cow_tverts[i].v = src->v;
        cow_tverts[i].x = sx;
        cow_tverts[i].y = sy;
        cow_tverts[i].z = sz;
    }

    sceGuEnable(GU_DEPTH_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(cow_tex.psm, 0, 0, cow_tex.swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, cow_tex.w, cow_tex.h, cow_tex.bufw, cow_tex.data);
    sceKernelDcacheWritebackRange(cow_tverts, (unsigned int)count * sizeof(*cow_tverts));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, cow_tverts);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_DEPTH_TEST);
}

static void draw_cow(void)
{
    draw_cow_yaw(1.0f, 0.0f);
}

/* Menu banjo prop (geomobjs/banjo.msh) in hero model space.  Side
   projection: mesh X (body..neck axis) becomes screen-horizontal,
   mesh Z stays up, mesh Y (front) becomes depth.
   The prop is rigid in hero-root space like the original (drawn
   with heroMenu.rotmatrix*matrix while cow_banjo plays the hands
   around it); only its depth layering tracks the wrists (the L
   wrist is fixed over the drum = strumming hand, the R wrist
   slides along the neck = fretting hand; indices from cow.skl:
   17 = Bip01 L Hand, 23 = Bip01 R Hand).
   Mesh landmarks measured on
   banjo.msh: drum centre (0.45,-0.50,0.83), neck tip
   (-1.15,-0.55,1.40); grip = 65% drum->tip, strum point = 18%
   drum->tip pushed out to the head face (y=-0.74). */
#define BANJO_BONE_L_HAND 17
#define BANJO_BONE_R_HAND 23

static void banjo_project(float x, float y, float z, float *px, float *py)
{
    float ry = x * MENU_YAW_SA + y * MENU_YAW_CA;
    *px = -(ry - cow_center_y * MENU_YAW_CA) * cow_scale;
    *py = (z - cow_floor_z) * cow_scale;
}

static void draw_banjo(void)
{
    int i, count;
    float hand_l[3], hand_r[3];
    int tracked;
    float shift_strum = 0.0f, shift_grip = 0.0f;
    float wxc, wyc;
    float grip_offset = BANJO_OFF_X * cow_scale;
    if (!banjo_ok || !banjo_corners) return;
    count = banjo_count;
    if (count <= 0 || count > MAX_COW_TVERTS) return;
    tracked = sc_character_bone_position(&cow, BANJO_BONE_L_HAND, hand_l) == 0 &&
              sc_character_bone_position(&cow, BANJO_BONE_R_HAND, hand_r) == 0;
    if (tracked) {
        /* Depth layering (original draws the hero, then the banjo with
           the depth test): the neck must pass BEHIND the fret hand and
           the drum head BEHIND the strumming hand - fingers wrap the
           front of both.  One rigid shift for the whole prop pushes
           the drum behind the belly, so the shift interpolates along
           the drum->neck axis: strum end behind the L wrist,
           grip end behind the R wrist. */
        float rx_s0 = 0.16f * MENU_YAW_CA + 0.74f * MENU_YAW_SA;
        float rx_g0 = -0.59f * MENU_YAW_CA + 0.52f * MENU_YAW_SA;
        float sz_r = (hand_r[0] * MENU_YAW_CA - hand_r[1] * MENU_YAW_SA) * 0.1f;
        float sz_l = (hand_l[0] * MENU_YAW_CA - hand_l[1] * MENU_YAW_SA) * 0.1f;
        /* Epsilons push the prop well behind the wrists: the wrist is
           the back of the hand, fingers/forearm extend both ways in
           depth, so a token 0.02 left the strum hand buried behind
           the drum rim.  The strum floor below still guards the
           belly, so the drum takes the deepest shift it can.
           Roles (authored clip data): bone17 (L) wrist is fixed over
           the drum = strumming hand; bone23 (R) wrist slides along
           the neck near the tip = fretting hand. */
        shift_strum = sz_l - rx_s0 * 0.1f - 0.06f;
        shift_grip = sz_r - rx_g0 * 0.1f - 0.03f;
        /* Floor for the drum end: the unfloored shift (-0.196) would
           sink the drum behind the belly edge.  -0.12 is the depth
           window measured on the posed cow: the drum head then sits
           just behind the strumming fingers (sz -0.058..-0.086) so
           the hoof shows over the face, while the drum back stays
           just in front of the belly-edge vertices (sz ~-0.12). */
        if (shift_strum < -0.120f) shift_strum = -0.120f;
    }
    /* Rigid placement solved from the clip's wrist averages (see
       BANJO_TILT/OFF defines): the prop does not follow the hands
       frame by frame - like the original, the clip plays the hands
       around a banjo fixed to the hero root.  Only the depth layering
       below tracks the wrists, so the hands stay in front. */
    banjo_project(-0.10f, -0.50f, 0.95f, &wxc, &wyc);
    for (i = 0; i < count; i++) {
        const SCCharVertex *src = &banjo_corners[i];
        float sx, sy, sz;
        float rx = src->x * MENU_YAW_CA - src->y * MENU_YAW_SA;
        float wx0, wy0, wx, wy;
        float dx, dy, rx2, rz2;
        banjo_project(src->x, src->y, src->z, &wx0, &wy0);
        dx = wx0 - wxc; dy = wy0 - wyc;
        rx2 = dx * BANJO_TILT_CA - dy * BANJO_TILT_SA;
        rz2 = dx * BANJO_TILT_SA + dy * BANJO_TILT_CA;
        wx = game.x + (wxc + rx2 + grip_offset) * (float)game.facing;
        wy = game.y + wyc + rz2;
        world_to_screen(wx, wy, &sx, &sy);
        /* drum head (-Y face) is naturally closer after the yaw;
           per-vertex depth shift along the drum->tip axis layers the
           prop behind the strumming hand at the drum end and behind
           the fret hand at the grip end */
        {
            float tt = ((src->x - 0.45f) * -1.60f + (src->y + 0.50f) * -0.05f +
                        (src->z - 0.83f) * 0.57f) / 2.888f;
            float sh;
            if (tt <= 0.184f) sh = shift_strum;
            else if (tt >= 0.65f) sh = shift_grip;
            else {
                float k = (tt - 0.184f) / (0.65f - 0.184f);
                sh = shift_strum + (shift_grip - shift_strum) * k;
            }
            sz = rx * (float)game.facing * 0.1f + sh;
        }
        if (sz < -0.9f) sz = -0.9f;
        if (sz > 0.9f) sz = 0.9f;
        banjo_tverts[i].u = src->u;
        banjo_tverts[i].v = src->v;
        banjo_tverts[i].x = sx;
        banjo_tverts[i].y = sy;
        banjo_tverts[i].z = sz;
    }

    sceGuEnable(GU_DEPTH_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(banjo_tex.psm, 0, 0, banjo_tex.swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, banjo_tex.w, banjo_tex.h, banjo_tex.bufw, banjo_tex.data);
    sceKernelDcacheWritebackRange(banjo_tverts, (unsigned int)count * sizeof(*banjo_tverts));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, banjo_tverts);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_DEPTH_TEST);
}

/* =====================================================================
 * BUILD 54: screen state machine (menu / info / intro / map / level /
 * stats / game over / ending) per reports/menu-spec.md.
 * ===================================================================== */

typedef enum {
    SC_SCREEN_MENU = 0,
    SC_SCREEN_INFO,
    SC_SCREEN_INTRO,
    SC_SCREEN_MAP,
    SC_SCREEN_LEVEL,
    SC_SCREEN_STATS,
    SC_SCREEN_COMIC,
    SC_SCREEN_GAMEOVER,
    SC_SCREEN_ENDING,
    SC_SCREEN_PAUSE,
    SC_SCREEN_TEXT,
    SC_SCREEN_SPLASH,
    SC_SCREEN_SETTINGS,
    SC_SCREEN_TROPHIES,
    SC_SCREEN_TROPHYAWARD,
    SC_SCREEN_LOADING,
    SC_SCREEN_CREDITS,
    SC_SCREEN_TASKWIN
} SCScreenId;

#define SCR_MENU     SC_SCREEN_MENU
#define SCR_INFO     SC_SCREEN_INFO
#define SCR_INTRO    SC_SCREEN_INTRO
#define SCR_MAP      SC_SCREEN_MAP
#define SCR_LEVEL    SC_SCREEN_LEVEL
#define SCR_STATS    SC_SCREEN_STATS
#define SCR_COMIC    SC_SCREEN_COMIC
#define SCR_GAMEOVER SC_SCREEN_GAMEOVER
#define SCR_ENDING   SC_SCREEN_ENDING
#define SCR_PAUSE    SC_SCREEN_PAUSE
#define SCR_TEXT     SC_SCREEN_TEXT
#define SCR_SPLASH   SC_SCREEN_SPLASH
#define SCR_SETTINGS SC_SCREEN_SETTINGS
#define SCR_TROPHIES SC_SCREEN_TROPHIES
#define SCR_TROPHYAWARD SC_SCREEN_TROPHYAWARD
#define SCR_LOADING  SC_SCREEN_LOADING
#define SCR_CREDITS  SC_SCREEN_CREDITS
#define SCR_TASKWIN  SC_SCREEN_TASKWIN

static SCScreenId screen_id = SC_SCREEN_MENU;
static float screen_time = 0.0f;
static int level_loaded = 0;
static int current_music_id = -1;

static int menu_cursor = 0;
static int info_cursor = 0;
static int intro_page = 0;
static int intro_target_map = 1;
static float intro_anim = 0.0f;
static int map_cursor = 0;
static float map_scroll_x, map_scroll_y;
static float map_move_timer = 0.0f;
static int map_move_held = 0;
static float ending_timer = 0.0f;
static int ending_happy0_released = 0;
static float ending_exit_timer = 0.0f;
static int comic_line_index = 0;
static float comic_anim = 0.0f;
static int stats_rows_shown = 0;
static float stats_salute_start;
static int stats_salute_stage = 0;   /* 0 none, 1 first salute played, 2 done */

/* menu group */
static MTex t_sky, t_water, t_menutex, t_button;
static MTex t_splash1, t_splash2;
static MTex t_loadscreen, t_loadbar, t_trophyback, t_tr[13], t_trglow[13];
/* map group */
static MTex t_megamap, t_mapquestion;
static MTex t_maplevelmark, t_levelmark, t_mapmark[11];
static MTex t_maphud, t_button_back, t_night[12], t_mapframe;
static int diary_view_stage = -1, diary_view_level = -1;
static float diary_view_time;
/* small extras shared by map / stats */
static MTex t_frame_tex, t_maglass, t_icon_coin, t_icon_gem, t_icon_monster, t_tick;
/* intro group */
static MTex t_intro_bg, intro_pages[5];
static float intro_caption_size[5], comic_text_size;
static int comic_text_lines;
/* ending group */
static MTex t_happyback, t_happy0, t_happy1;
/* stage-comic group (pers_* portraits, loaded on demand) */
static MTex t_pers[10];
static int t_pers_ok[10];
static int comic_pers_shown = -1;

static void play_music(int id)
{
    if (id >= 5 && id <= 7) id = 7; /* Same map track in each case. */
    if (id == current_music_id) return;
#ifdef SC_ENABLE_AUDIO
    if (sc_audio_play_music(id) != 0) return;
#endif
    current_music_id = id;
}

static void play_sfx(SCSfxId id)
{
#ifdef SC_ENABLE_AUDIO
    sc_audio_play_sfx(id);
#endif
}

/* Stop the current track and free its RAM before a screen swaps assets. */
static void stop_music(void)
{
#ifdef SC_ENABLE_AUDIO
    sc_audio_stop_music();
#endif
    current_music_id = -1;
}

static const char *screen_name(SCScreenId id)
{
    switch (id) {
    case SC_SCREEN_MENU:    return "menu";
    case SC_SCREEN_INFO:    return "info";
    case SC_SCREEN_INTRO:   return "intro";
    case SC_SCREEN_MAP:     return "map";
    case SC_SCREEN_LEVEL:   return "level";
    case SC_SCREEN_STATS:   return "stats";
    case SC_SCREEN_COMIC:   return "comic";
    case SC_SCREEN_GAMEOVER:return "gameover";
    case SC_SCREEN_ENDING:  return "ending";
    case SC_SCREEN_PAUSE:   return "pause";
    case SC_SCREEN_TEXT:    return "text";
    case SC_SCREEN_SPLASH:  return "splash";
    case SC_SCREEN_SETTINGS:return "settings";
    case SC_SCREEN_TROPHIES:return "trophies";
    case SC_SCREEN_TROPHYAWARD:return "trophyaward";
    case SC_SCREEN_LOADING: return "loading";
    case SC_SCREEN_CREDITS:return "credits";
    case SC_SCREEN_TASKWIN:return "taskwin";
    }
    return "?";
}

static int load_menu_tex(MTex *mt, const char *name, int want_vram)
{
    char path[160];
    snprintf(path, sizeof(path), "menu/%s", name);
    return mtex_load(mt, path, want_vram);
}

static void menu_assets_load(void)
{
    load_menu_tex(&t_sky, "menu_bg_sky.4444", 0);
    load_menu_tex(&t_water, "menu_bg_water.4444", 0);
    load_menu_tex(&t_menutex, "menutex.4444", 0);
    mtex_load(&t_button, "ui/button.4444", 0);
    load_menu_tex(&t_splash1, "splash1.4444", 0);
    load_menu_tex(&t_splash2, "splash2.4444", 0);
    load_menu_tex(&t_animback0, "animback0.4444", 0);
    {
        int i;
        for (i = 0; i < anim_tex_count; i++) {
            char name[48];
            snprintf(name, sizeof(name), "%s.4444", anim_tex_names[i]);
            load_menu_tex(&t_animtex[i], name, 0);
            t_animtex_ok[i] = t_animtex[i].ok;
        }
    }
    load_cow(0);
}

/* Credits only draw t_sky, t_animback0 and one pers portrait; the rest of
   the menu set (~1.3 MiB) is released while the slideshow runs so the
   portrait fits in the PSP-1000 heap next to menu.ogg. */
static void credits_release_menu_assets(void)
{
    int i;
    mtex_free(&t_water);
    mtex_free(&t_menutex);
    mtex_free(&t_button);
    mtex_free(&t_splash1);
    mtex_free(&t_splash2);
    for (i = 0; i < anim_tex_count; i++) {
        mtex_free(&t_animtex[i]);
        t_animtex_ok[i] = 0;
    }
    sc_character_free(&cow);
    sc_tex_free(&cow_tex);
    cow_ok = 0;
    banjo_free();
}

static void menu_assets_free(void)
{
    mtex_free(&t_sky);
    mtex_free(&t_water);
    mtex_free(&t_menutex);
    mtex_free(&t_button);
    mtex_free(&t_splash1);
    mtex_free(&t_splash2);
    mtex_free(&t_animback0);
    {
        int i;
        for (i = 0; i < anim_tex_count; i++) {
            mtex_free(&t_animtex[i]);
            t_animtex_ok[i] = 0;
        }
    }
    sc_character_free(&cow);
    sc_tex_free(&cow_tex);
    cow_ok = 0;
    banjo_free();
}

static void play_sfx(SCSfxId id);
static int stats_completeness(void);
static int trophies_first_pending(void);
static void trophies_check_level_end(void);

static void intro_select_page(void)
{
    /* Normally all pages are resident. On a tight heap recycle a cached
       page for a previously uncached one instead of showing a blank. */
    char name[48];
    if (!intro_pages[intro_page].ok) {
        for (int i = 4; i >= 0; --i) {
            if (intro_pages[i].ok) {
                mtex_free(&intro_pages[i]);
                break;
            }
        }
        snprintf(name, sizeof(name), "comic%d.4444", intro_page + 1);
        load_menu_tex(&intro_pages[intro_page], name, 0);
    }
#ifdef SC_ENABLE_AUDIO
    snprintf(name, sizeof(name), "audio/sounds/intro%d.ogg", intro_page + 1);
    sc_audio_play_voice_file(name);
#endif
}

static void intro_assets_load(void)
{
    load_menu_tex(&t_intro_bg, "intro_bg.4444", 0);
    load_menu_tex(&t_frame_tex, "menutex.4444", 0);
    for (int i = 0; i < 5; ++i) {
        char name[48];
        snprintf(name, sizeof(name), "comic%d.4444", i+1);
        load_menu_tex(&intro_pages[i], name, 0);
        intro_caption_size[i] = font_box_size(sstr(SC_STR_INTRO1 + i), 216, 49, 14, 2);
    }
}

static void intro_assets_free(void)
{
#ifdef SC_ENABLE_AUDIO
    sc_audio_stop_voice();
#endif
    mtex_free(&t_intro_bg);
    mtex_free(&t_frame_tex);
    for (int i = 0; i < 5; ++i) mtex_free(&intro_pages[i]);
}

static void map_assets_load(void)
{
    int i;
    /* Font page 0 moves to the heap so the 512x512 map can take the
       single big VRAM slot (menu-spec section 7). */
    font_pages_free();
    font_pages_load(0);
    load_menu_tex(&t_megamap, "megamap.4444", 1);
    /* no t_button here: the START pill is baked into hud.jpg and the
       ui/button texture drawn over it read as a duplicate button */
    load_menu_tex(&t_mapquestion, "mapstagequestion.4444", 0);
    load_menu_tex(&t_maplevelmark, "maplevelmark.4444", 0);
    load_menu_tex(&t_levelmark, "levelmark.4444", 0);
    load_menu_tex(&t_tick, "tick.4444", 0);
    load_menu_tex(&t_maphud, "hud.4444", 0);
    load_menu_tex(&t_mapframe, "mapframe.4444", 0);   /* sdtv_frame.png */
    load_menu_tex(&t_button_back, "button_back.4444", 0);
    for (i = 0; i < 12; i++) {
        char name[32];
        snprintf(name, sizeof(name), "night%d.4444", i);
        load_menu_tex(&t_night[i], name, 0);
    }
    for (i = 0; i < 11 && i < map_stage_count; i++) {
        char name[32];
        snprintf(name, sizeof(name), "mapstagemark%d.4444", i);
        load_menu_tex(&t_mapmark[i], name, 0);
    }
}

static void map_assets_free(void)
{
    int i;
    mtex_free(&t_megamap);   /* VRAM: recycled below */
    mtex_free(&t_mapquestion);
    mtex_free(&t_maplevelmark);
    mtex_free(&t_levelmark);
    mtex_free(&t_tick);
    mtex_free(&t_maphud);
    mtex_free(&t_mapframe);
    mtex_free(&t_button_back);
    for (i = 0; i < 12; i++) mtex_free(&t_night[i]);
    for (i = 0; i < 11; i++) mtex_free(&t_mapmark[i]);
    vram_release_all();
    /* font page 0 back into VRAM */
    font_pages_free();
    font_pages_load(1);
}

static void stats_assets_load(void)
{
    load_menu_tex(&t_frame_tex, "menutex.4444", 0);
    load_menu_tex(&t_maglass, "magglass.4444", 0);
    load_menu_tex(&t_icon_coin, "icon_coin.4444", 0);
    load_menu_tex(&t_icon_gem, "icon_gem.4444", 0);
    load_menu_tex(&t_icon_monster, "icon_monster.4444", 0);
    load_menu_tex(&t_tick, "tick.4444", 0);
    {
        /* Monster-row icon: the 3D snail model (as in the level), even
           on levels that spawn no snails. */
        int si = enemy_model_index("snail");
        if (si >= 0 && enemy_models[si].character.num_faces <= 0)
            load_enemy_model_at((unsigned int)si);
    }
    stats_rows_shown = 0;
    stats_salute_stage = 0;
}

static void stats_assets_free(void)
{
    mtex_free(&t_frame_tex);
    mtex_free(&t_maglass);
    mtex_free(&t_icon_coin);
    mtex_free(&t_icon_gem);
    mtex_free(&t_icon_monster);
    mtex_free(&t_tick);
}

static void gameover_assets_load(void)
{
    load_menu_tex(&t_frame_tex, "menutex.4444", 0);
    mtex_load(&t_button, "ui/button.4444", 0);
}

static void gameover_assets_free(void)
{
    mtex_free(&t_frame_tex);
    mtex_free(&t_button);
}

static void ending_assets_load(void)
{
    load_menu_tex(&t_happyback, "happyendback.4444", 0);
    load_menu_tex(&t_happy0, "happyend0.4444", 0);
    load_menu_tex(&t_happy1, "happyend1.4444", 0);
    ending_happy0_released = 0;
}

static void ending_assets_free(void)
{
    mtex_free(&t_happyback);
    mtex_free(&t_happy0);
    mtex_free(&t_happy1);
}

/* Stage-comic screen: only the portrait of the current line is resident.
   Stage 2/10 use 3-5 different portraits (128 KiB each); keeping them all
   loaded at once runs the level heap (327 KiB free on PSP-1000) dry. */
static int comic_pers_load(int index)
{
    char name[64];
    if (index < 0 || index >= comic_pers_count) return 0;
    if (t_pers_ok[index]) return 1;
    snprintf(name, sizeof(name), "pers_%s.4444", comic_pers_names[index]);
    t_pers_ok[index] = load_menu_tex(&t_pers[index], name, 0) == 0;
    return t_pers_ok[index];
}

static void comic_pers_show(int index)
{
    int i;
    if (index < 0 || index >= comic_pers_count) index = -1;
    if (index == comic_pers_shown && (index < 0 || t_pers_ok[index])) return;
    for (i = 0; i < 10; i++) {
        if (i == index) continue;
        mtex_free(&t_pers[i]);
        t_pers_ok[i] = 0;
    }
    comic_pers_shown = index;
    if (index >= 0 && !t_pers_ok[index]) comic_pers_load(index);
}

/* Voice for the current comic line: audio/voices/<stage>_<h|v><seq>.ogg
   where seq counts lines of the same kind up to and including this one
   (the voices_ru naming of the original).  Missing file = silence. */
static void comic_select_line(void)
{
    int stage = level_entries[level_entry_index].map_stage;
    int idx = stage - 1;
    if (stage < 1 || stage > 10 || idx < 0 || idx >= 10) return;
    if (comic_line_index < 0 || comic_line_index >= comic_line_count[idx]) return;
    const char *text = comic_lines[idx][comic_line_index].text;
    comic_text_size = font_box_size(text, 440, 66, 16, 4);
    comic_text_lines = font_wrap_lines(text, 440, comic_text_size);
    comic_pers_show(comic_lines[idx][comic_line_index].pers);
#ifdef SC_ENABLE_AUDIO
    int seq = 0, i;
    char rel[64];
    for (i = 0; i <= comic_line_index; i++)
        if (comic_lines[idx][i].kind == comic_lines[idx][comic_line_index].kind)
            seq++;
    snprintf(rel, sizeof(rel), "audio/voices/%d_%c%d.ogg", stage,
             comic_lines[idx][comic_line_index].kind == 0 ? 'h' : 'v', seq);
    sc_audio_play_voice_file(rel);
#endif
}

static void comic_assets_load(void)
{
    int i;
    for (i = 0; i < 10; i++) { t_pers_ok[i] = 0; mtex_free(&t_pers[i]); }
    comic_pers_shown = -1;
    if (level_entry_index >= 0 && level_entry_index + 1 >= level_entry_count)
        load_menu_tex(&t_happyback, "happyendback.4444", 0);
    if (cow_ok) {
        cow.animation_time_ms = 0.0f;
        sc_character_update_animation(&cow, SC_ANIM_STAND, 0.0f);
    }
    comic_line_index = 0;
    comic_anim = 0.0f;
    comic_select_line();
}

static void comic_assets_free(void)
{
    int i;
#ifdef SC_ENABLE_AUDIO
    sc_audio_stop_voice();
#endif
    for (i = 0; i < 10; i++) { mtex_free(&t_pers[i]); t_pers_ok[i] = 0; }
    comic_pers_shown = -1;
    mtex_free(&t_happyback);
}

/* True when the level at `index` is the last level of its stage (menu-spec 3:
   win on the last level of a stage leads to the stage comic / finale). */
static int is_stage_end(int index)
{
    if (index < 0 || index + 1 >= level_entry_count) return 1;
    return level_entries[index].map_stage != level_entries[index + 1].map_stage;
}

static int is_final_level(void)
{
    return level_entry_index < 0 ||
           level_entry_index + 1 >= level_entry_count;
}

/* Per-screen SFX are loaded on screen entry and freed on exit so their decoded
   PCM does not crowd the heap while the level is loaded. */
#ifdef SC_ENABLE_AUDIO
static void ui_sfx_stats_load(void)
{
    /* Intentionally empty: stats SFX are decoded lazily by stats_update
     * just before each row appears.  Loading all eight ogg clips here
     * froze the transition into the stats window for a noticeable beat
     * (and the stall leaked into screen_time, dumping every row at once). */
}
static void ui_sfx_stats_free(void)
{
    int i;
    for (i = SC_SFX_STATS0; i <= SC_SFX_STATS5; i++) sc_audio_sfx_unload(i);
    sc_audio_sfx_unload(SC_SFX_EXPSALUTE1);
    sc_audio_sfx_unload(SC_SFX_EXPSALUTE2);
}
static void ui_sfx_ending_load(void) { sc_audio_sfx_load(SC_SFX_CAMERA); }
static void ui_sfx_ending_free(void) { sc_audio_sfx_unload(SC_SFX_CAMERA); }
static void ui_sfx_level_load(void)
{
    sc_audio_sfx_load(SC_SFX_MAPOPENLEVEL);
}
static void ui_sfx_level_free(void)
{
    sc_audio_sfx_unload(SC_SFX_LEVELCOMPLETE);
    sc_audio_sfx_unload(SC_SFX_MAPOPENLEVEL);
}
#else
static void ui_sfx_stats_load(void) {}
static void ui_sfx_stats_free(void) {}
static void ui_sfx_ending_load(void) {}
static void ui_sfx_ending_free(void) {}
static void ui_sfx_level_load(void) {}
static void ui_sfx_level_free(void) {}
#endif

/* The whole level payload (textures, sprites, simulation). */
static void free_level_assets(void)
{
    int i;
#ifdef SC_ENABLE_AUDIO
    sc_audio_voice_cache_free();
#endif
    free_enemy_models();
    sc_game_free(&game);
    sc_level_free(&level);
    sc_sprite_atlas_free(&level_sprites);
    level_sprites_ok = 0;
    sc_character_free(&cow);
    cow_ok = 0;
    sc_tex_free(&cow_tex);
    for (i = 0; i < 5; i++) { sc_tex_free(&ground_tex[i]); ground_tex_ok[i] = 0; }
    for (i = 0; i < bg_tex_name_count; i++) { sc_tex_free(&bg_pool[i]); bg_pool_ok[i] = 0; }
    bg_current_set = -1;
    for (i = 0; i < 16; i++) { sc_tex_free(&platform_tex[i]); platform_tex_ok[i] = 0; }
    for (i = 0; i < 4; i++) {
        sc_tex_free(&trampoline_tex[i]);
        trampoline_tex_ok[i] = 0;
        sc_tex_free(&trampoline_pressed_tex[i]);
        trampoline_pressed_tex_ok[i] = 0;
    }
    for (i = 0; i < 2; i++) { sc_tex_free(&bridge_tex[i]); bridge_tex_ok[i] = 0; }
    sc_tex_free(&pickup_tex);
    sc_tex_free(&effects_tex);
    sc_tex_free(&garbage_tex);
    for (i = 0; i < 3; ++i) sc_tex_free(&water_tex[i]);
    sc_tex_free(&checkpoint_tex);
    for (i = 0; i < 3; i++) { sc_tex_free(&coin_tex[i]); coin_tex_ok[i] = 0; }
    for (i = 0; i < UI_TEX_COUNT; i++) { sc_tex_free(&ui_tex[i]); ui_tex_ok[i] = 0; }
    level_loaded = 0;
}

static void load_level_assets(void)
{
    level_loaded = (load_level() == 0);
    if (!level_loaded) {
        const char *reason = startup_error ? startup_error : sc_level_error();
        log_line("supercow_boot.log", "level unavailable: %s",
                 reason[0] ? reason : "level initialization failed");
    }
}

#define ASET_NONE   0
#define ASET_MENU   1
#define ASET_INTRO  2
#define ASET_MAP    3
#define ASET_LEVEL  4
#define ASET_ENDING 5
static int asset_group = ASET_NONE;

static void trophies_assets_load(void)
{
    int i;
    load_menu_tex(&t_trophyback, "trophyback.4444", 0);
    for (i = 0; i < 13; i++) {
        char name[24];
        snprintf(name, sizeof(name), "tr%d.4444", i + 1);
        load_menu_tex(&t_tr[i], name, 0);
        snprintf(name, sizeof(name), "trglow%d.4444", i + 1);
        load_menu_tex(&t_trglow[i], name, 0);
    }
}

static void trophies_assets_free(void)
{
    int i;
    mtex_free(&t_trophyback);
    for (i = 0; i < 13; i++) {
        mtex_free(&t_tr[i]);
        mtex_free(&t_trglow[i]);
    }
}

/* In-game trophy presentation only shows the newly earned trophy; keeping
   the other 12 icons and the 128 KiB backdrop out of the level heap. */
static void trophyaward_assets_load(int index)
{
    int i;
    for (i = 0; i < 13; i++) {
        mtex_free(&t_tr[i]);
        mtex_free(&t_trglow[i]);
    }
    mtex_free(&t_trophyback);
    if (index >= 0 && index < 13) {
        char name[24];
        snprintf(name, sizeof(name), "tr%d.4444", index + 1);
        load_menu_tex(&t_tr[index], name, 0);
        snprintf(name, sizeof(name), "trglow%d.4444", index + 1);
        load_menu_tex(&t_trglow[index], name, 0);
    }
}

static void loading_assets_load(void)
{
    load_menu_tex(&t_loadscreen, "loadscreen.4444", 0);
    load_menu_tex(&t_loadbar, "loadbar.4444", 0);
    /* Never bind the legacy 256x48 texture to the GE. */
    if (t_loadbar.ok && (t_loadbar.tex.w != 256 || t_loadbar.tex.h != 64))
        mtex_free(&t_loadbar);
    sceKernelDcacheWritebackAll();
}

static void loading_assets_free(void)
{
    mtex_free(&t_loadscreen);
    mtex_free(&t_loadbar);
}

static void assets_free_current(void)
{
    switch (asset_group) {
    case ASET_MENU:   menu_assets_free(); break;
    case ASET_INTRO:  intro_assets_free(); break;
    case ASET_MAP:    map_assets_free(); break;
    case ASET_LEVEL:  free_level_assets(); break;
    case ASET_ENDING: ending_assets_free(); break;
    default: break;
    }
    asset_group = ASET_NONE;
}

static void assets_set(int g)
{
    if (g == asset_group) return;
    assets_free_current();
    switch (g) {
    case ASET_MENU:   menu_assets_load(); break;
    case ASET_INTRO:  intro_assets_load(); break;
    case ASET_MAP:    map_assets_load(); break;
    case ASET_LEVEL:  load_level_assets(); break;
    case ASET_ENDING: ending_assets_load(); break;
    default: break;
    }
    asset_group = g;
}

/* Pause menu and generic text page (trophies / hiscore / credits) state. */
static float splash_timer;
static int splash_page;
static int pause_cursor;
static int settings_cursor;
static SCScreenId settings_return;
static int trophy_cursor;             /* index into the trophy order list */
enum {
    LOAD_COLLECT, LOAD_PARSE, LOAD_BACKGROUND, LOAD_PLATFORMS, LOAD_SPRITES,
    LOAD_MODELS, LOAD_GAME, LOAD_GROUND, LOAD_OBJECTS = LOAD_GROUND + 5,
    LOAD_COW, LOAD_UI, LOAD_DONE
};
static int load_step;
static int level_fresh_load;          /* LEVEL entered via LOADING steps */
/* CreditsScreen (id 9): 5 s per card, then the last card fades in the
   happy-end splash and waits for a key. */
static int credits_card;
static int credits_pers_card = -1;
static int credits_from_ending;
static float credits_card_time;
static float credits_splash_time;
static float trophy_tip_time;         /* TrophyRoom 300 ms tooltip delay */
static int pause_task_shown;
static int text_page;                 /* 0 trophies, 1 hiscore, 2 credits */
static SCScreenId text_return_screen;

/* Match the frame insets at 480x272 and reserve 178 px for the diary. */
enum { MAP_LEFT = 11, MAP_TOP = 8, MAP_RIGHT = 302, MAP_BOTTOM = 264 };
/* The texture includes a decorative frame outside these texel bounds. */
static const float map_art_min = 42.0f / 512.0f;
static const float map_art_max = 470.0f / 512.0f;

static void map_camera_target(float *x, float *y)
{
    const SCLevelEntry *entry = &level_entries[map_cursor];
    float tx = (MAP_LEFT + MAP_RIGHT) * 0.5f - entry->map_x;
    float ty = (MAP_TOP + MAP_BOTTOM) * 0.5f - entry->map_y;
    *x = fmaxf(MAP_RIGHT - MAP_DRAW_SIZE * map_art_max,
               fminf(tx, MAP_LEFT - MAP_DRAW_SIZE * map_art_min));
    *y = fmaxf(MAP_BOTTOM - MAP_DRAW_SIZE * map_art_max,
               fminf(ty, MAP_TOP - MAP_DRAW_SIZE * map_art_min));
}

static int map_open_limit(void)
{
    int i = 0;
    while (i + 1 < level_entry_count && save_data.completed[i]) i++;
    return i;
}

static struct {
    unsigned int frames, peak, slow, peak_main_ticks, peak_audio_ticks, peak_wait_us;
    unsigned long long elapsed, work;
} level_perf;

static void enter_screen(SCScreenId id)
{
    /* While loading assets (and on the static task-intro screen) keep
       the main thread below the music decoder (0x18): the decoder then
       refills its PCM ring during the CPU-heavy loading steps instead of
       starving and dropping audio blocks. */
    sceKernelChangeThreadPriority(sceKernelGetThreadId(),
        (id == SC_SCREEN_LOADING || id == SC_SCREEN_TASKWIN) ? 0x20 : 0x14);
    if (screen_id == SC_SCREEN_LEVEL && level_perf.frames) {
        log_line("supercow_perf.log",
                 "build=%d level_index=%d exit=%s frames=%u fps=%.2f avg_work_us=%u peak_work_us=%u over_35ms=%u peak_main_ticks=%u peak_audio_ticks=%u peak_wait_us=%u",
                 BUILD_NUM, level_entry_index, screen_name(id), level_perf.frames,
                 level_perf.frames * 1000000.0 / level_perf.elapsed,
                 (unsigned int)(level_perf.work / level_perf.frames),
                 level_perf.peak, level_perf.slow, level_perf.peak_main_ticks,
                 level_perf.peak_audio_ticks, level_perf.peak_wait_us);
        memset(&level_perf, 0, sizeof(level_perf));
    }
    /* Last-committed breadcrumb for crash diagnosis (profiler builds):
       a hard freeze loses at most the current 300-frame window, and the
       flushed summary's last= field names the screen being entered. */
    SC_PROF_BREADCRUMB(screen_name(id));
    log_line("supercow_boot.log", "screen %s -> %s free=%d largest=%d",
             screen_name(screen_id), screen_name(id),
             sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize());
    /* PlayerProfile.b_fresh is only cleared when the intro finishes into
       the map (not when the same pages are opened from Info). */
    if (screen_id == SC_SCREEN_INTRO && id == SC_SCREEN_MAP && !save_data.intro_seen) {
        save_data.intro_seen = 1;
        save_write();
    }

    /* extras of the screen being left */
    switch (screen_id) {
    case SC_SCREEN_LEVEL:    ui_sfx_level_free(); break;
    case SC_SCREEN_TROPHIES:
        trophies_assets_free();
        stop_music();
        break;
    case SC_SCREEN_TROPHYAWARD:
        trophies_assets_free();
        break;
    case SC_SCREEN_LOADING:  loading_assets_free(); break;
    case SC_SCREEN_STATS:    stats_assets_free(); ui_sfx_stats_free(); break;
    case SC_SCREEN_GAMEOVER: gameover_assets_free(); break;
    case SC_SCREEN_COMIC:    comic_assets_free(); break;
    case SC_SCREEN_CREDITS:
        comic_assets_free();
        stop_music();
        mtex_free(&t_happy0);
        mtex_free(&t_happy1);
        ui_sfx_ending_free();
        /* Part of the menu set was released for the slideshow; drop the
           rest and make the next menu screen reload the full set. */
        assets_free_current();
        break;
    case SC_SCREEN_ENDING:   ui_sfx_ending_free(); break;
    default: break;
    }

    switch (id) {
    case SC_SCREEN_MENU:
    case SC_SCREEN_INFO:
    case SC_SCREEN_SPLASH:
    case SC_SCREEN_CREDITS:
    case SC_SCREEN_TEXT:     assets_set(ASET_MENU); break;
    case SC_SCREEN_TROPHIES:
        /* TrophyRoom owns the whole screen: release the menu set (and
           music) so the 13 icons + glow masks fit in the PSP heap. */
        stop_music();
        assets_free_current();
        asset_group = ASET_NONE;
        break;
    case SC_SCREEN_SETTINGS:
        /* From pause the level stays loaded (frozen backdrop, no
           reload/reset on return); from Info it sits on the menu. */
        assets_set(settings_return == SC_SCREEN_PAUSE ? ASET_LEVEL : ASET_MENU);
        break;
    case SC_SCREEN_INTRO:    assets_set(ASET_INTRO); break;
    case SC_SCREEN_MAP:      assets_set(ASET_MAP); break;
    case SC_SCREEN_LEVEL:
    case SC_SCREEN_STATS:
    case SC_SCREEN_COMIC:
    case SC_SCREEN_PAUSE:
    case SC_SCREEN_TROPHYAWARD:
    case SC_SCREEN_TASKWIN:
    case SC_SCREEN_GAMEOVER: assets_set(ASET_LEVEL); break;
    case SC_SCREEN_LOADING:
        /* Level payload is loaded stepwise by loading_update; just claim
           the LEVEL group (freeing the map) without loading anything. */
        assets_free_current();
        asset_group = ASET_LEVEL;
        break;
    case SC_SCREEN_ENDING:   assets_set(ASET_ENDING); break;
    }

    switch (id) {
    case SC_SCREEN_STATS:    stats_assets_load(); ui_sfx_stats_load(); break;
    case SC_SCREEN_GAMEOVER: gameover_assets_load(); break;
    case SC_SCREEN_CREDITS:
        credits_release_menu_assets();
        load_menu_tex(&t_happy0, "happyend0.4444", 0);
        load_menu_tex(&t_happy1, "happyend1.4444", 0);
        ui_sfx_ending_load();
        break;
    case SC_SCREEN_COMIC:    comic_assets_load(); break;
    case SC_SCREEN_TROPHIES: trophies_assets_load(); break;
    case SC_SCREEN_TROPHYAWARD:
        trophyaward_assets_load(trophies_first_pending());
        break;
    case SC_SCREEN_LOADING:  loading_assets_load(); break;
    default: break;
    }

    screen_id = id;
    screen_time = 0.0f;

    switch (id) {
    case SC_SCREEN_MENU:
    case SC_SCREEN_INFO:
        play_music(10); /* menu.ogg */
        break;
    case SC_SCREEN_INTRO:
        play_music(1); /* game2.ogg: intro music in the original */
        intro_page = 0;
        intro_anim = 0.0f;
        intro_select_page();
        break;
    case SC_SCREEN_MAP: {
        /* GameMap.gmActivate always starts on the current (next open)
           level, not on whatever the cursor was left at earlier. */
        map_cursor = map_open_limit();
        save_data.last_index = map_cursor;
        /* Restart the diary typewriter for this visit: screen_time resets
           to 0 here, so a stale diary_view_time from the previous map visit
           would make (screen_time - diary_view_time) negative and hide the
           text (notably after losing a life and clearing completion). */
        diary_view_stage = -1;
        diary_view_level = -1;
        diary_view_time = 0.0f;
        map_camera_target(&map_scroll_x, &map_scroll_y);
        map_move_held = 0;
        map_move_timer = 0.0f;
        play_music(7); /* map.ogg */
        break;
    }
    case SC_SCREEN_LEVEL:
        won_overlay_suppressed = 0;
        win_recorded = 0;
        task_banner_time = 0.0f;
        boss_banner_time = 0.0f;
        last_exit_open = game.exit_open;
        if (level_fresh_load) {
            level_fresh_load = 0;
            ui_sfx_level_load();
            play_sfx(SC_SFX_MAPOPENLEVEL);
        }
        save_data.last_index = level_entry_index;
        /* The level payload itself is loaded by assets_set(ASET_LEVEL)
           above; loading it again here doubled every level entry
           (~11.9 s and a heap leak per entry on PSP-1000 hardware). */
        break;
    case SC_SCREEN_STATS:
    case SC_SCREEN_GAMEOVER:
        won_overlay_suppressed = 1;
        break;
    case SC_SCREEN_COMIC:
        /* keep the level music; the original also layers ambient/voice here */
        break;
    case SC_SCREEN_ENDING:
        ending_timer = 0.0f;
        ending_exit_timer = 0.0f;
        ui_sfx_ending_load();
        play_music(9); /* credits.ogg */
        break;
    case SC_SCREEN_PAUSE:
        pause_cursor = 0;
        pause_task_shown = 0;
        break;   /* level music keeps playing under the pause panel */
    case SC_SCREEN_TEXT:
        break;   /* menu music already playing */
    case SC_SCREEN_SPLASH:
        splash_page = 0;
        splash_timer = 0.0f;
        break;   /* silent until the menu starts its music */
    case SC_SCREEN_SETTINGS:
        settings_cursor = 2;   /* Back is focused first (original) */
        break;
    case SC_SCREEN_TROPHIES:
        trophy_cursor = 0;
        trophy_tip_time = 0.0f;
        play_music(7); /* TrophiesScreeen.Activate: Sounds.map */
        break;
    case SC_SCREEN_LOADING:
        startup_error = NULL;
        load_step = LOAD_COLLECT;
        break;
    case SC_SCREEN_CREDITS:
        stop_music();
        credits_card = 0;
        credits_pers_card = -1;
        credits_card_time = 0.0f;
        credits_splash_time = 0.0f;
        play_music(9); /* CreditsScreen.Activate: Sounds.credits */
        break;
    case SC_SCREEN_TROPHYAWARD:
        won_overlay_suppressed = 1;
        break;   /* presentation state comes from screen_time/pending flags */
    case SC_SCREEN_TASKWIN:
        win_recorded = 0;
        hud_life0 = (float)game.health / SC_PLAYER_MAX_HEALTH;
        break;   /* static window over the freshly loaded level */
    }
    {
        unsigned int a_late = 0, a_under = 0, a_max = 0;
        unsigned int sfx_us, voice_us;
        sc_audio_start_stats(&sfx_us, &voice_us);
        sc_audio_get_stats(&a_late, &a_under, &a_max);
        log_line("supercow_boot.log",
                 "screen %s ready free=%d largest=%d heap_free=%d heap_used=%d au_late=%u au_under=%u au_max=%u au_wait_us=%u sfx_mix_us=%u voice_mix_us=%u",
                 screen_name(id), sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize(),
                 mallinfo().fordblks, mallinfo().uordblks, a_late, a_under, a_max, sc_audio_max_wait_us(),
                 sfx_us, voice_us);
    }
}

/* --- per-screen update ------------------------------------------------ */

static void menu_update(unsigned int pressed, int *running)
{
    if (pressed & PSP_CTRL_UP)   { menu_cursor = (menu_cursor + 3) % 4; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_DOWN) { menu_cursor = (menu_cursor + 1) % 4; play_sfx(SC_SFX_MENU); }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        switch (menu_cursor) {
        case 0: /* ИГРАТЬ */
            if (!save_data.intro_seen) {
                intro_target_map = 1;
                enter_screen(SCR_INTRO);
            } else {
                enter_screen(SCR_MAP);
            }
            break;
        case 1: /* НАГРАДЫ */
            enter_screen(SCR_TROPHIES);
            break;
        case 2:
            info_cursor = 0;
            enter_screen(SCR_INFO);
            break;
        case 3: /* ВЫХОД */
            save_write();
            *running = 0;
            break;
        }
    }
}

static void info_update(unsigned int pressed)
{
    if (pressed & PSP_CTRL_UP)   { info_cursor = (info_cursor + 4) % 5; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_DOWN) { info_cursor = (info_cursor + 1) % 5; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_CIRCLE) { play_sfx(SC_SFX_MENU); enter_screen(SCR_MENU); return; }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        switch (info_cursor) {
        case 0: /* ПРЕДИСЛОВИЕ */
            intro_target_map = 0;
            enter_screen(SCR_INTRO);
            break;
        case 1: /* НАСТРОЙКИ */
            settings_return = SC_SCREEN_INFO;
            enter_screen(SCR_SETTINGS);
            break;
        case 2: /* РЕКОРДЫ */
            text_page = 1;
            text_return_screen = SC_SCREEN_INFO;
            enter_screen(SCR_TEXT);
            break;
        case 3: /* РАЗРАБОТЧИКИ */
            credits_from_ending = 0;
            enter_screen(SCR_CREDITS);
            break;
        case 4: /* НАЗАД */
            enter_screen(SCR_MENU);
            break;
        default:
            break;
        }
    }
}

static void intro_update(unsigned int pressed, float dt)
{
    intro_anim += fminf(dt, 0.05f);
    if (intro_anim < 1.0f) return; /* INTRO_COMICS_APP_TIME: input locked */
    if (pressed & PSP_CTRL_START) {
        enter_screen(intro_target_map ? SC_SCREEN_MAP : SC_SCREEN_MENU);
        return;
    }
    if (pressed & PSP_CTRL_CIRCLE) {
        play_sfx(SC_SFX_MENU);
        enter_screen(intro_target_map ? SC_SCREEN_MAP : SC_SCREEN_MENU);
        return;
    }
    if (pressed & PSP_CTRL_CROSS) {
        if (intro_page < 4) {
            intro_page++;
            intro_anim = 0.0f;
            intro_select_page();
            play_sfx(SC_SFX_MENU);
        } else {
            enter_screen(intro_target_map ? SC_SCREEN_MAP : SC_SCREEN_MENU);
        }
        return;
    }
    if (pressed & PSP_CTRL_LEFT && intro_page > 0) {
        intro_page--;
        intro_anim = 0.0f;
        intro_select_page();
        play_sfx(SC_SFX_MENU);
    }
}

static void map_update(const SceCtrlData *pad, unsigned int pressed, float dt)
{
    int dir = 0, fire = 0, limit;
    if (pressed & PSP_CTRL_CIRCLE) {
        enter_screen(SCR_MENU);
        return;
    }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
        level_entry_index = map_cursor;
        save_data.last_index = map_cursor;
        save_write();
        enter_screen(SCR_LOADING);
        return;
    }
    if (pad->Buttons & PSP_CTRL_LEFT) dir = -1;
    else if (pad->Buttons & PSP_CTRL_RIGHT) dir = 1;
    limit = map_open_limit();
    if (dir == 0) {
        map_move_held = 0;
        map_move_timer = 0.0f;
    } else {
        if (map_move_held != dir) {
            fire = 1;
            map_move_timer = -0.35f;
            map_move_held = dir;
        }
        map_move_timer += dt;
        if (map_move_timer >= 0.0f) {
            fire = 1;
            map_move_timer = -0.18f;
        }
        if (fire) {
            int next = map_cursor + dir;
            if (next < 0) next = 0;
            if (next > limit) next = limit;
            if (next != map_cursor) {
                map_cursor = next;
                save_data.last_index = map_cursor;
            }
        }
    }
}

static void level_update(const SceCtrlData *pad, unsigned int pressed, float dt)
{
    int cross_down = ((pad->Buttons & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE)) != 0);
    int move_left  = ((pad->Buttons & PSP_CTRL_LEFT) != 0) || (pad->Lx < 80);
    int move_right = ((pad->Buttons & PSP_CTRL_RIGHT) != 0) || (pad->Lx > 175);
    int down = (pad->Buttons & PSP_CTRL_DOWN) != 0 || pad->Ly > 175;

    if (!level_loaded) {
        if (pressed & (PSP_CTRL_START | PSP_CTRL_CIRCLE | PSP_CTRL_CROSS))
            enter_screen(SCR_MAP);
        return;
    }
    bg_seconds += dt;
    pickup_ms += (unsigned int)(dt * 1000.0f + 0.5f);
    funny_text_update(dt);
    if (task_banner_time > 0.0f) task_banner_time -= dt;
    if (boss_banner_time > 0.0f) boss_banner_time -= dt;
    if (game.game_over) {
        /* Settings.PlayerGameOver: score is lost, lives reset, and the
           current stage restarts from its first level (maxlevel=0). */
        int stage_start = level_entry_index;
        int stage = level_entries[level_entry_index].map_stage;
        int i;
        while (stage_start > 0 &&
               level_entries[stage_start - 1].map_stage == stage)
            stage_start--;
        for (i = stage_start; i < level_entry_count; ++i) {
            if (level_entries[i].map_stage != stage) break;
            if (i < MAX_LEVEL_PATHS) save_data.completed[i] = 0;
        }
        save_data.total_score = 0;
        save_data.lives = SC_INITIAL_LIVES;
        map_cursor = stage_start;
        save_data.last_index = stage_start;
        save_write();
        enter_screen(SCR_GAMEOVER);
        return;
    }
    if (game.won) {
        sc_camera_follow(&level_camera, &game, dt, 0);
        apply_level_camera();
        if (!win_recorded) {
            int completeness;
            win_recorded = 1;
            win_banner_t0 = screen_time;
#ifdef SC_ENABLE_AUDIO
            sc_audio_sfx_load(SC_SFX_LEVELCOMPLETE);
#endif
            play_sfx(SC_SFX_LEVELCOMPLETE);
            completeness = stats_completeness();
            if (level_entry_index >= 0 && level_entry_index < MAX_LEVEL_PATHS) {
                save_data.completed[level_entry_index] = 1;
                if (completeness > save_data.completion[level_entry_index])
                    save_data.completion[level_entry_index] = (unsigned char)completeness;
            }
            /* Xbox GameVictory commits pickups and deaths together. */
            save_data.lives = game.lives;
            save_data.total_score += game.score;
            trophies_check_level_end();
            save_write();
        }
        if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
            /* menu-spec 3: win -> (trophy presentation) -> level stats
               -> (stage end) comic / map */
            if (trophies_first_pending() >= 0)
                enter_screen(SCR_TROPHYAWARD);
            else
                enter_screen(SCR_STATS);
        }
        return;
    }

    /* START opens the pause menu (original GameMenu); leaving the level
       back to the map and restarting live there now. */
    if (pressed & PSP_CTRL_START) {
        enter_screen(SC_SCREEN_PAUSE);
        return;
    }

    if (sc_camera_intro(&level_camera, &game, dt,
                        level_camera.intro_time > 0 && (pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE)))) {
        /* SuperCowGame boss encounter: the boss track replaces the level
           music until the boss dies. */
        if (!boss_music_active) {
            play_music(8); /* boss.ogg */
            boss_music_active = 1;
            boss_banner_time = 2.5f;
        }
        /* A button held to skip the close-up must not also trigger a jump. */
        game.jump_was_down = cross_down;
        apply_level_camera();
        return;
    }
    sc_game_update_ex(&game, &level, dt, move_left, move_right,
                      (pad->Buttons & PSP_CTRL_UP) != 0 || pad->Ly < 80,
                      down, cross_down, 0);
#ifdef SC_ENABLE_AUDIO
    if (game.sound_events & SC_EVENT_PRAISE) {
        char path[40];
        snprintf(path, sizeof(path), "audio/sounds/praise%d.ogg", game.praise_level);
        sc_audio_play_voice_file(path);
    }
    unsigned long long pending = game.sound_events & ~SC_EVENT_PRAISE;
    for (int id = 0; pending && id < SC_SFX_MENU; ++id, pending >>= 1)
        if (pending & 1) sc_audio_play_sfx((SCSfxId)id);
#endif
    if (game.life_event & SC_LIFE_EVENT_DEATH)
        funny_text_add(sstr(SC_STR_LOSELIFE), 30.0f, 25.0f, 4000.0f);
    if (game.life_event & SC_LIFE_EVENT_RESPAWN)
        funny_text_add(game.lives == 1 ? sstr(SC_STR_LASTLIFE)
                                       : sstr(SC_STR_ONEMORELIFE),
                       -30.0f, 25.0f, 4000.0f);
    if (game.exit_open && !last_exit_open && game.level_task != SC_TASK_NONE) {
        task_banner_time = 3.5f;
        task_banner_task = game.level_task;
    }
    last_exit_open = game.exit_open;
    if (boss_music_active) {
        int boss_alive = 0;
        for (int i = 0; i < sc_game_enemy_count(&game); ++i) {
            const SCGameEnemy *e = sc_game_enemy(&game, i);
            if (e->kind == SC_ENEMY_BOSS && e->alive) { boss_alive = 1; break; }
        }
        if (!boss_alive) {
            play_music(level.music > 5 ? 5 : level.music);
            boss_music_active = 0;
        }
    }
    if (cow_ok) {
        SCAnimationSlot pose = SC_ANIM_STAND;
        if (game.sound_events & ((SC_EVENT(HURT7) << 1) - SC_EVENT(HURT))) cow_shock_time = 0.5f;
        else cow_shock_time = fmaxf(0, cow_shock_time - dt);
        if (game.death_timer > 0) pose = game.death_fall ? SC_ANIM_FALL : SC_ANIM_DEATH;
        else if (cow_shock_time > 0) pose = SC_ANIM_SHOCK;
        else if (game.on_liana) pose = SC_ANIM_LIANA;
        else if (!game.on_ground) pose = game.vy > 0.0f ? SC_ANIM_JUMP : SC_ANIM_FALL;
        else if (fabsf(game.vx) > 1.0f) pose = SC_ANIM_WALK;
        else if (down && !move_left && !move_right) pose = SC_ANIM_LOOKDOWN;
        sc_character_update_depth_pose(&cow, pose, dt);
    }
    sc_camera_follow(&level_camera, &game, dt, down && !move_left && !move_right);
    apply_level_camera();
}

static void stats_update(unsigned int pressed)
{
    /* One row per frame at most, every 500 ms (StatsScreen menustattimer):
     * even if screen_time jumped (entry hitch), rows and their sounds
     * trickle in instead of exploding onto the panel at once.  Each
     * row's SFX is decoded just before it plays, so entering this
     * screen no longer stalls on eight ogg loads up front. */
    if (stats_rows_shown < 6 &&
        screen_time >= (float)(stats_rows_shown + 1) * 0.5f) {
        SCSfxId sfx = (SCSfxId)(SC_SFX_STATS0 + stats_rows_shown);
#ifdef SC_ENABLE_AUDIO
        sc_audio_sfx_load(sfx);
#endif
        play_sfx(sfx);
        stats_rows_shown++;
    }
    /* 100% completeness flourish (StatsScreen ExpSalute) */
    if (stats_salute_stage == 0 &&
        sc_salute_ready(stats_rows_shown, stats_completeness())) {
        stats_salute_start = screen_time;
#ifdef SC_ENABLE_AUDIO
        sc_audio_sfx_load(SC_SFX_EXPSALUTE1);
#endif
        play_sfx(SC_SFX_EXPSALUTE1);
        stats_salute_stage = 1;
    } else if (stats_salute_stage == 1 && screen_time - stats_salute_start >= 0.5f) {
#ifdef SC_ENABLE_AUDIO
        sc_audio_sfx_load(SC_SFX_EXPSALUTE2);
#endif
        play_sfx(SC_SFX_EXPSALUTE2);
        stats_salute_stage = 2;
    }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
        /* SuperCowGame / StatsScreen: the last level of every stage
           (including the final stage 10) leads to the stage comic;
           the stage-10 script is the finale before the happy-end splash. */
        if (is_stage_end(level_entry_index))
            enter_screen(SC_SCREEN_COMIC);
        else
            enter_screen(SC_SCREEN_MAP);
    }
}

static void comic_update(unsigned int pressed, float dt)
{
    int stage = level_entries[level_entry_index].map_stage - 1;
    int count = (stage >= 0 && stage < 10) ? comic_line_count[stage] : 0;
    int final = is_final_level();
    comic_anim += fminf(dt, 0.05f);

    if (count == 0) {
        enter_screen(final ? SC_SCREEN_ENDING : SC_SCREEN_MAP);
        return;
    }
    if ((pressed & PSP_CTRL_START) && !final) { /* skip (not in finale) */
        enter_screen(SC_SCREEN_MAP);
        return;
    }
#ifdef SC_ENABLE_AUDIO
    if (comic_anim > 0.35f && sc_audio_voice_finished()) pressed |= PSP_CTRL_CROSS;
#endif
    if (pressed & PSP_CTRL_CROSS) {
        if (comic_line_index + 1 >= count)
            enter_screen(final ? SC_SCREEN_ENDING : SC_SCREEN_MAP);
        else {
            comic_line_index++;
            comic_anim = 0.0f;
            comic_select_line();
        }
    }
}

static void gameover_update(unsigned int pressed)
{
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) enter_screen(SCR_MAP);
}

/* Pause menu (original GameMenu): resume / task / restart / back to map.
   The level simulation is frozen while this screen is active; resuming
   re-enters LEVEL on the same asset group (no reload). */
static void pause_update(unsigned int pressed)
{
    if (pressed & PSP_CTRL_UP)   { pause_cursor = (pause_cursor + 4) % 5; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_DOWN) { pause_cursor = (pause_cursor + 1) % 5; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_CIRCLE) { play_sfx(SC_SFX_MENU); enter_screen(SCR_LEVEL); return; }
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        switch (pause_cursor) {
        case 0: enter_screen(SCR_LEVEL); break;
        case 1: pause_task_shown = !pause_task_shown; break;
        case 2: settings_return = SC_SCREEN_PAUSE; enter_screen(SCR_SETTINGS); break;
        case 3:
            sc_game_reset(&game);
            game.lives = save_data.lives;
            funny_text_clear();
            reset_level_camera();
            enter_screen(SCR_LEVEL);
            break;
        default: enter_screen(SCR_MAP); break;
        }
    }
}

static void text_update(unsigned int pressed)
{
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        enter_screen(text_return_screen);
    }
}

/* --- Settings (GameSettingsMenu id15): Sound/Music sliders 0..10 --- */
static void settings_update(unsigned int pressed)
{
    unsigned char *vol;
    if (pressed & PSP_CTRL_UP)   { settings_cursor = (settings_cursor + 2) % 3; play_sfx(SC_SFX_MENU); }
    if (pressed & PSP_CTRL_DOWN) { settings_cursor = (settings_cursor + 1) % 3; play_sfx(SC_SFX_MENU); }
    if (settings_cursor == 2) {
        if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START | PSP_CTRL_CIRCLE)) {
            play_sfx(SC_SFX_MENU);
            save_write();
            enter_screen(settings_return);
            return;
        }
        return;
    }
    vol = (settings_cursor == 0) ? &save_data.sound_vol
                                 : &save_data.music_vol;
    if (pressed & PSP_CTRL_LEFT) {
        if (*vol > 0) (*vol)--;
        if (settings_cursor == 0) {
            sc_audio_set_sfx_volume(*vol);
            play_sfx(SC_SFX_MENU);   /* preview click, as in the original */
        } else {
            sc_audio_set_music_volume(*vol);
        }
    }
    if (pressed & PSP_CTRL_RIGHT) {
        if (*vol < 10) (*vol)++;
        if (settings_cursor == 0) {
            sc_audio_set_sfx_volume(*vol);
            play_sfx(SC_SFX_MENU);
        } else {
            sc_audio_set_music_volume(*vol);
        }
    }
    if (pressed & PSP_CTRL_CIRCLE) {
        play_sfx(SC_SFX_MENU);
        save_write();
        enter_screen(settings_return);
    }
}

/* --- Level loading (LoadingScreen id3 adapted to per-level loads) --- */
static void loading_fail(void)
{
    level_loaded = 0;
    if (!startup_error) startup_error = sc_level_error();
    enter_screen(SCR_LEVEL);   /* draw_load_error shows the reason */
}

static void loading_update(unsigned int pressed)
{
    (void)pressed;
    switch (load_step) {
    case LOAD_COLLECT: collect_levels(); break;
    case LOAD_PARSE:
        if (load_level_parse() != 0) { loading_fail(); return; }
        break;
    case LOAD_BACKGROUND: load_background_textures(); break;
    case LOAD_PLATFORMS: load_platform_textures_for_level(); break;
    case LOAD_SPRITES:
        load_level_sprites_for_current();
        classify_level_objects();
        break;
    case LOAD_MODELS: load_enemy_models(); break;
    case LOAD_GAME:
        if (load_level_finish() != 0) { loading_fail(); return; }
        break;
    case LOAD_OBJECTS: load_object_textures(); break;
    case LOAD_COW: load_cow(1); break;
    case LOAD_UI:
        load_ui_textures();
#ifdef SC_ENABLE_AUDIO
        /* Preload the level-open sting and the three praise voice clips
           during the loading screen so neither the first LEVEL transition
           nor the praise captions ever wait on Memory Stick I/O. */
        sc_audio_sfx_load(SC_SFX_MAPOPENLEVEL);
        sc_audio_voice_cache_load("audio/sounds/praise1.ogg");
        sc_audio_voice_cache_load("audio/sounds/praise2.ogg");
        sc_audio_voice_cache_load("audio/sounds/praise3.ogg");
#endif
        break;
    case LOAD_DONE:
        /* A complete bar has been presented after the last resource load. */
        level_loaded = 1;
        level_fresh_load = 1;
        enter_screen(game.bonus_level ? SCR_LEVEL : SCR_TASKWIN);
        return;
    default:
        /* One 128 KiB ground atlas per frame. */
        load_ground_texture(load_step - LOAD_GROUND);
        if (!ground_tex_ok[0]) {
            startup_error = "ground texture missing";
            loading_fail();
            return;
        }
        break;
    }
    load_step++;
}

/* --- Trophies (TrophiesScreeen id10) --- */
static const int trophy_order[13] = { 1, 8, 10, 6, 11, 4, 3, 5, 9, 0, 12, 2, 7 };
/* TrophyRoom layout: w,h @ x,y in 800x600 centred coords (y up). */
static const float trophy_layout[13][4] = {
    { 128, 64, 244.24f, 50.94f },   { 128, 128, -219.51f, 227.80f },
    { 64, 128, -68.12f, -153.78f }, { 128, 128, -87.44f, 105.16f },
    { 128, 128, -227.97f, 87.42f }, { 64, 128, 19.37f, 99.07f },
    { 128, 128, 190.97f, 203.97f }, { 128, 256, 98.92f, -121.87f },
    { 128, 128, -114.32f, 246.53f },{ 128, 128, 123.93f, 75.75f },
    { 64, 64, 41.98f, 238.41f },    { 128, 128, 342.87f, 230.81f },
    { 256, 256, -199.67f, -132.53f },
};

static void trophies_update(unsigned int pressed, float dt)
{
    int moved = 0;
    if (pressed & PSP_CTRL_LEFT) {
        trophy_cursor = (trophy_cursor + 12) % 13;
        play_sfx(SC_SFX_MENU);
        moved = 1;
    }
    if (pressed & PSP_CTRL_RIGHT) {
        trophy_cursor = (trophy_cursor + 1) % 13;
        play_sfx(SC_SFX_MENU);
        moved = 1;
    }
    /* TrophyRoom.AddTrophyTip: 300 ms before the balloon grows. */
    if (moved) trophy_tip_time = 0.0f;
    else trophy_tip_time += dt;
    if (pressed & (PSP_CTRL_CIRCLE | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        save_write();
        enter_screen(SCR_MENU);
    }
}

static int trophies_first_pending(void)
{
    int i;
    for (i = 0; i < 13; i++)
        if (save_data.trophies_pending[i]) return i;
    return -1;
}

static void trophies_check_level_end(void)
{
    /* Conditions from SuperCowGame.PhysicGame / CMonster.Punish /
       CMainHero.CheckForThrophyAfterLevel / CheckForWowFactor. */
    int i, stage = level_entries[level_entry_index].map_stage;
    const char *boss_name = NULL;
    int boss_alive = 0;
    /* calls trophy_award() below via the award helper in the screen layer */
    extern void trophy_award(int idx);
    for (i = 0; i < sc_game_enemy_count(&game); i++) {
        const SCGameEnemy *e = sc_game_enemy(&game, i);
        if (e->kind == SC_ENEMY_BOSS) {
            if (!boss_name) boss_name = e->name;
            if (e->alive) boss_alive = 1;
        }
    }
    /* Pig (4), goat (5), professor (12) each have their own trophy. */
    if (boss_name && !boss_alive) {
        if (!strcmp(boss_name, "boss_pig")) trophy_award(4);
        else if (!strcmp(boss_name, "goat")) trophy_award(5);
        else if (!strcmp(boss_name, "prof")) trophy_award(12);
    }
    /* Collection trophies only exist from stage 2 on (curlevelstage >= 1). */
    if (stage >= 2) {
        int all_coins = game.coin_total > 0 && game.coins >= game.coin_total &&
                        game.coins >= 30;
        int all_gems = game.gem_total > 0 && game.gems >= game.gem_total &&
                       game.gems >= 10;
        int all_monsters = game.monster_total > 0 &&
                           game.kills >= game.monster_total && game.kills >= 10;
        if (all_coins) trophy_award(1);
        if (all_gems) trophy_award(11);
        if (all_monsters) trophy_award(9);
        if (all_coins && all_gems && all_monsters) trophy_award(7);
        if (game.secrets >= 5) trophy_award(10);
    }
    if (!game.took_damage && game.kills >= 10) trophy_award(8);
    if (game.max_combo >= 5) trophy_award(3);
    else if (game.max_combo >= 3) trophy_award(0);
    if (save_data.total_score >= 100000) trophy_award(2);
    if (save_data.total_score >= 500000) trophy_award(6);
}

void trophy_award(int idx)
{
    if (!save_data.trophies[idx] && !save_data.trophies_pending[idx])
        save_data.trophies_pending[idx] = 1;
}

/* Trophy presentation over the frozen level (TrophyRoom ingame flow,
   simplified: grow 0.7 s, hold, press to continue). */
static void trophyaward_update(unsigned int pressed)
{
    int idx = trophies_first_pending();
    if (idx < 0) {
        enter_screen(SCR_STATS);
        return;
    }
    if ((pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START)) &&
        screen_time > 0.3f) {
        play_sfx(SC_SFX_MENU);
        save_data.trophies_pending[idx] = 0;
        save_data.trophies[idx] = 1;
        save_write();
        if (trophies_first_pending() >= 0) {
            trophyaward_assets_load(trophies_first_pending());
            screen_time = 0.0f;
        } else {
            enter_screen(SCR_STATS);
        }
    }
}

/* Credits slideshow (CreditsScreen id9): 5 s per card; the last card
   fades in the happy-end splash (camera flash at 4 s) and waits for a
   key, which returns to Help and Options (screen 4 + 22 on Xbox). */
static void credits_update(unsigned int pressed, float dt)
{
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START |
                   PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
        play_sfx(SC_SFX_MENU);
        if (credits_from_ending) {
            credits_from_ending = 0;
            enter_screen(SCR_MENU);
        } else {
            enter_screen(SCR_INFO);
        }
        return;
    }
    credits_card_time += dt;
    if (credits_card < credit_record_count) {
        if (credits_card_time >= 5.0f) {
            credits_card++;
            credits_card_time = 0.0f;
            if (credits_card >= credit_record_count) {
                if (credits_from_ending) {
                    /* Game-finished credits roll back to the main menu
                       (the happy-end splash already played before them). */
                    credits_from_ending = 0;
                    enter_screen(SCR_MENU);
                    return;
                }
                credits_splash_time = 0.001f;
            }
        }
    } else {
        float prev = credits_splash_time;
        if (credits_splash_time < 6.0f)
            credits_splash_time = fminf(6.0f, credits_splash_time + dt);
        if (prev < 4.0f && credits_splash_time >= 4.0f)
            play_sfx(SC_SFX_CAMERA);
    }
}

/* Level-start task window (StartMenu id18): stage/level, goal text. */
static void taskwin_update(unsigned int pressed)
{
    if (pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START)) {
        play_sfx(SC_SFX_MENU);
        enter_screen(SCR_LEVEL);
    }
}

static void ending_update(unsigned int pressed, float dt)
{
    float prev;
    if (ending_exit_timer > 0.0f) {
        /* StageCommics waits 900 ms after the final continue press, then
           the developers credits roll and finally return to the menu. */
        ending_exit_timer += dt;
        if (ending_exit_timer >= 0.9f) {
            ending_exit_timer = 0.0f;
            credits_from_ending = 1;
            enter_screen(SCR_CREDITS);
        }
        return;
    }
    prev = ending_timer;
    ending_timer += dt;
    if (prev < 4.0f && ending_timer >= 4.0f)
        play_sfx(SC_SFX_CAMERA); /* finale camera flash */
    if (!ending_happy0_released && ending_timer >= 4.5f) {
        mtex_free(&t_happy0);
        ending_happy0_released = 1;
    }
    if (ending_timer >= 5.0f &&
        (pressed & (PSP_CTRL_CROSS | PSP_CTRL_START)))
        ending_exit_timer = 0.001f;
}

/* SplashScreen (original screen ID 2): splash1, then splash2, ~1.6 s each. */
static void splash_update(unsigned int pressed, float dt)
{
    splash_timer += dt;
    if ((pressed & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START)) ||
        splash_timer >= 1.6f) {
        splash_page++;
        splash_timer = 0.0f;
        if (splash_page == 1 && !t_splash2.ok) splash_page = 2;
        if (splash_page >= 2) enter_screen(SCR_MENU);
    }
}

/* --- per-screen drawing ---------------------------------------------- */

/* MenuWindow dropdown slide (400 ms, ease-out quadratic; SCGlobals.menuSpeed). */
static float menu_slide_offset(void)
{
    float t = screen_time / 0.4f;
    float k;
    if (t >= 1.0f) return 0.0f;
    if (t < 0.0f) t = 0.0f;
    k = 1.0f - t;
    return -110.0f * k * k;
}

/* Animated forest backdrop shared by menu/info and the MenuWindow
   overlays (settings, text pages) opened from them. */
static void draw_menu_background(void)
{
    if (t_animback0.ok) {
        MTex forest = t_animback0;
        float sky_offset = fmodf(screen_time * 0.008f, 1.0f);
        /* Older packages stored 272 rows, but the GE needs a power-of-two height. */
        if (forest.tex.h == 272) forest.tex.h = 256;
        sceGuTexWrap(GU_REPEAT, GU_CLAMP);
        mtex_draw(&t_sky, 0, 0, SCR_WIDTH, SCR_HEIGHT,
                  sky_offset, 0, 1 + sky_offset, 1, 0xFFFFFFFF);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        mtex_draw(&forest, 0, 0, SCR_WIDTH, SCR_HEIGHT, 0, 0, 1, 1, 0xFFFFFFFF);
    } else {
        mtex_draw(&t_sky, 0, 0, 480, 272, 0, 0, 1, 1, 0xFFFFFFFF);
        mtex_draw(&t_water, 0, 180, 480, 272, 0, 0, 1, 1, 0xC0FFFFFF);
    }
}

static void draw_menu_screen(int info)
{
    const char *labels[5];
    int cursor = info ? info_cursor : menu_cursor;
    int count = info ? 5 : 4;
    int i;
    float slide = menu_slide_offset();
    float row_height = info ? 30.0f : 32.0f;
    float panel_top = 24.0f + slide;
    float panel_bottom = panel_top + 16.0f + count * row_height;
    /* Frame rect inset so the centred corner/plank tiles (half a tile
       outside the rect) stay on screen; text centres on the frame. */
    const float panel_x0 = 266.0f, panel_x1 = 458.0f;
    const float panel_cx = (panel_x0 + panel_x1) * 0.5f;
    if (info) {
        labels[0] = sstr(SC_STR_INTRODUCTION);
        labels[1] = sstr(SC_STR_OPTIONS);
        labels[2] = sstr(SC_STR_HISCORE);
        labels[3] = sstr(SC_STR_CREDITS);
        labels[4] = sstr(SC_STR_BACK);
    } else {
        labels[0] = sstr(SC_STR_NEW_GAME);
        labels[1] = sstr(SC_STR_TROPHY);
        labels[2] = "ПОМОЩЬ И НАСТРОЙКИ";
        labels[3] = sstr(SC_STR_EXIT);
    }

    draw_menu_background();

    if (cow_ok) {
        /* MenuScreen heroMenu: sitting cow with banjo left of the
           window, side-on to the right (original zrot_delta(160)
           pose; cow_banjo clip in the WALK slot by load_cow(0)).
           Framing matches the original: hero centre ~160px, feet
           ~208px on the 480x272 frame. */
        float save_cam_x = cam_x, save_cam_y = cam_y, save_zoom = cam_zoom;
        float save_gx = game.x, save_gy = game.y, save_vx = game.vx, save_vy = game.vy;
        int save_facing = game.facing;
        cam_zoom = 29.0f;
        game.x = 0.0f; game.y = 0.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.facing = 1;
        cam_x = -(160.0f - 240.0f) / cam_zoom;
        cam_y = (208.0f - 136.0f) / cam_zoom;
        /* Play the banjo clip (2.1 s loop: body sits still, hands
           strum/fret).  draw_banjo() tracks the hands, so the prop
           stays in them while the clip plays.  Advance by real dt
           (screen_time delta), clamped against hitches. */
        {
            static float anim_last = -1.0f;
            float adt = (anim_last >= 0.0f) ? screen_time - anim_last : 0.0f;
            anim_last = screen_time;
            if (adt < 0.0f || adt > 0.05f) adt = 0.05f;
            sc_character_update_animation(&cow, SC_ANIM_WALK, adt);
        }
        draw_cow_yaw(MENU_YAW_CA, MENU_YAW_SA);
        draw_banjo();
        cam_x = save_cam_x; cam_y = save_cam_y; cam_zoom = save_zoom;
        game.x = save_gx; game.y = save_gy; game.vx = save_vx; game.vy = save_vy;
        game.facing = save_facing;
    }

    /* Wooden panel upper-right (original MenuScreen window): unified
       panel fill + frame, selected row gold on the highlight pill. */
    ui_panel(&t_menutex, panel_x0, panel_top, panel_x1, panel_bottom);
    for (i = 0; i < count; i++) {
        const float max_width = panel_x1 - panel_x0 - 38;
        float y = panel_top + 8.0f + i * row_height;
        float size = 24.0f;
        float label_width = font_text_width(labels[i], size);
        float text_y;
        int selected = i == cursor;
        if (label_width > max_width) size *= max_width / label_width;
        text_y = y + (row_height - size) * 0.5f;
        ui_menu_row(labels[i], panel_cx, text_y, size, selected,
                    panel_x0 + 14.0f, panel_x1 - 14.0f,
                    y + 1.0f, y + row_height - 1.0f);
    }
}

static void draw_intro_screen(void)
{
    /* Per-page appearance (intro_anim resets on every page change):
       art, caption box and text fade together instead of the text
       popping in over a still-fading picture.  Caption type is sized
       for the PSP panel: 13px with 17px leading (was 10.5/tight). */
    float fade = intro_anim < 1.0f ? intro_anim : 1.0f;
    unsigned int alpha = ((unsigned int)(fade * 255.0f) << 24) | 0x00FFFFFFu;
    char line[64];
    mtex_draw(&t_intro_bg, 0, 0, 480, 272, 0, 0, 1, 1, 0xFFFFFFFF);
    mtex_draw(&intro_pages[intro_page], 124, 20, 356, 252, 0, 0, 1, 1, alpha);
    draw_wood_frame(&t_frame_tex, 118, 14, 362, 258);
    snprintf(line, sizeof(line), "%s %d/5", sstr(SC_STR_INTRONAME), intro_page + 1);
    draw_flat_rect(124, 19, 356, 40, ABGR(46, 30, 16, (int)(210 * fade)));
    font_draw_line(line, 241, 23, 14.0f, ABGR(24,14,6,(int)(fade*255)), 1);
    font_draw_line(line, 240, 22, 14.0f, ABGR(255, 208, 112, (int)(fade * 255.0f)), 1);
    draw_flat_rect(124, 178, 356, 254, ABGR(46, 30, 16, (int)(215.0f * fade)));
    const char *caption = sstr(SC_STR_INTRO1 + intro_page);
    float size = intro_caption_size[intro_page];
    font_draw_ex(caption, 132, 183, 216, size,
                 ABGR(246, 236, 216, (int)(fade * 255)), 0, size + 2);
    const char *hint = "X - далее   < - назад   START - пропустить";
    ui_label(hint, 240, 237, font_fit(hint, 11, 212), UI_MUTED, 1);
}

static void draw_map_screen(float dt)
{
    const SCLevelEntry *entry = &level_entries[map_cursor];
    int limit = map_open_limit();
    int max_stage = level_entries[limit].map_stage;
    float tx, ty, sx, sy;
    float step = fminf(1.0f, dt * 8.0f);
    char line[64];
    int i;

    map_camera_target(&tx, &ty);
    map_scroll_x += (tx - map_scroll_x) * step;
    map_scroll_y += (ty - map_scroll_y) * step;
    sx = map_scroll_x;
    sy = map_scroll_y;

    draw_flat_rect(0, 0, SCR_WIDTH, SCR_HEIGHT, ABGR(52, 33, 17, 255));
    sceGuScissor(MAP_LEFT, MAP_TOP, MAP_RIGHT - MAP_LEFT, MAP_BOTTOM - MAP_TOP);
    mtex_draw(&t_megamap, sx, sy, sx + MAP_DRAW_SIZE, sy + MAP_DRAW_SIZE,
              0, 0, 1, 1, 0xFFFFFFFF);

    for (i = 0; i < map_stage_count; i++) {
        float x = sx + (512.0f + map_stage_pos[i][0]) * map_units_to_pixels;
        float y = sy + (512.0f - map_stage_pos[i][1]) * map_units_to_pixels;
        /* Node i carries the head of stage i+1 (node 0: the START oval);
           gmDrawStages reveals it while i <= maxlevelstage, the 0-based
           furthest open stage.  map_stage is 1-based, hence i < max_stage:
           with <= the next stage's head (e.g. the sheep on stage 1-2)
           leaked in one stage early. */
        const MTex *mark = i < max_stage ? &t_mapmark[i] : &t_mapquestion;
        if (i < max_stage)
            mtex_draw(mark, x - 24, y - 18, x + 24, y + 18, 0, 0, 1, 1, 0xFFFFFFFF);
        else
            mtex_draw(mark, x - 19, y - 15, x + 19, y + 15, 0, 0, 1, 1, 0xFFFFFFFF);
    }
    for (i = 0; i < level_entry_count; i++) {
        float x = sx + level_entries[i].map_x;
        float y = sy + level_entries[i].map_y;
        unsigned int color = i <= limit ? 0xFFFFFFFF : ABGR(186, 190, 185, 140);
        if (i == map_cursor) continue;
        mtex_draw(&t_maplevelmark, x - 8, y - 7, x + 8, y + 7, 0, 0, 1, 1, color);
    }
    {
        float x = sx + entry->map_x;
        float y = sy + entry->map_y;
        mtex_draw(&t_levelmark, x - 15, y - 12, x + 15, y + 12,
                  0, 0, 1, 1, 0xFFFFFFFF);
        mtex_draw(&t_maplevelmark, x - 12, y - 12, x + 12, y + 12,
                  0, 0, 1, 1, 0xFFFFFFFF);
    }
    sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);

    /* The transparent opening spans x20..554, y18..632 in 563x650. */
    if (t_mapframe.ok)
        mtex_draw(&t_mapframe, 0, 0, MAP_RIGHT * (563.0f / 555.0f), SCR_HEIGHT,
                  0, 0, 1, 1, 0xFFFFFFFF);

    /* Right HUD column (gamemap/hud.jpg): night picture, diary notebook,
       points/stage strip and the START pill (MapArtefacts.maDraw layout). */
    if (t_maphud.ok)
        mtex_draw(&t_maphud, MAP_RIGHT, 0, SCR_WIDTH, SCR_HEIGHT,
                  0, 0, 1, 1, 0xFFFFFFFF);
    else
        draw_flat_rect(MAP_RIGHT, 0, SCR_WIDTH, SCR_HEIGHT, ABGR(226, 205, 160, 255));

    /* animated night picture in the hud top box (150 ms/frame) */
    {
        int nf = ((int)(screen_time * 1000.0f / 150.0f)) % 12;
        if (nf < 0) nf = 0;
        if (t_night[nf].ok)
            /* Inner edges of the wood frame in the 305 x 650 HUD artwork. */
            mtex_draw(&t_night[nf], MAP_RIGHT + 5, 6, SCR_WIDTH - 10, 68,
                      0, 0, 1, 1, 0xFFFFFFFF);
    }

    /* diary entry with the original typewriter reveal (66 ms/char, pauses
       after '.' and ','; already-completed levels show the full text) */
    {
        const char *dtxt = diary_text_for(entry->map_stage, entry->map_level_no);
        int len = (int)strlen(dtxt), shown = len;
        float diary_size = font_box_size(dtxt, 137, 120, 16, 1);
        float text_h = font_wrap_lines(dtxt, 137, diary_size) * (diary_size + 1) - 1;
        float ty = 75 + (120 - text_h) * 0.5f;
        if (entry->map_stage != diary_view_stage ||
            entry->map_level_no != diary_view_level) {
            diary_view_stage = entry->map_stage;
            diary_view_level = entry->map_level_no;
            diary_view_time = screen_time;
        }
        if (!save_data.completed[map_cursor]) {
            float el = (screen_time - diary_view_time) * 1000.0f, tacc = 0.0f;
            const char *p = dtxt;
            shown = 0;
            /* Step by UTF-8 codepoint, not byte: the original advances
               66 ms per C# char, 2-byte Cyrillic otherwise typed at half
               speed and could be cut mid-glyph. */
            while (*p) {
                const char *next = p;
                int cp = sc_decode(&next);
                if (!cp) break;
                tacc += 66.0f;
                if (tacc > el) break;
                shown = (int)(next - dtxt);
                if (cp == '.') tacc += 200.0f;
                else if (cp == ',') tacc += 150.0f;
                p = next;
            }
        }
        font_draw_visible(dtxt, dtxt + shown, 330, ty, 137, diary_size,
                          ABGR(70, 40, 12, 255), 0, diary_size + 1);
    }

    /* points / stage strip */
    {
        /* GameMap.gmDraw: "Level N (completedPercents[level]%)" is the
           best completeness of this level, not the stage progress. */
        int pct = (map_cursor >= 0 && map_cursor < MAX_LEVEL_PATHS)
                  ? save_data.completion[map_cursor] : 0;
        if (pct > 100) pct = 100;
        /* The recessed strip in hud.png spans y=209..231 on PSP.
           Two 12 px lines use the full strip height while staying off
           the bevel; on a real PSP screen the old 10 px text was tiny. */
        const float left = 316, right = 464, size = 12;
        const float heading_y = 208.5f, value_y = 219.0f;
        font_draw_line("Очки:", left, heading_y, size, UI_GOLD, 0);
        snprintf(line, sizeof(line), "%d", save_data.total_score);
        font_draw_line(line, left, value_y, font_fit(line, size, 50), UI_WHITE, 0);
        snprintf(line, sizeof(line), "%s %d", sstr(SC_STR_STAGE), entry->map_stage);
        font_draw_line(line, right, heading_y, font_fit(line, size, 100), UI_GOLD, 2);
        snprintf(line, sizeof(line), "%s %d (%d%%)", sstr(SC_STR_LEVEL),
                 entry->map_level_no, pct);
        font_draw_line(line, right, value_y, font_fit(line, size, 100), UI_WHITE, 2);
    }

    /* Centre the caption on the green button in the HUD artwork. */
    font_draw_line(sstr(SC_STR_START), 392, 243, 19, ABGR(40, 30, 20, 255), 1);
    font_draw_line(sstr(SC_STR_START), 391, 242, 19, UI_GOLD, 1);

    if (t_button_back.ok)
        mtex_draw(&t_button_back, 11, 222, 53, 258, 0, 0, 1, 1, 0xFFFFFFFF);
}

static int stats_completeness(void)
{
    /* SuperCowGame.GameVictory: one combined ratio, not an average. */
    int found = game.coins + game.gems + game.kills + game.secrets;
    int total = game.coin_total + game.gem_total + game.monster_total + game.secret_total;
    int pct;
    if (total <= 0) return 0;
    pct = (int)(100.0f * (float)found / (float)total);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

/* Monster-row icon: the snail itself as a 3D model (the original
 * StatsScreen draws the 3D monster, not a flat picture of it).
 * Rendered painter-style with the depth test off: draw_enemy_mesh
 * cannot be reused here because its depth range clips against the
 * level geometry already in the depth buffer (that left only a
 * mangled fragment of the model visible).  character->corners is
 * already painter-sorted by sc_character_update_animation.  Returns
 * 0 when the model is unavailable (caller falls back to the icon
 * texture). */
static int draw_stats_snail_icon(float cx, float feet_y, float box_w, float box_h)
{
    int idx = enemy_model_index("snail");
    EnemyModel *model;
    const SCCharacter *character;
    const SCTex *texture;
    TVertex *batch;
    float scale;
    int count, i;
    if (idx < 0) return 0;
    model = &enemy_models[idx];
    character = &model->character;
    texture = &model->tex;
    if (!model->tex_ok || character->num_faces <= 0 ||
        model->width <= 0.01f || model->height <= 0.01f) return 0;
    sc_character_update_animation(&model->character, SC_ANIM_STAND, 0.0f);
    count = character->num_faces * 3;
    if (count <= 0 || count > MAX_TVERTS) return 0;
    batch = (TVertex *)sceGuGetMemory((unsigned int)count * sizeof(*batch));
    if (!batch) return 0;
    scale = fminf(box_w / model->width, box_h / model->height);
    for (i = 0; i < count; i++) {
        const SCCharVertex *src = &character->corners[i];
        batch[i].u = fminf(1.0f, fmaxf(0.0f, src->u));
        batch[i].v = fminf(1.0f, fmaxf(0.0f, src->v));
        batch[i].x = cx - (src->y - model->center) * scale;
        batch[i].y = feet_y - (src->z - model->floor) * scale;
        batch[i].z = 0.0f;
    }
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(texture->psm, 0, 0, texture->swizzled ? GU_TRUE : GU_FALSE);
    sceGuTexImage(0, texture->w, texture->h, texture->bufw, texture->data);
    sceKernelDcacheWritebackRange(batch, (unsigned int)count * sizeof(*batch));
    sceGumDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    count, 0, batch);
    sceGuDisable(GU_TEXTURE_2D);
    return 1;
}

/* Two bounded bursts behind the panel. Rotate one unit vector by
   15 degrees per spark instead of evaluating 24 pairs of trig functions. */
static void draw_stats_salute(float elapsed)
{
    static const unsigned colors[] = { 0x0053d9ff, 0x00ffdf58, 0x00af69ff, 0x008aff89 };
    FXBatch b = {0};
    for (int side = 0; side < 2; ++side) {
        int cycle = 0;
        float t = sc_salute_age(elapsed, side, &cycle);
        if (t < 0 || t >= 1.0f) continue;
        int k = cycle * 2 + side;
        float cx = side ? 426 : 54, cy = 68 + (k * 53 % 115);
        float fade = 1 - t, radius = 52 * t * (2 - t);
        float ux = 1, uy = 0;
        unsigned tint = colors[k & 3] | ((unsigned)(255 * fade) << 24);
        if (t < 0.18f)
            fx_star(&b, cx, cy, 13 * (1 - t / 0.18f), 0xffffffff);
        for (int j = 0; j < 24; ++j) {
            float speed = (j & 1) ? 0.64f : 1.0f;
            float x = cx + ux * radius * speed;
            float y = cy + uy * radius * speed + 32 * t * t;
            float tail = (2 + 9 * fade) * speed;
            fx_line(&b, x, y, -ux * tail, -uy * tail - 6 * t, 0.85f, tint);
            fx_star(&b, x, y, 0.7f + 1.7f * fade, ABGR(255,244,205,255 * fade));
            float next = ux * 0.965926f - uy * 0.258819f;
            uy = ux * 0.258819f + uy * 0.965926f;
            ux = next;
        }
    }
    if (!b.n) return;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xffffff);
    sceKernelDcacheWritebackRange(b.v, b.n * sizeof(CVertex));
    sceGumDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                    b.n, 0, b.v);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDisable(GU_BLEND);
}

static void draw_stats_screen(void)
{
    /* Rows are revealed by stats_update (one per 500 ms, at most one per
     * frame), not straight from screen_time: a hitch (asset load on
     * entry) must not dump every row - and every row sound - at once. */
    int rows = stats_rows_shown;
    char line[64];
    if (rows > 6) rows = 6;

    ui_dim(150);
    if (stats_salute_stage) draw_stats_salute(screen_time - stats_salute_start);
    ui_panel(&t_frame_tex, 108, 36, 372, 236);
    ui_title(sstr(SC_STR_STATS), 240, 48, 17.0f);
    /* One label column (x=162, after the icon column) for every row;
       values right-aligned in gold.  Icons are 20px tall on a 21px
       step so neighbouring rows no longer overlap. */
    if (rows >= 1) {
        ui_label(sstr(SC_STR_YOURSCORE), 162, 78, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d", game.score);
        ui_label(line, 350, 78, 13.0f, UI_GOLD, 2);
    }
    if (rows >= 2) {
        mtex_draw(&t_icon_coin, 130, 96, 150, 116, 0, 0, 1, 1, 0xFFFFFFFF);
        ui_label(sstr(SC_STR_COINSTAT), 162, 100, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d / %d", game.coins, game.coin_total);
        ui_label(line, 350, 100, 13.0f, UI_GOLD, 2);
    }
    if (rows >= 3) {
        mtex_draw(&t_icon_gem, 130, 117, 150, 137, 0, 0, 1, 1, 0xFFFFFFFF);
        ui_label(sstr(SC_STR_GEMSTAT), 162, 121, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d / %d", game.gems, game.gem_total);
        ui_label(line, 350, 121, 13.0f, UI_GOLD, 2);
    }
    if (rows >= 4) {
        /* The snail itself (3D model in a wider box, it is a wide/low
           creature); flat shell texture only as a last resort. */
        if (!draw_stats_snail_icon(140.0f, 158.0f, 32.0f, 20.0f))
            mtex_draw(&t_icon_monster, 130, 138, 150, 158, 0, 0, 1, 1, 0xFFFFFFFF);
        ui_label(sstr(SC_STR_MONSTERSTAT), 162, 142, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d / %d", game.kills, game.monster_total);
        ui_label(line, 350, 142, 13.0f, UI_GOLD, 2);
    }
    if (rows >= 5) {
        mtex_draw(&t_maglass, 130, 159, 150, 179, 0, 0, 1, 1, 0xFFFFFFFF);
        ui_label(sstr(SC_STR_SECRETSTAT), 162, 163, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d / %d", game.secrets, game.secret_total);
        ui_label(line, 350, 163, 13.0f, UI_GOLD, 2);
    }
    if (rows >= 6) {
        ui_label(sstr(SC_STR_COMPLETENESS), 162, 184, 14.0f, UI_TEXT, 0);
        snprintf(line, sizeof(line), "%d%%", stats_completeness());
        float size = stats_salute_stage ?
            15.0f + 1.5f * sinf(6.0f * (screen_time - stats_salute_start)) : 13.0f;
        ui_label(line, 350, 184, size, UI_GOLD, 2);
    }
    if (rows >= 6 && screen_time >= 3.5f) {
        /* Highlight pill instead of the button texture: t_button is
           never loaded on this screen, so the texture drew nothing
           and only the bare caption showed. */
        const char *cont = sstr(SC_STR_CONTINUE);
        float tw = font_text_width(cont, 12.0f);
        ui_menu_row(cont, 240, 206, 14.0f, 1,
                    240.0f - tw * 0.5f - 18.0f, 240.0f + tw * 0.5f + 18.0f,
                    202.0f, 224.0f);
    }
}

static void draw_gameover_screen(void)
{
    ui_dim(150);
    ui_panel(&t_frame_tex, 110, 63, 370, 209);
    ui_title(sstr(SC_STR_GAMEOVER), 240, 84, 20.0f);
    ui_label(sstr(SC_STR_DONTBESAD), 240, 114, 12.0f, UI_TEXT, 1);
    ui_wrap(sstr(SC_STR_LOSELASTLIFE), 240, 134, 226, 13.0f, UI_TEXT, 1, 15.0f);
    ui_hint("X - на карту", 181);
}

static void draw_level_screen(unsigned int frame);

/* Frozen level backdrop + pause panel. */
static void draw_pause_screen(unsigned int frame)
{
    const char *labels[5];
    int i, t;
    labels[0] = sstr(SC_STR_CONTINUE);
    labels[1] = sstr(SC_STR_TASKTITLE);
    labels[2] = sstr(SC_STR_OPTIONS);
    labels[3] = sstr(SC_STR_RESTART);
    labels[4] = "На карту";

    {
        float slide = menu_slide_offset();
        float top = 36.0f + slide, bot = top + (pause_task_shown ? 200 : 158);
        draw_level_screen(frame);
        ui_dim(150);
        ui_panel(NULL, 112, top, 368, bot);
        ui_title("ПАУЗА", 240, top + 10, 16.0f);
        for (i = 0; i < 5; i++) {
            float y = top + 38.0f + (float)i * 21.0f;
            ui_menu_row(labels[i], 240, y, 15.0f, i == pause_cursor,
                        134.0f, 346.0f, y - 3.0f, y + 16.0f);
        }
        if (pause_task_shown) {
            t = game.level_task;
            if (t < 0 || t > 5) t = 0;
            const char *task = sstr(SC_STR_TASK1 + t);
            float size = font_box_size(task, 220, 38, 14, 2);
            draw_flat_rect(134, top + 147, 346, top + 148, UI_PANEL_HI);
            ui_wrap(task, 240, top + 153, 220, size, UI_TEXT, 1, size + 2);
        }
    }
}

/* Generic text page: trophies (0), hiscore (1), credits (2). */
static void draw_text_screen(void)
{
    char line[96];
    float y;
    int i, s;
    int levels_done = 0;

    for (i = 0; i < level_entry_count; i++)
        if (i < MAX_LEVEL_PATHS && save_data.completed[i]) levels_done++;

    draw_menu_background();
    /* Filled panel: the bare frame left white text on the bright
       sky/water backdrop, unreadable in the middle rows. */
    ui_panel(&t_menutex, 56, 26, 424, 246);
    ui_title(text_page == 0 ? sstr(SC_STR_TROPHY) :
             text_page == 1 ? sstr(SC_STR_HISCORE) : sstr(SC_STR_CREDITS),
             240, 38, 17.0f);

    if (text_page == 0) {
        int stages_done = 0;
        for (s = 1; s <= 10; s++) {
            for (i = 0; i < level_entry_count; i++)
                if (level_entries[i].map_stage == s && save_data.completed[i]) {
                    stages_done++;
                    break;
                }
        }
        snprintf(line, sizeof(line), "Стадий пройдено: %d / 10", stages_done);
        font_draw_line(line, 92, 66, 12.0f, UI_GOLD, 0);
        snprintf(line, sizeof(line), "Общий счёт: %d", save_data.total_score);
        font_draw_line(line, 388, 66, 12.0f, UI_GOLD, 2);
        y = 88.0f;
        for (s = 1; s <= 10; s++, y += 13.0f) {
            int done = 0;
            for (i = 0; i < level_entry_count; i++)
                if (level_entries[i].map_stage == s && save_data.completed[i]) {
                    done = 1;
                    break;
                }
            snprintf(line, sizeof(line), "Этап %d", s);
            font_draw_line(line, 120, y, 11.0f, UI_TEXT, 0);
            font_draw_line(done ? "OK" : "--", 360, y, 11.0f,
                           done ? UI_GOLD : UI_MUTED, 2);
        }
    } else if (text_page == 1) {
        y = 92.0f;
        snprintf(line, sizeof(line), "Общий счёт: %d", save_data.total_score);
        font_draw_line(line, 240, y, 14.0f, UI_GOLD, 1);
        y += 26.0f;
        snprintf(line, sizeof(line), "Пройдено уровней: %d", levels_done);
        font_draw_line(line, 240, y, 13.0f, UI_TEXT, 1);
        y += 34.0f;
        font_draw("Счёт складывается из очков\nвсех завершённых уровней.", 240, y, 220,
                  11.0f, UI_MUTED, 1);
    } else {
        char build_label[32];
        snprintf(build_label, sizeof(build_label), "BUILD %d", BUILD_NUM);
        static const char * const credits[] = {
            "SuperCow", "", "Nevosoft", "",
            "Порт на PSP", "", "", "Спасибо за игру!"
        };
        /* BUILD_NUM is stamped by the build script; never hardcode it
           here (the credits screen once kept saying BUILD 67). */
        y = 84.0f;
        for (i = 0; i < 8; i++, y += 16.0f)
            font_draw_line(i == 5 ? build_label : credits[i], 240, y, 13.0f, UI_TEXT, 1);
    }
    ui_hint("O - назад", 220);
}

/* --- Settings / trophies / award / loading / credits drawing --- */
/* Move controls and their frame together during the entrance animation. */
static void draw_settings_screen(unsigned int frame)
{
    float slide = menu_slide_offset();
    /* MenuWindow overlay: over the frozen level when opened from the
       pause menu (the level group stays loaded then), over the menu
       forest when opened from Info.  The filled panel keeps the text
       readable over either backdrop. */
    if (settings_return == SC_SCREEN_PAUSE) {
        draw_level_screen(frame);
        ui_dim(150);
    } else {
        draw_menu_background();
    }
    ui_panel(&t_menutex, 90, 43 + slide, 390, 229 + slide);
    ui_title(sstr(SC_STR_OPTIONS), 240, 56 + slide, 19);
    {
        int vals[2];
        const char *names[2];
        int i;
        vals[0] = save_data.sound_vol;
        vals[1] = save_data.music_vol;
        names[0] = sstr(SC_STR_SFXVOLUME);
        names[1] = sstr(SC_STR_MUSICVOLUME);
        for (i = 0; i < 2; i++) {
            float y = 88 + slide + i * 46;
            unsigned int col = (i == settings_cursor) ? UI_GOLD : UI_TEXT;
            char num[8];
            ui_label(names[i], 240, y, 15, col, 1);
            /* slider track 140..340, knob at value/10 */
            draw_flat_rect(140, y + 22, 340, y + 25, ABGR(30, 20, 12, 255));
            draw_flat_rect(140, y + 22, 140.0f + 200.0f * (float)vals[i] / 10.0f,
                           y + 25, UI_GOLD);
            draw_flat_rect(136.0f + 200.0f * (float)vals[i] / 10.0f, y + 18,
                           144.0f + 200.0f * (float)vals[i] / 10.0f, y + 29,
                           UI_GOLD);
            snprintf(num, sizeof(num), "%d", vals[i]);
            ui_label(num, 350, y + 18, 13.0f, col, 0);
        }
    }
    {
        float by = 179 + slide;
        ui_menu_row(sstr(SC_STR_BACK), 240, by, 13.0f, settings_cursor == 2,
                    190.0f, 290.0f, by - 4.0f, by + 17.0f);
    }
    ui_hint("O - назад   < > - громкость", 204 + slide);
}

static void draw_loading_screen(void)
{
    float frac = (float)load_step / LOAD_DONE;
    /* Xbox LoadingScreen: x=6 in centred 1067x600 space, top=517.
       Match the frame baked into the artwork, cropping the UVs with it. */
    const float x = 173, y = 234, width = 139, height = 22;
    if (t_loadscreen.ok)
        mtex_draw(&t_loadscreen, 0, 0, 480, 272, 0, 0, 1, 1, 0xFFFFFFFF);
    else {
        draw_flat_rect(0, 0, 480, 272, UI_PANEL);
        ui_title("ЗАГРУЗКА", 240, 122, 20);
        draw_flat_rect(x, y, x + width, y + height, UI_PANEL_HI);
    }
    if (frac <= 0) return;
    if (t_loadbar.ok)
        mtex_draw(&t_loadbar, x, y, x + width * frac, y + height,
                  0, 0, frac, 1, 0xFFFFFFFF);
    else
        draw_flat_rect(x + 6, y + 4, x + 6 + (width - 12) * frac, y + height - 4,
                       ABGR(78, 162, 34, 255));
}

/* TrophyRoom.DrawTrophiesTrophyRoom: earned trophies show the colour art
   plus the trN.jpg glow additive; locked ones show only the glow mask
   tinted (num, 127+num/2, 255, num) with a 0.005/0.015 pulsing rate. */
/* Original HDTV ortho is 600*16/9 x 600: the 800x600 layout coordinates
   keep a uniform scale (no horizontal stretch), centred on the screen. */
static void trophy_rect(int i, float *cx, float *cy, float *w, float *h)
{
    const float s = 272.0f / 600.0f;
    *w = trophy_layout[i][0] * s;
    *h = trophy_layout[i][1] * s;
    *cx = 240.0f + trophy_layout[i][2] * s;
    *cy = 136.0f - trophy_layout[i][3] * s;
}

static void draw_trophy_glow(int i, int selected, float now_ms)
{
    float cx, cy, w, h;
    unsigned int col;
    if (i < 0 || i >= 13 || !t_trglow[i].ok) return;
    trophy_rect(i, &cx, &cy, &w, &h);
    if (save_data.trophies[i]) {
        col = 0xFFFFFFFFu;
    } else {
        float rate = selected ? 0.015f : 0.005f;
        float num = 205.0f + 50.0f * sinf(now_ms * rate);
        col = ABGR((unsigned int)num,
                    (unsigned int)(127.0f + num * 0.5f), 255u,
                    (unsigned int)num);
    }
    draw_additive_tex(&t_trglow[i], cx - w * 0.5f, cy - h * 0.5f,
                      cx + w * 0.5f, cy + h * 0.5f, col);
}

static void draw_trophy_tooltip(int sel)
{
    char msg[512];
    const char *name = sstr(SC_STR_TROPHYNAME1 + sel);
    const char *sub = sstr(SC_STR_TROPHYSUB1 + sel);
    const char *tip = sstr(SC_STR_TROPHYTIP1 + sel);
    const char *status = save_data.trophies[sel] ? sstr(SC_STR_HAVEGOTTROPHY)
                                                 : sstr(SC_STR_WILLGETTROPHY);
    float tx, ty, tw, th, bw = 316.0f, inner = 292.0f;
    float size_name = font_fit(name, 15.0f, inner);
    float size_sub = font_fit(sub, 11.0f, inner);
    float size_msg;
    int msg_lines;
    float msg_h, bh, x0, y0, y1, tail_x;
    int below;

    snprintf(msg, sizeof(msg), "%s %s", status, tip);
    size_msg = font_box_size(msg, inner, 44.0f, 12.5f, 2.0f);
    msg_lines = font_wrap_lines(msg, inner, size_msg);
    msg_h = msg_lines * (size_msg + 2.0f) - 2.0f;
    bh = 8.0f + 18.0f + 2.0f + 13.0f + 5.0f + msg_h + 8.0f;
    trophy_rect(sel, &tx, &ty, &tw, &th);
    x0 = tx - bw * 0.5f;
    if (x0 < 6.0f) x0 = 6.0f;
    if (x0 > SCR_WIDTH - 6.0f - bw) x0 = SCR_WIDTH - 6.0f - bw;
    below = 1;
    y0 = ty + th * 0.5f + 10.0f;
    if (y0 + bh > SCR_HEIGHT - 5.0f) {
        y0 = ty - th * 0.5f - 10.0f - bh;
        below = 0;
    }
    if (y0 < 4.0f) y0 = 4.0f;
    y1 = y0 + bh;
    tail_x = tx;
    if (tail_x < x0 + 14.0f) tail_x = x0 + 14.0f;
    if (tail_x > x0 + bw - 14.0f) tail_x = x0 + bw - 14.0f;
    /* Tail toward the selected trophy (drawn first, panel covers its base). */
    if (below) {
        draw_flat_rect(tail_x - 7, y0 - 4, tail_x + 7, y0, UI_PANEL);
        draw_flat_rect(tail_x - 4.5f, y0 - 8, tail_x + 4.5f, y0 - 4, UI_PANEL);
        draw_flat_rect(tail_x - 2, y0 - 11, tail_x + 2, y0 - 8, UI_PANEL);
    } else {
        draw_flat_rect(tail_x - 7, y1, tail_x + 7, y1 + 4, UI_PANEL);
        draw_flat_rect(tail_x - 4.5f, y1 + 4, tail_x + 4.5f, y1 + 8, UI_PANEL);
        draw_flat_rect(tail_x - 2, y1 + 8, tail_x + 2, y1 + 11, UI_PANEL);
    }
    ui_panel_fill(x0, y0, x0 + bw, y1);
    draw_flat_rect(x0, y0, x0 + bw, y0 + 1, UI_GOLD);
    draw_flat_rect(x0, y1 - 1, x0 + bw, y1, UI_GOLD);
    draw_flat_rect(x0, y0, x0 + 1, y1, UI_GOLD);
    draw_flat_rect(x0 + bw - 1, y0, x0 + bw, y1, UI_GOLD);
    ui_label(name, x0 + bw * 0.5f, y0 + 8.0f, size_name, UI_GOLD, 1);
    ui_label(sub, x0 + bw * 0.5f, y0 + 8.0f + 20.0f, size_sub, UI_MUTED, 1);
    ui_wrap(msg, x0 + bw * 0.5f, y0 + 8.0f + 38.0f, inner, size_msg,
            UI_TEXT, 1, size_msg + 2.0f);
}

static void draw_trophies_screen(void)
{
    int i, sel = trophy_order[trophy_cursor];
    float now_ms = screen_time * 1000.0f;
    /* 800x600 backdrop drawn 4:3 centred (no stretch; dark side bars). */
    draw_flat_rect(0, 0, 480, 272, ABGR(22, 14, 9, 255));
    if (t_trophyback.ok)
        mtex_draw(&t_trophyback, 58, 0, 421, 272, 0, 0, 1, 1, 0xFFFFFFFF);
    else
        draw_flat_rect(58, 0, 421, 272, UI_PANEL);
    /* Xbox TrophyRoom layout (800x600 ortho stretched to 16:9). */
    for (i = 0; i < 13; i++) {
        float cx, cy, w, h;
        trophy_rect(i, &cx, &cy, &w, &h);
        if (save_data.trophies[i]) {
            if (t_tr[i].ok)
                mtex_draw(&t_tr[i], cx - w * 0.5f, cy - h * 0.5f,
                          cx + w * 0.5f, cy + h * 0.5f, 0, 0, 1, 1, 0xFFFFFFFF);
            draw_trophy_glow(i, i == sel, now_ms);
        } else {
            draw_trophy_glow(i, i == sel, now_ms);
        }
    }
    if (trophy_tip_time >= 0.3f)
        draw_trophy_tooltip(sel);
    /* TrophyRoom.DrawTrophyRoom: Back pill at centred (318,-85). */
    {
        float bx = 240.0f + 318.0f * 0.6f;
        float by = 136.0f + 85.0f * 0.4533f;
        draw_flat_rect(bx - 32.0f, by - 2.0f, bx + 32.0f, by + 14.0f,
                       ABGR(24, 16, 10, 150));
        ui_label("O - назад", bx, by, 11.0f, UI_WHITE, 1);
    }
}

static void draw_trophyaward_screen(unsigned int frame)
{
    int idx = trophies_first_pending();
    float t = screen_time;
    float scale = t / 0.7f;
    if (scale > 1.0f) scale = 1.0f;
    draw_level_screen(frame);
    ui_dim(150);
    ui_panel(NULL, 70, 30, 410, 242);
    ui_title(sstr(SC_STR_NEWTROPHY), 240, 48, 15.0f);
    if (idx >= 0) {
        /* Grow from the centre, preserving each trophy's aspect
           (the old code forced every icon into a 120x120 square). */
        float tw = trophy_layout[idx][0], th = trophy_layout[idx][1];
        float dw = 104.0f * scale, dh = dw;
        if (tw > 0.0f && th > 0.0f) {
            if (tw >= th) dh = dw * th / tw;
            else { dh = dw; dw = dh * tw / th; }
        }
        if (t_tr[idx].ok)
            mtex_draw(&t_tr[idx], 240.0f - dw * 0.5f, 110.0f - dh * 0.5f,
                      240.0f + dw * 0.5f, 110.0f + dh * 0.5f,
                      0, 0, 1, 1, 0xFFFFFFFF);
        if (t_trglow[idx].ok)
            draw_additive_tex(&t_trglow[idx], 240.0f - dw * 0.5f, 110.0f - dh * 0.5f,
                              240.0f + dw * 0.5f, 110.0f + dh * 0.5f, 0xFFFFFFFFu);
        ui_label(sstr(SC_STR_TROPHYNAME1 + idx), 240, 166, 14.0f, UI_TEXT, 1);
        ui_label(sstr(SC_STR_TROPHYSUB1 + idx), 240, 180, 11.0f, UI_GOLD, 1);
        {
            const char *tip = sstr(SC_STR_TROPHYTIP1 + idx);
            float size = font_box_size(tip, 304, 22, 11.5f, 2);
            ui_wrap(tip, 240, 194, 304, size, UI_MUTED, 1, size + 2);
        }
        if (t > 0.7f)
            ui_label("X - продолжить", 240, 224, 11.0f, UI_MUTED, 1);
    }
}

static void credits_text(const char *text, float cx, float y, float width,
                         float size, unsigned r, unsigned g, unsigned b,
                         float alpha, float step)
{
    unsigned int a = (unsigned int)(alpha * 255.0f);
    unsigned int shadow, fg;
    if (!text || !text[0] || size <= 0.0f) return;
    if (a > 255) a = 255;
    shadow = ABGR(20, 12, 6, (a * 3) / 4);
    fg = ABGR(r, g, b, a);
    font_draw_ex(text, cx + 1.5f, y + 1.5f, width, size, shadow, 1, step);
    font_draw_ex(text, cx, y, width, size, fg, 1, step);
}

/* Xbox CreditsScreen (id 9): animated backdrop, 5 s per card, gold
   `position` + white `name` (portrait left for the voiced roles), fade
   in/out, then the happy-end splash with a camera flash and a prompt. */
static void draw_credits_screen(void)
{
    int total = credit_record_count + 1;
    int card = credits_card;
    float alpha;
    CreditRecord *rec = NULL;

    if (card < 0) card = 0;
    if (card >= total) card = total - 1;
    if (card != credits_pers_card) {
        credits_pers_card = card;
        comic_pers_show(card < credit_record_count ? credit_records[card].pers : -1);
    }
    /* Animated menu backdrop (CreditsScreen: DrawAnimateBacks with the
       pink menu tint).  Kept independent from the text fade. */
    if (t_animback0.ok) {
        MTex forest = t_animback0;
        float sky_offset = fmodf(screen_time * 0.008f, 1.0f);
        if (forest.tex.h == 272) forest.tex.h = 256;
        sceGuTexWrap(GU_REPEAT, GU_CLAMP);
        mtex_draw(&t_sky, 0, 0, SCR_WIDTH, SCR_HEIGHT,
                  sky_offset, 0, 1 + sky_offset, 1, 0xFFFFFFFF);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        mtex_draw(&forest, 0, 0, SCR_WIDTH, SCR_HEIGHT, 0, 0, 1, 1, 0xFFFFAAAAu);
    } else {
        draw_flat_rect(0, 0, 480, 272, ABGR(10, 16, 24, 255));
    }

    if (card >= credit_record_count) {
        /* Last card: happyend0 fades in over 1 s, at 4 s camera flash and
           0.5 s dissolve to happyend1, then the continue prompt. */
        float st = credits_splash_time;
        if (st > 0.0f) {
            float a = fminf(1.0f, st);
            unsigned int ca = ((unsigned int)(a * 255.0f) << 24) | 0x00FFFFFFu;
            draw_flat_rect(0, 0, SCR_WIDTH, SCR_HEIGHT,
                           ABGR(0, 0, 0, (int)(a * 255.0f)));
            if (t_happy0.ok)
                mtex_draw(&t_happy0, 58, 0, 421, 272,
                          0, 0, 1, 0.75f, ca);
            if (st >= 4.0f) {
                float n = fminf(1.0f, (st - 4.0f) / 0.5f);
                if (n > 0.5f && t_happy1.ok)
                    mtex_draw(&t_happy1, 58, 0, 421, 272,
                              0, 0, 1, 0.75f, ca);
                if (n < 1.0f)
                    draw_flat_rect(0, 0, SCR_WIDTH, SCR_HEIGHT,
                                   ABGR(255, 255, 255, (int)(sinf(n * 3.14159265f) * 255.0f)));
            }
        }
        {
            float pa = fminf(1.0f, credits_card_time / 1.0f);
            pa *= pa;
            credits_text("X - продолжить", SCR_WIDTH * 0.5f, 246.0f, 300.0f,
                         14.0f, 255, 230, 150, pa, 15.0f);
        }
        return;
    }

    rec = &credit_records[card];
    {
        float t = credits_card_time;
        if (card == 0) {
            alpha = fminf(1.0f, t / 0.3f);
        } else {
            if (t < 1.0f) alpha = t;
            else if (t > 4.0f) alpha = 5.0f - t;
            else alpha = 1.0f;
            if (alpha < 0.0f) alpha = 0.0f;
            if (alpha > 1.0f) alpha = 1.0f;
            alpha *= alpha;
        }
    }
    if (alpha <= 0.001f) return;

    if (card == 0) {
        float ps = font_fit(rec->position, 25.0f, 430.0f);
        float ns = font_fit(rec->name, 20.0f, 430.0f);
        credits_text(rec->position, 240.0f, 110.0f, 430.0f, ps,
                     255, 230, 60, alpha, ps + 2.0f);
        credits_text(rec->name, 240.0f, 146.0f, 430.0f, ns,
                     255, 255, 255, alpha, ns + 2.0f);
    } else if (rec->pers >= 0 && rec->pers < comic_pers_count &&
               t_pers_ok[rec->pers]) {
        unsigned int tint = ((unsigned int)(alpha * 255.0f) << 24) | 0x00FFFFFFu;
        float width = 160.0f, cx = 384.0f;
        float ps = font_box_size(rec->position, width, 100.0f, 16.0f, 3.0f);
        int plines = font_wrap_lines(rec->position, width, ps);
        float ns = font_box_size(rec->name, width, 120.0f, 17.0f, 4.0f);
        int nlines = font_wrap_lines(rec->name, width, ns);
        float pheight = plines * (ps + 3.0f) - 3.0f;
        float nheight = nlines * (ns + 4.0f) - 4.0f;
        float totalh = pheight + 14.0f + nheight;
        float top = 136.0f - totalh * 0.5f;
        if (top < 26.0f) top = 26.0f;
        /* Xbox: 512px square portrait at (-144,-46), crop 2%.  Keep the
           square aspect on the 480x272 screen (no horizontal stretch). */
        mtex_draw(&t_pers[rec->pers], 58, 42, 288, 272,
                  0.02f, 0.02f, 1.0f, 1.0f, tint);
        credits_text(rec->position, cx, top, width, ps,
                     255, 230, 60, alpha, ps + 3.0f);
        credits_text(rec->name, cx, top + pheight + 14.0f, width, ns,
                     255, 255, 255, alpha, ns + 4.0f);
    } else {
        /* Text-only card: gold heading + white names block, centered. */
        float width = 430.0f;
        float ps = font_box_size(rec->position, width, 90.0f, 19.0f, 4.0f);
        float ns = rec->name[0]
                   ? font_box_size(rec->name, width, 160.0f, 19.0f, 4.0f)
                   : 19.0f;
        int plines = font_wrap_lines(rec->position, width, ps);
        int nlines = rec->name[0] ? font_wrap_lines(rec->name, width, ns) : 0;
        float pheight = plines * (ps + 4.0f) - 4.0f;
        float nheight = nlines ? nlines * (ns + 4.0f) - 4.0f : 0.0f;
        float gap = nlines ? 14.0f : 0.0f;
        float totalh = pheight + gap + nheight;
        float top = 136.0f - totalh * 0.5f;
        if (top < 22.0f) top = 22.0f;
        credits_text(rec->position, 240.0f, top, width, ps,
                     255, 230, 60, alpha, ps + 4.0f);
        if (nlines)
            credits_text(rec->name, 240.0f, top + pheight + gap, width, ns,
                         255, 255, 255, alpha, ns + 4.0f);
    }
}

static void draw_taskwin_screen(unsigned int frame)
{
    char line[64];
    int t = game.level_task;
    if (t < 0 || t > 5) t = 0;
    draw_level_screen(frame);
    ui_dim(150);
    ui_panel(NULL, 90, 70, 390, 205);
    fmt_i2(sstr(SC_STR_LEVELNUMBER),
           level_entries[level_entry_index].map_stage,
           level_entries[level_entry_index].map_level_no, line, sizeof(line));
    ui_title(line, 240, 82, 22.0f);
    ui_label(sstr(SC_STR_TASKTITLE), 240, 110, 17.0f, UI_GOLD, 1);
    const char *task = sstr(SC_STR_TASK1 + t);
    float size = font_box_size(task, 260, 41, 16, 3);
    ui_wrap(task, 240, 132, 260, size, UI_TEXT, 1, size + 3);
    ui_label("X - продолжить", 240, 180, 12.0f, UI_MUTED, 1);
}

/* Stage comic (screen ID 14 in the original): portrait on its side plus the
   dialogue line, over the level background.  The original also layers a 3D cow
   hero and per-line voices; this port renders the portrait + text (the cow
   sprite and voices are documented as deferred in the build report). */
static void draw_comic_screen(void)
{
    int stage = level_entries[level_entry_index].map_stage - 1;
    int count = (stage >= 0 && stage < 10) ? comic_line_count[stage] : 0;
    ComicLine *ln = (count > 0 && comic_line_index >= 0 && comic_line_index < count)
                    ? &comic_lines[stage][comic_line_index] : NULL;

    if (is_final_level()) {
        /* StageCommics(cel=10): finale dialogue plays over happyendback. */
        draw_flat_rect(0, 0, SCR_WIDTH, SCR_HEIGHT, ABGR(0, 0, 0, 255));
        if (t_happyback.ok)
            mtex_draw(&t_happyback, 58, 0, 421, 272,
                      0, 0, 1, 0.75f, 0xFFFFFFFF);
        ui_dim(120);
    } else {
        draw_background();
        ui_dim(150);
    }

    /* 3D hero cow opposite the portrait (StageCommics hero, scale ~0.3):
       briefly repoint the camera/hero globals at a fixed stage pose.
       The stand clip is frozen at frame 0 (advancing it each frame
       let the pose drift/crop against the dialogue bar between
       captures) and the hero is a bit larger so it reads at a glance. */
    if (ln) {
        float save_cam_x = cam_x, save_cam_y = cam_y, save_zoom = cam_zoom;
        float save_gx = game.x, save_gy = game.y, save_vx = game.vx, save_vy = game.vy;
        int save_facing = game.facing;
        float cow_sx = (ln->side == 0) ? 395.0f : 85.0f;
        cam_zoom = 21.0f;
        game.x = 0.0f; game.y = 0.0f; game.vx = 0.0f; game.vy = 0.0f;
        game.facing = (ln->side == 0) ? -1 : 1;
        cam_x = -(cow_sx - 240.0f) / cam_zoom;
        /* feet on the dialogue bar's top edge (164), fully visible */
        cam_y = (164.0f - 136.0f) / cam_zoom;
        draw_cow();
        cam_x = save_cam_x; cam_y = save_cam_y; cam_zoom = save_zoom;
        game.x = save_gx; game.y = save_gy; game.vx = save_vx; game.vy = save_vy;
        game.facing = save_facing;
    }

    {
        /* Replica appearance fade (original COMICS_TEXT_DIS settle):
           portrait and text fade/rise in over 0.25 s on each advance
           instead of popping instantly. */
        float fa = comic_anim / 0.25f;
        unsigned int tint;
        if (fa < 0.0f) fa = 0.0f;
        if (fa > 1.0f) fa = 1.0f;
        tint = ((unsigned int)(fa * 255.0f) << 24) | 0x00FFFFFFu;
        if (ln && ln->pers >= 0 && ln->pers < comic_pers_count && t_pers_ok[ln->pers]) {
            float px = (ln->side == 0) ? 16.0f : 304.0f;
            mtex_draw(&t_pers[ln->pers], px + 5, 14, px + 155, 164,
                      0, 0, 1, 1, tint);
        }

        if (ln) {
            /* Point the balloon at the portrait or the cow opposite it. */
            float tip = (ln->kind ? ln->side : !ln->side) ? 391 : 89;
            float step = comic_text_size + 4;
            float top = 198 - 0.5f*step*comic_text_lines + (1-fa)*5;
            unsigned paper = ABGR(255,249,225,250);
            for (int j = 0; j < 8; ++j)
                draw_flat_rect(tip-j*1.5f, top-23+j*2, tip+j*1.5f+2, top-21+j*2, paper);
            draw_flat_rect(18, top-8, 462, 402-top+8, ABGR(66,39,23,180));
            draw_flat_rect(17, top-8, 463, 396-top+8, paper);
            draw_flat_rect(13, top-4, 17, 396-top+4, paper);
            draw_flat_rect(463, top-4, 467, 396-top+4, paper);
            font_draw_ex(ln->text, 240, top, 440, comic_text_size,
                    ABGR(65,39,28,(int)(fa*255)), 1, step);
        }
        ui_hint(is_final_level() ? "X - далее" :
                "X - далее   START - пропустить", 246);
    }
}

static void draw_ending_screen(void)
{
    float t = ending_timer;
    draw_flat_rect(0, 0, 480, 272, ABGR(0, 0, 0, 255));
    mtex_draw(&t_happyback, 58, 0, 421, 272, 0, 0, 1, 0.75f, 0xFFFFFFFF);
    if (!ending_happy0_released) {
        float a0 = t / 0.5f;
        unsigned int c0;
        if (a0 > 1.0f) a0 = 1.0f;
        c0 = ((unsigned int)(a0 * 255.0f) << 24) | 0x00FFFFFFu;
        mtex_draw(&t_happy0, 58, 0, 421, 272, 0, 0, 1, 0.75f, c0);
    }
    if (t >= 4.0f) {
        float a = (t - 4.0f) / 0.5f;
        unsigned int ca;
        if (a > 1.0f) a = 1.0f;
        ca = ((unsigned int)(a * 255.0f) << 24) | 0x00FFFFFFu;
        mtex_draw(&t_happy1, 58, 0, 421, 272, 0, 0, 1, 0.75f, ca);
        if (t < 4.5f) {
            float flash = sinf((t - 4.0f) / 0.5f * 3.14159265f);
            draw_flat_rect(0, 0, 480, 272,
                           ABGR(255, 255, 255, (int)(flash * 180.0f)));
        }
    }
    if (t >= 4.5f) {
        float a = t - 4.5f;
        unsigned int ca;
        if (a > 1.0f) a = 1.0f;
        ca = ABGR(255, 255, 255, (int)(a * 255.0f));
        /* dark shadow first: the happy-end art is pale here */
        font_draw_line(sstr(SC_STR_CONTINUE), 241, 247, 10.0f,
                       ABGR(30, 20, 10, (int)(a * 210.0f)), 1);
        font_draw_line(sstr(SC_STR_CONTINUE), 240, 246, 10.0f, ca, 1);
    }
}

static void draw_splash_screen(void)
{
    const MTex *mt = (splash_page == 0) ? &t_splash1 : &t_splash2;
    float a_in = splash_timer / 0.4f;
    float a_out = (1.6f - splash_timer) / 0.4f;
    float a = a_in < a_out ? a_in : a_out;
    unsigned int tint;
    if (a < 0.0f) a = 0.0f;
    if (a > 1.0f) a = 1.0f;
    tint = ((unsigned int)(a * 255.0f) << 24) | 0x00FFFFFFu;
    draw_flat_rect(0, 0, 480, 272, ABGR(0, 0, 0, 255));
    if (mt->ok)
        mtex_draw(mt, 0, 0, 480, 272, 0, 0, 1, 1, tint);
}

static void draw_level_world(unsigned int frame)
{
    (void)frame;
    int n = 0;
    if (!level_loaded) {
        draw_load_error();
        return;
    }
    world_vertex_count = 0;
    g_visible_ground = 0;
    /* Draw sub-zones (profiler builds; no-ops in release). Segment
       times accumulate across layers and are sampled once below. */
    unsigned int prof_t0 = 0, prof_t1 = 0;
    unsigned int prof_bg = 0, prof_gnd = 0, prof_obj = 0, prof_chr = 0;
    (void)prof_t0; (void)prof_t1;
    (void)prof_bg; (void)prof_gnd; (void)prof_obj; (void)prof_chr;
    SC_PROF_NOW(prof_t0);
    draw_background();
    SC_PROF_GE_SIGNAL(1);
    SC_PROF_NOW(prof_t1); prof_bg += prof_t1 - prof_t0; prof_t0 = prof_t1;
    for (int layer = SC_LEVEL_LAYERS - 1; layer >= 0; layer--) {
        /* Xbox FillStaticBuffers: each draw plane is rendered with
         * SetGameCameraByPlane - the camera translation scaled by
         * GetGamePlaneScale (planes 0-2: 1.0, 3: 0.8, 4: 0.6, 5: 0.4).
         * Far ground layers are authored for that scaled viewport;
         * drawing them with the gameplay camera put their dirt over
         * the wrong part of the level. */
        static const float plane_scale[SC_LEVEL_LAYERS] =
            { 1.0f, 1.0f, 1.0f, 0.8f, 0.6f, 0.4f };
        float saved_cam_x = cam_x, saved_cam_y = cam_y;
        if (plane_scale[layer] != 1.0f) {
            cam_x *= plane_scale[layer];
            cam_y *= plane_scale[layer];
        }
        if (layer == 0) {
            /* SuperCowGame.DrawLevelObjects2: planes 5..1, then
               DrawCharacters() (hero first, then monsters), then
               Bonus.DrawBonuses(), then plane 0.  The cow therefore
               belongs behind the foreground plane 0, not over it. */
            if (cow_ok) {
                sceGuClear(GU_DEPTH_BUFFER_BIT);
                draw_cow();
            } else {
                int pn = build_player(0);
                if (pn > 0) {
                    sceKernelDcacheWritebackRange(verts,
                        (unsigned int)pn * sizeof(*verts));
                    sceGumDrawArray(GU_TRIANGLES,
                        GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                        pn, 0, verts);
                }
            }
            SC_PROF_NOW(prof_t1); prof_chr += prof_t1 - prof_t0; prof_t0 = prof_t1;
            draw_enemies();
            SC_PROF_NOW(prof_t1); prof_chr += prof_t1 - prof_t0; prof_t0 = prof_t1;
            draw_projectiles(0);
            SC_PROF_NOW(prof_t1); prof_obj += prof_t1 - prof_t0; prof_t0 = prof_t1;
        }
        draw_ground_textured(layer);
        SC_PROF_NOW(prof_t1); prof_gnd += prof_t1 - prof_t0; prof_t0 = prof_t1;
        if (layer == 2)
            draw_platforms(2, PLAT_L2_BEHIND);
        else
            draw_platforms(layer, PLAT_ALL);
        draw_bridges(layer);
        /* CLevelObj draws electricity behind the persistent portal frame. */
        draw_fire_and_exit(layer, 0);
        draw_level_sprite_layer(layer);
        draw_coins(layer);
        draw_garbage_effects(layer);
        draw_effects(layer);
        draw_fire_and_exit(layer, 1);
        draw_scene_particles(layer);
        /* Restore the port's plane-2 platform pass after plane 1: the
           stone staircase on 7-1 sits on plane 2 and must stay above
           the plane-1 dirt/foliage.  Exit-overlapping pieces were
           already drawn in the plane-2 pass above. */
        if (layer == 1) draw_platforms(2, PLAT_L2_DEFER);
        SC_PROF_NOW(prof_t1); prof_obj += prof_t1 - prof_t0; prof_t0 = prof_t1;
        cam_x = saved_cam_x;
        cam_y = saved_cam_y;
    }
    n = build_objects(n);
    if (n > 0) {
        sceKernelDcacheWritebackRange(verts, (unsigned int)n * sizeof(*verts));
        sceGumDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                        n, 0, verts);
    }
    SC_PROF_NOW(prof_t1); prof_obj += prof_t1 - prof_t0; prof_t0 = prof_t1;
    /* Weapons.DrawBullets() and CoolDraw.DrawLightning() follow plane 0
       in SuperCowGame.DrawGame(), so bullets and bolts stay on top of
       all level planes and characters. */
    draw_projectiles(1);
    draw_lightning();
    SC_PROF_NOW(prof_t1); prof_obj += prof_t1 - prof_t0;
    SC_PROF_GE_SIGNAL(2);
    SC_PROF_SAMPLE(SC_PROF_DRAW_BG, prof_bg);
    SC_PROF_SAMPLE(SC_PROF_DRAW_GND, prof_gnd);
    SC_PROF_SAMPLE(SC_PROF_DRAW_OBJ, prof_obj);
    SC_PROF_SAMPLE(SC_PROF_DRAW_CHR, prof_chr);
}

/* Original AddScore floating "+50": white text, 0.7 -> 0.35 world
   size, drifting up and slowing under -5 u/s^2 for 1.3 s. */
static void draw_score_popups(void)
{
    char text[16];
    int i;
    for (i = 0; i < SC_SCORE_POPUPS; ++i) {
        const SCScorePopup *p = &game.score_popups[i];
        float t, size, sx, sy, alpha;
        if (!p->active || p->life <= 0.0f) continue;
        t = p->age / p->life;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) continue;
        size = (0.70f - 0.35f * t) * cam_zoom;
        if (size < 5.0f) size = 5.0f;
        alpha = t > 0.75f ? (1.0f - t) / 0.25f : 1.0f;
        world_to_screen(p->x, p->y, &sx, &sy);
        if (sx < -40.0f || sx > SCR_WIDTH + 40.0f ||
            sy < -30.0f || sy > SCR_HEIGHT + 30.0f) continue;
        snprintf(text, sizeof(text), "+%d", p->amount);
        font_draw_line(text, sx + 1.0f, sy + 1.0f - size * 0.5f, size,
                       ABGR(16, 12, 8, (int)(190.0f * alpha)), 1);
        font_draw_line(text, sx, sy - size * 0.5f, size,
                       ABGR(255, 255, 255, (int)(255.0f * alpha)), 1);
    }
    font_flush();
}

/* HUD half of the level frame: drawn at native resolution even when
   the world went through the dynamic-resolution target. */
static void draw_level_hud(void)
{
    unsigned int ht0 = 0, ht1 = 0;
    (void)ht0; (void)ht1;
    SC_PROF_NOW(ht0);
    /* CMonster.DrawLiveBar: larger enemies and bosses. Keep the
       thin health bars at native resolution like the rest of the HUD. */
    for (int i = 0; i < game.enemy_count; ++i) {
        const SCGameEnemy *e = &game.enemies[i];
        if (!e->alive || e->underground || e->max_hp < 2) continue;
        float x, y;
        float top = e->kind == SC_ENEMY_VERTICAL ? e->y : e->y + e->height;
        world_to_screen(e->x, top + 1.0f, &x, &y);
        float half = e->width * cam_zoom * 0.7f;
        if (x + half < 0 || x - half > SCR_WIDTH || y < 0 || y >= SCR_HEIGHT) continue;
        float mid = x - half + 2.0f * half * e->hp / e->max_hp;
        draw_flat_rect(x - half, y, mid, y + 2, ABGR(0, 255, 0, 155));
        if (e->hp < e->max_hp)
            draw_flat_rect(mid, y, x + half, y + 2, ABGR(255, 0, 0, 155));
    }
    draw_score_popups();
    draw_hud();
    font_flush(); /* seal the level frame before stats/game-over overlays */
    funny_text_draw(); /* Text.DrawFunnyTexts after DrawGame/HUD */
    font_flush();
    SC_PROF_GE_SIGNAL(3);
    SC_PROF_NOW(ht1);
    SC_PROF_SAMPLE(SC_PROF_DRAW_HUD, ht1 - ht0);
}

static void draw_level_screen(unsigned int frame)
{
    draw_level_world(frame);
    draw_level_hud();
}

/* Upscale-blit the dynamic-resolution target to the display buffer.
   Vertical strips (~32 px) keep the GE texture cache working set
   small; the target is sampled only after pass 1 synced (sampling
   a target written in the same list is a known HW hazard). */
static void blit_dyn_target(void)
{
    int x0;
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
    sceGuTexImage(0, DYN_W, DYN_H, DYN_W, dyn_target);
    sceGuColor(0xFFFFFFFFu);
    for (x0 = 0; x0 < SCR_WIDTH; x0 += 32) {
        int x1 = x0 + 32 < SCR_WIDTH ? x0 + 32 : SCR_WIDTH;
        TVertex *v = sceGuGetMemory(6 * sizeof(TVertex));
        float u0 = (float)x0 / (float)SCR_WIDTH;
        float u1 = (float)x1 / (float)SCR_WIDTH;
        if (!v) break;
        v[0] = (TVertex){u0, 0.0f, (float)x0, 0.0f, 0.0f};
        v[1] = (TVertex){u1, 0.0f, (float)x1, 0.0f, 0.0f};
        v[2] = (TVertex){u1, 1.0f, (float)x1, (float)SCR_HEIGHT, 0.0f};
        v[3] = (TVertex){u0, 0.0f, (float)x0, 0.0f, 0.0f};
        v[4] = (TVertex){u1, 1.0f, (float)x1, (float)SCR_HEIGHT, 0.0f};
        v[5] = (TVertex){u0, 1.0f, (float)x0, (float)SCR_HEIGHT, 0.0f};
        sceKernelDcacheWritebackRange(v, 6 * sizeof(TVertex));
        sceGumDrawArray(GU_TRIANGLES,
                        GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D,
                        6, 0, v);
    }
    sceGuDisable(GU_TEXTURE_2D);
}

#if SC_PROFILE
static unsigned int main_thread_ticks(void)
{
    SceKernelThreadInfo info;
    info.size = sizeof(info);
    if (sceKernelReferThreadStatus(sceKernelGetThreadId(), &info) < 0) return 0;
    return info.runClocks.low;
}
#endif

int main(int argc, char **argv)
{
    SceCtrlData pad;
    int running = 1, frame = 0, bench_active = 0;
    int swap_pending = 0;
    unsigned int queued_vcount = 0;
    int fb_draw_idx = 0; /* 0 = fbp0 is the current draw buffer */
    unsigned int bench_start = 0, bench_frames = 0, last_update_us = 0;
    unsigned int bench_work_total = 0, bench_max_work = 0, bench_max_frame = 0;
    unsigned int prev_buttons = 0;
    /* PSPSDK normally starts in the game directory. Some launchers
       supply an absolute executable path but keep a different cwd. */
    if (argc > 0 && argv && argv[0] && strstr(argv[0], ":/")) {
        const char *slash = strrchr(argv[0], '/');
        size_t len = (size_t)(slash - argv[0]) + 1;
        char dir[1024];
        if (len < sizeof(dir)) {
            memcpy(dir, argv[0], len);
            dir[len] = '\0';
            if (chdir(dir) != 0) perror("EBOOT directory");
        }
    }

    setup_callbacks();
    /* Official maximum clocks (333/166): the 222 MHz default starves both
       the renderer and the audio decode thread on PSP-1000 hardware. */
    scePowerSetClockFrequency(333, 333, 166);
    /* Profiler header first (after clocks are raised, so cpu_mhz is the
       real one). No-op in release builds (SC_PROFILE=0). */
    sc_prof_init(BUILD_NUM);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    save_load();
    log_line("supercow_boot.log", "build=%d free=%d largest=%d", BUILD_NUM,
             sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize());
#ifdef SC_ENABLE_AUDIO
    sc_audio_init(".");
    sc_audio_set_sfx_volume(save_data.sound_vol);
    sc_audio_set_music_volume(save_data.music_vol);
#endif
    gu_init();
    sc_prof_ge_init(); /* GE signal callbacks (profiler builds only) */
    vram_arena_init();
    /* dyn_target stays NULL: the level-screen branch requires it, so
       every screen takes the native single-pass path (build80). */
    log_line("supercow_boot.log", "dynres disabled target=%p", dyn_target);
    if (font_index_load() != 0)
        log_line("supercow_boot.log", "font.bin missing: text disabled");
    font_pages_load(1);
    /* Resident menutex copy for ui_panel() on screens that do not load
       their own frame atlas (pause/task/trophy award/credits). */
    load_menu_tex(&t_ui_frame, "menutex.4444", 0);
    load_menu_tex(&t_compass, "compass.4444", 0);
    if (menu_data_load() != 0)
        log_line("supercow_boot.log", "menu.bin missing: strings empty");
    if (comics_data_load() != 0)
        log_line("supercow_boot.log", "comics.bin missing: stage comics disabled");
    if (credits_data_load() != 0)
        log_line("supercow_boot.log", "credits.bin missing: credits slideshow disabled");
    if (diary_data_load() != 0)
        log_line("supercow_boot.log", "diary.bin missing: map diary disabled");
    if (backgrounds_data_load() != 0)
        log_line("supercow_boot.log", "backgrounds.bin missing: level backgrounds disabled");
    if (animback_data_load() != 0)
        log_line("supercow_boot.log", "animback.bin missing: menu background disabled");
    collect_levels();
    compute_map_positions();
    map_cursor = save_data.last_index;
    if (map_cursor >= level_entry_count) map_cursor = level_entry_count - 1;
    if (map_cursor < 0) map_cursor = 0;
    enter_screen(SCR_SPLASH);
    last_update_us = sceKernelGetSystemTimeLow();

    while (running) {
        unsigned int frame_start = sceKernelGetSystemTimeLow();
        unsigned int work_us, frame_us, swap_wait_us = 0;
#if SC_PROFILE
        unsigned int main_start = main_thread_ticks();
        unsigned int audio_start = sc_audio_thread_ticks();
#endif
        unsigned int prof_mark = frame_start, prof_fin = frame_start;
        int prof_screen_changed = 0;
        (void)prof_mark; (void)prof_fin; /* unused when SC_PROFILE=0 */
        unsigned int buttons, pressed;
        float dt = (float)(frame_start - last_update_us) * 0.000001f;
        last_update_us = frame_start;
        memset(&pad, 0, sizeof(pad));
        /* Vblank already paces the loop. Read the latest available sample. */
        if (sceCtrlPeekBufferPositive(&pad, 1) < 0)
            memset(&pad, 0, sizeof(pad));
        /* HOME belongs to the system. Only a confirmed exit invokes exit_callback. */
        buttons = pad.Buttons & ~PSP_CTRL_HOME;
        pressed = buttons & ~prev_buttons;
        prev_buttons = buttons;

        screen_time += dt;
        {
            SCScreenId screen_before_update = screen_id;
            switch (screen_id) {
        case SC_SCREEN_MENU:     menu_update(pressed, &running); break;
        case SC_SCREEN_INFO:     info_update(pressed); break;
        case SC_SCREEN_INTRO:    intro_update(pressed, dt); break;
        case SC_SCREEN_MAP:      map_update(&pad, pressed, dt); break;
        case SC_SCREEN_LEVEL:    level_update(&pad, pressed, dt); break;
        case SC_SCREEN_STATS:    stats_update(pressed); break;
        case SC_SCREEN_COMIC:    comic_update(pressed, dt); break;
        case SC_SCREEN_GAMEOVER: gameover_update(pressed); break;
        case SC_SCREEN_ENDING:   ending_update(pressed, dt); break;
        case SC_SCREEN_PAUSE:    pause_update(pressed); break;
        case SC_SCREEN_TEXT:     text_update(pressed); break;
        case SC_SCREEN_SPLASH:   splash_update(pressed, dt); break;
        case SC_SCREEN_SETTINGS: settings_update(pressed); break;
        case SC_SCREEN_TROPHIES: trophies_update(pressed, dt); break;
        case SC_SCREEN_TROPHYAWARD: trophyaward_update(pressed); break;
        case SC_SCREEN_LOADING:  loading_update(pressed); break;
        case SC_SCREEN_CREDITS:  credits_update(pressed, dt); break;
        case SC_SCREEN_TASKWIN:  taskwin_update(pressed); break;
            }
            /* A screen transition can stall for a while (asset loads in
             * enter_screen).  That dead time must not leak into the new
             * screen's clock via next frame's dt - it made the stats
             * window dump every row (and sound) in a single frame. */
            if (screen_id != screen_before_update)
                last_update_us = sceKernelGetSystemTimeLow();
            prof_screen_changed = (screen_id != screen_before_update);
        }
        /* Profiler: update span (or LOAD span on a transition frame -
           enter_screen() asset loads live inside update by design).
           SC_PROF_* expand to nothing when SC_PROFILE=0. */
        SC_PROF_NOW(prof_mark);
        if (prof_screen_changed) {
            SC_PROF_SCREEN_CHANGED(screen_name(screen_id));
            SC_PROF_SAMPLE(SC_PROF_LOAD, prof_mark - frame_start);
        } else {
            SC_PROF_SAMPLE(SC_PROF_UPDATE, prof_mark - frame_start);
        }

        /* Only the CPU update may overlap the queued display change.
           The previous GE list is finished. Do not write to the old
           front buffer until a vblank has passed, even on pause/exit. */
        if (swap_pending) {
            unsigned int wait_start = sceKernelGetSystemTimeLow();
            if (sceDisplayGetVcount() == queued_vcount)
                sceDisplayWaitVblankStart();
            swap_wait_us = sceKernelGetSystemTimeLow() - wait_start;
            prof_mark += swap_wait_us;
            swap_pending = 0;
        }

        if (screen_id == SC_SCREEN_LEVEL && level_loaded && dyn_target) {
            /* Dynamic resolution pass 1: world into the low-res target.
               The scaled viewport maps the unchanged 480x272 ortho
               space into DYN_WxDYN_H pixels - drawing code, culling
               and camera math stay in native space untouched. */
            sceGuStart(GU_DIRECT, gu_list);
            SC_PROF_GE_SIGNAL(0);
            sceGuDrawBuffer(GU_PSM_8888, dyn_target, DYN_W);
            sceGuDepthBuffer(zbp, DYN_W);
            sceGuOffset(2048 - (DYN_W / 2), 2048 - (DYN_H / 2));
            sceGuViewport(2048, 2048, DYN_W, DYN_H);
            sceGuScissor(0, 0, DYN_W, DYN_H);
            sceGuClearColor(0xFF100C18);
            sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
            sceGumMatrixMode(GU_PROJECTION);
            sceGumLoadIdentity();
            sceGumOrtho(0, SCR_WIDTH, SCR_HEIGHT, 0, -1, 1);
            sceGumMatrixMode(GU_VIEW);
            sceGumLoadIdentity();
            sceGumMatrixMode(GU_MODEL);
            sceGumLoadIdentity();
            draw_level_world((unsigned int)frame);
            sceGuFinish();
            SC_PROF_NOW(prof_fin); /* world CPU build ends here */
            sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
            /* Pass 2: upscale blit + native HUD on the display buffer. */
            sceGuStart(GU_DIRECT, gu_list);
            sceGuDrawBuffer(FB_PSM, fb_draw_idx ? fbp1 : fbp0, BUF_WIDTH);
            sceGuDepthBuffer(zbp, BUF_WIDTH);
            sceGuOffset(2048 - (SCR_WIDTH / 2), 2048 - (SCR_HEIGHT / 2));
            sceGuViewport(2048, 2048, SCR_WIDTH, SCR_HEIGHT);
            sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
            sceGumMatrixMode(GU_PROJECTION);
            sceGumLoadIdentity();
            sceGumOrtho(0, SCR_WIDTH, SCR_HEIGHT, 0, -1, 1);
            sceGumMatrixMode(GU_VIEW);
            sceGumLoadIdentity();
            sceGumMatrixMode(GU_MODEL);
            sceGumLoadIdentity();
            blit_dyn_target();
            draw_level_hud();
            sceGuFinish();
        } else {
            sceGuStart(GU_DIRECT, gu_list);
            SC_PROF_GE_SIGNAL(0);
            sceGuClearColor(0xFF100C18);
            sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
            sceGumMatrixMode(GU_PROJECTION);
            sceGumLoadIdentity();
            sceGumOrtho(0, SCR_WIDTH, SCR_HEIGHT, 0, -1, 1);
            sceGumMatrixMode(GU_VIEW);
            sceGumLoadIdentity();
            sceGumMatrixMode(GU_MODEL);
            sceGumLoadIdentity();

            switch (screen_id) {
            case SC_SCREEN_MENU:     draw_menu_screen(0); break;
            case SC_SCREEN_INFO:     draw_menu_screen(1); break;
            case SC_SCREEN_INTRO:    draw_intro_screen(); break;
            case SC_SCREEN_MAP:      draw_map_screen(dt); break;
            case SC_SCREEN_LEVEL:    draw_level_screen((unsigned int)frame); break;
            case SC_SCREEN_STATS:    draw_level_screen((unsigned int)frame); draw_stats_screen(); break;
            case SC_SCREEN_COMIC:    draw_comic_screen(); break;
            case SC_SCREEN_GAMEOVER: draw_level_screen((unsigned int)frame); draw_gameover_screen(); break;
            case SC_SCREEN_ENDING:   draw_ending_screen(); break;
            case SC_SCREEN_PAUSE:    draw_pause_screen((unsigned int)frame); break;
            case SC_SCREEN_TEXT:     draw_text_screen(); break;
            case SC_SCREEN_SPLASH:   draw_splash_screen(); break;
            case SC_SCREEN_SETTINGS: draw_settings_screen((unsigned int)frame); break;
            case SC_SCREEN_TROPHIES: draw_trophies_screen(); break;
            case SC_SCREEN_TROPHYAWARD: draw_trophyaward_screen((unsigned int)frame); break;
            case SC_SCREEN_LOADING:  draw_loading_screen(); break;
            case SC_SCREEN_CREDITS:  draw_credits_screen(); break;
            case SC_SCREEN_TASKWIN:  draw_taskwin_screen((unsigned int)frame); break;
            }
            font_flush();

            sceGuFinish();
            SC_PROF_NOW(prof_fin); /* DRAW span ends here */
        }
        sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
        work_us = sceKernelGetSystemTimeLow() - frame_start - swap_wait_us;
        sc_prof_ge_frame_end(); /* GE pass stamps (profiler builds) */
        if (screen_id == SC_SCREEN_LEVEL && level_loaded && running) {
            guSwapBuffersBehaviour(PSP_DISPLAY_SETBUF_NEXTVSYNC);
            sceGuSwapBuffers();
            /* Sampling after submission makes a boundary race conservative. */
            queued_vcount = sceDisplayGetVcount();
            swap_pending = 1;
        } else {
            guSwapBuffersBehaviour(PSP_DISPLAY_SETBUF_NEXTHSYNC);
            sceDisplayWaitVblankStart();
            sceGuSwapBuffers();
        }
        fb_draw_idx ^= 1;
        frame_us = sceKernelGetSystemTimeLow() - frame_start;
        /* Profiler: GE = sceGuSync tail only (WORK timestamp reused),
           VBLANK = remainder of FRAME. Derived deltas, no extra clocks. */
        SC_PROF_SAMPLE(SC_PROF_DRAW, prof_fin - prof_mark);
        SC_PROF_SAMPLE(SC_PROF_GE, work_us - (prof_fin - frame_start - swap_wait_us));
        SC_PROF_SAMPLE(SC_PROF_VBLANK, frame_us - work_us);
#if SC_PROFILE
        SC_PROF_SAMPLE(SC_PROF_MAINCPU, main_thread_ticks() - main_start);
        SC_PROF_SAMPLE(SC_PROF_AUDIOCPU, sc_audio_thread_ticks() - audio_start);
#endif
        SC_PROF_FRAME_END(screen_name(screen_id),
                          screen_id == SC_SCREEN_LEVEL ? g_visible_ground : 0,
                          work_us, frame_us);
        if (!prof_screen_changed && screen_id == SC_SCREEN_LEVEL && frame_us) {
            level_perf.frames++;
            level_perf.elapsed += frame_us;
            level_perf.work += work_us;
            if (work_us > level_perf.peak) {
                level_perf.peak = work_us;
                level_perf.peak_wait_us = swap_wait_us;
#if SC_PROFILE
                level_perf.peak_main_ticks = main_thread_ticks() - main_start;
                level_perf.peak_audio_ticks = sc_audio_thread_ticks() - audio_start;
#endif
            }
            if (frame_us > 35000) level_perf.slow++;
        }
        if (bench_active) {
            bench_frames++;
            bench_work_total += work_us;
            if (work_us > bench_max_work) bench_max_work = work_us;
            if (frame_us > bench_max_frame) bench_max_frame = frame_us;
        }
        if (frame++ == 60) {
            bench_start = sceKernelGetSystemTimeLow();
            bench_active = 1;
        }
    }

    if (bench_active && bench_frames > 0) {
        unsigned int elapsed_us = sceKernelGetSystemTimeLow() - bench_start;
        float avg_fps = elapsed_us ? (float)bench_frames * 1000000.0f / (float)elapsed_us : 0.0f;
        unsigned int avg_work_us = bench_work_total / bench_frames;
        log_line("supercow_perf.log",
                 "build=%d frames=%u elapsed_us=%u avg_fps=%.2f avg_work_us=%u max_work_us=%u max_frame_us=%u target_fps=30",
                 BUILD_NUM, bench_frames, elapsed_us, avg_fps, avg_work_us, bench_max_work, bench_max_frame);
    }
    sc_prof_flush(); /* final profiler window (no-op in release) */
#ifdef SC_ENABLE_AUDIO
    sc_audio_shutdown();
#endif
    sceGuDisplay(GU_FALSE);
    sceGuTerm();
    switch (asset_group) {
    case ASET_MENU:   menu_assets_free(); break;
    case ASET_INTRO:  intro_assets_free(); break;
    case ASET_MAP:    map_assets_free(); break;
    case ASET_LEVEL:  free_level_assets(); break;
    case ASET_ENDING: ending_assets_free(); break;
    default: break;
    }
    asset_group = ASET_NONE;
    font_pages_free();
    free(font_glyphs);
    font_glyphs = NULL;
    {
        int i;
        for (i = 0; i < SC_STR_COUNT; i++) {
            free(menu_str[i]);
            menu_str[i] = NULL;
        }
    }
    comics_data_free();
    sceKernelExitGame();
    return 0;
}
