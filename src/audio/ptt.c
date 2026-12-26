/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "audio/ptt.h"

#include <stdlib.h>
#include <string.h>

#include "audio/backend.h"
#include "core/buf.h"
#include "core/thread.h"
#include "text/voice.h"

#define RELEASE_US 15000u     /* a contact open for less is still closed */
#define ALTGR_US 40000u       /* AltGr is Left Ctrl and, a moment later, Right Alt */

/* Keys at their number, mouse buttons behind them. */
#define MOUSE_AT (PTT_KEY_MAX + 1)
#define SLOTS (MOUSE_AT + 9)
#define BYTES ((SLOTS + 7) / 8)
#define MOUSE_FIRST 3u
#define MOUSE_LAST 8u
#define PLACES (2 * PTT_JOYS_MAX) /* the source's joysticks, then the fed ones */

typedef struct {
    int armed;                /* seen open since it was bound */
    int held;
    uint64_t seen_us;         /* closed last */
} contact;

/* What was open since learning began: only its next press counts. */
typedef struct {
    uint64_t until_us;        /* 0: begins with the next poll */
    uint64_t ctrl_us;         /* Left Ctrl came then: waiting for AltGr */
    uint8_t open[BYTES];
    char joy[PLACES][PTT_ID_MAX];
    uint8_t joy_open[PLACES][PTT_BUTTONS_MAX / 8];
} lesson;

struct ptt {
    ptt_config cfg;
    void *src;                /* the source's; NULL: none */
    mutex_t mu;
    ptt_binding b[PTT_BINDINGS_MAX];
    contact c[PTT_BINDINGS_MAX];
    size_t n;
    uint8_t fed[BYTES];       /* held in the window */
    uint8_t hit[BYTES];       /* pressed there since the last poll */
    ptt_joy joy[PTT_JOYS_MAX]; /* fed */
    uint64_t since_us;        /* of this press */
    int active, cut;
    int learning, learned;    /* learned: 1 there is one, -1 none */
    lesson lesson;
    ptt_binding found;
};

static int bit(const uint8_t *m, size_t i) { return m[i / 8] >> (i % 8) & 1; }
static void bit_set(uint8_t *m, size_t i) { m[i / 8] = (uint8_t)(m[i / 8] | 1u << (i % 8)); }
static void bit_clear(uint8_t *m, size_t i) { m[i / 8] = (uint8_t)(m[i / 8] & ~(1u << (i % 8))); }

/* ---- names ------------------------------------------------------------------- */

