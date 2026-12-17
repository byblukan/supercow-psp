#include "sc_level.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <math.h>

static char sc_error[256] = "";

const char *sc_level_error(void) { return sc_error; }

static void set_error(const char *msg)
{
    snprintf(sc_error, sizeof(sc_error), "%s", msg);
}

static char *skip_bom(char *p, long size)
{
    if (size >= 3 && (unsigned char)p[0] == 0xEF &&
        (unsigned char)p[1] == 0xBB &&
        (unsigned char)p[2] == 0xBF)
        return p + 3;
    return p;
}

/* C# StreamReader reads to "\r" only; we split on \n and trim \r as well. */
static char *next_line(char **cursor, char *end)
{
    char *p = *cursor;
    char *line;
    if (p >= end) return NULL;
    line = p;
    while (p < end && *p != '\n' && *p != '\r') p++;
    if (p < end) {
        if (*p == '\r') p++;
        if (p < end && *p == '\n') p++;
    }
    *cursor = p;
    return line;
}

static int line_len(const char *s, const char *end)
{
    const char *p = s;
    while (p < end && *p != '\0' && *p != '\r' && *p != '\n') p++;
    return (int)(p - s);
}

static int is_field(const char *line, int len, const char *key)
{
    size_t klen = strlen(key);
    return len >= (int)klen && memcmp(line, key, klen) == 0;
}

static void copy_field(char *dst, size_t dst_size,
                       const char *line, int len, const char *key)
{
    size_t klen = strlen(key);
    int start = (int)klen;
    int value_len = len - start;
    while (value_len > 0 && isspace((unsigned char)line[len - 1])) { len--; value_len--; }
    while (value_len > 0 && isspace((unsigned char)line[start])) { start++; value_len--; }
    if (value_len > (int)dst_size - 1) value_len = (int)dst_size - 1;
    memcpy(dst, line + start, value_len);
    dst[value_len] = '\0';
}

static double parse_number(const char *line, int len, const char *key)
{
    char tmp[64];
    char *end;
    double value;
    copy_field(tmp, sizeof(tmp), line, len, key);
    value = strtod(tmp, &end);
    return end != tmp && *end == '\0' ? value : NAN;
}

static int parse_int(const char *line, int len, const char *key)
{
    double value = parse_number(line, len, key);
    return isfinite(value) && value >= INT_MIN && value <= INT_MAX ? (int)value : 0;
}

static float parse_float(const char *line, int len, const char *key)
{
    char tmp[64];
    copy_field(tmp, sizeof(tmp), line, len, key);
    if (!tmp[0]) return 0.0f;
    return (float)strtod(tmp, NULL);
}

/* Handles "{1.00,2.00,3.00,4.00}" and "(1,2)" the same way as the C# code. */
static int parse_float_array(const char *line, int len, const char *key,
                             float *out, int max_count)
{
    char tmp[256];
    char *p;
    int n = 0;

    copy_field(tmp, sizeof(tmp), line, len, key);
    p = strpbrk(tmp, "{(");
    if (!p) return 0;
    p++;
    while (*p && n < max_count) {
        char *end;
        double v = strtod(p, &end);
        if (end == p) break;
        out[n++] = (float)v;
        p = end;
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
    }
    return n;
}

static int parse_layer_index(const char *line, int len)
{
    int i;
    for (i = 0; i < SC_LEVEL_LAYERS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "groundlayer%d=", i);
        if (is_field(line, len, key)) return i;
    }
    return -1;
}

static int parse_ground_row(SCLevel *level, int layer, int row,
                            const char *line, int len)
{
    int x;
    if (len < SC_LEVEL_W) return -1;
    for (x = 0; x < SC_LEVEL_W; x++) {
        char c = line[x];
        if (c == '-') level->ground[layer][row][x] = -1;
        else if (c >= '0' && c <= '9') level->ground[layer][row][x] = c - '0';
        else if (c >= 'a' && c <= 'z') level->ground[layer][row][x] = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') level->ground[layer][row][x] = c - 'A' + 36;
        else return -1;
    }
    return 0;
}

