#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>
#include "sc_save.h"

int main(void)
{
    char dir[] = "/tmp/sc-save-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir));
    save_load();
    assert(save_data.lives == 3);
    for (int version = 1; version <= 2; ++version) {
        SCSaveData old = {.magic=SC_SAVE_MAGIC, .version=version, .last_index=4,
                          .total_score=1234, .sound_vol=8, .music_vol=2};
        old.completed[3] = old.trophies[1] = 1;
        size_t bytes = version == 1 ? 80 : 108;
        FILE *f = fopen("supercow_save.bin", "wb");
        assert(f && fwrite(&old, bytes, 1, f) == 1);
        fclose(f);
        save_load();
        assert(save_data.version == 3 && save_data.lives == 3);
        assert(save_data.completed[3] && save_data.total_score == 1234 && save_data.last_index == 4);
        if (version == 2)
            assert(save_data.trophies[1] && save_data.sound_vol == 8 && save_data.music_vol == 2);
    }
    for (int lives = 7; lives >= 0; --lives) {
        save_data.lives = lives;
        save_write();
        memset(&save_data, 0, sizeof(save_data));
        save_load();
        assert(save_data.lives == (lives ? lives : SC_INITIAL_LIVES));
        assert(save_data.completed[3] && save_data.trophies[1]);
    }
    assert(!unlink("supercow_save.bin") && !chdir("/") && !rmdir(dir));
    puts("PASS: save migration and campaign lives");
}
