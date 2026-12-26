/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice: swift's microphone goes to the library, and what the library makes of the others' voices is heard through
 * swift's own radios. The devices, volumes, meters, lamps and the push-to-talk key stay swift's.
 *
 * swift's voice client never connects (two gates). It takes our voice for its server: connected while the library has voice.
 * In mode RENDERED the library gives one finished stream for each radio. Each of its frames is handed to the voice
 * client on the client's own thread, as if it had come from a server: one packet of silence from one station that has
 * the radio's name. On the way through swift that packet becomes 960 samples of silence, and hk_v_add puts ours in their
 * place, so they are played as they are: no second codec, and no packet of anybody else ever reaches swift's decoder.
 * swift's own radio effects and tones are off meanwhile; the user's switch for them turns the library's on and off.
 *
 * Who is heard comes with the frames: swift's lamps and line of callsigns are told by hk_v_names. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

#define RADIOS 2
#define TONES (1 << 14 | 1 << 15)  /* its flags for a click after a transmission and a tone for two at once */
#define FLYING_MAX 25              /* frames on their way to the voice client's thread: half a second */
#define SHOW_AGAIN_MS 15000
#define SENDING_MS 200             /* the library ends a transmission by itself after that */
#define DRAIN_MS 400               /* swift's buffer is empty by then */
#define EFFECTS_MS 200             /* the user's switch in swift is told again this often */
#define PACKET_MAX 160             /* the library takes no longer one */

static const float silence[SW_CUSHION_MAX];
static const uint8_t silent_packet[] = {0xf8, 0xff, 0xfe}; /* Opus: 20 ms, mono, nothing in it */

/* Shared by all threads. */
static struct {
    SRWLOCK lock;                  /* vc: held shared while something is posted to it, so that it stays */
    void *vc;                      /* swift's voice client; NULL: there is none */
    volatile LONG fresh;           /* it is another one than before */
    volatile LONG state;           /* OA_VOICE_* */
    volatile LONG on;              /* swift takes its voice for connected */
    volatile LONG ptt, tx;         /* its key was pressed and may transmit; the radios that transmit, bit n for radio n */
    volatile LONG away;            /* voice was away: swift has to forget its key */
    volatile LONG effects_off;     /* the user's switch in swift */
    volatile LONG effects_here;    /* it counts, not what the openfsd app has */
    volatile LONG effects_at;      /* told last */
    volatile LONG draining;        /* our voice is off, but its last sound is still in swift's buffer */
    volatile LONG flying;
    volatile LONG lost;            /* frames left out because the voice client's thread was busy */
    volatile LONG handed, placed, sent, dry; /* for the log */
    volatile LONG shown_at;
    HANDLE pump;
    int started;                   /* network thread */
    SRWLOCK radio_lock;            /* the radios as the library knows them */
    uint32_t khz[RADIOS];
    oa_radios radios;
} V = {.lock = SRWLOCK_INIT, .radio_lock = SRWLOCK_INIT};

typedef struct {
    sw_cushion buf;
    int open, placed;              /* a stream is open; its last frame went into swift's buffer */
    uint32_t khz;
    int nwho;
    char who[OA_HEARD_MAX][16];
} radio;

/* The voice client's thread only. */
static struct {
    int on, may_send, blocked;
    int sending, too_long;
    ULONGLONG sent_at, off_at;
    uint32_t seq;
    radio radio[RADIOS];
} T;

/* A frame on its way through swift, on the voice client's thread. */
static struct {
    volatile LONG thread;          /* 0: none */
    const float *pcm;
    radio *radio;
    int begins, placed;
} H;

typedef struct {
    sw_slot slot;
    int is_frame, always;
    int radio, flags;
    uint32_t khz;
    int nwho;
    char who[OA_HEARD_MAX][16];
    float pcm[SW_FRAME];
} job;

static oa *K(void) { return oan_session(); }

/* ---- who is heard -------------------------------------------------------- */

static void names_of(const radio *r, sw_callsigns *out)
{
    sw_str s[OA_HEARD_MAX];
    sw_strs list;
    int i;
    for (i = 0; i < r->nwho; i++)
        (void)sw_qs(&s[i], r->who[i]);
    list.d = NULL;
    list.p = s;
    list.n = r->nwho;
    sw.set_ctor(out, &list, SW_CS_ANY);
    for (i = 0; i < r->nwho; i++)
        sw.q_str_dtor(&s[i]);
}