int sc_level_load(SCLevel *level, const char *path)
{
    FILE *f;
    char *data = NULL, *cursor, *end, *line;
    long size;
    SCLevelObject obj;
    int in_obj = 0;
    int seen_object_count = 0;
    int object_capacity = 0;
    int rc = -1;

    if (!level || !path) { set_error("bad argument"); return -1; }
    memset(level, 0, sizeof(*level));
    memset(&obj, 0, sizeof(obj));
    sc_error[0] = '\0';

    f = fopen(path, "rb");
    if (!f) { snprintf(sc_error, sizeof(sc_error), "cannot open %s", path); return -1; }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0) {
        set_error("cannot seek level file");
        fclose(f);
        return -1;
    }
    data = (char *)malloc((size_t)size + 1);
    if (!data) { set_error("out of memory"); fclose(f); return -1; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        set_error("short read");
        free(data); fclose(f); return -1;
    }
    fclose(f);
    data[size] = '\0';

    cursor = skip_bom(data, size);
    end = data + size;

    while ((line = next_line(&cursor, end)) != NULL) {
        int len = line_len(line, end);
        int layer;

        /* C# uses IndexOf(prefix), so leading indentation is allowed. */
        while (len > 0 && (*line == ' ' || *line == '\t')) { line++; len--; }

        if (is_field(line, len, "levelname="))
            copy_field(level->name, sizeof(level->name), line, len, "levelname=");
        else if (is_field(line, len, "curlevelback="))
            level->background = parse_int(line, len, "curlevelback=");
        else if (is_field(line, len, "curleveltask="))
            level->task = parse_int(line, len, "curleveltask=");
        else if (is_field(line, len, "curlevelmusic="))
            level->music = parse_int(line, len, "curlevelmusic=");
        else if (is_field(line, len, "numlevelobjs=")) {
            double count = parse_number(line, len, "numlevelobjs=");
            int expected_objects;
            if (seen_object_count || !isfinite(count) || count < 0 ||
                count > SC_LEVEL_MAX_OBJECTS || count != (int)count) {
                set_error("invalid object count");
                goto done;
            }
            seen_object_count = 1;
            expected_objects = (int)count;
            if (expected_objects > object_capacity) {
                SCLevelObject *objects = (SCLevelObject *)realloc(level->objects,
                    (size_t)expected_objects * sizeof(SCLevelObject));
                if (!objects) { set_error("out of memory (objects)"); goto done; }
                level->objects = objects;
                object_capacity = expected_objects;
            }
        }
        else if (is_field(line, len, "<obj")) {
            memset(&obj, 0, sizeof(obj));
            in_obj = 1;
        } else if (is_field(line, len, "name=") && in_obj)
            copy_field(obj.name, sizeof(obj.name), line, len, "name=");
        else if (is_field(line, len, "rect=") && in_obj)
            parse_float_array(line, len, "rect=", obj.rect, 4);
        else if (is_field(line, len, "drawlayer=") && in_obj)
            obj.draw_layer = parse_int(line, len, "drawlayer=");
        else if (is_field(line, len, "rotation=") && in_obj)
            obj.rotation = parse_float(line, len, "rotation=");
        else if (is_field(line, len, "endpos=") && in_obj)
            parse_float_array(line, len, "endpos=", obj.end_pos, 2);
        else if (is_field(line, len, "invertobj=") && in_obj)
            obj.inverted = parse_int(line, len, "invertobj=") != 0;
        else if (is_field(line, len, "extraparam=") && in_obj)
            copy_field(obj.extra, sizeof(obj.extra), line, len, "extraparam=");
        else if (is_field(line, len, "</obj") && in_obj) {
            if (level->object_count >= SC_LEVEL_MAX_OBJECTS) {
                set_error("too many level objects");
                goto done;
            }
            if (level->object_count >= object_capacity) {
                int new_capacity = object_capacity ? object_capacity * 2 : 16;
                SCLevelObject *tmp;
                if (new_capacity > SC_LEVEL_MAX_OBJECTS)
                    new_capacity = SC_LEVEL_MAX_OBJECTS;
                tmp = (SCLevelObject *)realloc(level->objects,
                    (size_t)new_capacity * sizeof(SCLevelObject));
                if (!tmp) { set_error("out of memory (objects)"); goto done; }
                level->objects = tmp;
                object_capacity = new_capacity;
            }
            level->objects[level->object_count++] = obj;
            in_obj = 0;
        } else if ((layer = parse_layer_index(line, len)) >= 0) {
            int row;
            for (row = 0; row < SC_LEVEL_H; row++) {
                char *ground_line = next_line(&cursor, end);
                int glen;
                if (!ground_line) { set_error("truncated ground layer"); goto done; }
                glen = line_len(ground_line, end);
                if (glen == 0) { row--; continue; } /* tolerate blank lines */
                /* Xbox 360 LevelReader reads the ground rows 63..0 (top
                 * row first in the binary), and the PC text .lev keeps the
                 * same top-to-bottom order.  Storage here is bottom-up
                 * (row 0 = lowest cell, world y=(row-32)*4), matching
                 * Ground.ar_ground[][num] in the Xbox build, so text row
                 * `row` lands in storage row 63-row.  Storing it straight
                 * mirrored every level vertically: the painted dirt sat
                 * below/above the rigid+semirigid obstacle surface the
                 * cow actually walks on, leaving grass-topped platform
                 * steps floating over the background meadow. */
                if (parse_ground_row(level, layer, SC_LEVEL_H - 1 - row,
                                     ground_line, glen) != 0) {
                    snprintf(sc_error, sizeof(sc_error), "bad ground row %d in layer %d", row, layer);
                    goto done;
                }
            }
        }
    }

    if (level->object_count == 0) { set_error("no objects parsed"); goto done; }
    rc = 0;

done:
    if (rc != 0) sc_level_free(level);
    free(data);
    return rc;
}

void sc_level_free(SCLevel *level)
{
    if (!level) return;
    free(level->objects);
    level->objects = NULL;
    level->object_count = 0;
}
