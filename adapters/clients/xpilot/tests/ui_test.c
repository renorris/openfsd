/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The screen edits against the resource table of the official program:
 *   ui_test EXE_IMAGE OUTDIR   (EXE_IMAGE: the program laid out as in memory, from tools/image.py) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/rcc.h"
int main(int argc, char **argv)
{
    static const ui_names who = {"Test \"Net\" \\ <b>Caf\xc3\xa9</b> \xf0\x9f\x9b\xa9\n", "Pat O'Neil", "1000016"};
    rcc r, m;
    uint8_t *img, *tree, *data;
    char err[200];
    size_t i, n;
    FILE *f = fopen(argv[1], "rb");
    if (argc != 3 || f == NULL) return 2;
    (void)fseek(f, 0, SEEK_END);
    n = (size_t)ftell(f);
    rewind(f);
    img = malloc(n);
    if (fread(img, 1, n, f) != n) return 2;
    (void)fclose(f);
    r.tree = img + 0x1efbd90;
    r.names = img + 0x1efb3a0;
    r.data = img + 0x1ccc4e0;
    printf("%u nodes, %u bytes\n", (unsigned)rcc_nodes(&r), (unsigned)rcc_data_size(&r));
    if (ui_patch(&r, UI_EDITS, UI_NEDITS, &who, &tree, &data, err, sizeof err) != 0) { printf("FAILED: %s\n", err); return 1; }
    m = r;
    m.tree = tree;
    m.data = data;
    for (i = 0; i < UI_NEDITS; i++) {
        char path[512];
        buf a, b;
        int node = rcc_find(&m, UI_EDITS[i].file);
        if (i > 0 && strcmp(UI_EDITS[i].file, UI_EDITS[i - 1].file) == 0) continue;
        buf_init(&a, 1 << 22);
        buf_init(&b, 1 << 22);
        if (rcc_read(&r, node, &a) != 0 || rcc_read(&m, node, &b) != 0) { printf("FAILED: read\n"); return 1; }
        printf("%-50s %6u -> %6u\n", UI_EDITS[i].file, (unsigned)a.len, (unsigned)b.len);
        (void)snprintf(path, sizeof path, "%s/%s", argv[2], strrchr(UI_EDITS[i].file, '/') + 1);
        f = fopen(path, "wb");
        if (f == NULL) return 2;
        (void)fwrite(b.p, 1, b.len, f);
        (void)fclose(f);
        buf_free(&a);
        buf_free(&b);
    }
    { /* every other file is what it was */
        static const char *const same[] = {"Resources/Components/NearbyAtc.qml", "Resources/Fonts/OpenSans.ttf", "Resources/Scripts/StringUtils.js"};
        for (i = 0; i < 3; i++) {
            buf a, b;
            buf_init(&a, 1 << 22);
            buf_init(&b, 1 << 22);
            if (rcc_read(&r, rcc_find(&r, same[i]), &a) != 0 || rcc_read(&m, rcc_find(&m, same[i]), &b) != 0 || a.len != b.len ||
                a.len == 0 || memcmp(a.p, b.p, a.len) != 0) { printf("FAILED: %s\n", same[i]); return 1; }
            buf_free(&a);
            buf_free(&b);
        }
    }
    free(tree);
    free(data);
    free(img);
    printf("ok\n");
    return 0;
}
