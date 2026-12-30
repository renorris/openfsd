/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The oa_* functions (see adapter.h): the library's thread, its event loop
 * and sockets, and the state directory, around the hub and the session core. */
#include "adapter/adapter.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "adapter/convert.h"
#include "adapter/core.h"
#include "adapter/files.h"
#include "adapter/hub.h"
#include "adapter/sbxhelp.h"
#include "adapter/state.h"
#include "adapter/voicerun.h"
#include "core/atomic.h"
#include "core/buf.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "net/loop.h"
#include "net/sock.h"
#include "sweatbox/cmd.h"
#include "text/adapter.h"
#include "transport/driver.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define MAX_V2C 4u
#define LOGOFF_US 400000u   /* oa_free waits this long for the server to take the logoff */
#define HOLD_MAX_S 86400

/* The rules under "ABI" in adapter.h: these two never grow, and the message
 * stays the last thing in an event. */
typedef char abi_matches[OA_ABI == 2 && sizeof(oa_pose) == 192 && sizeof(oa_peer) == 248 &&
                                 offsetof(oa_event, msg) + sizeof(oa_msg) == sizeof(oa_event)
                             ? 1
                             : -1];

struct oa {
    oa_config cfg;             /* the callbacks; its strings are not kept */
    hub *h;
    loop *lp;
    acore *core;
    sock_t wake[2];
    vrun *vr;
    a32 voice_poked;
    thread_t thr;
    int threaded;
    mutex_t mu;
    int stop;
    /* the library's thread */
    v2c *v2[MAX_V2C];
    size_t nv2;
    astate st;
    int have_state;
};

/* The log lines of the process go to the oldest adapter with a callback. The
 * list has a lock of its own: code under process_lock logs. */
#define MAX_LOGS 8u
static oa *g_logs[MAX_LOGS];
static size_t g_nlogs;

/* The caller may be older or newer than this library: only fields that this
 * OA_ABI began with are written here (later ones default to 0), and not the
 * size and the ABI, which are the caller's to say. The macro of this name in
 * adapter.h does that. */
void (oa_config_init)(oa_config *cfg)
{
    cfg->size = cfg->abi = 0;
    cfg->p2p = OA_P2P_UNSET;
    cfg->hold_s = 60;
    cfg->log_level = OA_LOG_INFO;
}

const char *oa_version(void) { return "openfsd-adapter " OPENFSD_VERSION; }

static void set_err(char *err, size_t cap, const char *msg)
{
    if (err != NULL && cap > 0)
        conv_clean(err, cap, msg); /* cut where a character ends */
}

/* Who reads this has files of two builds in one folder. */
static void refuse_abi(uint32_t theirs, char *err, size_t cap)
{
    char text[512];
    (void)text_snprintf(text, sizeof text, T(adapter_setup_versions), (unsigned)OA_ABI, (unsigned)theirs);
    set_err(err, cap, text);
}

static void log_to_client(void *ud, log_level lvl, const char *line)
{
    (void)ud;
    process_log_lock();
    if (g_nlogs > 0)
        g_logs[0]->cfg.log(g_logs[0]->cfg.ud, (int32_t)lvl, line);
    process_log_unlock();
}

static void log_add(oa *k)
{
    process_log_lock();
    if (g_nlogs < MAX_LOGS) {
        g_logs[g_nlogs++] = k;
        if (g_nlogs == 1)
            log_set_sink(log_to_client, NULL);
    }
    process_log_unlock();
}

static void log_remove(const oa *k)
{
    size_t i;
    process_log_lock();
    for (i = 0; i < g_nlogs && g_logs[i] != k; i++) {
    }
    if (i < g_nlogs) {
        for (g_nlogs--; i < g_nlogs; i++)
            g_logs[i] = g_logs[i + 1u];
        if (g_nlogs == 0)
            log_set_sink(NULL, NULL);
    }
    process_log_unlock();
}

/* ---- the core's hooks (the library's thread) ------------------------------------- */

static int v2_created(void *ud, v2c *c)
{
    oa *k = ud;
    if (k->nv2 == MAX_V2C || v2c_attach(c, k->lp) != 0) {
        log_error(TE(adapter_log_no_udp));
        return -1;
    }
    k->v2[k->nv2++] = c;
    return 0;
}

static void v2_freeing(void *ud, v2c *c)
{
    oa *k = ud;
    size_t i;
    for (i = 0; i < k->nv2; i++)
        if (k->v2[i] == c) {
            k->v2[i] = k->v2[--k->nv2];
            return;
        }
}

