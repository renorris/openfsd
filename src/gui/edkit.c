/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the sweatbox's editors are made of (edkit.h). */
#include "gui/edkit.h"

#include <limits.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "core/text.h"
#include "text/gui.h"

#define BUBBLE_S 8.0
#define MENU_ROW 26.0f
#define MENU_FIND 14u     /* from so many entries on, typing narrows a menu */
#define SG_ROW 24.0f
#define SG_SEEN 8
#define LABEL_W 92.0f
#define WRAP_LEFT 14.0f   /* a line is broken before the next character would push it out of the box */

/* ---- small things ---------------------------------------------------------------------- */

static char *dup_text(const char *z)
{
    size_t n = strlen(z) + 1u;
    char *p = malloc(n);
    if (p != NULL)
        memcpy(p, z, n);
    return p;
}

static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }
static float whole(float v) { return (float)(int)(v + 0.5f); }
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static int has(const char *text, const char *word)
{
    size_t i, k;
    if (word[0] == '\0')
        return 1;
    for (i = 0; text != NULL && text[i]; i++) {
        for (k = 0; word[k] && low(text[i + k]) == low(word[k]); k++)
            ;
        if (word[k] == '\0')
            return 1;
    }
    return 0;
}

static struct nk_color fade(struct nk_color c, int a)
{
    c.a = (nk_byte)a;
    return c;
}

/* "Ctrl+S" as this computer's keyboard has it: every shortcut in a text begins with gui.edit.keys.ctrl. */
static const char *key_text(const char *z, char *out, size_t cap)
{
#ifdef __APPLE__
    const char *ctrl = T(gui_edit_keys_ctrl);
    size_t n = strlen(ctrl);
    gm_str s;
    gm_str_init(&s, out, cap);
    while (*z)
        if (n > 0 && strncmp(z, ctrl, n) == 0) {
            gm_str_puts(&s, T(gui_edit_keys_mac));
            z += n;
        } else
            gm_str_putc(&s, *z++);
    return out;
#else
    gw_copy(out, cap, z);
    return out;
#endif
}

int edk_init(edk *k, edk_apply apply, void *ud)
{
    memset(k, 0, sizeof *k);
    k->apply = apply;
    k->ud = ud;
    k->text = calloc(1, EDK_TEXT);
    k->was = calloc(1, EDK_TEXT);
    k->tried = calloc(1, EDK_TEXT);
    k->shown = calloc(1, EDK_TEXT);
    k->wrapped = calloc(1, EDK_TEXT);
    k->as_is = calloc(1, EDK_TEXT);
    k->sg_sel = -1;
    k->tip_x = -1.0f;
    if (k->text == NULL || k->was == NULL || k->tried == NULL || k->shown == NULL || k->wrapped == NULL || k->as_is == NULL) {
        edk_free(k);
        return -1;
    }
    return 0;
}

static void entries_free(edk_entry *e, size_t *n)
{
    size_t i;
    for (i = 0; i < *n; i++) {
        free(e[i].text);
        free(e[i].note);
    }
    *n = 0;
}

/* Copy a list. What memory does not hold is left out. */
static void entries_set(edk_entry **e, size_t *n, size_t *cap, const edk_item *it, size_t count)
{
    size_t i;
    entries_free(*e, n);
    if (count > *cap) {
        edk_entry *p = realloc(*e, count * sizeof *p);
        if (p == NULL)
            return;
        *e = p;
        *cap = count;
    }
    for (i = 0; i < count; i++) {
        edk_entry *x = &(*e)[*n];
        x->text = dup_text(it[i].text);
        x->note = it[i].note != NULL && it[i].note[0] ? dup_text(it[i].note) : NULL;
        x->id = it[i].id;
        x->flags = it[i].flags;
        if (x->text != NULL)
            (*n)++;
        else
            free(x->note);
    }
}

static void kept_clear(edk *k)
{
    int i;
    for (i = 0; i < k->nkept; i++)
        free(k->kept[i].text);
    k->nkept = 0;
}

static void late_clear(edk *k)
{
    while (k->nlate > 0) {
        free(k->late[--k->nlate].text);
        k->late[k->nlate].text = NULL;
    }
}

void edk_free(edk *k)
{
    entries_free(k->sg, &k->nsg);
    entries_free(k->mn, &k->nmn);
    free(k->sg);
    free(k->mn);
    kept_clear(k);
    late_clear(k);
    free(k->text);
    free(k->was);
    free(k->tried);
    free(k->shown);
    free(k->wrapped);
    free(k->as_is);
    memset(k, 0, sizeof *k);
}

int edk_over(const edk *k, struct nk_rect r)
{
    const struct nk_input *in = &k->ctx->input;
    struct nk_rect c = k->cv->clip;
    return nk_input_is_mouse_hovering_rect(in, r) && nk_input_is_mouse_hovering_rect(in, c);
}

int edk_pressed(const edk *k, struct nk_rect r)
{
    return edk_over(k, r) && nk_input_is_mouse_pressed(&k->ctx->input, NK_BUTTON_LEFT);
}

static int key_down(const edk *k, enum nk_keys key)
{
    return nk_input_is_key_pressed(&k->ctx->input, key);
}

int edk_key(edk *k, enum nk_keys key)
{
    if (!key_down(k, key))
        return 0;
    k->ctx->input.keyboard.keys[key].clicked = 0;
    k->ctx->input.keyboard.keys[key].down = nk_false;
    return 1;
}

/* ---- text ------------------------------------------------------------------------------ */

float edk_wrap(struct nk_command_buffer *cv, const struct nk_user_font *f, const char *z, float x, float y, float w,
               int most, struct nk_color c, int draw)
{
    float at = 0.0f;
    int line = 0;
    while (*z) {
        char l[400];
        size_t n = 0, good = 0;
        int last = most > 0 && line == most - 1;
        while (z[n] && z[n] != '\n' && n + 5u < sizeof l) {
            size_t g = 1;
            while (((unsigned char)z[n + g] & 0xC0u) == 0x80u && g < 4u)
                g++;
            memcpy(l + n, z + n, g);
            l[n + g] = '\0';
            if (gw_text_w(f, l) > w)
                break;
            n += g;
            if (z[n] == ' ' || z[n] == '\0' || z[n] == '\n')
                good = n;
        }
        if (good == 0)
            good = n > 0 ? n : 1u; /* a word that is wider than the line */
        if (last && z[good] != '\0') { /* what does not fit any more */
            char all[400];
            size_t m = strcspn(z, "\n");
            m = m < sizeof all - 1u ? m : sizeof all - 1u;
            memcpy(all, z, m);
            all[m] = '\0';
            if (gw_text_w(f, all) <= w && m + 5u < sizeof all)
                memcpy(all + m, " \xe2\x80\xa6", 5);
            gw_fit(f, all, w, l, sizeof l);
        } else {
            memcpy(l, z, good);
            l[good] = '\0';
        }
        if (draw)
            gw_text(cv, x, y + at, l, f, c);
        at += f->height + 5.0f;
        line++;
        if (last)
            break;
        z += good;
        if (*z == '\n')
            z++;
        else
            while (*z == ' ')
                z++;
    }
    return at;
}

void edk_label(edk *k, struct nk_rect r, const char *z, const struct nk_user_font *f, struct nk_color c, int right)
{
    char t[400];
    float w;
    gw_fit(f, z, r.w, t, sizeof t);
    w = right ? gw_text_w(f, t) : 0.0f;
    gw_text(k->cv, right ? r.x + r.w - w : r.x, whole(r.y + (r.h - f->height) / 2.0f), t, f, c);
}

/* ---- fields ---------------------------------------------------------------------------- */

static int kept_find(const edk *k, int id, unsigned long about)
{
    int i;
    for (i = 0; i < k->nkept; i++)
        if (k->kept[i].id == id && k->kept[i].about == about)
            return i;
    return -1;
}

const edk_kept *edk_refused(const edk *k, int id, unsigned long about)
{
    int i = kept_find(k, id, about);
    return i < 0 ? NULL : &k->kept[i];
}

static void kept_drop(edk *k, int id, unsigned long about)
{
    int i = kept_find(k, id, about);
    if (i < 0)
        return;
    free(k->kept[i].text);
    k->nkept--;
    memmove(&k->kept[i], &k->kept[i + 1], (size_t)(k->nkept - i) * sizeof k->kept[0]);
}

static void keep(edk *k, int id, unsigned long about, const char *text, const char *why, int waits)
{
    edk_kept *x;
    char *t = dup_text(text);
    kept_drop(k, id, about);
    if (t == NULL)
        return;
    if (k->nkept == EDK_KEPT)
        kept_drop(k, k->kept[0].id, k->kept[0].about);
    x = &k->kept[k->nkept++];
    x->id = id;
    x->about = about;
    x->text = t;
    x->waits = waits;
    gw_copy(x->why, sizeof x->why, why);
}

void edk_say_at(edk *k, struct nk_rect r, const char *why)
{
    gw_copy(k->bubble, sizeof k->bubble, why);
    k->bubble_at = r;
    k->bubble_soft = 0;
    k->bubble_until = k->f.now + BUBBLE_S;
}

/* Could it be what is typed? */
#define SAY_S 0.8 /* a text that cannot be so far may only not be finished */

static int bad_now(const edk *k) { return k->bad && (k->sure || k->f.now - k->typed_at >= SAY_S); }

