/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* IFR clearances (sweatbox/clearance.h, simclear.c), given and flown at the invented airport of nav_world.h. Its departure LUMI1A is
 * at or below 5000 and at most 230 kt at DB402, at or above 6000 at DB403, and at or above 12000 at its transition TEVKA. TOPA2T is at or
 * below 7000 at DB403, where it ends without a transition; with LUMIX it ends there at 14000. */
#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/clearance.h"
#include "sweatbox/fms.h"

#define JETS 6000
#define JET "i l j @S1 B738"

/* ---- the words ---------------------------------------------------------------------------------- */

static const char *again(const char *words)
{
    static char z[SBX_CLR_MAX + 1u];
    sbx_clearance c;
    sbx_clr_bad bad;
    if (sbx_clr_read(words, &c, &bad) != 0) {
        text_snprintf(z, sizeof z, "(%d %s)", bad.why, bad.word);
        return z;
    }
    T_EQ_INT(sbx_clr_write(&c, z, sizeof z), 0);
    return z;
}

static const char *merged(const char *before, const char *now)
{
    static char z[SBX_CLR_MAX + 1u];
    sbx_clearance a, b;
    T_EQ_INT(sbx_clr_read(before, &a, NULL), 0);
    T_EQ_INT(sbx_clr_read(now, &b, NULL), 0);
    sbx_clr_merge(&a, &b);
    T_EQ_INT(sbx_clr_write(&a, z, sizeof z), 0);
    return z;
}

static const char *changed(const char *before, const char *now)
{
    static char z[SBX_CLR_MAX + 1u];
    sbx_clearance a, b;
    T_EQ_INT(sbx_clr_read(before, &a, NULL), 0);
    T_EQ_INT(sbx_clr_read(now, &b, NULL), 0);
    sbx_clr_changes(&a, &b);
    T_EQ_INT(sbx_clr_write(&b, z, sizeof z), 0);
    return z;
}

static int why(const char *words)
{
    sbx_clearance c;
    sbx_clr_bad bad;
    char z[300];
    int rc = sbx_clr_read(words, &c, &bad);
    sbx_clr_why(TEXT_ENGLISH, &bad, z, sizeof z);
    T_ASSERT(z[0] != '\0');
    return rc == 0 ? 0 : bad.why;
}

static const char *height(const char *word)
{
    static char z[40];
    sbx_clr_alt a;
    char w[12];
    if (sbx_clr_altitude(word, 1, &a) != SBX_CLR_OK)
        return "";
    sbx_clr_alt_word(&a, w);
    text_snprintf(z, sizeof z, "%s=%d", w, a.ft);
    return z;
}

static void test_words(void)
{
    T_CASE("the words of a clearance");
    T_EQ_STR(again(""), "");
    T_EQ_STR(again("4321"), "sq 4321");
    T_EQ_STR(again("lumi1a.lumix 4321"), "sid LUMI1A.LUMIX sq 4321");
    T_EQ_STR(again("SQ 0123, sid lumi1a, cvia 10,000 ft, rwy 9l"), "rwy 09L sid LUMI1A cvia 10000 sq 0123");
    T_EQ_STR(again("cvia lumi1a sq 4321"), "sid LUMI1A cvia sq 4321");
    T_EQ_STR(again("to lumix efc 14:32 vectors cm a050 expect fl350 10 min freq 124.300"), "to LUMIX efc 1432 vectors cm 5000 expect FL350 10 freq 124.3");
    T_EQ_STR(again("hdg 90 left unr 900m xalt db402 db403 xspd sq 4321"), "hdg 090 left unr 900m xalt DB402 DB403 xspd sq 4321");
    T_EQ_STR(again("own cvia fl 80 xspd xalt freq 118.175 expect 350"), "own cvia FL80 xalt xspd expect 35000 freq 118.175");
    T_EQ_STR(again("direct lumix cm 050 rte ux14 banor/n0440f370 filed"), "direct LUMIX cm 5000 rte UX14 BANOR/N0440F370 filed");
    T_EQ_STR(again("filed cvia sq 4321"), "cvia sq 4321 rte filed");
    T_EQ_STR(again("cvia sq 4321 filed"), "cvia sq 4321 rte filed");
    T_EQ_STR(again("rh rte xxdb lumix"), "rh rte XXDB LUMIX");
    T_EQ_STR(again("to off rwy off expect off freq off efc off"), "to off efc off rwy off expect off freq off");
    T_CASE("altitudes as people write them everywhere");
    T_EQ_STR(height("5000"), "5000=5000");
    T_EQ_STR(height("5,000ft"), "5000=5000");
    T_EQ_STR(height("050"), "5000=5000");
    T_EQ_STR(height("50"), "5000=5000");
    T_EQ_STR(height("A050"), "5000=5000");
    T_EQ_STR(height("FL80"), "FL80=8000");
    T_EQ_STR(height("f350"), "FL350=35000");
    T_EQ_STR(height("900m"), "900m=3000");
    T_EQ_STR(height("S1130"), "11300m=37100");
    T_EQ_STR(height("m0840"), "8400m=27600");
    T_EQ_STR(height("4321"), "");
    T_EQ_STR(height("FL"), "");
    T_EQ_STR(height("0"), "");
    T_EQ_STR(height("70000"), "");
    T_EQ_STR(height("lumix"), "");
    T_CASE("words that are no clearance, and which one it is");
    T_EQ_INT(why("lumix"), SBX_CLR_WORD);
    T_EQ_INT(why("sq 4321 sq 4322"), SBX_CLR_TWICE);
    T_EQ_INT(why("to"), SBX_CLR_LIMIT_WHAT);
    T_EQ_INT(why("to lumix efc 2460"), SBX_CLR_TIME);
    T_EQ_INT(why("rwy 37"), SBX_CLR_RUNWAY_WHAT);
    T_EQ_INT(why("sid 28l"), 0); /* a name like that could be one */
    T_EQ_INT(why("sid"), SBX_CLR_SID_WHAT);
    T_EQ_INT(why("sid cvia"), SBX_CLR_SID_WHAT);
    T_EQ_INT(why("hdg 361"), SBX_CLR_HEADING_WHAT);
    T_EQ_INT(why("direct"), SBX_CLR_DIRECT_WHAT);
    T_EQ_INT(why("cm high"), SBX_CLR_ALTITUDE_WHAT);
    T_EQ_INT(why("cvia 4321"), SBX_CLR_ALTITUDE_ODD);
    T_EQ_INT(why("cm sq 4321"), SBX_CLR_ALTITUDE_MISSING);
    T_EQ_INT(why("unr"), SBX_CLR_ALTITUDE_MISSING);
    T_EQ_INT(why("cvia xalt a1 a2 a3 a4 a5"), SBX_CLR_FIXES_MANY);
    T_EQ_INT(why("cvia xalt lu-ix"), SBX_CLR_FIX_WHAT);
    T_EQ_INT(why("expect"), SBX_CLR_EXPECT_WHAT);
    T_EQ_INT(why("expect fl350 90"), SBX_CLR_MINUTES);
    T_EQ_INT(why("sq 4381"), SBX_CLR_SQUAWK_WHAT);
    T_EQ_INT(why("sq 7600"), SBX_CLR_SQUAWK_EMERGENCY);
    T_EQ_INT(why("7700"), SBX_CLR_SQUAWK_EMERGENCY);
    T_EQ_INT(why("freq 137.5"), SBX_CLR_FREQUENCY_WHAT);
    T_EQ_INT(why("rte"), SBX_CLR_ROUTE_WHAT);
    T_EQ_INT(why("rte filed lumix"), SBX_CLR_WORD);
    T_CASE("a correction: only what it says changes");
    T_EQ_STR(merged("sid LUMI1A cvia 10000 xspd sq 4321", "cm 5000"), "sid LUMI1A cm 5000 sq 4321");
    T_EQ_STR(merged("sid LUMI1A cvia 10000 sq 4321", "xspd"), "sid LUMI1A cvia 10000 xspd sq 4321");
    T_EQ_STR(merged("to LUMIX efc 1432 sid LUMI1A freq 124.3", "to off freq off sq 1234"), "sid LUMI1A sq 1234");
    T_EQ_STR(merged("to LUMIX efc 1432", "to BANOR"), "to BANOR");
    T_EQ_STR(merged("to LUMIX efc 1432", "efc 1450"), "to LUMIX efc 1450");
    T_EQ_STR(merged("sid LUMI1A.LUMIX", "vectors"), "vectors");
    T_EQ_STR(changed("sid LUMI1A cvia 10000 sq 4321", "sid LUMI1A cvia 10000 sq 4322"), "sq 4322");
    T_EQ_STR(changed("sid LUMI1A cvia 10000 xspd sq 4321", "sid LUMI1A cvia 10000 sq 4321"), "cvia 10000");
    T_EQ_STR(changed("sid LUMI1A cvia sq 4321", "sid LUMI1A cvia sq 4321"), "");
}

