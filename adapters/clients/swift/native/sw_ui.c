/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* swift's windows on openfsd: what an openfsd user cannot use is hidden, one line says where one is connected, and
 * the stored account of the user is neither read nor written. All of it in memory. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "sw_glue.h"

#define FSD_FLAGS (1u | 4u | 8u | 32u) /* aircraft parts and the ground flag, both ways */
#define TRY_MS 250
#define TRIES 60

/* ---- the main thread ----------------------------------------------------- */

typedef struct { sw_slot slot; void (*fn)(void *); void *arg; int always; } call;

static void run_slot(int which, sw_slot *self, void *receiver, void **args, sw_bool *ret)
{
    call *c = (call *)self;
    (void)receiver; (void)args; (void)ret;
    if (which == 0) {
        HeapFree(GetProcessHeap(), 0, c);
    } else if (which == 1 && c->always) {
        c->fn(c->arg);
    } else if (which == 1) {
        OAN_TRY {
            c->fn(c->arg);
        } OAN_END;
    }
}

static int on_main(void (*fn)(void *), void *arg, int always)
{
    void *app = sw.q_app();
    call *c;
    if (app == NULL || (c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c)) == NULL)
        return -1;
    c->slot.ref = 1;
    c->slot.impl = run_slot;
    c->fn = fn;
    c->arg = arg;
    c->always = always;
    return sw.q_invoke(app, &c->slot, SW_QT_QUEUED, NULL) ? 0 : -1; /* the slot is Qt's now */
}

int sw_on_main(void (*fn)(void *), void *arg) { return on_main(fn, arg, 0); }

/* ---- our values ---------------------------------------------------------- */

static int ready(void)
{
    static int known; /* 1 yes, -1 no */
    char why[200];
    if (known == 0) {
        known = sw_check_sizes(why, sizeof why) == 0 ? 1 : -1;
        if (known < 0) {
            oan_log("this swift is built differently: %s", why);
            oan_disable("This swift is built differently from the one the adapter was made for.");
        }
    }
    return known > 0;
}

static const char *network(void)
{
    static char name[64];
    if (name[0] == '\0') {
        sw_clean_text(oan_get_settings()->network, 40, name, sizeof name);
        if (name[0] == '\0')
            strcpy(name, "openfsd");
    }
    return name;
}

sw_user *sw_our_user(sw_user *u)
{
    const oan_settings *s = oan_get_settings();
    char id[16], name[200];
    sw_str i, n, e, p;
    sw_callsign none;
    (void)snprintf(id, sizeof id, "%u", (unsigned)s->cid);
    sw_clean_text(s->real_name, 60, name, sizeof name);
    sw_make_callsign(&none, "", SW_CS_ANY);
    /* the password is not used by anything: it only has to be there */
    sw.user_ctor(u, sw_qs(&i, id), sw_qs(&n, name[0] ? name : id), sw_qs(&e, ""), sw_qs(&p, "openfsd"), &none);
    sw.cs_dtor(&none);
    sw.q_str_dtor(&p);
    sw.q_str_dtor(&e);
    sw.q_str_dtor(&n);
    sw.q_str_dtor(&i);
    return u;
}

/* The address leads nowhere, in case anything ever tried it. */
sw_server *sw_our_server(sw_server *s)
{
    sw_user u;
    sw_setup f;
    sw_str n, d, a;
    sw.setup_ctor(&f, FSD_FLAGS);
    sw.server_ctor(s, sw_qs(&n, network()), sw_qs(&d, network()), sw_qs(&a, "openfsd.invalid"), 6810, sw_our_user(&u), &f,
                   sw.eco_private(), SW_SERVER_FSD, 1);
    sw.q_str_dtor(&a);
    sw.q_str_dtor(&d);
    sw.q_str_dtor(&n);
    sw.setup_dtor(&f);
    sw.user_dtor(&u);
    return s;
}

/* ---- the stored account and the feeds ------------------------------------ */

/* From here to the data readers, and in sw_out.c where swift connects: gates. What they do once the adapter is off is
 * in sw_refuse.c. While it is on, the saved account and server are not read either, so there is no way to the original:
 * after a fault the same value is made again, without the guard, from the settings of the start alone. */
#define OURS(type, make)              \
    type *volatile r = ret;           \
    volatile int done = 0;            \
    OAN_TRY {                         \
        if (ready()) {                \
            make(ret);                \
            done = 1;                 \
        }                             \
    } OAN_END;                        \
    return done ? r : make(r)