static void test(edk *k)
{
    k->typed_at = k->f.now;
    k->sure = 0;
    k->why[0] = '\0';
    k->bad = strcmp(k->text, k->was) != 0 && k->apply(k->ud, k->ed, k->ed_about, k->text, 0, k->why, sizeof k->why) < 0;
    gw_copy(k->tried, EDK_TEXT, k->text);
}

/* What is typed goes into the document. 0; -1: refused. stay: the field goes on. */
static int commit(edk *k, int stay)
{
    char why[EDK_WHY];
    int id = k->ed, rc;
    why[0] = '\0';
    if (id == 0)
        return 0;
    rc = strcmp(k->text, k->was) == 0 ? 0 : k->apply(k->ud, id, k->ed_about, k->text, 1, why, sizeof why);
    if (rc != 0) {
        if (stay) {
            gw_copy(k->why, sizeof k->why, why);
            k->bad = k->sure = rc < 0;
            return -1;
        }
        keep(k, id, k->ed_about, k->text, why, rc > 0);
        edk_say_at(k, k->ed_rect, why);
        k->bubble_soft = rc > 0;
        k->ed = 0;
        return -1;
    }
    kept_drop(k, id, k->ed_about);
    k->bad = 0;
    k->why[0] = '\0';
    gw_copy(k->was, EDK_TEXT, k->text);
    if (!stay)
        k->ed = 0;
    return 0;
}

/* The same for a field that is left while the tab draws, and so may hold parts
 * of the document: it is done in edk_end. */
static void commit_later(edk *k)
{
    edk_kept *x = &k->late[k->nlate];
    if (k->ed == 0)
        return;
    if (strcmp(k->text, k->was) == 0) {
        kept_drop(k, k->ed, k->ed_about);
        k->ed = 0;
        return;
    }
    if (k->nlate == (int)(sizeof k->late / sizeof k->late[0]) || (x->text = dup_text(k->text)) == NULL)
        keep(k, k->ed, k->ed_about, k->text, T(gui_edit_field_not_taken), 0);
    else {
        x->id = k->ed;
        x->about = k->ed_about;
        x->at = k->ed_rect;
        k->nlate++;
    }
    k->bad = 0;
    k->ed = 0;
}

static int commit_late(edk *k)
{
    int i, n = k->nlate, bad = 0;
    k->nlate = 0;
    for (i = 0; i < n; i++) {
        edk_kept *x = &k->late[i];
        int rc;
        x->why[0] = '\0';
        rc = k->apply(k->ud, x->id, x->about, x->text, 1, x->why, sizeof x->why);
        if (rc != 0) {
            keep(k, x->id, x->about, x->text, x->why, rc > 0);
            edk_say_at(k, x->at, x->why);
            k->bubble_soft = rc > 0;
            bad = -1;
        } else
            kept_drop(k, x->id, x->about);
        free(x->text);
        x->text = NULL;
        k->again = 1;
    }
    return bad;
}

static const char *late_text(const edk *k, int id, unsigned long about)
{
    int i;
    for (i = 0; i < k->nlate; i++)
        if (k->late[i].id == id && k->late[i].about == about)
            return k->late[i].text;
    return NULL;
}

int edk_flush(edk *k)
{
    int a = commit_late(k), b = commit(k, 1);
    return a != 0 || b != 0 ? -1 : 0;
}

void edk_leave(edk *k)
{
    (void)commit_late(k);
    if (k->ed) {
        (void)commit(k, 0);
        k->ed = 0;
        k->sg_on = 0;
    }
    k->mn_owner = 0;
    k->picked_owner = k->picked = 0;
    k->bubble_until = 0.0;
    k->tip[0] = '\0';
    k->to = 0;
}

void edk_drop(edk *k)
{
    kept_clear(k);
    late_clear(k);
    if (k->ed && k->f.w != NULL)
        sbw_focus(k->f.w, 0, 0);
    k->ed = 0;
    k->sg_on = 0;
    k->bubble_until = 0.0;
}

int edk_pending(edk *k, int (*ours)(int id), edk_each fn, void *ud)
{
    char why[EDK_WHY];
    int i, n = 0;
    for (i = 0; i < k->nkept;) { /* first those that belong to nothing any more */
        why[0] = '\0';
        if (k->apply(k->ud, k->kept[i].id, k->kept[i].about, k->kept[i].text, 0, why, sizeof why) == EDK_GONE)
            kept_drop(k, k->kept[i].id, k->kept[i].about);
        else
            i++;
    }
#define EACH(i_, about_, text_, why_)                \
    if (ours == NULL || ours(i_)) {                  \
        n++;                                         \
        if (fn != NULL)                              \
            fn(ud, (i_), (about_), (text_), (why_)); \
    }
    for (i = 0; i < k->nkept; i++)
        if (!(k->ed == k->kept[i].id && k->ed_about == k->kept[i].about)) /* else it is being put right */
            EACH(k->kept[i].id, k->kept[i].about, k->kept[i].text, k->kept[i].waits ? "" : k->kept[i].why)
    for (i = 0; i < k->nlate; i++)
        EACH(k->late[i].id, k->late[i].about, k->late[i].text, "")
    if (k->ed && (strcmp(k->text, k->was) != 0 || kept_find(k, k->ed, k->ed_about) >= 0))
        EACH(k->ed, k->ed_about, k->text, k->bad ? k->why : "")
#undef EACH
    return n;
}

void edk_retype(edk *k, int id, unsigned long about, const char *text, const char *refused)
{
    char why[EDK_WHY];
    int rc;
    if (refused[0]) { /* it could be taken now, as something else is not there yet: that was not what was wanted */
        keep(k, id, about, text, refused, 0);
        return;
    }
    why[0] = '\0';
    rc = k->apply(k->ud, id, about, text, 1, why, sizeof why);
    if (rc != 0 && rc != EDK_GONE)
        keep(k, id, about, text, why, rc > 0);
}

void edk_forget(edk *k, int id, unsigned long about) { kept_drop(k, id, about); }

static void leave(edk *k, int how)
{
    k->left = how;
    k->left_id = k->ed;
    k->sg_on = 0;
}

int edk_left(edk *k, int *id)
{
    int h = k->left;
    *id = k->left_id;
    k->left = 0;
    return h;
}

const char *edk_typing(const edk *k, int id) { return k->ed == id && id != 0 ? k->text : NULL; }

void edk_edit(edk *k, int id, unsigned long about, const char *value, const char *start)
{
    int i;
    commit_later(k); /* value may be the document's */
    k->ed = id;
    k->ed_about = about;
    k->ed_flags = 0;
    gw_copy(k->was, EDK_TEXT, value);
    i = kept_find(k, id, about);
    gw_copy(k->text, EDK_TEXT, start != NULL ? start : i >= 0 ? k->kept[i].text : value);
    k->bubble_until = 0.0;
    k->sg_on = start != NULL;
    k->sg_sel = -1;
    k->sg_top = 0;
    k->drawn = 1;
    test(k);
    sbw_focus(k->f.w, id, start == NULL);
}

void edk_offer(edk *k, const edk_item *it, size_t n)
{
    entries_set(&k->sg, &k->nsg, &k->capsg, it, n);
    k->sg_offered = 1;
    if (k->sg_sel >= (int)k->nsg)
        k->sg_sel = -1;
    if (k->sg_top > (int)k->nsg - SG_SEEN) /* it was scrolled, and is shorter now */
        k->sg_top = (int)k->nsg > SG_SEEN ? (int)k->nsg - SG_SEEN : 0;
}

static int suggesting(const edk *k)
{
    return k->ed != 0 && k->sg_on && k->nsg > 0 && !(k->nsg == 1 && strcmp(k->sg[0].text, k->text) == 0);
}

/* A suggestion is taken. 1: that was all of it, the field can be left. */
static int take(edk *k, int i)
{
    int more = k->sg[i].flags & EDK_MORE;
    gw_copy(k->text, EDK_TEXT, k->sg[i].text);
    k->sg_sel = -1;
    test(k);
    if (more)
        sbw_focus(k->f.w, k->ed, 0);
    return !more;
}

void edk_focus(edk *k, int id)
{
    k->to = id;
    k->to_for = 0;
    sbw_focus(k->f.w, id, 1);
}

static void to_next(edk *k, int from, int back)
{
    int i, n = k->nbefore;
    for (i = 0; i < n && k->before[i] != from; i++)
        ;
    if (i < n && n > 1)
        edk_focus(k, k->before[(i + (back ? n - 1 : 1)) % n]);
}

