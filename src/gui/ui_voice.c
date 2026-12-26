/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The launcher's page "Voice" (ui.h): microphone, headset and speaker with
 * their tests, the sound of the radio, and the push-to-talk keys. What it
 * shows is voiceset.h's; a change goes back as a request (launcher.c). */
#include "gui/ui.h"

#include <string.h>

#define LABEL_W GUI_LABEL_W

/* ---- what the page is made of ------------------------------------------------------------ */

static void ask(gui_lwin *g, int req, int test)
{
    g->voice.request = req;
    g->voice.req_test = test;
}

static const char *device_name(const void *ud, int i) { return ((const gvo_choices *)ud)->c[i].text; }

static void device_row(gui_lwin *g, struct nk_context *ctx, const char *label, audio_stream s)
{
    const gvo_choices *c = &g->voice.v->dev[s];
    int sel = c->sel;
    gui_field_row(g, ctx, label);
    if (gw_choice(ctx, device_name, c, c->n, &sel)) {
        g->voice.set.dev[s] = c->c[sel].dev;
        ask(g, GUI_VREQ_SET, 0);
    }
    if (c->gone)
        gui_field_note(g, ctx, "It is used again once it is connected. Until then there is no sound.", GW_WARN);
}

/* "Volume   ----o------  80 %   [button]": 1 when the button was pressed. */
static int volume_row(gui_lwin *g, struct nk_context *ctx, const char *label, uint16_t *value, unsigned max,
                      const char *button)
{
    static const float w[] = {LABEL_W, 0.44f, 0.10f, 1.0f - LABEL_W - 0.54f};
    int v = *value;
    char z[16];
    gm_str s;
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 4, w);
    gw_label(ctx, label, g->f.ui, GW_DIM, NK_TEXT_LEFT);
    if (gw_slider(ctx, &v, (int)max, 5)) {
        *value = (uint16_t)v;
        ask(g, GUI_VREQ_SET, 0);
    }
    gm_str_init(&s, z, sizeof z);
    gm_str_u64(&s, *value);
    gm_str_puts(&s, " %");
    gw_label(ctx, z, g->f.ui, GW_TEXT, NK_TEXT_RIGHT);
    if (button != NULL)
        return gw_button(ctx, button, 1);
    gw_skip(ctx, 1);
    return 0;
}

static void check_row(gui_lwin *g, struct nk_context *ctx, const char *label, uint8_t *value)
{
    static const float w[] = {LABEL_W, 1.0f - LABEL_W};
    nk_bool on = *value != 0;
    nk_layout_row(ctx, NK_DYNAMIC, 26.0f, 2, w);
    gw_skip(ctx, 1);
    if (nk_checkbox_label(ctx, label, &on)) {
        *value = on ? 1 : 0;
        ask(g, GUI_VREQ_SET, 0);
    }
}

/* What the last test, or the keys, have to say. */
static void note(gui_lwin *g, struct nk_context *ctx, int of)
{
    const gvo_view *v = g->voice.v;
    if (v->note_of == of && v->note[0]) {
        gw_space(ctx, 2.0f);
        gw_wrapped(ctx, v->note, g->f.ui, v->bad ? GW_WARN : GW_DIM);
    }
}

/* ---- the sections -------------------------------------------------------------------------- */

static void draw_mic(gui_lwin *g, struct nk_context *ctx)
{
    static const float w[] = {LABEL_W, 0.28f, 1.0f - LABEL_W - 0.28f};
    const gvo_view *v = g->voice.v;
    int on = v->test == GVO_TEST_MIC;
    gui_section(g, ctx, "Microphone");
    device_row(g, ctx, "Device", AUDIO_INPUT);
    (void)volume_row(g, ctx, "Volume", &g->voice.set.mic_volume, VOICE_CONF_MIC_MAX, NULL);
    check_row(g, ctx, "Keep my voice equally loud by itself", &g->voice.set.mic_auto);
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, w);
    gw_skip(ctx, 1);
    if (on ? gw_button(ctx, "Stop", 1) : gw_button(ctx, "Test microphone", 1))
        ask(g, GUI_VREQ_TEST, on ? GVO_TEST_NONE : GVO_TEST_MIC);
    gw_meter(ctx, on ? v->level : 0.0f, v->phase == GVO_RECORDING && v->level > 0.93f ? GW_WARN : GW_OK);
    {
        char z[96];
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        if (!on) {
            gm_str_puts(&s, "Say a few words, then hear them as others do. Nothing leaves this computer.");
        } else if (v->phase == GVO_RECORDING) {
            unsigned left = GVO_TAKE_S - (unsigned)(v->done * (float)GVO_TAKE_S);
            gm_str_puts(&s, "Say something. Recording for ");
            gm_str_u64(&s, left ? left : 1u);
            gm_str_puts(&s, left > 1u ? " more seconds\xe2\x80\xa6" : " more second\xe2\x80\xa6");
        } else if (v->phase == GVO_PLAYING) {
            gm_str_puts(&s, "This is how others hear you\xe2\x80\xa6");
        } else if (v->note_of != GVO_TEST_MIC || v->note[0] == '\0') {
            gm_str_puts(&s, "Opening the microphone\xe2\x80\xa6");
        }
        gui_field_note(g, ctx, z, on ? GW_TEXT : GW_FAINT);
    }
    note(g, ctx, GVO_TEST_MIC);
}