#ifdef SW_TEST_DO /* tests/fault */
void sw_test_start(void);
extern const void *sw_test_setup;
#define TEST_SETUP(self) (sw_test_setup = (self))
extern void *sw_test_ok, *sw_test_cs;
#define TEST_OK(page) (sw_test_ok = find(page, "pb_Ok"), sw_test_cs = find(page, "le_Callsign"))
#else
#define TEST_OK(page) ((void)0)
#define TEST_SETUP(self) ((void)0)
#endif

sw_server *hk_h_last_server(const void *self, sw_server *ret)
{
    TEST_SETUP(self);
    (void)self;
    { OURS(sw_server, sw_our_server); }
}
sw_server *hk_h_last_vatsim(const void *self, sw_server *ret) { (void)self; { OURS(sw_server, sw_our_server); } }
sw_server *hk_h_cur_server(const void *self, sw_server *ret) { (void)self; { OURS(sw_server, sw_our_server); } }
sw_user *hk_h_form_user(const void *self, sw_user *ret) { (void)self; { OURS(sw_user, sw_our_user); } }

sw_msg *hk_h_set_last(void *self, sw_msg *ret, const sw_server *s)
{
    (void)self;
    (void)s;
    (void)sw.msg_ctor(ret);
    return ret;
}

sw_msg *hk_h_set_vatsim(void *self, sw_msg *ret, const sw_server *s) { return hk_h_set_last(self, ret, s); }

sw_bool hk_h_vatsim_tab(const void *self)
{
    (void)self;
    return 0;
}

void hk_h_crash_user(void *self, const sw_str *who)
{
    (void)self;
    (void)who;
}

void hk_h_plan_user(void *self, const sw_user *u)
{
    sw_user ours;
    (void)u; /* the saved one */
    sw_our_user(&ours);
    sw.h_plan_user(self, &ours);
    sw.user_dtor(&ours);
}

/* swift tries whether the server answers. The library does that, and says it better. "No" ends the connect before
 * anything is sent, and swift shows the text. */
sw_bool hk_h_can_connect(const sw_server *s, sw_str *message, int timeout)
{
    (void)s;
    (void)timeout;
    (void)message;
    return 1;
}

static void *web;

void *hk_h_webdata(void *self, uint32_t readers, const void *config, void *owner)
{
    const uint32_t wanted = readers & ~SW_VATSIM_READERS;
    void *r = sw.h_webdata(self, wanted, config, owner);
    web = self;
    oan_log("data readers: %x of %x", (unsigned)wanted, (unsigned)readers);
    return r;
}

/* ---- widgets ------------------------------------------------------------- */

static void *find(const void *object, const char *name) { return sw_find(object, name); }

static int hide(void *in, const char *name)
{
    void *w = find(in, name);
    if (w != NULL)
        sw.w_set_visible(w, 0);
    return w != NULL;
}

/* ---- the login page ------------------------------------------------------ */

static SRWLOCK lock = SRWLOCK_INIT;
static struct { int state; char why[300]; int voice; char voice_line[200]; } now = {0, "", -1, ""}; /* under the lock */
static void *login, *who[2], *how[2];                  /* main thread */

static void set_label(void *label, const char *text)
{
    sw_str s;
    if (label == NULL)
        return;
    sw.w_label_text(label, sw_qs(&s, text));
    sw.q_str_dtor(&s);
}

/* One of our lines. Only a long one may wrap: for a label that wraps Qt keeps room for more lines than it has, and a tall
 * window shows the gap. 55 characters fit into the page at its smallest. */
static void set_line(void *label, const char *text)
{
    if (label != NULL)
        sw.w_label_wrap(label, strlen(text) > 55);
    set_label(label, text);
}

static void show_state(void *unused)
{
    char text[600], why[300], voice[200];
    int st;
    (void)unused;
    AcquireSRWLockShared(&lock);
    st = now.state;
    strcpy(why, now.why);
    strcpy(voice, now.voice_line);
    ReleaseSRWLockShared(&lock);
    switch (st) {
    case SW_UI_CONNECTING: strcpy(text, "Connecting"); break;
    case SW_UI_ONLINE: (void)snprintf(text, sizeof text, voice[0] ? "Online. %s" : "Online%s", voice); break;
    case SW_UI_RECONNECTING: strcpy(text, "Reconnecting: your session is kept"); break;
    default: /* swift connects only with a simulator: its button is grey until then, and it does not say why */
        (void)snprintf(text, sizeof text, why[0] ? "Offline: %s" : "Offline%s",
                       why[0] ? why : sw_sim_there() ? "" : ": start your simulator first, then connect");
        break;
    }
    set_line(how[0], text);
    set_line(how[1], text);
}