static void tell_names(void *vc)
{
    sw_callsigns com[RADIOS];
    names_of(&T.radio[0], &com[0]);
    names_of(&T.radio[1], &com[1]);
    sw.v_names(vc, &com[0], &com[1]);
    sw.set_dtor(&com[1]);
    sw.set_dtor(&com[0]);
}

/* swift says it when the number of stations in its buffers changes. It knows them by our names for the radios. */
void hk_v_names(void *vc, const sw_callsigns *com1, const sw_callsigns *com2)
{
    volatile int done = 0;
    OAN_TRY {
        if (V.on && !sw.v_loopback(vc)) {
            tell_names(vc);
            done = 1;
        }
    } OAN_END;
    if (!done)
        sw.v_names(vc, com1, com2);
}

/* ---- to the voice client's thread ---------------------------------------- */

static void set_on(int on)
{
    if (InterlockedExchange(&V.on, on) != on)
        sw_ui_tones(!on);
}

static void send_packet(const char *p, int64_t n, int last)
{
    if (n > PACKET_MAX || n < 0) {
        if (!T.too_long)
            oan_log("voice: a packet of %d bytes is not sent", (int)n);
        T.too_long = 1;
        n = 0;
    }
    if ((n > 0 || last) && oa_voice_send(K(), (uint32_t)V.tx, p, (size_t)n, last) == 0)
        InterlockedIncrement(&V.sent);
}

static void end_sending(const char *p, int64_t n)
{
    if (T.sending && V.tx != 0 && GetTickCount64() - T.sent_at < SENDING_MS)
        send_packet(p, n, 1);
    T.sending = 0;
}

/* Whatever the user's finger does, the key counts as up until it is pressed anew. */
static void key_is_up(void)
{
    if (InterlockedExchange(&V.ptt, 0))
        oan_log("voice: the key was down: it has to be pressed again");
}

/* swift has to know it too: a press while it takes the key for down is none for it. */
static void let_go(void *vc)
{
    key_is_up();
    sw.v_set_ptt(vc, 0); /* first: the library may fail in the next call, and nothing comes after that */
    end_sending(NULL, 0);
}

/* CUT: the key stays as it is. While its frames come the library takes none and keeps its word for the user standing;
 * the end of them is the release it waits for. */
static int may_send(LONG state) { return state == OA_VOICE_READY || state == OA_VOICE_CUT; }

/* What the state of our voice means for swift. */
static void settle(void *vc)
{
    LONG state = V.state;
    int on = state >= OA_VOICE_LISTEN_ONLY, blocked = state == OA_VOICE_MUTED, i;
    if (InterlockedExchange(&V.fresh, 0)) {
        T.on = T.may_send = T.blocked = T.sending = 0;
        InterlockedExchange(&V.draining, 0);
        for (i = 0; i < RADIOS; i++) {
            memset(&T.radio[i], 0, sizeof T.radio[i]);
            sw_cushion_init(&T.radio[i].buf);
        }
    }
    if (on != T.on) {
        T.on = on;
        set_on(on);
        T.off_at = GetTickCount64();
        InterlockedExchange(&V.draining, !on);
        if (on)
            sw.v_effects(vc, 1);
        for (i = 0; i < RADIOS; i++)
            T.radio[i].open = T.radio[i].placed = T.radio[i].nwho = 0;
        tell_names(vc);
        sw.v_status(vc, on);
        oan_log("voice: swift is %s", on ? "connected" : "disconnected");
    }
    /* Also when voice is back: a key pressed or held meanwhile was not meant for now. */
    if (InterlockedExchange(&V.away, 0) || may_send(state) != T.may_send) {
        T.may_send = may_send(state);
        let_go(vc);
    }
    if (blocked != T.blocked) {
        T.blocked = blocked;
        sw.v_block(vc, (sw_bool)blocked);
    }
    /* Not before: they would change what is left of our sound, and make it a lot louder. After a fault nothing calls this
     * again, and swift's effects stay off until it is started again, as our message says. */
    if (V.draining && GetTickCount64() - T.off_at >= DRAIN_MS) {
        InterlockedExchange(&V.draining, 0);
        sw.v_effects(vc, (sw_bool)(V.effects_off != 0));
    }
}

