/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The table of the sweatbox's commands: see cmd.h. */
#include "sweatbox/cmd.h"

#include <string.h>

#include "text/sweatbox.h"

#define AC SBX_C_AIRCRAFT
#define DESK (SBX_C_DESK | SBX_C_EXT)
#define EXT SBX_C_EXT

/* In the order of the help: by group, and in it what is needed first. */
static const sbx_cmd table[] = {
    /* ---- adding ---- */
    {"add", "", "v|i s|m|l|h p|t|j|h RUNWAY MILES|@STAND|-BEARING MILES ALTITUDE [TYPE]",
     TR(sweatbox_cmd_add), "add i l j 28r 12", SBX_G_ADD, 0},
    {"arrivals", "", "RUNWAY COUNT [MILES] [MIX]", TR(sweatbox_cmd_arrivals), "arrivals 28r 6 5 jjt", SBX_G_ADD, EXT},
    {"departures", "", "COUNT [MIX]", TR(sweatbox_cmd_departures), "departures 8 jjjt", SBX_G_ADD, EXT},

    /* ---- on the ground ---- */
    {"taxi", "", "PATH [hs POINTS]", TR(sweatbox_cmd_taxi), "taxi k c d 27 hs 33l", SBX_G_GROUND, AC},
    {"push", "pushback", "[TAXIWAY] [HEADING]", TR(sweatbox_cmd_push), "push f 280", SBX_G_GROUND, AC | EXT},
    {"hold", "stop", "", TR(sweatbox_cmd_hold), "hold", SBX_G_GROUND, AC},
    {"res", "", "", TR(sweatbox_cmd_res), "res", SBX_G_GROUND, AC},
    {"cross", "", "RUNWAY|TAXIWAY|HOLD", TR(sweatbox_cmd_cross), "cross 27", SBX_G_GROUND, AC},
    {"nostop", "nohold", "", TR(sweatbox_cmd_nostop), "nostop", SBX_G_GROUND, AC},
    {"pass", "", "", TR(sweatbox_cmd_pass), "pass", SBX_G_GROUND, AC | EXT},

    /* ---- taking off ---- */
    {"pos", "ph", "", TR(sweatbox_cmd_pos), "pos", SBX_G_TAKEOFF, AC},
    {"hs", "", "", TR(sweatbox_cmd_hs), "hs", SBX_G_TAKEOFF, AC},
    {"cto", "", "[HEADING]", TR(sweatbox_cmd_cto), "cto 140", SBX_G_TAKEOFF, AC},
    {"ctomlt", "", "", TR(sweatbox_cmd_ctomlt), "ctomlt", SBX_G_TAKEOFF, AC},
    {"ctomrt", "", "", TR(sweatbox_cmd_ctomrt), "ctomrt", SBX_G_TAKEOFF, AC},
    {"ctopp", "", "[HEADING]", TR(sweatbox_cmd_ctopp), "ctopp 250", SBX_G_TAKEOFF, AC},
    {"ctoc", "cancel can", "", TR(sweatbox_cmd_ctoc), "ctoc", SBX_G_TAKEOFF, AC},

    /* ---- in the air ---- */
    {"fh", "", "HEADING", TR(sweatbox_cmd_fh), "fh 120", SBX_G_AIR, AC},
    {"tl", "", "HEADING", TR(sweatbox_cmd_tl), "tl 060", SBX_G_AIR, AC},
    {"tr", "", "HEADING", TR(sweatbox_cmd_tr), "tr 060", SBX_G_AIR, AC},
    {"fph", "fch", "", TR(sweatbox_cmd_fph), "fph", SBX_G_AIR, AC},
    {"cm", "dm", "ALTITUDE", TR(sweatbox_cmd_cm), "cm 14000", SBX_G_AIR, AC},
    {"spd", "ds is slow sl speed", "KNOTS", TR(sweatbox_cmd_spd), "spd 250", SBX_G_AIR, AC},
    {"dct", "", "RUNWAY|@STAND|LAT LON", TR(sweatbox_cmd_dct), "dct 53.35 -6.1", SBX_G_AIR, AC | EXT},
    {"app", "", "RUNWAY", TR(sweatbox_cmd_app), "app 28r", SBX_G_AIR, AC | EXT},
    {"orbit", "", "l|r", TR(sweatbox_cmd_orbit), "orbit l", SBX_G_AIR, AC | EXT},
    {"land", "", "[@STAND]", TR(sweatbox_cmd_land), "land @helipad", SBX_G_AIR, AC},

    /* ---- the pattern, landing ---- */
    {"elc", "", "RUNWAY", TR(sweatbox_cmd_elc), "elc 28l", SBX_G_PATTERN, AC},
    {"eld", "", "RUNWAY", TR(sweatbox_cmd_eld), "eld 28l", SBX_G_PATTERN, AC},
    {"elb", "", "RUNWAY", TR(sweatbox_cmd_elb), "elb 28l", SBX_G_PATTERN, AC},
    {"erc", "", "RUNWAY", TR(sweatbox_cmd_erc), "erc 28r", SBX_G_PATTERN, AC},
    {"erd", "", "RUNWAY", TR(sweatbox_cmd_erd), "erd 28r", SBX_G_PATTERN, AC},
    {"erb", "", "RUNWAY", TR(sweatbox_cmd_erb), "erb 28r", SBX_G_PATTERN, AC},
    {"ef", "", "RUNWAY", TR(sweatbox_cmd_ef), "ef 28r", SBX_G_PATTERN, AC},
    {"mlt", "", "", TR(sweatbox_cmd_mlt), "mlt", SBX_G_PATTERN, AC},
    {"mrt", "", "", TR(sweatbox_cmd_mrt), "mrt", SBX_G_PATTERN, AC},
    {"fs", "", "", TR(sweatbox_cmd_fs), "fs", SBX_G_PATTERN, AC},
    {"tg", "", "", TR(sweatbox_cmd_tg), "tg", SBX_G_PATTERN, AC},
    {"sg", "", "[SECONDS]", TR(sweatbox_cmd_sg), "sg 15", SBX_G_PATTERN, AC},
    {"la", "", "", TR(sweatbox_cmd_la), "la", SBX_G_PATTERN, AC},
    {"go", "", "", TR(sweatbox_cmd_go), "go", SBX_G_PATTERN, AC},
    {"ga", "", "", TR(sweatbox_cmd_ga), "ga", SBX_G_PATTERN, AC},
    {"ext", "", "", TR(sweatbox_cmd_ext), "ext", SBX_G_PATTERN, AC},
    {"tc", "tcn", "", TR(sweatbox_cmd_tc), "tc", SBX_G_PATTERN, AC},
    {"td", "tdn", "", TR(sweatbox_cmd_td), "td", SBX_G_PATTERN, AC},
    {"tb", "tbn", "", TR(sweatbox_cmd_tb), "tb", SBX_G_PATTERN, AC},
    {"msa", "", "", TR(sweatbox_cmd_msa), "msa", SBX_G_PATTERN, AC},
    {"mna", "", "", TR(sweatbox_cmd_mna), "mna", SBX_G_PATTERN, AC},
    {"ps", "", "MILES", TR(sweatbox_cmd_ps), "ps 1.5", SBX_G_PATTERN, AC},
    {"ml3", "ml360", "", TR(sweatbox_cmd_ml3), "ml3", SBX_G_PATTERN, AC},
    {"mr3", "mr360", "", TR(sweatbox_cmd_mr3), "mr3", SBX_G_PATTERN, AC},
    {"m2", "m270", "", TR(sweatbox_cmd_m2), "m2", SBX_G_PATTERN, AC},
    {"no270", "", "", TR(sweatbox_cmd_no270), "no270", SBX_G_PATTERN, AC},
    {"mls", "sturn sturns", "[COUNT]", TR(sweatbox_cmd_mls), "mls 3", SBX_G_PATTERN, AC},
    {"mrs", "", "[COUNT]", TR(sweatbox_cmd_mrs), "mrs", SBX_G_PATTERN, AC},
    {"lahso", "", "RUNWAY", TR(sweatbox_cmd_lahso), "lahso 34", SBX_G_PATTERN, AC},
    {"el", "", "", TR(sweatbox_cmd_el), "el", SBX_G_PATTERN, AC},
    {"er", "", "", TR(sweatbox_cmd_er), "er", SBX_G_PATTERN, AC},

    /* ---- transponder, radio ---- */
    {"sq", "", "CODE", TR(sweatbox_cmd_sq), "sq 3401", SBX_G_XPDR, AC},
    {"sqi", "", "CODE", TR(sweatbox_cmd_sqi), "sqi 4306", SBX_G_XPDR, AC},
    {"id", "", "", TR(sweatbox_cmd_id), "id", SBX_G_XPDR, AC},
    {"sn", "", "", TR(sweatbox_cmd_sn), "sn", SBX_G_XPDR, AC},
    {"ss", "", "", TR(sweatbox_cmd_ss), "ss", SBX_G_XPDR, AC},
    {"say", "", "[FREQUENCY] TEXT", TR(sweatbox_cmd_say), "say 118.600 ready for departure", SBX_G_XPDR, AC | EXT},

    /* ---- flight plan ---- */
    {"fp", "", "TYPE ALTITUDE ROUTE", TR(sweatbox_cmd_fp), "fp a320 340 eidw nevri ul975 lifff egll", SBX_G_PLAN, AC},
    {"vp", "", "TYPE ALTITUDE ROUTE", TR(sweatbox_cmd_vp), "vp c172 2500 eidw dct eick", SBX_G_PLAN, AC},
    {"remarks", "", "TEXT", TR(sweatbox_cmd_remarks), "remarks request closed traffic", SBX_G_PLAN, AC},
    {"rename", "", "CALLSIGN", TR(sweatbox_cmd_rename), "rename EIN45P", SBX_G_PLAN, AC | EXT},

    /* ---- the simulation ---- */
    {"p", "pause", "", TR(sweatbox_cmd_p), "p", SBX_G_SIM, 0},
    {"un", "unpause unp u up", "", TR(sweatbox_cmd_un), "un", SBX_G_SIM, 0},
    {"del", "", "", TR(sweatbox_cmd_del), "del", SBX_G_SIM, AC},
    {"delall", "", "", TR(sweatbox_cmd_delall), "delall", SBX_G_SIM, EXT},
    {"in", "", "SECONDS COMMAND", TR(sweatbox_cmd_in), "in 30 cto", SBX_G_SIM, EXT},
    {"back", "", "SECONDS", TR(sweatbox_cmd_back), "back 60", SBX_G_SIM, EXT},
    {"skip", "", "SECONDS", TR(sweatbox_cmd_skip), "skip 120", SBX_G_SIM, EXT},
    {"spacing", "", "[on|off]", TR(sweatbox_cmd_spacing), "spacing off", SBX_G_SIM, EXT},
    {"autodel", "", "[on|off]", TR(sweatbox_cmd_autodel), "autodel off", SBX_G_SIM, EXT},
    {"reports", "", "[on|off]", TR(sweatbox_cmd_reports), "reports off", SBX_G_SIM, EXT},
    {"ops", "stats", "", TR(sweatbox_cmd_ops), "ops", SBX_G_SIM, 0},
    {"seed", "", "NUMBER", TR(sweatbox_cmd_seed), "seed 7", SBX_G_SIM, EXT},

    /* ---- sessions ---- */
    {"help", "", "[COMMAND|GROUP]", TR(sweatbox_cmd_help), "help taxi", SBX_G_SESSION, DESK},
    {"list", "", "[WORD]", TR(sweatbox_cmd_list), "list holding", SBX_G_SESSION, DESK},
    {"info", "", "", TR(sweatbox_cmd_info), "info", SBX_G_SESSION, DESK | AC},
    {"stands", "", "[free]", TR(sweatbox_cmd_stands), "stands free", SBX_G_SESSION, DESK},
    {"sessions", "", "", TR(sweatbox_cmd_sessions), "sessions", SBX_G_SESSION, DESK},
    {"open", "", "[NAME]", TR(sweatbox_cmd_open), "open tower exam", SBX_G_SESSION, DESK},
    {"join", "", "NUMBER|NAME", TR(sweatbox_cmd_join), "join 2", SBX_G_SESSION, DESK},
    {"leave", "", "", TR(sweatbox_cmd_leave), "leave", SBX_G_SESSION, DESK},
    {"close", "", "", TR(sweatbox_cmd_close), "close", SBX_G_SESSION, DESK},
    {"allow", "", "CALLSIGN", TR(sweatbox_cmd_allow), "allow EIDW_I_GND", SBX_G_SESSION, DESK},
    {"who", "", "", TR(sweatbox_cmd_who), "who", SBX_G_SESSION, DESK},
    {"freq", "", "[FREQUENCY]", TR(sweatbox_cmd_freq), "freq 136.975", SBX_G_SESSION, DESK},
    {"sweatbox", "", "[status|on|off|rating NUMBER]", TR(sweatbox_cmd_sweatbox), "sweatbox on", SBX_G_SESSION, DESK},
    {"watch", "", "", TR(sweatbox_cmd_watch), "watch", SBX_G_SESSION, DESK | SBX_C_HIDDEN},

    /* ---- files ---- */
    {"files", "", "[airports|scenarios|saved]", TR(sweatbox_cmd_files), "files airports", SBX_G_FILES, DESK},
    {"airport", "", "[NAME]", TR(sweatbox_cmd_airport), "airport EIDW", SBX_G_FILES,
     DESK},
    {"scenario", "", "NAME", TR(sweatbox_cmd_scenario), "scenario morning departures", SBX_G_FILES, DESK},
    {"save", "", "NAME", TR(sweatbox_cmd_save), "save exam 3", SBX_G_FILES, DESK},
    {"resume", "", "NAME", TR(sweatbox_cmd_resume), "resume exam 3", SBX_G_FILES, DESK},
    {"rm", "", "airport|scenario|saved NAME", TR(sweatbox_cmd_rm), "rm saved exam 3", SBX_G_FILES, DESK},

    /* ---- debugging ---- */
    {"fhn", "", "HEADING", TR(sweatbox_cmd_fhn), "fhn 120", SBX_G_DEBUG, AC},
    {"sln", "isn", "KNOTS", TR(sweatbox_cmd_sln), "sln 210", SBX_G_DEBUG, AC},
    {"getcoords", "", "", TR(sweatbox_cmd_getcoords), "getcoords", SBX_G_DEBUG, AC},
    {"moveto", "", "LAT LON", TR(sweatbox_cmd_moveto), "moveto 53.42 -6.27", SBX_G_DEBUG, AC},
    {"appmode", "", "[approach|tower]", TR(sweatbox_cmd_appmode), "appmode tower", SBX_G_DEBUG, 0},
    {"setairline", "", "[AIRLINE]", TR(sweatbox_cmd_setairline), "setairline EIN", SBX_G_DEBUG, 0},
};