void sw_ui_sim(void) { (void)sw_on_main(show_state, NULL); }

void sw_ui_state(int state, const char *why)
{
    AcquireSRWLockExclusive(&lock);
    now.state = state;
    sw_clean_text(why, 160, now.why, sizeof now.why);
    ReleaseSRWLockExclusive(&lock);
    (void)sw_on_main(show_state, NULL);
}

static void *add_label(void *box, int at)
{
    void *layout = sw.w_layout(box), *label;
    if (layout == NULL || !sw.q_inherits(layout, "QBoxLayout"))
        return NULL;
    /* from the heap that Qt's delete gives back to: the box owns it */
    if ((label = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 128)) == NULL)
        return NULL;
    sw.w_label_ctor(label, box, 0);
    sw.w_label_format(label, 0); /* plain text, whatever the network's name is */
    sw.w_box_insert(layout, at, label, 0, 0);
    return label;
}

static void add_lines(int i, void *box)
{
    const oan_settings *s = oan_get_settings();
    char line[400], name[200];
    sw_str t;
    if (box == NULL || (who[i] = add_label(box, 0)) == NULL)
        return;
    sw_clean_text(s->real_name, 60, name, sizeof name);
    if (name[0])
        (void)snprintf(line, sizeof line, "%s \xc2\xb7 %s (%u)", network(), name, (unsigned)s->cid);
    else
        (void)snprintf(line, sizeof line, "%s \xc2\xb7 %u", network(), (unsigned)s->cid);
    set_line(who[i], line);
    sw.w_set_tooltip(who[i], sw_qs(&t, "Change in the openfsd app"));
    sw.q_str_dtor(&t);
    how[i] = add_label(box, 1);
}

/* After a fault swift's own login page must not be there: somebody could type the password of another network into it.
 * The page then has this sentence and "cancel", nothing else. Runs with the adapter off, so without the guard: only
 * widgets of the page, found by name. */
static void *volatile any_login; /* the page, changed or not */

void sw_ui_close_login(void *page)
{
    static void *closed;
    if (page == NULL)
        return;
    any_login = page;
    TEST_OK(page);
    (void)hide(page, "fr_LoginDisconnected");
    (void)hide(page, "fr_LogoffConfirmationConnected");
    (void)hide(page, "pb_Ok");
    if (closed != page) {
        closed = page;
        set_label(add_label(page, 0), oan_refusal());
        oan_log("login page closed");
    }
}

static void close_it(void *unused)
{
    (void)unused;
    sw_ui_close_login(any_login);
}

void sw_ui_closed(void) { (void)on_main(close_it, NULL, 1); }

/* ---- the last callsign, in the adapter's own directory ------------------- */

static int callsign_file(wchar_t *path, int cap)
{
    static const wchar_t name[] = L"\\last-callsign";
    int n = MultiByteToWideChar(CP_UTF8, 0, oan_get_settings()->state_dir, -1, path, cap - (int)(sizeof name / sizeof name[0]));
    if (n <= 0)
        return -1;
    memcpy(path + n - 1, name, sizeof name);
    return 0;
}

void sw_ui_online_as(const char *callsign)
{
    wchar_t path[700];
    DWORD n;
    HANDLE f;
    if (callsign_file(path, 700) != 0)
        return;
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    (void)WriteFile(f, callsign, (DWORD)strlen(callsign), &n, NULL);
    CloseHandle(f);
}

static void fill_callsign(void *line)
{
    wchar_t path[700];
    char cs[16] = "", there[32];
    DWORD n = 0, i;
    HANDLE f;
    sw_str s;
    (void)sw_u8(sw.w_line_get(line, &s), there, sizeof there);
    sw.q_str_dtor(&s);
    if (there[0] != '\0' || callsign_file(path, 700) != 0)
        return;
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    if (!ReadFile(f, cs, sizeof cs - 1, &n, NULL))
        n = 0;
    CloseHandle(f);
    cs[n] = '\0';
    for (i = 0; i < n; i++)
        if (!((cs[i] >= 'A' && cs[i] <= 'Z') || (cs[i] >= '0' && cs[i] <= '9') || cs[i] == '-' || cs[i] == '_'))
            return;
    if (n >= 2) {
        sw.w_line_set(line, sw_qs(&s, cs));
        sw.q_str_dtor(&s);
    }
}

