/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's window on GLFW with OpenGL 1.1 fixed-function drawing
 * (any OpenGL 2.1 context: macOS's legacy profile, Mesa's llvmpipe, the
 * Windows GDI driver). The only file of the client with platform or GL
 * code; see backend.h.
 */
#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION /* OpenGL is deprecated on macOS: this file alone uses it */
#endif

#include "gui/backend.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <GLFW/glfw3.h>

#include "audio/ptt.h"
#include "core/log.h"
#include "core/text.h"
#include "gui/fonts.h"
#include "gui/model.h"
#include "gui/png.h"
#include "gui/widgets.h"
#include "text/gui.h"

/* The fonts (gb_font), in logical units: interface, bold, title, small and
 * the map's monospaced data blocks. */
static const struct {
    int file; /* GF_* */
    float px;
} FONTS[GB_FONTS] = {{GF_REGULAR, 14.0f}, {GF_SEMIBOLD, 14.0f}, {GF_SEMIBOLD, 20.0f}, {GF_REGULAR, 12.0f},
                     {GF_MONO, 12.0f}};

/* What the fonts are baked with: the letters of European languages, which
 * networks and people have in their names (Latin, Greek, Cyrillic), then the
 * punctuation, arrows and marks the screens use (dashes, bullet, ellipsis,
 * arrows, minus, triangles, dot, check). Anything else shows as "?". */
static const nk_rune GLYPHS[] = {0x0020, 0x017F, 0x0218, 0x021B, 0x0386, 0x03CE, 0x0400, 0x045F,
                                 0x0490, 0x0491, 0x1E80, 0x1E85, 0x2010, 0x2027, 0x2190, 0x2193, 0x2212, 0x2212, 0x2264, 0x2265, 0x25B2, 0x25B2,
                                 0x25BC, 0x25BC, 0x25CF, 0x25CF, 0x2713, 0x2713, 0};

struct vtx {
    float pos[2];
    float uv[2];
    nk_byte col[4];
};

struct vtx_align { /* for the vertex's alignment, as NK_ALIGNOF finds it */
    char c;
    struct vtx v;
};

#define DROPS 16

struct gb {
    GLFWwindow *win;
    struct nk_context ctx;
    struct nk_font_atlas atlas;
    int have_atlas, have_ctx;
    struct nk_font *font[GB_FONTS];
    struct nk_draw_null_texture null_tex;
    GLuint tex;
    struct nk_buffer cmds, verts, idx;
    float force_scale;
    float scale;      /* framebuffer pixels per logical unit */
    float font_scale; /* the scale the font was baked for */
    int soft;         /* drawn by the processor */
    double pretend_s; /* a test: each frame takes this long */
    double soft_s;
    unsigned events;
    gin in;
    char *clip; /* the last copied text */
    int (*raw)(void *ud, int kind, unsigned code, int down); /* gb_on_key */
    void (*raw_away)(void *ud);
    void *raw_ud;
    char *drop[DROPS]; /* files dropped on the window, oldest first */
    int ndrop;
    const char *press; /* gb_press: for the next frame */
};

static float window_scale(gb *b)
{
    int ww = 0, wh = 0, fw = 0, fh = 0;
    float xs = 1.0f, ys = 1.0f, fb, s;
    if (b->force_scale > 0.0f)
        return b->force_scale;
    glfwGetWindowSize(b->win, &ww, &wh);
    glfwGetFramebufferSize(b->win, &fw, &fh);
    glfwGetWindowContentScale(b->win, &xs, &ys);
    fb = ww > 0 ? (float)fw / (float)ww : 1.0f;
    s = xs > fb ? xs : fb;
    return s < 1.0f ? 1.0f : s > 4.0f ? 4.0f : s;
}