/* The keys and clicks that end a field, before anything else sees them. */
static void field_keys(edk *k)
{
    struct nk_input *in = &k->ctx->input;
    int cell = k->ed_flags & EDK_CELL, multi = k->ed_flags & EDK_MULTI, id = k->ed, press, how = 0;
    if (id == 0)
        return;
    press = nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) || nk_input_is_mouse_pressed(in, NK_BUTTON_RIGHT);
    if (suggesting(k)) {
        int n = (int)k->nsg, over = nk_input_is_mouse_hovering_rect(in, k->sg_rect);
        if (edk_key(k, NK_KEY_DOWN))
            k->sg_sel = k->sg_sel + 1 < n ? k->sg_sel + 1 : 0;
        if (edk_key(k, NK_KEY_UP))
            k->sg_sel = k->sg_sel > 0 ? k->sg_sel - 1 : n - 1;
        if (k->sg_sel >= 0) {
            k->sg_top = k->sg_sel < k->sg_top ? k->sg_sel : k->sg_top;
            k->sg_top = k->sg_sel >= k->sg_top + SG_SEEN ? k->sg_sel - SG_SEEN + 1 : k->sg_top;
        }
        if (over && in->mouse.scroll_delta.y != 0.0f) {
            k->sg_top -= in->mouse.scroll_delta.y > 0.0f ? 1 : -1;
            in->mouse.scroll_delta.y = 0.0f;
        }
        k->sg_top = k->sg_top > n - SG_SEEN ? n - SG_SEEN : k->sg_top;
        k->sg_top = k->sg_top < 0 ? 0 : k->sg_top;
        if (over && press) {
            int i = k->sg_top + (int)((in->mouse.pos.y - k->sg_rect.y - 4.0f) / SG_ROW);
            in->mouse.buttons[NK_BUTTON_LEFT].clicked = in->mouse.buttons[NK_BUTTON_RIGHT].clicked = 0;
            press = 0;
            if (i >= 0 && i < n && take(k, i) && commit(k, 0) == 0) {
                k->ed = id;
                leave(k, EDK_ENTER);
                k->ed = 0;
                sbw_focus(k->f.w, 0, 0);
                return;
            }
        }
        if (k->sg_sel >= 0 && (key_down(k, NK_KEY_ENTER) || key_down(k, NK_KEY_TAB)) && !take(k, k->sg_sel)) {
            (void)edk_key(k, NK_KEY_ENTER);
            (void)edk_key(k, NK_KEY_TAB);
            return;
        }
    } else if (!multi && !cell && k->nsg > 0 && edk_key(k, NK_KEY_DOWN)) {
        k->sg_on = 1;
        k->sg_sel = -1;
    }
    if (k->f.chord == GK_ESC) {
        k->f.chord = 0;
        kept_drop(k, id, k->ed_about);
        k->bad = 0;
        k->bubble_until = 0.0;
        leave(k, EDK_ESC);
        k->ed = 0;
        sbw_focus(k->f.w, 0, 0);
        in->keyboard.text_len = 0;
        return;
    }
    /* Undo in a field takes back what was typed in it; the document's own comes after that. */
    if (key_down(k, NK_KEY_TEXT_UNDO) && strcmp(k->text, k->was) != 0) {
        (void)edk_key(k, NK_KEY_TEXT_UNDO);
        gw_copy(k->text, EDK_TEXT, k->was);
        kept_drop(k, id, k->ed_about);
        test(k);
        sbw_focus(k->f.w, id, 1);
        return;
    }
    if (key_down(k, NK_KEY_TEXT_UNDO) || key_down(k, NK_KEY_TEXT_REDO)) {
        leave(k, EDK_AWAY);
        k->ed = 0;
        sbw_focus(k->f.w, 0, 0);
        return;
    }
    if (press && !nk_input_is_mouse_hovering_rect(in, k->ed_rect)) {
        leave(k, EDK_AWAY);
        (void)commit(k, 0);
        return;
    }
    if (k->f.chord != 0) { /* a shortcut works on the document with this text */
        (void)commit(k, 1);
        return;
    }
    if (!multi && key_down(k, NK_KEY_ENTER))
        how = EDK_ENTER;
    else if (key_down(k, NK_KEY_TAB))
        how = in->keyboard.keys[NK_KEY_SHIFT].down ? EDK_BACKTAB : EDK_TAB;
    else if (cell && key_down(k, NK_KEY_UP))
        how = EDK_UP;
    else if (cell && key_down(k, NK_KEY_DOWN))
        how = EDK_DOWN;
    if (how == 0)
        return;
    (void)edk_key(k, NK_KEY_ENTER);
    (void)edk_key(k, NK_KEY_TAB);
    (void)edk_key(k, NK_KEY_UP);
    (void)edk_key(k, NK_KEY_DOWN);
    if (how == EDK_ENTER || cell) { /* what is refused stays open, with the reason */
        if (commit(k, 1) != 0) {
            if (!k->bad) { /* it is right, and waits for the next one */
                (void)commit(k, 0);
                to_next(k, id, 0);
            }
            return;
        }
        leave(k, how);
        k->ed = 0;
        sbw_focus(k->f.w, 0, 0);
    } else {
        (void)commit(k, 0);
        k->sg_on = 0;
        to_next(k, id, how == EDK_BACKTAB);
    }
}

/* Lines that are longer than the box go on in the next one: the blank there becomes a break, so that every
 * character keeps its place. The break is only for the eye: unwrap takes it back. */
static void wrap(const struct nk_user_font *f, char *z, float most)
{
    size_t i = 0, blank = 0;
    float w = 0.0f, after = 0.0f; /* of the line, and of what follows its last blank */
    int have = 0;
    while (z[i]) {
        size_t n = 1;
        float c;
        while (((unsigned char)z[i + n] & 0xc0u) == 0x80u)
            n++;
        if (z[i] == '\n') {
            w = after = 0.0f;
            have = 0;
            i++;
            continue;
        }
        c = f->width(f->userdata, f->height, z + i, (int)n);
        w += c;
        after += c;
        if (z[i] == ' ') {
            blank = i;
            have = 1;
            after = 0.0f;
        }
        if (w > most && have) {
            z[blank] = '\n';
            w = after;
            have = 0;
        }
        i += n;
    }
}

static const char ELL[] = "\xe2\x80\xa6"; /* ... as one glyph */

/* What has no room below is not left out without a word: the last line that is seen ends in dots. */
static int over_full(const struct nk_user_font *f, char *z, float most, int rows)
{
    char *line = z, *next;
    int i;
    for (i = 1; i < rows && (next = strchr(line, '\n')) != NULL; i++)
        line = next + 1;
    if (i < rows || (next = strchr(line, '\n')) == NULL)
        return 0;
    *next = '\0';
    while (next > line && (gw_text_w(f, line) + gw_text_w(f, ELL) > most || (size_t)(next - z) + sizeof ELL > EDK_TEXT)) {
        do
            next--;
        while (next > line && ((unsigned char)*next & 0xc0u) == 0x80u);
        *next = '\0';
    }
    if ((size_t)(next - z) + sizeof ELL <= EDK_TEXT)
        memcpy(next, ELL, sizeof ELL);
    return 1;
}

/* z was `was` before the field changed it, and that was `text` with breaks: what was not typed gets its blanks back. */
static void unwrap(char *z, const char *was, const char *text)
{
    size_t n = strlen(z), m = strlen(was), i, k;
    for (i = 0; i < n && i < m && z[i] == was[i]; i++)
        z[i] = text[i];
    for (k = 0; k < n - i && k < m - i && z[n - 1u - k] == was[m - 1u - k]; k++)
        z[n - 1u - k] = text[m - 1u - k];
}

/* What is copied from such a field has its blanks, too. */
typedef struct {
    struct nk_clipboard was;
    const char *z, *wrapped, *as_is;
} blanks;

static void copy_blanks(nk_handle h, const char *z, int n)
{
    const blanks *b = h.ptr;
    size_t at = z >= b->z && z < b->z + EDK_TEXT ? (size_t)(z - b->z) : EDK_TEXT;
    int same = n > 0 && at + (size_t)n < EDK_TEXT && memcmp(b->wrapped + at, z, (size_t)n) == 0;
    b->was.copy(b->was.userdata, same ? b->as_is + at : z, n);
}

static void paste_blanks(nk_handle h, struct nk_text_edit *e)
{
    const blanks *b = h.ptr;
    b->was.paste(b->was.userdata, e);
}