static void change_login(void *page)
{
    static const char *const gone[][2] = {{"tw_Network", "the choice of networks"}, {"gb_PilotsDetails", "the account"},
                                          {"frp_CurrentServer", "the server"}, {"le_LoginHomeBase", "the home airport"}};
    static const char *const fields[] = {"le_Callsign", "le_Aircraft", "le_AircraftCombinedType", "le_Airline", "le_PartnerCallsign"};
    void *box = find(page, "gb_CurrentLoginConnected"), *cs = find(page, "le_Callsign"), *ok = find(page, "pb_Ok");
    size_t i;
    sw_str s;
    for (i = 0; i < sizeof gone / sizeof gone[0]; i++)
        if (!hide(page, gone[i][0]))
            oan_log("login page: %s was not there to hide", gone[i][1]);
    add_lines(0, find(page, "gb_Network"));
    add_lines(1, box);
    if (how[0] == NULL || how[1] == NULL)
        oan_log("login page: no place for the network's line");
    if (box != NULL) {
        sw.w_group_title(box, sw_qs(&s, "Current network and aircraft"));
        sw.q_str_dtor(&s);
    }
    if (cs != NULL && ok != NULL) {
        for (i = 0; i < sizeof fields / sizeof fields[0]; i++) { /* Enter connects, whichever field was filled in last */
            void *c = NULL, *field = find(page, fields[i]);
            if (field != NULL)
                sw.q_connect(&c, field, "2returnPressed()", ok, "1click()", 0);
            if (c == NULL)
                oan_log("login page: Enter does not connect from field %d", (int)i + 1);
            sw.q_conn_dtor(&c);
        }
        fill_callsign(cs);
        sw.w_set_focus(cs);
    } else {
        oan_log("login page: callsign or button is missing");
    }
    set_label(find(page, "lbl_LoginCallsign"), "Callsign:"); /* the home airport beside it is gone */
    show_state(NULL);
}

/* ---- the aircraft's type on the login page ---- */

/* What the simulator said it is. swift empties the fields when its database does not know the simulator's aircraft in
 * full, which is so for everybody whose database is not there yet. Main thread only. */
static char sim_type[8], sim_kind[8];

/* The text of a field, in capitals and without what swift adds in brackets. "" when there is no such field. */
static const char *field_text(void *field, char *out, size_t cap)
{
    size_t i, n = 0;
    sw_str s;
    char all[80];
    out[0] = '\0';
    if (field == NULL)
        return out;
    (void)sw_u8(sw.w_line_get(field, &s), all, sizeof all);
    sw.q_str_dtor(&s);
    for (i = 0; all[i] == ' '; i++) ;
    for (; all[i] != '\0' && all[i] != ' ' && all[i] != '(' && n + 1 < cap; i++)
        out[n++] = (char)(all[i] >= 'a' && all[i] <= 'z' ? all[i] - 32 : all[i]);
    out[n] = '\0';
    return out;
}

/* swift has found it in its database: then the key stands behind it, in brackets. */
static int known_type(void *page)
{
    void *field = find(page, "le_Aircraft");
    char all[80];
    sw_str s;
    if (field == NULL)
        return 0;
    (void)sw_u8(sw.w_line_get(field, &s), all, sizeof all);
    sw.q_str_dtor(&s);
    return strchr(all, '(') != NULL;
}

static void fill_type(void *page)
{
    void *field = find(page, "le_Aircraft"), *kind = find(page, "le_AircraftCombinedType"), *pick = find(page, "selector_AircraftIcao");
    union { char room[SW_TYPE_MAX]; double align; void *p; } type;
    char text[24];
    sw_str a, b;
    if (field == NULL || kind == NULL || pick == NULL || sim_type[0] == '\0' || field_text(field, text, sizeof text)[0] != '\0')
        return;
    sw_qs(&a, sim_type);
    sw_qs(&b, sim_kind);
    memset(&type, 0, sizeof type);
    sw.type_ctor(&type, &a, &b);
    (void)sw.w_pick_type(pick, &type); /* looks it up in swift's database, and fills in the kind when it is there */
    sw.type_dtor(&type);
    if (sim_kind[0] != '\0' && field_text(kind, text, sizeof text)[0] == '\0')
        sw.w_line_set(kind, &b);
    sw.q_str_dtor(&a);
    sw.q_str_dtor(&b);
}