/* The fonts' texture with `detail` pixels per logical unit: NULL, or its image. */
static const void *bake_at(gb *b, float detail, int *w, int *h)
{
    const void *img;
    int k;
    if (b->have_atlas)
        nk_font_atlas_clear(&b->atlas);
    nk_font_atlas_init_default(&b->atlas);
    b->have_atlas = 1;
    nk_font_atlas_begin(&b->atlas);
    for (k = 0; k < GB_FONTS; k++) {
        struct nk_font_config cfg = nk_font_config(FONTS[k].px * detail);
        size_t n = 0;
        const unsigned char *ttf = gf_ttf(FONTS[k].file, &n);
        cfg.range = GLYPHS;
        cfg.oversample_h = 2;
        cfg.oversample_v = 1;
        /* the atlas reads the file in place and never writes to it */
        b->font[k] = ttf != NULL && n > 0
                         ? nk_font_atlas_add_from_memory(&b->atlas, (void *)(uintptr_t)ttf, (nk_size)n,
                                                         FONTS[k].px * detail, &cfg)
                         : NULL;
        if (b->font[k] == NULL)
            b->font[k] = nk_font_atlas_add_default(&b->atlas, FONTS[k].px * detail, NULL);
    }
    img = nk_font_atlas_bake(&b->atlas, w, h, NK_FONT_ATLAS_RGBA32);
    for (k = 0; k < GB_FONTS; k++)
        if (b->font[k] == NULL)
            return NULL;
    return img;
}

static int bake_font(gb *b)
{
    const void *img;
    int w = 0, h = 0, k;
    GLint most = 0;
    float scale = window_scale(b), detail = scale;
    img = bake_at(b, detail, &w, &h);
    /* Windows without a graphics driver draws textures up to 1024 pixels only:
       softer text is better than none */
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &most);
    while (img != NULL && most >= 256 && (w > most || h > most) && detail > 0.5f) {
        detail *= 0.8f;
        img = bake_at(b, detail, &w, &h);
    }
    if (img == NULL)
        return -1;
    if (b->tex == 0)
        glGenTextures(1, &b->tex);
    glBindTexture(GL_TEXTURE_2D, b->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    nk_font_atlas_end(&b->atlas, nk_handle_id((int)b->tex), &b->null_tex);
    /* Baked for the pixels, measured in logical units: glyphs are drawn at
     * their size in units from a texture with `scale` times the detail. */
    for (k = 0; k < GB_FONTS; k++)
        b->font[k]->handle.height = FONTS[k].px;
    b->font_scale = scale;
    b->scale = scale;
    if (b->have_ctx)
        nk_style_set_font(&b->ctx, &b->font[GB_FONT_UI]->handle);
    return 0;
}

/* ---- input ---------------------------------------------------------------------------- */

static void to_logical(gb *b, double x, double y, float *lx, float *ly)
{
    int ww = 0, wh = 0, fw = 0, fh = 0;
    double r = 1.0;
    glfwGetWindowSize(b->win, &ww, &wh);
    glfwGetFramebufferSize(b->win, &fw, &fh);
    if (ww > 0)
        r = (double)fw / (double)ww;
    *lx = (float)(x * r / (double)b->scale);
    *ly = (float)(y * r / (double)b->scale);
}

/* An event for this frame, or for a later one (input.h). */
static void put(gb *b, gin_kind kind, int code, int down, float x, float y)
{
    gin_event e;
    e.kind = kind;
    e.code = code;
    e.down = down;
    e.x = (int)x;
    e.y = (int)y;
    b->events++;
    gin_put(&b->in, &e);
    gw_input(&b->ctx, &b->in);
}

static void on_char(GLFWwindow *w, unsigned int cp) { put(glfwGetWindowUserPointer(w), GIN_TEXT, (int)cp, 0, 0, 0); }

static void key(gb *b, enum nk_keys k, int action)
{
    gin_kind kind = k == NK_KEY_SHIFT || k == NK_KEY_CTRL ? GIN_MOD : action == GLFW_REPEAT ? GIN_REPEAT : GIN_KEY;
    put(b, kind, (int)k, action != GLFW_RELEASE, 0, 0);
}

/* For push-to-talk (gb_on_key): 1 when it took the press. */
static int raw_key(gb *b, int kind, int code, int action)
{
    if (b->raw == NULL || action == GLFW_REPEAT || code < 0)
        return 0;
    return b->raw(b->raw_ud, kind, (unsigned)code, action == GLFW_PRESS);
}