static const struct {
    uint16_t code;
    const char *name;         /* in the settings */
    text_ref label;           /* what the user sees; NULL: the character itself */
} key_names[] = {
    {32, "Space", TR(voice_key_space)},
    {39, "Apostrophe", NULL},
    {44, "Comma", NULL},
    {45, "Minus", NULL},
    {46, "Period", NULL},
    {47, "Slash", NULL},
    {59, "Semicolon", NULL},
    {61, "Equal", NULL},
    {91, "BracketLeft", NULL},
    {92, "Backslash", NULL},
    {93, "BracketRight", NULL},
    {96, "Grave", NULL},
    {161, "World1", TR(voice_key_world_1)},
    {162, "World2", TR(voice_key_world_2)},
    {256, "Escape", TR(voice_key_escape)},
    {257, "Enter", TR(voice_key_enter)},
    {258, "Tab", TR(voice_key_tab)},
    {259, "Backspace", TR(voice_key_backspace)},
    {260, "Insert", TR(voice_key_insert)},
    {261, "Delete", TR(voice_key_delete)},
    {262, "Right", TR(voice_key_right)},
    {263, "Left", TR(voice_key_left)},
    {264, "Down", TR(voice_key_down)},
    {265, "Up", TR(voice_key_up)},
    {266, "PageUp", TR(voice_key_page_up)},
    {267, "PageDown", TR(voice_key_page_down)},
    {268, "Home", TR(voice_key_home)},
    {269, "End", TR(voice_key_end)},
    {280, "CapsLock", TR(voice_key_caps_lock)},
    {281, "ScrollLock", TR(voice_key_scroll_lock)},
    {282, "NumLock", TR(voice_key_num_lock)},
    {283, "PrintScreen", TR(voice_key_print_screen)},
    {284, "Pause", TR(voice_key_pause)},
    {330, "NumDecimal", TR(voice_key_num_decimal)},
    {331, "NumDivide", TR(voice_key_num_divide)},
    {332, "NumMultiply", TR(voice_key_num_multiply)},
    {333, "NumSubtract", TR(voice_key_num_subtract)},
    {334, "NumAdd", TR(voice_key_num_add)},
    {335, "NumEnter", TR(voice_key_num_enter)},
    {336, "NumEqual", TR(voice_key_num_equal)},
    {340, "LeftShift", TR(voice_key_left_shift)},
    {341, "LeftCtrl", TR(voice_key_left_ctrl)},
    {342, "LeftAlt", TR(voice_key_left_alt)},
    {343, "LeftSuper", TR(voice_key_left_super)},
    {344, "RightShift", TR(voice_key_right_shift)},
    {345, "RightCtrl", TR(voice_key_right_ctrl)},
    {346, "RightAlt", TR(voice_key_right_alt)},
    {347, "RightSuper", TR(voice_key_right_super)},
    {348, "Menu", TR(voice_key_menu)},
};

#define KEY_NAMES (sizeof key_names / sizeof key_names[0])
#define KEY_NAME_MAX 16u
#define NUM_0 320u                /* the number pad's digits */