/* Several adapters may share a state directory (a controller client's ATIS is
 * a session of its own): read it again before each use, and keep one resume
 * file per role and callsign.
 *
 * This thread waits for the disk only to read, at a login, when there is no
 * session yet. Everything else goes to files.h, and what still waits there
 * comes before what the disk has. */
static void reload(oa *k)
{
    char dir[sizeof k->st.dir]; /* astate_load clears the struct first */
    memcpy(dir, k->st.dir, sizeof dir);
    (void)astate_load(&k->st, dir);
}

/* The device key is registered for this account here, or not any more. */
typedef struct {
    char dir[sizeof ((astate *)0)->dir], network[65];
    uint32_t cid;
    int registered;
} reg_job;

static void reg_key(const reg_job *j, char *out, size_t cap)
{
    buf b;
    buf_init(&b, cap - 1u);
    buf_puts(&b, j->dir);
    buf_puts(&b, "/link.conf ");
    buf_puts(&b, j->network);
    buf_putc(&b, ' ');
    buf_put_u64(&b, j->cid);
    if (b.len > 0)
        memcpy(out, b.p, b.len);
    out[b.len] = '\0';
    buf_free(&b);
}

static void reg_of(const oa *k, const char *network, uint32_t cid, int registered, reg_job *j)
{
    memset(j, 0, sizeof *j);
    memcpy(j->dir, k->st.dir, sizeof j->dir);
    set_err(j->network, sizeof j->network, network);
    j->cid = cid;
    j->registered = registered;
}

static void reg_save(const char *key, const void *data, size_t n)
{
    reg_job j;
    astate *s = malloc(sizeof *s);
    (void)key;
    if (s == NULL || n != sizeof j) {
        free(s);
        return;
    }
    memcpy(&j, data, sizeof j);
    files_lock();
    if (astate_load(s, j.dir) == 0)
        astate_remember(s, j.network, j.cid, j.registered);
    files_unlock();
    free(s);
}

static int dev_registered(void *ud, const char *network, uint32_t cid)
{
    oa *k = ud;
    char key[700];
    reg_job j;
    size_t n;
    reg_of(k, network, cid, 0, &j);
    reg_key(&j, key, sizeof key);
    if (files_waiting(key, &j, sizeof j, &n) && n == sizeof j)
        return j.registered;
    reload(k);
    return astate_device_registered(&k->st, network, cid);
}

static void dev_remember(void *ud, const char *network, uint32_t cid, int registered)
{
    char key[700];
    reg_job j;
    reg_of(ud, network, cid, registered, &j);
    reg_key(&j, key, sizeof key);
    files_put(key, reg_save, &j, sizeof j);
}

static int resume_path(oa *k, int role, const char *callsign, char *out, size_t cap)
{
    static const char *const roles[] = {"", "pilot", "atc", "observer"};
    buf b;
    int r;
    buf_init(&b, 64);
    buf_puts(&b, "resume-");
    buf_puts(&b, roles[role]);
    buf_putc(&b, '-');
    buf_puts(&b, callsign);
    buf_puts(&b, ".state");
    buf_putc(&b, '\0');
    r = b.err ? -1 : astate_path(&k->st, b.p, out, cap);
    buf_free(&b);
    return r;
}

static void resume_put(const char *path, const void *text, size_t n) { astate_resume_put(path, text, n); }

static void resume_save(void *ud, int role, const char *callsign, const astate_resume *r)
{
    char path[640], text[ASTATE_RESUME_MAX];
    int n = r != NULL ? astate_resume_format(r, text, sizeof text) : 0;
    if (n >= 0 && resume_path(ud, role, callsign, path, sizeof path) == 0)
        files_put(path, resume_put, text, (size_t)n);
    crypto_wipe_mem(text, sizeof text);
}

static int resume_load(void *ud, int role, const char *callsign, astate_resume *out)
{
    char path[640], text[ASTATE_RESUME_MAX];
    long long now = (long long)time(NULL);
    size_t n = 0;
    int r;
    if (resume_path(ud, role, callsign, path, sizeof path) != 0)
        return 0;
    if (files_waiting(path, text, sizeof text, &n))
        r = n > 0 ? astate_resume_valid(text, n, now, out) : 0; /* n 0: it is about to be deleted */
    else
        r = astate_resume_read(path, now, out);
    crypto_wipe_mem(text, sizeof text);
    if (r < 0)
        files_put(path, resume_put, "", 0);
    return r > 0;
}