static int key_char(int k, int scancode)
{
    const char *name[26];
    int i;
    for (i = 0; i < 26; i++)
        name[i] = glfwGetKeyName(GLFW_KEY_A + i, 0);
    return gin_key_char(k, glfwGetKeyName(k, scancode), gin_latin(name));
}

/* A shortcut (input.h), or 0. c is key_char's. */
static int chord_of(int k, int c, int cmd)
{
    if (k == GLFW_KEY_ESCAPE)
        return GK_ESC;
    if (k == GLFW_KEY_PAUSE)
        return GK_PAUSE;
    if (k == GLFW_KEY_INSERT)
        return GK_INSERT;
    if (k >= GLFW_KEY_F1 && k <= GLFW_KEY_F12)
        return GK_F1 + (k - GLFW_KEY_F1);
    if (!cmd)
        return 0;
    if (k >= GLFW_KEY_0 && k <= GLFW_KEY_9)
        return '0' + (k - GLFW_KEY_0);
    if (k >= GLFW_KEY_KP_0 && k <= GLFW_KEY_KP_9)
        return '0' + (k - GLFW_KEY_KP_0);
    if (k == GLFW_KEY_SPACE)
        return ' ';
    return c;
}

static void on_key(GLFWwindow *w, int k, int scancode, int action, int mods)
{
    gb *b = glfwGetWindowUserPointer(w);
#if defined(__APPLE__)
    int cmd = (mods & GLFW_MOD_SUPER) != 0;
#else
    int cmd = (mods & GLFW_MOD_CONTROL) != 0;
#endif
    int letter;
    letter = cmd ? key_char(k, scancode) : 0;
    b->events++;
    if (raw_key(b, PTT_KEY, k, action))
        return;
    if (action != GLFW_RELEASE) {
        int c = chord_of(k, letter, cmd);
        /* copy, paste, cut, select all and undo are the widgets' */
        if (c != 0 && c != 'C' && c != 'V' && c != 'X' && c != 'A' && c != 'Z')
            put(b, GIN_CHORD, c, (cmd ? GK_MOD_CMD : 0) | (mods & GLFW_MOD_SHIFT ? GK_MOD_SHIFT : 0) |
                                     (mods & GLFW_MOD_ALT ? GK_MOD_ALT : 0), 0, 0);
    }
    switch (k) {
    case GLFW_KEY_DELETE: key(b, NK_KEY_DEL, action); break;
    case GLFW_KEY_ENTER:
    case GLFW_KEY_KP_ENTER: key(b, NK_KEY_ENTER, action); break;
    case GLFW_KEY_TAB: key(b, NK_KEY_TAB, action); break;
    case GLFW_KEY_BACKSPACE: key(b, NK_KEY_BACKSPACE, action); break;
    case GLFW_KEY_UP: key(b, NK_KEY_UP, action); break;
    case GLFW_KEY_DOWN: key(b, NK_KEY_DOWN, action); break;
    case GLFW_KEY_HOME:
        key(b, NK_KEY_TEXT_LINE_START, action);
        key(b, NK_KEY_SCROLL_START, action);
        break;
    case GLFW_KEY_END:
        key(b, NK_KEY_TEXT_LINE_END, action);
        key(b, NK_KEY_SCROLL_END, action);
        break;
    case GLFW_KEY_PAGE_UP: key(b, NK_KEY_SCROLL_UP, action); break;
    case GLFW_KEY_PAGE_DOWN: key(b, NK_KEY_SCROLL_DOWN, action); break;
    case GLFW_KEY_LEFT_SHIFT:
    case GLFW_KEY_RIGHT_SHIFT: key(b, NK_KEY_SHIFT, action); break;
    case GLFW_KEY_LEFT_CONTROL:
    case GLFW_KEY_RIGHT_CONTROL:
    case GLFW_KEY_LEFT_SUPER:
    case GLFW_KEY_RIGHT_SUPER: key(b, NK_KEY_CTRL, action); break;
    case GLFW_KEY_LEFT: key(b, cmd ? NK_KEY_TEXT_WORD_LEFT : NK_KEY_LEFT, action); break;
    case GLFW_KEY_RIGHT: key(b, cmd ? NK_KEY_TEXT_WORD_RIGHT : NK_KEY_RIGHT, action); break;
    default: break;
    }
    switch (letter) {
    case 'C': key(b, NK_KEY_COPY, action); break;
    case 'V': key(b, NK_KEY_PASTE, action); break;
    case 'X': key(b, NK_KEY_CUT, action); break;
    case 'Z': key(b, (mods & GLFW_MOD_SHIFT) ? NK_KEY_TEXT_REDO : NK_KEY_TEXT_UNDO, action); break;
    case 'A': key(b, NK_KEY_TEXT_SELECT_ALL, action); break;
    default: break;
    }
}

