/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Voice on a real computer (see voicerun.h).
 *
 * Locks: ctl for a start or a stop, which can take as long as a sound driver;
 * the library's thread never takes it. dev for the pointers to the devices and
 * the settings, held for calls that do not wait. */
#include "adapter/voicerun.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adapter/files.h"
#include "audio/vthread.h"
#include "core/atomic.h"
#include "core/buf.h"
#include "core/log.h"
#include "core/thread.h"
#include "net/fs.h"
#include "net/loop.h"
#include "voice/bridge.h"
#include "voice/ring.h"

#define FILE_US 1000000u         /* the settings file is read this often */
#define FILE_AGAIN_US 100000u    /* at the start, when it cannot be read: again after this, */
#define FILE_TRIES 5             /* so often, before voice goes on without it; */
#define FILE_SLOW_US 10000000u   /* and so long, when the disk does not answer at all; the lock too */
#define MIC_KEEP_US 3000000u     /* the microphone after the last radio that transmits, */
#define GONE_KEEP_US 10000000u   /* and all devices after the connection */
#define LOOK_US 200000u          /* the devices' state */
#define LEARN_US 20000u
#define STOP_MS 300u             /* the end of a transmission may take this long */
#define RING 16384u              /* samples: a third of a second */
#define SILENT_US 100000u        /* a device that asks or gives nothing for so long stands still */
#define MARGIN_STEP 240u         /* 5 ms more in the ring after it ran dry */
#define MARGIN_MAX 1920u
#define LIST_MS 2000u

struct vrun {
    avoice *av;
    hub *h;
    void (*poke)(void *ud);
    void *ud;
    char state_dir[512];

    const vrun_test *test;

    mutex_t ctl;

    mutex_t dev;
    audio *a;
    ptt *p;
    int mode, client_ptt;
    char file[512];              /* the settings', "" none */
    avoice_settings set;
    int set_file;                /* it came from the file, not from the client */
    unsigned set_n, applied;     /* counts changes of set; which of them the devices have */
    /* A start of its own number, once its devices exist; 0 while there is no
     * voice. The library's thread reads the settings for this number, and touches
     * a device only if it is still the same afterwards: so no stream is opened
     * before the one the user chose is known. */
    unsigned run, runs;
    int learning;

    /* oa_voice_next */
    vwake *consumer;
    a32 inside;

    /* the voice thread and the callbacks */
    vthread *t;
    ptt *keys;                   /* p, for the voice thread */
    voice_pcm mic, headset;
    voice_bridge speaker;
    a32 gave, asked;             /* samples, by the callbacks */
    a32 block;                   /* the most the headset asked for at once */
    a32 dry;                     /* times the ring was too short */
    a32 one_output;
    uint32_t saw_gave, saw_asked, saw_dry, margin;
    uint64_t gave_at, asked_at, clock_at, mic_at, keys_at;
    int mic_still;               /* it gives nothing, and what it gave is forgotten */

    /* the library's thread */
    uint64_t file_at, look_at, learn_at;
    char *text;                  /* the file as it was read last */
    size_t ntext;
    int have_text;
    files_ask *reading;          /* the file, since asked_file */
    uint64_t asked_file;
    int known_file;              /* it was read, or was not written yet */
    int tries, no_file;          /* it cannot be read: how often in a row, and it was said */
    unsigned seen;               /* run, of the settings that were read */
    uint64_t tx_at, online_at;   /* a radio transmitted, there was a connection */
    int mic_on, out_on, spk_on, one; /* with dev held */
    unsigned lost;
    files_ask *locking;          /* somebody may have it: not known yet, */
    uint64_t asked_lock, now;    /* since then (0: since the next poll); the last poll */
    fs_lock *lock;
    char lock_path[640];
};

/* ---- one program for an account ------------------------------------------------------ */

typedef struct {
    char path[640];
    fs_lock *lock;               /* NULL: see busy */
    int busy;
} lock_job;

static void lock_run(void *job)
{
    lock_job *j = job;
    j->lock = fs_lock_take(j->path, &j->busy);
}

static void lock_drop(void *job) { fs_unlock(((lock_job *)job)->lock); }

static const files_kind lock_kind = {sizeof(lock_job), lock_run, lock_drop};

