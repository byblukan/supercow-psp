#include "sc_text.h"
#include <assert.h>
#include <stdio.h>
#include <stdint.h>

static unsigned short advances[65536];

static float metric(int cp)
{
    return advances[cp];
}

static float fixed(int cp)
{
    (void)cp;
    return 1;
}

static unsigned read16(FILE *f)
{
    uint16_t val;
    assert(fread(&val, sizeof(val), 1, f) == 1);
    return val;
}

static int count_lines(const char *p, float limit)
{
    int lines = 0;
    while (p) {
        SCTextLine line = sc_next_line(p, limit, metric);
        assert(!line.next || line.next > p);
        float width = 0;
        const char *q = line.begin;
        while (q < line.end) {
            int cp = sc_decode(&q);
            assert(cp != 0xfffd);
            width += metric(cp);
        }
        assert(q == line.end && width <= limit);
        lines++;
        p = line.next;
    }
    return lines;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    const char *sample = "Я и мы\r\n\nТест";
    SCTextLine line = sc_next_line(sample, 5, fixed);
    assert(line.end - sample == (ptrdiff_t)strlen("Я и"));
    assert(!strcmp(line.next, "мы\r\n\nТест"));
    line = sc_next_line(line.next, 5, fixed);
    assert(!strcmp(line.next, "\nТест"));
    line = sc_next_line(line.next, 5, fixed);
    assert(line.begin == line.end && !strcmp(line.next, "Тест"));
    line = sc_next_line("абвгд", 2, fixed);
    assert(!strcmp(line.next, "вгд"));
    line = sc_next_line("д", 0.1f, fixed);
    assert(!line.next && line.end - line.begin == 2);

    FILE *f = fopen(argv[1], "rb");
    assert(f && fseek(f, 6, SEEK_SET) == 0);
    unsigned height = read16(f), pages = read16(f);
    assert(height && fseek(f, 2 + pages * 4, SEEK_CUR) == 0);
    uint32_t count;
    assert(fread(&count, sizeof(count), 1, f) == 1);
    for (unsigned i = 0; i < count; i++) {
        unsigned cp = read16(f);
        assert(!fseek(f, 12, SEEK_CUR));
        advances[cp] = read16(f);
        assert(!fseek(f, 4, SEEK_CUR));
    }
    fclose(f);
    assert(metric(0x410) > 0 && metric(' ') > 0);
    f = fopen(argv[2], "rb");
    assert(f && !fseek(f, 6, SEEK_SET));
    unsigned entries = read16(f);
    assert(entries == 60);
    for (unsigned i = 0; i < entries; i++) {
        char text[1025];
        unsigned len = read16(f);
        assert(len < sizeof(text) && fread(text, 1, len, f) == len);
        text[len] = 0;
        float size = 16;
        while (size > 8 && count_lines(text, 137.f * height / size) * (size + 1) - 1 > 120)
            size -= 0.5f;
        assert(count_lines(text, 137.f * height / size) * (size + 1) - 1 <= 120);
    }
    fclose(f);
    puts("PASS: UTF-8 wrapping and all 60 diary slots with packaged font metrics");
}