static void on_button(GLFWwindow *w, int button, int action, int mods)
{
    gb *b = glfwGetWindowUserPointer(w);
    double x = 0, y = 0;
    float lx, ly;
    enum nk_buttons nb;
    (void)mods;
    b->events++;
    if (raw_key(b, PTT_MOUSE, button + 1, action)) /* GLFW's first is 0 */
        return;
    if (button == GLFW_MOUSE_BUTTON_LEFT)
        nb = NK_BUTTON_LEFT;
    else if (button == GLFW_MOUSE_BUTTON_RIGHT)
        nb = NK_BUTTON_RIGHT;
    else if (button == GLFW_MOUSE_BUTTON_MIDDLE)
        nb = NK_BUTTON_MIDDLE;
    else
        return;
    glfwGetCursorPos(w, &x, &y);
    to_logical(b, x, y, &lx, &ly);
    put(b, GIN_BUTTON, (int)nb, action == GLFW_PRESS, lx, ly);
}

static void on_cursor(GLFWwindow *w, double x, double y)
{
    gb *b = glfwGetWindowUserPointer(w);
    float lx, ly;
    to_logical(b, x, y, &lx, &ly);
    put(b, GIN_MOVE, 0, 0, lx, ly);
}

static void on_scroll(GLFWwindow *w, double x, double y)
{
    gb *b = glfwGetWindowUserPointer(w);
    b->events++;
    nk_input_scroll(&b->ctx, nk_vec2((float)x, (float)y));
}

static void on_window(GLFWwindow *w, int a, int c)
{
    gb *b = glfwGetWindowUserPointer(w);
    (void)a;
    (void)c;
    b->events++;
}

static void on_refresh(GLFWwindow *w)
{
    gb *b = glfwGetWindowUserPointer(w);
    b->events++;
}

static void on_focus(GLFWwindow *w, int focused)
{
    gb *b = glfwGetWindowUserPointer(w);
    b->events++;
    if (!focused && b->raw_away != NULL)
        b->raw_away(b->raw_ud);
}

static void on_scale(GLFWwindow *w, float xs, float ys)
{
    gb *b = glfwGetWindowUserPointer(w);
    (void)xs;
    (void)ys;
    b->events++;
}

static void on_drop(GLFWwindow *w, int n, const char **paths)
{
    gb *b = glfwGetWindowUserPointer(w);
    int i;
    for (i = 0; i < n && b->ndrop < DROPS; i++) {
        size_t len = strlen(paths[i]);
        char *z = malloc(len + 1u);
        if (z == NULL)
            break;
        memcpy(z, paths[i], len + 1u);
        b->drop[b->ndrop++] = z;
    }
    b->events++;
}

static void clip_paste(nk_handle usr, struct nk_text_edit *edit)
{
    gb *b = usr.ptr;
    const char *t = glfwGetClipboardString(b->win);
    if (t != NULL)
        nk_textedit_paste(edit, t, (int)strlen(t));
}

static void clip_copy(nk_handle usr, const char *text, int len)
{
    gb *b = usr.ptr;
    char *z;
    if (len <= 0)
        return;
    z = malloc((size_t)len + 1u);
    if (z == NULL)
        return;
    memcpy(z, text, (size_t)len);
    z[len] = '\0';
    glfwSetClipboardString(b->win, z);
    free(b->clip);
    b->clip = z;
}

