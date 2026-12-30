/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window without a display: see bench.h. */
#include "bench.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "desk.h"
#include "gui/fetch.h"
#include "gui/fonts.h"
#include "gui/platform.h"
#include "gui/png.h"
#include "gui/sbxcanvas.h"

int bn_checks, bn_fails;
sbw *bn_w;
struct nk_context bn_ctx;
double bn_now;

static struct nk_font_atlas atlas;
static int have_atlas;
static struct nk_font *font[5];
static struct nk_draw_null_texture null_tex;
static uint8_t *tex;
static int texw, texh;
static gin in;
static float W, H, S, mx, my;
static double dt = 1.0 / 60.0;
static struct nk_buffer cmds, verts, idx;
static int converted;
gm_model *bn_model;
static int net;
static char reason[160];
static int leftover;
static float wheel;

static bn_text texts[4096];
static unsigned char hidden[sizeof texts / sizeof texts[0]], on_canvas[sizeof texts / sizeof texts[0]];
static struct {
    struct nk_rect r;
    int at;       /* over all texts before this one */
} fill[8192];     /* what is not transparent, in the order it is drawn */
static int nfill;
static int ntext;
static struct {
    struct nk_rect r;
    int hidden, card;
} box[2048];      /* what has a border: buttons and fields, and cards, which have rounder corners */
static int nbox;

void bn_check(int ok, const char *file, int line, const char *what)
{
    bn_checks++;
    if (ok)
        return;
    bn_fails++;
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, what);
}

/* ---- fonts, as backend_glfw.c bakes them ---- */

static const nk_rune GLYPHS[] = {0x0020, 0x017F, 0x0386, 0x03CE, 0x0400, 0x045F, 0x2010, 0x2027, 0x2190, 0x2193,
                                 0x2212, 0x2212, 0x2264, 0x2265, 0x25B2, 0x25B2, 0x25BC, 0x25BC, 0x25CF, 0x25CF, 0x2713, 0x2713, 0};

static void bake(float scale)
{
    static const struct {
        int file;
        float px;
    } F[5] = {{GF_REGULAR, 14}, {GF_SEMIBOLD, 14}, {GF_SEMIBOLD, 20}, {GF_REGULAR, 12}, {GF_MONO, 12}};
    const void *img;
    int k;
    if (have_atlas)
        nk_font_atlas_clear(&atlas);
    nk_font_atlas_init_default(&atlas);
    have_atlas = 1;
    nk_font_atlas_begin(&atlas);
    for (k = 0; k < 5; k++) {
        struct nk_font_config cfg = nk_font_config(F[k].px * scale);
        size_t n = 0;
        const unsigned char *ttf = gf_ttf(F[k].file, &n);
        cfg.range = GLYPHS;
        cfg.oversample_h = 2;
        cfg.oversample_v = 1;
        font[k] = nk_font_atlas_add_from_memory(&atlas, (void *)(uintptr_t)ttf, (nk_size)n, F[k].px * scale, &cfg);
    }
    img = nk_font_atlas_bake(&atlas, &texw, &texh, NK_FONT_ATLAS_RGBA32);
    free(tex);
    tex = malloc((size_t)texw * (size_t)texh * 4u);
    memcpy(tex, img, (size_t)texw * (size_t)texh * 4u);
    nk_font_atlas_end(&atlas, nk_handle_id(1), &null_tex);
    for (k = 0; k < 5; k++)
        font[k]->handle.height = F[k].px;
}

/* ---- the window ---- */

static long long clock_ms(void *ud)
{
    (void)ud;
    return (long long)(bn_now * 1000.0);
}

/* 2027-01-05: the invented navigation data of nav_world.h is current, that of the fixtures is not. */
static long long utc_s(void *ud)
{
    (void)ud;
    return 1799107200;
}

static void retry(void *ud)
{
    (void)ud;
    desk_retries++;
}

static char *board;

static void clip_copy(nk_handle ud, const char *z, int n)
{
    (void)ud;
    free(board);
    board = malloc((size_t)n + 1u);
    if (board != NULL) {
        memcpy(board, z, (size_t)n);
        board[n] = '\0';
    }
}

static void clip_paste(nk_handle ud, struct nk_text_edit *to)
{
    (void)ud;
    if (board != NULL)
        (void)nk_textedit_paste(to, board, (int)strlen(board));
}

void bn_clip_put(const char *z) { clip_copy(nk_handle_ptr(NULL), z, (int)strlen(z)); }
const char *bn_clip(void) { return board != NULL ? board : ""; }

static void at_home(sbw_host *host)
{
    host->clock_ms = clock_ms;
    host->utc_s = utc_s;
    host->retry = retry;
    host->ud = NULL;
    host->cid = DESK_CID;
}

sbw *bn_second(const char *conf)
{
    sbw_host host;
    at_home(&host);
    return sbw_new(&host, conf);
}

