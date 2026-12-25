/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The table of the sweatbox's commands: see cmd.h. */
#include "sweatbox/cmd.h"

#include <string.h>

#define AC SBX_C_AIRCRAFT
#define DESK (SBX_C_DESK | SBX_C_EXT)
#define EXT SBX_C_EXT

/* In the order of the help: by group, and in it what is needed first. */
static const sbx_cmd table[] = {
    /* ---- adding ---- */
    {"add", "", "v|i s|m|l|h p|t|j|h RUNWAY MILES|@STAND|-BEARING MILES ALTITUDE [TYPE]",
     "Add an aircraft (rules, weight, engine): on final, on a stand, or inbound from a bearing.", "add i l j 28r 12",
     SBX_G_ADD, 0},
    {"arrivals", "", "RUNWAY COUNT [MILES] [MIX]",
     "Add a stream of arrivals, MILES apart. MIX: letters like jjtp for jets, turboprops and props.",
     "arrivals 28r 6 5 jjt", SBX_G_ADD, EXT},
    {"departures", "", "COUNT [MIX]", "Add aircraft on free stands, ready to taxi. MIX as in arrivals.",
     "departures 8 jjjt", SBX_G_ADD, EXT},

    /* ---- on the ground ---- */
    {"taxi", "", "PATH [hs POINTS]", "Taxi via taxiways and runways, to a departure runway or @STAND. hs: hold short of these.",
     "taxi k c d 27 hs 33l", SBX_G_GROUND, AC},
    {"hold", "stop", "", "Stop taxiing and hold position.", "hold", SBX_G_GROUND, AC},
    {"res", "", "", "Taxi on after hold, or after holding short.", "res", SBX_G_GROUND, AC},
    {"cross", "", "RUNWAY|TAXIWAY", "Cross what it holds short of now, or was told to hold short of later on.",
     "cross 27", SBX_G_GROUND, AC},
    {"nostop", "nohold", "", "After landing, do not stop clear of the runway if it has taxi instructions already.",
     "nostop", SBX_G_GROUND, AC},
    {"pass", "", "", "Taxi on past the aircraft in front instead of waiting behind it.", "pass", SBX_G_GROUND, AC | EXT},

    /* ---- taking off ---- */
    {"pos", "ph", "", "Line up on the runway and wait.", "pos", SBX_G_TAKEOFF, AC},
    {"hs", "", "", "Take back pos: hold short of the runway.", "hs", SBX_G_TAKEOFF, AC},
    {"cto", "", "[HEADING]", "Cleared for takeoff, at any time from taxiing on. Then the heading, or runway heading.",
     "cto 140", SBX_G_TAKEOFF, AC},
    {"ctomlt", "", "", "Cleared for takeoff, make left closed traffic.", "ctomlt", SBX_G_TAKEOFF, AC},
    {"ctomrt", "", "", "Cleared for takeoff, make right closed traffic.", "ctomrt", SBX_G_TAKEOFF, AC},
    {"ctopp", "", "[HEADING]", "Helicopter: cleared for takeoff from where it is.", "ctopp 250", SBX_G_TAKEOFF, AC},
    {"ctoc", "cancel can", "", "Cancel the takeoff clearance.", "ctoc", SBX_G_TAKEOFF, AC},

    /* ---- in the air ---- */
    {"fh", "", "HEADING", "Fly a heading, turning the shorter way.", "fh 120", SBX_G_AIR, AC},
    {"tl", "", "HEADING", "Turn left to a heading.", "tl 060", SBX_G_AIR, AC},
    {"tr", "", "HEADING", "Turn right to a heading.", "tr 060", SBX_G_AIR, AC},
    {"fph", "fch", "", "Fly the present heading.", "fph", SBX_G_AIR, AC},
    {"cm", "dm", "ALTITUDE", "Climb or descend to an altitude in feet and maintain it.", "cm 14000", SBX_G_AIR, AC},
    {"spd", "ds is slow sl speed", "KNOTS", "Fly a speed, faster or slower.", "spd 250", SBX_G_AIR, AC},
    {"dct", "", "RUNWAY|@STAND|LAT LON", "Fly direct to a place at the airport, or to coordinates.", "dct 53.35 -6.1",
     SBX_G_AIR, AC | EXT},
    {"app", "", "RUNWAY", "Join the final on this heading, descend on it and land.", "app 28r", SBX_G_AIR, AC | EXT},
    {"orbit", "", "l|r", "Circle left or right until told otherwise.", "orbit l", SBX_G_AIR, AC | EXT},
    {"land", "", "[@STAND]", "Helicopter: land where it is, or on a stand.", "land @helipad", SBX_G_AIR, AC},

    /* ---- the pattern, landing ---- */
    {"elc", "", "RUNWAY", "Enter the left crosswind of a runway.", "elc 28l", SBX_G_PATTERN, AC},
    {"eld", "", "RUNWAY", "Enter the left downwind of a runway.", "eld 28l", SBX_G_PATTERN, AC},
    {"elb", "", "RUNWAY", "Enter the left base of a runway.", "elb 28l", SBX_G_PATTERN, AC},
    {"erc", "", "RUNWAY", "Enter the right crosswind of a runway.", "erc 28r", SBX_G_PATTERN, AC},
    {"erd", "", "RUNWAY", "Enter the right downwind of a runway.", "erd 28r", SBX_G_PATTERN, AC},
    {"erb", "", "RUNWAY", "Enter the right base of a runway.", "erb 28r", SBX_G_PATTERN, AC},
    {"ef", "", "RUNWAY", "Enter the final of a runway.", "ef 28r", SBX_G_PATTERN, AC},
    {"mlt", "", "", "Make left traffic. While taking off.", "mlt", SBX_G_PATTERN, AC},
    {"mrt", "", "", "Make right traffic. While taking off.", "mrt", SBX_G_PATTERN, AC},
    {"fs", "", "", "Make a full stop landing.", "fs", SBX_G_PATTERN, AC},
    {"tg", "", "", "Make touch and goes, until told otherwise.", "tg", SBX_G_PATTERN, AC},
    {"sg", "", "[SECONDS]", "Make stop and goes: stop on the runway for some seconds, or until go.", "sg 15",
     SBX_G_PATTERN, AC},
    {"la", "", "", "Make low approaches, 200 feet above the runway.", "la", SBX_G_PATTERN, AC},
    {"go", "", "", "Take off again after stopping on the runway (sg).", "go", SBX_G_PATTERN, AC},
    {"ga", "", "", "Go around and fly the pattern back to final.", "ga", SBX_G_PATTERN, AC},
    {"ext", "", "", "Extend this leg until told to turn (tc, td, tb).", "ext", SBX_G_PATTERN, AC},
    {"tc", "tcn", "", "Turn crosswind now.", "tc", SBX_G_PATTERN, AC},
    {"td", "tdn", "", "Turn downwind now.", "td", SBX_G_PATTERN, AC},
    {"tb", "tbn", "", "Turn base now.", "tb", SBX_G_PATTERN, AC},
    {"msa", "", "", "Make a short approach, straight to the threshold.", "msa", SBX_G_PATTERN, AC},
    {"mna", "", "", "Make a normal approach after all (takes back msa).", "mna", SBX_G_PATTERN, AC},
    {"ps", "", "MILES", "Pattern size for this aircraft, 0.5 to 20: how far out downwind and final are.", "ps 1.5",
     SBX_G_PATTERN, AC},
    {"ml3", "ml360", "", "Make a left 360, then go on as before.", "ml3", SBX_G_PATTERN, AC},
    {"mr3", "mr360", "", "Make a right 360, then go on as before.", "mr3", SBX_G_PATTERN, AC},
    {"m2", "m270", "", "Turn to the next leg the long way round, by a 270.", "m2", SBX_G_PATTERN, AC},
    {"no270", "", "", "Take back m2.", "no270", SBX_G_PATTERN, AC},
    {"mls", "sturn sturns", "[COUNT]", "Make S-turns on final, the first to the left.", "mls 3", SBX_G_PATTERN, AC},
    {"mrs", "", "[COUNT]", "Make S-turns on final, the first to the right.", "mrs", SBX_G_PATTERN, AC},
    {"lahso", "", "RUNWAY", "Land and hold short of a crossing runway.", "lahso 34", SBX_G_PATTERN, AC},
    {"el", "", "", "Leave the runway to the left after landing.", "el", SBX_G_PATTERN, AC},
    {"er", "", "", "Leave the runway to the right after landing.", "er", SBX_G_PATTERN, AC},

    /* ---- transponder, radio ---- */
    {"sq", "", "CODE", "Squawk a code.", "sq 3401", SBX_G_XPDR, AC},
    {"sqi", "", "CODE", "Squawk a code and ident.", "sqi 4306", SBX_G_XPDR, AC},
    {"id", "", "", "Squawk ident.", "id", SBX_G_XPDR, AC},
    {"sn", "", "", "Squawk normal (mode C).", "sn", SBX_G_XPDR, AC},
    {"ss", "", "", "Squawk standby.", "ss", SBX_G_XPDR, AC},
    {"say", "", "[FREQUENCY] TEXT", "The pilot says this in text, on a frequency students are on.",
     "say 118.600 ready for departure", SBX_G_XPDR, AC | EXT},

    /* ---- flight plan ---- */
    {"fp", "", "TYPE ALTITUDE ROUTE", "File an IFR flight plan. The route begins and ends with the airports.",
     "fp a320 340 eidw nevri ul975 lifff egll", SBX_G_PLAN, AC},
    {"vp", "", "TYPE ALTITUDE ROUTE", "File a VFR flight plan, as fp.", "vp c172 2500 eidw dct eick", SBX_G_PLAN, AC},
    {"remarks", "", "TEXT", "Change the remarks of the flight plan.", "remarks request closed traffic", SBX_G_PLAN, AC},
    {"rename", "", "CALLSIGN", "Give the aircraft another callsign.", "rename EIN45P", SBX_G_PLAN, AC | EXT},

    /* ---- the simulation ---- */
    {"p", "pause", "", "Pause: everything stands still.", "p", SBX_G_SIM, 0},
    {"un", "unpause unp u up", "", "Go on after a pause.", "un", SBX_G_SIM, 0},
    {"del", "", "", "Delete the aircraft.", "del", SBX_G_SIM, AC},
    {"delall", "", "", "Delete all aircraft, those still to come too.", "delall", SBX_G_SIM, EXT},
    {"in", "", "SECONDS COMMAND", "Give a command later.", "in 30 cto", SBX_G_SIM, EXT},
    {"back", "", "SECONDS", "Go back in time, at most 15 minutes, and pause there.", "back 60", SBX_G_SIM, EXT},
    {"skip", "", "SECONDS", "Go forward in time at once.", "skip 120", SBX_G_SIM, EXT},
    {"spacing", "", "on|off", "Aircraft on the ground wait behind others by themselves.", "spacing off", SBX_G_SIM, EXT},
    {"autodel", "", "on|off", "Delete arrivals once they are parked.", "autodel off", SBX_G_SIM, EXT},
    {"reports", "", "on|off", "Pilots report to the instructor: holding short, midfield downwind and so on.",
     "reports off", SBX_G_SIM, EXT},
    {"ops", "stats", "", "Arrivals and departures so far, and a minute.", "ops", SBX_G_SIM, 0},
    {"seed", "", "NUMBER", "Make what comes at random the same every time.", "seed 7", SBX_G_SIM, EXT},

    /* ---- sessions ---- */
    {"help", "", "[COMMAND|GROUP]", "What a command does, or the commands of a group.", "help taxi", SBX_G_SESSION, DESK},
    {"list", "", "[WORD]", "The aircraft and what they do, all of them or those with this word.", "list holding",
     SBX_G_SESSION, DESK},
    {"info", "", "", "All about one aircraft.", "info", SBX_G_SESSION, DESK | AC},
    {"stands", "", "[free]", "The stands of the airport and who is on them.", "stands free", SBX_G_SESSION, DESK},
    {"sessions", "", "", "The sessions running on this server.", "sessions", SBX_G_SESSION, DESK},
    {"open", "", "[NAME]", "Open a session of your own.", "open tower exam", SBX_G_SESSION, DESK},
    {"join", "", "NUMBER|NAME", "Join a session.", "join 2", SBX_G_SESSION, DESK},
    {"leave", "", "", "Leave the session. It goes on for the others.", "leave", SBX_G_SESSION, DESK},
    {"close", "", "", "Close the session and delete its aircraft.", "close", SBX_G_SESSION, DESK},
    {"allow", "", "CALLSIGN", "Let another operator steer this session.", "allow EIDW_I_GND", SBX_G_SESSION, DESK},
    {"who", "", "", "The operators of this session.", "who", SBX_G_SESSION, DESK},
    {"freq", "", "[FREQUENCY]", "The frequency on which this session takes commands.", "freq 199.997", SBX_G_SESSION, DESK},
    {"sweatbox", "", "[status|on|off|rating NUMBER]", "Whether the sweatbox is on, and who may use it. Administrators change it.",
     "sweatbox on", SBX_G_SESSION, DESK},
    {"watch", "", "", "Tell this client about the sweatbox from now on.", "watch", SBX_G_SESSION, DESK | SBX_C_HIDDEN},

    /* ---- files ---- */
    {"files", "", "[airports|scenarios|saved]", "The files on the server.", "files airports", SBX_G_FILES, DESK},
    {"airport", "", "[NAME]", "Load an airport, or say which one is loaded and its runways.", "airport EIDW", SBX_G_FILES,
     DESK},
    {"scenario", "", "NAME", "Add the aircraft of a scenario, and pause.", "scenario morning departures", SBX_G_FILES, DESK},
    {"save", "", "NAME", "Save the whole session as it is now.", "save exam 3", SBX_G_FILES, DESK},
    {"resume", "", "NAME", "Go on with a saved session. It begins paused.", "resume exam 3", SBX_G_FILES, DESK},
    {"rm", "", "airport|scenario|saved NAME", "Delete a file on the server.", "rm saved exam 3", SBX_G_FILES, DESK},

    /* ---- debugging ---- */
    {"fhn", "", "HEADING", "Point this way at once, without a turn.", "fhn 120", SBX_G_DEBUG, AC},
    {"sln", "isn", "KNOTS", "Fly this speed at once.", "sln 210", SBX_G_DEBUG, AC},
    {"getcoords", "", "", "Where the aircraft is, in coordinates.", "getcoords", SBX_G_DEBUG, AC},
    {"moveto", "", "LAT LON", "Put the aircraft somewhere else.", "moveto 53.42 -6.27", SBX_G_DEBUG, AC},
    {"appmode", "", "approach|tower", "Taken for old habits: there is no difference here.", "appmode tower", SBX_G_DEBUG, 0},
    {"setairline", "", "[AIRLINE]", "Give airliners added from now on callsigns of this airline.", "setairline EIN",
     SBX_G_DEBUG, 0},
};

size_t sbx_cmd_count(void) { return sizeof table / sizeof table[0]; }

const sbx_cmd *sbx_cmd_at(size_t i) { return i < sbx_cmd_count() ? &table[i] : NULL; }

const char *sbx_group_name(int group)
{
    static const char *const name[SBX_G_COUNT] = {
        "",          "Adding aircraft", "On the ground", "Taking off", "In the air", "Pattern and landing", "Transponder and radio",
        "Flight plan", "Simulation",    "Sessions",      "Files",      "Debugging"};
    return group > 0 && group < SBX_G_COUNT ? name[group] : "";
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