/* The sessions of this program: a file's lock does not tell them apart. */
static struct { char path[640]; } g_own[16];

static int own_slot(const char *path)
{
    size_t i;
    for (i = 0; i < sizeof g_own / sizeof g_own[0]; i++)
        if (strcmp(g_own[i].path, path) == 0)
            return (int)i;
    return -1;
}

static void let_lock_go(vrun *r)
{
    int i;
    if (r->lock_path[0] == '\0')
        return;
    files_ask_free(r->locking); /* and lets it go if it gets it after all */
    r->locking = NULL;
    fs_unlock(r->lock);
    r->lock = NULL;
    process_lock();
    if ((i = own_slot(r->lock_path)) >= 0)
        g_own[i].path[0] = '\0';
    process_unlock();
    r->lock_path[0] = '\0';
}

/* Beside the settings, which all programs of the user share; else in the state
 * directory. "" when there is neither: then nobody else can know. */
static void lock_file(vrun *r, uint32_t cid, char *out, size_t cap)
{
    char dir[512];
    buf b;
    mutex_lock(&r->dev);
    if (r->file[0] != '\0')
        fs_dirname(r->file, dir, sizeof dir);
    else
        memcpy(dir, r->state_dir, sizeof dir);
    mutex_unlock(&r->dev);
    out[0] = '\0';
    if (dir[0] == '\0')
        return;
    buf_init(&b, cap - 1u);
    buf_puts(&b, dir);
    buf_puts(&b, "/voice-");
    buf_put_u64(&b, cid);
    buf_puts(&b, ".lock");
    if (!b.err) {
        memcpy(out, b.p, b.len);
        out[b.len] = '\0';
    }
    buf_free(&b);
}

/* The file's lock was asked for: 1, 0 another program has it, -1 not yet, 2
 * nor for a long time: no reason to be silent until it is known. */
static int locked(vrun *r)
{
    lock_job *j = files_ask_done(r->locking);
    int busy;
    if (j == NULL)
        return r->asked_lock != 0 && r->now - r->asked_lock >= FILE_SLOW_US ? 2 : -1;
    r->lock = j->lock;
    j->lock = NULL;
    busy = r->lock == NULL && j->busy;
    files_ask_free(r->locking);
    r->locking = NULL;
    if (busy)
        let_lock_go(r);
    else if (r->lock == NULL) /* a folder that cannot be written to: no reason to be silent */
        log_warn("adapter: voice: cannot make %s", r->lock_path);
    return !busy;
}

static int own(void *ud, uint32_t cid, int take)
{
    vrun *r = ud;
    lock_job job;
    char path[sizeof r->lock_path];
    int busy = 0, i;
    if (take && r->locking != NULL)
        return locked(r);
    let_lock_go(r);
    if (!take)
        return 0;
    lock_file(r, cid, path, sizeof path);
    if (path[0] == '\0')
        return 1;
    process_lock();
    busy = own_slot(path) >= 0;
    i = busy ? -1 : own_slot("");
    if (i >= 0)
        memcpy(g_own[i].path, path, sizeof path);
    process_unlock();
    if (busy)
        return 0;
    memcpy(r->lock_path, path, sizeof path);
    memset(&job, 0, sizeof job);
    memcpy(job.path, path, sizeof job.path);
    r->asked_lock = 0;
    r->locking = files_ask_new(&lock_kind, &job, r->poke, r->ud);
    if (r->locking == NULL) {
        let_lock_go(r);
        return 0; /* asked for again */
    }
    return -1;
}

/* ---- callbacks --------------------------------------------------------------------------- */

static void on_capture(void *ud, const float *pcm, size_t n)
{
    vrun *r = ud;
    (void)voice_pcm_write(&r->mic, pcm, n);
    (void)a32_add(&r->gave, (uint32_t)n);
    vthread_wake(r->t);
}

static void on_play(void *ud, audio_stream out, float *pcm, size_t n)
{
    vrun *r = ud;
    if (out == AUDIO_SPEAKER) {
        voice_bridge_mix(&r->speaker, pcm, n, 1.0f);
        return;
    }
    if (voice_pcm_read(&r->headset, pcm, n) < n)
        (void)a32_add(&r->dry, 1u);
    if (n > a32_load(&r->block))
        a32_store(&r->block, (uint32_t)n);
    (void)a32_add(&r->asked, (uint32_t)n);
    vthread_wake(r->t);
}

