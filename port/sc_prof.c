/* Implementation of sc_prof.h. Compiled always; the body is empty
 * (stubs in the header) when SC_PROFILE=0. */
#include "sc_prof.h"

#if SC_PROFILE
#include "sc_audio.h"

#include <pspkernel.h>
#include <psppower.h>
#include <pspsysmem.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROF_PATH "supercow_prof.log"
#define PROF_WINDOW 300        /* frames per summary line */
#define PROF_RING 512          /* samples kept per zone (ring) */

/* Zone order matches the enum in sc_prof.h. */
static const char *const zone_name[SC_PROF_ZONE_COUNT] = {
    "upd", "draw", "ge", "vbl", "load", "work", "frame",
    "dbg", "dgnd", "dobj", "dchr", "dhud",
    "gebg", "gewrld", "gehud", "getail", "maincpu", "audiocpu"
};

static int prof_build;
static const char *prof_screen = "?";
static const char *prof_last = "boot";

static unsigned int samples[SC_PROF_ZONE_COUNT][PROF_RING];
static unsigned int zone_count[SC_PROF_ZONE_COUNT]; /* all-time-ish (window) */
static unsigned long long zone_sum[SC_PROF_ZONE_COUNT];
static unsigned int zone_max[SC_PROF_ZONE_COUNT];
static unsigned int ring_pos[SC_PROF_ZONE_COUNT];

static unsigned int win_frames;
static unsigned int win_hitch;      /* work_us > 50 ms */
static unsigned long long win_vis_sum;
static unsigned int win_transitions;
static unsigned int win_slow33;

void sc_prof_breadcrumb(const char *where)
{
    if (where) prof_last = where;
}

void sc_prof_init(int build_num)
{
    FILE *f;
    prof_build = build_num;
    /* Header: proves which EBOOT ran, on what clocks, with how much RAM.
     * sceKernelTotalFreeMemSize/MaxFreeMemSize trends matter more than
     * their absolute reading on this CFW; log them consistently. */
    {
        SceKernelThreadInfo ti;
        int prio = -1;
        memset(&ti, 0, sizeof(ti));
        ti.size = sizeof(ti);
        if (sceKernelReferThreadStatus(sceKernelGetThreadId(), &ti) == 0)
            prio = ti.currentPriority;
        f = fopen(PROF_PATH, "a");
        if (f) {
            fprintf(f,
                    "prof build=%d on=1 cpu_mhz=%d bus_mhz=%d prio=%d free=%d largest=%d\n",
                    build_num,
                    scePowerGetCpuClockFrequencyInt(),
                    scePowerGetBusClockFrequencyInt(),
                    prio,
                    sceKernelTotalFreeMemSize(),
                    sceKernelMaxFreeMemSize());
            fclose(f);
        }
    }
}

void sc_prof_sample(int zone, unsigned int delta_us)
{
    if (zone < 0 || zone >= SC_PROF_ZONE_COUNT) return;
    samples[zone][ring_pos[zone]] = delta_us;
    ring_pos[zone] = (ring_pos[zone] + 1) % PROF_RING;
    zone_count[zone]++;
    zone_sum[zone] += delta_us;
    if (delta_us > zone_max[zone]) zone_max[zone] = delta_us;
}

static void zone_reset(void)
{
    memset(samples, 0, sizeof(samples));
    memset(zone_count, 0, sizeof(zone_count));
    memset(zone_sum, 0, sizeof(zone_sum));
    memset(zone_max, 0, sizeof(zone_max));
    memset(ring_pos, 0, sizeof(ring_pos));
    win_frames = 0;
    win_hitch = 0;
    win_vis_sum = 0;
    win_transitions = 0;
    win_slow33 = 0;
}

/* p95 of the ring contents for one zone (count may exceed the ring;
 * callers use it right before a reset, on a 300-frame window). */
