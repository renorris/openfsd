/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Names for what an apt.dat has (aptname.h). */
#include "sweatbox/aptname.h"

#include <stdlib.h>
#include <string.h>

#include "sweatbox/text.h"

#define COUNT(a) (sizeof(a) / sizeof *(a))
#define MAX_WORDS 6

static int letter(char c) { return c >= 'A' && c <= 'Z'; }
static int digit(char c) { return c >= '0' && c <= '9'; }

/* ---- words --------------------------------------------------------------------- */

char aptname_letter(const char **s)
{
    /* U+00C0..U+017F; a letter each, '?' for those that are more than that */
    static const char base[] = "aaaaaaaceeeeiiiidnooooo?ouuuuypsaaaaaaaceeeeiiiidnooooo?ouuuuypy"
                               "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkklllllll"
                               "lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    unsigned char c = (unsigned char)(*s)[0], d = c != 0 ? (unsigned char)(*s)[1] : 0;
    if (c >= 0xC3 && c <= 0xC5 && (d & 0xC0) == 0x80) {
        *s += 2;
        return base[(size_t)(c - 0xC3) * 64u + (d & 0x3F)];
    }
    *s += c != 0;
    return (char)c;
}

typedef struct {
    char w[MAX_WORDS][16];
    size_t n;
} words;

typedef struct {
    const char *word, *is;   /* "": it says nothing */
} meaning;

static const char *look_up(const meaning *m, size_t n, const char *w)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(m[i].word, w) == 0)
            return m[i].is;
    return w;
}

/* The words of a name in capitals, in their meaning. What is in brackets says
 * what kind of place it is, not which. */
static void split(const char *text, const meaning *m, size_t nm, words *out)
{
    char raw[80];
    size_t i;
    int number = 0;
    for (i = 0; *text != '\0' && i + 1u < sizeof raw; i++)
        raw[i] = aptname_letter(&text);
    raw[i] = '\0';
    i = 0;
    out->n = 0;
    while (raw[i] != '\0' && out->n < MAX_WORDS) {
        char w[16];
        const char *is;
        size_t k = 0;
        if (raw[i] == '(') {
            if (number)
                break;
            while (raw[i] != '\0' && raw[i] != ')')
                i++;
            continue;
        }
        while (letter(sbxt_up(raw[i])) || digit(raw[i])) {
            if (k + 1u < sizeof w)
                w[k++] = sbxt_up(raw[i]);
            number |= digit(raw[i]);
            i++;
        }
        if (k == 0) {
            i++;
            continue;
        }
        w[k] = '\0';
        is = look_up(m, nm, w);
        if (is[0] != '\0')
            sbxt_copy(out->w[out->n++], sizeof out->w[0], slice_cstr(is));
    }
}

/* One word of them: "A" "1" is "A1", "EAST" "APRON" is "EAST_APRON". */
static void join(const words *w, char out[SBX_NAME_MAX + 1])
{
    size_t i, n = 0, k;
    for (i = 0; i < w->n; i++) {
        const char *s = w->w[i];
        size_t len = strlen(s);
        if (n > 0) {
            char last = out[n - 1u];
            int close = (letter(last) && digit(s[0])) || (digit(last) && len == 1 && letter(s[0])) ||
                        (n == 1 && len == 1 && letter(last) && letter(s[0]));
            if (!close && n < SBX_NAME_MAX)
                out[n++] = '_';
        }
        for (k = 0; k < len && n < SBX_NAME_MAX; k++)
            out[n++] = s[k];
    }
    while (n > 0 && out[n - 1u] == '_')
        n--;
    out[n] = '\0';
}