static void on_notify(void *ud)
{
    vrun *r = ud;
    r->poke(r->ud);
}

/* ---- the voice thread ------------------------------------------------------------------------ */

static void take_microphone(vrun *r, uint64_t now)
{
    float x[OA_SOUND_SAMPLES];
    uint32_t gave = a32_load(&r->gave);
    size_t n;
    if (gave != r->saw_gave) {
        r->saw_gave = gave;
        r->gave_at = r->mic_at = now;
        r->mic_still = 0;
    }
    while ((n = voice_pcm_read(&r->mic, x, OA_SOUND_SAMPLES)) > 0)
        avoice_capture(r->av, x, n, now);
    /* The microphone went away in the middle of a transmission: silence, so
     * that it goes on, and ends with the key. */
    if (now - r->gave_at < SILENT_US)
        return;
    if (!avoice_talking(r->av)) {
        r->mic_at = now;
        if (!r->mic_still)
            avoice_capture_gap(r->av);
        r->mic_still = 1;
        return;
    }
    memset(x, 0, sizeof x);
    for (; now - r->mic_at >= 20000u; r->mic_at += 20000u)
        avoice_capture(r->av, x, OA_SOUND_SAMPLES, now);
}

/* n samples from the engine to where they are heard. */
static void play(vrun *r, size_t n, int headset, uint64_t now)
{
    float hs[OA_SOUND_SAMPLES], sp[OA_SOUND_SAMPLES];
    if (a32_load(&r->one_output) != 0) {
        avoice_play(r->av, hs, NULL, n, now);
    } else {
        avoice_play(r->av, hs, sp, n, now);
        voice_bridge_write(&r->speaker, sp, n);
    }
    if (headset)
        (void)voice_pcm_write(&r->headset, hs, n);
}

static void fill_headset(vrun *r, uint64_t now)
{
    uint32_t asked = a32_load(&r->asked), dry = a32_load(&r->dry);
    size_t want, have, n;
    if (asked != r->saw_asked) {
        if (now - r->asked_at >= SILENT_US) {
            dry = a32_load(&r->dry); /* it begins: of course nothing was there */
            r->saw_dry = dry;
            r->margin = 0;
        }
        r->saw_asked = asked;
        r->asked_at = r->clock_at = now;
    }
    if (now - r->asked_at < SILENT_US) {
        if (dry != r->saw_dry) {
            r->saw_dry = dry;
            r->margin = r->margin < MARGIN_MAX ? r->margin + MARGIN_STEP : r->margin;
        }
        want = a32_load(&r->block) + r->margin;
        have = voice_pcm_ready(&r->headset);
        for (; have < want; have += n) {
            n = want - have < OA_SOUND_SAMPLES ? want - have : OA_SOUND_SAMPLES;
            play(r, n, 1, now);
        }
        return;
    }
    /* No headset: time goes on all the same, for the speaker and for who is
     * told to be heard. */
    if (now - r->clock_at > 1000000u)
        r->clock_at = now;
    for (; now - r->clock_at >= 10000u; r->clock_at += 10000u)
        play(r, 480, 0, now);
}

static uint64_t step(void *ud, uint64_t now, int woken)
{
    vrun *r = ud;
    (void)woken;
    if (r->keys != NULL && now >= r->keys_at) {
        ptt_state st;
        ptt_poll(r->keys, now, &st);
        avoice_keys(r->av, st.selected ? VOICE_PTT_ALL : st.radios);
        r->keys_at = now + PTT_POLL_US;
    }
    if (r->mode == OA_VOICE_DEVICES) {
        take_microphone(r, now);
        fill_headset(r, now);
    }
    return now + PTT_POLL_US;
}

/* ---- the settings file ---------------------------------------------------------------------------- */

/* run: of the start whose file they are from, 0: the client's own call. Those
 * of a start that is over are not taken. */
static int take_settings(vrun *r, const avoice_settings *s, unsigned run)
{
    int good;
    mutex_lock(&r->dev);
    good = run == 0 || run == r->run;
    if (good) {
        r->set = *s;
        r->set_file = run != 0;
        r->set_n++;
        avoice_set(r->av, s);
    }
    mutex_unlock(&r->dev);
    return good;
}