void hk_h_sim_model(void *page, const void *model)
{
    sw.h_sim_model(page, model);
    OAN_TRY {
        if (page == login) {
            (void)sw_u8(sw.model_type_name(model), sim_type, sizeof sim_type);
            (void)sw_u8(sw.type_kind(sw.model_type(model)), sim_kind, sizeof sim_kind);
            fill_type(page);
        }
    } OAN_END;
}

/* The first field without which swift does not connect: what to say, and the field. NULL: nothing is missing. */
static const char *what_is_missing(void *page, void **field)
{
    static const struct {
        const char *name;
        int what;
        const char *empty, *wrong;
    } need[] = {
        {"le_Callsign", 0, "Enter a callsign, for example EIN123, then connect again.",
         "The callsign may have 2 to 10 letters and digits, for example EIN123. Correct it, then connect again."},
        {"le_Aircraft", 1, "Enter the type of your aircraft under \"Aircraft\", for example A320, then connect again.",
         "The type of your aircraft may have 2 to 5 letters and digits, for example A320. Correct it, then connect again."},
        {"le_AircraftCombinedType", 2, "Enter the kind of your aircraft under \"Type\", for example L2J for a land plane with 2 jets, then connect again.",
         "The kind of your aircraft is a letter, the number of engines and a letter, for example L2J for a land plane with 2 jets. Correct it, then connect again."},
    };
    char text[24];
    size_t i;
    for (i = 0; i < sizeof need / sizeof need[0]; i++) {
        sw_str s;
        int ok;
        if ((*field = find(page, need[i].name)) == NULL)
            continue;
        field_text(*field, text, sizeof text);
        sw_qs(&s, text);
        ok = need[i].what == 0 ? sw.cs_ok(&s) : need[i].what == 1 ? sw.type_ok(&s) : sw.type_kind_ok(&s);
        sw.q_str_dtor(&s);
        /* the kind is filled in by swift itself when it knows the type */
        if (!ok && !(need[i].what == 2 && text[0] == '\0' && known_type(page)))
            return text[0] == '\0' ? need[i].empty : need[i].wrong;
    }
    return NULL;
}

/* The connect button, or Enter. swift itself says only that something is invalid, not what. */
void hk_h_press(void *page)
{
    volatile int say = 0;
    OAN_TRY {
        int st;
        AcquireSRWLockShared(&lock);
        st = now.state;
        ReleaseSRWLockShared(&lock);
        if (page == login && st != SW_UI_CONNECTING && st != SW_UI_ONLINE && st != SW_UI_RECONNECTING) {
            void *field = NULL;
            const char *text;
            fill_type(page);
            if ((text = what_is_missing(page, &field)) != NULL) {
                sw_str s;
                void *c = NULL, *away;
                say = 1;
                (void)sw.w_overlay(page, sw_qs(&s, text), 8000);
                sw.q_str_dtor(&s);
                sw.w_set_focus(field);
                /* it lies over the field: gone with the first letter that is typed */
                if ((away = find(page, "tb_Close")) != NULL) {
                    sw.q_connect(&c, field, "2textEdited(QString)", away, "1click()", SW_QT_UNIQUE);
                    sw.q_conn_dtor(&c);
                }
            }
        }
    } OAN_END;
    if (!say)
        sw.h_press(page);
}

void hk_h_login_ui(void *page)
{
    sw.h_login_ui(page);
    any_login = page;
    TEST_OK(page);
    OAN_TRY {
        if (page != login && ready()) {
            login = page;
            change_login(page);
            oan_log("login page changed");
        }
        if (page == login)
            fill_type(page);
    } OAN_END;
}

/* "[callsign] network - swift ..." */
sw_str *hk_h_title(const void *self, sw_str *ret, const sw_str *extra, void *widget)
{
    sw_str ours;
    volatile int done = 0;
    OAN_TRY {
        char b[64], t[160];
        (void)sw_u8(extra, b, sizeof b);
        (void)snprintf(t, sizeof t, "%s%s%s \xe2\x80\x93", b, b[0] ? " " : "", network());
        sw_qs(&ours, t);
        done = 1;
    } OAN_END;
    sw.h_title(self, ret, done ? &ours : extra, widget);
    if (done)
        sw.q_str_dtor(&ours);
    return ret;
}

