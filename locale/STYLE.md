# How openfsd's English is written

openfsd's readers fly and control as a hobby, run a server in their free time, and often read English as a second
language. They read a text once, while they do something else. These rules make each text say what they need, in
words they know. They hold for every text in `en.toml`; [README.md](README.md) says how the file works.

Leave a text alone if it already follows the rules. A new text has to be true of what the code does: read the code
before you make a text more exact.

## The nine questions

Ask them of every text, in this order.

1. Is it true?
2. Is every word everyday English, or in the word list below?
3. Does it say what is the case, and then what to do?
4. Does nothing stand between a subject and its verb?
5. Are the small words there: "the", "a", "is", "to", "that"?
6. Is there at most one negative?
7. Could "it", "this" or "they" mean two things?
8. Is it 20 words or shorter, without three nouns in a row?
9. Can a translator turn it into one whole message?

## A sentence

- Write whole sentences. Labels and buttons are the exception. Not "No such user." but "There is no account with the
  CID 1000042."
- One sentence states one fact or asks for one action. Split a long one once, not three times.
- Use the word the reader uses, not the programmer's. Not "Secret rotated" but "Everyone was signed out."
- Begin with what the reader knows and end with what is new.
- Put the condition first: "If the map is empty, choose Refresh."
- Say what to do, not what not to do. A plain "not" is right for what failed: "The password was not changed."
- Keep "because", "so", "but" and "if". They show how two facts belong together.
- Name who did it when that matters: "A supervisor disconnected you." Otherwise the passive is fine: "The flight plan
  was filed."
- Write "that" after check, make sure, know and find: "Check that the port is open."
- Use a verb, not a noun with a weak verb: "restart the server", not "perform a restart".
- No idioms, jokes or pictures in words. No "e.g.", "i.e.", "etc.", "simply", "just", "easy".
- No contractions: "could not", "cannot", "is not".
- "You" and "your" for what belongs to the reader, never for a mistake. Never "we" or "I".
- No "please", "sorry", "oops", exclamation marks or capitals for emphasis.
- "Can" means able, "may" means allowed, "might" means possible.
- "Could not" means that it was tried and may work later. "Cannot" means that it will not work as things are. Never
  "unable to" or "failed to".
- Numbers are digits, with the unit after a space: "5 NM", "0 to 360". Limits say what is allowed: "at least 8", "at
  most 24".
- Dates and times: `2026-12-24 18:00 UTC`.
- What a person typed, and names from files, stand in double quotes: `There is no stand "GA9" at EIDW.`
- A capital on the first word only; names, callsigns and codes keep theirs. A full sentence ends with a full stop. A
  label, a button, a heading and a log line do not.
- British spelling, as ICAO's: centre, metre, licence.

## Kinds of text

**Button, menu item.** A verb, or a verb and its noun, in one to three words: "Save airport". Without "a", "the",
"now". "…" only if more input is needed before anything happens: "Delete account…". A button with two states says what
the click will do. "Cancel" puts everything back, "Stop" keeps what is done, "Close" only closes. The message that
follows uses the button's word: "Send", then "Message sent".

**Label.** A noun of one to three words, with its unit in brackets: "Altitude (ft)". No "Enter", no colon beside or
above a field; a colon between a label and its value on one line: "Aircraft: 12". A setting that is on or off says what
is true when it is on, never with "not" or "disable": "Reconnect automatically".

**Hint, tooltip.** The format, the limits and the special values, before the person types: "0 to 60,000. Leave empty for
no limit." None if it only repeats the label. On an icon: the command and its key: "Add stands (P)".

**Heading.** The thing or the task in at most five everyday words: "Change password". Never "Error" or "Warning".

**Empty list.** What is not there, then how to add one or why: "No training sessions. Open an airport to start one."

**Progress and state.** What is done to what, with "-ing" and "…": "Copying the database…". Four words for a connection
everywhere: "Connecting…", "Connected", "Reconnecting…", "Not connected". Say what is kept: "Connection lost.
Reconnecting… Your flight plan is kept." Say when the next try is.

**Success.** "[Thing] [verb]ed", with the button's verb, without "successfully": "Flight plan saved". If something is
left to do, say it, with the command.

**Refusal of a command.** What the aircraft is doing now, then what makes the command possible: "It is on downwind, not on
final. Send it there first: ef 28R". About 12 words. Make clear which it is: not yet, too late, never, or done already. For
a wrong value the range and an example: "A heading is 0 to 360, for example: fh 120". For a name that is not there, the
name and where it was looked for. If another value is used instead, say which.

**Error.** What did not happen and why, with names and values; then what to do. One sentence for each. Never "invalid",
"bad", "illegal", "unknown", "fatal", "failed", "went wrong". State the rule or the fact. The value is at fault, not the
person. If the cause is not known, say what the program saw: "The server did not answer within 30 seconds." An empty
field: "Enter a callsign." A broken rule: "The password must have at least 8 characters." A limit comes with its number and
how long to wait. If only an administrator can help, say so. A wrong CID and a wrong password have the same text: "The
CID or the password is wrong."