static void draw_out(gui_lwin *g, struct nk_context *ctx)
{
    const gvo_view *v = g->voice.v;
    int h = v->test == GVO_TEST_HEADSET, s = v->test == GVO_TEST_SPEAKER;
    gui_section(g, ctx, "Headset and speaker");
    device_row(g, ctx, "Headset", AUDIO_HEADSET);
    if (volume_row(g, ctx, "Its volume", &g->voice.set.headset_volume, VOICE_CONF_VOLUME_MAX, h ? "Stop" : "Test"))
        ask(g, GUI_VREQ_TEST, h ? GVO_TEST_NONE : GVO_TEST_HEADSET);
    note(g, ctx, GVO_TEST_HEADSET);
    device_row(g, ctx, "Speaker", AUDIO_SPEAKER);
    if (volume_row(g, ctx, "Its volume", &g->voice.set.speaker_volume, VOICE_CONF_VOLUME_MAX, s ? "Stop" : "Test"))
        ask(g, GUI_VREQ_TEST, s ? GVO_TEST_NONE : GVO_TEST_SPEAKER);
    note(g, ctx, GVO_TEST_SPEAKER);
    (void)volume_row(g, ctx, "My own voice", &g->voice.set.sidetone, VOICE_CONF_SIDETONE_MAX, NULL);
    gui_field_note(g, ctx, "How loud you hear yourself in the headset while you talk.", GW_FAINT);
}

static void draw_radio(gui_lwin *g, struct nk_context *ctx)
{
    static const char *const names[] = {"Normal", "Short", "Long"};
    static const uint8_t what[] = {AUDIO_LATENCY_NORMAL, AUDIO_LATENCY_LOW, AUDIO_LATENCY_SAFE};
    static const float w[] = {LABEL_W, (1.0f - LABEL_W) / 3.0f, (1.0f - LABEL_W) / 3.0f, (1.0f - LABEL_W) / 3.0f};
    voice_conf *c = &g->voice.set;
    int i, sel = 0;
    gui_section(g, ctx, "Sound");
    check_row(g, ctx, "Voices sound as over a radio", &c->effects);
    check_row(g, ctx, "No noise on shortwave (HF) while nobody talks", &c->hf_squelch);
    check_row(g, ctx, "Silent while the client is not the window in front", &c->mute_unfocused);
    for (i = 0; i < 3; i++)
        if (what[i] == c->latency)
            sel = i;
    nk_layout_row(ctx, NK_DYNAMIC, 28.0f, 4, w);
    gw_label(ctx, "Delay", g->f.ui, GW_DIM, NK_TEXT_LEFT);
    if (gw_segmented(ctx, names, 3, &sel)) {
        c->latency = what[sel];
        ask(g, GUI_VREQ_SET, 0);
    }
    gui_field_note(g, ctx, "Choose Long if the sound breaks up or crackles.", GW_FAINT);
}

/* What a key is for. The clients count their radios from 1; COM 1 and COM 2
 * are what the first two are called in an aircraft. */
typedef struct {
    int n;
    uint8_t action[4];
    char text[4][40];
} key_uses;

static const char *use_name(const void *ud, int i) { return ((const key_uses *)ud)->text[i]; }

static void key_row(gui_lwin *g, struct nk_context *ctx, size_t i)
{
    static const float w[] = {0.42f, 0.40f, 0.18f};
    const gvo_view *v = g->voice.v;
    voice_conf *c = &g->voice.set;
    struct nk_rect b;
    key_uses u;
    char fit[PTT_TEXT_MAX];
    int sel = -1, k;
    memset(&u, 0, sizeof u);
    u.n = 3;
    u.action[0] = PTT_SELECTED;
    gw_copy(u.text[0], sizeof u.text[0], "the radios you talk on");
    u.action[1] = 0;
    gw_copy(u.text[1], sizeof u.text[1], "radio 1 (COM 1) only");
    u.action[2] = 1;
    gw_copy(u.text[2], sizeof u.text[2], "radio 2 (COM 2) only");
    for (k = 0; k < u.n; k++)
        if (u.action[k] == c->ptt[i].action)
            sel = k;
    if (sel < 0) { /* written into the file by hand */
        gm_str s;
        gm_str_init(&s, u.text[3], sizeof u.text[3]);
        gm_str_puts(&s, "radio ");
        gm_str_u64(&s, c->ptt[i].action + 1u);
        gm_str_puts(&s, " only");
        u.action[3] = c->ptt[i].action;
        sel = 3;
        u.n = 4;
    }
    nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 3, w);
    b = nk_widget_bounds(ctx);
    gw_skip(ctx, 1);
    gw_fit(g->f.bold, v->key[i][0] ? v->key[i] : "?", b.w - 8.0f, fit, sizeof fit);
    gw_text(nk_window_get_canvas(ctx), b.x, b.y + (b.h - g->f.bold->height) / 2.0f - 1.0f, fit, g->f.bold, GW_TEXT);
    if (gw_choice(ctx, use_name, &u, u.n, &sel)) {
        c->ptt[i].action = u.action[sel];
        ask(g, GUI_VREQ_SET, 0);
    }
    if (gw_button_flat(ctx, "Remove", GW_ERR)) {
        memmove(&c->ptt[i], &c->ptt[i + 1u], (PTT_BINDINGS_MAX - i - 1u) * sizeof c->ptt[0]);
        memset(&c->ptt[PTT_BINDINGS_MAX - 1u], 0, sizeof c->ptt[0]);
        c->nptt--;
        ask(g, GUI_VREQ_SET, 0);
    }
}