/* A newer swift would have no adapter: none is offered, 10 s after the start or from the menu. swift started without openfsd
 * still offers it. */
void hk_h_new_version(void *app, sw_bool only_if_new)
{
    (void)app;
    OAN_TRY {
        oan_log("no newer version is offered");
        if (!only_if_new)
            sw_say(SW_SAY_WARNING, "openfsd needs this version of swift. To look for a newer one, start swift without openfsd.");
    } OAN_END;
}

/* Asked for while swift starts, and by a button in the window above: which versions of swift there are. Nobody needs it here,
 * and what an earlier start without openfsd has stored stays as it is. */
void hk_h_version_list(void *app)
{
    (void)app;
}

/* ---- METAR --------------------------------------------------------------- */

static struct { char station[8]; char text[1200]; } metar; /* under the lock */

void *hk_h_metar(const void *context, void *ret, const void *airport)
{
    void *r = sw.h_metar(context, ret, airport); /* empty: its source is off */
    OAN_TRY {
        char icao[8];
        sw_net_metar(sw_u8(sw.apt_string(airport), icao, sizeof icao));
    } OAN_END;
    return r;
}

static void show_metar(void *unused)
{
    void *edit = find(sw.g_main_window(), "te_AtcStationsOnlineInfo");
    char text[1200];
    sw_str s;
    (void)unused;
    AcquireSRWLockShared(&lock);
    strcpy(text, metar.text);
    ReleaseSRWLockShared(&lock);
    if (edit != NULL) {
        sw.w_edit_text(edit, sw_qs(&s, text));
        sw.q_str_dtor(&s);
    }
}

void sw_ui_metar(const char *station, const char *text)
{
    AcquireSRWLockExclusive(&lock);
    sw_clean_text(station, 4, metar.station, sizeof metar.station);
    sw_clean_text(text, 500, metar.text, sizeof metar.text);
    if (metar.text[0] == '\0')
        (void)snprintf(metar.text, sizeof metar.text, "No METAR for %s", metar.station);
    ReleaseSRWLockExclusive(&lock);
    (void)sw_on_main(show_metar, NULL);
}

/* ---- everything else ----------------------------------------------------- */

static int hide_tab(void *tabs, const char *page)
{
    void *w = find(tabs, page);
    int i = w != NULL ? sw.w_tabs_index(tabs, w) : -1;
    if (i >= 0)
        sw.w_tabs_visible(tabs, i, 0);
    return i >= 0;
}

/* For a network without voice. The output device stays: swift's sounds use it. */
static const char *const voice[] = {
    "lbl_VolumeIn", "hs_VolumeIn", "tb_ResetInVolume", "wi_InDevice", "lbl_SetupAudioInputDevice", "wi_TestAudio",
    "lbl_SetupAudioLoopback", "fr_TxRx", "lbl_InLevelMeter", "wip_InLevelMeter", "cb_DisableAudioEffects",
    "lbl_VolumeOutCom1", "hs_VolumeOutCom1", "tb_ResetOutVolumeCom1", "lbl_VolumeOutCom2", "hs_VolumeOutCom2",
    "tb_ResetOutVolumeCom2",
};

static void *audio_page, *audio_info; /* main thread */

static void show_voice(void *unused)
{
    static int hidden, hinted;
    char line[200];
    int no, found = 0;
    size_t i;
    void *w;
    sw_str s;
    (void)unused;
    show_state(NULL);
    if (audio_page == NULL)
        return;
    AcquireSRWLockShared(&lock);
    no = now.voice == 0;
    strcpy(line, now.voice_line);
    ReleaseSRWLockShared(&lock);
    if (no != hidden) {
        hidden = no;
        for (i = 0; i < sizeof voice / sizeof voice[0]; i++)
            if ((w = find(audio_page, voice[i])) != NULL) {
                sw.w_set_visible(w, !no);
                found++;
            }
        oan_log("audio page: %d of %d %s", found, (int)(sizeof voice / sizeof voice[0]), no ? "hidden" : "shown");
    }
    /* what the line has to say when nobody is heard */
    if (audio_info != NULL && (line[0] != '\0' || hinted)) {
        hinted = line[0] != '\0';
        sw.w_line_hint(audio_info, sw_qs(&s, line));
        sw.q_str_dtor(&s);
    }
}