static const meaning taxi_words[] = {
    {"TAXI", ""}, {"TAXIWAY", ""}, {"TAXIWAYS", ""}, {"TWY", ""}, {"TXY", ""}, {"TW", ""}, {"TAXILANE", ""}, {"TXL", ""},
    {"TAXILINE", ""}, {"ALPHA", "A"}, {"ALFA", "A"}, {"BRAVO", "B"}, {"CHARLIE", "C"}, {"DELTA", "D"}, {"ECHO", "E"},
    {"FOXTROT", "F"}, {"GOLF", "G"}, {"HOTEL", "H"}, {"INDIA", "I"}, {"JULIET", "J"}, {"JULIETT", "J"}, {"KILO", "K"},
    {"LIMA", "L"}, {"MIKE", "M"}, {"NOVEMBER", "N"}, {"OSCAR", "O"}, {"PAPA", "P"}, {"QUEBEC", "Q"}, {"ROMEO", "R"},
    {"SIERRA", "S"}, {"TANGO", "T"}, {"UNIFORM", "U"}, {"VICTOR", "V"}, {"WHISKEY", "W"}, {"WHISKY", "W"}, {"XRAY", "X"},
    {"YANKEE", "Y"}, {"ZULU", "Z"}};

static const meaning stand_words[] = {
    {"GATE", ""}, {"GATES", ""}, {"STAND", ""}, {"RAMP", ""}, {"START", ""}, {"STARTUP", ""}, {"PARKING", ""}, {"SPOT", ""},
    {"POSITION", ""}, {"POS", ""}, {"BAY", ""}, {"APRON", ""}, {"LOCATION", ""}, {"NEW", ""}, {"GRAS", "GRASS"}, {"THE", ""},
    {"GENERAL", "GA"}, {"AVIATION", ""}, {"TIE", "TD"}, {"DOWN", ""}, {"DOWNS", ""}, {"TIEDOWN", "TD"}, {"TIEDOWNS", "TD"},
    {"HANGAR", "HGR"}, {"HANGARS", "HGR"}, {"HANGER", "HGR"}, {"HANGERS", "HGR"}, {"HELICOPTER", "HELI"}, {"HELICOPTERS", "HELI"},
    {"HELIPAD", "HELI"}, {"HELO", "HELI"}, {"HELOS", "HELI"}, {"MILITARY", "MIL"}, {"TERMINAL", "T"}, {"CONCOURSE", ""},
    {"FREIGHT", "CARGO"}, {"INTERNATIONAL", "INTL"}, {"NORTH", "N"}, {"SOUTH", "S"}, {"EAST", "E"}, {"WEST", "W"},
    {"NORTHEAST", "NE"}, {"NORTHWEST", "NW"}, {"SOUTHEAST", "SE"}, {"SOUTHWEST", "SW"}};

void aptname_taxiway(const char *raw, char out[SBX_NAME_MAX + 1])
{
    words w;
    split(raw, taxi_words, COUNT(taxi_words), &w);
    join(&w, out);
}

void aptname_stand(const aptdat_ramp *r, char out[SBX_NAME_MAX + 1])
{
    words w;
    const char *is = "P";
    split(r->name, stand_words, COUNT(stand_words), &w);
    if (w.n >= 2 && strcmp(w.w[0], "G") == 0 && strcmp(w.w[1], "A") == 0) { /* G.A. */
        size_t i;
        memcpy(w.w[0], "GA", 3);
        for (i = 1; i + 1u < w.n; i++)
            memcpy(w.w[i], w.w[i + 1u], sizeof w.w[0]);
        w.n--;
    }
    join(&w, out);
    if (out[0] != '\0')
        return;
    if (strcmp(r->operation, "military") == 0)
        is = "MIL";
    else if (strcmp(r->operation, "cargo") == 0)
        is = "CARGO";
    else if (r->kind == 3)
        is = "HGR";
    else if (strcmp(r->operation, "general_aviation") == 0)
        is = "GA";
    else if (r->kind == 2)
        is = "TD";
    else if (r->kind == 1)
        is = "G";
    sbxt_copy(out, SBX_NAME_MAX + 1u, slice_cstr(is));
}

/* ---- those in use ---------------------------------------------------------------- */

struct aptname_slot {
    char name[SBX_NAME_MAX + 1]; /* "": free */
    unsigned next;               /* the number to try after it */
    int id;                      /* aptname_id */
};

void aptname_free(aptname_set *s)
{
    free(s->v);
    memset(s, 0, sizeof *s);
}