/* The file is read on the threads of files.h. */
typedef struct {
    char path[512];
    char *text;                  /* what it has; NULL: see bad */
    size_t n;
    int bad;                     /* it cannot be read; else it was not written yet */
} conf_job;

/* The folder of a file that is not there. */
static int folder_there(const char *path)
{
    char dir[512];
    FILE *f;
    fs_dirname(path, dir, sizeof dir);
    f = file_open(dir, "rb"); /* a folder: opened, or refused for being one */
    if (f != NULL)
        fclose(f);
    return f != NULL || errno != ENOENT;
}

/* One that is not there although its folder is was not written yet: that is no
 * failure, the user has the defaults. */
static void conf_read(void *job)
{
    conf_job *j = job;
    FILE *f = file_open(j->path, "rb");
    if (f == NULL) {
        j->bad = errno != ENOENT || !folder_there(j->path);
        return;
    }
    j->text = malloc(VOICE_CONF_MAX);
    j->n = j->text != NULL ? fread(j->text, 1, VOICE_CONF_MAX, f) : 0u;
    j->bad = j->text == NULL || j->n == VOICE_CONF_MAX || ferror(f);
    fclose(f);
    if (j->bad) {
        free(j->text);
        j->text = NULL;
    }
}

static void conf_drop(void *job) { free(((conf_job *)job)->text); }

static const files_kind conf_kind = {sizeof(conf_job), conf_read, conf_drop};

/* Take it if it is new. */
static void take_file(vrun *r, conf_job *j, unsigned run)
{
    char note[VOICE_CONF_NOTE_MAX];
    voice_conf *c;
    avoice_settings s;
    if (j->text == NULL || (r->have_text && j->n == r->ntext && memcmp(j->text, r->text, j->n) == 0) ||
        (c = malloc(sizeof *c)) == NULL)
        return;
    if (voice_conf_parse(c, j->text, j->n, note, sizeof note) > 0)
        log_warn("adapter: voice settings: %s", note);
    avoice_settings_conf(c, &s);
    free(c);
    free(r->text);
    r->text = j->text;
    r->ntext = j->n;
    j->text = NULL;
    r->have_text = take_settings(r, &s, run);
}

/* The settings cannot be read: voice goes on with what it has, and says so. */
static void without_file(vrun *r, const char *path)
{
    r->no_file = 1;
    log_warn("adapter: voice: cannot read the settings in %s: voice goes on with the defaults", path);
}

/* Look at the file when it is time to. 1: go on, 0: not yet, no device may be
 * touched: the user's own microphone comes before the computer's, and a file
 * that cannot be read now may be a moment later. */
static int look_at_file(vrun *r, unsigned run, uint64_t now)
{
    conf_job *j;
    if (r->reading == NULL && now >= r->file_at) {
        conf_job job;
        memset(&job, 0, sizeof job);
        mutex_lock(&r->dev);
        memcpy(job.path, r->file, sizeof job.path);
        mutex_unlock(&r->dev);
        if (job.path[0] == '\0') { /* none was named: there is nothing to wait for */
            r->known_file = 1;
            r->file_at = now + FILE_US;
            return 1;
        }
        r->reading = files_ask_new(&conf_kind, &job, r->poke, r->ud);
        r->asked_file = now;
        if (r->reading == NULL) /* out of memory */
            r->file_at = now + FILE_AGAIN_US;
    }
    if (r->reading != NULL && (j = files_ask_done(r->reading)) != NULL) {
        int bad = j->bad;
        take_file(r, j, run);
        r->file_at = now + FILE_US;
        if (!bad || r->have_text) {
            if (r->no_file)
                log_info("adapter: voice: the settings can be read again");
            r->no_file = r->tries = 0;
            r->known_file = 1;
        } else if (!r->no_file && ++r->tries > FILE_TRIES) {
            without_file(r, j->path);
        } else if (!r->no_file) {
            r->file_at = now + FILE_AGAIN_US;
        }
        files_ask_free(r->reading);
        r->reading = NULL;
    } else if (r->reading != NULL && !r->known_file && !r->no_file && now - r->asked_file >= FILE_SLOW_US) {
        without_file(r, "a file on a disk that does not answer");
    }
    return r->known_file || r->no_file;
}