int edk_field(edk *k, int id, struct nk_rect r, const char *value, const char *hint, int flags)
{
    struct nk_context *ctx = k->ctx;
    struct nk_style_edit was = ctx->style.edit;
    const struct nk_user_font *font = flags & EDK_MONO ? k->f.f->mono : k->f.f->ui;
    const edk_kept *no;
    char *text = k->shown;
    blanks bl;
    int mine = k->ed == id && k->ed_about == k->about, over = edk_over(k, r);
    float pad = ctx->style.edit.padding.x + 1.0f;
    nk_flags fl, how = NK_EDIT_SIG_ENTER;
    if (k->norder < EDK_FIELDS)
        k->order[k->norder++] = id;
    if (k->ed == id && !mine) { /* it is about something else now */
        commit_later(k);
        sbw_focus(k->f.w, 0, 0);
    }
    no = edk_refused(k, id, k->about);
    if (mine)
        text = k->text;
    else {
        const char *late = late_text(k, id, k->about), *z = late != NULL ? late : no != NULL ? no->text : value;
        if (strlen(z) >= EDK_TEXT) { /* longer than a field takes: to look at only */
            gw_fit(font, z, r.w - 2.0f * pad, k->shown, EDK_TEXT);
            nk_fill_rect(k->cv, r, was.rounding, GW_PANEL);
            gw_text(k->cv, r.x + pad, r.y + 6.0f, k->shown, font, GW_DIM);
            edk_tip(k, r, T(gui_edit_field_too_long));
            return 0;
        }
        if ((flags & EDK_MULTI) || k->to == id)
            gw_copy(text, EDK_TEXT, z);
        else
            gw_fit(font, z, r.w - 2.0f * pad - 1.0f, text, EDK_TEXT);
    }
    ctx->style.edit.border_color = !mine && no != NULL && no->waits ? GW_WARN : (mine ? bad_now(k) : no != NULL) ? GW_ERR : mine ? GW_ACCENT : over ? GW_FAINT : GW_LINE;
    ctx->style.edit.padding.y = maxf(0.0f, (r.h - font->height) / 2.0f - 1.0f);
    if (flags & EDK_MULTI) {
        ctx->style.edit.padding.y = 6.0f;
        how = NK_EDIT_MULTILINE;
    }
    if (flags & EDK_CELL)
        ctx->style.edit.rounding = 0.0f;
    if ((flags & EDK_FLAT) && !mine && no == NULL && !over) {
        ctx->style.edit.border_color = fade(GW_LINE, 0);
        ctx->style.edit.normal = ctx->style.edit.hover = nk_style_item_color(fade(GW_FIELD, 0));
    }
    nk_style_push_font(ctx, font);
    gw_at(ctx, r);
    if (flags & EDK_MULTI) {
        float most = r.w - 2.0f * (ctx->style.edit.padding.x + ctx->style.edit.border) - ctx->style.edit.scrollbar_size.x - WRAP_LEFT;
        gw_copy(k->as_is, EDK_TEXT, text);
        wrap(font, text, most);
        if (!mine && k->to != id && over_full(font, text, most, (int)((r.h - 12.0f) / (font->height + ctx->style.edit.row_padding))))
            edk_tip(k, r, value);
        gw_copy(k->wrapped, EDK_TEXT, text);
        bl.was = ctx->clip;
        bl.z = text;
        bl.wrapped = k->wrapped;
        bl.as_is = k->as_is;
        ctx->clip.userdata = nk_handle_ptr(&bl);
        ctx->clip.copy = bl.was.copy != NULL ? copy_blanks : NULL;
        ctx->clip.paste = bl.was.paste != NULL ? paste_blanks : NULL;
    }
    fl = sbw_edit(&k->f, id, text, (int)EDK_TEXT, NULL, hint, how);
    if (flags & EDK_MULTI) {
        ctx->clip = bl.was;
        k->again |= strcmp(text, k->wrapped) != 0; /* its lines can be others now */
        unwrap(text, k->wrapped, k->as_is);
    }
    nk_style_pop_font(ctx);
    ctx->style.edit = was;
    if (!(fl & NK_EDIT_ACTIVE)) {
        if (mine && sbw_focused(k->f.w) == id) { /* something else took the keyboard */
            leave(k, EDK_AWAY);
            commit_later(k);
        }
        if (no != NULL && over && !mine) {
            edk_say_at(k, r, no->why);
            k->bubble_soft = no->waits;
        }
        return 0;
    }
    if (!mine && k->to != 0 && k->to != id)
        return 0; /* it was left in this frame, and the keyboard goes to another one that is still to be drawn */
    if (!mine) {
        commit_later(k);
        no = edk_refused(k, id, k->about);
        k->ed = id;
        k->ed_about = k->about;
        gw_copy(k->was, EDK_TEXT, value);
        gw_copy(k->text, EDK_TEXT, no != NULL ? no->text : value);
        k->sg_on = 0;
        k->sg_sel = -1;
        k->sg_top = 0;
        if (k->f.now - (k->bubble_until - BUBBLE_S) > 0.2) /* else it is about the field that was just left */
            k->bubble_until = 0.0;
        test(k);
    } else if (strcmp(k->text, k->tried) != 0) {
        test(k);
        k->sg_on = !(flags & EDK_MULTI);
        k->sg_sel = -1;
        k->sg_top = 0;
    }
    if (k->to == id)
        k->to = k->to_for = 0;
    k->ed_flags = flags;
    k->ed_rect = r;
    k->drawn = 1;
    if (bad_now(k))
        k->bubble_now = 1;
    return 1;
}

/* ---- menus ----------------------------------------------------------------------------- */

void edk_menu(edk *k, int owner, struct nk_rect anchor, const edk_item *it, size_t n, float wide)
{
    size_t i;
    entries_set(&k->mn, &k->nmn, &k->capmn, it, n);
    if (k->nmn == 0)
        return;
    k->mn_owner = owner;
    k->mn_at = anchor;
    k->mn_sel = -1;
    k->mn_top = 0.0f;
    k->mn_find[0] = '\0';
    k->mn_fresh = 1;
    k->mn_down = 0;
    k->mn_wide = wide;
    for (i = 0; i < k->nmn; i++) {
        float w = gw_text_w(k->f.f->ui, k->mn[i].text) + 48.0f;
        if (k->mn[i].note != NULL)
            w += gw_text_w(k->f.f->small, k->mn[i].note) + 24.0f;
        k->mn_wide = maxf(k->mn_wide, w);
        if (k->mn[i].flags & EDK_MARK)
            k->mn_sel = (int)i;
    }
}

int edk_menu_of(const edk *k, int owner) { return k->mn_owner == owner && owner != 0; }

int edk_picked(edk *k, int owner)
{
    int id = k->picked_owner == owner ? k->picked : 0;
    if (id)
        k->picked_owner = k->picked = 0;
    return id;
}

static int menu_fits(const edk *k, size_t i)
{
    return k->mn_find[0] == '\0' || has(k->mn[i].text, k->mn_find) || has(k->mn[i].note, k->mn_find);
}

