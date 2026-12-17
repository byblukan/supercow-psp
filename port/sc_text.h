#ifndef SC_TEXT_H
#define SC_TEXT_H
#include <stddef.h>
#include <string.h>

/* A span references the original UTF-8 bytes. The diary can reveal a
   prefix without reflowing the rest of the paragraph at each keystroke. */
typedef struct { const char *begin, *end, *next; } SCTextLine;
typedef float (*SCAdvance)(int cp);

static inline int sc_decode(const char **cursor)
{
    const unsigned char *p = (const unsigned char *)*cursor;
    unsigned int cp = *p;
    if (!cp) return 0;
    (*cursor)++;
    if (cp < 128) return cp;
    int extra = cp >= 0xc2 && cp <= 0xdf ? 1 :
                cp >= 0xe0 && cp <= 0xef ? 2 :
                cp >= 0xf0 && cp <= 0xf4 ? 3 : 0;
    if (!extra) return 0xfffd;
    cp &= 0x7f >> (extra + 1);
    for (int i = 1; i <= extra; i++) {
        if ((p[i] & 0xc0) != 0x80) return 0xfffd;
        cp = (cp << 6) | (p[i] & 63);
    }
    *cursor += extra;
    return cp <= 0xffff ? (int)cp : 0xfffd;
}

static inline SCTextLine sc_next_line(const char *p, float limit, SCAdvance advance)
{
    while (*p == ' ' || *p == '\t') p++;
    const char *begin = p, *end = p, *word = p, *last = p;
    float width = 0;
    while (*p && *p != '\n' && *p != '\r') {
        if (*p == ' ' || *p == '\t') {
            last = end;
            do { width += advance(' '); p++; } while (*p == ' ' || *p == '\t');
            word = p;
            continue;
        }
        const char *before = p;
        width += advance(sc_decode(&p));
        if (width > limit && before > begin) {
            if (word > begin) return (SCTextLine){begin, last, word};
            return (SCTextLine){begin, before, before};
        }
        end = p;
    }
    if (!*p) return (SCTextLine){begin, end, NULL};
    if (*p++ == '\r' && *p == '\n') p++;
    return (SCTextLine){begin, end, p};
}
#endif