/* ---- the thread --------------------------------------------------------------------- */

/* From any thread, with the hub's mutex held: a call waits. */
static void poke(void *ud)
{
    oa *k = ud;
    (void)sock_send(k->wake[1], "w", 1);
}

/* The same for voice: from any thread, sound callbacks too, and no mutex. */
static void voice_poke(void *ud)
{
    oa *k = ud;
    if (a32_swap(&k->voice_poked, 1u) == 0)
        (void)sock_send(k->wake[1], "v", 1);
}

static void on_wake(loop *l, sock_t s, unsigned events, void *ud)
{
    char tmp[64];
    (void)l;
    (void)events;
    (void)ud;
    while (sock_recv(s, tmp, sizeof tmp) > 0) {
    }
}

static void service(oa *k)
{
    size_t i;
    for (i = 0; i < k->nv2; i++)
        v2c_service(k->v2[i]);
}

static int stopping(oa *k)
{
    int r;
    mutex_lock(&k->mu);
    r = k->stop;
    mutex_unlock(&k->mu);
    return r;
}

/* One pass: wait (until next at most), then everything that is due. */
static uint64_t pass(oa *k, uint64_t next)
{
    uint64_t now = tp_driver_now(), wait = next > now ? (next - now + 999u) / 1000u : 0u, voice;
    int t = wait > 1000u ? 1000 : (int)wait;
    size_t i;
    for (i = 0; i < k->nv2; i++)
        t = v2c_timeout_ms(k->v2[i], t);
    (void)loop_run_once(k->lp, t);
    (void)a32_swap(&k->voice_poked, 0u); /* before looking: what comes from now on wakes again */
    service(k);
    next = acore_poll(k->core, tp_driver_now());
    voice = vrun_poll(k->vr, tp_driver_now());
    service(k);
    return voice < next ? voice : next;
}

static void run(void *arg)
{
    oa *k = arg;
    uint64_t next = 0, end;
    while (!stopping(k)) {
        next = pass(k, next);
        if (hub_wake_due(k->h, tp_driver_now()) && k->cfg.wake)
            k->cfg.wake(k->cfg.ud);
    }
    /* Log off, and stay until the server has it (or a moment), and the home
     * router has taken back the port it forwards. */
    acore_logoff(k->core, tp_driver_now());
    service(k);
    end = tp_driver_now() + LOGOFF_US;
    while (k->nv2 > 0 && tp_driver_now() < end) {
        tp_conn_stats cs;
        size_t i, busy = 0;
        for (i = 0; i < k->nv2; i++)
            busy += (v2c_conn_stats(k->v2[i], &cs) == 0 && cs.bytes_in_flight > 0) || v2c_finishing(k->v2[i]);
        if (busy == 0)
            break;
        (void)pass(k, tp_driver_now() + 10000u);
    }
}

/* ---- lifecycle ------------------------------------------------------------------------ */

static int open_state(oa *k, const char *dir, acore_config *cc, uint8_t dev[64])
{
    int r;
    files_lock(); /* the first one makes the device key */
    r = astate_load(&k->st, dir) != 0 || astate_device_key(&k->st, dev) != 0 ? -1 : 0;
    files_unlock();
    if (r != 0)
        return -1;
    k->have_state = 1;
    cc->device_secret = dev;
    cc->dev_registered = dev_registered;
    cc->dev_remember = dev_remember;
    cc->resume_save = resume_save;
    cc->resume_load = resume_load;
    return 0;
}

/* The caller's choice wins and is remembered; else the stored one. */
static int choose_p2p(oa *k, const oa_config *cfg, acore_config *cc)
{
    int changed = 0;
    if (!k->have_state)
        k->st.p2p = ASTATE_P2P_UNSET;
    if (cfg->p2p_group != NULL && strcmp(cfg->p2p_group, k->st.p2p_group) != 0) {
        if (strlen(cfg->p2p_group) >= sizeof k->st.p2p_group)
            return -1;
        memcpy(k->st.p2p_group, cfg->p2p_group, strlen(cfg->p2p_group) + 1u);
        changed = 1;
    }
    if (cfg->p2p < OA_P2P_UNSET || cfg->p2p > OA_P2P_NEARBY)
        return -1;
    if (cfg->p2p != OA_P2P_UNSET && cfg->p2p != k->st.p2p) {
        k->st.p2p = cfg->p2p;
        changed = 1;
    }
    if (changed && k->have_state) {
        astate *s = malloc(sizeof *s); /* another adapter may have written meanwhile */
        files_lock();
        if (s != NULL && astate_load(s, k->st.dir) == 0) {
            s->p2p = k->st.p2p;
            memcpy(s->p2p_group, k->st.p2p_group, sizeof s->p2p_group);
            (void)astate_save(s);
        }
        files_unlock();
        free(s);
    }
    cc->p2p = k->st.p2p;
    cc->p2p_group = k->st.p2p_group;
    return 0;
}