void bn_open(int w, int h, float scale, const char *conf)
{
    sbw_host host;
    if (scale != S || !have_atlas)
        bake(scale);
    W = (float)w;
    H = (float)h;
    S = scale;
    at_home(&host);
    memset(&in, 0, sizeof in);
    nk_init_default(&bn_ctx, &font[0]->handle);
    bn_ctx.clip.copy = clip_copy;
    bn_ctx.clip.paste = clip_paste;
    nk_buffer_init_default(&cmds);
    nk_buffer_init_default(&verts);
    nk_buffer_init_default(&idx);
    gw_style(&bn_ctx);
    nk_input_begin(&bn_ctx);
    bn_model = gm_new();
    net = SBW_NO_NET;
    dt = 1.0 / 60.0;
    bn_w = sbw_new(&host, conf);
    mx = my = -100.0f;
    desk_reset();
    bn_frames(1);
}

void bn_close(void)
{
    sbw_free(bn_w);
    bn_w = NULL;
    gm_free(bn_model);
    nk_buffer_free(&cmds);
    nk_buffer_free(&verts);
    nk_buffer_free(&idx);
    nk_free(&bn_ctx);
}

void bn_resize(int w, int h)
{
    W = (float)w;
    H = (float)h;
    bn_frames(2);
}

void bn_net(int n, const char *why)
{
    net = n;
    gw_copy(reason, sizeof reason, why != NULL ? why : "");
    bn_frames(2);
}

void bn_frame_s(double s) { dt = s; }

static void gather(void);

static void all_fonts(gui_fonts *f)
{
    f->ui = &font[0]->handle;
    f->bold = &font[1]->handle;
    f->title = &font[2]->handle;
    f->small = &font[3]->handle;
    f->mono = &font[4]->handle;
}

/* The next frame's input. */
static void begin(void)
{
    if (leftover) { /* what the last frame drew has been looked at */
        nk_clear(&bn_ctx);
        nk_input_begin(&bn_ctx);
    }
    gin_frame(&in);
    gw_input(&bn_ctx, &in);
    if (wheel != 0.0f)
        nk_input_scroll(&bn_ctx, nk_vec2(0, wheel));
    wheel = 0.0f;
    bn_now += dt;
    leftover = 1;
}

static void one(void)
{
    static gui_fonts f;
    static int was_online;
    sbw_link l;
    int chord, mods;
    begin();
    all_fonts(&f);
    memset(&l, 0, sizeof l);
    l.net = net;
    l.reason = reason;
    l.name = net == SBW_NO_NET ? "" : "Test network";
    l.c = net == SBW_ONLINE ? desk_client() : NULL;
    l.net_ms = net == SBW_ONLINE ? desk_net_ms() : 0;
    sbw_link_set(bn_w, &l);
    if (net == SBW_ONLINE)
        desk_step(bn_w, !was_online);
    was_online = net == SBW_ONLINE;
    sbw_poll(bn_w);
    nk_input_end(&bn_ctx);
    chord = in.chord;
    mods = in.mods;
    sbw_draw(bn_w, &bn_ctx, &f, W, H, S, bn_now, chord, mods);
    converted = 0;
    gather();
}

void bn_canvas(struct sbc *c) { bn_canvas_with(c, NULL); }

void bn_canvas_with(struct sbc *c, void (*draw)(struct sbc *c))
{
    gui_fonts f;
    begin();
    all_fonts(&f);
    nk_input_end(&bn_ctx);
    if (nk_begin(&bn_ctx, "canvas", nk_rect(0, 0, W, H), NK_WINDOW_NO_SCROLLBAR)) {
        sbc_begin(c, &bn_ctx, nk_rect(0, 0, W, H), &f, S, bn_now, 1);
        if (draw != NULL)
            draw(c);
        sbc_end(c);
    }
    nk_end(&bn_ctx);
    converted = 0;
    gather();
}

static int rush;

void bn_rush(int on)
{
    rush = on;
    if (!on)
        bn_frames(0);
}

void bn_frames(int n)
{
    int i;
    if (rush)
        return;
    if (n > 0) {
        while (n-- > 0)
            one();
        return;
    }
    for (i = 0; i < 2000 && in.n > 0; i++)
        one();
    for (i = 0; i < 3; i++)
        one();
}

void bn_wait(double s)
{
    double until = bn_now + s;
    while (bn_now < until)
        one();
}

/* ---- a person ---- */

static void ev(gin_kind kind, int code, int down)
{
    gin_event e;
    e.kind = kind;
    e.code = code;
    e.down = down;
    e.x = (int)mx;
    e.y = (int)my;
    gin_put(&in, &e);
}

void bn_move(float x, float y)
{
    mx = x;
    my = y;
    ev(GIN_MOVE, 0, 0);
}

void bn_press(int button, int down) { ev(GIN_BUTTON, button, down); }

void bn_click(float x, float y)
{
    bn_move(x, y);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
}

void bn_hold(int k, int down)
{
    ev(GIN_MOD, k, down);
    bn_frames(0);
}

void bn_drag(float x0, float y0, float x1, float y1)
{
    int i;
    bn_move(x0, y0);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_frames(1);
    for (i = 1; i <= 8; i++) {
        bn_move(x0 + (x1 - x0) * (float)i / 8.0f, y0 + (y1 - y0) * (float)i / 8.0f);
        bn_frames(1);
    }
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
}

