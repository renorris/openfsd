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
    {"add", "", "v|i s|m|l|h p|t|j|h RUNWAY MILES|@STAND|-BEARING MILES ALTITUDE|STAR|FIX [ALTITUDE] [TYPE]",
     TR(sweatbox_cmd_add), "add i l j 28r 12", SBX_G_ADD, 0},
    {"arrivals", "", "RUNWAY|STAR|FIX COUNT [MILES] [MIX]", TR(sweatbox_cmd_arrivals), "arrivals 28r 6 5 jjt", SBX_G_ADD, EXT},
    {"departures", "", "COUNT [MIX]", TR(sweatbox_cmd_departures), "departures 8 jjjt", SBX_G_ADD, EXT},

    /* ---- on the ground ---- */
    {"taxi", "", "PATH [hs POINTS]", TR(sweatbox_cmd_taxi), "taxi k c d 27 hs 33l", SBX_G_GROUND, AC},
    {"push", "pushback", "[TAXIWAY] [HEADING]", TR(sweatbox_cmd_push), "push f 280", SBX_G_GROUND, AC | EXT},
    {"hold", "stop", "", TR(sweatbox_cmd_hold), "hold", SBX_G_GROUND, AC},
    {"res", "", "", TR(sweatbox_cmd_res), "res", SBX_G_GROUND, AC},
    {"cross", "", "RUNWAY|TAXIWAY|HOLD", TR(sweatbox_cmd_cross), "cross 27", SBX_G_GROUND, AC},
    {"nostop", "nohold", "", TR(sweatbox_cmd_nostop), "nostop", SBX_G_GROUND, AC},
    {"pass", "", "", TR(sweatbox_cmd_pass), "pass", SBX_G_GROUND, AC | EXT},
    {"tspd", "", "[KNOTS|normal]", TR(sweatbox_cmd_tspd), "tspd 15", SBX_G_GROUND, AC | EXT},

    /* ---- taking off ---- */
    {"pos", "ph", "", TR(sweatbox_cmd_pos), "pos", SBX_G_TAKEOFF, AC},
    {"hs", "", "", TR(sweatbox_cmd_hs), "hs", SBX_G_TAKEOFF, AC},
    {"cto", "", "[HEADING|rh]", TR(sweatbox_cmd_cto), "cto 140", SBX_G_TAKEOFF, AC},
    {"ctomlt", "", "", TR(sweatbox_cmd_ctomlt), "ctomlt", SBX_G_TAKEOFF, AC},
    {"ctomrt", "", "", TR(sweatbox_cmd_ctomrt), "ctomrt", SBX_G_TAKEOFF, AC},
    {"ctopp", "", "[HEADING]", TR(sweatbox_cmd_ctopp), "ctopp 250", SBX_G_TAKEOFF, AC},
    {"ctoc", "cancel can", "", TR(sweatbox_cmd_ctoc), "ctoc", SBX_G_TAKEOFF, AC},

    /* ---- in the air ---- */
    {"fh", "", "HEADING", TR(sweatbox_cmd_fh), "fh 120", SBX_G_AIR, AC},
    {"tl", "", "HEADING|FIX", TR(sweatbox_cmd_tl), "tl 060", SBX_G_AIR, AC},
    {"tr", "", "HEADING|FIX", TR(sweatbox_cmd_tr), "tr 060", SBX_G_AIR, AC},
    {"fph", "fch", "", TR(sweatbox_cmd_fph), "fph", SBX_G_AIR, AC},
    {"cm", "dm", "ALTITUDE [by|in|now] [FIX|MILES]", TR(sweatbox_cmd_cm), "cm 14000", SBX_G_AIR, AC},
    {"spd", "ds is slow sl speed", "KNOTS [until FIX|MILES]", TR(sweatbox_cmd_spd), "spd 250", SBX_G_AIR, AC},
    {"dct", "direct proceed", "FIX|RUNWAY|@STAND|LAT LON [COURSE|onc|only]", TR(sweatbox_cmd_dct), "dct dub", SBX_G_AIR, AC | EXT},
    {"orbit", "", "l|r", TR(sweatbox_cmd_orbit), "orbit l", SBX_G_AIR, AC | EXT},
    {"land", "", "[@STAND]", TR(sweatbox_cmd_land), "land @helipad", SBX_G_AIR, AC},
    {"tld", "", "DEGREES", TR(sweatbox_cmd_tld), "tld 30", SBX_G_AIR, AC | EXT},
    {"trd", "", "DEGREES", TR(sweatbox_cmd_trd), "trd 20", SBX_G_AIR, AC | EXT},
    {"level", "", "", TR(sweatbox_cmd_level), "level", SBX_G_AIR, AC | EXT},
    {"exp", "expedite", "[ALTITUDE]", TR(sweatbox_cmd_exp), "exp fl120", SBX_G_AIR, AC | EXT},
    {"rate", "", "FPM|normal|fast", TR(sweatbox_cmd_rate), "rate 1500", SBX_G_AIR, AC | EXT},
    {"pd", "", "ALTITUDE", TR(sweatbox_cmd_pd), "pd 8000", SBX_G_AIR, AC | EXT},
    {"block", "", "ALTITUDE ALTITUDE", TR(sweatbox_cmd_block), "block fl180 fl200", SBX_G_AIR, AC | EXT},
    {"mach", "", "MACH|off", TR(sweatbox_cmd_mach), "mach .78", SBX_G_AIR, AC | EXT},
    {"rns", "norm", "", TR(sweatbox_cmd_rns), "rns", SBX_G_AIR, AC | EXT},
    {"slowest", "smin", "", TR(sweatbox_cmd_slowest), "slowest", SBX_G_AIR, AC | EXT},
    {"fastest", "smax", "", TR(sweatbox_cmd_fastest), "fastest", SBX_G_AIR, AC | EXT},
    {"fas", "rfas", "", TR(sweatbox_cmd_fas), "fas", SBX_G_AIR, AC | EXT},

    /* ---- navigation ---- */
    {"rte", "route reroute", "[ROUTE]", TR(sweatbox_cmd_rte), "rte lumix x7 dub", SBX_G_NAV, AC | EXT},
    {"then", "", "[after FIX] ROUTE", TR(sweatbox_cmd_then), "then x7 banor", SBX_G_NAV, AC | EXT},
    {"via", "", "AIRWAY FIX", TR(sweatbox_cmd_via), "via x7 banor", SBX_G_NAV, AC | EXT},
    {"asfiled", "", "", TR(sweatbox_cmd_asfiled), "asfiled", SBX_G_NAV, AC | EXT},
    {"rejoin", "oncourse onc own ron lnav", "[FIX]", TR(sweatbox_cmd_rejoin), "rejoin lumix", SBX_G_NAV, AC | EXT},
    {"int", "intercept", "FIX COURSE [in|out]", TR(sweatbox_cmd_int), "int dub 280", SBX_G_NAV, AC | EXT},
    {"radial", "jrad", "FIX RADIAL [in|out]", TR(sweatbox_cmd_radial), "radial dub 100 out", SBX_G_NAV, AC | EXT},
    {"offset", "", "l|r|off [MILES]", TR(sweatbox_cmd_offset), "offset r 5", SBX_G_NAV, AC | EXT},
    {"arc", "", "FIX MILES l|r [until RADIAL]", TR(sweatbox_cmd_arc), "arc dub 12 l until 190", SBX_G_NAV, AC | EXT},
    {"depart", "", "FIX HEADING", TR(sweatbox_cmd_depart), "depart dub 280", SBX_G_NAV, AC | EXT},
    {"skipfix", "", "FIX", TR(sweatbox_cmd_skipfix), "skipfix lumix", SBX_G_NAV, AC | EXT},
    {"sid", "", "SID [RUNWAY]", TR(sweatbox_cmd_sid), "sid lumix1a.tevka 28l", SBX_G_NAV, AC | EXT},
    {"star", "", "STAR [RUNWAY]", TR(sweatbox_cmd_star), "star banor2r.lumix 28l", SBX_G_NAV, AC | EXT},
    {"rwy", "", "RUNWAY", TR(sweatbox_cmd_rwy), "rwy 28r", SBX_G_NAV, AC | EXT},
    {"procs", "procedures", "[sid|star|app] [RUNWAY]", TR(sweatbox_cmd_procs), "procs star 28l", SBX_G_NAV, EXT | SBX_C_LISTS},
    {"chart", "", "SID|STAR|APPROACH", TR(sweatbox_cmd_chart), "chart ils28l", SBX_G_NAV, EXT | SBX_C_LISTS},
    {"cvia", "", "[ALTITUDE]", TR(sweatbox_cmd_cvia), "cvia fl120", SBX_G_NAV, AC | EXT},
    {"dvia", "", "[ALTITUDE]", TR(sweatbox_cmd_dvia), "dvia 3000", SBX_G_NAV, AC | EXT},
    {"cfix", "", "FIX [at|above|below] ALTITUDE [KNOTS]", TR(sweatbox_cmd_cfix), "cfix lumix above fl100 250", SBX_G_NAV, AC | EXT},
    {"xalt", "", "[FIX]", TR(sweatbox_cmd_xalt), "xalt lumix", SBX_G_NAV, AC | EXT},
    {"xspd", "", "[FIX]", TR(sweatbox_cmd_xspd), "xspd", SBX_G_NAV, AC | EXT},
    {"hfix", "", "FIX [published|INBOUND] [l|r] [MINUTES|MILESnm]", TR(sweatbox_cmd_hfix), "hfix dub 280 l 1", SBX_G_NAV, AC | EXT},
    {"hhere", "hpp", "[l|r]", TR(sweatbox_cmd_hhere), "hhere r", SBX_G_NAV, AC | EXT},
    {"xhold", "", "", TR(sweatbox_cmd_xhold), "xhold", SBX_G_NAV, AC | EXT},
    {"efc", "", "TIME|off", TR(sweatbox_cmd_efc), "efc 10", SBX_G_NAV, AC | EXT},
    {"fix", "", "FIX", TR(sweatbox_cmd_fix), "fix dub", SBX_G_NAV, EXT | SBX_C_LOOKS},
    {"where", "", "", TR(sweatbox_cmd_where), "where", SBX_G_NAV, AC | EXT | SBX_C_LOOKS},
    {"at", "", "FIX|ALTITUDE|MILESnm|TIME COMMAND", TR(sweatbox_cmd_at), "at dub fh 120", SBX_G_NAV, AC | EXT},
    {"atx", "", "", TR(sweatbox_cmd_atx), "atx", SBX_G_NAV, AC | EXT},
    {"report", "", "FIX|ALTITUDE|MILESnm", TR(sweatbox_cmd_report), "report dub", SBX_G_NAV, AC | EXT},

    /* ---- approaches ---- */
    {"app", "", "[RUNWAY|APPROACH] [FIX|vectors|straight]", TR(sweatbox_cmd_app), "app 28r", SBX_G_APPROACH, AC | EXT},
    {"expect", "eapp", "RUNWAY|APPROACH [FIX|vectors]", TR(sweatbox_cmd_expect), "expect ils28l", SBX_G_APPROACH, AC | EXT},
    {"ptac", "", "HEADING ALTITUDE RUNWAY|APPROACH", TR(sweatbox_cmd_ptac), "ptac 250 3000 ils28l", SBX_G_APPROACH, AC | EXT},
    {"loc", "jloc", "RUNWAY", TR(sweatbox_cmd_loc), "loc 28l", SBX_G_APPROACH, AC | EXT},
    {"visual", "cva", "RUNWAY [behind CALLSIGN]", TR(sweatbox_cmd_visual), "visual 28l behind ein123", SBX_G_APPROACH, AC | EXT},
    {"circle", "", "RUNWAY", TR(sweatbox_cmd_circle), "circle 34", SBX_G_APPROACH, AC | EXT},
    {"sidestep", "", "RUNWAY", TR(sweatbox_cmd_sidestep), "sidestep 28r", SBX_G_APPROACH, AC | EXT},
    {"capp", "", "", TR(sweatbox_cmd_capp), "capp", SBX_G_APPROACH, AC | EXT},
    {"missed", "", "", TR(sweatbox_cmd_missed), "missed", SBX_G_APPROACH, AC | EXT},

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
    {"ga", "", "[HEADING ALTITUDE]", TR(sweatbox_cmd_ga), "ga", SBX_G_PATTERN, AC},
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
    {"exit", "vacate", "TAXIWAY [l|r]", TR(sweatbox_cmd_exit), "exit e6", SBX_G_PATTERN, AC | EXT},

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
    {"taxispeed", "", "[KNOTS|normal]", TR(sweatbox_cmd_taxispeed), "taxispeed 15", SBX_G_SIM, EXT},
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
    {"files", "", "[airports|scenarios|saved|navdata]", TR(sweatbox_cmd_files), "files airports", SBX_G_FILES, DESK},
    {"airport", "", "[NAME]", TR(sweatbox_cmd_airport), "airport EIDW", SBX_G_FILES,
     DESK},
    {"scenario", "", "NAME", TR(sweatbox_cmd_scenario), "scenario morning departures", SBX_G_FILES, DESK},
    {"navdata", "", "[NAME|off]", TR(sweatbox_cmd_navdata), "navdata EIDW 2601", SBX_G_FILES, DESK},
    {"save", "", "NAME", TR(sweatbox_cmd_save), "save exam 3", SBX_G_FILES, DESK},
    {"resume", "", "NAME", TR(sweatbox_cmd_resume), "resume exam 3", SBX_G_FILES, DESK},
    {"share", "", "navdata NAME", TR(sweatbox_cmd_share), "share navdata KMIA 2601", SBX_G_FILES, DESK},
    {"unshare", "", "navdata NAME", TR(sweatbox_cmd_unshare), "unshare navdata KMIA 2601", SBX_G_FILES, DESK},
    {"rm", "", "airport|scenario|saved|navdata NAME", TR(sweatbox_cmd_rm), "rm saved exam 3", SBX_G_FILES, DESK},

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
        TR(sweatbox_group_navigation),
        TR(sweatbox_group_approaches),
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