static void hand_over(void *vc, const job *j)
{
    static const char *const station[RADIOS] = {"RADIO1", "RADIO2"};
    radio *r = &T.radio[j->radio], *first = &T.radio[0];
    sw_heard h;
    sw_heard_on on;
    if (!T.on || V.fresh)
        return;
    if (j->nwho != r->nwho || memcmp(j->who, r->who, sizeof j->who[0] * (size_t)j->nwho) != 0) {
        memcpy(r->who, j->who, sizeof r->who);
        r->nwho = j->nwho;
        tell_names(vc);
    }
    if ((j->flags & OA_FRAME_BEGIN) != 0 || !r->placed)
        sw_cushion_begin(&r->buf);
    r->open = 1;
    r->khz = j->khz;
    InterlockedIncrement(&V.handed);
    H.placed = 0;
    if (sw.v_started(vc)) {
        memset(&h, 0, sizeof h);
        strcpy(h.from.u.text, station[j->radio]);
        h.from.n = strlen(station[j->radio]);
        h.from.cap = 15;
        h.seq = T.seq++;
        h.opus.first = silent_packet;
        h.opus.last = h.opus.end = silent_packet + sizeof silent_packet;
        h.last = (j->flags & OA_FRAME_END) != 0;
        on.radio = (uint16_t)j->radio;
        on.hz = j->khz * 1000u;
        on.ratio = 1.0f;
        h.on.first = &on;
        h.on.last = h.on.end = &on + 1;
        /* both radios on one frequency: heard once, as swift does it */
        H.pcm = j->radio > 0 && first->open && first->placed && first->khz == j->khz ? silence : j->pcm;
        H.radio = r;
        H.begins = 0;
        InterlockedExchange(&H.thread, (LONG)GetCurrentThreadId());
        sw.v_heard(vc, &h);
        InterlockedExchange(&H.thread, 0);
    }
    r->placed = H.placed;
    if (H.placed)
        InterlockedIncrement(&V.placed);
    if ((j->flags & OA_FRAME_END) != 0)
        r->open = 0;
}

static void run_job(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    job *j = (job *)self;
    (void)args; (void)ret;
    if (which == 0) {
        if (j->is_frame)
            InterlockedDecrement(&V.flying);
        HeapFree(GetProcessHeap(), 0, j);
    } else if (which == 1 && j->always) {
        OAN_TRY_ALWAYS {
            settle(receiver);
        } OAN_END;
    } else if (which == 1) {
        OAN_TRY {
            if (j->is_frame)
                hand_over(receiver, j);
            else
                settle(receiver);
        } OAN_END;
    }
}

static job *new_job(void)
{
    job *j = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *j);
    if (j != NULL) {
        j->slot.ref = 1;
        j->slot.impl = run_job;
    }
    return j;
}

/* Runs it on the voice client's thread, or drops it. */
static void post(job *j)
{
    if (j == NULL)
        return;
    AcquireSRWLockShared(&V.lock);
    if (V.vc != NULL) {
        (void)sw.q_invoke(V.vc, &j->slot, SW_QT_QUEUED, NULL); /* it is Qt's now, whatever comes of it */
        j = NULL;
    }
    ReleaseSRWLockShared(&V.lock);
    if (j != NULL)
        run_job(0, &j->slot, NULL, NULL, NULL);
}

static void look_at_state(int always)
{
    job *j = new_job();
    if (j != NULL)
        j->always = always;
    post(j);
}

/* ---- the switch for radio effects ---------------------------------------- */

static void tell_effects(void)
{
    oa_voice_settings s;
    InterlockedExchange(&V.effects_at, (LONG)GetTickCount());
    s.size = (uint32_t)sizeof s;
    oa_voice_settings_init(&s);
    s.effects = V.effects_off == 0;
    (void)oa_voice_set(K(), &s);
}

/* The library is told only when the user moves the switch, or has it off from the start: else what they chose in the
 * openfsd app counts. The library reads the settings file of that app a moment after its start and whenever it changes,
 * and then forgets what it was told: so it is told again and again. */
static void keep_effects(void)
{
    if (V.effects_here && GetTickCount() - (DWORD)V.effects_at >= EFFECTS_MS)
        tell_effects();
}