void bn_wheel(float by)
{
    wheel += by;
    bn_frames(1);
}

void bn_type(const char *z)
{
    while (*z) {
        nk_rune r = 0;
        z += nk_utf_decode(z, &r, (int)strlen(z));
        ev(GIN_TEXT, (int)r, 0);
    }
    bn_frames(0);
}

void bn_key(int k)
{
    ev(GIN_KEY, k, 1);
    ev(GIN_KEY, k, 0);
    bn_frames(0);
}

void bn_chord(int code, int mods)
{
    ev(GIN_CHORD, code, mods);
    bn_frames(0);
}

/* ---- what is on the screen ---- */

/* Something drawn over all of a text hides it. */
static void cover(struct nk_rect r)
{
    int i;
    if (nfill < (int)(sizeof fill / sizeof fill[0])) {
        fill[nfill].r = r;
        fill[nfill++].at = ntext;
    }
    for (i = 0; i < ntext; i++) {
        bn_text *t = &texts[i];
        if (r.x <= t->r.x + 1.0f && r.y <= t->r.y + 1.0f && r.x + r.w >= t->r.x + t->r.w - 1.0f && r.y + r.h >= t->r.y + t->r.h - 1.0f)
            hidden[i] = 1;
    }
    for (i = 0; i < nbox; i++) {
        const struct nk_rect *b = &box[i].r;
        if (r.x <= b->x + 1.0f && r.y <= b->y + 1.0f && r.x + r.w >= b->x + b->w - 1.0f && r.y + r.h >= b->y + b->h - 1.0f)
            box[i].hidden = 1;
    }
}

static void add_text(struct nk_rect r, struct nk_rect clip, const char *z, size_t n, struct nk_color col)
{
    bn_text *t;
    if (ntext == (int)(sizeof texts / sizeof texts[0]) || n == 0)
        return;
    hidden[ntext] = 0;
    on_canvas[ntext] = 0;
    t = &texts[ntext++];
    t->r = r;
    t->clip = clip;
    t->col = col;
    if (n >= sizeof t->text)
        n = sizeof t->text - 1u;
    memcpy(t->text, z, n);
    t->text[n] = '\0';
}

static void canvas_text(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    int n = ntext;
    add_text(nk_rect(x, y, w, h), *(const struct nk_rect *)ud, z, strlen(z), col);
    if (ntext > n)
        on_canvas[n] = 1;
}

static void gather(void)
{
    const struct nk_command *c;
    struct nk_rect clip = nk_rect(0, 0, W, H);
    ntext = nfill = nbox = 0;
    nk_foreach(c, &bn_ctx)
    {
        if (c->type == NK_COMMAND_SCISSOR) {
            const struct nk_command_scissor *s = (const struct nk_command_scissor *)c;
            clip = nk_rect(s->x, s->y, s->w, s->h);
        } else if (c->type == NK_COMMAND_RECT_FILLED) {
            const struct nk_command_rect_filled *q = (const struct nk_command_rect_filled *)c;
            if (q->color.a >= 250) { /* as GW_CARD */
                struct nk_rect r = nk_rect(q->x, q->y, q->w, q->h);
                float x1 = r.x + r.w < clip.x + clip.w ? r.x + r.w : clip.x + clip.w, y1 = r.y + r.h < clip.y + clip.h ? r.y + r.h : clip.y + clip.h;
                r.x = r.x > clip.x ? r.x : clip.x;
                r.y = r.y > clip.y ? r.y : clip.y;
                r.w = x1 - r.x;
                r.h = y1 - r.y;
                cover(r);
            }
        } else if (c->type == NK_COMMAND_RECT) {
            const struct nk_command_rect *q = (const struct nk_command_rect *)c;
            if (nbox < (int)(sizeof box / sizeof box[0]) && gw_in_rect(clip, (float)q->x + (float)q->w / 2.0f, (float)q->y + (float)q->h / 2.0f)) {
                box[nbox].r = nk_rect(q->x, q->y, q->w, q->h);
                box[nbox].card = q->rounding >= 6;
                box[nbox++].hidden = 0;
            }
        } else if (c->type == NK_COMMAND_TEXT) {
            const struct nk_command_text *t = (const struct nk_command_text *)c;
            struct nk_rect r = nk_rect(t->x, t->y, t->font->width(t->font->userdata, t->height, t->string, t->length), t->height);
            add_text(r, clip, t->string, (size_t)t->length, t->foreground);
        } else if (c->type == NK_COMMAND_CUSTOM) {
            const sbc *map = sbc_of((const struct nk_command_custom *)c);
            if (map != NULL)
                sbc_each_text(map, canvas_text, &clip);
        }
    }
}

static int visible(const bn_text *t)
{
    float x = t->r.x + t->r.w / 2.0f, y = t->r.y + t->r.h / 2.0f;
    return !hidden[t - texts] && gw_in_rect(t->clip, x, y);
}