/* ---- window --------------------------------------------------------------------------- */

static void on_glfw_error(int code, const char *text)
{
    (void)code;
    (void)text; /* reported through gb_open's err */
}

/* Windows puts a new window anywhere, also with its end under the taskbar;
 * and at 150 % a small screen is lower than the window. */
static void fit_window(GLFWwindow *win, int min_w, int min_h)
{
    int n = 0, i, best = -1, x, y, w, h, l, t, r, b, ax = 0, ay = 0, aw = 0, ah = 0;
    GLFWmonitor **m = glfwGetMonitors(&n);
    glfwGetWindowPos(win, &x, &y);
    glfwGetWindowSize(win, &w, &h);
    glfwGetWindowFrameSize(win, &l, &t, &r, &b);
    for (i = 0; i < n; i++) { /* the screen that has the most of it */
        int mx, my, mw, mh, ox, oy, both;
        glfwGetMonitorWorkarea(m[i], &mx, &my, &mw, &mh);
        ox = (x + w < mx + mw ? x + w : mx + mw) - (x > mx ? x : mx);
        oy = (y + h < my + mh ? y + h : my + mh) - (y > my ? y : my);
        both = ox > 0 && oy > 0 ? ox * oy : 0;
        if (both > best) {
            best = both;
            ax = mx;
            ay = my;
            aw = mw;
            ah = mh;
        }
    }
    if (best < 0 || aw <= 0 || ah <= 0)
        return;
    gm_fit(&x, &w, l, r, min_w, ax, aw);
    gm_fit(&y, &h, t, b, min_h, ay, ah);
    glfwSetWindowSize(win, w, h);
    glfwSetWindowPos(win, x, y);
}

gb *gb_open(const char *title, int w, int h, int min_w, int min_h, float scale, char *err, size_t err_cap)
{
    gb *b;
    const char *why = NULL;
    glfwSetErrorCallback(on_glfw_error);
    if (!glfwInit()) {
        (void)glfwGetError(&why);
        goto fail_text;
    }
    b = calloc(1, sizeof *b);
    if (b == NULL) {
        why = T(gui_window_no_memory);
        glfwTerminate();
        goto fail_text;
    }
    b->force_scale = scale;
    /* no version: everything drawn is OpenGL 1.1, which Windows has without
       any graphics driver (a virtual machine, a remote desktop) */
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_TRUE);
    if (glfwGetPlatform() == GLFW_PLATFORM_WIN32)
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); /* until it is in its place */
    /* one program to the desktop, whatever the window's title is: the name of its .desktop file (tools/client-dist.sh) */
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "openfsd-client");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "openfsd-client");
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "openfsd-client");
    b->win = glfwCreateWindow(w, h, title, NULL, NULL);
    if (b->win == NULL) {
        (void)glfwGetError(&why);
        free(b);
        glfwTerminate();
        goto fail_text;
    }
    glfwSetWindowUserPointer(b->win, b);
    glfwMakeContextCurrent(b->win);
    glfwSwapInterval(1);
    {
        /* what Windows calls its own OpenGL, the one without a driver */
        const char *r = (const char *)glGetString(GL_RENDERER), *t = getenv("OPENFSD_CLIENT_DRAW_MS");
        uint64_t ms = 0;
        b->soft = r != NULL && strstr(r, "GDI Generic") != NULL;
        if (t != NULL && slice_to_u64(slice_cstr(t), 10, &ms) == 0 && ms <= 10000u) {
            b->soft = 1;
            b->pretend_s = (double)ms / 1000.0;
        }
    }
    glfwSetWindowSizeLimits(b->win, min_w, min_h, GLFW_DONT_CARE, GLFW_DONT_CARE);
    if (glfwGetPlatform() == GLFW_PLATFORM_WIN32) {
        fit_window(b->win, min_w, min_h);
        glfwShowWindow(b->win);
    }
    if (bake_font(b) != 0 || !nk_init_default(&b->ctx, &b->font[GB_FONT_UI]->handle)) {
        why = T(gui_window_no_font);
        gb_close(b);
        goto fail_text;
    }
    b->have_ctx = 1;
    b->ctx.clip.copy = clip_copy;
    b->ctx.clip.paste = clip_paste;
    b->ctx.clip.userdata = nk_handle_ptr(b);
    nk_buffer_init_default(&b->cmds);
    nk_buffer_init_default(&b->verts);
    nk_buffer_init_default(&b->idx);
    glfwSetCharCallback(b->win, on_char);
    glfwSetKeyCallback(b->win, on_key);
    glfwSetMouseButtonCallback(b->win, on_button);
    glfwSetCursorPosCallback(b->win, on_cursor);
    glfwSetScrollCallback(b->win, on_scroll);
    glfwSetFramebufferSizeCallback(b->win, on_window);
    glfwSetWindowRefreshCallback(b->win, on_refresh);
    glfwSetWindowFocusCallback(b->win, on_focus);
    glfwSetWindowContentScaleCallback(b->win, on_scale);
    glfwSetDropCallback(b->win, on_drop);
    nk_input_begin(&b->ctx);
    b->events = 1;
    return b;