/* The word at p, without a comma behind it. */
static int word_is(const char *p, size_t n, const char *list)
{
    if (n > 0 && p[n - 1u] == ',')
        n--;
    while (*list != '\0') {
        size_t k = strcspn(list, " ");
        if (k == n && same(p, list, k))
            return 1;
        list += k + (list[k] == ' ');
    }
    return 0;
}

static size_t word_len(const char *p) { return strcspn(p, " \t;"); }

/* What is said in several words. The longest that fits counts. */
static const struct {
    const char *words, *command;
} spoken[] = {
    {"on course", "rejoin"},
    {"proceed on course", "rejoin"},
    {"continue on course", "rejoin"},
    {"own navigation", "rejoin"},
    {"own nav", "rejoin"},
    {"resume own navigation", "rejoin"},
    {"resume own nav", "rejoin"},
    {"resume navigation", "rejoin"},
    {"resume nav", "rejoin"},
    {"resume flight plan", "rejoin"},
    {"resume flightplan", "rejoin"},
    {"rejoin flight plan", "rejoin"},
    {"rejoin flightplan", "rejoin"},
    {"flight planned route", "rejoin"},
    {"resume flight planned route", "rejoin"},
    {"as filed", "asfiled"},
    {"cleared as filed", "asfiled"},
};