/* Is all of r painted over between the texts from and to? */
static int painted(struct nk_rect r, int from, int to)
{
    int i;
    for (i = 0; i < nfill; i++)
        if (fill[i].at > from && fill[i].at <= to && fill[i].r.x <= r.x + 1.0f && fill[i].r.y <= r.y + 1.0f &&
            fill[i].r.x + fill[i].r.w >= r.x + r.w - 1.0f && fill[i].r.y + fill[i].r.h >= r.y + r.h - 1.0f)
            return 1;
    return 0;
}

int bn_crossed(void)
{
    int i, k, n = 0;
    for (i = 0; i < ntext; i++)
        for (k = 0; k < i && visible(&texts[i]); k++) {
            struct nk_rect a = texts[i].r, b = texts[k].r;
            if (on_canvas[k] != on_canvas[i] || !visible(&texts[k]) || a.x + 1.0f >= b.x + b.w || b.x + 1.0f >= a.x + a.w || a.y + 3.0f >= b.y + b.h ||
                b.y + 3.0f >= a.y + a.h)
                continue;
            {
                struct nk_rect o;
                o.x = a.x > b.x ? a.x : b.x;
                o.y = a.y > b.y ? a.y : b.y;
                o.w = (a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w) - o.x;
                o.h = (a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h) - o.y;
                if (painted(o, k, i))
                    continue;
            }
            fprintf(stderr, "written over each other: \"%s\" and \"%s\" at %.0f,%.0f and %.0f,%.0f\n", texts[i].text, texts[k].text,
                    (double)a.x, (double)a.y, (double)b.x, (double)b.y);
            n++;
        }
    return n;
}

int bn_find(const char *z, int exact, int nth, bn_text *out)
{
    int i;
    for (i = 0; i < ntext; i++)
        if (visible(&texts[i]) && (exact ? strcmp(texts[i].text, z) == 0 : strstr(texts[i].text, z) != NULL) && nth-- == 0) {
            if (out != NULL)
                *out = texts[i];
            return 1;
        }
    return 0;
}

/* From text number i on, line under line, is z: broken where it has a blank. */
static int broken(int i, const char *z)
{
    for (; i < ntext && *z != '\0'; i++) {
        size_t n = strlen(texts[i].text);
        if (!visible(&texts[i]) || n == 0 || strncmp(z, texts[i].text, n) != 0)
            return 0;
        z += n;
        while (*z == ' ')
            z++;
    }
    return *z == '\0';
}

int bn_sees(const char *z)
{
    int i;
    if (bn_find(z, 0, 0, NULL))
        return 1;
    for (i = 0; i < ntext; i++)
        if (broken(i, z))
            return 1;
    return 0;
}

static char *filled(void)
{
    static char z[8][1024];
    static int at;
    at = (at + 1) % 8;
    return z[at];
}

const char *bn_fill(const char *text, ...)
{
    char *z = filled();
    va_list ap;
    va_start(ap, text);
    (void)text_vsnprintf(z, 1024, text, ap);
    va_end(ap);
    return z;
}

const char *bn_ask(const char *text)
{
    char *z = filled();
    snprintf(z, 1024, "%s\xe2\x80\xa6", text);
    return z;
}

int bn_like(const char *z, const char *pattern)
{
    for (; *pattern != '*'; z++, pattern++)
        if (*z != *pattern || *z == '\0')
            return *z == *pattern;
    for (;; z++) {
        if (bn_like(z, pattern + 1))
            return 1;
        if (*z == '\0')
            return 0;
    }
}

int bn_sees_like(const char *pattern)
{
    int i;
    for (i = 0; i < ntext; i++)
        if (visible(&texts[i]) && bn_like(texts[i].text, pattern))
            return 1;
    return 0;
}

/* The length of a placeholder of printf's at z, 0 when there is none: "%s", "%2$d", "%.1f". */
static size_t placeholder(const char *z)
{
    size_t n = 1;
    if (z[0] != '%')
        return 0;
    n += strspn(z + n, "0123456789$.l");
    return z[n] != '\0' && strchr("sdiufgxc", z[n]) != NULL ? n + 1u : 0;
}

/* Does what is on the screen go on with this text? same: how many of its characters were found so far. */
static int goes_on(const char *z, const char *text, int same)
{
    for (; *text; z++, text++, same++) {
        size_t n = placeholder(text), i;
        if (n > 0) {
            for (i = 0; i < 300u; i++) {
                if (goes_on(z + i, text + n, same))
                    return 1;
                if (z[i] == '\0')
                    return 0;
            }
            return 0;
        }
        if (same >= 12 && strncmp(z, "\xe2\x80\xa6\n", 4) == 0)
            return 1; /* the rest had no room */
        if (text[0] == '%' && text[1] == '%')
            text++;
        if (*z != *text && !((*text == ' ' || *text == '\n') && *z == '\n'))
            return 0;
    }
    return 1;
}

int bn_says(const char *text)
{
    static char all[1u << 16];
    size_t n = 0, k;
    int i;
    for (i = 0; i < ntext; i++) {
        k = strlen(texts[i].text);
        if (!visible(&texts[i]) || n + k + 2u > sizeof all)
            continue;
        memcpy(all + n, texts[i].text, k);
        n += k;
        all[n++] = '\n';
    }
    all[n] = '\0';
    for (k = 0; k < n; k++)
        if (goes_on(all + k, text, 0))
            return 1;
    return 0;
}