static size_t slot_of(const aptname_set *s, const char *name)
{
    size_t h = 2166136261u, i;
    for (i = 0; name[i] != '\0'; i++)
        h = (h ^ (unsigned char)name[i]) * 16777619u;
    for (h &= s->cap - 1u; s->v[h].name[0] != '\0' && strcmp(s->v[h].name, name) != 0; h = (h + 1u) & (s->cap - 1u))
        ;
    return h;
}

int aptname_has(const aptname_set *s, const char *name) { return s->cap > 0 && s->v[slot_of(s, name)].name[0] != '\0'; }

int aptname_add(aptname_set *s, const char *name)
{
    size_t i;
    if (2u * (s->n + 1u) > s->cap) {
        aptname_set t;
        t.n = s->n;
        t.cap = s->cap ? 2u * s->cap : 64u;
        t.v = calloc(t.cap, sizeof *t.v);
        if (t.v == NULL)
            return -1;
        for (i = 0; i < s->cap; i++)
            if (s->v[i].name[0] != '\0')
                t.v[slot_of(&t, s->v[i].name)] = s->v[i];
        free(s->v);
        *s = t;
    }
    i = slot_of(s, name);
    if (name[0] != '\0' && s->v[i].name[0] == '\0') {
        sbxt_copy(s->v[i].name, sizeof s->v[i].name, slice_cstr(name));
        s->v[i].id = -1;
        s->n++;
    }
    return 0;
}

int *aptname_id(const aptname_set *s, const char *name)
{
    size_t i = s->cap > 0 ? slot_of(s, name) : 0;
    return s->cap > 0 && s->v[i].name[0] != '\0' ? &s->v[i].id : NULL;
}

int aptname_new(aptname_set *s, const char *base, int number, char out[SBX_NAME_MAX + 1])
{
    size_t i;
    unsigned n;
    char key[SBX_NAME_MAX + 1];
    if (!number && !aptname_has(s, base)) {
        sbxt_copy(out, SBX_NAME_MAX + 1u, slice_cstr(base));
        return aptname_add(s, out);
    }
    /* where to go on counting is kept with the base, which counts as taken then */
    sbxt_copy(key, sizeof key, slice_cstr(base));
    if (aptname_add(s, key) != 0)
        return -1;
    i = slot_of(s, key);
    n = s->v[i].next > 0 ? s->v[i].next : number ? 1u : 2u;
    for (;; n++) {
        char tail[12];
        size_t len = strlen(key), k = sizeof tail - 1u;
        unsigned v = n;
        tail[k] = '\0';
        do
            tail[--k] = (char)('0' + v % 10u);
        while ((v /= 10u) > 0);
        if (digit(key[len - 1u]))
            tail[--k] = '_';
        if (len > SBX_NAME_MAX - strlen(tail + k))
            len = SBX_NAME_MAX - strlen(tail + k);
        memcpy(out, key, len);
        memcpy(out + len, tail + k, strlen(tail + k) + 1u);
        if (!aptname_has(s, out))
            break;
    }
    s->v[i].next = n + 1u;
    return aptname_add(s, out);
}

int aptname_cmp(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (digit(*a) && digit(*b)) {
            size_t i = 0, k = 0;
            int c;
            while (*a == '0' && digit(a[1]))
                a++;
            while (*b == '0' && digit(b[1]))
                b++;
            while (digit(a[i]))
                i++;
            while (digit(b[k]))
                k++;
            if (i != k)
                return i < k ? -1 : 1;
            c = memcmp(a, b, i);
            if (c != 0)
                return c;
            a += i;
            b += k;
        } else {
            if (*a != *b)
                return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++;
            b++;
        }
    }
    return (*a != '\0') - (*b != '\0');
}

/* ---- what is known of countries and airlines --------------------------------------- */

