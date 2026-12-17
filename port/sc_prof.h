/* Per-phase frame profiler for real PSP hardware (see DEBUG_PSP.md).
 *
 * PPSSPP answers yes/no questions only; every millisecond number must
 * come from the device. This profiler splits one frame into zones:
 *   UPDATE  - screen update (input+logic); transitions go to LOAD
 *   LOAD    - the part of UPDATE spent inside enter_screen() asset loads
 *   DRAW    - display-list build (sceGuStart .. sceGuFinish)
 *   GE      - sceGuSync wait for the GE (the *tail* only: in GU_DIRECT
 *             mode the GE runs while the CPU builds, so GE < draw+update
 *             does not prove the GE is idle - see optimization notes)
 *   VBLANK  - sceDisplayWaitVblankStart + swap
 *   WORK    - frame_start .. end of GE sync (CPU+GE busy time)
 *   FRAME   - whole frame period including vblank wait
 *
 * Compare WORK, never raw FRAME: at a vsync cap both 40 ms and 70 ms of
 * work can display as the same frame period.
 *
 * Sampling: sceKernelGetSystemTimeLow() (integer microseconds), per
 * phase, never per instance. Samples sit in a ring buffer; every
 * 300 frames (and on every screen change / at exit) one summary line is
 * appended to supercow_prof.log with a single open/write/close,
 * so a hard crash loses at most the current window and the file size
 * is committed on close (crash-safe log discipline).
 *
 * SC_PROFILE=0 (release): every hot-path macro expands to nothing and
 * the arguments are not evaluated - zero cost, zero syscalls.
 */
#ifndef SC_PROF_H
#define SC_PROF_H

#ifndef SC_PROFILE
#define SC_PROFILE 0
#endif

enum {
    SC_PROF_UPDATE = 0,
    SC_PROF_DRAW,
    SC_PROF_GE,
    SC_PROF_VBLANK,
    SC_PROF_LOAD,
    SC_PROF_WORK,
    SC_PROF_FRAME,
    /* Sub-zones inside SC_PROF_DRAW, sampled once per frame by the
     * caller accumulating segment times (level screen only). */
    SC_PROF_DRAW_BG,
    SC_PROF_DRAW_GND,
    SC_PROF_DRAW_OBJ,
    SC_PROF_DRAW_CHR,
    SC_PROF_DRAW_HUD,
    /* GE pass spans from sceGuSignal timestamps (profiler builds,
     * level screen only): pass = max(CPU build of the pass, GE
     * execution) - compare against the matching CPU sub-zone. */
    SC_PROF_GE_BG,
    SC_PROF_GE_WORLD,
    SC_PROF_GE_HUD,
    SC_PROF_GE_TAIL,
    SC_PROF_MAINCPU,
    SC_PROF_AUDIOCPU,
    SC_PROF_ZONE_COUNT
};

#include <pspthreadman.h> /* sceKernelGetSystemTimeLow for SC_PROF_NOW */

#include <pspgu.h> /* sceGuSignal for SC_PROF_GE_SIGNAL */

#if SC_PROFILE
void sc_prof_init(int build_num);
void sc_prof_ge_init(void);       /* after sceGuInit (main calls it) */
void sc_prof_ge_frame_end(void);  /* after sceGuSync in the frame loop */
void sc_prof_flush(void); /* final window at exit */
void sc_prof_breadcrumb(const char *where);
void sc_prof_sample(int zone, unsigned int delta_us);
/* Call right after the update phase when the screen changed (before
 * sampling the LOAD span): flushes the old screen's window (>=30
 * frames) and starts a fresh one, so per-screen numbers never mix. */
void sc_prof_screen_changed(const char *screen);
/* Call once per frame after FRAME is known. */
void sc_prof_frame_end(const char *screen, int visible_ground,
                       unsigned int work_us, unsigned int frame_us);

#define SC_PROF_NOW(var) ((var) = sceKernelGetSystemTimeLow())
#define SC_PROF_GE_SIGNAL(id) sceGuSignal(GU_SIGNAL_NOWAIT, (id))
#define SC_PROF_SAMPLE(zone, delta) sc_prof_sample((zone), (delta))
#define SC_PROF_SCREEN_CHANGED(screen) sc_prof_screen_changed((screen))
#define SC_PROF_FRAME_END(...) sc_prof_frame_end(__VA_ARGS__)
#define SC_PROF_BREADCRUMB(where) sc_prof_breadcrumb((where))
#else
static inline void sc_prof_init(int build_num) { (void)build_num; }
static inline void sc_prof_ge_init(void) {}
static inline void sc_prof_ge_frame_end(void) {}
static inline void sc_prof_flush(void) {}
static inline void sc_prof_breadcrumb(const char *where) { (void)where; }
static inline void sc_prof_screen_changed(const char *screen) { (void)screen; }
#define SC_PROF_NOW(var) ((void)0)
#define SC_PROF_GE_SIGNAL(id) ((void)0)
#define SC_PROF_SAMPLE(zone, delta) ((void)0)
#define SC_PROF_SCREEN_CHANGED(screen) ((void)0)
#define SC_PROF_FRAME_END(...) ((void)0)
#define SC_PROF_BREADCRUMB(where) ((void)0)
#endif

#endif /* SC_PROF_H */
