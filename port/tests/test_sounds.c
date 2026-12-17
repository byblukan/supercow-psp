#include "../sc_game.h"
#include "../sc_ima.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *names[] = {
#define SC_SOUND(id, file) [SC_SFX_##id] = #file,
#include "../sc_sounds.def"
#undef SC_SOUND
    "mapopenlevel", "levelcomplete", "ExpSalute1", "ExpSalute2",
};

static void check_files(const char *dir)
{
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s.ima", dir, names[i]);
        FILE *f = fopen(path, "rb");
        assert(f);
        unsigned char block[SC_IMA_BYTES];
        short pcm[SC_IMA_FRAMES];
        int peak = 0;
        size_t bytes;
        while ((bytes = fread(block, 1, sizeof(block), f))) {
            assert(bytes == sizeof(block) && block[2] <= 88 && block[3] == 0);
            sc_ima_decode(block, pcm);
            for (int j = 0; j < SC_IMA_FRAMES; j++)
                if (pcm[j] > peak) peak = pcm[j];
        }
        assert(feof(f) && peak > 0);
        fclose(f);
    }
}

static void setup(SCGame *g, SCLevel *l, SCLevelObject *obj, const char *name)
{
    memset(l, 0, sizeof(*l));
    memset(obj, 0, 2 * sizeof(*obj));
    l->objects = obj;
    l->object_count = 2;
    strcpy(obj[0].name, "start");
    strcpy(obj[1].name, name);
    obj[1].rect[0] = -2; obj[1].rect[2] = 2;
    obj[1].rect[1] = 12; obj[1].rect[3] = 6;
    assert(!sc_game_init(g, l));
    g->y = 8;
}

static void check_events(void)
{
    static const struct { const char *object, *sound; } cases[] = {
        {"coin1","bonuscoin1"}, {"coin2","bonuscoin2"}, {"coin3","bonuscoin3"},
        {"gem1","bonusgem"}, {"gem3","bonusgem"}, {"gold","bonustreasure"},
        {"sack","bonustreasure"}, {"key","key"}, {"secret","secretfound"},
        {"aid","poweruphealth"}, {"pack","powerupkefir"}, {"life","poweruplife"},
        {"megajump","powerupmegajump"}, {"horseshoe","powerupshoe"},
        {"firmness","powerupfirmness"}, {"checkpoint2","checkpont2"}
    };
    SCGame g;
    SCLevel l;
    SCLevelObject obj[2];
    for (unsigned i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        setup(&g, &l, obj, cases[i].object);
        sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
        assert(g.sound_events && !(g.sound_events & (g.sound_events - 1)));
        assert(!strcmp(names[__builtin_ctzll(g.sound_events)], cases[i].sound));
        sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
        assert(!g.sound_events);
        sc_game_free(&g);
    }
    setup(&g, &l, obj, "checkpoint");
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(g.sound_events == (SC_EVENT(CHECKPOINT) | SC_EVENT(CHECKPOINT2)));
    for (int i = 0; i < 4; ++i) {
        g.on_ground = 1;
        g.jump_was_down = 0;
        sc_game_update(&g, &l, 1.f/60, 0,0,1,0);
        assert(g.sound_events == (SC_EVENT(JUMP) << (i % 3)));
    }
    sc_game_free(&g);
    setup(&g, &l, obj, "flycatcher");
    g.y = 6;
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(g.sound_events & SC_EVENT(FLYCATCHERBITE));
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(!(g.sound_events & SC_EVENT(FLYCATCHERBITE)));
    sc_game_free(&g);
    setup(&g, &l, obj, "dog");
    g.monster_voice_delay = 0;
    g.x = 50;
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(!(g.sound_events & SC_EVENT(DOGVOICE)));
    g.monster_voice_delay = 0;
    g.x = 8;
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(g.sound_events & SC_EVENT(DOGVOICE));
    sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
    assert(!(g.sound_events & SC_EVENT(DOGVOICE)));
    sc_game_free(&g);
    setup(&g, &l, obj, "fire");
    for (int i = 0; i < 8; ++i) {
        g.hurt_timer = 0;
        g.health = 100;
        sc_game_update(&g, &l, 1.f/60, 0,0,0,0);
        assert(g.sound_events == (SC_EVENT(HURT) << (i % 7)));
    }
    sc_game_free(&g);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    check_files(argv[1]);
    check_events();
    printf("PASS: %zu sound files, pickups, checkpoints, jump and hurt cycles\n", sizeof(names) / sizeof(names[0]));
}