/* ---- start and stop ------------------------------------------------------------------------------ */

static void on_frames(void *ud)
{
    vrun *r = ud;
    if (r->consumer != NULL)
        vwake_signal(r->consumer);
}

vrun *vrun_new(hub *h, void (*poke)(void *ud), void *ud, const char *state_dir)
{
    vrun *r = calloc(1, sizeof *r);
    avoice_config c;
    if (r == NULL)
        return NULL;
    r->h = h;
    r->poke = poke;
    r->ud = ud;
    if (state_dir != NULL && strlen(state_dir) < sizeof r->state_dir)
        memcpy(r->state_dir, state_dir, strlen(state_dir));
    memset(&c, 0, sizeof c);
    c.h = h;
    c.poke = on_notify;
    c.frames = on_frames;
    c.own = own;
    c.ud = r;
    r->consumer = vwake_new(1);
    r->av = r->consumer != NULL ? avoice_new(&c) : NULL;
    if (r->av == NULL) {
        vwake_free(r->consumer);
        free(r);
        return NULL;
    }
    mutex_init(&r->ctl);
    mutex_init(&r->dev);
    files_use();
    return r;
}

void vrun_free(vrun *r)
{
    if (r == NULL)
        return;
    vrun_stop(r);
    let_lock_go(r);
    files_ask_free(r->reading);
    files_release();
    avoice_free(r->av);
    vwake_free(r->consumer);
    mutex_destroy(&r->ctl);
    mutex_destroy(&r->dev);
    free(r->text);
    free(r);
}

avoice *vrun_voice(vrun *r) { return r->av; }

/* The devices, the keys and the thread are gone when this returns. */
static void close_devices(vrun *r)
{
    audio *a;
    ptt *p;
    mutex_lock(&r->dev);
    a = r->a;
    p = r->p;
    r->a = NULL;
    r->p = NULL;
    r->learning = 0;
    r->mic_on = r->out_on = r->spk_on = 0;
    r->run = 0;
    mutex_unlock(&r->dev);
    audio_free(a); /* no callback after this */
    if (r->t != NULL)
        vthread_stop(r->t);
    r->t = NULL;
    r->keys = NULL;
    ptt_free(p);
    voice_pcm_free(&r->mic);
    voice_pcm_free(&r->headset);
    voice_bridge_free(&r->speaker);
}

/* OPENFSD_VOICE_TEST=1, for tests: "null" and "file:PATH" are the devices there
 * are, and "" is "null". The computer's own cannot be opened then, whatever is
 * asked for: a test never listens to a room. */
static void config_devices(audio_config *c)
{
    const char *v = getenv("OPENFSD_VOICE_TEST");
    memset(c, 0, sizeof *c);
    if (v != NULL && strcmp(v, "1") == 0) {
        audio_no_devices();
        c->backend = &audio_backend_null;
        c->test_devices = 1;
    }
}

void vrun_set_test(vrun *r, const vrun_test *t) { r->test = t; }

static void at(const vrun *r, int where)
{
    if (r->test != NULL && r->test->at != NULL)
        r->test->at(r->test->ud, where);
}

static const char *open_devices(vrun *r)
{
    vthread_config tc;
    audio_config ac;
    ptt_config pc;
    audio *a = NULL;
    int devices = r->mode == OA_VOICE_DEVICES, keys = !r->client_ptt && ptt_system != NULL;
    if (devices && (voice_pcm_init(&r->mic, RING) != 0 || voice_pcm_init(&r->headset, RING) != 0 ||
                    voice_bridge_init(&r->speaker) != 0))
        return "out of memory";
    if (keys) {
        memset(&pc, 0, sizeof pc);
        pc.source = ptt_system;
        r->keys = ptt_new(&pc);
        if (r->keys == NULL)
            return "out of memory";
        r->p = r->keys;
    }
    if (!devices && !keys)
        return NULL;
    a32_store(&r->gave, 0);
    a32_store(&r->asked, 0);
    a32_store(&r->block, 0);
    a32_store(&r->dry, 0);
    r->saw_gave = r->saw_asked = r->saw_dry = r->margin = 0;
    r->gave_at = r->asked_at = r->keys_at = 0;
    r->mic_still = 0;
    r->clock_at = r->mic_at = (uint64_t)loop_now_us();
    memset(&tc, 0, sizeof tc);
    tc.step = step;
    tc.ud = r;
    r->t = vthread_start(&tc);
    if (r->t == NULL)
        return "cannot start a thread";
    if (devices) {
        config_devices(&ac);
        if (r->test != NULL && r->test->backend != NULL) {
            ac.backend = r->test->backend;
            ac.backend_arg = r->test->backend_arg;
        }
        ac.capture = on_capture;
        ac.play = on_play;
        ac.notify = on_notify;
        ac.ud = r;
        a = audio_new(&ac);
        if (a == NULL)
            return "cannot start the sound system";
        r->a = a; /* nobody looks before run is set */
    }
    return NULL;
}

