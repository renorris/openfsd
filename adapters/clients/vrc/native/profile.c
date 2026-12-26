/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */
/* The connect dialog keeps seven values in the client's profile, among them
 * the user's VATSIM certificate and password, and the profile is written to
 * disk later. While the adapter runs, those seven keys are answered from
 * here and written here: what the profile holds is neither read nor changed,
 * whoever asks for it. Only the callsign, facility and rating last used are
 * kept, in the adapter's own state directory. */
#include "vrc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"

/* The client's real functions (oan_target.real): for every key but the seven. */
void *(OAN_THISCALL *o_get_string)(void *, vstr *, vstr);
int (OAN_THISCALL *o_get_int)(void *, vstr);
void (OAN_THISCALL *o_set_string)(void *, vstr, vstr);
void (OAN_THISCALL *o_set_int)(void *, vstr, int);
void (OAN_THISCALL *o_set_dirty)(void *, int);

static struct {
    char callsign[16];
    int facility, rating;
    char net[44], net_full[256], cid[12], real_name[51], person[256];
} P = {"", 0, 1, "openfsd", "openfsd", "0", "", ""};

/* One line of plain text: no control characters, cut at a character. */
static void clean(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    for (; in != NULL && *in != '\0' && n + 1u < cap; in++)
        if ((unsigned char)*in >= 0x20u && *in != 0x7f)
            out[n++] = *in;
    if (in != NULL && *in != '\0')
        while (n > 0 && ((unsigned char)out[n - 1u] & 0xc0u) == 0x80u)
            n--; /* a cut UTF-8 sequence */
    if (n > 0 && ((unsigned char)out[n - 1u] & 0xc0u) == 0xc0u)
        n--;
    out[n] = '\0';
}

static int state_path(char *out, size_t cap)
{
    const char *d = oan_get_settings()->state_dir;
    int n;
    if (d == NULL || d[0] == '\0')
        return -1;
    n = snprintf(out, cap, "%s\\last-position.txt", d);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static void load(void)
{
    char path[1024], line[64];
    FILE *f;
    if (state_path(path, sizeof path) != 0 || (f = file_open(path, "r")) == NULL)
        return;
    while (fgets(line, sizeof line, f) != NULL) {
        int v;
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "callsign=", 9) == 0 && strlen(line + 9) <= 10u)
            clean(P.callsign, sizeof P.callsign, line + 9);
        else if (sscanf(line, "facility=%d", &v) == 1 && v >= 0 && v <= 6)
            P.facility = v;
        else if (sscanf(line, "rating=%d", &v) == 1 && v >= 1 && v <= 12)
            P.rating = v;
    }
    fclose(f);
}

static void save(void)
{
    char path[1024];
    FILE *f;
    if (state_path(path, sizeof path) != 0 || (f = file_open(path, "w")) == NULL)
        return;
    fprintf(f, "callsign=%s\nfacility=%d\nrating=%d\n", P.callsign, P.facility, P.rating);
    fclose(f);
}

void profile_init(void)
{
    const oan_settings *s = oan_get_settings();
    clean(P.real_name, sizeof P.real_name, s->real_name);
    (void)snprintf(P.cid, sizeof P.cid, "%lu", (unsigned long)s->cid);
    if (P.real_name[0] == '\0') /* the client insists on one */
        (void)snprintf(P.real_name, sizeof P.real_name, "%s", P.cid);
    clean(P.person, sizeof P.person, s->real_name);
    if (s->network != NULL && s->network[0] != '\0') {
        clean(P.net_full, sizeof P.net_full, s->network);
        clean(P.net, 41, s->network);
        if (strlen(P.net) < strlen(P.net_full))
            memcpy(P.net + strlen(P.net), "\xe2\x80\xa6", 4); /* ... */
    }
    load();
}

const char *profile_callsign(void) { return P.callsign; }
const char *net_name(void) { return P.net; }

/* Takes one character off the end and puts "..." there: 0 when too little would be left. */
static int shorten(char *s)
{
    size_t n = strlen(s);
    int k;
    if (n >= 3u && memcmp(s + n - 3u, "\xe2\x80\xa6", 3) == 0)
        n -= 3u;
    for (k = 0; k < 1 || (n > 0 && s[n - 1u] == ' '); k++) {
        while (n > 0 && ((unsigned char)s[n - 1u] & 0xc0u) == 0x80u)
            n--;
        if (n > 0)
            n--;
    }
    if (n < 4u)
        return 0;
    memcpy(s + n, "\xe2\x80\xa6", 4); /* over at least one byte: the room for three is the caller's */
    return 1;
}
/* "network . name (CID)", as wide as there is room for: the longer of the two names gives way, the CID never. */
void net_line(char *out, size_t cap, int room, int (*width)(void *, const char *), void *ud)
{
    char net[260], person[260];
    (void)snprintf(net, sizeof net, "%s", P.net_full);
    (void)snprintf(person, sizeof person, "%s", P.person);
    for (;;) {
        char *longer;
        if (person[0] != '\0')
            (void)snprintf(out, cap, "%s \xc2\xb7 %s (%s)", net, person, P.cid);
        else
            (void)snprintf(out, cap, "%s \xc2\xb7 %s", net, P.cid);
        if (room <= 0 || width(ud, out) <= room)
            return;
        longer = width(ud, net) >= width(ud, person) ? net : person;
        if (!shorten(longer) && !shorten(longer == net ? person : net))
            return; /* then the control cuts it */
    }
}

/* ---- the overlay --------------------------------------------------------- */