fail_text:
    if (err != NULL && err_cap > 0) {
        size_t n;
        if (why == NULL)
            why = T(gui_window_cannot_open);
        n = strlen(why);
        if (n >= err_cap)
            n = err_cap - 1u;
        memcpy(err, why, n);
        err[n] = '\0';
    }
    return NULL;
}

void gb_close(gb *b)
{
    if (b == NULL)
        return;
    if (b->have_ctx) {
        nk_buffer_free(&b->cmds);
        nk_buffer_free(&b->verts);
        nk_buffer_free(&b->idx);
        nk_free(&b->ctx);
    }
    if (b->have_atlas)
        nk_font_atlas_clear(&b->atlas);
    if (b->tex != 0)
        glDeleteTextures(1, &b->tex);
    if (b->win != NULL)
        glfwDestroyWindow(b->win);
    glfwTerminate();
    free(b->clip);
    while (b->ndrop > 0)
        free(b->drop[--b->ndrop]);
    free(b);
}

struct nk_context *gb_nk(gb *b) { return &b->ctx; }

int gb_should_close(const gb *b) { return glfwWindowShouldClose(b->win); }
void gb_keep_open(gb *b) { glfwSetWindowShouldClose(b->win, GLFW_FALSE); }

int gb_chord(const gb *b, int *mods)
{
    *mods = b->in.mods;
    return b->in.chord;
}

int gb_dropped(gb *b, char *out, size_t cap)
{
    size_t n;
    int ok;
    if (b->ndrop == 0)
        return 0;
    n = strlen(b->drop[0]);
    ok = n + 1u <= cap;
    if (ok)
        memcpy(out, b->drop[0], n + 1u);
    free(b->drop[0]);
    b->ndrop--;
    memmove(&b->drop[0], &b->drop[1], (size_t)b->ndrop * sizeof b->drop[0]);
    return ok ? 1 : gb_dropped(b, out, cap);
}

const struct nk_user_font *gb_font(const gb *b, int which)
{
    return &b->font[which >= 0 && which < GB_FONTS ? which : GB_FONT_UI]->handle;
}

void gb_set_title(gb *b, const char *title) { glfwSetWindowTitle(b->win, title); }

void gb_focus(gb *b)
{
    if (glfwGetWindowAttrib(b->win, GLFW_ICONIFIED))
        glfwRestoreWindow(b->win);
    glfwShowWindow(b->win);
    glfwFocusWindow(b->win);
    b->events++;
}

void gb_on_key(gb *b, int (*pressed)(void *ud, int kind, unsigned code, int down), void (*away)(void *ud), void *ud)
{
    b->raw = pressed;
    b->raw_away = away;
    b->raw_ud = ud;
}