static void put_text(char *out, size_t cap, const char *text)
{
    size_t n = strlen(text);
    if (out == NULL || cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memcpy(out, text, n);
    out[n] = '\0';
}

int vrun_start(vrun *r, const oa_voice_config *in, char *err, size_t cap)
{
    oa_voice_config c;
    const char *why;
    put_text(err, cap, "");
    memset(&c, 0, sizeof c);
    if (in != NULL)
        memcpy(&c, in, in->size == 0 || in->size > sizeof c ? sizeof c : in->size);
    mutex_lock(&r->ctl);
    why = avoice_open(r->av, in);
    if (why == NULL) {
        if (c.settings_file != NULL && strlen(c.settings_file) >= sizeof r->file)
            why = "voice: the path of the settings file is too long";
        mutex_lock(&r->dev);
        memset(r->file, 0, sizeof r->file);
        if (why == NULL && c.settings_file != NULL)
            memcpy(r->file, c.settings_file, strlen(c.settings_file));
        if (r->set_file) /* of a start before: this one's file is read first */
            memset(&r->set, 0, sizeof r->set);
        r->mode = c.mode;
        r->client_ptt = c.client_ptt;
        mutex_unlock(&r->dev);
        at(r, VRUN_AT_OPEN);
        if (why == NULL && c.mode != OA_VOICE_OPUS)
            why = open_devices(r);
        at(r, VRUN_AT_DEVICES);
        mutex_lock(&r->dev);
        if (why == NULL) {
            r->applied = r->set_n - 1u; /* these devices were told nothing */
            r->run = ++r->runs != 0 ? r->runs : ++r->runs;
        }
        mutex_unlock(&r->dev);
        if (why != NULL) {
            close_devices(r);
            avoice_close(r->av);
        }
    }
    mutex_unlock(&r->ctl);
    if (why != NULL) {
        put_text(err, cap, why);
        return -1;
    }
    r->poke(r->ud);
    return 0;
}

void vrun_stop(vrun *r)
{
    unsigned ms;
    mutex_lock(&r->ctl);
    if (avoice_is_open(r->av)) {
        avoice_finish(r->av);
        for (ms = 0; ms < STOP_MS && !avoice_quiet(r->av); ms += 5u)
            thread_sleep_ms(5);
        close_devices(r);
        avoice_shut(r->av);
        while (a32_add(&r->inside, 0u) != 0) {
            vwake_signal(r->consumer);
            thread_sleep_ms(1);
        }
        avoice_close(r->av);
        r->poke(r->ud); /* the lock and the radios go */
    }
    mutex_unlock(&r->ctl);
}

int vrun_next(vrun *r, oa_voice_frame *out, int timeout_ms)
{
    uint64_t now = (uint64_t)loop_now_us(), end = now + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000u, due;
    int got;
    (void)a32_add(&r->inside, 1u);
    for (;;) {
        got = avoice_next(r->av, out, now, &due);
        if (got != 0 || now >= end)
            break;
        (void)vwake_wait(r->consumer, due < end ? due : end);
        now = (uint64_t)loop_now_us();
    }
    (void)a32_add(&r->inside, (uint32_t)-1);
    return got;
}

int vrun_set(vrun *r, const oa_voice_settings *in)
{
    avoice_settings s;
    if (avoice_settings_abi(in, &s) != 0)
        return -1;
    (void)take_settings(r, &s, 0);
    r->poke(r->ud);
    return 0;
}

static void tell(vrun *r, int type, int code, const char *text, const char *name)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.text = text;
    ev.msg.name = name;
    hub_voice(r->h, &ev);
}

