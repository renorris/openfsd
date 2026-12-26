/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Text through the EuroScope adapter: what is written arrives as it was written, in both directions. With
 * commands for the server's training aircraft (docs/sweatbox.md), where every sign counts. */
#include "../native/session.c"

static int checks, fails;
#define OK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* ---- what the two files call ------------------------------------------------ */

static oa_msg sent;
static char sent_to[64], sent_text[2048];
static int nsent, nown;
static const char *news;

/* where the program's functions are: targets.c finds them there */
#define VAR(n) void *a_##n;
#define VAR_S(n, a, b, c) VAR(n)
#define VAR_C(n, a, b, c) VAR(n)
ES_BYTES(VAR, VAR, VAR, VAR, VAR)
ES_STRINGS(VAR_S, VAR_S)
ES_CALLS(VAR_C)
void *a_on_coord;
int (*o_do_connect)(void *st, void *conn);

oa *oan_session(void) { return (oa *)&sent; }
int oa_send(oa *k, const oa_msg *m)
{
    (void)k;
    sent = *m;
    snprintf(sent_to, sizeof sent_to, "%s", m->to_name ? m->to_name : "");
    snprintf(sent_text, sizeof sent_text, "%s", m->text ? m->text : "");
    nsent++;
    return 0;
}
int oa_set_controller(oa *k, const oa_controller *c) { (void)k, (void)c; return 0; }
void oa_disconnect(oa *k) { (void)k; }
int oa_find(oa *k, const char *cs, oa_peer *p) { (void)k, (void)cs, (void)p; return -1; }
size_t oa_peers(oa *k, oa_peer *p, size_t n) { (void)k, (void)p, (void)n; return 0; }
int oa_pose_now(oa *k, uint64_t id, oa_pose *p) { (void)k, (void)id, (void)p; return -1; }
int oan_enabled(void) { return 1; }
int oan_connect(const oa_login *l) { (void)l; return 0; }
int oan_guard_begin(oan_guard *gd) { (void)gd; return 1; }
void oan_guard_end(oan_guard *gd) { (void)gd; }
int oan_guard_mark(oan_guard *gd) { (void)gd; return 0; }
int oan_hooks_add(const oan_target *t, size_t n) { (void)t, (void)n; return 0; }
void oan_log(const char *f, ...) { (void)f; }
int oan_post(void (*fn)(void *), void *arg) { (void)fn, (void)arg; return 0; }
const char *oan_refusal(void) { return ""; }
void oan_refused(void) {}
const char *oan_sweatbox_news(void) { const char *n = news; news = NULL; return n; }
/* voice */
static int voice_events;
void oan_voice_event(const oa_event *ev) { (void)ev; voice_events++; }
uint32_t oan_voice_freqs(uint32_t primary, uint32_t out[VL_FREQS]) { memset(out, 0, VL_FREQS * sizeof out[0]); out[0] = primary; return primary != 0; }
void oan_voice_off(void) {}
void es_radio_start(void) {}
uint32_t es_radio_khz(double mhz) { return mhz > 0 ? (uint32_t)(mhz * 1000.0 + 0.5) : 0; }
int es_store_load(void) { return 0; }
void es_store_started(void) {}
int es_web_init(void) { return 0; }
void es_web_no_new_version(void) {}
void es_metar_in(const char *station, const char *text) { (void)station, (void)text; }
void es_ui_init(void) {}
void es_ui_state(void) {}
void es_ui_box(const char *t) { (void)t; }
int d_save_last_session(void *st, void *conn) { (void)st, (void)conn; return 0; }

/* ---- the program: its senders, its objects and its handler of text ------------- */

static void own_text(void *c, const char *to, const char *text, int kind, int sock, const char *from, int log)
{
    (void)c, (void)to, (void)text, (void)kind, (void)sock, (void)from, (void)log;
    nown++;
}
static void own_freq_text(void *c, const char *ac, const char *text) { (void)c, (void)ac, (void)text; nown++; }

static char *factory[0x300 / sizeof(char *)], *active[0x100 / sizeof(char *)];
static void *the_factory(void) { return factory; }

static char got[8192], said[512];
static void on_text(void *c, const char *line, const char *body, int kind, int sock, char **from)
{
    (void)c, (void)body, (void)kind, (void)sock, (void)from;
    snprintf(got, sizeof got, "%s", line);
}
static void message(void *c, const char *a, const char *b, const char *text, int d, int e, int f, int h, int i, int j, const char *k)
{
    (void)c, (void)a, (void)b, (void)d, (void)e, (void)f, (void)h, (void)i, (void)j, (void)k;
    snprintf(said, sizeof said, "%s", text);
}