static const char *said(const char *words, const char *icao, const char *dest, int whole)
{
    static char z[600];
    sbx_clearance c;
    T_EQ_INT(sbx_clr_read(words, &c, NULL), 0);
    sbx_clr_say(TEXT_ENGLISH, &c, sbx_clr_words(icao), sbx_clr_trans_ft(icao), dest, whole, c.by == SBX_CLR_BY_SID, z, sizeof z);
    return z;
}

/* The parts one behind the other, up to NULL. */
static int is_said(const char *z, const char *const *part)
{
    char all[600] = "", was[600];
    for (; *part != NULL; part++) {
        memcpy(was, all, sizeof was);
        if (was[0] == '\0')
            text_snprintf(all, sizeof all, "%s", *part);
        else
            text_snprintf(all, sizeof all, TE(sweatbox_clearance_join), was, *part);
    }
    T_EQ_STR(z, all);
    return 1;
}

static void test_said(void)
{
    const char *part[9];
    int used[4096], i, k, x;
    size_t n;
    T_CASE("read back in the words and the order of the FAA");
    part[0] = play_text(TE(sweatbox_clearance_say_limit), "KXYZ");
    part[1] = play_text(TE(sweatbox_clearance_say_sid), "LUMI1A");
    part[2] = TE(sweatbox_clearance_say_us_filed);
    part[3] = play_text(TE(sweatbox_clearance_say_us_via_to), "10000 ft");
    part[4] = play_text(TNL(TEXT_ENGLISH, sweatbox_clearance_say_expect_minutes, 10), "FL350", 10);
    part[5] = play_text(TE(sweatbox_clearance_say_us_frequency), 124, 300);
    part[6] = play_text(TE(sweatbox_clearance_say_squawk), 4321);
    part[7] = NULL;
    T_ASSERT(is_said(said("sid lumi1a cvia 10000 expect fl350 10 freq 124.3 sq 4321", "KSFO", "KXYZ", 1), part));
    T_CASE("and in those of ICAO");
    part[2] = play_text(TE(sweatbox_clearance_say_runway), "28R");
    part[3] = TE(sweatbox_clearance_say_icao_filed);
    part[4] = play_text(TE(sweatbox_clearance_say_icao_via_to), "FL080");
    part[5] = part[6];
    part[6] = play_text(TE(sweatbox_clearance_say_icao_frequency), 124, 300);
    T_ASSERT(is_said(said("rwy 28r sid lumi1a cvia fl80 freq 124.3 sq 4321", "EIDW", "KXYZ", 1), part));
    /* "climb to" alone leaves the restrictions of a SID in force there */
    T_ASSERT(strstr(said("sid lumi1a cm 5000 sq 4321", "EIDW", "", 0), T(sweatbox_clearance_say_icao_no_altitudes)) != NULL);
    T_ASSERT(strstr(said("sid lumi1a cvia 5000 sq 4321", "EIDW", "", 0), T(sweatbox_clearance_say_icao_no_altitudes)) == NULL);
    T_ASSERT(strstr(said("vectors cm 5000 sq 4321", "EIDW", "", 0), T(sweatbox_clearance_say_icao_no_altitudes)) == NULL);
    T_ASSERT(strstr(said("sid lumi1a cm 5000 sq 4321", "KSFO", "", 0), T(sweatbox_clearance_say_us_no_altitudes)) == NULL);
    T_CASE("a level where an altitude ends, and only the parts that were said");
    T_EQ_STR(said("cm 23000", "CYYZ", "", 0), play_text(TE(sweatbox_clearance_say_us_maintain), "FL230"));
    T_EQ_STR(said("cm 23000", "EIDW", "", 0), play_text(TE(sweatbox_clearance_say_icao_maintain), "23000 ft"));
    T_EQ_STR(said("cm 900m", "ZBAA", "", 0), play_text(TE(sweatbox_clearance_say_icao_maintain), "900 m"));
    T_CASE("whose words");
    T_EQ_INT(sbx_clr_words("KSFO"), SBX_CLR_US);
    T_EQ_INT(sbx_clr_words("PHNL"), SBX_CLR_US);
    T_EQ_INT(sbx_clr_words("CYYZ"), SBX_CLR_US);
    T_EQ_INT(sbx_clr_words("EIDW"), SBX_CLR_ICAO);
    T_EQ_INT(sbx_clr_words("MMMX"), SBX_CLR_ICAO);
    T_EQ_INT(sbx_clr_words(""), SBX_CLR_ICAO);
    T_EQ_INT(sbx_clr_climb_cancels("EGLL"), 1);
    T_EQ_INT(sbx_clr_climb_cancels("EDDF"), 0);
    T_CASE("codes that are free: none twice, none that means something, until there are none");
    for (n = 0; (x = sbx_code_free(used, n, 7u * (unsigned)n)) != 0 && n < 4096u; n++) {
        T_ASSERT(x >= 1001 && x <= 6777 && x % 100 != 0 && x / 100 != 12 && sbx_code_kind(x) == SBX_CODE_FREE);
        for (i = 0, k = x; i < 4; i++, k /= 10)
            T_ASSERT(k % 10 <= 7);
        for (i = 0; i < (int)n; i++)
            if (used[i] == x)
                break;
        T_EQ_INT(i, (int)n);
        used[n] = x;
    }
    T_ASSERT(n > 2500u && n < 3100u);
}