static void menu_draw(edk *k)
{
    struct nk_input *in = &k->ctx->input;
    const gui_fonts *f = k->f.f;
    struct nk_rect a = k->f.area, r;
    int find = k->nmn >= MENU_FIND, i, row = 0, rows = 0, over = -1, sel_row = 0, close = 0, pick = -1, key = 0;
    float head = find ? 34.0f : 4.0f, w = minf(k->mn_wide, a.w - 16.0f), h, below, above, y;
    if (find && in->keyboard.text_len > 0 && !k->mn_fresh) {
        size_t n = strlen(k->mn_find), m = (size_t)in->keyboard.text_len;
        if (n + m < sizeof k->mn_find) {
            memcpy(k->mn_find + n, in->keyboard.text, m);
            k->mn_find[n + m] = '\0';
        }
        k->mn_sel = -1;
        k->mn_top = 0.0f;
        for (i = 0; i < (int)k->nmn && k->mn_sel < 0; i++)
            if (menu_fits(k, (size_t)i) && !(k->mn[i].flags & EDK_OFF))
                k->mn_sel = i;
    }
    if (find && edk_key(k, NK_KEY_BACKSPACE)) {
        size_t n = strlen(k->mn_find);
        while (n > 0 && ((unsigned char)k->mn_find[n - 1u] & 0xC0u) == 0x80u)
            n--;
        k->mn_find[n > 0 ? n - 1u : 0u] = '\0';
    }
    for (i = 0; i < (int)k->nmn; i++)
        rows += menu_fits(k, (size_t)i);
    if (edk_key(k, NK_KEY_DOWN))
        key = 1;
    if (edk_key(k, NK_KEY_UP))
        key = -1;
    if (key && rows > 0) {
        int at = k->mn_sel, tries;
        for (tries = 0; tries < (int)k->nmn; tries++) {
            at = at < 0 && key < 0 ? (int)k->nmn - 1 : (at + key + (int)k->nmn) % (int)k->nmn;
            if (menu_fits(k, (size_t)at) && !(k->mn[at].flags & EDK_OFF))
                break;
        }
        k->mn_sel = at;
    }
    h = head + MENU_ROW * (float)(rows > 0 ? rows : 1) + 4.0f;
    below = a.y + a.h - (k->mn_at.y + k->mn_at.h) - 8.0f;
    above = k->mn_at.y - a.y - 8.0f;
    if (find) /* its place does not change while it is narrowed */
        y = below >= above || head + MENU_ROW * (float)k->nmn + 4.0f <= below ? 1.0f : -1.0f;
    else
        y = h <= below || below >= above ? 1.0f : -1.0f;
    h = minf(h, y > 0.0f ? below : above);
    r = nk_rect(whole(minf(k->mn_at.x, a.x + a.w - w - 8.0f)), whole(y > 0.0f ? k->mn_at.y + k->mn_at.h + 3.0f : k->mn_at.y - 3.0f - h),
                whole(w), whole(h));
    r.x = maxf(r.x, a.x + 8.0f);
    k->mn_rect = r;
    nk_fill_rect(k->cv, nk_rect(r.x + 2.0f, r.y + 4.0f, r.w, r.h), 8.0f, nk_rgba(0, 0, 0, 90));
    nk_fill_rect(k->cv, r, 8.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 8.0f, 1.0f, GW_LINE);
    if (find) {
        const char *z = k->mn_find[0] ? k->mn_find : T(gui_edit_list_filter);
        edk_label(k, nk_rect(r.x + 14.0f, r.y + 4.0f, r.w - 28.0f, 26.0f), z, f->ui, k->mn_find[0] ? GW_TEXT : GW_FAINT, 0);
        nk_stroke_line(k->cv, r.x + 1.0f, r.y + 31.5f, r.x + r.w - 1.0f, r.y + 31.5f, 1.0f, GW_LINE);
    }
    {
        float room = r.h - head - 4.0f, all = MENU_ROW * (float)rows;
        if (nk_input_is_mouse_hovering_rect(in, r))
            k->mn_top -= in->mouse.scroll_delta.y * MENU_ROW * 2.0f;
        for (i = 0, row = 0; i < k->mn_sel; i++)
            row += menu_fits(k, (size_t)i);
        sel_row = row;
        if ((key || k->mn_fresh) && k->mn_sel >= 0) {
            float at = MENU_ROW * (float)sel_row;
            k->mn_top = at < k->mn_top ? at : at + MENU_ROW > k->mn_top + room ? at + MENU_ROW - room : k->mn_top;
        }
        k->mn_top = maxf(0.0f, minf(k->mn_top, all - room));
        nk_push_scissor(k->cv, nk_rect(r.x, r.y + head, r.w, room));
        for (i = 0, row = 0; i < (int)k->nmn; i++) {
            const edk_entry *e = &k->mn[i];
            struct nk_rect q;
            struct nk_color c;
            float nw = 0.0f;
            if (!menu_fits(k, (size_t)i))
                continue;
            q = nk_rect(r.x + 4.0f, r.y + head + MENU_ROW * (float)row - k->mn_top, r.w - 8.0f, MENU_ROW);
            row++;
            if (q.y + q.h < r.y + head || q.y > r.y + r.h)
                continue;
            if (nk_input_is_mouse_hovering_rect(in, q) && in->mouse.pos.y >= r.y + head && in->mouse.pos.y < r.y + head + room) {
                over = i;
                if ((in->mouse.delta.x != 0.0f || in->mouse.delta.y != 0.0f) && !(e->flags & EDK_OFF))
                    k->mn_sel = i;
            }
            if (i == k->mn_sel && !(e->flags & EDK_OFF))
                nk_fill_rect(k->cv, nk_rect(q.x, q.y + 1.0f, q.w, q.h - 2.0f), 5.0f, GW_ACCENT_DIM);
            if ((e->flags & EDK_LINE) && row > 1)
                nk_stroke_line(k->cv, q.x + 6.0f, q.y + 0.5f, q.x + q.w - 6.0f, q.y + 0.5f, 1.0f, GW_LINE);
            if (e->flags & EDK_MARK)
                gw_dot(k->cv, q.x + 9.0f, q.y + q.h / 2.0f, 3.0f, GW_ACCENT);
            c = e->flags & EDK_OFF ? GW_FAINT : e->flags & EDK_RISK ? GW_ERR : GW_TEXT;
            if (e->note != NULL) {
                char z[200];
                float most = q.w * 0.6f;
                (void)key_text(e->note, z, sizeof z);
                nw = minf(gw_text_w(f->small, z), most);
                edk_label(k, nk_rect(q.x + q.w - nw - 10.0f, q.y, nw + 1.0f, q.h), z, f->small, GW_DIM, 1);
                nw += 16.0f;
            }
            edk_label(k, nk_rect(q.x + 20.0f, q.y, q.w - 30.0f - nw, q.h), e->text, f->ui, c, 0);
        }
        nk_push_scissor(k->cv, a);
        if (rows == 0)
            edk_label(k, nk_rect(r.x + 14.0f, r.y + head, r.w - 28.0f, MENU_ROW), T(gui_edit_list_none), f->ui, GW_FAINT, 0);
        if (all > room + 1.0f) {
            float bh = maxf(20.0f, room * room / all);
            nk_fill_rect(k->cv, nk_rect(r.x + r.w - 6.0f, r.y + head + (room - bh) * k->mn_top / (all - room), 4.0f, bh), 2.0f, GW_LINE);
        }
    }
    if (!k->mn_fresh) {
        const struct nk_mouse_button *b = &in->mouse.buttons[NK_BUTTON_LEFT];
        int inside = nk_input_is_mouse_hovering_rect(in, r);
        if ((nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) || nk_input_is_mouse_pressed(in, NK_BUTTON_RIGHT)) && !inside)
            close = 1;
        else if (b->clicked && b->down && inside)
            k->mn_down = 1;
        else if (b->clicked && !b->down && k->mn_down) {
            k->mn_down = 0;
            pick = over;
        }
        if (key_down(k, NK_KEY_ENTER) && k->mn_sel >= 0 && menu_fits(k, (size_t)k->mn_sel))
            pick = k->mn_sel;
        if (k->mn_chord != 0)
            close = 1;
        if (pick >= 0 && !(k->mn[pick].flags & EDK_OFF)) {
            k->picked_owner = k->mn_owner;
            k->picked = k->mn[pick].id;
            close = 1;
        }
    }
    k->mn_fresh = 0;
    if (close)
        k->mn_owner = 0;
}

/* ---- suggestions, hints, reasons ------------------------------------------------------------ */

static void suggestions_draw(edk *k)
{
    const struct nk_input *in = &k->ctx->input;
    const gui_fonts *f = k->f.f;
    struct nk_rect a = k->f.area, r;
    int i, n = (int)k->nsg < SG_SEEN ? (int)k->nsg : SG_SEEN;
    float w = maxf(k->ed_rect.w, 200.0f), h = SG_ROW * (float)n + 8.0f;
    for (i = 0; i < (int)k->nsg; i++) {
        float q = gw_text_w(f->ui, k->sg[i].text) + 28.0f;
        if (k->sg[i].note != NULL)
            q += gw_text_w(f->small, k->sg[i].note) + 20.0f;
        w = maxf(w, q);
    }
    w = whole(minf(w, minf(680.0f, a.w - 16.0f)));
    r = nk_rect(minf(k->ed_rect.x, a.x + a.w - w - 8.0f), k->ed_rect.y + k->ed_rect.h + 2.0f, w, h);
    if (r.y + r.h > a.y + a.h - 4.0f)
        r.y = k->ed_rect.y - h - 2.0f;
    k->sg_rect = r;
    nk_fill_rect(k->cv, nk_rect(r.x + 2.0f, r.y + 3.0f, r.w, r.h), 6.0f, nk_rgba(0, 0, 0, 90));
    nk_fill_rect(k->cv, r, 6.0f, GW_CARD);
    nk_stroke_rect(k->cv, r, 6.0f, 1.0f, GW_LINE);
    for (i = 0; i < n; i++) {
        const edk_entry *e = &k->sg[k->sg_top + i];
        struct nk_rect q = nk_rect(r.x + 4.0f, r.y + 4.0f + SG_ROW * (float)i, r.w - 8.0f, SG_ROW);
        float nw = 0.0f;
        if (k->sg_top + i == k->sg_sel)
            nk_fill_rect(k->cv, q, 4.0f, GW_ACCENT_DIM);
        else if (nk_input_is_mouse_hovering_rect(in, q))
            nk_fill_rect(k->cv, q, 4.0f, GW_HOVER);
        if (e->note != NULL) {
            nw = minf(gw_text_w(f->small, e->note), maxf(q.w * 0.6f, q.w - gw_text_w(f->ui, e->text) - 34.0f));
            edk_label(k, nk_rect(q.x + q.w - nw - 8.0f, q.y, nw + 1.0f, q.h), e->note, f->small, GW_DIM, 1);
            nw += 12.0f;
        }
        edk_label(k, nk_rect(q.x + 8.0f, q.y, q.w - 16.0f - nw, q.h), e->text, f->ui, GW_TEXT, 0);
    }
    if ((int)k->nsg > n) {
        float bh = maxf(16.0f, h * (float)n / (float)k->nsg);
        nk_fill_rect(k->cv, nk_rect(r.x + r.w - 5.0f, r.y + (h - bh) * (float)k->sg_top / (float)((int)k->nsg - n), 3.0f, bh), 1.5f, GW_LINE);
    }
}

/* A small card beside r with text in it. */
void edk_card(struct nk_command_buffer *cv, const struct nk_user_font *f, struct nk_rect a, struct nk_rect r, const char *z,
              struct nk_color edge, int above)
{
    struct nk_rect q;
    float w = gw_text_w(f, z), h;
    w = strchr(z, '\n') != NULL || w > 300.0f ? 300.0f : w;
    h = edk_wrap(cv, f, z, 0, 0, w + 1.0f, 0, GW_TEXT, 0) + 11.0f;
    q = nk_rect(minf(r.x, a.x + a.w - w - 28.0f), r.y + r.h + 4.0f, w + 20.0f, h);
    if (above || q.y + q.h > a.y + a.h - 4.0f)
        q.y = r.y - h - 4.0f;
    if (q.y < a.y)
        q.y = r.y + r.h + 4.0f;
    if (above == EDK_LEFT) {
        q.x = r.x - q.w - 6.0f;
        q.y = maxf(a.y, minf(r.y + (r.h - h) / 2.0f, a.y + a.h - h - 4.0f));
    }
    q.x = whole(maxf(q.x, a.x + 6.0f));
    q.y = whole(q.y);
    nk_fill_rect(cv, nk_rect(q.x + 1.0f, q.y + 3.0f, q.w, q.h), 6.0f, nk_rgba(0, 0, 0, 90));
    nk_fill_rect(cv, q, 6.0f, GW_CARD);
    nk_stroke_rect(cv, q, 6.0f, 1.0f, edge);
    (void)edk_wrap(cv, f, z, q.x + 10.0f, q.y + 8.0f, w + 1.0f, 0, GW_TEXT, 1);
}

static void card(edk *k, struct nk_rect r, const char *z, struct nk_color edge, int above)
{
    edk_card(k->cv, k->f.f->small, k->f.area, r, z, edge, above);
}