static const char *start(oa *k, const oa_config *cfg)
{
    static int sockets_ready;
    int ready;
    acore_config cc;
    v2c_config vc;
    uint8_t dev[64];
    char network[2 * 32 + 1];
    process_lock();
    ready = sockets_ready = sockets_ready || sock_global_init() == 0;
    process_unlock();
    if (!ready)
        return T(adapter_setup_sockets);
    memset(&cc, 0, sizeof cc);
    v2c_config_defaults(&vc);
    if (cfg->join_link == NULL || v2c_config_link(&vc, cfg->join_link) != 0)
        return T(adapter_setup_join_link);
    hex_encode(vc.servers[0].pub, 32, network);
    network[64] = '\0';
    memcpy(cc.servers, vc.servers, sizeof cc.servers);
    cc.nservers = vc.nservers;
    memcpy(cc.homes, vc.homes, sizeof cc.homes);
    cc.nhomes = vc.nhomes;
    cc.network = network;
    cc.client_name = cfg->client_name;
    cc.language = cfg->language;
    cc.language_chosen = cfg->language_chosen;
    if (cfg->state_dir != NULL && open_state(k, cfg->state_dir, &cc, dev) != 0)
        return T(adapter_setup_state_directory);
    if (choose_p2p(k, cfg, &cc) != 0)
        return T(adapter_setup_peer_to_peer);
    cc.hold_ms = cfg->hold_s > 0 ? (uint32_t)(cfg->hold_s > HOLD_MAX_S ? HOLD_MAX_S : cfg->hold_s) * 1000u : 0u;
    cc.position_ms = cfg->position_ms;
    cc.v2c_created = v2_created;
    cc.v2c_freeing = v2_freeing;
    cc.ud = k;
    k->lp = loop_new();
    if (k->lp == NULL || sock_pair(k->wake) != 0)
        return T(adapter_setup_event_loop);
    (void)sock_set_nonblocking(k->wake[0]);
    (void)sock_set_nonblocking(k->wake[1]);
    if (loop_add(k->lp, k->wake[0], LOOP_READ, on_wake, k) != 0)
        return T(adapter_setup_event_loop);
    k->h = hub_new(poke, k);
    if (k->h == NULL)
        return T(adapter_setup_no_memory);
    k->vr = vrun_new(k->h, voice_poke, k, k->have_state ? k->st.dir : NULL);
    if (k->vr == NULL)
        return T(adapter_setup_no_memory);
    cc.voice = vrun_voice(k->vr);
    k->core = acore_new(&cc, k->h, tp_driver_now());
    crypto_wipe_mem(dev, sizeof dev);
    if (k->core == NULL)
        return T(adapter_setup_no_memory);
    if (thread_start(&k->thr, run, k) != 0)
        return T(adapter_setup_thread);
    k->threaded = 1;
    return NULL;
}

oa *oa_new(const oa_config *in, char *err, size_t err_cap)
{
    oa_config cfg;
    oa *k;
    const char *why;
    set_err(err, err_cap, "");
    if (in != NULL && in->abi != OA_ABI) {
        refuse_abi(in->abi, err, err_cap);
        return NULL;
    }
    if (in == NULL || in->size < HUB_FIRST(oa_config, ud)) {
        set_err(err, err_cap, T(adapter_setup_configuration));
        return NULL;
    }
    oa_config_init(&cfg);
    memcpy(&cfg, in, in->size < sizeof cfg ? in->size : sizeof cfg);
    if (cfg.language != NULL)
        text_lang_set(text_lang_find(cfg.language)); /* also what is wrong below */
    k = calloc(1, sizeof *k);
    if (k == NULL) {
        set_err(err, err_cap, T(adapter_setup_no_memory));
        return NULL;
    }
    k->cfg = cfg;
    k->cfg.join_link = k->cfg.state_dir = k->cfg.client_name = k->cfg.p2p_group = k->cfg.language = NULL;
    k->wake[0] = k->wake[1] = SOCK_INVALID;
    mutex_init(&k->mu);
    files_use();
    if (cfg.log != NULL)
        log_add(k);
    log_set_level(cfg.log_level <= OA_LOG_DEBUG  ? LOG_DEBUG
                  : cfg.log_level == OA_LOG_INFO ? LOG_INFO
                  : cfg.log_level == OA_LOG_WARN ? LOG_WARN
                                                 : LOG_ERROR);
    why = start(k, &cfg);
    if (why != NULL) {
        set_err(err, err_cap, why);
        oa_free(k);
        return NULL;
    }
    return k;
}

