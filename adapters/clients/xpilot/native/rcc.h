/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Qt's compiled-in resource table (format 3), read and patched in memory; and text edits of the files in
 * it. Pure: no I/O, no Windows. tests/ui_test.c runs it against the table of the official program. */
#ifndef XP_RCC_H
#define XP_RCC_H
#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "core/text.h"

typedef struct { const uint8_t *tree, *names, *data; } rcc;

int rcc_find(const rcc *r, const char *path);            /* "a/b/c.qml": the file's node, or -1 */
int rcc_read(const rcc *r, int node, buf *out);          /* its contents, unpacked; 0 or -1 */
size_t rcc_nodes(const rcc *r);                          /* in the tree */
size_t rcc_data_size(const rcc *r);                      /* bytes of data the files use */

/* One edit: find `scope`, which must be in the file exactly once, and from there on the first `anchor` (NULL: the
 * scope itself); put `text` before it, after it or in its place. @NET@, @NAME@ and @CID@ in the text become the
 * network's name, the user's name and their CID, and the marks of UI_WORDS the texts of locale/, all of them escaped for a
 * string literal in double quotes. */
enum { ED_AFTER, ED_BEFORE, ED_REPLACE };
typedef struct { const char *file, *scope, *anchor; int op; const char *text; } ui_edit;
typedef struct { const char *network, *name, *cid; } ui_names;
typedef struct { const char *mark; text_ref text; } ui_word;

/* All edits or none. 0: *tree and *data are new (malloc) and replace r's; -1: err says which edit did not fit. */
int ui_patch(const rcc *r, const ui_edit *e, size_t n, const ui_names *who, uint8_t **tree, uint8_t **data,
             char *err, size_t err_cap);

int inflate_zlib(const uint8_t *in, size_t n, uint8_t *out, size_t out_n); /* exactly out_n bytes, or -1 */

extern const ui_edit UI_EDITS[];
extern const size_t UI_NEDITS;
extern const ui_word UI_WORDS[];
extern const size_t UI_NWORDS;
#endif