void hk_v_effects(void *vc, sw_bool off)
{
    volatile sw_bool to = off;
    OAN_TRY {
        if (InterlockedExchange(&V.effects_off, off != 0) != (off != 0)) {
            InterlockedExchange(&V.effects_here, 1);
            tell_effects();
        }
        if (V.on || V.draining)
            to = 1;
    } OAN_END;
    sw.v_effects(vc, to);
}

/* ---- received ------------------------------------------------------------ */

static void take(const oa_voice_frame *f)
{
    static int told;
    uint32_t i;
    job *j;
    if (f->format != OA_SOUND_F32 || f->len != SW_FRAME * sizeof(float) || f->data == NULL || f->nheard < 1 ||
        f->heard[0].index < 0 || f->heard[0].index >= RADIOS) {
        if (!told)
            oan_log("voice: a frame that is not as asked for (format %d, %u bytes)", (int)f->format, (unsigned)f->len);
        told = 1;
        return;
    }
    if (V.flying >= FLYING_MAX && (f->flags & OA_FRAME_END) == 0) {
        InterlockedIncrement(&V.lost);
        return;
    }
    if ((j = new_job()) == NULL)
        return;
    j->is_frame = 1;
    InterlockedIncrement(&V.flying);
    j->radio = f->heard[0].index;
    j->khz = f->heard[0].freq_khz;
    j->flags = f->flags;
    for (i = 0; i < f->ntalkers && i < OA_HEARD_MAX; i++)
        if ((f->talker[i].flags & OA_TALKER_END) == 0)
            (void)snprintf(j->who[j->nwho++], sizeof j->who[0], "%.15s",
                           f->talker[i].callsign[0] != '\0' ? f->talker[i].callsign : "UNKNOWN");
    memcpy(j->pcm, f->data, sizeof j->pcm);
    post(j);
}

/* A thread of its own, until oa_voice_stop. */
static DWORD WINAPI pump(void *unused)
{
    static oa_voice_frame f;
    volatile int r;
    (void)unused;
    do {
        r = -1; /* stays so after a fault in the library, and once the adapter is off */
        OAN_TRY {
            memset(&f, 0, sizeof f);
            f.size = (uint32_t)sizeof f;
            r = oa_voice_next(K(), &f, 100);
            if (r == 1)
                take(&f);
            if (V.draining)
                look_at_state(0);
            keep_effects();
        } OAN_END;
    } while (r >= 0);
    return 0;
}

#ifdef SW_TEST_DO /* tests/fault */
extern volatile LONG sw_test_voice;
#define TEST_FAULT() (InterlockedExchange(&sw_test_voice, 0) ? (void)(*(volatile int *volatile)NULL = 1) : (void)0)
void sw_test_on_voice(sw_slot *s); /* runs it on the voice client's thread */
void sw_test_on_voice(sw_slot *s)
{
    AcquireSRWLockShared(&V.lock);
    if (V.vc != NULL)
        (void)sw.q_invoke(V.vc, s, SW_QT_QUEUED, NULL);
    ReleaseSRWLockShared(&V.lock);
}
#define TEST_FIRST(lead) oan_log("test: a transmission's first sound, %d samples after %d of silence", SW_FRAME, lead)
/* Something that comes every 10 or 20 ms has not come for longer. */
void sw_test_gap(const char *what, LONGLONG *last);
void sw_test_gap(const char *what, LONGLONG *last)
{
    LARGE_INTEGER c, f;
    LONGLONG ms;
    (void)QueryPerformanceCounter(&c);
    (void)QueryPerformanceFrequency(&f);
    ms = (c.QuadPart - *last) * 1000 / f.QuadPart;
    if (*last != 0 && ms > 60)
        oan_log("test: %s: nothing for %d ms", what, (int)ms);
    *last = c.QuadPart;
}
#define TEST_GAP(what) do { static LONGLONG last_; sw_test_gap(what, &last_); } while (0)
#else
#define TEST_GAP(what) ((void)0)
#define TEST_FAULT() ((void)0)
#define TEST_FIRST(lead) ((void)0)
#endif

/* swift has decoded the silent packet of the frame that is on its way: ours goes into the buffer instead. The silence
 * that swift puts in front of a new station, longer the worse it thinks the network is, is ours to choose too. */
