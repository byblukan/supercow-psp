#include "../sc_level.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char test_path[] = "/tmp/supercow-level.XXXXXX";

static void remove_test_level(void)
{
    unlink(test_path);
}

static void write_row(FILE *f, int layer, int row)
{
    int x;
    for (x = 0; x < SC_LEVEL_W; x++) {
        char c = '0';
        if (layer == 0 && row == 0 && x == 0) c = '1';
        if (layer == 0 && row == 63 && x == 255) c = '2';
        if (layer == 5 && row == 32 && x == 128) c = '3';
        fputc(c, f);
    }
    fputs("\r\n", f);
}

static void write_test_level(void)
{
    FILE *f = fopen(test_path, "wb");
    int layer, row;
    if (!f) { perror("fopen"); exit(2); }

    fputs("levelname=Testlevel\r\n", f);
    fputs("numlevelobjs=2\r\n\r\n", f);
    fputs("curlevelback=3\r\n\r\n", f);
    fputs("curleveltask=1\r\n\r\n", f);
    fputs("curlevelmusic=2\r\n\r\n", f);

    fputs("<obj0/>\r\n    name=player\r\n"
          "    rect={1.50,2.50,3.50,4.50}\r\n"
          "    drawlayer=4\r\n    rotation=0.125\r\n"
          "    endpos={5.00,6.00}\r\n    invertobj=1\r\n"
          "    extraparam=tip_1_1_1\r\n\r\n</obj0>\r\n\r\n\r\n", f);
    fputs("<obj1/>\r\n    name=cow_enemy\r\n"
          "    rect={10.00,20.00,30.00,40.00}\r\n"
          "    drawlayer=2\r\n    rotation=0.000\r\n"
          "    endpos={0.00,0.00}\r\n    invertobj=0\r\n"
          "</obj1>\r\n\r\n\r\n", f);

    for (layer = 0; layer < SC_LEVEL_LAYERS; layer++) {
        fprintf(f, "groundlayer%d=\r\n", layer);
        for (row = 0; row < SC_LEVEL_H; row++) write_row(f, layer, row);
        fputs("\r\n", f);
    }
    fclose(f);
}

static int check(int cond, const char *what)
{
    printf("%-44s %s\n", what, cond ? "OK" : "FAIL");
    return cond ? 0 : 1;
}

int main(void)
{
    SCLevel level;
    FILE *f;
    int failures = 0;
    int fd = mkstemp(test_path);
    if (fd < 0) { perror("mkstemp"); return 2; }
    close(fd);
    atexit(remove_test_level);

    write_test_level();
    printf("test file: %s\n\n", test_path);

    if (sc_level_load(&level, test_path) != 0) {
        printf("load FAILED: %s\n", sc_level_error());
        return 2;
    }

    failures += check(strcmp(level.name, "Testlevel") == 0, "levelname");
    failures += check(level.background == 3, "curlevelback");
    failures += check(level.task == 1, "curleveltask");
    failures += check(level.music == 2, "curlevelmusic");
    failures += check(level.object_count == 2, "object count");

    if (level.object_count == 2) {
        SCLevelObject *a = &level.objects[0];
        SCLevelObject *b = &level.objects[1];
        failures += check(strcmp(a->name, "player") == 0, "obj0 name");
        failures += check(a->rect[0] == 1.5f && a->rect[3] == 4.5f, "obj0 rect");
        failures += check(a->draw_layer == 4, "obj0 drawlayer");
        failures += check(a->rotation == 0.125f, "obj0 rotation");
        failures += check(a->end_pos[0] == 5.0f && a->end_pos[1] == 6.0f, "obj0 endpos");
        failures += check(a->inverted == 1, "obj0 invertobj");
        failures += check(strcmp(a->extra, "tip_1_1_1") == 0, "obj0 extraparam");
        failures += check(strcmp(b->name, "cow_enemy") == 0, "obj1 name");
        failures += check(b->inverted == 0 && b->extra[0] == '\0', "obj1 defaults");
    }

    /* Text rows are top-first (Xbox LevelReader order 63..0); storage is
     * bottom-up, so fixture text row 0 lands in storage row 63, text row
     * 63 in storage row 0, and text row 32 in storage row 31. */
    failures += check(level.ground[0][63][0] == 1, "ground[0][63][0] (text row 0)");
    failures += check(level.ground[0][0][255] == 2, "ground[0][0][255] (text row 63)");
    failures += check(level.ground[5][31][128] == 3, "ground[5][31][128] (text row 32)");
    failures += check(level.ground[1][10][10] == 0, "ground untouched cell");

    sc_level_free(&level);

    f = fopen(test_path, "wb");
    if (!f) { perror("fopen invalid-count fixture"); return 2; }
    fputs("numlevelobjs=4097\r\n", f);
    fclose(f);
    failures += check(sc_level_load(&level, test_path) != 0 &&
                      strstr(sc_level_error(), "invalid object count") != NULL,
                      "reject unreasonable object count");
    sc_level_free(&level);

    f = fopen(test_path, "wb");
    if (!f) { perror("fopen duplicate-count fixture"); return 2; }
    fputs("numlevelobjs=1\n<obj0/>\nname=player\n</obj0>\n"
          "numlevelobjs=2\n<obj1/>\nname=enemy\n</obj1>\n", f);
    fclose(f);
    failures += check(sc_level_load(&level, test_path) != 0 && level.objects == NULL &&
                      strstr(sc_level_error(), "invalid object count") != NULL,
                      "reject duplicate object count and free objects");
    sc_level_free(&level);

    f = fopen(test_path, "wb");
    if (!f) { perror("fopen invalid-number fixture"); return 2; }
    fputs("numlevelobjs=nan\n<obj0/>\nname=player\n</obj0>\n", f);
    fclose(f);
    failures += check(sc_level_load(&level, test_path) != 0 &&
                      strstr(sc_level_error(), "invalid object count") != NULL,
                      "reject non-finite object count");
    sc_level_free(&level);

    printf("\n%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