/* ---- the airport ------------------------------------------------------------------------------------- */

static sbx_sim *world_at(uint64_t seed, int data)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    a.climb_jets_ft = JETS;
    a.climb_props_ft = 4000;
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    if (data) {
        const sbx_nav *n = nav_world();
        T_ASSERT(n != NULL);
        sbx_sim_set_nav(s, n, "world");
        sbx_nav_drop(n);
    }
    return s;
}

static sbx_sim *world(uint64_t seed) { return world_at(seed, 1); }

static double alt(const sbx_sim *s, uint32_t id) { return play_at(s, id)->alt_ft; }

/* A jet on its stand, with that route filed to XXDK at 16000. */
static uint32_t stands(sbx_sim *s, const char *route)
{
    uint32_t id = play_add(s, JET);
    OK(id, play_text("fp b738 160 xxdb %s xxdk", route));
    return id;
}

static void to_runway(sbx_sim *s, uint32_t id)
{
    int i;
    OK(id, "taxi 28L");
    for (i = 0; i < 8 && strcmp(play_at(s, id)->hold_short, "28L") != 0; i++) {
        if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
            OK(id, "cross 16");
        play_run(s, 100.0);
    }
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
}

/* What it did over a fix, and how it climbed. */
typedef struct {
    double at_ft, at_kt;     /* when it passed the fix */
    double most;             /* the highest it was */
    double level_s;          /* so long it kept an altitude below the last one */
    double level_ft;         /* the highest of these */
} climb;

static climb flies(sbx_sim *s, uint32_t id, const char *fix, double secs, double ends)
{
    climb o;
    double t;
    int before = 0;
    memset(&o, 0, sizeof o);
    for (t = 0.0; t < secs; t += 0.2) {
        const sbx_ac *a = play_at(s, id);
        before |= strcmp(a->next, fix) == 0;
        if (before && o.at_ft == 0.0 && strcmp(a->next, fix) != 0) {
            o.at_ft = a->alt_ft;
            o.at_kt = a->ias_kt;
        }
        o.most = fmax(o.most, a->alt_ft);
        if (!a->on_ground && a->alt_ft < ends - 100.0 && fabs(a->vs_fpm) < 50.0) {
            o.level_s += 0.2;
            o.level_ft = a->alt_ft;
        }
        play_step(s);
    }
    return o;
}

#define ENDS_AT(id, ft, o)                                                                                                  \
    do {                                                                                                                    \
        t_checks++;                                                                                                         \
        if (fabs(alt(s, (id)) - (ft)) > 30.0 || (o).most > (ft) + 60.0)                                                      \
            t_fail(__FILE__, __LINE__, "it is at %.0f ft and was at %.0f, want %.0f", alt(s, (id)), (o).most, (double)(ft)); \
    } while (0)