**Mistake in a file.** The place, what was found, what is allowed, what was done: "Line 12: heading 400 is not possible. A
heading is 0 to 360. The line was left out." Speak of the file, not of the program: not "parse error" but "The runway has
no length."

**Warning, question.** The title asks with the verb and the thing: "Delete account 1000042?" Then who is affected and for
how long, what is lost, what is kept, the way back. One button repeats the verb, the other is "Cancel". No "Are you
sure?", no "anyway", no "Warning:".

**Setting.** Begin with the effect on people or data. Then when to change it. Explain special values: "0: no limit". Say
when a lower value deletes something. The program prints the default, the unit, the range and "needs a restart": the
text does not repeat what is printed beside it.

**Installer.** One decision on a screen. The title names it in at most 50 characters. Below it at most three sentences:
what it is for, what a wrong answer causes, whether it can be changed later. A choice is named by its result, with one
line on what follows from it. Not "If you answer yes" but "Choose this if …".

**`--help`.** What an option does, as a sentence with a capital and a full stop; then "Default: X.", the range, the
environment variable, always in that order. Lines of at most 80 characters where the layout allows it. Values in
capitals: `--db PATH`. Examples can be copied as they are.

**Log line.** English only. `part: what happened to which thing: why; what follows`. Lower case after the part, no full
stop, 6 to 25 words, understandable without the lines around it. Name the thing, its kind and its value. Say if the server
helps itself: "trying again in 30 s". The programmer's words only at debug level.

## Words

One thing has one word everywhere. Aviation words are ICAO's.

| Use | For | Not |
|---|---|---|
| airport | the place | aerodrome, field |
| apron | the area with the stands | ramp |
| stand | where one aircraft parks; first use on a screen: "stand (gate or parking position)" | parking space, gate |
| holding point | the marked place before a runway | hold point |
| hold short of runway 28R | the instruction to stop before it | |
| hold position | stop here, on the ground | hold (alone) |
| line up and wait | enter the runway and stop | position and hold |
| take-off; take off | the noun; the verb | takeoff |
| traffic circuit, then circuit | the path around an airport; first use on a screen: "traffic circuit (pattern)" | pattern (but the names of commands stay) |
| upwind, crosswind, downwind, base, final | its parts: "on final" | |
| runway 28R, taxiway B | | rwy, twy (in tables: RWY, TWY) |
| callsign | | call sign, label |
| squawk code | the four digits | transponder code |
| flight plan; to file | you file, change or delete one | plan (alone), submit |
| sector | part of the airspace a controller has | position, area |
| controller, pilot, observer | the person | ATC (for a person) |
| instructor | who gives the commands in the sweatbox | operator |
| weather report; METAR | the first use, and controllers' windows | wx, profile |
| helicopter | | helo |
| network | what people join | server (for the whole) |
| server | one machine that runs openfsd | node, member, box |
| core server, edge server | only where there are several; first use: "core server (keeps the accounts)", "edge server (people connect to it)" | core, edge (alone), quorum |
| pilot client, controller client | the program a person flies or controls with | app |
| openfsd client | the desktop client | launcher |
| adapter | the part that lets a client use openfsd networks | plugin, injector |
| account; CID | what a person signs in with, and its number; first use: "CID (your account number)" | user record, user ID |
| people online | those connected now | sessions, users |
| supervisor, administrator | the two ratings that manage others | SUP, admin |
| sign in, sign out; a sign-in | prove who you are; "log in" stays for SSH, "login" in log lines and setting names | log on |
| connect, disconnect | join and leave the network with a callsign | go online |
| join link | the link that adds a network | invite |
| direct connection (peer to peer) | between two pilots' computers | P2P (alone), peering |
| plaintext FSD | port 6809; first use: "plaintext FSD (unencrypted, officially unsupported)"; "officially unsupported" always goes with it | classic, legacy |
| API token | a password for a program | secret, bearer |
| sweatbox | first use: "sweatbox (training simulator)" | simulator (alone) |
| training session | aircraft at one or more airports, and their instructors; "session" once it is clear | room, desk |
| message; broadcast | to one person or a frequency; to everybody | text, wallop |
| backup; back up; restore | | snapshot, dump |
| update | a newer version, and installing it | upgrade |
| setting; option | a setting is stored; an option is typed after a command | parameter, flag |
| add; remove | into a list; out of it, the thing still exists | insert, take out |
| create; delete | make what did not exist; gone for good | generate; erase, purge |
| clear | empty a field or a filter | reset |
| save | keep what was typed | apply, submit |
| change; edit | a value; an airport or a scenario | modify, amend |
| turn on, turn off | a function | enable, disable |
| choose; select | from a list or menu; an aircraft on the map | pick |
| refuse | not do what was asked | reject, deny |
| suspend; lift the suspension | an account | ban, block |
| try again | | retry |

## Texts that keep their words

Programs read these. Change one only together with what reads it, and leave its comment in place: log lines that openfsdctl
looks for ("openfsdctl reads this line"), API errors that other programs compare, everything sent on plaintext FSD,
command names, setting names.