static int letter_or_digit(unsigned c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

/* 0: there is no such key. */
static int key_name(unsigned code, char out[KEY_NAME_MAX])
{
    size_t i;
    unsigned v;
    if (code <= 0x7f && letter_or_digit(code)) {
        out[0] = (char)code;
        out[1] = '\0';
        return 1;
    }
    if (code >= 290 && code <= 314) { /* F1 to F25 */
        v = code - 289;
        out[0] = 'F';
        i = 1;
        if (v >= 10)
            out[i++] = (char)('0' + v / 10);
        out[i++] = (char)('0' + v % 10);
        out[i] = '\0';
        return 1;
    }
    if (code >= NUM_0 && code <= NUM_0 + 9) {
        memcpy(out, "Num", 3);
        out[3] = (char)('0' + (code - NUM_0));
        out[4] = '\0';
        return 1;
    }
    for (i = 0; i < KEY_NAMES; i++)
        if (key_names[i].code == code) {
            memcpy(out, key_names[i].name, strlen(key_names[i].name) + 1);
            return 1;
        }
    return 0;
}

static unsigned lower(char c)
{
    unsigned u = (unsigned char)c;
    return u >= 'A' && u <= 'Z' ? u + 32 : u;
}

static int same_word(slice s, const char *w)
{
    size_t i;
    for (i = 0; i < s.n; i++)
        if (w[i] == '\0' || lower(s.p[i]) != lower(w[i]))
            return 0;
    return w[i] == '\0';
}

static unsigned key_code(slice s)
{
    char name[KEY_NAME_MAX];
    unsigned c;
    for (c = 32; c <= PTT_KEY_MAX; c++)
        if (key_name(c, name) && same_word(s, name))
            return c;
    return 0;
}

/* ---- text --------------------------------------------------------------------- */

static int id_ok(const char *id)
{
    size_t i;
    for (i = 0; i < PTT_ID_MAX && id[i] != '\0'; i++)
        if (id[i] <= 0x20 || id[i] >= 0x7f || id[i] == ';')
            return 0;
    return i > 0 && i < PTT_ID_MAX;
}

int ptt_valid(const ptt_binding *b)
{
    char name[KEY_NAME_MAX];
    if (b->action >= 32 && b->action != PTT_SELECTED)
        return 0;
    switch (b->kind) {
    case PTT_KEY:
        return key_name(b->code, name);
    case PTT_MOUSE:
        return b->code >= MOUSE_FIRST && b->code <= MOUSE_LAST;
    case PTT_JOY:
        return b->code >= 1 && b->code <= PTT_BUTTONS_MAX && id_ok(b->joy) && memchr(b->name, 0, PTT_NAME_MAX) != NULL;
    default:
        return 0;
    }
}

static size_t finish(buf *b, char *out, size_t cap)
{
    size_t n = b->len;
    if (b->err || n >= cap)
        n = 0;
    if (n > 0)
        memcpy(out, b->p, n);
    if (cap > 0)
        out[n] = '\0';
    buf_free(b);
    return n;
}

static void put(buf *t, const ptt_binding *b)
{
    char name[PTT_NAME_MAX];
    size_t i;
    if (b->action == PTT_SELECTED)
        buf_puts(t, "tx");
    else {
        buf_puts(t, "radio");
        buf_put_u64(t, b->action + 1u);
    }
    if (b->kind == PTT_KEY) {
        if (key_name(b->code, name)) {
            buf_puts(t, " key ");
            buf_puts(t, name);
        }
    } else if (b->kind == PTT_MOUSE) {
        buf_puts(t, " mouse ");
        buf_put_u64(t, b->code);
    } else {
        buf_puts(t, " joy ");
        buf_puts(t, b->joy);
        buf_putc(t, ' ');
        buf_put_u64(t, b->code);
        audio_copy_name(name, sizeof name, b->name, strlen(b->name));
        for (i = 0; name[i] != '\0'; i++)
            if (name[i] == ';')
                name[i] = ',';
        if (name[0] != '\0') {
            buf_putc(t, ' ');
            buf_puts(t, name);
        }
    }
}

size_t ptt_format(const ptt_binding *b, char *out, size_t cap) { return ptt_format_list(b, 1, out, cap); }

size_t ptt_format_list(const ptt_binding *b, size_t n, char *out, size_t cap)
{
    buf t;
    size_t i;
    buf_init(&t, PTT_LIST_TEXT_MAX);
    for (i = 0; i < n; i++) {
        if (!ptt_valid(&b[i])) {
            t.err = 1;
            break;
        }
        if (i > 0)
            buf_puts(&t, "; ");
        put(&t, &b[i]);
    }
    return finish(&t, out, cap);
}

static slice trim(slice s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
        s = slice_drop(s, 1);
    while (s.n > 0 && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t'))
        s.n--;
    return s;
}

/* Takes the next word off *s. */
static slice word(slice *s)
{
    slice w;
    *s = trim(*s);
    w = *s;
    w.n = 0;
    while (w.n < s->n && s->p[w.n] != ' ' && s->p[w.n] != '\t')
        w.n++;
    *s = trim(slice_drop(*s, w.n));
    return w;
}

int ptt_parse(slice s, ptt_binding *out)
{
    ptt_binding b;
    slice action = word(&s), kind = word(&s), what = word(&s);
    int v;
    memset(&b, 0, sizeof b);
    if (same_word(action, "tx"))
        b.action = PTT_SELECTED;
    else if (slice_has_prefix(action, "radio") && slice_to_int(slice_drop(action, 5), 1, 32, &v) == 0)
        b.action = (uint8_t)(v - 1);
    else
        return -1;
    if (same_word(kind, "key")) {
        b.kind = PTT_KEY;
        b.code = (uint16_t)key_code(what);
    } else if (same_word(kind, "mouse")) {
        b.kind = PTT_MOUSE;
        if (slice_to_int(what, (int)MOUSE_FIRST, (int)MOUSE_LAST, &v) != 0)
            return -1;
        b.code = (uint16_t)v;
    } else if (same_word(kind, "joy")) {
        slice button = word(&s);
        b.kind = PTT_JOY;
        if (what.n >= PTT_ID_MAX || slice_to_int(button, 1, (int)PTT_BUTTONS_MAX, &v) != 0)
            return -1;
        b.code = (uint16_t)v;
        if (what.n > 0)
            memcpy(b.joy, what.p, what.n);
        audio_copy_name(b.name, sizeof b.name, s.p, s.n);
        s.n = 0;
    } else
        return -1;
    if (s.n > 0 || !ptt_valid(&b))
        return -1;
    *out = b;
    return 0;
}

size_t ptt_parse_list(slice s, ptt_binding *out, size_t max)
{
    size_t n = 0;
    while (s.n > 0 && n < max) {
        slice one = s;
        one.n = 0;
        while (one.n < s.n && s.p[one.n] != ';')
            one.n++;
        if (ptt_parse(one, &out[n]) == 0)
            n++;
        s = slice_drop(s, one.n + 1);
    }
    return n;
}

/* A key's name for the user. here: the source knows what is printed on it. */
static void key_label(ptt *p, unsigned code, char *out, size_t cap)
{
    char name[KEY_NAME_MAX];
    size_t i;
    /* Punctuation differs from keyboard to keyboard. */
    if ((code > 32 && code < 0x7f && !letter_or_digit(code)) || code == 161 || code == 162) {
        if (p != NULL && p->src != NULL && p->cfg.source->label != NULL && p->cfg.source->label(p->src, code, out, cap))
            return;
        if (code < 0x7f) {
            out[0] = (char)code;
            out[1] = '\0';
            return;
        }
    }
    if (code >= NUM_0 && code <= NUM_0 + 9) {
        (void)text_snprintf(out, cap, T(voice_key_num_digit), code - NUM_0);
        return;
    }
    (void)key_name(code, name);
    for (i = 0; i < KEY_NAMES; i++)
        if (key_names[i].code == code)
            break;
    (void)text_snprintf(out, cap, "%s", i < KEY_NAMES ? text_get(text_lang_now, key_names[i].label) : name);
}

size_t ptt_label(ptt *p, const ptt_binding *b, char *out, size_t cap)
{
    buf t;
    char z[PTT_TEXT_MAX];
    buf_init(&t, PTT_TEXT_MAX);
    if (!ptt_valid(b))
        t.err = 1;
    else if (b->kind == PTT_KEY)
        key_label(p, b->code, z, sizeof z);
    else if (b->kind == PTT_MOUSE)
        (void)text_snprintf(z, sizeof z, T(voice_key_mouse), (unsigned)b->code);
    else if (b->name[0] != '\0')
        (void)text_snprintf(z, sizeof z, T(voice_key_joystick), b->name, (unsigned)b->code);
    else
        (void)text_snprintf(z, sizeof z, T(voice_key_joystick_nameless), b->joy, (unsigned)b->code);
    if (!t.err)
        buf_puts(&t, z);
    return finish(&t, out, cap);
}

void ptt_joy_id(const char *guid, unsigned nth, char out[PTT_ID_MAX])
{
    /* Bytes, two digits each: bus 0-1, maker 4-5, product 8-9, low byte first. */
    size_t len = strlen(guid), n = 0, i;
    if (len == 32 && memcmp(guid + 4, "0000", 4) == 0 && memcmp(guid + 12, "0000", 4) == 0 &&
        memcmp(guid + 20, "0000", 4) == 0 && memcmp(guid + 8, "0000", 4) != 0) {
        static const uint8_t from[8] = {10, 11, 8, 9, 18, 19, 16, 17};
        for (i = 0; i < 8; i++) {
            if (i == 4)
                out[n++] = ':';
            out[n++] = (char)lower(guid[from[i]]);
        }
    } else {
        memcpy(out, "guid-", 5);
        for (n = 5, i = 0; i < len && n < 37; i++)
            out[n++] = guid[i] > 0x20 && guid[i] < 0x7f && guid[i] != ';' ? guid[i] : '_';
    }
    if (nth > 1 && nth < 100) {
        out[n++] = ':';
        if (nth >= 10)
            out[n++] = (char)('0' + nth / 10);
        out[n++] = (char)('0' + nth % 10);
    }
    out[n] = '\0';
}

/* ---- presses -------------------------------------------------------------------- */

static size_t slot(unsigned kind, unsigned code) { return kind == PTT_MOUSE ? MOUSE_AT + code : code; }

/* The i-th place for a joystick; NULL: nothing there. */
static const ptt_joy *joy_at(ptt *p, size_t i)
{
    const ptt_joy *j;
    if (i >= PTT_JOYS_MAX)
        j = &p->joy[i - PTT_JOYS_MAX];
    else
        j = p->src != NULL && p->cfg.source->joy != NULL ? p->cfg.source->joy(p->src, i) : NULL;
    return j != NULL && j->id[0] != '\0' ? j : NULL;
}

/* 1 held, 0 not, -1 the joystick is not there. */
static int held(ptt *p, const ptt_binding *b)
{
    size_t i;
    if (b->kind != PTT_JOY) {
        i = slot(b->kind, b->code);
        return bit(p->fed, i) || bit(p->hit, i) ||
               (p->src != NULL && p->cfg.source->down(p->src, (ptt_kind)b->kind, b->code));
    }
    for (i = 0; i < PLACES; i++) {
        const ptt_joy *j = joy_at(p, i);
        if (j != NULL && strcmp(j->id, b->joy) == 0)
            return bit(j->down, b->code - 1u);
    }
    return -1;
}

static void let_go(ptt *p)
{
    memset(p->c, 0, sizeof p->c);
    p->active = 0;
}

static void want_joys(ptt *p)
{
    char ids[PTT_BINDINGS_MAX][PTT_ID_MAX];
    size_t i, j, n = 0;
    if (p->src == NULL || p->cfg.source->want == NULL)
        return;
    memset(ids, 0, sizeof ids);
    for (i = 0; i < p->n; i++) {
        if (p->b[i].kind != PTT_JOY)
            continue;
        for (j = 0; j < n && strcmp(ids[j], p->b[i].joy) != 0; j++) {
        }
        if (j == n)
            memcpy(ids[n++], p->b[i].joy, PTT_ID_MAX);
    }
    p->cfg.source->want(p->src, (const char(*)[PTT_ID_MAX])ids, n, p->learning);
}

static void learn_end(ptt *p, const ptt_binding *b)
{
    p->learning = 0;
    p->learned = b != NULL ? 1 : -1;
    if (b != NULL)
        p->found = *b;
    want_joys(p);
}

/* 1: pressed since learning began. */
static int pressed(ptt *p, unsigned kind, unsigned code)
{
    size_t i = slot(kind, code);
    int down = bit(p->fed, i) || (p->src != NULL && p->cfg.source->down(p->src, (ptt_kind)kind, code));
    if (bit(p->hit, i))
        return 1;
    if (!down)
        bit_set(p->lesson.open, i);
    return down && bit(p->lesson.open, i);
}

static void learn_step(ptt *p, uint64_t now)
{
    lesson *l = &p->lesson;
    ptt_binding b;
    char name[KEY_NAME_MAX];
    unsigned code, key = 0;
    size_t i, k;
    int altgr = 0;
    memset(&b, 0, sizeof b);
    b.action = PTT_SELECTED;
    if (l->until_us == 0)
        l->until_us = now + PTT_LEARN_US;
    /* All of them each time: what is open now must be known. */
    for (code = 32; code <= PTT_KEY_MAX; code++)
        if (key_name(code, name) && pressed(p, PTT_KEY, code)) {
            altgr |= code == PTT_KEY_RIGHT_ALT;
            if (key == 0 || key == PTT_KEY_LEFT_CTRL || code == PTT_KEY_ESCAPE)
                key = code;
        }
    if (key == PTT_KEY_ESCAPE || now >= l->until_us) {
        learn_end(p, NULL);
        return;
    }
    if (altgr)
        key = PTT_KEY_RIGHT_ALT;
    else if (l->ctrl_us != 0) {
        if (now - l->ctrl_us < ALTGR_US)
            return;
        key = PTT_KEY_LEFT_CTRL;
    } else if (key == PTT_KEY_LEFT_CTRL) {
        l->ctrl_us = now;
        return;
    }
    b.kind = PTT_KEY;
    b.code = (uint16_t)key;
    for (code = MOUSE_FIRST; code <= MOUSE_LAST; code++)
        if (pressed(p, PTT_MOUSE, code) && b.code == 0) {
            b.kind = PTT_MOUSE;
            b.code = (uint16_t)code;
        }
    for (i = 0; i < PLACES; i++) {
        const ptt_joy *j = joy_at(p, i);
        if (j == NULL || strcmp(j->id, l->joy[i]) != 0) { /* another one: nothing of it is known */
            memset(l->joy_open[i], 0, sizeof l->joy_open[i]);
            memcpy(l->joy[i], j != NULL ? j->id : "", j != NULL ? sizeof l->joy[i] : 1);
        }
        for (k = 0; j != NULL && k < PTT_BUTTONS_MAX; k++) {
            if (!bit(j->down, k))
                bit_set(l->joy_open[i], k);
            else if (bit(l->joy_open[i], k) && b.code == 0) {
                b.kind = PTT_JOY;
                b.code = (uint16_t)(k + 1);
                memcpy(b.joy, j->id, sizeof b.joy);
                memcpy(b.name, j->name, sizeof b.name);
            }
        }
    }
    if (b.code != 0)
        learn_end(p, &b);
}

void ptt_poll(ptt *p, uint64_t now, ptt_state *out)
{
    size_t i;
    memset(out, 0, sizeof *out);
    mutex_lock(&p->mu);
    if (p->src != NULL && p->cfg.source->read != NULL)
        p->cfg.source->read(p->src);
    if (p->learning) {
        out->learning = 1;
        learn_step(p, now);
    } else {
        for (i = 0; i < p->n; i++) {
            contact *c = &p->c[i];
            int r = held(p, &p->b[i]);
            if (r < 0)
                memset(c, 0, sizeof *c); /* unplugged */
            else if (!c->armed)
                c->armed = r == 0;
            else if (r) {
                c->held = 1;
                c->seen_us = now;
            } else if (c->held && now - c->seen_us >= RELEASE_US)
                c->held = 0;
            if (c->held && p->b[i].action == PTT_SELECTED)
                out->selected = 1;
            else if (c->held)
                out->radios |= (uint32_t)1 << p->b[i].action;
        }
        if (out->selected || out->radios != 0) {
            if (!p->active) {
                p->active = 1;
                p->cut = 0;
                p->since_us = now;
            } else if (p->cfg.limit_us != 0 && now - p->since_us >= p->cfg.limit_us) {
                let_go(p);
                p->cut = 1;
                out->selected = 0;
                out->radios = 0;
            }
        } else
            p->active = 0;
    }
    out->cut = (uint8_t)p->cut;
    memset(p->hit, 0, sizeof p->hit);
    mutex_unlock(&p->mu);
}

void ptt_release(ptt *p)
{
    mutex_lock(&p->mu);
    let_go(p);
    p->cut = 0;
    mutex_unlock(&p->mu);
}

int ptt_bind(ptt *p, const ptt_binding *b, size_t n)
{
    size_t i;
    if (n > PTT_BINDINGS_MAX)
        return -1;
    for (i = 0; i < n; i++)
        if (!ptt_valid(&b[i]))
            return -1;
    mutex_lock(&p->mu);
    if (n > 0)
        memcpy(p->b, b, n * sizeof *b);
    p->n = n;
    let_go(p);
    want_joys(p);
    mutex_unlock(&p->mu);
    return 0;
}

void ptt_learn(ptt *p, int on)
{
    mutex_lock(&p->mu);
    if (on || p->learning) {
        p->learning = on != 0;
        p->learned = -1;
        memset(&p->lesson, 0, sizeof p->lesson);
        memset(p->hit, 0, sizeof p->hit);
        let_go(p);
        want_joys(p);
    }
    mutex_unlock(&p->mu);
}

int ptt_learned(ptt *p, ptt_binding *out)
{
    int r;
    mutex_lock(&p->mu);
    r = p->learning ? 0 : p->learned;
    if (r == 1) {
        *out = p->found;
        p->learned = -1;
    }
    mutex_unlock(&p->mu);
    return r;
}

/* ---- from the window ---------------------------------------------------------------- */

static void changed(ptt *p)
{
    if (p->cfg.wake != NULL)
        p->cfg.wake(p->cfg.ud);
}

void ptt_feed(ptt *p, ptt_kind kind, unsigned code, int down)
{
    size_t i;
    if (!(kind == PTT_KEY && code <= PTT_KEY_MAX) && !(kind == PTT_MOUSE && code <= MOUSE_LAST))
        return;
    i = slot(kind, code);
    mutex_lock(&p->mu);
    if (down && !bit(p->fed, i)) {
        bit_set(p->fed, i);
        bit_set(p->hit, i);
    } else if (!down)
        bit_clear(p->fed, i);
    mutex_unlock(&p->mu);
    changed(p);
}

void ptt_feed_unfocus(ptt *p)
{
    mutex_lock(&p->mu);
    memset(p->fed, 0, sizeof p->fed);
    mutex_unlock(&p->mu);
    changed(p);
}

void ptt_feed_joy(ptt *p, const char *id, const char *name, const unsigned char *buttons, size_t n)
{
    ptt_joy j;
    size_t i, place = PTT_JOYS_MAX;
    int news = 0;
    if (!id_ok(id))
        return;
    memset(&j, 0, sizeof j);
    memcpy(j.id, id, strlen(id));
    audio_copy_name(j.name, sizeof j.name, name != NULL ? name : "", name != NULL ? strlen(name) : 0);
    for (i = 0; buttons != NULL && i < n && i < PTT_BUTTONS_MAX; i++)
        if (buttons[i])
            bit_set(j.down, i);
    mutex_lock(&p->mu);
    for (i = PTT_JOYS_MAX; i-- > 0;) {
        if (strcmp(p->joy[i].id, id) == 0) {
            place = i;
            break;
        }
        if (p->joy[i].id[0] == '\0')
            place = i;
    }
    if (place < PTT_JOYS_MAX) {
        if (buttons == NULL)
            memset(&j, 0, sizeof j);
        news = memcmp(p->joy[place].down, j.down, sizeof j.down) != 0;
        if (buttons != NULL || strcmp(p->joy[place].id, id) == 0)
            p->joy[place] = j;
    }
    mutex_unlock(&p->mu);
    if (news)
        changed(p);
}

/* ---- begin and end -------------------------------------------------------------------- */

ptt *ptt_new(const ptt_config *cfg)
{
    ptt *p = calloc(1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->cfg = *cfg;
    p->learned = -1;
    if (cfg->source != NULL)
        p->src = cfg->source->open(cfg->source_arg);
    mutex_init(&p->mu);
    return p;
}

void ptt_free(ptt *p)
{
    if (p == NULL)
        return;
    if (p->src != NULL)
        p->cfg.source->close(p->src);
    mutex_destroy(&p->mu);
    free(p);
}