#define BETWEEN(v, low, high)                                                                              \
    do {                                                                                                   \
        t_checks++;                                                                                        \
        if (!((v) >= (low) && (v) <= (high)))                                                              \
            t_fail(__FILE__, __LINE__, #v " is %.1f, want %.1f to %.1f", (double)(v), (double)(low), (double)(high)); \
    } while (0)
#define HAS(id, words) T_EQ_STR(play_at(s, (id))->clr, (words))

/* ---- how high, and how fast ------------------------------------------------------------------------------ */

static void test_flown(void)
{
    /* the clearance; where the climb ends; over DB402 or DB403: from, to so many feet, up to so many knots; where it levels off on the way, or 0 */
    static const struct {
        const char *what, *route, *clr, *fix;
        double ends, low, high, slow, fast;
        int levels;
    } T[] = {
        {"climb via SID: to the airport's top altitude, with all restrictions", "LUMI1A LUMIX KUGAN", "cvia sq 4321", "DB402", JETS, 2000, 5060, 0, 236, 5000},
        {"except maintain more: past the top altitude without a stop there, and the restrictions before it hold", "LUMI1A LUMIX KUGAN", "cvia 10000 sq 4321", "DB402",
         10000, 2000, 5060, 0, 236, 5000},
        {"except maintain less: those above that wait", "LUMI1A LUMIX KUGAN", "cvia 4000 sq 4321", "DB402", 4000, 2000, 4060, 0, 236, 0},
        {"maintain: straight there, the altitudes do not hold, the speeds do", "LUMI1A LUMIX KUGAN", "cm 10000 sq 4321", "DB402", 10000, 5300, 10060, 0, 236, 0},
        {"maintain less than the SID", "LUMI1A LUMIX KUGAN", "cm 3000 sq 4321", "DB402", 3000, 2000, 3060, 0, 236, 0},
        {"unrestricted: neither hold", "LUMI1A LUMIX KUGAN", "unr 10000 sq 4321", "DB402", 10000, 5300, 10060, 240, 256, 0},
        {"one altitude restriction is cancelled", "LUMI1A LUMIX KUGAN", "cvia 10000 xalt db402 sq 4321", "DB402", 10000, 5300, 10060, 0, 236, 0},
        {"all of them", "LUMI1A LUMIX KUGAN", "cvia 10000 xalt sq 4321", "DB402", 10000, 5300, 10060, 0, 236, 0},
        {"the speed restrictions are cancelled, the altitudes hold", "LUMI1A LUMIX KUGAN", "cvia 10000 xspd sq 4321", "DB402", 10000, 2000, 5060, 240, 256, 5000},
        {"one of them", "LUMI1A LUMIX KUGAN", "cvia 10000 xspd db402 sq 4321", "DB402", 10000, 2000, 5060, 240, 256, 5000},
        {"a path that ends at an altitude: that is the top altitude", "TOPA2T KUGAN", "cvia sq 4321", "DB403", 7000, 6000, 7060, 0, 400, 0},
        {"and more than that goes past it, without a stop", "TOPA2T KUGAN", "cvia 11000 sq 4321", "DB403", 11000, 7200, 11060, 0, 400, 0},
        {"a restriction on the way there still holds", "TOPA2T.LUMIX LUMIX KUGAN", "cvia fl160 sq 4321", "DB403", 16000, 6900, 7060, 0, 400, 7000},
        {"in metres", "LUMI1A LUMIX KUGAN", "cm 1200m sq 4321", "DB402", 3900, 2000, 3960, 0, 236, 0},
    };
    size_t i;
    for (i = 0; i < sizeof T / sizeof *T; i++) {
        sbx_sim *s = world(20 + i);
        uint32_t id = stands(s, T[i].route);
        climb o;
        T_CASE(T[i].what);
        OK(id, play_text("clr %s", T[i].clr));
        to_runway(s, id);
        OK(id, "cto");
        o = flies(s, id, T[i].fix, 900.0, T[i].ends);
        ENDS_AT(id, T[i].ends, o);
        BETWEEN(o.at_ft, T[i].low, T[i].high);
        BETWEEN(o.at_kt, T[i].slow, T[i].fast);
        if (T[i].levels) {
            BETWEEN(o.level_s, 2.0, 400.0);
            BETWEEN(o.level_ft, T[i].levels - 30.0, T[i].levels + 30.0);
        } else
            BETWEEN(o.level_s, 0.0, 1.0);
        sbx_sim_free(s);
    }
}

/* ---- given ---------------------------------------------------------------------------------------------- */

/* What the session is, as it is saved. */
static void saved_as(sbx_sim *s, buf *b)
{
    buf_reset(b);
    T_EQ_INT(sbx_sim_save(s, b), 0);
}

/* Refused with that sentence ("" any), and nothing changed. */
static void refused(sbx_sim *s, uint32_t id, const char *line, const char *reason, int at)
{
    buf before, after;
    buf_init(&before, 8u << 20);
    buf_init(&after, 8u << 20);
    saved_as(s, &before);
    t_checks += 3;
    if (play_cmd(s, id, line) == 0)
        t_fail(__FILE__, at, "\"%s\" was done", line);
    else if (play_lines != 1 || !play_like(play_said, reason))
        t_fail(__FILE__, at, "\"%s\": \"%s\" (%u lines), want \"%s\"", line, play_said, play_lines, reason);
    saved_as(s, &after);
    if (!slice_eq(buf_slice(&before), buf_slice(&after)))
        t_fail(__FILE__, at, "\"%s\" was refused, but it changed something", line);
    buf_free(&before);
    buf_free(&after);
}
/* part: which it is about, with the sentence `why`. */
#define NOT(line, part, why) refused(s, id, line, play_text(part, why), __LINE__)

/* The way of its plan, fix by fix. */
static const char *way_of(const sbx_sim *s, uint32_t id)
{
    static char z[2][400];
    static int at;
    static sbx_fms f;
    size_t i, n = 0;
    at = !at;
    z[at][0] = '\0';
    if (sbx_sim_fms(s, id, &f) == 1)
        for (i = 0; i < f.nleg && n < 380u; i++)
            n += (size_t)text_snprintf(z[at] + n, sizeof z[at] - n, "%s ", f.leg[i].name);
    return z[at];
}

/* A departure that was only added has its SID and no destination: the airport that it is cleared to is that, and it goes there as if it had
 * been filed. */
static void test_first_destination(void)
{
    static const struct {
        const char *clr, *filed, *arr, *with; /* with: said to the one that has filed it */
    } IS[] = {{"clr to xxdk sq 4321", "fp b738 160 xxdb topa2t lumix xxdk", "XXDK", "clr sq 4321"},
              {"clr to xxdk sid lumi1a cvia sq 4321", "fp b738 160 xxdb topa2t lumix xxdk", "XXDK", "clr sid lumi1a cvia sq 4321"},
              {"clr to xxdk sq 4321 rte lumi1a lumix cav kugan", "fp b738 160 xxdb lumi1a lumix cav kugan xxdk", "XXDK", "clr sq 4321"},
              {"clr to xxdk sq 4321 rte lumi1a lumix cav kugan xxdk", "fp b738 160 xxdb lumi1a lumix cav kugan xxdk", "XXDK", "clr sq 4321"},
              {"clr to xxdb sq 4321", "fp b738 160 xxdb topa2t lumix xxdb", "XXDB", "clr sq 4321"},   /* and back */
              {"clr to ksfo sq 4321", "fp b738 160 xxdb topa2t lumix ksfo", "KSFO", "clr sq 4321"}}; /* the data does not go so far */
    size_t i;
    sbx_sim *s;
    uint32_t id, other, rev;
    T_CASE("an aircraft without a destination is cleared to one");
    for (i = 0; i < sizeof IS / sizeof IS[0]; i++) {
        s = world(50);
        id = play_add(s, JET);
        other = play_add(s, "i l j @S2 B738");
        T_EQ_STR(play_at(s, id)->arr, "");
        rev = play_at(s, id)->plan_rev;
        OK(id, IS[i].clr);
        T_ASSERT(strstr(play_said, IS[i].arr) != NULL);
        T_EQ_STR(play_at(s, id)->arr, IS[i].arr);
        T_ASSERT(play_at(s, id)->plan_rev != rev); /* the controllers see it in the flight plan */
        T_ASSERT(strstr(play_at(s, id)->clr, "to ") == NULL); /* nothing to stop at */
        OK(other, IS[i].filed);
        OK(other, IS[i].with);
        T_EQ_STR(play_at(s, other)->arr, IS[i].arr);
        T_EQ_STR(way_of(s, id), way_of(s, other));
        play_run(s, 5.0);
        sbx_sim_free(s);
    }

    T_CASE("and what is no destination for it");
    s = world(50);
    id = play_add(s, JET);
    NOT("clr sq 1234 to banor", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_not_in_route), "BANOR"));
    NOT("clr sq 1234 to xxdk cm 300ft", TE(sweatbox_clearance_no_altitude), play_text(TE(sweatbox_refused_below_field), 300.0, 240.0)); /* all or nothing */
    NOT("clr to xxdk sq 1234 rte lumi1a lumix cav kugan xxfa", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_other_destination), "XXFA", "XXDK"));
    OK(id, "clr sq 1234 to lumix"); /* there it holds */
    T_EQ_STR(play_at(s, id)->arr, "");
    HAS(id, "to LUMIX sq 1234");
    OK(id, "clr to xxdk"); /* and now all the way */
    T_EQ_STR(play_at(s, id)->arr, "XXDK");
    HAS(id, "sq 1234");
    NOT("clr to xxfa", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_other_destination), "XXDK", "XXFA"));
    sbx_sim_free(s);

    T_CASE("the same in the air");
    s = world(50);
    id = play_add(s, JET);
    OK(id, "clr sq 4321 cvia");
    to_runway(s, id);
    OK(id, "cto");
    PLAY_WHILE(play_at(s, id)->alt_ft < 3000.0, 400.0) play_step(s);
    T_EQ_STR(play_at(s, id)->arr, "");
    OK(id, "clr to xxdk");
    T_EQ_STR(play_at(s, id)->arr, "XXDK");
    T_ASSERT(strstr(way_of(s, id), "LUMIX XXDK ") != NULL);
    play_run(s, 60.0);
    T_EQ_STR(play_at(s, id)->arr, "XXDK");
    sbx_sim_free(s);
}