enum { K_NONE = 0, K_CALLSIGN, K_REALNAME, K_CID, K_PASSWORD, K_SERVER, K_FACILITY, K_RATING };
static int key_of(const vstr *k)
{
    static const char *const N[] = {NULL, "Callsign", "RealName", "CID", "Password", "Server", "Facility", "Rating"};
    int i;
    for (i = 1; i < (int)(sizeof N / sizeof N[0]); i++)
        if (k->len == strlen(N[i]) && memcmp(vs(k), N[i], k->len) == 0)
            return i;
    return K_NONE;
}

static void drop(vstr *s) /* a by-value argument is the callee's to free */
{
    if (s->cap > 15u)
        f_delete(s->u.ptr, (size_t)s->cap + 1u);
    s->len = 0;
    s->cap = 15u;
    s->u.buf[0] = '\0';
}

void *OAN_THISCALL d_get_string(void *self, vstr *ret, vstr key)
{
    const char *v;
    switch (key_of(&key)) {
    case K_CALLSIGN: v = P.callsign; break;
    case K_REALNAME: v = vrc_ansi(P.real_name); break;
    case K_CID: v = P.cid; break;
    case K_PASSWORD: v = "openfsd"; break; /* never sent: the session logs in by itself */
    case K_SERVER: v = vrc_ansi(P.net); break;
    default: return o_get_string(self, ret, key);
    }
    drop(&key);
    ret->len = 0;
    ret->cap = 15u;
    ret->u.buf[0] = '\0';
    f_assign(ret, v, strlen(v));
    return ret;
}

int OAN_THISCALL d_get_int(void *self, vstr key)
{
    int k = key_of(&key);
    if (k != K_FACILITY && k != K_RATING)
        return o_get_int(self, key);
    drop(&key);
    return k == K_FACILITY ? P.facility : P.rating;
}

void OAN_THISCALL d_set_string(void *self, vstr key, vstr val)
{
    int k = key_of(&key);
    if (k == K_NONE || k == K_FACILITY || k == K_RATING) {
        o_set_string(self, key, val);
        return;
    }
    if (k == K_CALLSIGN) {
        clean(P.callsign, sizeof P.callsign, vs(&val));
        CharUpperA(P.callsign);
        save();
    }
    drop(&key);
    drop(&val);
}

void OAN_THISCALL d_set_int(void *self, vstr key, int val)
{
    int k = key_of(&key);
    if (k != K_FACILITY && k != K_RATING) {
        o_set_int(self, key, val);
        return;
    }
    drop(&key);
    if (k == K_FACILITY)
        P.facility = val;
    else
        P.rating = val;
    save();
}

/* Once the adapter is off: the seven keys hold nothing and take nothing. */
void *OAN_THISCALL r_get_string(void *self, vstr *ret, vstr key)
{
    int k = key_of(&key);
    if (k == K_NONE || k == K_FACILITY || k == K_RATING)
        return o_get_string(self, ret, key);
    drop(&key);
    ret->len = 0;
    ret->cap = 15u;
    ret->u.buf[0] = '\0';
    return ret;
}
int OAN_THISCALL r_get_int(void *self, vstr key)
{
    int k = key_of(&key);
    if (k != K_FACILITY && k != K_RATING)
        return o_get_int(self, key);
    drop(&key);
    return k == K_RATING; /* the first of each */
}
void OAN_THISCALL r_set_string(void *self, vstr key, vstr val)
{
    int k = key_of(&key);
    if (k == K_NONE || k == K_FACILITY || k == K_RATING) {
        o_set_string(self, key, val);
        return;
    }
    drop(&key);
    drop(&val);
}
void OAN_THISCALL r_set_int(void *self, vstr key, int val)
{
    int k = key_of(&key);
    if (k != K_FACILITY && k != K_RATING)
        o_set_int(self, key, val);
    else
        drop(&key);
}

/* The dialog marks the profile as changed when its values differ. They are
 * not in the profile: no "save changes?" on exit, nothing to write. */
void OAN_THISCALL d_set_dirty(void *self, int on)
{
    if (!G.dialog_command)
        o_set_dirty(self, on);
}

/* ---- the window title (here: it is only text, so the host test can run it) ---- */

/* The client writes "... - Not connected" or "... - Connected to server: X",
 * then what its filters and quick look do. Only the connection's part is
 * replaced. 0: no such part in the title. */
int ui_title(const char *t, const char *net, const char *say, char *out, size_t cap)
{
    static const char *const CUT[] = {" - Not connected", " - Connected to server: "};
    static const char *const REST[] = {" - Filters Enabled", " - Filters Disabled", " - Quicklook Enabled"};
    const char *at = NULL, *rest = NULL;
    size_t i;
    int n;
    for (i = 0; i < 2 && at == NULL; i++)
        at = strstr(t, CUT[i]);
    if (at == NULL)
        return 0;
    for (i = 0; i < 3; i++) {
        const char *r = strstr(at, REST[i]);
        if (r != NULL && (rest == NULL || r < rest))
            rest = r;
    }
    n = snprintf(out, cap, "%.*s - %s: %s%s", (int)(at - t), t, net, say, rest != NULL ? rest : "");
    return n > 0 && (size_t)n < cap;
}

#ifdef VRC_TEST_FAULT
void test_fault(const char *where)
{
    volatile uintptr_t at = 16u; /* a plain access violation */
    char path[1024];
    (void)snprintf(path, sizeof path, "%s\\fault-%s", oan_get_settings()->state_dir, where);
    if (file_remove(path) == 0) {
        oan_log("TEST: a forced fault (%s)", where);
        *(volatile int *)at = 1;
    }
}
#endif