void vrun_learn(vrun *r, int on)
{
    int none;
    mutex_lock(&r->dev);
    none = on && (r->run == 0 || r->p == NULL);
    if (r->run != 0 && r->p != NULL) {
        ptt_learn(r->p, on);
        r->learning |= on != 0;
    }
    mutex_unlock(&r->dev);
    if (none) /* keys cannot be read here */
        tell(r, OA_EV_VOICE_KEY, 0, "", "");
    r->poke(r->ud);
}

/* A look of its own: whoever has the devices open is not disturbed. */
size_t vrun_devices(oa_audio_device *out, size_t cap)
{
    audio_config c;
    audio_devinfo *d = calloc(AUDIO_LIST_MAX, sizeof *d);
    size_t n = 0, i;
    audio *a;
    config_devices(&c);
    a = d != NULL ? audio_new(&c) : NULL;
    if (a != NULL)
        n = audio_list(a, d, AUDIO_LIST_MAX, LIST_MS);
    audio_free(a);
    for (i = 0; i < n && i < cap && out != NULL; i++) {
        memset(&out[i], 0, sizeof out[i]);
        memcpy(out[i].id, d[i].id, sizeof out[i].id);
        memcpy(out[i].name, d[i].name, sizeof out[i].name);
        out[i].input = d[i].input;
        out[i].is_default = d[i].is_default;
    }
    free(d);
    return n;
}

/* ---- the library's thread ---------------------------------------------------------------------------- */

static int one_output(const avoice_settings *s) { return strcmp(s->dev[AUDIO_HEADSET], s->dev[AUDIO_SPEAKER]) == 0; }

/* dev is held. */
static void set_devices(vrun *r)
{
    static const audio_stream all[] = {AUDIO_INPUT, AUDIO_HEADSET, AUDIO_SPEAKER};
    size_t i;
    if (r->set_n == r->applied)
        return;
    r->applied = r->set_n;
    r->one = one_output(&r->set);
    if (r->p != NULL)
        (void)ptt_bind(r->p, r->set.ptt, r->set.nptt);
    if (r->a == NULL)
        return;
    a32_store(&r->one_output, (uint32_t)r->one);
    audio_set_latency(r->a, (audio_latency)r->set.latency);
    for (i = 0; i < 3; i++)
        (void)audio_select(r->a, all[i], r->set.dev[all[i]]);
}

/* dev is held. The rule of adapter.h: the microphone is open while the session
 * is connected and has voice and a radio transmits, or while the user tests it;
 * headset and speaker without the radio. What is open stays so for a moment
 * after its reason went, so that another frequency, the other radio or a short
 * loss of the connection does not close and open it. No voice: at once. */
static void use_devices(vrun *r, const avoice_needs *n, uint64_t now)
{
    int mic = 0, out = 0, spk;
    if (r->a == NULL) {
        r->mic_on = r->out_on = r->spk_on = 0;
        return;
    }
    if (n->tx)
        r->tx_at = now;
    if (n->online)
        r->online_at = now;
    if (n->live) {
        int gone = !n->online, soon = now - r->online_at < GONE_KEEP_US;
        out = !gone || (r->out_on && soon);
        mic = r->mic_on ? (!gone || soon) && now - r->tx_at < MIC_KEEP_US : !gone && n->tx;
    }
    mic |= n->test;
    out |= n->test;
    spk = out && !r->one;
    if (mic != r->mic_on)
        audio_use(r->a, AUDIO_INPUT, mic);
    if (out != r->out_on)
        audio_use(r->a, AUDIO_HEADSET, out);
    if (spk != r->spk_on)
        audio_use(r->a, AUDIO_SPEAKER, spk);
    r->mic_on = mic;
    r->out_on = out;
    r->spk_on = spk;
}