static void place(void *buffer, const sw_floats *decoded)
{
    float made[SW_FRAME_MAX];
    sw_floats v;
    uint32_t dry;
    int lead, len;
    if (decoded->n != SW_FRAME) {
        H.begins = 1;
        return;
    }
    TEST_FAULT();
    if (H.begins)
        sw_cushion_begin(&H.radio->buf);
    dry = H.radio->buf.dry;
    lead = sw_cushion_next(&H.radio->buf, sw.v_buffered(buffer), &len);
    if (dry != H.radio->buf.dry)
        InterlockedIncrement(&V.dry);
    v.d = NULL; /* only read, and copied */
    if (lead > 0) {
        TEST_FIRST(lead);
        v.p = silence;
        v.n = lead;
        sw.v_add(buffer, &v);
    }
    if (len > 0) {
        sw_stretch(H.pcm, SW_FRAME, made, len);
        v.p = made;
        v.n = len;
        sw.v_add(buffer, &v);
    }
    H.placed = 1;
}

/* Off: a fault may have left H as it was. */
static int ours(void) { return H.thread != 0 && H.thread == (LONG)GetCurrentThreadId() && oan_enabled(); }

void hk_v_add(void *buffer, const sw_floats *samples)
{
    volatile int done = 0;
    OAN_TRY {
        if (ours()) {
            place(buffer, samples);
            done = 1;
        }
    } OAN_END;
    if (!done)
        sw.v_add(buffer, samples);
}

/* swift asks its settings with every frame whether to add tones of its own. */
sw_bool hk_v_flag(const void *settings, int flag)
{
    if (ours() && (flag & ~TONES) == 0)
        return 0;
    return sw.v_flag(settings, flag);
}

/* ---- transmitted --------------------------------------------------------- */

/* swift gives every 20 ms of its microphone, key down or not. */
void hk_v_mic(void *vc, const sw_spoken *s)
{
    volatile int own_test = 0;
    OAN_TRY {
        TEST_GAP("swift's packets");
        if (V.ptt && sw.v_loopback(vc)) {
            own_test = 1; /* swift's own microphone test: heard here, sent nowhere */
        } else if (V.ptt && T.may_send && V.tx != 0) {
            T.sending = 1;
            T.sent_at = GetTickCount64();
            send_packet(s->opus.p, s->opus.n, 0);
        } else {
            end_sending(s->opus.p, s->opus.n);
        }
    } OAN_END;
    if (own_test || !oan_enabled())
        sw.v_mic(vc, s);
}

/* The codec as every client of the network has it. Else wider and slower ones would be possible. */
void hk_v_rate(void *encoder, int bits)
{
    volatile int rate = bits;
    OAN_TRY {
        void *opus = *(void **)encoder;
        rate = 16000;
        if (opus != NULL) {
            int bad = sw.v_codec(opus, 4004, 1103);  /* at most wideband */
            bad |= sw.v_codec(opus, 4006, 1);        /* variable rate */
            bad |= sw.v_codec(opus, 4010, 5);        /* complexity */
            bad |= sw.v_codec(opus, 4012, 0);        /* no error correction in the packets: at this rate it does nothing */
            bad |= sw.v_codec(opus, 4016, 0);        /* silence is sent as well */
            bad |= sw.v_codec(opus, 4024, 3001);     /* it is a voice */
            oan_log("voice: microphone codec %s", bad == 0 ? "set" : "NOT set");
        }
    } OAN_END;
    sw.v_rate(encoder, rate);
}

/* ---- radios -------------------------------------------------------------- */

static void tune_locked(const void *vc, const uint32_t khz[RADIOS])
{
    oa_radios now;
    LONG tx = 0;
    int i;
    memset(&now, 0, sizeof now);
    now.size = (uint32_t)sizeof now;
    for (i = 0; i < RADIOS; i++) {
        oa_radio *r = &now.radio[now.n];
        if (khz != NULL)
            V.khz[i] = khz[i];
        if (V.khz[i] == 0 || vc == NULL || !sw.v_rx_on(vc, (uint16_t)i))
            continue; /* swift transmits on none that does not receive */
        r->index = i;
        r->freq_khz = V.khz[i];
        r->rx = 1;
        r->tx = sw.v_tx_on(vc, (uint16_t)i) != 0;
        r->volume = 1.0f;
        if (r->tx)
            tx |= (LONG)1 << i;
        now.n++;
    }
    InterlockedExchange(&V.tx, tx);
    if (memcmp(&now, &V.radios, sizeof now) != 0) {
        memcpy(&V.radios, &now, sizeof now); /* with what is between the fields */
        if (oa_set_radios(K(), &now) != 0)
            oan_log("voice: the radios are not taken: %u, %u kHz", (unsigned)V.khz[0], (unsigned)V.khz[1]);
    }
}