static unsigned int zone_p95(int zone)
{
    unsigned int buf[PROF_RING];
    unsigned int n = zone_count[zone];
    unsigned int i, kept;
    if (n == 0) return 0;
    kept = n < PROF_RING ? n : PROF_RING;
    for (i = 0; i < kept; i++) buf[i] = samples[zone][i];
    /* insertion sort: 300ish elements, once per summary line */
    for (i = 1; i < kept; i++) {
        unsigned int v = buf[i];
        unsigned int j = i;
        while (j > 0 && buf[j - 1] > v) { buf[j] = buf[j - 1]; j--; }
        buf[j] = v;
    }
    return buf[(kept * 95) / 100 < kept ? (kept * 95) / 100 : kept - 1];
}

static unsigned int zone_avg(int zone)
{
    return zone_count[zone] ? (unsigned int)(zone_sum[zone] / zone_count[zone]) : 0;
}

static const char *verdict(void)
{
    unsigned int upd = zone_avg(SC_PROF_UPDATE);
    unsigned int draw = zone_avg(SC_PROF_DRAW);
    unsigned int ge = zone_avg(SC_PROF_GE);
    unsigned int work = zone_avg(SC_PROF_WORK);
    unsigned int frame = zone_avg(SC_PROF_FRAME);
    if (win_frames && frame < 20000)
        return "VBLANK-BOUND"; /* done early, waiting: spend the headroom */
    if (win_frames && win_hitch * 20 > win_frames)
        return "HITCH"; /* >5% frames over 50 ms work: transitions/loads */
    if (ge > upd + draw && work && ge * 100 > work * 35)
        return "GE-TAIL-BOUND";
    if (upd >= draw)
        return "CPU-UPDATE";
    return "CPU-DRAW";
}

static void prof_flush_window(const char *screen, int is_final)
{
    FILE *f;
    unsigned int n = win_frames;
    if (n == 0) return;
    unsigned int audio_late = 0, audio_under = 0, audio_maxprod = 0;
    sc_audio_get_stats(&audio_late, &audio_under, &audio_maxprod);
    f = fopen(PROF_PATH, "a");
    if (!f) return;
    fprintf(f,
            "prof build=%d scr=%s n=%u final=%d trans=%u hitch=%u "
            "fps=%.1f workfps=%.1f "
            "upd=%u/%u draw=%u/%u bg=%u gnd=%u obj=%u chr=%u hud=%u gebg=%u gewrld=%u gehud=%u getail=%u ge=%u/%u vbl=%u load=%u/%u(n%u) "
            "work=%u/%u/%u frame=%u/%u/%u vis=%u free=%d largest=%d "
            "maincpu=%u audiocpu=%u slow33=%u bg_max=%u gnd_max=%u obj_max=%u chr_max=%u hud_max=%u audiolate=%u audiounder=%u audiomax_us=%u last=%s verdict=%s\n",
            prof_build, screen ? screen : prof_screen, n, is_final,
            win_transitions, win_hitch,
            (double)n * 1000000.0 / (double)(zone_sum[SC_PROF_FRAME] ? zone_sum[SC_PROF_FRAME] : 1),
            (double)n * 1000000.0 / (double)(zone_sum[SC_PROF_WORK] ? zone_sum[SC_PROF_WORK] : 1),
            zone_avg(SC_PROF_UPDATE), zone_max[SC_PROF_UPDATE],
            zone_avg(SC_PROF_DRAW), zone_max[SC_PROF_DRAW],
            zone_avg(SC_PROF_DRAW_BG), zone_avg(SC_PROF_DRAW_GND),
            zone_avg(SC_PROF_DRAW_OBJ), zone_avg(SC_PROF_DRAW_CHR),
            zone_avg(SC_PROF_DRAW_HUD),
            zone_avg(SC_PROF_GE_BG), zone_avg(SC_PROF_GE_WORLD),
            zone_avg(SC_PROF_GE_HUD), zone_avg(SC_PROF_GE_TAIL),
            zone_avg(SC_PROF_GE), zone_max[SC_PROF_GE],
            zone_avg(SC_PROF_VBLANK),
            zone_avg(SC_PROF_LOAD), zone_max[SC_PROF_LOAD],
            zone_count[SC_PROF_LOAD],
            zone_avg(SC_PROF_WORK), zone_p95(SC_PROF_WORK), zone_max[SC_PROF_WORK],
            zone_avg(SC_PROF_FRAME), zone_p95(SC_PROF_FRAME), zone_max[SC_PROF_FRAME],
            n ? (unsigned int)(win_vis_sum / n) : 0,
            sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize(),
            zone_avg(SC_PROF_MAINCPU), zone_avg(SC_PROF_AUDIOCPU),
            win_slow33,
            zone_max[SC_PROF_DRAW_BG], zone_max[SC_PROF_DRAW_GND],
            zone_max[SC_PROF_DRAW_OBJ], zone_max[SC_PROF_DRAW_CHR],
            zone_max[SC_PROF_DRAW_HUD],
            audio_late, audio_under, audio_maxprod,
            prof_last ? prof_last : "?", verdict());
    fclose(f);
    (void)zone_name;
}