void gb_joys(void (*each)(void *ud, const char *guid, unsigned nth, const char *name, const unsigned char *buttons,
                          size_t n), void *ud)
{
    const char *seen[GLFW_JOYSTICK_LAST + 1];
    int j, i, had = 0;
    for (j = 0; j <= GLFW_JOYSTICK_LAST; j++) {
        const char *guid, *name;
        const unsigned char *buttons;
        unsigned nth = 1;
        int n = 0;
        if (!glfwJoystickPresent(j) || (guid = glfwGetJoystickGUID(j)) == NULL ||
            (buttons = glfwGetJoystickButtons(j, &n)) == NULL || n <= 0)
            continue;
        for (i = 0; i < had; i++)
            nth += strcmp(seen[i], guid) == 0; /* two of the same make */
        seen[had++] = guid;
        name = glfwGetJoystickName(j);
        each(ud, guid, nth, name != NULL ? name : "Joystick", buttons, (size_t)n);
    }
}

unsigned gb_wait(gb *b, int timeout_ms)
{
    if (timeout_ms <= 0)
        glfwPollEvents();
    else
        glfwWaitEventsTimeout((double)timeout_ms / 1000.0);
    return b->events;
}

void gb_size(const gb *b, float *w, float *h, float *scale)
{
    int fw = 0, fh = 0;
    glfwGetFramebufferSize(b->win, &fw, &fh);
    *w = (float)fw / b->scale;
    *h = (float)fh / b->scale;
    if (scale != NULL)
        *scale = b->scale;
}

double gb_time(void) { return glfwGetTime(); }

void gb_input_end(gb *b)
{
    float s = window_scale(b);
    nk_input_end(&b->ctx);
    if (s != b->font_scale)
        (void)bake_font(b); /* moved to a screen with another density */
}

static GLint clampi(float v, GLint lo, GLint hi)
{
    if (v < (float)lo)
        return lo;
    if (v > (float)hi)
        return hi;
    return (GLint)v;
}

/* ---- a click by a test ---- */

void gb_press(gb *b, const char *text)
{
    b->press = text;
    b->events++;
}

/* The middle of the text that b->press names, on the frame that Nuklear has. 1, or 0: none in view. */
static int press_at(const gb *b, float *x, float *y)
{
    struct nk_rect clip = nk_rect(0, 0, 0, 0);
    const struct nk_command *c;
    const char *z = b->press;
    int nth = 1;
    size_t n;
    if (z[0] >= '1' && z[0] <= '9' && z[1] == ':') {
        nth = z[0] - '0';
        z += 2;
    }
    n = strlen(z);
    for (c = nk__begin((struct nk_context *)(uintptr_t)&b->ctx); c != NULL; c = nk__next((struct nk_context *)(uintptr_t)&b->ctx, c)) {
        if (c->type == NK_COMMAND_SCISSOR) {
            const struct nk_command_scissor *s = (const struct nk_command_scissor *)c;
            clip = nk_rect(s->x, s->y, s->w, s->h);
        } else if (c->type == NK_COMMAND_TEXT) {
            const struct nk_command_text *t = (const struct nk_command_text *)c;
            if ((size_t)t->length != n || memcmp(t->string, z, n) != 0)
                continue;
            *x = (float)t->x + t->font->width(t->font->userdata, t->height, t->string, t->length) / 2.0f;
            *y = (float)t->y + t->height / 2.0f;
            if (*x >= clip.x && *x < clip.x + clip.w && *y >= clip.y && *y < clip.y + clip.h && --nth == 0)
                return 1;
        }
    }
    return 0;
}