/* swift's radios have changed, or may have. khz: NULL when not known here. */
static void tune(const void *vc, const uint32_t khz[RADIOS])
{
    AcquireSRWLockExclusive(&V.radio_lock);
    OAN_TRY { /* one of its own, so that a fault does not leave the lock taken */
        tune_locked(vc, khz);
    } OAN_END;
    ReleaseSRWLockExclusive(&V.radio_lock);
}

/* As swift's receiver compares it: whole kHz, nothing else rounded. */
static uint32_t com_khz(const void *com)
{
    sw_unit u;
    sw_num f;
    double v = sw.freq_value(sw.com_active(com, &f), sw.u_khz(&u));
    return v > 0 && v < 4e6 ? (uint32_t)(v + 0.5) : 0;
}

/* The voice client is there, or there is a new one. */
static void noticed(void *vc)
{
    if (V.vc == vc)
        return;
    AcquireSRWLockExclusive(&V.lock);
    V.vc = vc;
    ReleaseSRWLockExclusive(&V.lock);
    set_on(0);
    InterlockedExchange(&V.ptt, 0);
    InterlockedExchange(&V.fresh, 1);
    look_at_state(0);
}

/* Tuned, switched, or 20 s are over. Its own thread or the main one. */
void hk_v_own(void *vc, const sw_aircraft *a, sw_bool signals)
{
    sw.v_own(vc, a, signals);
    OAN_TRY {
        uint32_t khz[RADIOS];
        LONG now = (LONG)GetTickCount();
        noticed(vc);
        khz[0] = com_khz(sw.ac_com1(a));
        khz[1] = com_khz(sw.ac_com2(a));
        tune(vc, khz);
        if ((DWORD)(now - V.shown_at) >= SHOW_AGAIN_MS) {
            InterlockedExchange(&V.shown_at, now);
            sw_ui_voice_again(); /* swift writes into the same line when its audio starts */
        }
    } OAN_END;
}

void hk_v_radios(void *vc, sw_bool frequencies)
{
    sw.v_radios(vc, frequencies);
    OAN_TRY {
        noticed(vc);
        tune(vc, NULL);
    } OAN_END;
}

void hk_v_ptt(void *vc, sw_bool down, const void *who)
{
    OAN_TRY {
        noticed(vc);
        if (down)
            tune(vc, NULL);
        InterlockedExchange(&V.ptt, down != 0);
    } OAN_END;
    sw.v_ptt(vc, down, who);
}

/* Its devices run again, maybe others than before. swift takes no notice of the key while they do not: a release in
 * that time would never come. */
void hk_v_audio(void *vc, const void *in, const void *out)
{
    OAN_TRY {
        noticed(vc);
        let_go(vc);
    } OAN_END;
    sw.v_audio(vc, in, out);
}

void hk_v_gone(void *vc)
{
    int was = V.vc == vc;
    if (was) { /* also when the adapter is off: nothing may be posted to it any more */
        int i, have = 0;
        for (i = 0; i < 200 && !(have = TryAcquireSRWLockExclusive(&V.lock)); i++)
            Sleep(1); /* a fault can have left it taken: swift must not hang for that */
        V.vc = NULL;
        if (have)
            ReleaseSRWLockExclusive(&V.lock);
        InterlockedExchange(&V.ptt, 0);
    }
    if (was)
        OAN_TRY {
            set_on(0);
            tune(NULL, NULL);
        } OAN_END;
    if (was)
        InterlockedExchange(&V.on, 0);
    sw.v_gone(vc);
}

/* ---- connected or not ---------------------------------------------------- */

/* swift would only say in its log that this network is not one for its voice, and here that is wrong. */
sw_bool hk_v_login(void *audio)
{
    (void)audio;
    return 0;
}

/* The one way to its server, whoever calls it. */
void hk_v_connect(void *vc, const sw_str *id, const sw_str *password, const sw_str *callsign, const sw_str *client)
{
    (void)vc; (void)id; (void)password; (void)callsign; (void)client;
    oan_log("voice: swift's own connection is not made");
}