void sc_prof_flush(void)
{
    if (win_frames >= 1) prof_flush_window(prof_screen, 1);
    zone_reset();
}

/* GE pass timing via display-list signals. Callbacks run in interrupt
 * context: store a timestamp, nothing else (never flush/log here). */
#define PROF_GE_MAX_ID 8
static volatile unsigned int ge_sig_t[PROF_GE_MAX_ID];
static volatile unsigned int ge_fin_t;

static void prof_ge_on_signal(int id)
{
    if (id >= 0 && id < PROF_GE_MAX_ID)
        ge_sig_t[id] = sceKernelGetSystemTimeLow();
}

static void prof_ge_on_finish(int id)
{
    (void)id;
    ge_fin_t = sceKernelGetSystemTimeLow();
}

void sc_prof_ge_init(void)
{
    sceGuSetCallback(GU_CALLBACK_SIGNAL, prof_ge_on_signal);
    sceGuSetCallback(GU_CALLBACK_FINISH, prof_ge_on_finish);
}

void sc_prof_ge_frame_end(void)
{
    /* Pass i runs signal[i] -> signal[i+1]; last pass -> FINISH.
     * Signals 1..3 are inserted by the level screen only, so menu/
     * map frames (no stamps) simply sample nothing. */
    static const int pass_zone[4] = {
        SC_PROF_GE_BG, SC_PROF_GE_WORLD, SC_PROF_GE_HUD, SC_PROF_GE_TAIL
    };
    unsigned int stamps[5];
    int i;
    for (i = 0; i < 4; i++) stamps[i] = ge_sig_t[i];
    stamps[4] = ge_fin_t;
    for (i = 0; i < 4; i++) {
        if (stamps[i] && stamps[i + 1] && stamps[i + 1] >= stamps[i])
            sc_prof_sample(pass_zone[i], stamps[i + 1] - stamps[i]);
    }
    for (i = 0; i < PROF_GE_MAX_ID; i++) ge_sig_t[i] = 0;
    ge_fin_t = 0;
}

void sc_prof_screen_changed(const char *screen)
{
    if (win_frames >= 30) prof_flush_window(prof_screen, 0);
    zone_reset();
    win_transitions = 1;
    if (screen) prof_screen = screen;
}

void sc_prof_frame_end(const char *screen, int visible_ground,
                       unsigned int work_us, unsigned int frame_us)
{
    if (screen) prof_screen = screen;
    sc_prof_sample(SC_PROF_WORK, work_us);
    sc_prof_sample(SC_PROF_FRAME, frame_us);
    if (work_us > 50000) win_hitch++;
    if (work_us > 33300) win_slow33++;
    if (visible_ground > 0) win_vis_sum += (unsigned int)visible_ground;
    win_frames++;

    if (win_frames >= PROF_WINDOW) {
        prof_flush_window(prof_screen, 0);
        zone_reset();
    }
}

#endif /* SC_PROFILE */