static void arrives(int dest, uint32_t khz, const char *from, const char *text)
{
    oa_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = OA_EV_MESSAGE;
    ev.msg.type = OA_MSG_TEXT;
    ev.msg.dest = dest;
    ev.msg.nfreq = khz ? 1 : 0;
    ev.msg.freq_khz[0] = khz;
    ev.msg.from = 9;
    ev.msg.from_name = from;
    ev.msg.to_name = "EIDW_I";
    ev.msg.target_name = ev.msg.name = "";
    ev.msg.text = text;
    got[0] = '\0';
    es_on_event(&ev);
}

int main(void)
{
    static char me[] = "EIDW_I";
    static const char *freqs = "@99997";
    oa_event ev;
    a_factory = (void *)the_factory;
    a_on_text = (void *)on_text;
    a_message = (void *)message;
    o_send_text = own_text;
    o_send_freq_text = own_freq_text;
    factory[ES_COMM / sizeof(char *)] = factory[ES_CHAT / sizeof(char *)] = me;
    factory[ES_ACTIVE / sizeof(char *)] = (char *)active;
    memcpy((char *)active + 0xf0, &freqs, sizeof freqs);
    g.state = S_ON;
    g.up = 1;
    g.own_cs = me;
    snprintf(g.own, sizeof g.own, "%s", me);

    /* on the frequency, written out, and with the aircraft chosen in the client */
    d_send_freq_text(NULL, "", "AAL123, taxi a b; hs 28L");
    OK(nsent == 1 && nown == 1 && sent.type == OA_MSG_TEXT && sent.dest == OA_TO_FREQUENCY && sent.nfreq == 1 && sent.freq_khz[0] == 199997);
    OK(strcmp(sent_text, "AAL123, taxi a b; hs 28L") == 0);
    d_send_freq_text(NULL, "AAL123", "taxi a b");
    OK(strcmp(sent_text, "AAL123, taxi a b") == 0);
    freqs = "@18600&@99997";
    memcpy((char *)active + 0xf0, &freqs, sizeof freqs);
    d_send_freq_text(NULL, NULL, "p");
    OK(sent.nfreq == 2 && sent.freq_khz[0] == 118600 && sent.freq_khz[1] == 199997 && strcmp(sent_text, "p") == 0);

    /* in private, to the sweatbox and to an aircraft */
    d_send_text(NULL, "SWEATBOX", "scenario EIDW morning", ES_KIND_SERVER, 0, me, 1);
    OK(nsent == 4 && sent.dest == OA_TO_PEER && strcmp(sent_to, "SWEATBOX") == 0 && strcmp(sent_text, "scenario EIDW morning") == 0);
    d_send_text(NULL, "AAL123", "say 118.600 ready: 28L; in 30 cto", ES_KIND_SERVER, 0, me, 1);
    OK(sent.dest == OA_TO_PEER && strcmp(sent_to, "AAL123") == 0 && strcmp(sent_text, "say 118.600 ready: 28L; in 30 cto") == 0);
    OK(nown == 5);

    /* and the answers */
    arrives(OA_TO_PEER, 0, "SWEATBOX", "AAL123: taxi: there is no taxiway Q");
    OK(strcmp(got, "#TMSWEATBOX:EIDW_I:AAL123: taxi: there is no taxiway Q") == 0);
    arrives(OA_TO_PEER, 0, "AAL123", "Taxiing. Taxi to 28L via A B");
    OK(strcmp(got, "#TMAAL123:EIDW_I:Taxiing. Taxi to 28L via A B") == 0);
    arrives(OA_TO_FREQUENCY, 199997, "AAL123", "Holding short of 28L");
    OK(strcmp(got, "#TMAAL123:@99997:Holding short of 28L") == 0);

    /* that there is one is said in the program's own messages */
    memset(&ev, 0, sizeof ev);
    ev.type = OA_EV_SWEATBOX;
    es_on_event(&ev);
    OK(said[0] == '\0');
    news = "This network has a sweatbox.";
    es_on_event(&ev);
    OK(strcmp(said, "This network has a sweatbox.") == 0);
    OK(voice_events == 5); /* voice hears of every event too */

    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