/* dev is held. What is wrong with the devices in use. */
static void look(vrun *r)
{
    static const int flag[AUDIO_STREAMS] = {OA_VOICE_NO_MIC, OA_VOICE_NO_HEADSET, OA_VOICE_NO_SPEAKER};
    audio_status st[AUDIO_STREAMS];
    const char *name[AUDIO_STREAMS], *text = "";
    int i, problems = r->no_file ? OA_VOICE_NO_SETTINGS : 0;
    if (r->no_file)
        text = r->mode == OA_VOICE_DEVICES ? "Your voice settings cannot be read: voice uses the computer's default "
                                             "microphone and headset, and there is no push-to-talk key"
                                           : "Your voice settings cannot be read: voice uses the default settings";
    if (r->a == NULL) { /* the other modes: there is nothing else to look at */
        static const char *const none[AUDIO_STREAMS] = {"", "", ""};
        avoice_devices(r->av, problems, text, none);
        return;
    }
    for (i = 0; i < (int)AUDIO_STREAMS; i++) {
        int in_use = i == (int)AUDIO_INPUT ? r->mic_on : i == (int)AUDIO_HEADSET ? r->out_on : r->spk_on, bad = 0;
        audio_get_status(r->a, (audio_stream)i, &st[i]);
        name[i] = st[i].name;
        if (!in_use)
            continue;
        if (st[i].state == AUDIO_MISSING || st[i].state == AUDIO_FAILED)
            bad = flag[i];
        else if (i == (int)AUDIO_INPUT && st[i].silent)
            bad = OA_VOICE_NO_SOUND_IN;
        if (bad != 0 && text[0] == '\0')
            text = st[i].text;
        problems |= bad;
    }
    if (r->one)
        name[AUDIO_SPEAKER] = name[AUDIO_HEADSET];
    avoice_devices(r->av, problems, text, name);
}

uint64_t vrun_poll(vrun *r, uint64_t now)
{
    avoice_needs need;
    ptt_binding key;
    char text[PTT_TEXT_MAX], label[PTT_TEXT_MAX];
    int listed = 0, learned = 0, news = 0, no_file;
    uint64_t next = now + 1000000u;
    unsigned run;
    r->now = now;
    if (r->asked_lock == 0)
        r->asked_lock = now;
    mutex_lock(&r->dev);
    run = r->run;
    mutex_unlock(&r->dev);
    if (run == 0)
        return next;
    if (run != r->seen) {
        r->seen = run;
        r->file_at = r->look_at = 0;
        r->have_text = r->known_file = r->no_file = r->tries = 0;
        files_ask_free(r->reading); /* for the one before */
        r->reading = NULL;
    }
    no_file = r->no_file;
    if (!look_at_file(r, run, now))
        return now + LOOK_US < r->file_at || r->reading != NULL ? now + LOOK_US : r->file_at;
    news = no_file != r->no_file;
    at(r, VRUN_AT_CHOSEN);
    mutex_lock(&r->dev);
    if (r->run != run) { /* stopped meanwhile, and maybe started anew */
        mutex_unlock(&r->dev);
        return now;
    }
    avoice_get_needs(r->av, &need);
    set_devices(r);
    use_devices(r, &need, now);
    if (r->p != NULL && need.lost != r->lost)
        ptt_release(r->p);
    r->lost = need.lost;
    if (r->a != NULL) {
        audio_event ev;
        while (audio_next_event(r->a, &ev)) {
            news = 1;
            listed |= ev.type == AUDIO_EV_LIST;
            if (ev.text[0] != '\0')
                log_info("adapter: voice: %s", ev.text);
        }
        if (news || now >= r->look_at) {
            r->look_at = now + LOOK_US;
            look(r);
        }
        next = r->look_at;
    } else if (news) {
        look(r);
    }
    if (r->p != NULL && r->learning) {
        int got = ptt_learned(r->p, &key);
        next = now + LEARN_US;
        if (got != 0) {
            r->learning = 0;
            learned = got > 0 && ptt_format(&key, text, sizeof text) > 0 && ptt_label(r->p, &key, label, sizeof label) > 0
                          ? 1
                          : -1;
        }
    }
    mutex_unlock(&r->dev);
    if (no_file != r->no_file)
        r->poke(r->ud); /* the client hears of it now */
    if (listed)
        tell(r, OA_EV_VOICE_DEVICES, 0, "", "");
    if (learned != 0)
        tell(r, OA_EV_VOICE_KEY, learned > 0, learned > 0 ? text : "", learned > 0 ? label : "");
    return next < r->file_at || r->reading != NULL ? next : r->file_at;
}