void oa_free(oa *k)
{
    if (k == NULL)
        return;
    if (k->vr != NULL)
        vrun_stop(k->vr); /* while the thread is there to send the end of what is being said */
    if (k->threaded) {
        mutex_lock(&k->mu);
        k->stop = 1;
        mutex_unlock(&k->mu);
        poke(k);
        thread_join(k->thr);
    }
    acore_free(k->core);
    vrun_free(k->vr);
    hub_free(k->h);
    if (k->wake[0] != SOCK_INVALID) {
        loop_remove(k->lp, k->wake[0]);
        sock_close(k->wake[0]);
        sock_close(k->wake[1]);
    }
    if (k->lp != NULL)
        loop_free(k->lp);
    files_release(); /* the log-off deleted the token, or a new one was just saved */
    log_remove(k);
    mutex_destroy(&k->mu);
    free(k);
}

/* ---- the calls ---------------------------------------------------------------------------- */

int oa_connect(oa *k, const oa_login *l) { return hub_connect(k->h, l); }
void oa_disconnect(oa *k) { hub_disconnect(k->h); }
void oa_abandon(oa *k) { hub_abandon(k->h); }
int oa_next(oa *k, oa_event *out) { return hub_next(k->h, tp_driver_now(), out); }
int oa_set_own(oa *k, const oa_own *own) { return hub_set_own(k->h, own, tp_driver_now()); }
int oa_set_controller(oa *k, const oa_controller *c) { return hub_set_controller(k->h, c); }
int oa_send(oa *k, const oa_msg *m) { return hub_send(k->h, m); }
int oa_pose_now(oa *k, uint64_t session, oa_pose *out) { return hub_pose(k->h, session, tp_driver_now(), out); }
size_t oa_peers(oa *k, oa_peer *out, size_t cap) { return hub_peers(k->h, out, cap); }
int oa_find(oa *k, const char *callsign, oa_peer *out) { return hub_find(k->h, callsign, out); }
void oa_get_status(oa *k, oa_status *out) { hub_get_status(k->h, out); }

/* ---- voice */

int oa_voice_start(oa *k, const oa_voice_config *cfg, char *err, size_t cap) { return vrun_start(k->vr, cfg, err, cap); }
void oa_voice_stop(oa *k) { vrun_stop(k->vr); }
int oa_set_radios(oa *k, const oa_radios *r) { return r != NULL ? avoice_radios(vrun_voice(k->vr), r) : -1; }
int oa_set_sites(oa *k, const oa_sites *s) { return s != NULL ? avoice_sites(vrun_voice(k->vr), s) : -1; }
void oa_ptt(oa *k, uint32_t radios, int on) { avoice_ptt(vrun_voice(k->vr), radios, on); }
int oa_voice_send(oa *k, uint32_t radios, const void *opus, size_t len, int last)
{
    return avoice_send(vrun_voice(k->vr), radios, opus, len, last, tp_driver_now());
}
int oa_voice_next(oa *k, oa_voice_frame *out, int timeout_ms) { return vrun_next(k->vr, out, timeout_ms); }
void oa_voice_put_pcm(oa *k, const float *pcm, size_t n)
{
    avoice_put(vrun_voice(k->vr), pcm, n, tp_driver_now());
}
void oa_voice_get_pcm(oa *k, float *headset, float *speaker, size_t n)
{
    avoice_get(vrun_voice(k->vr), headset, speaker, n, tp_driver_now());
}
int oa_voice_set(oa *k, const oa_voice_settings *s) { return s != NULL ? vrun_set(k->vr, s) : -1; }
void oa_voice_focus(oa *k, int in_front) { avoice_focus(vrun_voice(k->vr), in_front); }
size_t oa_voice_devices(oa *k, oa_audio_device *out, size_t cap)
{
    (void)k;
    return vrun_devices(out, cap);
}
void oa_voice_learn(oa *k, int on) { vrun_learn(k->vr, on); }
int oa_voice_loop(oa *k, int nth, const oa_recording *r) { return avoice_loop(vrun_voice(k->vr), nth, r); }
void oa_get_voice_status(oa *k, oa_voice_status *out) { avoice_get_status(vrun_voice(k->vr), out); }