int bn_count(const char *z)
{
    int n = 0;
    while (bn_find(z, 1, n, NULL))
        n++;
    return n;
}

int bn_click_on(const char *z)
{
    bn_text t;
    int n = bn_count(z);
    if (n == 0) {
        fprintf(stderr, "no \"%s\" to click on\n", z);
        bn_check(0, __FILE__, __LINE__, z);
        return 0;
    }
    (void)bn_find(z, 1, n - 1, &t);
    bn_click(t.r.x + t.r.w / 2.0f, t.r.y + t.r.h / 2.0f);
    return 1;
}

void bn_control(void)
{
    bn_text x;
    bn_check(bn_find(T(gui_sweatbox_tab_control), 1, 0, &x) && x.r.y < 40.0f && x.r.x < 134.0f, __FILE__, __LINE__, "the way back to Control");
    bn_click(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
    bn_check(sbw_tab_shown(bn_w) == SBW_CONTROL, __FILE__, __LINE__, "back in Control");
}

int bn_cut_text(void)
{
    int i, n = 0;
    for (i = 0; i < ntext; i++) {
        const bn_text *t = &texts[i];
        if (!visible(t) || t->r.w < 1.0f)
            continue;
        if (t->r.x + t->r.w > t->clip.x + t->clip.w + 1.5f || t->r.x < t->clip.x - 1.5f) {
            fprintf(stderr, "cut off: \"%s\" at %.0f,%.0f, %.0f wide, in %.0f..%.0f\n", t->text, (double)t->r.x,
                    (double)t->r.y, (double)t->r.w, (double)t->clip.x, (double)(t->clip.x + t->clip.w));
            n++;
        }
    }
    return n;
}

int bn_dots(void)
{
    int i, n = 0;
    for (i = 0; i < ntext; i++) {
        size_t len = strlen(texts[i].text);
        if (!visible(&texts[i]) || len < 3 || strcmp(texts[i].text + len - 3u, "\xe2\x80\xa6") != 0)
            continue;
        fprintf(stderr, "ends in dots: \"%s\" at %.0f,%.0f in a window of %.0f x %.0f\n", texts[i].text, (double)texts[i].r.x,
                (double)texts[i].r.y, (double)W, (double)H);
        n++;
    }
    return n;
}

/* Is a text in this part of a row? */
static int text_in(float x0, float x1, float y0, float y1)
{
    int i;
    for (i = 0; i < ntext; i++) {
        float x = texts[i].r.x + texts[i].r.w / 2.0f, y = texts[i].r.y + texts[i].r.h / 2.0f;
        if (visible(&texts[i]) && !on_canvas[i] && x > x0 && x < x1 && y > y0 && y < y1)
            return 1;
    }
    return 0;
}

/* Do they stand in 1 to 6 equal columns between x0 and x1? */
static int in_columns(const struct nk_rect *r, int n, float x0, float x1, float gap)
{
    int k, i;
    for (k = 1; k <= 6; k++) {
        float step = (x1 - x0 + gap) / (float)k;
        for (i = 0; i < n; i++) {
            float a = (r[i].x - x0) / step, b = (r[i].x + r[i].w + gap - x0) / step;
            if (fabsf(a - floorf(a + 0.5f)) * step > 1.5f || fabsf(b - floorf(b + 0.5f)) * step > 1.5f)
                break;
        }
        if (i == n)
            return 1;
    }
    return 0;
}

/* Has the row above or below the same boxes? Then they are the columns of a table. */
static int in_table(const struct nk_rect *row, int n)
{
    int i, j, k;
    for (i = 0; i < nbox; i++) {
        const struct nk_rect b = box[i].r;
        if (box[i].hidden || fabsf(b.x - row[0].x) > 1.0f || fabsf(b.w - row[0].w) > 1.0f || fabsf(b.y - row[0].y) < 10.0f || fabsf(b.y - row[0].y) > 45.0f)
            continue;
        for (j = 1; j < n; j++) {
            for (k = 0; k < nbox && (fabsf(box[k].r.y - b.y) > 1.0f || fabsf(box[k].r.x - row[j].x) > 1.0f || fabsf(box[k].r.w - row[j].w) > 1.0f); k++) {}
            if (k == nbox)
                break;
        }
        if (j == n)
            return 1;
    }
    return 0;
}

struct nk_rect bn_window(void) { return nk_rect(0, 0, W, H); }

int bn_boxes(struct nk_rect part, struct nk_rect *out, int most)
{
    int i, k, n = 0;
    for (i = 0; i < nbox && n < most; i++) {
        const struct nk_rect a = box[i].r;
        if (box[i].hidden || a.h < 18.0f || a.h > 42.0f || !gw_in_rect(part, a.x + a.w / 2.0f, a.y + a.h / 2.0f))
            continue;
        for (k = n++; k > 0 && out[k - 1].x > a.x; k--)
            out[k] = out[k - 1];
        out[k] = a;
    }
    return n;
}

/* Does a text field, as a card its corners are rounder than a button's, end at x1, as high as this row? */
static int field_to(float x1, float y, float h)
{
    int i;
    for (i = 0; i < nbox; i++)
        if (box[i].card && !box[i].hidden && fabsf(box[i].r.x + box[i].r.w - x1) < 1.5f && fabsf(box[i].r.y - y) < 1.5f && fabsf(box[i].r.h - h) < 1.5f)
            return 1;
    return 0;
}

int bn_ragged(struct nk_rect part, float edge)
{
    static unsigned char done[sizeof box / sizeof box[0]];
    int i, k, n, bad = 0;
    float behind = 0.0f, beside = 0.0f; /* where the buttons behind fields begin, and the fields beside labels */
    int words;
    memset(done, 0, sizeof done);
    for (i = 0; i < nbox; i++) {
        const struct nk_rect a = box[i].r;
        struct nk_rect row[16], t;
        const char *what = NULL;
        float left = part.x + edge, right = part.x + part.w - edge, at, gap = 6.0f;
        if (done[i] || box[i].hidden || box[i].card || a.h < 18.0f || a.h > 42.0f || a.x < part.x - 1.0f || a.x + a.w > part.x + part.w + 1.0f || a.y < part.y ||
            a.y + a.h > part.y + part.h)
            continue;
        for (n = 0, k = i; k < nbox && n < 16; k++) {
            const struct nk_rect b = box[k].r;
            if (box[k].hidden || box[k].card || b.h < 18.0f || b.h > 42.0f || b.x < part.x - 1.0f || b.x + b.w > part.x + part.w + 1.0f || b.y + b.h / 2.0f < a.y ||
                b.y + b.h / 2.0f > a.y + a.h)
                continue;
            done[k] = 1;
            row[n++] = b;
        }
        for (k = 1; k < n; k++) /* from left to right */
            for (t = row[k]; k > 0 && row[k - 1].x > t.x; k--) {
                row[k] = row[k - 1];
                row[k - 1] = t;
            }
        for (k = 0; k < i; k++) { /* on a card that hangs over the part: as far from one side of it as from the other */
            const struct nk_rect c = box[k].r;
            if (box[k].card && !box[k].hidden && c.x <= row[0].x && c.y <= a.y && c.x + c.w >= row[n - 1].x + row[n - 1].w && c.y + c.h >= a.y + a.h &&
                c.w < part.w && row[0].x - c.x < 17.0f) {
                left = row[0].x;
                right = c.x + c.w - (left - c.x);
            }
        }
        for (k = 1; k < n; k++)
            if (fabsf(row[k].h - row[0].h) > 1.0f || fabsf(row[k].y - row[0].y) > 1.0f)
                what = "not as high as each other";
        words = fabsf(row[n - 1].x + row[n - 1].w - right) > 1.0f && text_in(row[n - 1].x + row[n - 1].w, right, a.y, a.y + a.h);
        if (fabsf(row[n - 1].x + row[n - 1].w - right) > 1.0f && !words)
            what = "a hole at the right";
        if (words && beside > 0.0f && row[0].x > left + 1.5f) /* words stand where the rows above it have their button */
            right = beside - gap;
        if (n > 1 && row[n - 1].w <= row[n - 1].h + 2.0f && row[0].w > row[0].h + 2.0f) { /* a small square belongs to the field before it */
            right = row[n - 1].x - gap;
            n--;
        }
        for (k = 0, at = left; k < n; at = row[k].x + row[k].w + gap, k++)
            if (row[k].x < at - 1.5f || (row[k].x > at + 1.5f && !text_in(at - gap, row[k].x, a.y, a.y + a.h) && !field_to(row[k].x - gap, a.y, a.h)))
                what = row[k].x < at ? "too close" : "a hole";
        if (what == NULL && n > 0 && row[0].x > left + 1.5f) { /* behind a label */
            if (row[0].w > row[0].h + 2.0f) {
                beside = beside > 0.0f ? beside : row[0].x;
                what = fabsf(row[0].x - beside) > 1.0f && fabsf(row[0].x - behind) > 1.0f && fabsf(row[n - 1].x - beside) > 1.0f &&
                               !(words && fabsf(row[n - 1].x + row[n - 1].w - right) < 1.5f) ? "not under the others" : NULL;
                if (what == NULL && n > 1 && !in_columns(row, n, row[0].x, right, gap)) { /* they share what is left, or what is left before the button */
                    behind = behind > 0.0f ? behind : row[n - 1].x;
                    if (fabsf(row[n - 1].x - behind) > 1.0f || !in_columns(row, n - 1, row[0].x, row[n - 1].x - gap, gap))
                        what = "not in equal columns";
                }
            }
        } else if (what == NULL && n == 2 && row[1].w < 0.25f * (right - left)) {
            behind = behind > 0.0f ? behind : row[1].x;
            what = fabsf(row[1].x - behind) > 1.0f ? "not under the others" : NULL;
        } else if (what == NULL && !in_columns(row, n, left, right, gap))
            what = "not in equal columns";
        if (what == NULL || (n > 1 && in_table(row, n)))
            continue;
        bad++;
        fprintf(stderr, "a row of buttons, %s, at y %.0f between %.0f and %.0f:", what, (double)a.y, (double)left, (double)(part.x + part.w - edge));
        for (k = 0; k < n; k++)
            fprintf(stderr, " %.0f+%.0f", (double)row[k].x, (double)row[k].w);
        fprintf(stderr, "\n");
    }
    return bad;
}

/* ---- pictures: Nuklear's triangles, drawn here ---- */

struct vtx {
    float pos[2], uv[2];
    nk_byte col[4];
};

static void convert(void)
{
    static const struct nk_draw_vertex_layout_element layout[] = {
        {NK_VERTEX_POSITION, NK_FORMAT_FLOAT, offsetof(struct vtx, pos)},
        {NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, offsetof(struct vtx, uv)},
        {NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, offsetof(struct vtx, col)},
        {NK_VERTEX_LAYOUT_END}};
    struct nk_convert_config cfg;
    if (converted)
        return;
    memset(&cfg, 0, sizeof cfg);
    cfg.vertex_layout = layout;
    cfg.vertex_size = sizeof(struct vtx);
    cfg.vertex_alignment = 4;
    cfg.tex_null = null_tex;
    cfg.circle_segment_count = 48;
    cfg.curve_segment_count = 22;
    cfg.arc_segment_count = 22;
    cfg.global_alpha = 1.0f;
    cfg.shape_AA = NK_ANTI_ALIASING_ON;
    cfg.line_AA = NK_ANTI_ALIASING_ON;
    nk_buffer_clear(&cmds);
    nk_buffer_clear(&verts);
    nk_buffer_clear(&idx);
    CHECK(nk_convert(&bn_ctx, &cmds, &verts, &idx, &cfg) == NK_CONVERT_SUCCESS);
    converted = 1;
}

size_t bn_vertices(void)
{
    convert();
    return (size_t)verts.needed / sizeof(struct vtx);
}

uint64_t bn_hash(void)
{
    const unsigned char *p;
    uint64_t h = 1469598103934665603ull;
    size_t i, n;
    convert();
    p = nk_buffer_memory_const(&verts);
    n = (size_t)verts.needed;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static void texel(float u, float v, float out[4])
{
    float x = u * (float)texw - 0.5f, y = v * (float)texh - 0.5f, fx = floorf(x), fy = floorf(y), ax = x - fx, ay = y - fy;
    int i, j, k;
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    for (j = 0; j < 2; j++)
        for (i = 0; i < 2; i++) {
            int tx = (int)fx + i, ty = (int)fy + j;
            float w = (i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay);
            tx = tx < 0 ? 0 : tx >= texw ? texw - 1 : tx;
            ty = ty < 0 ? 0 : ty >= texh ? texh - 1 : ty;
            for (k = 0; k < 4; k++)
                out[k] += w * (float)tex[4 * (ty * texw + tx) + k];
        }
}

static double edge(const double *a, const double *b, double x, double y)
{
    return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
}

/* Is a pixel right on this edge the triangle's (as graphics hardware decides)? */
static int owns(const double *a, const double *b) { return a[1] == b[1] ? b[0] > a[0] : b[1] < a[1]; }

static void triangle(uint8_t *px, int pw, int ph, const struct vtx *t[3], const int clip[4])
{
    double p[3][2], ar, x, y;
    int k, x0, x1, y0, y1, ix, iy;
    for (k = 0; k < 3; k++) {
        p[k][0] = (double)(t[k]->pos[0] * S);
        p[k][1] = (double)(t[k]->pos[1] * S);
    }
    ar = edge(p[0], p[1], p[2][0], p[2][1]);
    if (ar == 0.0)
        return;
    if (ar < 0.0) {
        const struct vtx *q = t[1];
        double q0 = p[1][0], q1 = p[1][1];
        t[1] = t[2];
        t[2] = q;
        p[1][0] = p[2][0], p[1][1] = p[2][1], p[2][0] = q0, p[2][1] = q1;
        ar = -ar;
    }
    x0 = (int)floor(fmax(fmin(fmin(p[0][0], p[1][0]), p[2][0]), clip[0]));
    x1 = (int)ceil(fmin(fmax(fmax(p[0][0], p[1][0]), p[2][0]), clip[2]));
    y0 = (int)floor(fmax(fmin(fmin(p[0][1], p[1][1]), p[2][1]), clip[1]));
    y1 = (int)ceil(fmin(fmax(fmax(p[0][1], p[1][1]), p[2][1]), clip[3]));
    x1 = x1 > pw ? pw : x1;
    y1 = y1 > ph ? ph : y1;
    for (iy = y0 < 0 ? 0 : y0; iy < y1; iy++)
        for (ix = x0 < 0 ? 0 : x0; ix < x1; ix++) {
            double w[3];
            float tx[4], c[4], a;
            uint8_t *o = px + 4 * (iy * pw + ix);
            x = ix + 0.5;
            y = iy + 0.5;
            w[0] = edge(p[1], p[2], x, y);
            w[1] = edge(p[2], p[0], x, y);
            w[2] = edge(p[0], p[1], x, y);
            if (w[0] < 0 || w[1] < 0 || w[2] < 0 || (w[0] == 0 && !owns(p[1], p[2])) || (w[1] == 0 && !owns(p[2], p[0])) ||
                (w[2] == 0 && !owns(p[0], p[1])))
                continue;
            texel((float)((w[0] * (double)t[0]->uv[0] + w[1] * (double)t[1]->uv[0] + w[2] * (double)t[2]->uv[0]) / ar),
                  (float)((w[0] * (double)t[0]->uv[1] + w[1] * (double)t[1]->uv[1] + w[2] * (double)t[2]->uv[1]) / ar), tx);
            for (k = 0; k < 4; k++)
                c[k] = (float)((w[0] * t[0]->col[k] + w[1] * t[1]->col[k] + w[2] * t[2]->col[k]) / ar) * tx[k] / 255.0f;
            a = c[3] / 255.0f;
            for (k = 0; k < 3; k++)
                o[k] = (uint8_t)(c[k] * a + (float)o[k] * (1.0f - a) + 0.5f);
        }
}

/* The last frame as pw x ph pixels, for free(); or NULL. */
static uint8_t *picture(int pw, int ph)
{
    uint8_t *px = malloc((size_t)pw * (size_t)ph * 4u);
    const struct nk_draw_command *cmd;
    const struct vtx *v;
    const nk_draw_index *off;
    int i;
    if (px == NULL)
        return NULL;
    for (i = 0; i < pw * ph; i++) {
        px[4 * i] = 13;
        px[4 * i + 1] = 17;
        px[4 * i + 2] = 23;
        px[4 * i + 3] = 255;
    }
    convert();
    v = nk_buffer_memory_const(&verts);
    off = nk_buffer_memory_const(&idx);
    nk_draw_foreach(cmd, &bn_ctx, &cmds)
    {
        int clip[4];
        unsigned k;
        clip[0] = (int)(fmaxf(cmd->clip_rect.x, 0.0f) * S);
        clip[1] = (int)(fmaxf(cmd->clip_rect.y, 0.0f) * S);
        clip[2] = (int)(fminf(cmd->clip_rect.x + cmd->clip_rect.w, W) * S);
        clip[3] = (int)(fminf(cmd->clip_rect.y + cmd->clip_rect.h, H) * S);
        for (k = 0; k + 2 < cmd->elem_count; k += 3) {
            const struct vtx *t[3];
            t[0] = &v[off[k]];
            t[1] = &v[off[k + 1]];
            t[2] = &v[off[k + 2]];
            triangle(px, pw, ph, t, clip);
        }
        off += cmd->elem_count;
    }
    return px;
}

double bn_ink(float x, float y0, float y1)
{
    int pw = (int)(W * S), ph = (int)(H * S), y, col = (int)(x * S);
    uint8_t *px = picture(pw, ph);
    double sum = 0.0;
    CHECK(px != NULL && col >= 0 && col < pw);
    for (y = (int)(y0 * S); px != NULL && y < (int)(y1 * S) && y < ph; y++)
        sum += (double)(px[4 * (y * pw + col) + 1] - 17) / (255.0 - 17.0);
    free(px);
    return sum / (double)S;
}

int bn_shot(const char *path)
{
    int pw = (int)(W * S), ph = (int)(H * S), rc;
    uint8_t *px = picture(pw, ph);
    buf b;
    FILE *f;
    if (px == NULL)
        return -1;
    buf_init(&b, 256u * 1024u * 1024u);
    rc = gpng_encode(&b, px, (uint32_t)pw, (uint32_t)ph, 0);
    free(px);
    f = rc == 0 ? fopen(path, "wb") : NULL;
    rc = f != NULL && fwrite(b.p, 1, b.len, f) == b.len ? 0 : -1;
    if (f != NULL)
        fclose(f);
    buf_free(&b);
    CHECK(rc == 0);
    return rc;
}

void bn_xplane(int there)
{
    static const char *const DIR[] = {"X-Plane 12", "X-Plane 12/Global Scenery", "X-Plane 12/Global Scenery/Global Airports", "X-Plane 12/Global Scenery/Global Airports/Earth nav data"};
    char z[900], top[700];
    size_t i;
    buf b;
    FILE *f;
    if (strstr(getenv("HOME"), "/sbxui-home-") == NULL) { /* main's; never a person's own */
        CHECK(0);
        return;
    }
    snprintf(top, sizeof top, "%s/X-Plane 12", getenv("HOME"));
    if (!there) {
        (void)plat_remove_tree(top);
        return;
    }
    for (i = 0; i < 4; i++) {
        snprintf(z, sizeof z, "%s/%s", getenv("HOME"), DIR[i]);
        (void)plat_mkdir(z);
    }
    snprintf(z, sizeof z, "%s/%s/apt.dat", getenv("HOME"), DIR[3]);
    buf_init(&b, 1u << 20);
    CHECK(gft_read("tests/fixtures/sweatbox/made-up.apt.dat", 1u << 20, &b) == 0);
    f = fopen(z, "wb");
    CHECK(f != NULL && fwrite(b.p, 1, b.len, f) == b.len);
    if (f != NULL)
        fclose(f);
    buf_free(&b);
}