static void test_given(void)
{
    sbx_sim *s = world(50);
    uint32_t id = stands(s, "LUMI1A LUMIX CAV KUGAN"), b, v;
    sbx_fms f;
    T_CASE("who has none yet, and who needs none");
    T_EQ_INT(play_at(s, id)->clearance, SBX_CLR_WAITS);
    v = play_add(s, "v l p @S3 C172");
    T_EQ_INT(play_at(s, v)->clearance, SBX_CLR_NEEDS_NONE);
    NO(v, "clr sq 4321", TE(sweatbox_clearance_not_ifr));
    b = play_add(s, "i l j @S2 B738");
    OK(b, "clr");
    T_EQ_STR(play_said, TE(sweatbox_clearance_none));
    T_CASE("all of it at once");
    OK(id, "clr rwy 28l sid lumi1a cvia 10000 expect fl160 10 freq 124.3 sq 4321");
    T_EQ_INT(play_lines, 1);
    HAS(id, "rwy 28L sid LUMI1A cvia 10000 expect FL160 10 sq 4321 freq 124.3");
    T_EQ_INT(play_at(s, id)->clearance, SBX_CLR_GIVEN);
    T_EQ_INT(play_at(s, id)->squawk, 4321);
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    T_EQ_STR(f.sid_trans, "LUMIX");
    T_ASSERT(fabs(play_at(s, id)->sid_top - 10000.0) < 1.0);
    T_CASE("a mistake in one part, and nothing of it is done");
    NOT("clr sid lumi9z cvia 5000 sq 1234", TE(sweatbox_clearance_no_departure), "%s");
    NOT("clr sq 1234 rwy 16", TE(sweatbox_clearance_no_departure), play_text(TE(sweatbox_fms_not_for_runway), "LUMI1A", "16"));
    NOT("clr sq 1234 rwy 09", TE(sweatbox_clearance_no_runway), play_text(TE(sweatbox_refused_runway), "09"));
    NOT("clr sid bano1b rwy 28l sq 1234", TE(sweatbox_clearance_no_departure), "%s");
    NOT("clr sq 1234 cm fl2", TE(sweatbox_clearance_no_altitude), "%s");
    NOT("clr sq 1234 cm 300ft", TE(sweatbox_clearance_no_altitude), play_text(TE(sweatbox_refused_below_field), 300.0, 240.0));
    NOT("clr sq 1234 cvia 9000 xalt lumi", TE(sweatbox_clearance_no_altitude), play_text(TE(sweatbox_clearance_no_restriction), "LUMI"));
    NOT("clr sq 1234 cvia 9000 xspd db403", TE(sweatbox_clearance_no_altitude), play_text(TE(sweatbox_clearance_no_speed_restriction), "DB403"));
    NOT("clr sq 1234 to banor", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_not_in_route), "BANOR"));
    NOT("clr sq 1234 to xxfa", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_other_destination), "XXDK", "XXFA"));
    NOT("clr sq 1234 efc 1432", TE(sweatbox_clearance_no_limit), "%s");
    NOT("clr sq 1234 direct ostim", TE(sweatbox_clearance_no_departure), play_text(TE(sweatbox_clearance_not_in_route), "OSTIM"));
    NOT("clr sq 1234 rte ostim filed", TE(sweatbox_clearance_no_route), "%s");
    NOT("clr sq 1234 rte lumix nowhr", TE(sweatbox_clearance_no_route), "%s");
    NOT("clr sq 7600", TE(sweatbox_clearance_no_squawk), "%s");
    NOT("clr sq 1238", TE(sweatbox_clearance_no_squawk), "%s");
    NOT("clr freq 200.1 sq 1234", TE(sweatbox_clearance_no_frequency), "%s");
    HAS(id, "rwy 28L sid LUMI1A cvia 10000 expect FL160 10 sq 4321 freq 124.3");
    T_CASE("a correction changes what it says");
    OK(id, "clr cm 5000");
    HAS(id, "rwy 28L sid LUMI1A cm 5000 expect FL160 10 sq 4321 freq 124.3");
    OK(id, "clr sid lumi1a.tevka");
    HAS(id, "rwy 28L sid LUMI1A.TEVKA cm 5000 expect FL160 10 sq 4321 freq 124.3");
    T_CASE("the other commands keep it in step");
    OK(id, "sq 1234");
    OK(id, "cvia");
    HAS(id, "rwy 28L sid LUMI1A.TEVKA cvia expect FL160 10 sq 1234 freq 124.3");
    OK(id, "cvia 9000");
    OK(id, "sid lumi1a.lumix");
    HAS(id, "rwy 28L sid LUMI1A.LUMIX cvia 9000 expect FL160 10 sq 1234 freq 124.3");
    OK(id, "asfiled");
    HAS(id, "sq 1234 freq 124.3 rte filed");
    OK(id, "clr off");
    HAS(id, "");
    T_EQ_INT(play_at(s, id)->clearance, SBX_CLR_WAITS);
    OK(id, "cvia"); /* these alone are no clearance */
    OK(id, "sq 1234");
    HAS(id, "");
    OK(id, "asfiled");
    HAS(id, "rte filed");
    T_CASE("codes that are odd: done, and it says so");
    OK(id, "clr sq 7000");
    T_ASSERT(play_lines == 2 && play_like(play_said, play_text(TE(sweatbox_clearance_code_vfr), 7000)));
    OK(b, "clr sq 2000 cm 4000");
    T_EQ_INT(play_lines, 1);
    OK(b, "clr sq 4455");
    OK(id, "clr sq 4455");
    T_ASSERT(play_lines == 2 && play_like(play_said, play_text(TE(sweatbox_clearance_code_taken), play_at(s, b)->callsign, 4455)));
    T_CASE("nobody has named a runway: the SID decides");
    v = play_add(s, "i l j @S4 A320");
    OK(v, "rte lumi1a/28l lumix");
    T_EQ_INT(sbx_sim_fms(s, v, &f), 1);
    T_EQ_STR(f.rwy_dep, "28L");
    OK(v, "clr sid bano1b sq 3301");
    T_ASSERT(play_lines == 2 && play_like(play_said, play_text(TE(sweatbox_clearance_runway_of_sid), "BANO1B", "10L")));
    T_EQ_INT(sbx_sim_fms(s, v, &f), 1);
    T_EQ_STR(f.sid, "BANO1B");
    T_EQ_STR(f.rwy_dep, "10L");
    OK(v, "clr sid bano1b sq 3301"); /* now it has the right one */
    T_EQ_INT(play_lines, 1);
    OK(v, "clr rwy 28r sid lumi1a");
    T_CASE("cleared by radar vectors, on its own, or straight to a fix");
    OK(id, "clr vectors cm 4000");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "");
    NOT("clr cvia", TE(sweatbox_clearance_no_altitude), TE(sweatbox_clearance_via_what));
    OK(id, "clr sid lumi1a");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    OK(id, "clr direct kugan");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "");
    T_EQ_STR(f.leg[0].name, "KUGAN");
    sbx_sim_free(s);
    T_CASE("routes: as filed, a new beginning, a new one");
    s = world(51);
    id = stands(s, "LUMIX CAV KUGAN");
    OK(id, "clr rte tevka lumix filed sq 4321");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.leg[0].name, "TEVKA");
    T_EQ_STR(f.leg[1].name, "LUMIX");
    HAS(id, "sq 4321 rte TEVKA LUMIX filed");
    OK(id, "clr rte rosdi kugan");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.leg[0].name, "ROSDI");
    T_EQ_STR(f.leg[1].name, "KUGAN");
    T_CASE("a SID that is not in the route: the one from its runway");
    OK(id, "clr rte lumix kugan");
    OK(id, "clr rwy 28r cvia 7000");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_ASSERT(f.sid[0] != '\0');
    T_CASE("another flight plan: it is cleared for that one, or needs a new one");
    play_heard[0] = '\0';
    OK(id, "clr sid lumi1a to lumix");
    T_EQ_INT(sbx_sim_amend(s, id, NULL, NULL, NULL, 17000, 'I', "LUMIX TEVKA", NULL), 0);
    T_ASSERT(play_at(s, id)->clr[0] != '\0');
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "LUMI1A");
    T_EQ_INT(sbx_sim_amend(s, id, NULL, NULL, NULL, 17000, 'I', "KUGAN", NULL), 0);
    HAS(id, "");
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_clearance_gone), play_at(s, id)->callsign)));
    sbx_sim_free(s);
}

