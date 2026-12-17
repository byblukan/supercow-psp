#include "../sc_tex.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PATH "/tmp/test_supercow_texture.scpt"

static int failures;

static void check(int condition, const char *description)
{
    printf("%-52s %s\n", description, condition ? "OK" : "FAIL");
    if (!condition) failures++;
}

static void write_u16(FILE *f, uint16_t value)
{
    fputc((int)(value & 0xFFu), f);
    fputc((int)(value >> 8), f);
}

static void write_u32(FILE *f, uint32_t value)
{
    fputc((int)(value & 0xFFu), f);
    fputc((int)((value >> 8) & 0xFFu), f);
    fputc((int)((value >> 16) & 0xFFu), f);
    fputc((int)(value >> 24), f);
}

static void write_texture(unsigned int w, unsigned int h, unsigned int fmt,
                          size_t payload_size)
{
    FILE *f = fopen(TEST_PATH, "wb");
    size_t i;
    if (!f) { perror(TEST_PATH); exit(2); }
    fwrite("SCPT", 1, 4, f);
    write_u16(f, (uint16_t)w);
    write_u16(f, (uint16_t)h);
    write_u32(f, (uint32_t)fmt);
    for (i = 0; i < payload_size; i++) fputc(0, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    SCTex tex;
    int rc, i;
    memset(&tex, 0, sizeof(tex));

    for (i = 1; i < argc; i++) {
        rc = sc_tex_load_rgba(argv[i], &tex);
        check(rc == 0 && tex.data != NULL && tex.w <= 512 && tex.h <= 512 &&
              tex.swizzled && tex.bytes == 2u * tex.w * tex.h,
              argv[i]);
        sc_tex_free(&tex);
    }

    write_texture(4, 4, 1, 4u * 4u * 2u);
    rc = sc_tex_load_rgba(TEST_PATH, &tex);
    check(rc == 0 && tex.w == 4 && tex.h == 4 && tex.bytes == 32 && tex.data != NULL,
          "valid texture loads with expected dimensions and size");
    sc_tex_free(&tex);

    write_texture(8, 8, 2, 8u * 8u * 2u);
    rc = sc_tex_load_rgba(TEST_PATH, &tex);
    check(rc == 0 && tex.swizzled && tex.bytes == 128,
          "valid swizzled texture loads");
    sc_tex_free(&tex);

    write_texture(32768, 32768, 0, 0);
    rc = sc_tex_load_rgba(TEST_PATH, &tex);
    check(rc == -7 && tex.data == NULL, "oversized texture dimensions rejected");

    write_texture(0, 8, 1, 0);
    check(sc_tex_load_rgba(TEST_PATH, &tex) == -7, "zero texture dimension rejected");

    write_texture(8, 8, 3, 128);
    check(sc_tex_load_rgba(TEST_PATH, &tex) == 0 && tex.swizzled && tex.psm == 0 && tex.bytes == 128,
          "opaque RGB565 texture loads");
    sc_tex_free(&tex);

    write_texture(8, 8, 4, 0);
    check(sc_tex_load_rgba(TEST_PATH, &tex) == -4, "unknown pixel format rejected");

    write_texture(4, 8, 2, 0);
    check(sc_tex_load_rgba(TEST_PATH, &tex) == -7, "unaligned swizzled row rejected");

    write_texture(8, 8, 2, 127);
    check(sc_tex_load_rgba(TEST_PATH, &tex) == -8, "truncated texture payload rejected");

    printf("\n%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