const char *aptname_registration(const char *icao)
{
    /* the longest beginning that fits comes first */
    static const char *const known[][2] = {
        {"BG", "OY"}, {"BI", "TF"}, {"DA", "7T"}, {"DG", "9G"}, {"DN", "5N"}, {"DT", "TS"}, {"EB", "OO"}, {"ED", "D"},
        {"EE", "ES"}, {"EF", "OH"}, {"EG", "G"}, {"EH", "PH"}, {"EI", "EI"}, {"EK", "OY"}, {"EL", "LX"}, {"EN", "LN"},
        {"EP", "SP"}, {"ES", "SE"}, {"ET", "D"}, {"EV", "YL"}, {"EY", "LY"}, {"FA", "ZS"}, {"FB", "A2"}, {"FL", "9J"},
        {"FV", "Z"}, {"FY", "V5"}, {"GC", "EC"}, {"GM", "CN"}, {"HA", "ET"}, {"HE", "SU"}, {"HK", "5Y"}, {"HT", "5H"},
        {"HU", "5X"}, {"LA", "ZA"}, {"LB", "LZ"}, {"LC", "5B"}, {"LD", "9A"}, {"LE", "EC"}, {"LF", "F"}, {"LG", "SX"},
        {"LH", "HA"}, {"LI", "I"}, {"LJ", "S5"}, {"LK", "OK"}, {"LL", "4X"}, {"LM", "9H"}, {"LO", "OE"}, {"LP", "CS"},
        {"LQ", "E7"}, {"LR", "YR"}, {"LS", "HB"}, {"LT", "TC"}, {"LW", "Z3"}, {"LY", "YU"}, {"LZ", "OM"}, {"MB", "VQ"},
        {"MD", "HI"}, {"MG", "TG"}, {"MH", "HR"}, {"MK", "6Y"}, {"MM", "XA"}, {"MN", "YN"}, {"MP", "HP"}, {"MR", "TI"},
        {"MS", "YS"}, {"MU", "CU"}, {"MY", "C6"}, {"MZ", "V3"}, {"NF", "DQ"}, {"NT", "F"}, {"NW", "F"}, {"NZ", "ZK"},
        {"OB", "A9C"}, {"OE", "HZ"}, {"OI", "EP"}, {"OJ", "JY"}, {"OK", "9K"}, {"OL", "OD"}, {"OM", "A6"}, {"OO", "A4O"},
        {"OP", "AP"}, {"OT", "A7"}, {"RC", "B"}, {"RJ", "JA"}, {"RK", "HL"}, {"RO", "JA"}, {"RP", "RP"}, {"SA", "LV"},
        {"SB", "PR"}, {"SC", "CC"}, {"SD", "PR"}, {"SE", "HC"}, {"SG", "ZP"}, {"SI", "PR"}, {"SJ", "PR"}, {"SK", "HK"},
        {"SL", "CP"}, {"SN", "PR"}, {"SP", "OB"}, {"SS", "PR"}, {"SU", "CX"}, {"SV", "YV"}, {"SW", "PR"}, {"SY", "8R"},
        {"TF", "F"}, {"TJ", "N"}, {"TT", "9Y"}, {"UA", "UP"}, {"UB", "4K"}, {"UC", "EX"}, {"UD", "EK"}, {"UG", "4L"}, {"UK", "UR"},
        {"UM", "EW"}, {"UTA", "EZ"}, {"UTD", "EY"}, {"UT", "UK"}, {"VA", "VT"}, {"VC", "4R"}, {"VE", "VT"}, {"VG", "S2"}, {"VH", "B"}, {"VI", "VT"},
        {"VN", "9N"}, {"VO", "VT"}, {"VR", "8Q"}, {"VT", "HS"}, {"VV", "VN"}, {"WA", "PK"}, {"WB", "9M"}, {"WI", "PK"},
        {"WM", "9M"}, {"WS", "9V"}, {"C", "C"}, {"K", "N"}, {"P", "N"}, {"U", "RA"}, {"Y", "VH"}, {"Z", "B"}};
    size_t i;
    if (strlen(icao) == 4)
        for (i = 0; i < COUNT(known); i++)
            if (strncmp(icao, known[i][0], strlen(known[i][0])) == 0)
                return known[i][1];
    return "N";
}

int aptname_flies_props(const char *airline)
{
    static const char known[] = "EAI,EZE,IBB,JZA,LIA,LLR,LOG,OAL,PVL,QLK,RXA,SIL,STK,TOK,WEN,WIF";
    return strlen(airline) == 3 && strstr(known, airline) != NULL;
}