/* Behind the words, or NULL. Any blanks and a comma can be between them. */
static const char *behind_words(const char *p, const char *words)
{
    for (;;) {
        size_t n = strcspn(words, " ");
        p = skip_blanks(p);
        if (strcspn(p, " \t;,") != n || !same(p, words, n))
            return NULL;
        p += n;
        p += *p == ',';
        words += n;
        if (*words == '\0')
            return skip_blanks(p);
        words++;
    }
}

const char *sbx_cmd_said(const char *p, const char *command)
{
    const char *found = NULL, *q;
    size_t i;
    for (i = 0; i < sizeof spoken / sizeof spoken[0]; i++)
        if (strcmp(spoken[i].command, command) == 0 && (q = behind_words(p, spoken[i].words)) != NULL && (found == NULL || q > found))
            found = q;
    return found;
}

const sbx_cmd *sbx_cmd_read(const char *line, int for_aircraft, const char **args)
{
    static const char *const said[] = {"rejoin", "asfiled"};
    const char *p = skip_blanks(line), *behind = NULL, *q;
    size_t n = word_len(p), i;
    const sbx_cmd *c = sbx_cmd_find(p, n), *told = NULL;
    int desk = c != NULL && (c->flags & SBX_C_DESK);
    for (i = 0; i < sizeof said / sizeof said[0]; i++)
        if ((q = sbx_cmd_said(p, said[i])) != NULL && (behind == NULL || q > behind)) {
            behind = q;
            told = sbx_cmd_find(said[i], strlen(said[i]));
        }
    /* "resume nav exam": a saved session of that name */
    if (told != NULL && (!desk || (for_aircraft && (*behind == '\0' || *behind == ';' || behind_words(behind, "at") != NULL ||
                                                    behind_words(behind, "to") != NULL || behind_words(behind, "direct") != NULL)))) {
        c = told;
        p = behind;
    } else
        p = skip_blanks(p + n);
    if (args != NULL)
        *args = p;
    return c;
}

