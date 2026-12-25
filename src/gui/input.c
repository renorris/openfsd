/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Input between frames, in order: see input.h. */
#include "gui/input.h"

#include <stddef.h>

#define ROOM_FOR_UPS 64u /* only for buttons and keys that go up: none stays down for ever */

int gin_latin(const char *const name[26])
{
    int i, other = 0;
    for (i = 0; i < 26; i++) { /* from U+0370 on: Greek, Cyrillic and all after them */
        const unsigned char *z = (const unsigned char *)name[i];
        other += z != NULL && (z[0] >= 0xCE || (z[0] == 0xCD && z[1] >= 0xB0)) && (z[0] & 0xC0) == 0xC0;
    }
    return other <= 13;
}

int gin_key_char(int key, const char *name, int latin)
{
    int plain = key > ' ' && key < 0x7F, c;
    if (name == NULL || name[0] == '\0')
        return key >= 'A' && key <= 'Z' ? key : 0;
    if (!latin && plain)
        return key;
    c = (unsigned char)name[0];
    if (name[1] != '\0' || c <= ' ' || c >= 0x7F)
        return 0;
    return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
}

void gin_put(gin *g, const gin_event *e)
{
    int up = (e->kind == GIN_BUTTON || e->kind == GIN_KEY || e->kind == GIN_MOD) && !e->down;
    if (e->kind == GIN_REPEAT && (g->n > 0 || g->keys > 0))
        return; /* it would go on after the key is up */
    if (e->kind == GIN_MOVE && g->n > 0) {
        gin_event *last = &g->q[(g->head + g->n - 1u) % GIN_MAX];
        if (last->kind == GIN_MOVE) {
            *last = *e;
            return;
        }
    }
    if (g->n >= (up ? GIN_MAX : GIN_MAX - ROOM_FOR_UPS))
        return;
    g->q[(g->head + g->n) % GIN_MAX] = *e;
    g->n++;
}

static int utf8_len(int cp) { return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4; }

/* May e join what this frame has? */
static int fits(const gin *g, const gin_event *e)
{
    switch (e->kind) {
    case GIN_MOVE: return !g->pressed; /* a press counts where the pointer was */
    case GIN_BUTTON:
        return (g->buttons & 1u << ((unsigned)e->code & 31u)) == 0 && (!e->down || (g->keys == 0 && g->text == 0));
    case GIN_KEY:
    case GIN_REPEAT: return !e->down || (g->keys == 0 && g->text == 0 && !g->pressed);
    case GIN_MOD: return g->keys == 0;
    case GIN_TEXT: return g->keys == 0 && !g->pressed && g->text + utf8_len(e->code) <= GIN_TEXT_BYTES;
    case GIN_CHORD: return g->keys == 0 && g->text == 0 && !g->pressed;
    }
    return 1;
}

int gin_next(gin *g, gin_event *e)
{
    if (g->n == 0 || !fits(g, &g->q[g->head]))
        return 0;
    *e = g->q[g->head];
    g->q[g->head].code = 0; /* perhaps a letter of a password */
    g->head = (g->head + 1u) % GIN_MAX;
    g->n--;
    switch (e->kind) {
    case GIN_MOVE:
    case GIN_MOD: break;
    case GIN_BUTTON:
        g->buttons |= 1u << ((unsigned)e->code & 31u);
        g->pressed |= e->down;
        break;
    case GIN_KEY:
    case GIN_REPEAT: g->keys += e->down != 0; break;
    case GIN_TEXT: g->text += utf8_len(e->code); break;
    case GIN_CHORD: /* what is typed after it may be for another field */
        g->chord = e->code;
        g->mods = e->down;
        g->keys++;
        break;
    }
    return 1;
}

void gin_frame(gin *g)
{
    g->buttons = 0;
    g->pressed = g->keys = g->text = 0;
    g->chord = g->mods = 0;
}