void sw_ui_voice(int offered, const char *line)
{
    AcquireSRWLockExclusive(&lock);
    now.voice = offered;
    sw_clean_text(line, 160, now.voice_line, sizeof now.voice_line);
    ReleaseSRWLockExclusive(&lock);
    (void)sw_on_main(show_voice, NULL);
}

void sw_ui_voice_again(void) { (void)sw_on_main(show_voice, NULL); }

/* With the adapter off: its last word on the page would be wrong. */
static void voice_over(void *unused)
{
    (void)unused;
    OAN_TRY_ALWAYS {
        if (audio_info != NULL && ready()) {
            sw_str s;
            sw.w_line_hint(audio_info, sw_qs(&s, "Voice is off: the openfsd adapter has stopped."));
            sw.q_str_dtor(&s);
        }
    } OAN_END;
}

void sw_ui_voice_over(void) { (void)on_main(voice_over, NULL, 1); }

static volatile LONG tones_shown = 1;

/* Also with the adapter off. */
static void show_tones(void *unused)
{
    (void)unused;
    OAN_TRY_ALWAYS {
        static int is = 1;
        int to = tones_shown != 0, n;
        if (to != is && ready()) {
            is = to;
            n = sw_show_tones(sw.g_main_window(), to);
            oan_log("tone switches: %d of 4 %s", n, to ? "shown" : "hidden");
        }
    } OAN_END;
}

void sw_ui_tones(int shown)
{
    InterlockedExchange(&tones_shown, shown != 0);
    (void)on_main(show_tones, NULL, 1);
}

static void CALLBACK change_rest(HWND h, UINT msg, UINT_PTR id, DWORD t)
{
    static int tries, settings, sound, map, data;
    (void)h; (void)msg; (void)t;
    OAN_TRY {
        void *main_window = ready() ? sw.g_main_window() : NULL, *w;
        tries++;
        if (main_window != NULL) {
            if (!settings && (w = find(main_window, "tb_SettingsTrafficNetworkServers")) != NULL) {
                /* the page is in the tab widget's stack: go up by name instead */
                void *tabs = find(main_window, "comp_Settings");
                if (tabs == NULL || !sw.q_inherits(tabs, "QTabWidget"))
                    tabs = find(main_window, "CSettingsComponent");
                if (tabs != NULL && sw.q_inherits(tabs, "QTabWidget")) {
                    settings = hide_tab(tabs, "tb_SettingsTrafficNetworkServers") + hide_tab(tabs, "tb_SettingsTrafficNetwork") +
                               hide(tabs, "pb_Servers") + hide(tabs, "pb_Network");
                    oan_log("settings: %d of 4 hidden", settings);
                }
            }
            if (!sound && (w = find(main_window, "wi_InDevice")) != NULL) {
                audio_page = find(main_window, "comp_DeviceVolume");
                audio_info = find(audio_page, "le_Info");
                if (audio_page == NULL)
                    audio_page = main_window;
                sound = 1;
                show_voice(NULL);
            }
            if (!map && (w = find(main_window, "menu_*Map")) != NULL) {
                sw.w_act_visible(w, 0);
                map = 1;
            }
        }
        /* swift's own launcher fills empty caches from the installed files; whoever starts without it has to */
        if (!data && tries * TRY_MS >= 6000 && web != NULL) {
            data = 2;
            if (!sw.web_has_data(web)) {
                sw_msgs m;
                sw.web_load_files(web, &m, 1);
                sw.msgs_dtor(&m);
                oan_log("aircraft data: read from the installed files");
                data = 1;
            }
        }
        /* swift says so once by itself, but before the last file: a simulator that came earlier then waits for good, and
         * swift does not learn what the own aircraft is */
        if (data == 1 && sw.web_has_data(web)) {
            data = 2;
            sw.web_read(web);
        }
        if ((settings && sound && map && data == 2) || tries >= (data == 1 ? 4 : 1) * TRIES) {
            KillTimer(NULL, id);
            if (!settings || !sound || !map)
                oan_log("not found: %s%s%s", settings ? "" : "settings ", sound ? "" : "audio ", map ? "" : "map");
        }
    } OAN_END;
}

void sw_ui_start(void)
{
    if (SetTimer(NULL, 0, TRY_MS, change_rest) == 0)
        oan_log("no timer for the windows");
}

void sw_on_start(void)
{
    if (ready())
        sw_ui_start();
}
