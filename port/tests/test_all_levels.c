#include "../sc_level.h"
#include <stdio.h>
#include <dirent.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "../../game-data/game/data/levels";
    DIR *stage;
    struct dirent *st;
    int failures = 0, count = 0;
    stage = opendir(root);
    if (!stage) { perror(root); return 2; }
    while ((st = readdir(stage)) != NULL) {
        char path[512], level[1024];
        DIR *levels;
        struct dirent *lv;
        if (st->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", root, st->d_name);
        levels = opendir(path);
        if (!levels) continue;
        while ((lv = readdir(levels)) != NULL) {
            SCLevel level_data;
            int rc;
            if (strstr(lv->d_name, ".lev") == NULL) continue;
            snprintf(level, sizeof(level), "%s/%s", path, lv->d_name);
            rc = sc_level_load(&level_data, level);
            count++;
            printf("%s: %s", level, rc == 0 ? "OK" : "FAIL");
            if (rc == 0) printf(" objects=%d name=%s", level_data.object_count, level_data.name);
            else { printf(" (%s)", sc_level_error()); failures++; }
            if (rc == 0) sc_level_free(&level_data);
            printf("\n");
        }
        closedir(levels);
    }
    closedir(stage);
    printf("\nlevels=%d failures=%d\n", count, failures);
    return failures ? 1 : 0;
}