void edk_tip(edk *k, struct nk_rect r, const char *text)
{
    char z[EDK_TIP];
    if (text == NULL || text[0] == '\0' || !edk_over(k, r) || k->mn_owner)
        return;
    (void)key_text(text, z, sizeof z);
    if (strcmp(z, k->tip) != 0 || r.x != k->tip_rect.x || r.y != k->tip_rect.y) {
        gw_copy(k->tip, sizeof k->tip, z);
        k->tip_rect = r;
        k->tip_since = k->f.now;
    }
    k->tip_seen = 1;
}

/* ---- the frame --------------------------------------------------------------------------- */

void edk_begin(edk *k, const sbw_frame *f)
{
    struct nk_input *in = &f->ctx->input;
    k->f = *f;
    k->ctx = f->ctx;
    k->cv = nk_window_get_canvas(f->ctx);
    k->left = 0;
    k->mute.used = 0;
    k->norder = 0;
    k->unsaid = 0;
    k->bubble_now = 0;
    k->tip_seen = 0;
    k->about = 0;
    if (!f->live) {
        k->mn_owner = 0;
        k->tip[0] = '\0';
    }
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) || nk_input_is_mouse_pressed(in, NK_BUTTON_RIGHT) || in->keyboard.text_len) {
        k->tip[0] = '\0';
        k->bubble_until = 0.0;
    }
    k->mn_chord = 0;
    k->again = 0;
    if (k->mn_owner) { /* all of the input is the menu's, in edk_end */
        k->mn_chord = k->f.chord;
        k->f.chord = 0;
        k->f.live = 0;
        gw_mute_begin(f->ctx, &k->mute, 1);
    } else if (f->live) {
        field_keys(k);
        k->f.typing = k->ed;
        if (suggesting(k) && nk_input_is_mouse_hovering_rect(in, k->sg_rect))
            gw_mute_begin(f->ctx, &k->mute, 0);
    }
    k->drawn = 0;
    k->sg_offered = 0;
}

void edk_end(edk *k)
{
    if (k->mn_owner && !k->mute.used)
        k->mn_fresh = 1; /* opened in this frame: what opened it is not for it */
    if (k->ed && !k->drawn) { /* its panel is not there any more */
        leave(k, EDK_AWAY);
        (void)commit(k, 0);
    }
    (void)commit_late(k);
    if (k->to != 0 && ++k->to_for > 2) /* it is nowhere */
        k->to = k->to_for = 0;
    if (!k->sg_offered)
        entries_free(k->sg, &k->nsg);
    gw_mute_end(k->ctx, &k->mute);
    nk_push_scissor(k->cv, k->f.area);
    if (suggesting(k))
        suggestions_draw(k);
    if (k->bubble_now && k->why[0])
        card(k, k->ed_rect, k->why, GW_ERR, suggesting(k) && k->sg_rect.y > k->ed_rect.y);
    else if (k->bubble[0] && k->f.now < k->bubble_until)
        card(k, k->bubble_at, k->bubble, k->bubble_soft ? GW_WARN : GW_ERR, 0);
    if (k->mn_owner)
        menu_draw(k);
    else if (!k->tip_seen)
        k->tip[0] = '\0';
    else if (k->tip[0] && k->f.now - k->tip_since >= EDK_TIP_S && !k->ctx->input.mouse.buttons[NK_BUTTON_LEFT].down)
        card(k, k->tip_rect, k->tip, GW_LINE, 0);
    if (!k->ctx->input.mouse.buttons[NK_BUTTON_LEFT].down)
        k->hold = 0;
    memcpy(k->before, k->order, sizeof k->order);
    k->nbefore = k->norder;
}

double edk_next(const edk *k, double now)
{
    double t = -1.0;
    if (k->again)
        return now;
    if (k->tip[0] && now - k->tip_since < EDK_TIP_S)
        t = k->tip_since + EDK_TIP_S;
    if (k->ed && k->bad && !bad_now(k) && (t < 0.0 || k->typed_at + SAY_S < t))
        t = k->typed_at + SAY_S;
    if (k->bubble[0] && now < k->bubble_until && (t < 0.0 || k->bubble_until < t))
        t = k->bubble_until;
    return t;
}

/* ---- what is clicked ------------------------------------------------------------------------ */

/* What is off says why, on hover and when it is clicked all the same. */
static void off(edk *k, struct nk_rect r, const char *tip)
{
    if (tip == NULL || tip[0] == '\0')
        k->unsaid++;
    else if (edk_pressed(k, r))
        gw_copy(k->grey, sizeof k->grey, tip);
}

const char *edk_grey(edk *k, char out[EDK_WHY])
{
    gw_copy(out, EDK_WHY, k->grey);
    k->grey[0] = '\0';
    return out;
}

int edk_icon_button(edk *k, struct nk_rect r, int icon, int enabled, const char *tip)
{
    int hit = edk_button(k, r, "", EDK_QUIET, enabled, tip);
    struct nk_color c = enabled ? GW_TEXT : GW_FAINT;
    float x = whole(r.x + r.w / 2.0f), y = whole(r.y + r.h / 2.0f), a = 4.0f, up = icon == EDK_UP_ARROW ? -1.0f : 1.0f;
    if (icon == EDK_CROSS) {
        nk_stroke_line(k->cv, x - a, y - a, x + a, y + a, 1.5f, c);
        nk_stroke_line(k->cv, x - a, y + a, x + a, y - a, 1.5f, c);
    } else {
        nk_stroke_line(k->cv, x - a, y - 2.0f * up, x, y + 2.0f * up, 1.5f, c);
        nk_stroke_line(k->cv, x, y + 2.0f * up, x + a, y - 2.0f * up, 1.5f, c);
    }
    return hit;
}

int edk_button(edk *k, struct nk_rect r, const char *label, int look, int enabled, const char *tip)
{
    struct nk_context *ctx = k->ctx;
    struct nk_style_button was = ctx->style.button;
    char z[120];
    int hit;
    /* Nuklear leaves the rounding and the border free as well, and cuts what is longer without a sign */
    ctx->style.button.padding = nk_vec2(1.0f, 2.0f);
    gw_fit(ctx->style.font, label, r.w - 4.0f - 2.0f * was.border - 2.0f * (was.rounding > 4.0f ? was.rounding : 4.0f), z, sizeof z);
    gw_at(ctx, r);
    if (look == EDK_ON) {
        ctx->style.button.normal = ctx->style.button.hover = ctx->style.button.active = nk_style_item_color(GW_ACCENT_DIM);
        ctx->style.button.border_color = GW_ACCENT_DIM;
    }
    hit = look == EDK_PRIMARY ? gw_button_primary(ctx, z, enabled)
          : look == EDK_QUIET && enabled ? gw_button_flat(ctx, z, GW_TEXT)
          : look == EDK_DANGER && enabled ? gw_button_danger(ctx, z)
          : look == EDK_QUIET ? (gw_button_flat(ctx, z, GW_FAINT), 0) : gw_button(ctx, z, enabled);
    ctx->style.button = was;
    if (!enabled)
        off(k, r, tip);
    edk_tip(k, r, tip);
    return hit;
}

int edk_tabs(edk *k, struct nk_rect r, const char *const *names, const struct nk_color *dots, int n, int now)
{
    float all = 0.0f, gap, x;
    int i, hit = -1;
    for (i = 0; i < n; i++)
        all += gw_text_w(k->f.f->ui, names[i]);
    gap = (r.w - all) / (float)n; /* the same room around each */
    for (i = 0, x = r.x; i < n; i++) {
        float w = gw_text_w(k->f.f->ui, names[i]);
        struct nk_rect b = nk_rect(x, r.y, w + gap, r.h);
        int over = edk_over(k, b);
        if (over && i != now)
            nk_fill_rect(k->cv, nk_rect(b.x + 1.0f, b.y + 2.0f, b.w - 2.0f, b.h - 5.0f), 4.0f, GW_HOVER);
        gw_text(k->cv, x + gap / 2.0f, r.y + (r.h - k->f.f->ui->height) / 2.0f, names[i], k->f.f->ui, i == now || over ? GW_TEXT : GW_DIM);
        if (i == now)
            nk_fill_rect(k->cv, nk_rect(b.x + 3.0f, r.y + r.h - 2.0f, b.w - 6.0f, 2.0f), 1.0f, GW_ACCENT);
        if (dots != NULL && dots[i].a != 0)
            gw_dot(k->cv, x + gap / 2.0f + w + 6.0f, r.y + 10.0f, 3.5f, dots[i]);
        if (edk_pressed(k, b))
            hit = i;
        x += w + gap;
    }
    return hit;
}

int edk_drop_button(edk *k, struct nk_rect r, const char *label, int look, int enabled, const char *tip)
{
    struct nk_context *ctx = k->ctx;
    struct nk_style_button b = ctx->style.button;
    struct nk_color c = enabled ? GW_TEXT : GW_FAINT;
    float x = r.x + r.w - 15.0f, y = r.y + r.h / 2.0f;
    int hit;
    if (look == EDK_QUIET) {
        b.border = 0.0f;
        b.normal = nk_style_item_color(fade(GW_PANEL, 0));
    } else
        b.normal = nk_style_item_color(GW_FIELD);
    if (!enabled)
        b.hover = b.active = b.normal;
    gw_at(ctx, r);
    hit = nk_button_label_styled(ctx, &b, "") && enabled;
    edk_label(k, nk_rect(r.x + 10.0f, r.y, r.w - 32.0f, r.h), label, k->f.f->ui, c, 0);
    nk_stroke_line(k->cv, x - 4.0f, y - 2.0f, x, y + 2.0f, 1.5f, GW_DIM);
    nk_stroke_line(k->cv, x, y + 2.0f, x + 4.0f, y - 2.0f, 1.5f, GW_DIM);
    if (!enabled)
        off(k, r, tip);
    edk_tip(k, r, tip);
    return hit;
}