int gb_render(gb *b, buf *shot)
{
    static const struct nk_draw_vertex_layout_element layout[] = {
        {NK_VERTEX_POSITION, NK_FORMAT_FLOAT, offsetof(struct vtx, pos)},
        {NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, offsetof(struct vtx, uv)},
        {NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, offsetof(struct vtx, col)},
        {NK_VERTEX_LAYOUT_END}};
    struct nk_convert_config cfg;
    const struct nk_draw_command *cmd;
    const struct vtx *v;
    const nk_draw_index *off;
    int fw = 0, fh = 0, rc = 0, press = 0;
    float lw, lh, px = 0, py = 0;
    double t0 = glfwGetTime();
    glfwGetFramebufferSize(b->win, &fw, &fh);
    lw = (float)fw / b->scale;
    lh = (float)fh / b->scale;

    memset(&cfg, 0, sizeof cfg);
    cfg.vertex_layout = layout;
    cfg.vertex_size = sizeof(struct vtx);
    cfg.vertex_alignment = offsetof(struct vtx_align, v);
    cfg.tex_null = b->null_tex;
    cfg.circle_segment_count = 48;
    cfg.curve_segment_count = 22;
    cfg.arc_segment_count = 22;
    cfg.global_alpha = 1.0f;
    cfg.shape_AA = NK_ANTI_ALIASING_ON;
    cfg.line_AA = NK_ANTI_ALIASING_ON;

    glViewport(0, 0, fw, fh);
    glClearColor(0.051f, 0.067f, 0.090f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TRANSFORM_BIT);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0.0, (double)lw, (double)lh, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    nk_buffer_clear(&b->cmds);
    nk_buffer_clear(&b->verts);
    nk_buffer_clear(&b->idx);
    if (nk_convert(&b->ctx, &b->cmds, &b->verts, &b->idx, &cfg) == NK_CONVERT_SUCCESS) {
        v = nk_buffer_memory_const(&b->verts);
        off = nk_buffer_memory_const(&b->idx);
        glVertexPointer(2, GL_FLOAT, (GLsizei)sizeof *v, &v->pos[0]);
        glTexCoordPointer(2, GL_FLOAT, (GLsizei)sizeof *v, &v->uv[0]);
        glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)sizeof *v, &v->col[0]);
        nk_draw_foreach(cmd, &b->ctx, &b->cmds)
        {
            struct nk_rect r = cmd->clip_rect;
            if (cmd->elem_count == 0)
                continue;
            glBindTexture(GL_TEXTURE_2D, (GLuint)cmd->texture.id);
            glScissor(clampi(r.x * b->scale, 0, fw), clampi((lh - (r.y + r.h)) * b->scale, 0, fh),
                      clampi(r.w * b->scale, 0, fw), clampi(r.h * b->scale, 0, fh));
            glDrawElements(GL_TRIANGLES, (GLsizei)cmd->elem_count, GL_UNSIGNED_INT, off);
            off += cmd->elem_count;
        }
    } else {
        rc = -1;
    }
    if (b->press != NULL) {
        press = press_at(b, &px, &py);
        if (press)
            log_info(TE(gui_log_pressed), b->press);
        else
            log_msg(LOG_ERROR, TE(gui_log_cannot_press), b->press);
        b->press = NULL;
    }
    nk_clear(&b->ctx);

    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glPopAttrib();

    if (shot != NULL && fw > 0 && fh > 0) {
        uint8_t *rgba = malloc((size_t)fw * (size_t)fh * 4u);
        if (rgba == NULL) {
            rc = -1;
        } else {
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadBuffer(GL_BACK);
            glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            {
                /* the window is opaque: blending leaves partial alpha in the buffer */
                size_t k, n = (size_t)fw * (size_t)fh;
                for (k = 0; k < n; k++)
                    rgba[4u * k + 3u] = 255;
            }
            if (gpng_encode(shot, rgba, (uint32_t)fw, (uint32_t)fh, 1) != 0)
                rc = -1;
            free(rgba);
        }
    }
    glfwSwapBuffers(b->win);
    if (b->soft)
        b->soft_s = b->pretend_s > 0.0 ? b->pretend_s : glfwGetTime() - t0;
    nk_input_begin(&b->ctx);
    gin_frame(&b->in);
    b->events = b->in.n; /* what waited wants a frame of its own */
    gw_input(&b->ctx, &b->in);
    if (press) {
        put(b, GIN_MOVE, 0, 0, px, py);
        put(b, GIN_BUTTON, NK_BUTTON_LEFT, 1, px, py);
        put(b, GIN_BUTTON, NK_BUTTON_LEFT, 0, px, py);
    }
    return rc;
}

double gb_soft_s(const gb *b) { return b->soft_s; }