static void draw_keys(gui_lwin *g, struct nk_context *ctx)
{
    const gvo_view *v = g->voice.v;
    size_t i;
    gui_section(g, ctx, "Push to talk");
    if (v->conf.nptt == 0)
        gw_wrapped(ctx, "No key is set. You can hear others, but not talk.", g->f.ui, GW_WARN);
    for (i = 0; i < v->conf.nptt && i < g->voice.set.nptt; i++)
        key_row(g, ctx, i);
    gw_space(ctx, 2.0f);
    if (v->learning) {
        static const float w[] = {0.82f, 0.18f};
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, w);
        gw_label(ctx, "Press a key, or a button of your mouse or joystick\xe2\x80\xa6", g->f.bold, GW_ACCENT,
                 NK_TEXT_LEFT);
        if (gw_button_flat(ctx, "Cancel", GW_DIM))
            ask(g, GUI_VREQ_LEARN_NO, 0);
    } else {
        static const float w[] = {0.34f, 0.66f};
        struct nk_rect b;
        nk_layout_row(ctx, NK_DYNAMIC, GW_ROW, 2, w);
        if (gw_button(ctx, "Add a key or button", v->conf.nptt < PTT_BINDINGS_MAX))
            ask(g, GUI_VREQ_LEARN, 0);
        b = nk_widget_bounds(ctx);
        gw_skip(ctx, 1);
        if (v->conf.nptt > 0) {
            struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
            gw_dot(cv, b.x + 14.0f, b.y + b.h / 2.0f, 4.0f, v->held ? GW_OK : GW_FAINT);
            gw_text(cv, b.x + 26.0f, b.y + (b.h - g->f.small->height) / 2.0f - 1.0f,
                    v->held ? "It works: the key is down" : "Press your key to try it", g->f.small,
                    v->held ? GW_OK : GW_DIM);
        }
    }
    note(g, ctx, GVO_TEST_NONE);
    gw_wrapped(ctx,
               g->voice.os == GVO_WINDOWS
                   ? "Your keys work whichever window is in front. Only while a program that was started as administrator "
                     "is in front, Windows keeps them to itself."
                   : "Here, keys and mouse buttons work only while an openfsd window is in front.",
               g->f.small, GW_DIM);
}

void gui_voice_draw(gui_lwin *g, struct nk_context *ctx)
{
    const gvo_view *v = g->voice.v;
    nk_layout_row_dynamic(ctx, 30.0f, 1);
    gw_label(ctx, "Voice", g->f.title, GW_TEXT, NK_TEXT_LEFT);
    if (v == NULL) {
        gw_wrapped(ctx, "There is not enough memory for this page.", g->f.ui, GW_ERR);
        return;
    }
    if (g->voice.request == GUI_VREQ_NONE)
        g->voice.set = v->conf;
    nk_layout_row_dynamic(ctx, 20.0f, 1);
    gw_label(ctx, "Your microphone, your headset and the key you talk with.", g->f.ui, GW_DIM, NK_TEXT_LEFT);
    gw_wrapped(ctx,
               g->voice.os == GVO_WINDOWS
                   ? "For EuroScope, VRC and xPilot, started from here. vPilot, vatSys and swift have their own settings for "
                     "sound and keys; of this page, only \"Voices sound as over a radio\" is for them too."
                   : "The clients that use these settings run on Windows. Here you can try them out.",
               g->f.small, GW_DIM);
    if (v->unsaved)
        gw_wrapped(ctx, "These settings cannot be saved: the file voice.conf in openfsd's settings folder cannot be read or "
                        "written.", g->f.ui, GW_ERR);
    gui_separator(ctx);
    draw_mic(g, ctx);
    gui_separator(ctx);
    draw_keys(g, ctx);
    gui_separator(ctx);
    draw_out(g, ctx);
    gui_separator(ctx);
    draw_radio(g, ctx);
}