/* Without navigation data nothing can be checked, and the rest holds. */
static void test_no_data(void)
{
    sbx_sim *s = world_at(60, 0);
    uint32_t id = stands(s, "LUMI1A LUMIX KUGAN");
    climb o;
    T_CASE("without navigation data");
    OK(id, "clr sid lumi1a cm 9000 sq 4321");
    T_EQ_INT(play_lines, 2);
    T_EQ_STR(play_said, TE(sweatbox_clearance_no_data));
    HAS(id, "sid LUMI1A cm 9000 sq 4321");
    OK(id, "clr cvia 8000 to lumix rte lumix filed");
    T_EQ_STR(play_said, TE(sweatbox_clearance_no_data));
    to_runway(s, id);
    OK(id, "cto");
    o = flies(s, id, "", 400.0, 8000.0);
    ENDS_AT(id, 8000, o);
    BETWEEN(o.level_s, 0.0, 1.0);
    sbx_sim_free(s);
}

/* ---- by which way ------------------------------------------------------------------------------------------- */

static double off(double a, double b) { return fabs(fmod(a - b + 540.0, 360.0) - 180.0); }

static void test_ways(void)
{
    sbx_sim *s = world(70);
    uint32_t id = stands(s, "LUMI1A LUMIX KUGAN");
    double t;
    T_CASE("radar vectors: it keeps the runway's heading until it is told one");
    OK(id, "clr vectors cm 4000 sq 4321");
    to_runway(s, id);
    OK(id, "cto");
    (void)flies(s, id, "", 200.0, 4000.0);
    T_ASSERT(off(play_at(s, id)->hdg, 275.0) < 1.0);
    sbx_sim_delete_all(s);
    T_CASE("a heading, by the side that was said");
    id = stands(s, "LUMI1A LUMIX KUGAN");
    OK(id, "clr hdg 090 left cm 4000");
    to_runway(s, id);
    OK(id, "cto");
    UNTIL(id, SBX_ST_DEPARTING, 100);
    for (t = 0.0; t < 200.0 && off(play_at(s, id)->hdg, 180.0) > 5.0; t += 0.2) {
        T_ASSERT(off(play_at(s, id)->hdg, 0.0) > 40.0); /* 28L to 090 by the south */
        play_step(s);
    }
    (void)flies(s, id, "", 150.0, 4000.0);
    T_ASSERT(off(play_at(s, id)->hdg, 87.0) < 1.0);
    sbx_sim_delete_all(s);
    T_CASE("the heading that comes with the clearance for take-off is newer");
    id = stands(s, "LUMI1A LUMIX KUGAN");
    OK(id, "clr hdg 090 left cm 4000");
    to_runway(s, id);
    OK(id, "cto 300");
    (void)flies(s, id, "", 200.0, 4000.0);
    T_ASSERT(off(play_at(s, id)->hdg, 297.0) < 1.0);
    sbx_sim_delete_all(s);
    T_CASE("on its own: along its route, without the SID");
    id = stands(s, "LUMI1A LUMIX KUGAN");
    OK(id, "clr own cm 5000");
    to_runway(s, id);
    OK(id, "cto");
    (void)flies(s, id, "", 60.0, 5000.0);
    T_EQ_STR(play_at(s, id)->next, "LUMIX");
    T_CASE("the cleared frequency is the one it changes to");
    OK(id, "clr freq 124.3");
    OK(id, "contact");
    T_EQ_INT((int)play_at(s, id)->contact_khz, 124300);
    sbx_sim_free(s);
}