int edk_check(edk *k, struct nk_rect r, const char *label, int on, const char *tip)
{
    struct nk_rect b = nk_rect(r.x, whole(r.y + (r.h - 16.0f) / 2.0f), 16.0f, 16.0f);
    float w = minf(r.w, 26.0f + gw_text_w(k->f.f->ui, label));
    int over = edk_over(k, nk_rect(r.x, r.y, w, r.h));
    nk_fill_rect(k->cv, b, 4.0f, on ? GW_ACCENT : GW_FIELD);
    nk_stroke_rect(k->cv, b, 4.0f, 1.0f, on ? GW_ACCENT : over ? GW_DIM : GW_LINE);
    if (on) {
        nk_stroke_line(k->cv, b.x + 4.0f, b.y + 8.5f, b.x + 7.0f, b.y + 11.5f, 2.0f, nk_rgb(255, 255, 255));
        nk_stroke_line(k->cv, b.x + 7.0f, b.y + 11.5f, b.x + 12.0f, b.y + 5.0f, 2.0f, nk_rgb(255, 255, 255));
    }
    edk_label(k, nk_rect(r.x + 24.0f, r.y, r.w - 24.0f, r.h), label, k->f.f->ui, GW_TEXT, 0);
    edk_tip(k, nk_rect(r.x, r.y, w, r.h), tip);
    return edk_pressed(k, nk_rect(r.x, r.y, w, r.h));
}

int edk_choices(edk *k, struct nk_rect r, const char *const *names, int n, int now)
{
    int i, hit = -1;
    nk_fill_rect(k->cv, r, 6.0f, GW_FIELD);
    nk_stroke_rect(k->cv, r, 6.0f, 1.0f, GW_LINE);
    for (i = 0; i < n; i++) {
        float x0 = whole(r.x + r.w * (float)i / (float)n), x1 = whole(r.x + r.w * (float)(i + 1) / (float)n);
        struct nk_rect q = nk_rect(x0 + 2.0f, r.y + 2.0f, x1 - x0 - 4.0f, r.h - 4.0f);
        char z[60];
        int over = edk_over(k, q);
        if (i == now)
            nk_fill_rect(k->cv, q, 4.0f, GW_ACCENT_DIM);
        else if (over)
            nk_fill_rect(k->cv, q, 4.0f, GW_HOVER);
        gw_fit(k->f.f->ui, names[i], q.w - 4.0f, z, sizeof z);
        gw_text(k->cv, whole(q.x + (q.w - gw_text_w(k->f.f->ui, z)) / 2.0f), whole(q.y + (q.h - k->f.f->ui->height) / 2.0f), z,
                k->f.f->ui, i == now || over ? GW_TEXT : GW_DIM);
        if (i != now && edk_pressed(k, q))
            hit = i;
    }
    return hit;
}

void edk_scroll(edk *k, int owner, struct nk_rect bar, int across, float total, float seen, float *pos)
{
    float room = total - seen, len = across ? bar.w : bar.h, size, at, m;
    struct nk_rect g;
    if (room <= 0.5f) {
        *pos = 0.0f;
        return;
    }
    *pos = maxf(0.0f, minf(*pos, room));
    size = maxf(24.0f, len * seen / total);
    m = across ? k->ctx->input.mouse.pos.x : k->ctx->input.mouse.pos.y;
    if (k->hold == owner)
        *pos = maxf(0.0f, minf(k->hold_was + (m - k->hold_from) * room / maxf(1.0f, len - size), room));
    at = (len - size) * *pos / room;
    g = across ? nk_rect(bar.x + at, bar.y, size, bar.h) : nk_rect(bar.x, bar.y + at, bar.w, size);
    if (k->hold == 0 && edk_pressed(k, bar)) {
        if (!edk_over(k, g)) /* beside it: the middle of what is seen goes there */
            *pos = maxf(0.0f, minf((m - (across ? bar.x : bar.y) - size / 2.0f) * room / maxf(1.0f, len - size), room));
        k->hold = owner;
        k->hold_from = m;
        k->hold_was = *pos;
    }
    if (across)
        g.y += 2.0f, g.h -= 4.0f;
    else
        g.x += 2.0f, g.w -= 4.0f;
    g.x = floorf(g.x + 0.5f), g.y = floorf(g.y + 0.5f), g.w = floorf(g.w + 0.5f), g.h = floorf(g.h + 0.5f);
    nk_fill_rect(k->cv, g, 2.0f, k->hold == owner || edk_over(k, bar) ? GW_FAINT : GW_LINE);
}

int edk_split(edk *k, int owner, struct nk_rect r, int across, float *pos, float lo, float hi)
{
    struct nk_rect wide = across ? nk_rect(r.x, r.y - 2.0f, r.w, r.h + 4.0f) : nk_rect(r.x - 2.0f, r.y, r.w + 4.0f, r.h);
    float m = across ? k->ctx->input.mouse.pos.y : k->ctx->input.mouse.pos.x;
    int held = k->hold == owner, over = edk_over(k, wide);
    if (k->hold == 0 && edk_pressed(k, wide)) {
        k->hold = owner;
        k->hold_from = m;
        k->hold_was = *pos;
        held = 1;
    }
    nk_fill_rect(k->cv, r, 0.0f, held || over ? GW_ACCENT_DIM : GW_LINE);
    if (!held)
        return 0;
    *pos = whole(maxf(lo, minf(k->hold_was + m - k->hold_from, hi)));
    return k->ctx->input.mouse.buttons[NK_BUTTON_LEFT].down ? 1 : -1;
}

/* ---- rows of a panel -------------------------------------------------------------------------- */

int edk_panel(edk *k, const char *name, struct nk_rect r, float *height)
{
    struct nk_vec2 at;
    if (!gw_part_begin(k->ctx, name, r, GW_PANEL, 0.0f, 1))
        return 0;
    nk_layout_space_begin(k->ctx, NK_STATIC, maxf(1.0f, *height), INT_MAX);
    at = nk_layout_space_to_screen(k->ctx, nk_vec2(0.0f, 0.0f));
    k->px = whole(at.x) + 14.0f;
    k->p0 = k->py = whole(at.y) + 10.0f;
    k->pw = r.w - 28.0f;
    k->p_height = height;
    return 1;
}

void edk_panel_end(edk *k)
{
    float h = k->py - k->p0 + 24.0f;
    if (*k->p_height != h) {
        *k->p_height = h;
        k->again = 1; /* the scroll bar knows it only then */
    }
    nk_layout_space_end(k->ctx);
    gw_part_end(k->ctx);
}

struct nk_rect edk_line(edk *k, float h)
{
    struct nk_rect r = nk_rect(k->px, k->py, k->pw, h);
    k->py += h + 6.0f;
    return r;
}

struct nk_rect edk_row(edk *k, const char *label)
{
    struct nk_rect r = edk_line(k, 28.0f);
    edk_label(k, nk_rect(r.x, r.y, LABEL_W - 8.0f, r.h), label, k->f.f->ui, GW_DIM, 0);
    return nk_rect(r.x + LABEL_W, r.y, r.w - LABEL_W, r.h);
}

struct nk_rect edk_part(struct nk_rect r, int i, int n)
{
    float gap = 6.0f, w = (r.w - gap * (float)(n - 1)) / (float)n, x0 = whole(r.x + (w + gap) * (float)i);
    return nk_rect(x0, r.y, whole(r.x + (w + gap) * (float)i + w) - x0, r.h);
}

void edk_space(edk *k, float h) { k->py += h; }

void edk_head(edk *k, const char *z)
{
    struct nk_rect r;
    if (k->py > k->p0 + 1.0f)
        k->py += 8.0f;
    r = edk_line(k, 20.0f);
    edk_label(k, r, z, k->f.f->bold, GW_TEXT, 0);
}

void edk_words(edk *k, const char *z, struct nk_color c, int lines)
{
    const struct nk_user_font *f = k->f.f->small;
    float h = lines > 0 ? (f->height + 5.0f) * (float)lines : edk_wrap(k->cv, f, z, 0, 0, k->pw, 0, c, 0);
    (void)edk_wrap(k->cv, f, z, k->px, k->py, k->pw, lines, c, 1);
    k->py += h + 4.0f;
}

/* ---- problems ----------------------------------------------------------------------------------- */

/* What repairs all of a kind, on its button. NULL: problems of that code are never put together. */
static const char *kind_fix(int code)
{
    switch (code) {
    case SBX_I_NAME_BAD:
    case SBX_I_NAME_TWICE:
    case SBX_I_RUNWAY_NUMBER:
    case SBX_I_CALLSIGN_BAD:
    case SBX_I_CALLSIGN_TWICE: return T(gui_edit_problems_fix_rename);
    case SBX_I_FEW_POINTS:
    case SBX_I_FAR_AWAY: return T(gui_edit_problems_fix_remove);
    case SBX_I_ALONE:
    case SBX_I_CROSSING: return T(gui_edit_problems_fix_connect);
    case SBX_I_NEAR_MISS: return T(gui_edit_problems_fix_extend);
    case SBX_I_HOLD_RUNWAY: return T(gui_edit_problems_fix_set);
    case SBX_I_SAME_SPOT:
    case SBX_I_NO_SURFACE: return T(gui_edit_problems_fix_move);
    case SBX_I_BELOW_FIELD: return T(gui_edit_problems_fix_ground);
    case SBX_I_VALUE:
    case SBX_I_RUNWAY_ENDS:
    case SBX_I_DISPLACED:
    case SBX_I_ORDER:
    case SBX_I_HOLD_ALONE:
    case SBX_I_SPEED:
    case SBX_I_COMMAND:
    case SBX_I_PLACE: return T(gui_edit_problems_fix_any);
    default: return NULL;
    }
}