const char *sbx_cmd_behind_when(const char *p)
{
    size_t n, i;
    p = skip_blanks(p);
    n = word_len(p);
    while (word_is(p, n, "passing leaving reaching crossing over altitude fix")) {
        p = skip_blanks(p + n);
        n = word_len(p);
    }
    if (word_is(p, n, "fl")) { /* "fl 120" */
        p = skip_blanks(p + n);
        return skip_blanks(p + word_len(p));
    }
    for (i = 0; i < n && ((p[i] >= '0' && p[i] <= '9') || p[i] == '.' || p[i] == '+'); i++) {
    }
    if (i > 0 && (i == n || word_is(p + i, n - i, "nm mi"))) { /* "5000 ft", "5 nm", "5nm from dub" */
        const char *q = skip_blanks(p + n);
        size_t k = word_len(q);
        int miles = i < n;
        if (i == n && word_is(q, k, "ft feet min minutes z nm mi miles")) {
            miles = word_is(q, k, "nm mi miles");
            p = q;
            n = k;
        }
        q = skip_blanks(p + n);
        k = word_len(q);
        if (miles && word_is(q, k, "from before to")) {
            p = skip_blanks(q + k);
            n = word_len(p);
        }
    }
    return skip_blanks(p + n);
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
        k = word_len(p);
        if (k == 2 && same(p, "at", 2)) {
            p = sbx_cmd_behind_when(p + k);
            continue;
        }
        if (k != 2 || !same(p, "in", 2))
            break;
        p = skip_blanks(p + k); /* in SECONDS COMMAND */
        p += word_len(p);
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

void sbx_app_words(char *out, size_t cap, char type, const char *id, const char *rwy)
{
    static const struct {
        char type;
        char word[5];
    } T[] = {{'I', "ILS"}, {'G', "IGS"}, {'J', "GLS"}, {'L', "LOC"}, {'B', "BC"},  {'X', "LDA"}, {'U', "SDF"}, {'R', "RNAV"},
             {'H', "RNP"}, {'P', "GPS"}, {'V', "VOR"}, {'D', "VOR"}, {'S', "VOR"}, {'N', "NDB"}, {'Q', "NDB"}, {'T', "TCN"}, {'F', "FMS"}};
    size_t i, n = strlen(rwy);
    const char *word = NULL, *rest = id;
    for (i = 0; i < sizeof T / sizeof *T; i++)
        if (T[i].type == type)
            word = T[i].word;
    if (word == NULL) {
        (void)text_snprintf(out, cap, "%s", id);
        return;
    }
    if (n == 0) { /* "VORA", "VOR-A": to the airport, not to a runway */
        (void)text_snprintf(out, cap, "%s-%c", word, id[0] != '\0' ? id[strlen(id) - 1u] : ' ');
        return;
    }
    for (; *rest != '\0' && strncmp(rest, rwy, n) != 0; rest++) {
    }
    rest += *rest != '\0' ? n : 0;
    rest += strspn(rest, "-");
    if (*rest != '\0')
        (void)text_snprintf(out, cap, "%s %c %s", word, *rest, rwy);
    else
        (void)text_snprintf(out, cap, "%s %s", word, rwy);
}