/* ---- as far as a fix ---------------------------------------------------------------------------------------------- */

static int holds(const sbx_sim *s, uint32_t id)
{
    return play_at(s, id)->lnav == LNAV_HOLD;
}

static void test_limit(void)
{
    sbx_sim *s = world(80);
    uint32_t id;
    double t;
    T_CASE("a limit on the way: it holds there");
    id = stands(s, "LUMI1A LUMIX KUGAN");
    NOT("clr to lumix efc 1432 sq 4321", TE(sweatbox_clearance_no_limit), TE(sweatbox_navcmd_time_unknown));
    OK(id, "clr to lumix cvia fl160 sq 4321");
    HAS(id, "to LUMIX cvia FL160 sq 4321");
    to_runway(s, id);
    OK(id, "cto");
    PLAY_WHILE(!holds(s, id), 1500)
        play_step(s);
    play_run(s, 500.0);
    T_ASSERT(holds(s, id));
    T_CASE("cleared on to its destination: it leaves the hold");
    OK(id, "clr to xxdk");
    HAS(id, "cvia FL160 sq 4321");
    for (t = 0.0; t < 500.0 && strcmp(play_at(s, id)->next, "KUGAN") != 0; t += 0.2)
        play_step(s);
    T_EQ_STR(play_at(s, id)->next, "KUGAN");
    sbx_sim_delete_all(s);
    T_CASE("with a time to expect a further clearance: then it goes on by itself");
    id = stands(s, "LUMI1A LUMIX KUGAN");
    sbx_sim_set_utc(s, 12 * 3600);
    OK(id, "clr to lumix efc 1230 cvia fl160");
    HAS(id, "to LUMIX efc 1230 cvia FL160");
    NOT("clr efc 1150", TE(sweatbox_clearance_no_limit), "%s");
    sbx_sim_set_utc(s, -1);
    to_runway(s, id);
    OK(id, "cto");
    PLAY_WHILE(!holds(s, id), 1500)
        play_step(s);
    PLAY_WHILE(strcmp(play_at(s, id)->next, "KUGAN") != 0, 2100)
        play_step(s);
    T_CASE("the limit is taken back before it goes");
    sbx_sim_delete_all(s);
    id = stands(s, "LUMI1A LUMIX KUGAN");
    OK(id, "clr to lumix");
    OK(id, "clr to off sq 4321");
    HAS(id, "sq 4321");
    {
        sbx_fms f;
        size_t i;
        T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
        for (i = 0; i < f.nleg; i++)
            T_ASSERT(!(f.leg[i].flags & SBX_FL_HOLD));
    }
    sbx_sim_free(s);
}

/* ---- corrected in the air ---------------------------------------------------------------------------------------------- */

static uint32_t climbing(sbx_sim *s, const char *clr, double to)
{
    uint32_t id = stands(s, "LUMI1A LUMIX KUGAN");
    OK(id, play_text("clr %s", clr));
    to_runway(s, id);
    OK(id, "cto");
    PLAY_WHILE(alt(s, id) < to, 300)
        play_step(s);
    return id;
}