/* ---- the sweatbox -------------------------------------------------------------------------- */

void oa_sweatbox_enable(oa *k, int32_t on) { hub_sbx_enable(k->h, on != 0); }
void oa_sweatbox_status(oa *k, oa_sbx_status *out) { hub_sbx_status(k->h, out); }
size_t oa_sweatbox_sessions(oa *k, oa_sbx_session *out, size_t item, size_t cap)
{
    return hub_sbx_sessions(k->h, out, item, cap);
}
size_t oa_sweatbox_aircraft(oa *k, oa_sbx_aircraft *out, size_t item, size_t cap)
{
    return hub_sbx_aircraft(k->h, out, item, cap);
}
size_t oa_sweatbox_files(oa *k, oa_sbx_file *out, size_t item, size_t cap)
{
    return hub_sbx_files(k->h, out, item, cap);
}
size_t oa_sweatbox_lines(oa *k, uint64_t after, oa_sbx_line *out, size_t item, size_t cap)
{
    return hub_sbx_lines(k->h, after, out, item, cap);
}
uint32_t oa_sweatbox_command(oa *k, uint64_t aircraft, const char *line)
{
    return hub_sbx_command(k->h, aircraft, line);
}
uint32_t oa_sweatbox_upload(oa *k, int32_t kind, const char *name, const void *data, size_t n)
{
    return hub_sbx_upload(k->h, kind, name, data, n);
}
uint32_t oa_sweatbox_download(oa *k, int32_t kind, const char *name) { return hub_sbx_download(k->h, kind, name); }
void oa_sweatbox_cancel(oa *k, uint32_t cmd) { hub_sbx_cancel(k->h, cmd); }
void oa_sweatbox_progress(oa *k, uint32_t cmd, oa_sbx_progress *out) { hub_sbx_progress(k->h, cmd, out); }
int oa_sweatbox_take(oa *k, uint32_t cmd, void *out, size_t cap, size_t *n)
{
    return hub_sbx_take(k->h, cmd, out, cap, n);
}
size_t oa_sweatbox_complete(oa *k, uint64_t aircraft, const char *line, size_t cursor, oa_sbx_completion *out,
                            size_t item, size_t cap)
{
    return hub_sbx_complete(k->h, aircraft, line, cursor, out, item, cap);
}

int oa_sweatbox_help(size_t i, oa_sbx_command *out, size_t item)
{
    oa_sbx_command c;
    const sbx_cmd *t = NULL;
    size_t k, n = sbx_cmd_count();
    for (k = 0; k < n; k++)
        if ((sbx_cmd_at(k)->flags & SBX_C_HIDDEN) == 0 && i-- == 0) {
            t = sbx_cmd_at(k);
            break;
        }
    if (t == NULL || out == NULL)
        return -1;
    memset(&c, 0, sizeof c);
    c.name = t->name;
    c.aliases = t->aliases;
    c.params = t->params;
    c.help = sbx_cmd_what(t, text_lang_now);
    c.example = t->example;
    c.group_name = sbx_group_name(t->group, text_lang_now);
    c.group = t->group;
    c.flags = t->flags & (SBX_C_AIRCRAFT | SBX_C_DESK | SBX_C_EXT | SBX_C_ADMIN); /* those of adapter.h */
    (void)sbx_copy_out(out, item, 1, &c, sizeof c, 1);
    return 0;
}

size_t oa_sweatbox_actions(const oa_sbx_aircraft *ac, size_t ac_size, oa_sbx_action *out, size_t item, size_t cap)
{
    oa_sbx_action a[SBXHELP_ACTIONS_MAX];
    oa_sbx_aircraft x;
    size_t n;
    if (ac == NULL)
        return 0;
    memset(&x, 0, sizeof x);
    memcpy(&x, ac, ac_size == 0 || ac_size > sizeof x ? sizeof x : ac_size);
    n = sbxhelp_actions(&x, a);
    return sbx_copy_out(out, item, cap, a, sizeof a[0], n);
}