/* Several of a kind in words. */
static void kind_many(int code, int n, char *z, size_t cap)
{
    switch (code) {
    case SBX_I_NAME_BAD: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_name_bad, n), n); return;
    case SBX_I_NAME_TWICE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_name_twice, n), n); return;
    case SBX_I_FEW_POINTS: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_few_points, n), n); return;
    case SBX_I_ALONE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_alone, n), n); return;
    case SBX_I_NEAR_MISS: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_near_miss, n), n); return;
    case SBX_I_CROSSING: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_crossing, n), n); return;
    case SBX_I_RUNWAY_NUMBER: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_runway_number, n), n); return;
    case SBX_I_FAR_AWAY: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_far_away, n), n); return;
    case SBX_I_HOLD_RUNWAY: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_hold_runway, n), n); return;
    case SBX_I_VALUE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_value, n), n); return;
    case SBX_I_RUNWAY_ENDS: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_runway_ends, n), n); return;
    case SBX_I_DISPLACED: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_displaced, n), n); return;
    case SBX_I_ORDER: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_order, n), n); return;
    case SBX_I_HOLD_ALONE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_hold_alone, n), n); return;
    case SBX_I_CALLSIGN_BAD: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_callsign_bad, n), n); return;
    case SBX_I_CALLSIGN_TWICE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_callsign_twice, n), n); return;
    case SBX_I_SAME_SPOT: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_same_spot, n), n); return;
    case SBX_I_BELOW_FIELD: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_below_field, n), n); return;
    case SBX_I_NO_SURFACE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_no_surface, n), n); return;
    case SBX_I_SPEED: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_speed, n), n); return;
    case SBX_I_COMMAND: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_command, n), n); return;
    case SBX_I_PLACE: (void)text_snprintf(z, cap, TN(gui_edit_problems_many_place, n), n); return;
    default: gw_copy(z, cap, ""); return;
    }
}

#define ALIKE 3u /* so many of a kind are one row */

/* A row of the list: a dot, text, and a button under it. group: 0 a single one, 1 closed, 2 open; in: one of an
 * open group. Returns EDK_SHOW or EDK_FIX when it was clicked. */
static int issue_row(edk *k, struct nk_rect list, float *y, int severity, const char *text, const char *fix, int group, int in)
{
    const gui_fonts *f = k->f.f;
    float left = in ? 34.0f : 24.0f, w = list.w - 18.0f - left - 10.0f;
    float th = edk_wrap(k->cv, f->small, text, 0, 0, w, 0, GW_TEXT, 0), h = th + 13.0f + (fix[0] ? 30.0f : 0.0f);
    struct nk_rect q = nk_rect(list.x + 6.0f, *y, list.w - 18.0f, h), b;
    int did = 0, on_fix;
    *y += h + 2.0f;
    if (q.y + q.h < list.y || q.y > list.y + list.h)
        return 0;
    b = nk_rect(q.x + left, q.y + th + 7.0f, minf(w, gw_text_w(f->ui, fix) + 26.0f), 24.0f);
    on_fix = fix[0] && edk_over(k, b);
    if (edk_over(k, q) && !on_fix)
        nk_fill_rect(k->cv, q, 6.0f, GW_HOVER);
    gw_dot(k->cv, q.x + (in ? 24.0f : 12.0f), q.y + 13.0f, in ? 2.5f : 3.5f,
           severity == SBX_ERROR ? GW_ERR : severity == SBX_WARN ? GW_WARN : GW_DIM);
    if (group) { /* a mark that says it opens */
        float cx = q.x + q.w - 13.0f, cy = q.y + 13.0f, d = group == 2 ? 3.0f : -3.0f;
        if (group == 2) {
            nk_stroke_line(k->cv, cx - 4.0f, cy - 2.0f, cx, cy + 2.0f, 1.5f, GW_DIM);
            nk_stroke_line(k->cv, cx, cy + 2.0f, cx + 4.0f, cy - 2.0f, 1.5f, GW_DIM);
        } else {
            nk_stroke_line(k->cv, cx - 2.0f, cy + d - 1.0f, cx + 2.0f, cy, 1.5f, GW_DIM);
            nk_stroke_line(k->cv, cx + 2.0f, cy, cx - 2.0f, cy - d + 1.0f, 1.5f, GW_DIM);
        }
    }
    (void)edk_wrap(k->cv, f->small, text, q.x + left, q.y + 7.0f, w, 0, GW_TEXT, 1);
    if (fix[0] && edk_button(k, b, fix, EDK_PLAIN, 1, NULL))
        did = EDK_FIX;
    else if (!on_fix && edk_pressed(k, q))
        did = EDK_SHOW;
    return did;
}

int edk_issues(edk *k, int owner, struct nk_rect r, edk_problems *p, const sbx_issues *l, int can_all, size_t *which)
{
    const gui_fonts *f = k->f.f;
    char z[320], fix[160];
    unsigned count[sizeof p->open] = {0};
    float y = r.y + 40.0f, all;
    struct nk_rect clip = k->cv->clip, list = nk_rect(r.x, y, r.w, r.h - 44.0f);
    size_t i, j;
    int did = 0;
    z[0] = '\0';
    if (l->n == 0)
        gw_copy(z, sizeof z, p->none);
    else {
        char e[120] = "", w[120] = "";
        if (l->errors > 0)
            (void)text_snprintf(e, sizeof e, TN(gui_edit_problems_errors, l->errors), (int)l->errors);
        if (l->warnings > 0)
            (void)text_snprintf(w, sizeof w, TN(gui_edit_problems_warnings, l->warnings), (int)l->warnings);
        if (e[0] && w[0])
            (void)text_snprintf(z, sizeof z, T(gui_edit_problems_both), e, w);
        else
            gw_copy(z, sizeof z, e[0] ? e : w);
    }
    edk_label(k, nk_rect(r.x + 14.0f, r.y + 6.0f, r.w - (can_all > 0 ? 120.0f : 28.0f), 28.0f), z, f->ui, l->n ? GW_TEXT : GW_DIM, 0);
    if (can_all > 0 && edk_button(k, nk_rect(r.x + r.w - 98.0f, r.y + 7.0f, 84.0f, 26.0f), T(gui_edit_problems_fix_all), EDK_PLAIN, 1,
                                  T(gui_edit_problems_fix_all_tip)))
        did = EDK_FIX_ALL;
    for (i = 0; i < l->n; i++)
        if (l->v[i].code > 0 && (size_t)l->v[i].code < sizeof p->open)
            count[l->v[i].code]++;
    nk_push_scissor(k->cv, list);
    if (edk_over(k, list)) {
        p->scroll -= k->ctx->input.mouse.scroll_delta.y * 40.0f;
        k->ctx->input.mouse.scroll_delta.y = 0.0f;
    }
    y -= p->scroll;
    all = y;
    for (i = 0; i < l->n; i++) {
        const sbx_issue *x = &l->v[i];
        unsigned c = x->code > 0 && (size_t)x->code < sizeof p->open ? (unsigned)x->code : 0u;
        const char *repair = c != 0 && count[c] >= ALIKE ? kind_fix((int)c) : NULL;
        int hit, can = 0;
        if (repair == NULL) {
            fix[0] = '\0';
            (void)p->fix(p->ud, x, fix, sizeof fix);
            hit = issue_row(k, list, &y, x->severity, x->text, fix, 0, 0);
            if (hit) {
                did = hit;
                *which = i;
            }
            continue;
        }
        for (j = 0; j < i && l->v[j].code != (int)c; j++)
            ;
        if (j < i)
            continue; /* its group is above */
        for (j = i; j < l->n && can != 1; j++)
            if (l->v[j].code == (int)c)
                can = p->fix(p->ud, &l->v[j], fix, sizeof fix);
        kind_many((int)c, (int)count[c], z, sizeof z);
        hit = issue_row(k, list, &y, x->severity, z, can == 1 ? repair : "", p->open[c] ? 2 : 1, 0);
        if (hit == EDK_FIX) {
            did = EDK_FIX_KIND;
            *which = i;
        } else if (hit == EDK_SHOW) {
            p->open[c] = !p->open[c];
            k->again = 1;
        }
        for (j = i; j < l->n && p->open[c]; j++) {
            if (l->v[j].code != (int)c)
                continue;
            fix[0] = '\0';
            (void)p->fix(p->ud, &l->v[j], fix, sizeof fix);
            hit = issue_row(k, list, &y, l->v[j].severity, l->v[j].text, fix, 0, 1);
            if (hit) {
                did = hit;
                *which = j;
            }
        }
    }
    edk_scroll(k, owner, nk_rect(r.x + r.w - 10.0f, list.y, 9.0f, list.h), 0, y - all + 8.0f, list.h, &p->scroll);
    nk_push_scissor(k->cv, clip);
    return did;
}
