/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The words of the radio (FAA order JO 7110.65, and what people say instead of it) for the commands of cmd.c.
 *
 * A line is cut into words. Words that say nothing ("the", "and", "please") are left out, numbers that are spelled are put
 * together ("two seven zero", "five thousand"), and what is written in one, two or three words becomes one ("take off").
 * Then the whole line has to be a chain of the phrases below. One word that belongs to none of them, and nothing of the line is
 * done: half an instruction is worse than none. */
#include "sweatbox/phrase.h"

#include <string.h>

#include "core/slice.h"

/* ---- the phrases ----------------------------------------------------------------------------------- */

/* In a phrase: a|b one of these words, ( ) can be left out, <x> a value of the kind x, whose name in the command is $x.
 * <xy> is of the kind x too, and its name is $y. In the command, what is in { } is there only when the value in it was said.
 *   h heading        d number of degrees   q heading of three figures   w heading of one or two figures, which may be degrees
 *   a altitude       b altitude that cannot be a speed                  n number that can be an altitude or a speed
 *   k speed          u speed with its unit             M Mach number
 *   r runway         f fix                 F fixes                      P name of a departure or arrival
 *   p approach       s left or right       c direction, as degrees      o the opposite direction, as degrees
 *   t taxiway or stand  T taxiways and runways      m number of miles or minutes  l leg of the pattern
 *   j change of speed   y one that is too small for a speed   J one of the size of a speed, with its unit
 *   x code           v callsign            e where it is established, or nothing       A pressure, time      W wind
 *   i any words, as few as there can be, up to a comma, and none that an instruction has, and no number but a frequency: that would be no news
 *   z one more instruction, and nothing behind it
 * and in an IFR clearance:
 *   D name of an airport, in front of that word   E the same without it       Q SID with its number, "LUMI one alfa"
 *   H frequency      N who is called
 * & is no word: there was a "then" in front of the next one. ^ is that too, at the beginning of what was said.
 * What two phrases of the same kind say cannot both be meant for now: 'L' where to fly, 'V' how high, 'S' how fast. */
typedef struct {
    char kind;            /* L V S, 0: may be there with any other; N: news, there is nothing to do; C: a part of an IFR clearance */
    char first;           /* 1: counts before a longer one */
    const char *said, *command;
    char ask;             /* ASK_: it can mean two things; command: what it is about */
} phrase;

#define P(kind, said, command) {kind, 0, said, command, 0}
#define PF(kind, said, command) {kind, 1, said, command, 0}
#define NEWS(said) {'N', 0, said, "", 0}
#define CLR(said, part) {'C', 0, said, part, 0}
#define ASK(said, about, key) {0, 1, said, about, key}

#define TURN "turn|come|make|bring|continue"
#define FLY "fly|maintain|continue|steer|keep"
#define UPDOWN "climb|descend|descent|climbing|descending"
#define DELETE "delete|cancel|disregard|remove|drop|lift|no"
#define CLEARED "cleared|clear"