sw_bool hk_v_connected(const void *vc) { return oan_enabled() ? (sw_bool)(V.on != 0) : sw.v_connected(vc); }
sw_bool hk_v_alive(const void *vc) { return oan_enabled() ? (sw_bool)(V.on != 0) : sw.v_alive(vc); }

static const char *sentence(const oa_event *ev)
{
    if (ev->code == OA_VOICE_NONE)
        return "This network has no voice.";
    if (ev->code <= OA_VOICE_OFFLINE)
        return "";
    if (ev->text != NULL && ev->text[0] != '\0')
        return ev->text;
    switch (ev->code) {
    case OA_VOICE_ELSEWHERE: return "Another program has the voice of your account.";
    case OA_VOICE_LISTEN_ONLY: return "Voice: you can hear others. To speak, load a flight.";
    case OA_VOICE_MUTED: return "Voice: a supervisor has muted you.";
    case OA_VOICE_CUT: return "Voice: you transmitted for too long. Release the key.";
    default: return "Voice is on.";
    }
}

int sw_voice_event(const oa_event *ev)
{
    if (ev->type == OA_EV_VOICE) {
        static oa_voice_status st;
        static int32_t said = -1;
        const char *line = sentence(ev);
        memset(&st, 0, sizeof st);
        st.size = (uint32_t)sizeof st;
        oa_get_voice_status(K(), &st);
        oan_log("voice: state %d, %s", (int)ev->code, line);
        InterlockedExchange(&V.state, ev->code);
        if (!may_send(ev->code)) { /* here, since it can be over before the voice client's thread looks */
            InterlockedExchange(&V.away, 1);
            key_is_up();
        }
        look_at_state(0);
        sw_ui_voice(ev->code == OA_VOICE_NONE ? 0 : ev->code > OA_VOICE_NONE ? 1 : (int)st.offered, line);
        if (ev->code != said && (ev->code == OA_VOICE_NONE || ev->code == OA_VOICE_ELSEWHERE || ev->code >= OA_VOICE_MUTED))
            sw_say(ev->code == OA_VOICE_NONE ? SW_SAY_INFO : SW_SAY_WARNING, line);
        if (ev->code != OA_VOICE_OFFLINE) /* it comes between two of the same kind */
            said = ev->code;
        return 1;
    }
    return ev->type == OA_EV_TALK || ev->type == OA_EV_TRANSMIT || ev->type == OA_EV_VOICE_KEY ||
           ev->type == OA_EV_VOICE_DEVICES;
}

void sw_voice_start(void)
{
    oa_voice_config c;
    char err[200] = "";
    if (V.started)
        return;
    V.started = 1;
    memset(&c, 0, sizeof c);
    c.size = (uint32_t)sizeof c;
    c.mode = OA_VOICE_OPUS;
    c.receive = OA_RECEIVE_RENDERED;
    c.format = OA_SOUND_F32;
    c.settings_file = oan_get_settings()->voice_file;
    if (oa_voice_start(K(), &c, err, sizeof err) != 0) {
        oan_log("voice: does not start: %s", err);
        sw_ui_voice(0, "Voice does not work here: see the log file.");
        return;
    }
    if (V.effects_here)
        tell_effects();
    if ((V.pump = CreateThread(NULL, 0, pump, NULL, 0, NULL)) == NULL) {
        oan_log("voice: no thread");
        oa_voice_stop(K());
        sw_ui_voice(0, "Voice does not work here: see the log file.");
    }
}

void sw_voice_end(int client_there)
{
    InterlockedExchange(&V.state, OA_VOICE_STOPPED);
    if (client_there) {
        look_at_state(1);
        sw_ui_tones(1); /* also when its voice client is gone */
        sw_ui_voice_over();
    }
    if (V.pump != NULL) {
        OAN_TRY_ALWAYS { /* after a fault in the library this call ends here, and the rest still has to be done */
            oa_voice_stop(K());
        } OAN_END;
        if (WaitForSingleObject(V.pump, 2000) != WAIT_OBJECT_0)
            oan_log("voice: its thread does not end");
        CloseHandle(V.pump);
        V.pump = NULL;
        oan_log("voice: %ld frames received, %ld played, %ld not taken by swift in time; its buffer ran dry %ld times; %ld sent",
                (long)V.handed, (long)V.placed, (long)V.lost, (long)V.dry, (long)V.sent);
    }
}