static void test_air(void)
{
    sbx_sim *s = world(90);
    uint32_t id;
    climb o;
    T_CASE("in the air: higher by the SID, its restrictions hold");
    id = climbing(s, "cvia 4000 sq 4321", 3900.0);
    OK(id, "clr cvia 9000");
    HAS(id, "cvia 9000 sq 4321");
    o = flies(s, id, "DB402", 500.0, 9000.0);
    ENDS_AT(id, 9000, o);
    BETWEEN(o.at_ft, 4000.0, 5060.0);
    sbx_sim_delete_all(s);
    T_CASE("in the air: maintain, and they do not");
    id = climbing(s, "cvia 4000 sq 4321", 3000.0);
    OK(id, "clr cm 9000");
    o = flies(s, id, "DB402", 500.0, 9000.0);
    ENDS_AT(id, 9000, o);
    BETWEEN(o.at_ft, 5300.0, 9060.0);
    BETWEEN(o.at_kt, 0.0, 236.0);
    sbx_sim_delete_all(s);
    T_CASE("in the air: unrestricted");
    id = climbing(s, "cvia sq 4321", 3000.0);
    OK(id, "clr unr fl100");
    o = flies(s, id, "DB402", 500.0, 10000.0);
    ENDS_AT(id, 10000, o);
    BETWEEN(o.at_ft, 5300.0, 10060.0);
    BETWEEN(o.at_kt, 237.0, 256.0);
    sbx_sim_delete_all(s);
    T_CASE("in the air: the restrictions are cancelled, all and one");
    id = climbing(s, "cvia 9000 sq 4321", 3000.0);
    OK(id, "clr xalt db402");
    HAS(id, "cvia 9000 xalt DB402 sq 4321");
    o = flies(s, id, "DB402", 500.0, 9000.0);
    ENDS_AT(id, 9000, o);
    BETWEEN(o.at_ft, 5300.0, 9060.0);
    sbx_sim_delete_all(s);
    id = climbing(s, "cvia 9000 sq 4321", 3000.0);
    OK(id, "clr cvia 9000 xalt xspd");
    o = flies(s, id, "DB402", 500.0, 9000.0);
    ENDS_AT(id, 9000, o);
    BETWEEN(o.at_ft, 5300.0, 9060.0);
    BETWEEN(o.at_kt, 237.0, 256.0);
    T_CASE("altitudes in the other commands, as people write them everywhere");
    OK(id, "cm a080");
    HAS(id, "cm 8000 xspd sq 4321");
    OK(id, "cm 2700m");
    T_ASSERT(fabs(play_at(s, id)->want_alt - 8900.0) < 1.0);
    HAS(id, "cm 8900 xspd sq 4321");
    OK(id, "clr cvia 9000 xalt xspd");
    T_CASE("in the air: what is too late, and nothing changes");
    NOT("clr rwy 28r sq 1234", TE(sweatbox_clearance_no_runway), TE(sweatbox_clearance_runway_airborne));
    NOT("clr sq 1234 vectors", TE(sweatbox_clearance_no_departure), TE(sweatbox_clearance_heading_airborne));
    NOT("clr sq 1234 cm 9000 direct nowhr", TE(sweatbox_clearance_no_departure), "%s");
    NOT("clr rte kugan filed sq 1234 to banor", TE(sweatbox_clearance_no_limit), play_text(TE(sweatbox_clearance_not_in_route), "BANOR"));
    NOT("clr rte kugan sq 1234 to banor", TE(sweatbox_clearance_no_route), "%s");
    T_CASE("in the air: straight to a fix, another route, and a limit");
    OK(id, "clr direct kugan cm 10000");
    play_run(s, 5.0);
    T_EQ_STR(play_at(s, id)->next, "KUGAN");
    OK(id, "clr direct tevka rte tevka kugan filed to tevka");
    play_run(s, 5.0);
    T_EQ_STR(play_at(s, id)->next, "TEVKA");
    PLAY_WHILE(!holds(s, id), 2500)
        play_step(s);
    sbx_sim_free(s);
}

/* ---- kept ------------------------------------------------------------------------------------------------------------------ */

static void test_kept(void)
{
    static const char all[] = "rwy 28L sid LUMI1A cvia 9000 xspd DB402 expect FL160 10 sq 4321 freq 124.3";
    sbx_sim *s = world(95);
    const sbx_nav *n = nav_world();
    uint32_t id = stands(s, "LUMI1A LUMIX KUGAN");
    buf saved;
    char err[200] = "";
    climb o;
    buf_init(&saved, 8u << 20);
    T_CASE("a clearance is saved and loaded");
    OK(id, play_text("clr %s", all));
    saved_as(s, &saved);
    T_CASE("and it is as it was after going back");
    play_run(s, 12.0);
    OK(id, "clr sq 1234 cm 5000 freq off");
    play_run(s, 28.0);
    HAS(id, "rwy 28L sid LUMI1A cm 5000 expect FL160 10 sq 1234");
    OK(0, "back 40");
    HAS(id, all);
    T_EQ_INT(play_at(s, id)->squawk, 4321);
    T_EQ_INT(play_at(s, id)->clearance, SBX_CLR_GIVEN);
    sbx_sim_free(s);
    s = play_start(6);
    T_EQ_INT(sbx_sim_load(s, buf_slice(&saved), err, sizeof err), 0);
    T_EQ_STR(err, "");
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    id = sbx_sim_at(s, 0)->id;
    HAS(id, all);
    T_EQ_INT(play_at(s, id)->clearance, SBX_CLR_GIVEN);
    sbx_sim_set_paused(s, 0);
    sbx_check_init(&play_check);
    to_runway(s, id);
    OK(id, "cto");
    o = flies(s, id, "DB402", 600.0, 9000.0);
    ENDS_AT(id, 9000, o);
    BETWEEN(o.at_ft, 2000.0, 5060.0);
    BETWEEN(o.at_kt, 237.0, 256.0);
    sbx_sim_free(s);
    buf_free(&saved);
}

void suite_sbx_clearance(void)
{
    test_words();
    test_said();
    test_flown();
    test_given();
    test_first_destination();
    test_no_data();
    test_ways();
    test_limit();
    test_air();
    test_kept();
}