static const phrase phrases[] = {
    /* ---- where to fly ---- */
    P('L', TURN " (back) (to) <s> (turn) (to) heading <h>", "t$s $h"),
    P('L', TURN " (back) (to) <s> (to) <q>", "t$s $q"),
    P('L', "<s> (turn) (to) heading <h>", "t$s $h"),
    P('L', "<s> (turn) (to) <q>", "t$s $q"),
    ASK(TURN " (back) (to) <s> (to) <w>", "$w", ASK_TURN),
    ASK("(turn|come) (a) <s> 360", "", ASK_CIRCLE),
    PF(0, "make (a) <s> (hand) 360 (turn)", "m$s3"),
    PF(0, "make (a) <s> (hand) 270 (turn)", "m2 $s"),
    PF(0, "(make) (a) <s> (hand) 360 turn", "m$s3"),
    P('L', TURN " (another|further) (to) <s> (another|further) (by) <d> degrees|more", "t$sd $d"),
    P('L', "(" TURN ") (another|further) <d> degrees (to) <s>", "t$sd $d"),
    P('L', "<s> <d> degrees", "t$sd $d"),
    P('L', "(" FLY "|turn|come) (on) (to) heading (of) <h>", "fh $h"),
    P('L', "fly <q>", "fh $q"),
    P('L', "(" FLY ") (on) runway heading", "fh rh"),
    P('L', "(" FLY ") (on) present|current|this heading", "fph"),
    P('L', "stop turn|turning", "fph"),
    P('L', TURN " (to) <s> (turn) (proceed) direct (to) <f> (when able)", "t$s $f"),
    P('L', "<s> turn direct (to) <f>", "t$s $f"),
    P('L', "^ (when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able)", "then $F"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able)", "dct $F"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <f> (when able) & (" FLY "|turn|come) (on) (to) heading (of) <h>", "depart $f $h"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able) (proceed|continue|resume) on course", "dct $F onc"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able) (resume) own nav", "dct $F onc"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able) (resume) flightplan (route)", "dct $F onc"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able) as filed", "dct $F onc"),
    P('L', "(when able) (" CLEARED ") (proceed|fly|go|continue|navigate) direct (to) <F> (when able) rest (of) route unchanged", "dct $F onc"),
    P('L', "depart|leave <f> (on) (fly) heading <h>", "depart $f $h"),
    P('L', "(proceed|continue|resume) on course (when able)", "rejoin"),
    P('L', "(proceed|continue) (resume) own nav (when able)", "rejoin"),
    P('L', "(proceed|continue) (resume) own nav (direct) (to|at) <f>", "rejoin $f"),
    P('L', "resume|rejoin nav|route", "rejoin"),
    P('L', "(resume|rejoin) flightplan (route)", "rejoin"),
    P('L', "resume|rejoin departure|arrival|sid|star", "rejoin"),
    P('L', "resume|rejoin <P> departure|arrival|sid|star", "rejoin $P"),
    P('L', "(" CLEARED ") as filed", "asfiled"),
    P('L', CLEARED " <P> departure|sid", "sid $P"),
    P('L', CLEARED " <P> arrival|star", "star $P"),
    P(0, "(to) intercept|join|capture|track (runway) localizer|final (approach) (course) (inbound)", "loc"),
    P(0, "(to) intercept|join|capture|track (runway) localizer|final (approach) (course) (to|of) <r> (localizer|final) (approach) (course) (inbound)", "loc $r"),
    P(0, "(to) intercept|join|capture|track <r> localizer|final (approach) (course) (inbound)", "loc $r"),
    P('L', "intercept|join <f> <h> radial (inbound)", "radial $f $h"),
    P('L', "intercept|join <h> radial (of|from) <f>", "radial $f $h"),
    P('L', "intercept|join <f> <h> radial outbound", "radial $f $h out"),
    P('L', "intercept|join <h> radial (of|from) <f> outbound", "radial $f $h out"),
    P('L', "intercept|join <f> <h> course (inbound)", "int $f $h"),
    P('L', "intercept|join <h> course (inbound) (to) <f>", "int $f $h"),

    /* ---- holding ---- */
    P('L', "hold (at|over) <f> (as) published", "hfix $f published"),
    P('L', "hold at|over <f> (<s> turns|turn) (<m> minute|minutes legs|leg)", "hfix $f{ $s}{ $mmin}"),
    P('L', "hold at|over <f> (<s> turns|turn) <m> mile|miles|nm legs|leg", "hfix $f{ $s} $mnm"),
    P('L', "hold <o> of <f> (<s> turns|turn) (<m> minute|minutes legs|leg)", "hfix $f $o{ $s}{ $mmin}"),
    P('L', "hold <c> of <f> (as) published", "hfix $f published"),
    P('L', CLEARED " to <f> hold (<c>) (as) published", "hfix $f published"),
    P('L', CLEARED " to <f> hold <o> (<s> turns|turn) (<m> minute|minutes legs|leg)", "hfix $f $o{ $s}{ $mmin}"),
    P('L', "hold (at|over|in) present|current position (<s> turns|turn)", "hhere{ $s}"),
    P('L', "leave|exit|cancel|remove hold|holding (pattern) (instructions)", "xhold"),
    P('L', "leave|exit|cancel|remove hold|holding (pattern) (instructions) at|over <f>", "xhold $f"),

    /* ---- how high ---- */
    P('V', "<U> (back) (to) (maintain) (altitude) (of) <a>", "cm $a $U"),
    P('V', "<U> (back) (to) (maintain) (altitude) (of) <a> now|immediately", "cm $a now $U"),
    P('V', "<U> now|immediately (to) (maintain) <a>", "cm $a now $U"),
    P('V', "immediately <U> (to) (maintain) <a>", "cm $a now $U"),
    P('V', "maintain (altitude) <b>", "cm $b"),
    P('V', "maintain altitude <a>", "cm $a"),
    P('V', "amend|change altitude (to) (maintain) <a>", "cm $a"),
    P('V', "up|down (to) <b>", "cm $b"),
    P('V', "stop climb|descent|climbing|descending at <a>", "cm $a"),
    P('V', "level (off) at <a>", "cm $a"),
    PF('V', "maintain <a> (or above) until", "cm $a"),
    P('V', "maintain <a> (or above) until established <e>", "cm $a"),
    ASK("maintain <n>", "$n", ASK_MAINTAIN),
    P('V', "level (off)", "level"),
    P('V', "stop climb|descent|climbing|descending", "level"),
    P('V', "maintain present|current|this altitude", "level"),
    P('V', "expedite climb|descent|descend (to) (maintain) <a>", "exp $a"),
    P('V', "expedite (climb|descent|descend) through|until|passing|leaving (passing|leaving|reaching) <a>", "exp through $a"),
    P('V', "good|best rate (of) (climb|descent) through|until|passing|leaving (passing|leaving|reaching) <a>", "exp through $a"),
    P(0, "expedite (climb|descent|descend|climbing|descending)", "exp"),
    P(0, "good|best rate (of) (climb|descent)", "exp"),
    P('V', "descend|descent discretion (to) (maintain) <a>", "pd $a"),
    P('V', "descend|descent (to) (maintain) <a> discretion", "pd $a"),
    P('V', "discretion (descend|descent) (to) (maintain) <a>", "pd $a"),
    P('V', "when ready descend|descent (to) (maintain) <a>", "pd $a"),
    P('V', "descend|descent when ready (to) (maintain) <a>", "pd $a"),
    P('V', "climb discretion (to) (maintain) <a>", "cm $a climb"),
    P('V', "climb (to) (maintain) <a> discretion", "cm $a climb"),
    P('V', "(maintain) block (altitude) <a> through|to <a2>", "block $a $2"),
    P('V', "climb via (sid|departure)", "cvia"),
    P('V', "climb via (sid|departure) (except) maintain|to (maintain) <a>", "cvia $a"),
    P('V', "climb via (sid|departure) top altitude <a>", "cvia $a"),
    P('V', "climb via <P> (sid|departure)", "cvia $P"),
    P('V', "climb via <P> (sid|departure) top altitude <a>", "cvia $P $a"),
    P('V', "climb via <P> (sid|departure) (except) maintain|to (maintain) <a>", "cvia $P $a"),
    P('V', "descend via (star|arrival)", "dvia"),
    P('V', "descend via (star|arrival) (except) maintain|to (maintain) <a>", "dvia $a"),
    P('V', "descend via <P> (star|arrival)", "dvia $P"),
    P('V', "descend via <P> (star|arrival) (except) maintain|to (maintain) <a>", "dvia $P $a"),
    P(0, DELETE " (all) altitude restrictions|restriction|limits", "xalt"),
    P(0, "altitude restrictions|restriction|limits cancelled|canceled|deleted", "xalt"),
    P(0, "climb|descend unrestricted", "xalt"),
    P(0, "unrestricted climb|descent", "xalt"),
    P(0, "comply (with) altitude restrictions|limits", "cvia"),
    P(0, "(except) cross <f> at <a>", "cfix $f $a"),
    P(0, "(except) cross <f> at (or) above <a>", "cfix $f above $a"),
    P(0, "(except) cross <f> at (or) below <a>", "cfix $f below $a"),
    P(0, "(except) cross <f> at <a> or above|higher|greater", "cfix $f above $a"),
    P(0, "(except) cross <f> at <a> or below|lower|less", "cfix $f below $a"),
    P(0, "(except) cross <f> at <a> (at) <u>", "cfix $f $a $u"),
    P(0, "(except) cross <f> (at) <u>", "cfix $f $ukt"),
    P(0, "(except) cross <f> (at) <u> or less", "cfix $f $ukt or less"),
    P('V', "(except) cross <f> at maintain <a>", "cm $a by $f"),
    P(0, "(except) cross <m> mile|miles|nm before|from (of) <f> at (maintain) <a>", "cfix $mnm before $f $a"),
    ASK("(except) cross <m> mile|miles|nm <c> (of) <f> at (maintain) <a>", "cross $m miles before $f at $a", ASK_SIDE),

    /* ---- how fast ---- */
    P('S', "maintain|fly|keep|hold (speed) (of|at) <u>", "spd $u"),
    P('S', "maintain|fly|keep|hold (speed) (of|at) <u> or greater|more|better|faster|above", "spd $u or greater"),
    P('S', "maintain|fly|keep|hold (speed) (of|at) <u> or less|slower|below", "spd $u or less"),
    P('S', "maintain|fly|keep|hold speed (of|at) <k>", "spd $k"),
    P('S', "speed (is) (of|at) <k>", "spd $k"),
    P('S', "(maintain|fly|keep|hold|speed) <k> until <m> (mile|miles|nm) (final|out) (from) (runway)", "spd $k until $m"),
    P('S', "(maintain|fly|keep|hold|speed) <k> until final", "spd $k until final"),
    P('S', "(maintain|fly|keep|hold|speed) <k> until <f>", "spd $k until $f"),
    P('S', "<u>", "spd $u"),
    P('S', "<u> or greater|more|better|faster|above", "spd $u or greater"),
    P('S', "<u> or less|slower|below", "spd $u or less"),
    P('S', "reduce|decrease|slow|increase (down|up|back) (speed) (down|up|back) to <k>", "spd $k"),
    P('S', "reduce|decrease|slow|increase (down|up|back) (speed) (down|up|back) to <k> until <m> (mile|miles|nm) (final|out)", "spd $k until $m"),
    P('S', "reduce|decrease|slow|increase (down|up|back) (speed) (down|up|back) to <k> until <f>", "spd $k until $f"),
    P('S', "reduce|decrease|slow (down) (speed) by <j>", "spd -$j"),
    P('S', "increase (speed) by <j>", "spd +$j"),
    P('S', "reduce|decrease|slow (down) (speed) <y>", "spd -$y"), /* "slow 60" is a speed: light aircraft fly it */
    P('S', "increase (speed) <y>", "spd +$y"),
    P('S', "reduce|decrease speed <J>", "spd -$J"), /* "reduce speed 40 knots": the FAA's words for so much less */
    P('S', "increase speed <J>", "spd +$J"),
    P('S', "(" FLY "|speed) <j> slower|less", "spd -$j"),
    P('S', "(" FLY "|speed) <j> faster|more", "spd +$j"),
    P('S', "reduce|decrease|slow|increase (down) (speed) <k>", "spd $k"),
    P('S', "back to <u>", "spd $u"),
    P('S', "(do) not exceed <k>", "spd $k or less"),
    P('S', "maximum|max speed <k>", "spd $k or less"),
    P('S', "minimum speed <k>", "spd $k or greater"),
    P('S', "maintain|keep|hold present|current|this speed", "spd present"),
    P('S', "(resume) normal speed", "rns"),
    P('S', "resume published speed", "rns"),
    P('S', "resume speed", "rns"),
    P('S', "comply (with) (published) speed restrictions|limits", "rns"),
    P('S', "comply (with) (published) speeds|restrictions", "rns"),
    P('S', "no (atc) speed restrictions|restriction|limits|limit", "spd high"),
    P('S', "(maintain|fly) high speed (approved)", "spd high"),
    P('S', DELETE " (all) (published) speed restrictions|restriction|limits|limit", "xspd"),
    P('S', "(all) speed restrictions|restriction|limits|limit cancelled|canceled|deleted", "xspd"),
    P('S', "speed (is) discretion|yours", "xspd"),
    P('S', "speed's yours", "xspd"),
    P('S', "reduce|slow (down) (speed) (to) (final|minimum) approach speed", "fas"),
    P('S', "(fly|maintain) final approach speed", "fas"),
    P('S', "(maintain|fly|slow|reduce) (down) (to) slowest|minimum (practical) (clean) (speed)", "slowest"),
    P('S', "(maintain|fly|keep) maximum|max|best|fastest forward (speed)", "fastest"),
    P('S', "(maintain|fly|keep) maximum|max|fastest (practical) speed", "fastest"),
    P('S', "(maintain|fly|resume) (speed) mach <M>", "mach $M"),

    /* ---- approaches ---- */
    PF(0, "established <e> " CLEARED " (straightin) <p> (approach)", "app $p vectors"),
    P('L', "turn|come|fly (to) (<s>) (turn) (to) heading <h> (" UPDOWN ") (to) maintain <a> (or above) (until) (established) <e> " CLEARED " (straightin) <p> (approach)",
      "ptac{ $s} $h $a $p"),
    P('L', "turn|come|fly (to) (<s>) (turn) (to) heading <h> (until established) <e> " CLEARED " (straightin) <p> (approach)", "ptac{ $s} $h $p"),
    P(0, CLEARED " <p> (approach)", "app $p"),
    P(0, CLEARED " <r> approach", "app $r"),
    P(0, CLEARED " straightin <p> (approach)", "app $p straight"),
    P(0, CLEARED " <p> straightin (approach)", "app $p straight"),
    P(0, CLEARED " <p> (approach) via|from|at <f> (transition)", "app $p $f"),
    P(0, CLEARED " <f> transition <p> (approach)", "app $p $f"),
    P(0, CLEARED " <p> approach circle (to) (land) <ry>", "app $p circle $y"),
    P(0, CLEARED " approach", "app"),
    P(0, CLEARED " approach <r>", "app $r"),
    P(0, CLEARED " visual (approach) <r> (approach)", "visual $r"),
    P(0, CLEARED " <r> visual (approach)", "visual $r"),
    P(0, CLEARED " visual (approach)", "visual"),
    P(0, CLEARED " visual (approach) <r> (approach) follow|behind <v>", "visual $r behind $v"),
    P(0, "expect (to) <p> (approach)", "expect $p"),
    P(0, "expect <r> (approach)", "expect $r"),
    P(0, "expect <p> (approach) via|from|at <f> (transition)", "expect $p $f"),
    P(0, "expect vectors|vector (to) <p> (final) (approach) (course)", "expect $p vectors"),
    P(0, "expect <p> (approach) vectors", "expect $p vectors"),
    P(0, "expect vectors|vector <r>", "expect $r vectors"),
    P(0, "expect (vectors|vector) (to) visual (approach) <r> (approach)", "expect visual $r"),
    P(0, "cancel approach (clearance)", "capp"),
    P(0, "approach clearance cancelled|canceled", "capp"),
    P(0, "break (off) approach", "capp"),
    P(0, "circle (to) (land) <r>", "circle $r"),
    P(0, "sidestep (to) <r>", "sidestep $r"),
    P(0, "change (to) <r>", "rwy $r"),
    P(0, "change|switch (to) runway (to) <r>", "rwy $r"),
    P(0, "change|switch (to) runway (to) <r> (make|enter|join) <s> (hand) (closed) traffic|downwind", "rwy $r $s"),
    P('L', "(execute|fly) missed approach (as) (published)", "missed"),
    P('L', "go missed", "missed"),
    P(0, "goaround", "ga"),
    P('L', "goaround (" FLY ") runway heading", "ga rh"),
    P('L', "goaround (" FLY ") runway heading (" UPDOWN ") (to) (maintain) <a>", "ga rh $a"),
    P('L', "goaround (" FLY "|turn) (<s>) heading <h>", "ga{ $s} $h"),
    P('L', "goaround (" FLY "|turn) (<s>) heading <h> (" UPDOWN ") (to) (maintain) <a>", "ga{ $s} $h $a"),
    P('V', "goaround (" UPDOWN ") (to) (maintain) <b>", "ga $b"),

    /* ---- back to the airport ---- */
    P('L', "return|returning (back) (to) (departure) field|airport|base", "return"),
    P('L', "return|returning (back) (to) (departure) field|airport|base (expect) (vectors) (to) <p> (approach)", "return $p"),
    P('L', "return|returning (back) (to) (departure) field|airport|base (expect) (vectors) (to) <r>", "return $r"),
    P('L', "return|returning (to) land|landing (<r>)", "return{ $r}"),
    P('L', "come|turn|head|go back (to) field|airport|base", "return"),
    P('L', "clear|cancel|delete|erase|disregard flightplan", "return"),

    /* ---- reports ---- */
    P(0, "report (passing|leaving|reaching|crossing|over|at) <f>", "report $f"),
    P(0, "report (passing|leaving|reaching|crossing|at) <a>", "report $a"),
    P(0, "report (on) (a) <m> mile|miles|nm (final|out)", "report $mnm"),
    P(0, "report established <e>", "report established"),

    /* ---- take-off ---- */
    P(0, "(<r>) (at <t>) lineup (wait) (<r>)", "pos{ runway $r}"),
    P(0, "(<r>) (at <t>) (taxi) (in|into) position hold (<r>)", "pos{ runway $r}"),
    P(0, "(<r>) (at <t>) into position (<r>)", "pos{ runway $r}"),
    P(0, "(<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>) (without) (delay)", "cto{ runway $r}"),
    P(0, "(<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>) (" FLY ") runway heading", "cto rh{ runway $r}"),
    P(0, "(" FLY ") runway heading (<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>)", "cto rh{ runway $r}"),
    P(0, "(<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>) (turn|come|fly) (<s>) (turn) (to) heading <h>", "cto{ $s} $h{ runway $r}"),
    P(0, "(turn|come|fly) (<s>) (turn) (to) heading <h> (<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>)", "cto{ $s} $h{ runway $r}"),
    P(0, "(<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>) (make) <s> (hand) (closed) traffic", "ctom$st{ runway $r}"),
    P(0, "(make) <s> (hand) (closed) traffic (<r>) (at <t>) " CLEARED " (immediate) takeoff (<r>)", "ctom$st{ runway $r}"),
    P(0, "cancel|abort|reject|stop takeoff (clearance)", "ctoc"),
    P(0, "takeoff clearance cancelled|canceled", "ctoc"),
    P(0, "cancel land|landing clearance", "cl off"),
    P(0, "land|landing clearance cancelled|canceled", "cl off"),

    /* ---- landing ---- */
    P(0, "(<r>) " CLEARED " (to) land|landing (<r>)", "cl{ $r}"),
    P(0, "(<r>) (" CLEARED ") (make) touchgo (<r>) (approved)", "tg{ runway $r}"),
    P(0, "(<r>) (" CLEARED ") (make) stopgo (<r>) (approved)", "sg{ runway $r}"),
    P(0, "(<r>) (" CLEARED ") (make) (a) lowapproach (<r>) (approved)", "la{ runway $r}"),
    P(0, "(<r>) (" CLEARED ") (make) (it) (a) fullstop (landing) (<r>)", "fs{ runway $r}"),
    ASK("(<r>) " CLEARED " option (<r>)", "", ASK_OPTION),
    P(0, "land hold short (of) <t>", "lahso $t"),
    P(0, "exit|vacate|turnoff (runway) (at|on|onto) (taxiway) <t>", "exit $t"),
    P(0, "turn (<s>) (at|on|onto) (taxiway) <t>", "exit $t{ $s}"),
    P(0, "<s> turn (at|on|onto) (taxiway) <t>", "exit $t $s"),
    P(0, "exit|vacate|turnoff (runway) (to) <s> (when able)", "e$s"),
    P(0, "turn <s> when able", "e$s"),
    P(0, "(turn) next <s>", "e$s"),
    P(0, "(turn) <s> (at) next taxiway", "e$s"),

    /* ---- the pattern ---- */
    P(0, "(make) <s> (hand) (closed) traffic (approved)", "m$st"),
    P(0, "enter|join|make (a) <s> (hand) downwind (leg) (<r>)", "e$sd{ $r}"),
    P(0, "enter|join|make (a) <s> (hand) base (leg) (<r>)", "e$sb{ $r}"),
    P(0, "enter|join|make (a) <s> (hand) crosswind (leg) (<r>)", "e$sc{ $r}"),
    P(0, "enter|join|make|continue (a) (<m> mile|miles|nm) (straightin) final|straightin (approach) (<r>)", "ef{ $r}"),
    P(0, "extend (<l>) (leg)", "ext{ $l}"),
    P(0, "i'll|tower|i|we'll|we (will) call (<l>) (turn)", "ext"),
    P(0, "turn (<s>) base (approved)", "tb"),
    P(0, "base (turn) approved", "tb"),
    P(0, "turn (<s>) crosswind", "tc"),
    P(0, "turn (<s>) downwind", "td"),
    P(0, "(make) (a) short approach (approved)", "msa"),
    P(0, "(make) (a) normal approach", "mna"),
    P(0, "make (a) (hand) 270 (turn)", "m2"),
    P('L', "orbit|circle (to) <s>", "orbit $s"),
    P('L', "make <s> (hand) orbit|orbits|circle|circles", "orbit $s"),
    P(0, "(make) sturns (approved)", "mls"),
    P(0, "(make) sturns (to) (<s>)", "m$ss"),

    /* ---- on the ground ---- */
    P(0, "hold|stop position|there|here", "hold"),
    P(0, "hold short", "hold short"),
    P(0, "hold short (of) (taxiway) <t>", "hold short of $t"),
    P(0, "hold short (of) (taxiway) <r> at <t>", "hold short of $r"),
    P(0, "hold short (of) <T>", "hold short of $T"),
    P(0, "hs|short (of) <T>", "hs $T"),
    P(0, "hold at (taxiway) <t>", "hold at $t"), /* a longer name: hfix, which knows what to do on the ground */
    P(0, "continue|resume taxi|taxiing", "res"),
    P(0, "continue|res", "res"),
    P(0, "give way (to) <v>", "giveway $v"), /* and with a taxi instruction behind it, typed or said: cmd.c */
    P(0, "yield|giveway|gw (to) <v>", "giveway $v"),
    P(0, "follow|following (behind) <v>", "follow $v"),
    P(0, "follow|following (behind) <v> (traffic) (on|at) (a) (short|long) (<m>) (mile|miles|nm) <l>", "follow $v $l"),
    P(0, "follow|following traffic", "follow"),
    P(0, "follow|following (traffic) (on|at) (a) (short|long) (<m>) (mile|miles|nm) <l>", "follow $l"),
    P(0, "(you're|you) (are) number <m> behind <v>", "follow $v"),
    P(0, "(you're|you) (are) number <m> behind <v> (traffic) (on|at) (a) (short|long) (<m2>) (mile|miles|nm) <l>", "follow $v $l"),
    P(0, "cross <r> (at <t>) (without) (delay)", "cross $r"),
    P(0, "cross (taxiway) <t>", "cross $t"),
    P(0, "<r> taxi (to) via <T>", "taxi $T $r"),
    P(0, "<r> taxi (to) via <T> hold short (of) <T2>", "taxi $T $r hs $2"),
    P(0, "taxi (to) <r> via <T>", "taxi $T $r"),
    P(0, "taxi (to) <r> via <T> hold short (of) <T2>", "taxi $T $r hs $2"),
    P(0, "taxi (to) runway <r>", "taxi $r"),
    P(0, "taxi (to) via <r> <T>", "taxi via $r $T"), /* along that runway */
    P(0, "taxi (to) via <r> <T> hold short (of) <T2>", "taxi via $r $T hs $2"),
    P(0, "taxi via <T>", "taxi $T"),
    P(0, "taxi (to) via <T> hold short (of) <T2>", "taxi $T hs $2"),
    P(0, "taxi <T> hold short (of) <T2>", "taxi $T hs $2"),
    P(0, "taxi (to) stand|gate|parking|spot|ramp <t>", "taxi @$t"),
    P(0, "taxi (to) stand|gate|parking|spot|ramp <t> via <T>", "taxi $T @$t"),
    P(0, "taxi (to) stand|gate|parking|spot|ramp <t> via <T> hold short (of) <T2>", "taxi $T @$t hs $2"),
    P(0, "push|pushback (start) approved|discretion", "push"),
    P(0, "push|pushback (start) (approved|discretion) face|facing|nose <c>", "push $c"),
    P(0, "push|pushback (start) (approved|discretion) tail <o>", "push $o"),
    P(0, "push|pushback (start) (approved|discretion) on|onto|into (taxiway) <t>", "push $t"),
    P(0, "push|pushback (start) (approved|discretion) on|onto|into (taxiway) <t> face|facing|nose <c>", "push $t $c"),
    P(0, "push|pushback (start) (approved|discretion) on|onto|into (taxiway) <t> tail <o>", "push $t $o"),

    /* ---- transponder and radio ---- */
    P(0, "squawk <x>", "sq $x"),
    P(0, "recycle|reset (transponder) (squawk) <x>", "sq $x"),
    P(0, "squawk <x> ident", "sqi $x"),
    P(0, "(squawk) ident", "id"),
    P(0, "squawk vfr", "sq 1200"),
    P(0, "squawk standby", "ss"),
    P(0, "stop squawk", "ss"),
    P(0, "squawk normal|altitude|charlie", "sn"),
    P(0, "squawk mode c|charlie", "sn"),
    P(0, "contact|monitor <i>", "contact $i"),
    P(0, "switch|over to <i>", "contact $i"),

    /* ---- later ---- */
    P(0, "passing|leaving|reaching|after|over <b> <z>", "at $b $z"),
    P(0, "passing|leaving|reaching|after|over <f> <z>", "at $f $z"),
    P(0, "when|once|after established <e> <z>", "at established $z"),

    /* ---- nothing to do ---- */
    NEWS("radar contact"),
    NEWS("radar contact <i>"),
    NEWS("roger|wilco|thanks|affirmative|correct"),
    NEWS("thank you"),
    NEWS("readback correct"),
    NEWS("good day|night|morning|evening|afternoon"),
    NEWS("wind <W>"),
    NEWS("altimeter|qnh <A> (hectopascals|hpa|inches)"),
    NEWS("caution <i>"),
    NEWS("(you're|you) (are) number <m>"),
    NEWS("continue approach|inbound"),
    NEWS("frequency change approved"),
    NEWS("remain (on) this frequency"),
    NEWS("no delay (expected)"),
    NEWS("expect further clearance (at) <A> (z|zulu)"),
    NEWS("expect <a> <m> minutes after departure"),
    NEWS("vector|vectors (to) final (approach) (course)"),
    NEWS("vector|vectors (to) <p> (final) (approach) (course)"),
    NEWS("vector|vectors (to) visual (approach) (<r>)"),
    NEWS("<m> mile|miles|nm from|north|south|east|west|northeast|northwest|southeast|southwest (of) <f>"),
    NEWS("<m> mile|miles|nm from|north|south|east|west|northeast|northwest|southeast|southwest (of) (departure) airport|field|threshold"),
    NEWS("<m> mile|miles|nm from|north|south|east|west|northeast|northwest|southeast|southwest (of) <r>"),
    NEWS("spacing|traffic|separation|sequence|sequencing"), /* "... for spacing" */
    NEWS("traffic no (longer) (a) factor"),

    /* ---- an IFR clearance, from "cleared to" on: all of it is one command, `clr` with these parts. In the words and the order of the FAA
     * and of ICAO. What its route is comes last. */
    CLR(CLEARED " to <D> airport|aerodrome|airfield|field", "to off"), /* which airport that is, nobody can look up: its destination */
    CLR(CLEARED " to <E>", "to off"),
    CLR(CLEARED " to <f>", "to $f"),
    CLR("hold (at|over) (<f>) (as) published", ""),
    CLR("expect further clearance (at) <A> (z|zulu)", "efc $A"),
    CLR("(from|departing|departure|takeoff) <r>", "rwy $r"),
    CLR("(" CLEARED ") (via) <Q> (departure|sid)", "sid $Q"),
    CLR("(" CLEARED ") (via) <Q> (departure|sid) <f> transition", "sid $Q.$f"),
    CLR("(" CLEARED ") (via|rest) (of) (route) as filed", "filed"),
    CLR("(" CLEARED ") (via) flightplan (route)", "filed"),
    CLR("rest (of) route unchanged", "filed"),
    CLR("(" CLEARED ") via <F>", "rte $F"),
    CLR("(" CLEARED ") via <F> as filed", "rte $F filed"),
    CLR("(" CLEARED ") via <F> flightplan (route)", "rte $F filed"),
    CLR("(" CLEARED ") (via|proceed) direct (to) <f>", "direct $f"),
    CLR("(" CLEARED ") (via|proceed) direct (to) <f> as filed", "direct $f filed"),
    CLR("(" CLEARED ") (via|proceed) direct (to) <f> flightplan (route)", "direct $f filed"),
    CLR("(" CLEARED ") (via|proceed) direct (to) <F> as filed", "rte $F filed"),
    CLR("(via|expect) (radar) vectors|vector", "vectors"),
    CLR("(via|expect) (radar) vectors|vector (to) <f> (as) (filed)", "vectors rte $f filed"),
    CLR("(after) (departure|takeoff) (" FLY ") runway heading (expect) (radar) (vectors|vector)", "rh"),
    CLR("(after) (departure|takeoff) (" FLY ") runway heading (expect) (radar) vectors|vector (to) <f> (as) (filed)", "rh rte $f filed"),
    CLR("(after) (departure|takeoff) (turn|" FLY ") (<s>) (turn) (to) heading <h> (expect) (radar) (vectors|vector)", "hdg $h{ $s}"),
    CLR("(after) (departure|takeoff) (turn|" FLY ") (<s>) (turn) (to) heading <h> (expect) (radar) vectors|vector (to) <f> (as) (filed)", "hdg $h{ $s} rte $f filed"),
    CLR("climb via (sid|departure)", "cvia"),
    CLR("climb via (sid|departure) (except) maintain|to (maintain) (altitude) <a> (initially)", "cvia $a"),
    CLR("climb via (sid|departure) top altitude <a>", "cvia $a"),
    CLR("(initially) (climb) (initially) maintain (initially) (altitude) <a> (initially)", "cm $a"),
    CLR("(initially) climb (initially) to (altitude) <a> (initially)", "climb $a"), /* that is not the same everywhere: simclear.c */
    CLR("initial (climb) (to) (altitude|level) <a>", "climb $a"),
    CLR("climb unrestricted (to) (maintain) (altitude) <a>", "unr $a"),
    CLR("unrestricted climb (to) (maintain) (altitude) <a>", "unr $a"),
    CLR(DELETE " (all) (sid) level|altitude restrictions|restriction (at <F>)", "xalt{ $F}"),
    CLR("(all) (sid) level|altitude restrictions|restriction cancelled|canceled (at <F>)", "xalt{ $F}"),
    CLR(DELETE " (all) (sid) speed restrictions|restriction (at <F>)", "xspd{ $F}"),
    CLR("(all) (sid) speed restrictions|restriction cancelled|canceled (at <F>)", "xspd{ $F}"),
    CLR(DELETE " (all) (sid) level|altitude speed restrictions|restriction (at <F>)", "xalt{ $F} xspd{ $F}"),
    CLR("(all) (sid) level|altitude speed restrictions|restriction cancelled|canceled (at <F>)", "xalt{ $F} xspd{ $F}"),
    CLR("expect (altitude) <a>", "expect $a"),
    CLR("expect (altitude) <a> (within) <m> minutes|minute after departure|takeoff", "expect $a $m"),
    CLR("<m> minutes|minute after departure|takeoff expect (altitude) <a>", "expect $a $m"),
    CLR("(departure) frequency (is) (on) <H>", "freq $H"),
    CLR("departure (is) (on) <H>", "freq $H"),
    CLR("(when|once|after) (airborne|departure) contact|monitor <N> (on|at) <H>", "freq $H"),
    CLR("squawk (code) <x>", "sq $x"),
    CLR("qnh|altimeter <A> (hectopascals|hpa|inches)", ""),
    CLR("information <t>", ""),
};
enum { PHRASES = sizeof phrases / sizeof phrases[0] };