size_t sbx_cmd_count(void) { return sizeof table / sizeof table[0]; }

const sbx_cmd *sbx_cmd_at(size_t i) { return i < sbx_cmd_count() ? &table[i] : NULL; }

const char *sbx_cmd_what(const sbx_cmd *c, text_lang lang) { return text_get(lang, c->what); }

const char *sbx_group_name(int group, text_lang lang)
{
    static const text_ref name[SBX_G_COUNT] = {
        NULL,
        TR(sweatbox_group_adding),
        TR(sweatbox_group_ground),
        TR(sweatbox_group_takeoff),
        TR(sweatbox_group_air),
        TR(sweatbox_group_pattern),
        TR(sweatbox_group_radio),
        TR(sweatbox_group_plan),
        TR(sweatbox_group_simulation),
        TR(sweatbox_group_sessions),
        TR(sweatbox_group_files),
        TR(sweatbox_group_debugging),
    };
    return group > 0 && group < SBX_G_COUNT ? text_get(lang, name[group]) : "";
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static int same(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (lower(a[i]) != lower(b[i]))
            return 0;
    return 1;
}

const sbx_cmd *sbx_cmd_find(const char *word, size_t n)
{
    size_t i;
    if (n == 0)
        return NULL;
    for (i = 0; i < sbx_cmd_count(); i++) {
        const char *a = table[i].aliases;
        if (strlen(table[i].name) == n && same(table[i].name, word, n))
            return &table[i];
        while (*a != '\0') {
            size_t k = strcspn(a, " ");
            if (k == n && same(a, word, n))
                return &table[i];
            a += k + (a[k] == ' ');
        }
    }
    return NULL;
}

static const char *skip_blanks(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

int sbx_cmd_address(const char *line, char *cs, size_t cap, const char **rest)
{
    const char *p = skip_blanks(line);
    size_t n = 0;
    for (; p[n] != '\0' && p[n] != ','; n++) {
        char c = lower(p[n]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') || n == 10)
            return 0;
    }
    if (p[n] != ',' || n < 2 || n >= cap)
        return 0;
    *rest = skip_blanks(p + n + 1u);
    for (cs[n] = '\0'; n > 0; n--) {
        char c = p[n - 1u];
        cs[n - 1u] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
    }
    return 1;
}

/* Does the text of the command that begins here go on to the end of the line? */
static int takes_line(const char *p)
{
    static const char *const text[] = {"say", "remarks", "fp", "vp"};
    const char *rest;
    char cs[16];
    size_t i, k;
    for (;;) {
        if (sbx_cmd_address(p, cs, sizeof cs, &rest))
            p = rest;
        p = skip_blanks(p);
        k = strcspn(p, " \t;");
        if (k != 2 || !same(p, "in", 2))
            break;
        p = skip_blanks(p + k); /* in SECONDS COMMAND */
        p += strcspn(p, " \t;");
    }
    for (i = 0; i < sizeof text / sizeof text[0]; i++)
        if (strlen(text[i]) == k && same(p, text[i], k))
            return 1;
    return 0;
}

const char *sbx_cmd_split(const char *line, char *out, size_t cap)
{
    const char *p = skip_blanks(line);
    size_t n = takes_line(p) ? strlen(p) : strcspn(p, ";");
    const char *next = p[n] == ';' ? p + n + 1u : NULL;
    while (n > 0 && (p[n - 1u] == ' ' || p[n - 1u] == '\t'))
        n--;
    if (n >= cap)
        n = 0;
    if (cap > 0) {
        memcpy(out, p, n);
        out[n] = '\0';
    }
    return next;
}