/* ---- words ----------------------------------------------------------------------------------------- */

enum { WORDS = 72, WORD = 28, VALUES = 8 };

typedef struct {
    char w[WORD], as[WORD];   /* in small letters; as it was written */
    const char *from;         /* there it is in the line */
    char spelled;             /* a figure in letters: "seven" */
    char tight;               /* only a '-' is between it and the word before */
    char comma;               /* a comma is behind it, or a full stop */
    char then;                /* "then" was in front of it */
} word;

typedef struct {
    char name, kind;
    unsigned char at, n;      /* words */
} value;

typedef struct {
    int row;
    unsigned char end, nv;
    value v[VALUES];
} piece;

typedef struct {
    word v[WORDS];
    int n;
    char state[WORDS + 1];    /* from there to the end: 0 not looked at, 1 a chain of phrases, 2 not */
    piece best[WORDS + 1];
    int far;                  /* where the first word is that belongs to nothing */
    char cleared;             /* it is an IFR clearance: only its phrases count, and else all others */
} text;

static char small(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
static int digit(char c) { return c >= '0' && c <= '9'; }
static int letter(char c) { return c >= 'a' && c <= 'z'; }

/* Is w (n long) one of these, with '|' or a blank between them? */
static int among(const char *list, const char *w, size_t n)
{
    while (*list != '\0') {
        size_t k = strcspn(list, "| ");
        if (k == n && memcmp(list, w, n) == 0)
            return 1;
        list += k + (list[k] != '\0');
    }
    return 0;
}

static int in(const char *list, const word *w) /* what among() does, for a word */ { return among(list, w->w, strlen(w->w)); }

static size_t figures(const char *z)
{
    size_t i = 0;
    while (digit(z[i]))
        i++;
    return i;
}

static int number_of(const char *z) /* all figures, at most 6 */
{
    int v = 0;
    size_t i, n = figures(z);
    if (n == 0 || n > 6 || z[n] != '\0')
        return -1;
    for (i = 0; i < n; i++)
        v = v * 10 + (z[i] - '0');
    return v;
}

static void set_word(word *w, const char *z)
{
    size_t n = strlen(z);
    n = n < WORD ? n : WORD - 1u;
    memcpy(w->w, z, n);
    w->w[n] = '\0';
    memcpy(w->as, w->w, n + 1u);
}

static void put_figures(word *w, long v)
{
    char z[24];
    size_t i = sizeof z;
    z[--i] = '\0';
    do
        z[--i] = (char)('0' + v % 10);
    while ((v /= 10) > 0 && i > 0);
    set_word(w, z + i);
}

static void take_out(text *t, int i, int n)
{
    int j;
    for (j = i; j + n < t->n; j++)
        t->v[j] = t->v[j + n];
    t->n -= n;
}

/* 0, or -1: longer than anybody says */
static int cut(text *t, const char *p, const char *end)
{
    int tight = 0;
    while (p < end) {
        word *w;
        size_t n = 0, i;
        const char *q = p;
        if (*p == ' ' || *p == '\t' || *p == ',') {
            if (*p == ',' && t->n > 0)
                t->v[t->n - 1].comma = 1;
            p++;
            tight = 0;
            continue;
        }
        while (q < end && *q != ' ' && *q != '\t' && !(*q == ',' && !(q > p && digit(q[-1]) && end - q > 3 && digit(q[1]) && digit(q[2]) && digit(q[3]) &&
                                                                       (end - q == 4 || !digit(q[4])))))
            q++;
        /* "touch-and-go" is three words, "r27-z" one */
        for (i = 0; p + i < q && !digit(p[i]); i++) {
        }
        if (p + i == q)
            for (i = 1; p + i + 1 < q; i++)
                if (p[i] == '-') {
                    q = p + i;
                    break;
                }
        if (t->n == WORDS)
            return -1;
        w = &t->v[t->n];
        memset(w, 0, sizeof *w);
        w->from = p;
        for (i = 0; p + i < q; i++) {
            if (p[i] == ',')
                continue; /* "5,000" */
            if (n == WORD - 1u)
                return -1;
            w->as[n] = p[i];
            w->w[n++] = small(p[i]);
        }
        for (; n > 0 && strchr(".!?:", w->w[n - 1u]) != NULL; n--)
            w->comma = 1;
        w->w[n] = w->as[n] = '\0';
        w->tight = (char)tight;
        t->n += n > 0;
        tight = q < end && *q == '-';
        p = q + tight;
    }
    return 0;
}

static const struct {
    const char *said, *one;
} together[] = {
    {"take off", "takeoff"},       {"go around", "goaround"},        {"touch go", "touchgo"},       {"stop go", "stopgo"},
    {"low approach", "lowapproach"}, {"full stop", "fullstop"},      {"side step", "sidestep"},     {"line up", "lineup"},
    {"straight in", "straightin"}, {"s turns", "sturns"},            {"s turn", "sturns"},          {"flight plan", "flightplan"},
    {"flight planned", "flightplan"}, {"push back", "pushback"},     {"turn off", "turnoff"},       {"three sixty", "360"},
    {"two seventy", "270"},        {"own navigation", "own nav"},    {"at pilot's discretion", "discretion"},
    {"at pilots discretion", "discretion"}, {"at pilot discretion", "discretion"}, {"pilot's discretion", "discretion"},
    {"pilots discretion", "discretion"},    {"pilot discretion", "discretion"},    {"at discretion", "discretion"},
};
static const struct {
    const char *said, *one;
} same_as[] = {
    {"localiser", "localizer"}, {"loc", "localizer"}, {"navigation", "nav"},  {"rwy", "runway"},   {"hdg", "heading"},  {"dct", "direct"},
    {"centre", "center"},       {"airspeed", "speed"}, {"take-off", "takeoff"}, {"til", "until"},    {"till", "until"},   {"sturn", "sturns"},
    {"luaw", "lineup"},         {"clearance", "clearance"},                    {"kts", "knots"},     {"kt", "knots"},     {"knot", "knots"},
    {"ft", "feet"},             {"degree", "degrees"}, {"deg", "degrees"},    {"restricted", "restrictions"},
};

/* "ten", "fifty", "fifty five": two figures */
static void tens(text *t)
{
    static const char *const teen[] = {"ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
    static const char *const ten[] = {"twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
    int i, j;
    for (i = 0; i < t->n; i++) {
        word *w = &t->v[i];
        int v = 0;
        for (j = 0; j < 10; j++)
            if (strcmp(w->w, teen[j]) == 0)
                v = 10 + j;
        for (j = 0; j < 8; j++)
            if (strcmp(w->w, ten[j]) == 0)
                v = 20 + 10 * j;
        if (v == 0)
            continue;
        if (v >= 20 && i + 1 < t->n && !w->comma && w[1].spelled && w[1].w[0] != '0') {
            v += w[1].w[0] - '0';
            w->comma = w[1].comma;
            take_out(t, i + 1, 1);
        }
        put_figures(w, v);
        w->spelled = 1;
    }
}

/* What is said in several ways becomes one. */
static void even_out(text *t)
{
    static const char empty[] = "the and then your please uh um sir maam ma'am for okay ok just";
    static const char figure[] = "zero one two three four five six seven eight nine";
    int i, j;
    size_t k;
    char then = 0;
    for (i = 0; i < t->n;) { /* what says nothing */
        then |= (char)in("then", &t->v[i]);
        if (in(empty, &t->v[i])) {
            if (i > 0 && t->v[i].comma)
                t->v[i - 1].comma = 1;
            take_out(t, i, 1);
        } else {
            t->v[i++].then = then;
            then = 0;
        }
    }
    for (i = 0; i < t->n; i++) {
        word *w = &t->v[i];
        for (k = 0; k < sizeof same_as / sizeof same_as[0]; k++)
            if (strcmp(w->w, same_as[k].said) == 0)
                set_word(w, same_as[k].one);
    }
    for (i = 0; i < t->n; i++)
        for (k = 0; k < sizeof together / sizeof together[0]; k++) {
            const char *p = together[k].said, *one = together[k].one;
            int n = 0;
            for (j = i; j < t->n && *p != '\0'; j++, n++) {
                size_t z = strcspn(p, " ");
                if (strlen(t->v[j].w) != z || memcmp(t->v[j].w, p, z) != 0)
                    break;
                p += z + (p[z] == ' ');
            }
            if (*p != '\0')
                continue;
            if (strchr(one, ' ') != NULL) { /* "own nav" */
                set_word(&t->v[i + 1], strchr(one, ' ') + 1);
                break;
            }
            set_word(&t->v[i], one);
            t->v[i].comma = t->v[i + n - 1].comma;
            take_out(t, i + 1, n - 1);
            break;
        }
    for (i = 0; i < t->n; i++) { /* figures in letters */
        const char *p = figure;
        word *w = &t->v[i];
        const char *z = strcmp(w->w, "niner") == 0 ? "nine" : strcmp(w->w, "tree") == 0 ? "three" : strcmp(w->w, "fife") == 0 ? "five" : w->w;
        for (j = 0; j < 10; j++) {
            size_t n = strcspn(p, " ");
            if (strlen(z) == n && memcmp(p, z, n) == 0) {
                put_figures(w, j);
                w->spelled = 1;
                break;
            }
            p += n + (p[n] == ' ');
        }
    }
    tens(t);
    for (i = 0; i + 1 < t->n; i++) /* "two seven zero", "two fifty" */
        while (i + 1 < t->n && t->v[i].spelled && t->v[i + 1].spelled && !t->v[i].comma && strlen(t->v[i].w) < 5u) {
            char z[WORD];
            size_t n = strlen(t->v[i].w);
            memcpy(z, t->v[i].w, n);
            memcpy(z + n, t->v[i + 1].w, 3); /* one or two figures and the end */
            set_word(&t->v[i], z);
            t->v[i].comma = t->v[i + 1].comma;
            take_out(t, i + 1, 1);
        }
    for (i = 0; i + 1 < t->n; i++) { /* "one zero thousand five hundred" */
        int v = number_of(t->v[i].w), h;
        if (v < 1 || v > 99)
            continue;
        if (strcmp(t->v[i + 1].w, "thousand") == 0) {
            v *= 1000;
            t->v[i].comma = t->v[i + 1].comma;
            take_out(t, i + 1, 1);
            if (i + 2 < t->n && (h = number_of(t->v[i + 1].w)) >= 1 && h <= 9 && strcmp(t->v[i + 2].w, "hundred") == 0) {
                v += h * 100;
                t->v[i].comma = t->v[i + 2].comma;
                take_out(t, i + 1, 2);
            }
            put_figures(&t->v[i], v);
        } else if (v <= 9 && strcmp(t->v[i + 1].w, "hundred") == 0) {
            v *= 100;
            t->v[i].comma = t->v[i + 1].comma;
            take_out(t, i + 1, 1);
            if (i + 1 < t->n && !t->v[i].comma && t->v[i + 1].spelled && (h = number_of(t->v[i + 1].w)) >= 1 && h <= 99) { /* "one hundred eighty" */
                v += h;
                t->v[i].comma = t->v[i + 1].comma;
                take_out(t, i + 1, 1);
            }
            put_figures(&t->v[i], v);
        }
    }
    for (i = 0; i + 2 < t->n; i++) /* "heading 250 degrees" */
        if (in("heading", &t->v[i]) && !t->v[i + 1].comma && in("degrees", &t->v[i + 2]) && strlen(t->v[i + 1].w) == 3u && number_of(t->v[i + 1].w) >= 0) {
            t->v[i + 1].comma = t->v[i + 2].comma;
            take_out(t, i + 2, 1);
        }
    for (i = 0; i + 1 < t->n; i++) { /* "flight level three five zero one zero minutes" is 350 and 10 */
        const char *z = t->v[i].w;
        int fl = i > 0 && strcmp(t->v[i - 1].w, "level") == 0;
        size_t n = figures(z);
        if (fl && t->v[i].spelled && (n == 4u || n == 5u) && z[n] == '\0' && in("minutes minute", &t->v[i + 1]) && t->n < WORDS) {
            int j2;
            for (j2 = t->n; j2 > i + 1; j2--)
                t->v[j2] = t->v[j2 - 1];
            t->n++;
            t->v[i + 1] = t->v[i];
            set_word(&t->v[i + 1], z + 3);
            t->v[i].w[3] = t->v[i].as[3] = '\0';
        }
    }
    for (i = 0; i < t->n; i++) { /* "flight level 120", "fl 120", "point seven eight", "118 point 6" */
        int two = i + 1 < t->n && strcmp(t->v[i].w, "flight") == 0 && strcmp(t->v[i + 1].w, "level") == 0;
        if ((two || strcmp(t->v[i].w, "fl") == 0) && i + 1 + two < t->n && number_of(t->v[i + 1 + two].w) > 0) {
            char z[WORD] = "fl";
            size_t n = strlen(t->v[i + 1 + two].w);
            memcpy(z + 2, t->v[i + 1 + two].w, n + 1u);
            set_word(&t->v[i], z);
            t->v[i].comma = t->v[i + 1 + two].comma;
            take_out(t, i + 1, 1 + two);
        } else if (i + 1 < t->n && in("point decimal", &t->v[i]) && figures(t->v[i + 1].w) > 0) {
            char z[WORD];
            int before = i > 0 && number_of(t->v[i - 1].w) >= 0 && !t->v[i - 1].comma;
            size_t n = before ? strlen(t->v[i - 1].w) : 0, m = strlen(t->v[i + 1].w);
            if (n + m + 2u > sizeof z)
                continue;
            if (before)
                memcpy(z, t->v[i - 1].w, n);
            z[n] = '.';
            memcpy(z + n + 1u, t->v[i + 1].w, m + 1u);
            set_word(&t->v[i - before], z);
            t->v[i - before].comma = t->v[i + 1].comma;
            take_out(t, i - before + 1, 1 + before);
        }
    }
}

/* ---- values ---------------------------------------------------------------------------------------- */

/* Words of the phrases, which are no name of a fix. A fix that is named like one can be given with the command itself. */
static const char reserved[] =
    "a able above after again airport altitude amend approach approved arrival as at back base before behind below block bring by cancel canceled cancelled "
    "change circle clean clear cleared climb climbing closed come comply contact continue course cross crosswind current degrees delay "
    "delete departure depart descend descending descent direct discretion disregard down downwind east enter established exceed except exit "
    "expect expedite extend face facing feet field filed final fly follow forward frequency from give goaround greater hand heading "
    "hold holding i ident immediate immediately in inbound increase intercept into is join knots land landing leave leaving left legs "
    "less level lineup localizer lowapproach mach maintain make maximum mile miles minimum minutes missed monitor more nav nm normal north not now "
    "of off on once onto option or out outbound over own passing point position present proceed published push pushback radial radar rate reaching "
    "reduce rejoin report restrictions resume return right route runway short sid sidestep slow slowest south speed squawk star stop switch "
    "straightin sturns taxi taxiway there this through to touchgo traffic transition turn turnoff turns until up vacate vector "
    "vectors via visual wait way west when will wind with without yield flightplan "
    "ils rnav rnp gps gls vor ndb lda sdf igs tacan";

static int is_name(const char *z, size_t least)
{
    size_t i, n = strlen(z), letters = 0;
    for (i = 0; i < n; i++) {
        letters += (size_t)letter(z[i]);
        if (!letter(z[i]) && !digit(z[i]) && strchr("./-", z[i]) == NULL)
            return 0;
    }
    return n >= least && letters > 0 && !among(reserved, z, n);
}

int phrase_is_callsign(const char *p, size_t n)
{
    char z[16];
    size_t i;
    if (n < 2u || n >= sizeof z)
        return 0;
    for (i = 0; i < n; i++)
        z[i] = small(p[i]);
    z[n] = '\0';
    return figures(z) == n || is_name(z, 2);
}

/* "direct LUMIX, then direct BANOR": one way, "direct LUMIX BANOR". */
static void one_way(text *t)
{
    int i, j, k;
    for (i = 0; i < t->n; i++) {
        if (!in("direct", &t->v[i]))
            continue;
        for (j = i + 1; j < t->n && in("to", &t->v[j]); j++) {
        }
        if (j == t->n || !is_name(t->v[j].w, 2))
            continue;
        while (j < t->n && is_name(t->v[j].w, 2))
            j++;
        for (k = j; k < t->n && in("when able cleared clear proceed fly go continue navigate", &t->v[k]); k++) {
        }
        if (k == t->n || !in("direct", &t->v[k]))
            continue;
        for (k++; k < t->n && in("to", &t->v[k]); k++) {
        }
        if (k == t->n || !is_name(t->v[k].w, 2))
            continue;
        take_out(t, j, k - j);
        i--; /* and on from there */
    }
}

static int is_runway(const char *z) /* "28", "9", "28l" */
{
    size_t n = figures(z);
    int v = n == 0 || n > 2 ? 0 : n == 1 ? z[0] - '0' : (z[0] - '0') * 10 + (z[1] - '0');
    return v >= 1 && v <= 36 && (z[n] == '\0' || (strchr("lrc", z[n]) != NULL && z[n + 1u] == '\0'));
}

/* "28l", "runway 28 left": how many words. short_: without a side, which can belong to what follows. */
static int runway_words(const text *t, int i, int no_side)
{
    int n = i < t->n && strcmp(t->v[i].w, "runway") == 0;
    if (i + n >= t->n || !is_runway(t->v[i + n].w))
        return 0;
    if (!no_side && figures(t->v[i + n].w) == strlen(t->v[i + n].w) && i + n + 1 < t->n && !t->v[i + n].comma &&
        in("left right center l r c", &t->v[i + n + 1]))
        n++;
    return n + 1;
}

static int is_altitude(const text *t, int i, int kind) /* how many words */
{
    const char *z = t->v[i].w;
    int v, feet = i + 1 < t->n && strcmp(t->v[i + 1].w, "feet") == 0;
    size_t n;
    if (z[0] == 'f' && z[1] == 'l')
        return kind != 'n' && number_of(z + 2) >= 1 && number_of(z + 2) <= 600;
    n = figures(z);
    if (n > 0 && strcmp(z + n, "ft") == 0)
        return kind != 'n';
    v = number_of(z);
    if (v < 0 || v > 60000 || (i + 1 < t->n && in("knots degrees mile miles nm", &t->v[i + 1])))
        return 0;
    if (kind == 'n')
        return !feet && v >= 40 && v < 1000;
    if (kind == 'b' && v < 1000 && !feet)
        return 0;
    return v >= 1 ? 1 + feet : 0;
}

static int is_speed(const text *t, int i, int kind)
{
    const char *z = t->v[i].w;
    size_t n = figures(z);
    int unit = i + 1 < t->n && strcmp(t->v[i + 1].w, "knots") == 0, v = 0;
    if (n == 0 || n > 3 || !(z[n] == '\0' || strcmp(z + n, "kt") == 0 || strcmp(z + n, "kts") == 0))
        return 0;
    while (digit(*z))
        v = v * 10 + (*z++ - '0');
    if (kind == 'j' || kind == 'y')
        return v >= 1 && v <= (kind == 'j' ? 60 : 39) ? 1 + unit : 0;
    if (kind == 'J')
        return unit && v >= 40 && v <= 60 ? 2 : 0;
    if (v < 40 || (kind == 'u' && !unit && *z == '\0'))
        return 0;
    return 1 + unit;
}

static int direction(const word *w)
{
    static const char *const D[8] = {"north n", "northeast ne", "east e", "southeast se", "south s", "southwest sw", "west w", "northwest nw"};
    int i;
    for (i = 0; i < 8; i++)
        if (in(D[i], w))
            return i == 0 ? 360 : i * 45;
    return 0;
}

static const char types[] = "ils localizer rnav rnp gps gls vor dme vor/dme ndb lda sdf igs tacan backcourse bc";

/* "ILS", "ILS Z runway 28 left", "R28-Z" */
static int approach_words(const text *t, int i)
{
    int n = 0, type = 0, rw = 0, k;
    for (; i + n < t->n;) {
        const word *w = &t->v[i + n];
        size_t f = strcspn(w->w, "0123456789");
        if (in(types, w))
            type = 1;
        else if (!rw && (k = runway_words(t, i + n, 0)) > 0) {
            n += k;
            rw = 1;
            continue;
        } else if (!type && !rw && f > 0 && digit(w->w[f]) && f <= 4 && (f == 1 || among("ils loc rnav rnp gps gls vor ndb lda sdf igs", w->w, f)))
            type = rw = 1;
        else if (!(type && w->w[1] == '\0' && letter(w->w[0]))) /* the letter of "RNAV Z" */
            break;
        n++;
    }
    return type ? n : 0;
}

/* So many words from i are behind news, and no instruction: at least one of them would be a word or a number that instructions have. */
static int is_news(const text *t, int i, int n)
{
    static const char acts[] = "turn fly heading climb climbing descend descending descent maintain cleared clear direct proceed reduce increase slow "
                               "decrease speed mach expect hold cross taxi squawk ident intercept join land lineup takeoff goaround return resume "
                               "cancel delete expedite exit vacate push pushback circle sidestep extend orbit knots degrees feet until rejoin depart";
    int k, called = 0;
    for (k = i; k < i + n; k++) {
        const word *w = &t->v[k];
        size_t f = figures(w->w);
        int mhz = f == 3 && w->w[0] == '1' && (w->w[f] == '.' || w->w[f] == '\0');
        if (k > i && w[-1].comma && !(mhz && !called)) /* "contact tower, 118.6" */
            return 0;
        if (in(acts, w) || (f > 0 && !(mhz && !called)) || (in("left right", w) && k + 1 < t->n && (figures(w[1].w) > 0 || in("heading turn", &w[1]))))
            return 0;
        called |= mhz;
    }
    return 1;
}

/* "270 at 10 knots gusting 20", "calm" */
static int is_wind(const text *t, int i, int n)
{
    int k;
    for (k = i; k < i + n; k++) {
        const word *w = &t->v[k];
        size_t f = figures(w->w);
        int is = in("at knots degrees gust gusts gusting calm variable light between from to", w) ||
                 (f > 0 && (w->w[f] == '\0' || strchr("/@gkv", w->w[f]) != NULL));
        if (!is || (k > i && w[-1].comma && (f > 0 || in("knots degrees", w))))
            return 0;
    }
    return 1;
}

/* ---- what is only in a clearance ---- */

static const char alphabet[] = "alfa alpha bravo charlie delta echo foxtrot golf hotel india juliett juliet kilo lima mike november oscar papa quebec romeo sierra tango "
                               "uniform victor whiskey xray x-ray yankee zulu";

static int only_letters(const char *z)
{
    size_t i;
    for (i = 0; letter(z[i]) || (i > 0 && strchr("'.-", z[i]) != NULL && z[i] != '\0'); i++) {
    }
    return i > 0 && z[i] == '\0';
}

/* So many words in letters one behind the other, up to a comma. names: and none that an instruction has */
static int letter_words(const text *t, int i, int names)
{
    int n = 0;
    while (i + n < t->n && n < 4 && !(n > 0 && t->v[i + n - 1].comma) && only_letters(t->v[i + n].w) && !(names && in(reserved, &t->v[i + n])))
        n++;
    return n;
}

/* "LUMIX three", "LUMI1A", "WICKEN 3 delta" */
static int sid_words(const text *t, int i)
{
    const char *z = t->v[i].w;
    size_t n = strcspn(z, "0123456789");
    int k = 1;
    if (n < 3u || !is_name(z, 3) || strspn(z, "abcdefghijklmnopqrstuvwxyz") != n)
        return 0;
    if (z[n] == '\0') { /* its number is the next word */
        if (i + 1 >= t->n || t->v[i].comma || !digit(t->v[i + 1].w[0]))
            return 0;
        z = t->v[i + 1].w;
        n = 0;
        k = 2;
    }
    if (z[n + 1u] != '\0')
        return letter(z[n + 1u]) && z[n + 2u] == '\0' ? k : 0;
    return k + (i + k < t->n && !t->v[i + k - 1].comma && (in(alphabet, &t->v[i + k]) || (letter(t->v[i + k].w[0]) && t->v[i + k].w[1] == '\0')));
}

/* How many words from i can be a value of this kind. more: 0 the most, 1, 2.. fewer; 0: no (more) way */
static int value_words(const text *t, int i, char kind, int more)
{
    const word *w = &t->v[i];
    int n = 0, v;
    if (i >= t->n)
        return 0;
    v = number_of(w->w);
    switch (kind) {
    case 'h': n = v >= 0 && v <= 360 && strlen(w->w) <= 3u; break;
    case 'q': n = v >= 0 && v <= 360 && strlen(w->w) == 3u; break;
    case 'w': n = v >= 1 && strlen(w->w) <= 2u; break;
    case 'd': n = v >= 1 && v <= 360 && strlen(w->w) <= 3u; break;
    case 'a': case 'b': case 'n': n = is_altitude(t, i, kind); break;
    case 'k': case 'u': case 'j': case 'y': case 'J': n = is_speed(t, i, kind); break;
    case 'M': n = figures(w->w[0] == '0' && w->w[1] == '.' ? w->w + 2 : w->w[0] == '.' ? w->w + 1 : w->w) == 2u; break;
    case 'r':
        n = runway_words(t, i, 0);
        if (more == 1)
            return n > runway_words(t, i, 1) ? runway_words(t, i, 1) : 0;
        break;
    case 'v': /* "123": the end of it */
        if (v >= 0 && strlen(w->w) >= 2u) {
            n = 1;
            break;
        } /* fall through */
    case 'f': case 'P': n = is_name(w->w, 2); break;
    case 'F':
        while (i + n < t->n && n < 8 && (is_name(t->v[i + n].w, 2) || (t->v[i + n].w[0] == '@' && t->v[i + n].w[1] != '\0')))
            n++;
        return n > more ? n - more : 0;
    case 'p': n = approach_words(t, i); break;
    case 's': n = in("left right l r", w); break;
    case 'U': n = in(UPDOWN, w); break;
    case 'c': case 'o': n = direction(w) != 0; break;
    case 't':
        n = runway_words(t, i, 0);
        n = n > 0 ? n : is_name(w->w, 1) || (strlen(w->w) == 1u && letter(w->w[0])) || v >= 0;
        break;
    case 'T':
        while (i + n < t->n) {
            const char *z = t->v[i + n].w;
            int k = runway_words(t, i + n, 0);
            if (k == 0 && !(strlen(z) <= 4u && is_name(z, 1)) && !(strlen(z) == 1u && letter(z[0])) && !in("taxiway", &t->v[i + n]) && z[0] != '@')
                break;
            n += k > 0 ? k : 1;
        }
        return n > more ? n - more : 0;
    case 'm': n = figures(w->w) > 0 && figures(w->w) <= 3u && (w->w[figures(w->w)] == '\0' || w->w[figures(w->w)] == '.'); break;
    case 'l': n = in("upwind crosswind downwind base final", w); break;
    case 'x': n = strlen(w->w) == 4u && strspn(w->w, "01234567") == 4u; break;
    case 'i': return i + more < t->n && is_news(t, i, more + 1) ? more + 1 : 0;
    case 'W': return i + more < t->n && is_wind(t, i, more + 1) ? more + 1 : 0;
    case 'D':
        n = letter_words(t, i, 1);
        return n > more ? n - more : 0;
    case 'E': /* one word alone could be a fix */
        n = letter_words(t, i, 1);
        n = n > 1 || strlen(w->w) > 5u ? n : 0;
        break;
    case 'Q': n = sid_words(t, i); break;
    case 'H': n = figures(w->w) == 3u && w->w[0] == '1' && w->w[3] == '.'; break;
    case 'N':
        n = letter_words(t, i, 0);
        return n > more ? n - more : 0;
    case 'A': n = figures(w->w) >= 2 && (v >= 0 || strchr(".z", w->w[figures(w->w)]) != NULL); break;
    default: break;
    }
    return more == 0 ? n : 0;
}

/* ---- the chain ------------------------------------------------------------------------------------- */

static int chain(text *t, int i);

typedef struct {
    text *t;
    int from, row;
    piece best;               /* end 0: none */
    piece now;
    int only;                 /* it has to end with the last word */
} search;

static int last_word(const search *s, int i) { return i == s->t->n; }

static void ends(search *s, int i)
{
    const phrase *p = &phrases[s->row];
    const phrase *was = s->best.end > 0 ? &phrases[s->best.row] : NULL;
    int longer = i > s->best.end;
    if (i == s->from || (s->only ? !last_word(s, i) : !chain(s->t, i)))
        return;
    if (strstr(p->said, "<i>") != NULL || strstr(p->said, "<W>") != NULL) /* any words: as few as there can be */
        longer = was != NULL && s->best.row == s->row ? i < s->best.end : was == NULL;
    if (was != NULL && was->first != p->first)
        longer = p->first;
    if (was == NULL || longer) {
        s->now.end = (unsigned char)i;
        s->now.row = s->row;
        s->best = s->now;
    }
}

static const char *behind_group(const char *p)
{
    while (*p != '\0' && *p != ')')
        p++;
    return p + (*p == ')') + (*p == ')' && p[1] == ' ');
}

static const char *behind_one(const char *p)
{
    while (*p != '\0' && *p != ' ' && *p != ')')
        p++;
    if (*p == ')')
        p++;
    return p + (*p == ' ');
}

/* Is w one of the words at p, "climb|descend"? Asked hundreds of times for every line. */
static int one_of_these(const char *p, const char *w)
{
    for (;;) {
        const char *z = w;
        while (*z != '\0' && *p == *z && *p != '|' && *p != ')')
            p++, z++;
        while (*p != '|' && *p != ' ' && *p != ')' && *p != '\0')
            p++, z = NULL;
        if (z != NULL && *z == '\0')
            return 1;
        if (*p++ != '|')
            return 0;
    }
}

/* Everything that p can be from word i on. */
static void match(search *s, const char *p, int i)
{
    const word *w = &s->t->v[i];
    if (*p == '\0') {
        ends(s, i);
        return;
    }
    if (*p == '&' || *p == '^') {
        if (i < s->t->n && w->then && (*p == '&' || i == 0))
            match(s, p + 2, i);
        return;
    }
    if (*p == '(') {
        match(s, p + 1, i);
        match(s, behind_group(p), i);
        return;
    }
    if (*p == '<') {
        char kind = p[1], name = p[2] == '>' ? p[1] : p[2];
        int n, more;
        unsigned char had = s->now.nv;
        if (kind == 'e') { /* "on the localizer", "on a segment of the approach" */
            for (n = 0; i + n < s->t->n && in("on a localizer final approach course segment published portion of any part inbound intermediate glideslope glidepath", &s->t->v[i + n]); n++) {
            }
            for (; n >= 0; n--)
                match(s, behind_one(p), i + n);
            return;
        }
        if (kind == 'z') {
            search in_it;
            if (s->only || i >= s->t->n)
                return;
            memset(&in_it, 0, sizeof in_it);
            in_it.t = s->t;
            in_it.from = i;
            in_it.only = 1;
            for (in_it.row = 0; in_it.row < PHRASES; in_it.row++)
                if (phrases[in_it.row].ask == 0 && phrases[in_it.row].kind != 'N' && phrases[in_it.row].kind != 'C' && strstr(phrases[in_it.row].said, "<z>") == NULL) {
                    in_it.now.nv = 0;
                    match(&in_it, phrases[in_it.row].said, i);
                }
            if (in_it.best.end == 0 || had == VALUES)
                return;
            s->now.v[had].name = 'z';
            s->now.v[had].kind = 'z';
            s->now.v[had].at = (unsigned char)i;
            s->now.v[had].n = (unsigned char)(s->t->n - i);
            s->now.nv++;
            match(s, behind_one(p), s->t->n);
            s->now.nv = had;
            return;
        }
        if (had == VALUES)
            return;
        for (more = 0; (n = value_words(s->t, i, kind, more)) > 0; more++) {
            s->now.v[had].name = name;
            s->now.v[had].kind = kind;
            s->now.v[had].at = (unsigned char)i;
            s->now.v[had].n = (unsigned char)n;
            s->now.nv = (unsigned char)(had + 1u);
            match(s, behind_one(p), i + n);
        }
        s->now.nv = had;
        return;
    }
    if (i < s->t->n && one_of_these(p, w->w))
        match(s, behind_one(p), i + 1);
}

/* Is all from word i on said in these phrases? The best one to begin with is in best[i]. */
static int chain(text *t, int i)
{
    search s;
    if (i == t->n)
        return 1;
    if (t->state[i] == 0) {
        t->state[i] = 2; /* while it is looked at: nothing begins with nothing */
        memset(&s, 0, sizeof s);
        s.t = t;
        s.from = i;
        for (s.row = 0; s.row < PHRASES; s.row++) {
            if ((phrases[s.row].kind == 'C') != t->cleared)
                continue;
            s.now.nv = 0;
            match(&s, phrases[s.row].said, i);
        }
        if (s.best.end > 0) {
            t->state[i] = 1;
            t->best[i] = s.best;
        } else if (i > t->far)
            t->far = i;
    }
    return t->state[i] == 1;
}

/* ---- as a command ---------------------------------------------------------------------------------- */

typedef struct {
    char *p;
    size_t n, cap;
} line;

static void put(line *o, const char *z, size_t n)
{
    size_t i;
    for (i = 0; i < n && o->n + 1u < o->cap; i++)
        o->p[o->n++] = z[i];
    if (o->cap > 0)
        o->p[o->n] = '\0';
}

static void put_piece(text *t, const piece *q, line *o);

static void put_value(text *t, const value *v, line *o)
{
    int i;
    char z[2] = "";
    word num;
    if (v->kind == 'z') {
        search s;
        memset(&s, 0, sizeof s);
        s.t = t;
        s.from = v->at;
        s.only = 1;
        for (s.row = 0; s.row < PHRASES; s.row++)
            if (phrases[s.row].ask == 0 && phrases[s.row].kind != 'N' && phrases[s.row].kind != 'C' && strstr(phrases[s.row].said, "<z>") == NULL) {
                s.now.nv = 0;
                match(&s, phrases[s.row].said, v->at);
            }
        if (s.best.end > 0)
            put_piece(t, &s.best, o);
        return;
    }
    if (v->kind == 'c' || v->kind == 'o') {
        int d = direction(&t->v[v->at]);
        memset(&num, 0, sizeof num);
        put_figures(&num, v->kind == 'c' ? d : (d + 179) % 360 + 1);
        put(o, num.w, strlen(num.w));
        return;
    }
    for (i = 0; i < v->n; i++) {
        const word *w = &t->v[v->at + i];
        if (in("runway taxiway feet knots", w) && v->n > 1 && !(i > 0 && w->w[1] == 'e' && figures(w[-1].w) == 3u)) /* "350 feet" is no level */
            continue;
        if (v->kind == 'Q' && i > 0 && letter(w->w[0])) { /* "alfa" */
            put(o, w->as, 1);
            continue;
        }
        if (v->kind == 'U') {
            put(o, w->w[0] == 'c' ? "climb" : "descend", w->w[0] == 'c' ? 5 : 7);
            continue;
        }
        if (v->kind == 's' || (i > 0 && in("left right center", w) && is_runway(t->v[v->at + i - 1].w))) {
            z[0] = w->w[0];
            put(o, z, 1);
            continue;
        }
        if (v->kind == 'M' && w->w[0] != '.')
            put(o, w->w[0] == '0' ? w->w + 1 : w->w, strlen(w->w) - (w->w[0] == '0'));
        else if (strchr("kujyJ", v->kind) != NULL)
            put(o, w->w, figures(w->w));
        else {
            if (o->n > 0 && i > 0 && o->p[o->n - 1u] != ' ' && v->kind != 'Q')
                put(o, w->tight ? "-" : " ", 1);
            put(o, w->as, strlen(w->as));
        }
    }
}

static const value *value_of(const piece *q, char name)
{
    const value *v = NULL;
    int i;
    for (i = 0; i < q->nv; i++)
        if (q->v[i].name == name)
            v = &q->v[i];
    return v;
}

static void put_piece(text *t, const piece *q, line *o)
{
    const char *p = phrases[q->row].command;
    int skip = 0;
    for (; *p != '\0'; p++) {
        if (*p == '{') {
            const char *d = strchr(p, '$');
            skip = d != NULL && value_of(q, d[1]) == NULL;
        } else if (*p == '}')
            skip = 0;
        else if (skip)
            continue;
        else if (*p == '$') {
            const value *v = value_of(q, *++p);
            if (v != NULL)
                put_value(t, v, o);
        } else
            put(o, p, 1);
    }
}

static const word *last_fix(const text *t, const piece *q) /* where a "direct" ends; NULL: it is none */
{
    const value *v = strncmp(phrases[q->row].command, "dct ", 4) == 0 ? value_of(q, 'F') : NULL;
    return v != NULL ? &t->v[v->at + v->n - 1] : NULL;
}

/* Two instructions of the same kind. ASK_: that cannot be meant, and why; 0: the second one is for the place that the first one leads
 * to ("direct LUMIX, hold at LUMIX"). */
static int together_or_not(text *t, const piece *a, const piece *b, line *o)
{
    const word *fix = last_fix(t, a);
    const value *f = value_of(b, 'f');
    if (fix != NULL && f != NULL && strcmp(t->v[f->at].w, fix->w) == 0)
        return 0;
    if (fix != NULL && t->v[a->end].then) { /* "direct LUMIX, then turn left heading 090" */
        put_piece(t, a, o);
        put(o, "; at ", 5);
        put(o, fix->as, strlen(fix->as));
        put(o, " ", 1);
        put_piece(t, b, o);
        return ASK_LATER;
    }
    return ASK_TWO;
}

/* "cleared to ... airport, ... departure, ..., squawk 4321": all of it as one `clr`. 1, or 0: it is none, but up to word *far it sounds
 * like one (0: no). */
static int whole_clearance(text *t, line *o, int *far)
{
    int i, last;
    if (!in(CLEARED, &t->v[0]))
        return 0;
    t->cleared = 1;
    t->far = 0;
    memset(t->state, 0, sizeof t->state);
    if (!chain(t, 0)) {
        *far = t->n > 1 && in("to", &t->v[1]) ? t->far : 0;
        t->cleared = 0;
        t->far = 0;
        memset(t->state, 0, sizeof t->state);
        return 0;
    }
    put(o, "clr", 3);
    for (last = 0; last < 2; last++) /* a route without an end behind all others */
        for (i = 0; i < t->n; i = t->best[i].end) {
            const char *c = phrases[t->best[i].row].command;
            int open = strncmp(c, "rte ", 4) == 0 && strstr(c, "filed") == NULL;
            if (c[0] == '\0' || open != last)
                continue;
            put(o, " ", 1);
            put_piece(t, &t->best[i], o);
        }
    return 1;
}

int phrase_first(const char *p, const char *end, char *out, size_t cap, const char **next, int *ask)
{
    text t;
    line o;
    int i, j, k, far = 0, found = SAID_NEWS;
    size_t n;
    memset(&t, 0, sizeof t);
    o.p = out;
    o.n = 0;
    o.cap = cap;
    *next = NULL;
    *ask = 0;
    if (cap > 0)
        out[0] = '\0';
    if (cut(&t, p, end) != 0)
        return SAID_NOT;
    even_out(&t);
    one_way(&t);
    if (t.n == 0)
        return SAID_NOT;
    for (i = 0; i < t.n && !in("squawk", &t.v[i]); i++) {
    }
    if ((i < t.n || !chain(&t, 0)) && whole_clearance(&t, &o, &far))
        return SAID_ONE;
    while (t.n > 1 && in("now", &t.v[t.n - 1]) && !chain(&t, 0)) { /* "turn left heading 250 now" */
        t.n--;
        memset(t.state, 0, sizeof t.state);
    }
    if (!chain(&t, 0)) { /* how far does it make sense? */
        int whole = t.n;
        for (t.n = whole - 1; t.n > 0; t.n--) {
            memset(t.state, 0, sizeof t.state);
            if (chain(&t, 0))
                break;
        }
        if (t.n <= 0 && far > 0) {
            *next = t.v[far].from;
            put(&o, "clr", 3);
            return SAID_PART;
        }
        if (t.n <= 0)
            return SAID_NOT;
        *next = t.v[t.n].from;
        for (i = 0; i < t.n && phrases[t.best[i].row].kind == 'N'; i = t.best[i].end) {
        }
        if (i < t.n)
            put_piece(&t, &t.best[i], &o);
        return SAID_PART;
    }
    for (i = 0; i < t.n; i = t.best[i].end) {
        const phrase *a = &phrases[t.best[i].row];
        if (a->ask != 0) {
            put_piece(&t, &t.best[i], &o);
            *ask = a->ask;
            return SAID_ASK;
        }
        for (j = t.best[i].end; j < t.n; j = t.best[j].end)
            if (a->kind != 0 && a->kind != 'N' && phrases[t.best[j].row].kind == a->kind && (*ask = together_or_not(&t, &t.best[i], &t.best[j], &o)) != 0) {
                if (*ask == ASK_LATER)
                    return SAID_ASK;
                for (k = i; k < t.best[j].end; k++) {
                    if (k > i)
                        put(&o, " ", 1);
                    put(&o, t.v[k].as, strlen(t.v[k].as));
                }
                return SAID_ASK;
            }
    }
    for (i = 0; i < t.n && phrases[t.best[i].row].kind == 'N'; i = t.best[i].end) {
    }
    if (i < t.n) {
        put_piece(&t, &t.best[i], &o);
        found = SAID_ONE;
        for (n = t.best[i].end; n < (size_t)t.n && phrases[t.best[n].row].kind == 'N'; n = t.best[n].end) {
        }
        if (n < (size_t)t.n)
            *next = t.v[n].from;
    }
    return found;
}
