# The sweatbox

A sweatbox trains air traffic controllers. The server flies aircraft that nobody sits in, an instructor tells them what
to do, and a student works them like real traffic, on the controller client they always use. openfsd has one built in:
there is nothing to install, and no computer of the instructor's has to send the aircraft.

**New here? [The manual](sweatbox-manual.md)** takes you through a first lesson step by step, with pictures. This page is for
looking things up.

- [Switching it on](#switching-it-on)
- [Ways in](#ways-in)
- [A first session](#a-first-session)
- [Commands](#commands)
- [Sessions](#sessions)
- [Wind](#wind)
- [The active runway](#the-active-runway)
- [Files](#files)
- [What students see](#what-students-see)
- [Limits and settings](#limits-and-settings)
- [For administrators](#for-administrators)

## Switching it on

It is off on a new server. An administrator switches it on with the command `sweatbox on`, in any of the
[ways in](#ways-in). It stays on over restarts until someone writes `sweatbox off`.

Who may steer the aircraft is a matter of the account's rating: 8 (I1) and higher at first. `sweatbox rating 5` lets
accounts rated 5 (C1) and higher do it. Ratings are given on the website, as always.

Whoever runs the server can also decide it there: `--sweatbox on` or `--sweatbox off` ([settings](#limits-and-settings))
wins over the command.

It needs a server that does everything itself (an *all-in-one* server). An edge or a core of a
[network of several servers](deployment.md) has none.

## Ways in

The commands are the same everywhere. Use what you like, also several at once.

**The openfsd client.** Its sweatbox window has a map of the airport on which the aircraft move as they fly and taxi, a list of
the aircraft, buttons for what an aircraft can do now, and a line to type commands in. It also has [editors for airports and scenarios](sweatbox-editors.md). Each button shows the
command it stands for, so you learn them on the way. [The client's page](client.md#the-sweatbox-window) describes it.

**A terminal.** `openfsd-client --sweatbox-cli` takes the commands typed, from a file or from a script, and answers in
text or JSON ([how to use it](client.md#the-sweatbox-in-a-terminal)).

**The window in a controller client.** The openfsd [adapters](adapters.md#training-aircraft-in-a-controller-client) add
a sweatbox window to EuroScope, vatSys and VRC, so that an instructor needs no other program. *openfsd sweatbox* in the
client's menu opens it. It has the sessions, files, aircraft with their buttons, and a line for commands, but no map and no
editors.

**Text, from any controller client.** Everything can be done with text alone, in three ways:

| Write | To | For example |
|---|---|---|
| a private message | `SWEATBOX`, the *desk*, which is online while the sweatbox is on | `airport EIDW` or `EIN123, taxi f b4 28l` |
| a private message | an aircraft: the command is for it | `taxi f b4 28l` |
| on the session's frequency, 136.975 for the first session | the aircraft named at the beginning | `EIN123, taxi f b4 28l` |

Answers come back the same way. Long ones are cut to a few lines there. On the frequency, other instructors tuned to it
read along; nobody else does. The frequency works from every client connected to the server, also from one connected
over plaintext FSD, which is [officially unsupported](v2-server.md#plaintext-fsd-officially-unsupported).

The answer to `open` names the session's frequency, and so does `sessions`. It is the first free one from 136.975 downwards,
in steps of 25 kHz, where nobody controls. `freq 136.500` takes another. vatSys tunes only frequencies of its profile: give the
session one of those, or write to `SWEATBOX`.
Outside 118.000 to 136.975, some clients cannot tune it.

If the desk is not there because the sweatbox is off, an administrator writes to `SWEATBOX` all the same: it comes, answers,
and leaves again after ten minutes. With `--sweatbox off` it does not come.

## A first session

This uses text from a controller client. In a window, type the same lines without the callsign of the desk.

1. As an administrator, once: a private message `sweatbox on` to `SWEATBOX`.
2. Bring an airport. The windows and the terminal send files from your computer, openfsd's own and those of
   TWRTrainer (`.apt`, `.air`). `files` shows what is on the server. Here it is
   [Dublin](examples/sweatbox/README.md), the airport of the manual.
3. `airport EIDW` opens a session with that airport. The answer names its runways and stands.
4. `add i l j @401r` puts a large IFR jet on stand 401R. `add i l j 28l 10` puts one on a 10 mile final for runway 28L. The answer
   comes from the new aircraft, so you know its callsign, say `EIN123`.
5. `p` pauses everything, and `un` lets it go on. After `scenario NAME` a session is always paused.
6. `EIN123, push 230` pushes it back onto the taxiway, with the nose to the southwest. `EIN123, taxi f1 e1 28l`: it taxies
   along F1 and E1 to runway 28L and says when it holds short.
7. `EIN123, pos` lines it up. `EIN123, cto 280` clears it for takeoff, then heading 280. `EIN123, cm 5000` lets it climb
   to 5000 feet.
8. `EIN123, del` takes it away.
9. `save first try` keeps everything as it is now, and `close` ends the session. `resume first try` brings it back, paused.

The student does nothing special: they log in as `EIDW_GND` and find aircraft on the stands.

## Commands

[All commands](sweatbox-commands.md) are on a page of their own. `help` says how to begin, `help GROUP` lists the commands of a
group, and `help COMMAND` explains one with an example.

- A callsign with a comma comes first: `EIN123, taxi b 28l`. Without one, a command is for the aircraft you wrote to, or for
  none (`un`, `list`).
- Several commands go in one line with `;` between them: `EIN123, sq 2345; cm 5000; RYR45P, hold`. A callsign holds until the
  next one. When one is refused, the rest is not done, and the answer says how many that were.
- Every line written as text is answered: with what the aircraft does now (`Departing, heading 180, 680 ft. Climb to 6000 ft`),
  or how long the session has run. A word that is no command leads to the right one: `There is no command "status".
  For one aircraft: info`.
- You can also type what a controller says: `EIN123, turn left heading 200, descend and maintain 4000`. When it can mean two things,
  you are asked. [What it understands](sweatbox-commands.md#in-the-words-of-a-controller).
- Headings are magnetic, altitudes are feet. Speeds are knots of [indicated airspeed](#speeds).
- `say 118.600 TEXT` is the pilot's voice in text. Without a frequency it goes out on the one of `contact tower 118.6`, or where a controller last called this aircraft by its
  callsign in text, else on the frequency of the only controller within 60 nautical miles. If neither tells, you are asked.
- Commands of TWRTrainer mean the same here.

| Group | Some of it |
|---|---|
| `adding` | `add`, `arrivals 28l 6 5` (six, five miles apart), `departures 8` |
| `ground` | `push F 280` (back from the stand), `taxi F B4 28L` (it holds short of every runway on the way), `cross 34`, `hs F` (hold short of F), `hold`, `res`, `pass`, `tspd 15` (this one taxies at 15 kt at most) |
| `takeoff` | `pos`, `cto 280`, `ctomlt` (left closed traffic), `ctoc` |
| `air` | `fh 120`, `cm 14000`, `spd 210`, `dct 28r` |
| `navigation` | `clr sid lumix1a cvia 10000 sq 4321` (the [IFR clearance](sweatbox-commands.md#the-ifr-clearance)), `dct dub`, `on course`, `return 28l` (back to this airport), `rte dub x7 banor`, `star banor2r 28l`, `dvia`, `hfix dub 280 l`, `at dub fh 120`: by [fixes and procedures](sweatbox-commands.md#navigation) |
| `approaches` | `app ils28l`, `expect 28l`, `ptac 250 3000 28l`, `circle 34`, `missed` |
| `pattern` | `eld 28l` (into the left downwind), `tg`, `ga`, `ext`, `msa` (short approach), `rwy 28r` ([over to another runway](sweatbox-commands.md#another-runway-in-the-circuit)), `mls 3`, `cl 28l`, `lahso 34`, `exit e6` (leave the runway at E6) |
| `radio` | `sq 3401`, `id`, `contact tower 118.6`, `say 118.600 ready for departure` |
| `plan` | `fp`, `vp`, `remarks`, `rename` |
| `simulation` | `p`, `un`, `wind 270/15g25`, `active 28l` (the [active runway](#the-active-runway)), `in 30 cto`, `back 60`, `skip 120`, `autodel on`, `taxispeed 15` (nobody taxies faster) |
| `session` | `list`, `info`, `stands free`, `sessions`, `join 2`, `allow EIDW_I_GND`, `who` |
| `files` | `files`, `airport`, `scenario`, `save`, `resume`, `rm` |

With navigation data an aircraft follows its whole flight plan by itself. A heading, a hold or the traffic circuit interrupts
the plan, and it does not forget it: `on course` or `resume own navigation` sends it back, always ahead of where it is. `dct lumix` leads
to LUMIX and from there on along the route, also when LUMIX is not on it. `cleared as filed` gives everything back to the pilot, altitudes and
speeds too. `clr` gives a departure its whole IFR clearance, and it flies that: the SID, the altitude with or without the restrictions, the squawk code
([more about it](sweatbox-commands.md#the-ifr-clearance)). `return` brings an aircraft back to this airport, wherever it is on its way to. [Follow the flight plan, and back onto it](sweatbox-commands.md#follow-the-flight-plan-and-back-onto-it) has the
rest.

### Speed limits

Aircraft in the air keep to the legal speed limits by themselves, everywhere in the world and however they fly: along a route, on a
heading, in a hold or in the circuit. They slow down before a limit begins and speed up again behind it. Limits that are published for
a departure, an arrival or an approach hold too: on a departure up to their fix, after it on the others, until a heading or a direct
takes the aircraft off the procedure. The lowest limit counts.

Which law it is depends on where the aircraft is, not on the airport of the session: the navigation data says in which country the nearest
airport is.

| Where | Limit | May a controller lift it? |
|---|---|---|
| USA (14 CFR 91.117) | 250 kt below 10,000 ft | no |
| | 200 kt beneath class B airspace | no |
| | 200 kt within 4 NM of the airport of a class C or D area, up to 2500 ft above it | yes |
| Canada (CAR 602.32) | 250 kt below 10,000 ft | no |
| | 200 kt within 10 NM of a controlled airport, below 3000 ft above it | yes |
| Europe (SERA.6001), and wherever nothing else is known (ICAO Annex 11) | 250 kt below 10,000 ft, but not in class A and B, and for IFR not in class C | no |
| France | the same, and for IFR in class A and C too | in class A and C |
| Australia | as Europe, and 250 kt in class D, 200 kt there within 4 NM and 2500 ft of the airport | in class D |
| Japan, Hong Kong | 250 kt below 10,000 ft | no |
| China | 250 kt below 10,000 ft; 200 kt within 4 NM of a controlled airport, up to 2500 ft above it | only the 200 kt |
| South Korea | 250 kt below 10,000 ft but in class A; 200 kt within 4 NM of a class C or D airport, up to 2500 ft above it | no |
| Singapore, Bahrain | 250 kt below 10,000 ft but in class A and B; Bahrain: for IFR not in class C and D either | no |
| South Africa | 250 kt below 10,000 ft outside controlled airspace; 200 kt in control zones, 160 kt for piston engines | in control zones |
| Argentina, Oman | 250 kt below 10,000 ft | yes |

- Where no law asks for it, pilots keep 250 knots below 10,000 feet all the same, until you give another speed or say "no speed
  restrictions" (`spd high`).
- A speed that you give lifts what a controller may lift. When it is above another limit, the aircraft flies the highest legal speed,
  and the answer says why.
- An aircraft that cannot fly that slowly flies as slowly as it can.
- FL100 is taken as 10,000 feet, and airspace that is not in the data as class G. The waters beyond 12 miles have the rules of the nearest
  country.
- The airspaces come with [navigation data](sweatbox-files.md#navigation-data) from X-Plane's files. Without them, or with data that you imported before
  December 2026, the limits that depend on airspaces do not hold: import the data again.

### Speeds

Every speed that you give, that is published or that is the law is an indicated airspeed: what the pilot reads. How fast the aircraft
is over the ground is another number, for two reasons:

- **The air is thinner higher up.** 250 knots indicated are 254 over the ground at 1000 ft in calm air, 289 at 10,000 ft, and 270 are 458 at
  FL350. A Mach number depends on the temperature outside.
- **[The wind](#wind)** carries the aircraft along.

The window shows both, and so does `info` when they are ten knots or more apart. Pilots who are asked for their airspeed say the
indicated one.

Aircraft with an autothrottle, as most airliner jets have, keep a speed exactly. With an autopilot alone (regional jets, turboprops, light
aircraft on IFR flights) it drifts slowly by up to 3 knots, and by up to 5 when somebody flies by hand (VFR, helicopters, circuits; on final 3).
Each pilot has habits of their own, and nobody is faster than a limit for that.

`back 60` is worth knowing: it takes the whole session a minute back (15 at most) and pauses, so that a student can try
again.

### Top of descent

For an aircraft that cruises along its flight plan, openfsd works out where it has to begin its descent: its **top of descent**, T/D. It counts back
from the altitudes of the arrival and the approach, or from what is usual so far from the airport, with the descent rate of the type and the wind that
the aircraft feels.

- **On the map** it is a ring with *T/D* on the line of the selected aircraft. In the list of its flight plan it is a row, with the miles and
  minutes to it. `where` tells them too.
- **Two minutes before it**, an aircraft that has not been told to descend waits for you: it turns amber, moves to *Waiting for you*, and its pilot
  says so. It stays there until you give it a descent: `dvia`, or an altitude such as `cm 11000`.
- **It does not go down by itself.** Without an instruction it flies on at its altitude, and the list says that it is past its top of descent.
- **Some never ask**, because they do go down by themselves: aircraft that fly as filed, that were told `dvia` or `pd`, or that fly to an airport
  where nobody works. Their ring shows where they will begin.

There is none on a heading, in a hold, for VFR flights, or when an aircraft levels off low on its way down.

## Sessions

A session is aircraft at one or more airports, and one or more instructors, called operators. Several sessions run at the same time,
each with a frequency of its own for commands. `airport` or `scenario` opens one if you are in none, `open NAME` opens an empty one.

- **Yours are the ones you opened**, and those whose operator let you in: `allow EIDW_I_GND` lets that person `join`. Accounts
  rated 11 (SUP) and higher may join every session.
- An account has four sessions open at most, those that wait for their operators included. For accounts rated 11 and higher
  only the server's limit counts.
- **Everybody in it sees what the others do**: commands, reports of the pilots, and notices. In a window that is the log, as
  text it is the session's frequency.
- **Nobody on the server**: with nobody connected at all, the time of every session stands still. It is not paused, and
  goes on by itself, from where it was, as soon as anybody connects, operator or not. Somebody who only watches the
  website's map does not count. A server that is a member of a [cluster](clustering.md) does not stand still: there the
  next rule alone counts.
- **Its operators are away**: when all of them are offline, a session is paused after two minutes in which others were on
  the server, and closed after an hour in any case. If it had
  aircraft it is saved first, among its owner's files, as `NAME autosave`, or `NAME autosave 2` and so on up to 9 if there
  is such a file already; then the owner's oldest of them gives way. A session that cannot be saved, because the library or
  its owner's share of it is full for example, stays open, and the server's log says so once. It is tried again
  after ten minutes, then after twice as long each time, up to a little over five hours. The first operator who is back
  gets a notice. `save NAME` then says what is wrong. Come back in time and you are in it again.
- **The server restarts**, or [moves to another machine](handoff.md): sessions that ran go on running, with the same instructors and students
  in them. The time without a server is caught up, up to a minute of it, so aircraft are where they would be. Nobody sees anything of it. The instructors' programs have to know this;
  one that is older gets back in as after a lost connection.
- **The server is stopped for good and started later**, or the sweatbox is switched off and on: sessions are kept and there again afterwards, paused.
  After a crash they are there as they were at the last such stop, and those opened since are gone. A session you close is
  gone for good. One that cannot be brought back, because it is damaged or there are too many now, stays in the database,
  and the server's log names it and says why. It is tried again at each start, and each time the sweatbox is switched on.
  A file that is on its way to the server at that moment is given up, so that the sessions are safe in time. Send it again.

### Airports

A session begins at one airport. Others come into it, up to 16 at a time:

- **By themselves**, when an aircraft that flies there is less than 40 NM away, or has just left it.
- **When somebody goes there**: `airport EICK` loads it, and you work there from then on. `center EICK` only looks at it.
- **When a command names one**: `add i l j eick/16 8`. The command waits until the airport is there.
- **With a scenario**, which brings all that it needs.

**Each instructor is at an airport of their own.** A command that names neither an aircraft nor an airport is about that one, so two instructors at two
airports do not disturb each other. Who leaves the session and comes back is at the same airport again; the prompt of the terminal client says
which one it is. A command to an aircraft is about [the airport that the aircraft belongs to](sweatbox-commands.md#at-another-airport).

**At an airport where somebody works,** aircraft wait for clearances. All others run by themselves: aircraft land there and leave the session.
`airport EICK off` leaves one to itself again. `airports` lists those of the session.

**An airport goes again** when nothing has had to do with it for ten minutes, and `back` cannot reach the time when something had. The first one stays.
As long as a session has no aircraft, `airport` with another name changes the first one instead of adding to it.

**The layout of an airport** (runways, taxiways, stands) comes from:

1. **The files on this server**: first those of whoever opened the session, then those of others. The airport that you edited always comes first.
2. **The airports of the world** from X-Plane 12, when an administrator has added them to the server.

If there is no layout of an airport, a notice says so once. Aircraft that fly there land and leave by themselves. When you store an airport again
after you edited it, `airport EICK` takes the new layout, as long as no aircraft is there.

A window of an older version shows the first airport alone, with the aircraft of all of them. As text, everything works.

All sessions together may have 128 MB of layouts in memory. An airport that several sessions have counts once. If there is no room for one more,
the answer says so.

## Wind

Every session has the real wind, where its aircraft are, unless you set another. What you do not set stays real:

- **On the ground** it is that of the airport's weather report (METAR), with its gusts, at each airport of the session. The server looks for a new one every ten
  minutes, and the wind turns to that of the new one within five minutes.
- **Above** it is a forecast for the whole world, NOAA's GFS, with one value for each 2 degrees of latitude and longitude at ten altitudes
  between the ground and 45,000 ft. In between, the wind changes evenly, also over time. Around an airport, the lowest 2000 ft lead from one
  to the other: near the ground the wind is weaker and comes from a little further left.
- **Without a report or a forecast** there is only the other one, and with neither it is calm. `wind` and the window say why: the
  forecast is not there yet, the server cannot get it at the moment, or the server
  [does not get any](operations.md#winds-aloft).

You can set the wind yourself, in [the window](client.md#the-sweatbox-window) or with [the command](sweatbox-commands.md#simulation).
Directions are magnetic, as a tower says them; a report and a forecast count from true north, and are converted.

- **On the ground**, at all airports (`wind 270/15g25`) or at one (`wind EIDW 270/15`). Above it, it stays real.
- **At an altitude** (`wind fl300 280/90`): that altitude alone. From there the wind changes evenly to the forecast at the next of these
  altitudes, above and below: 3000, 6000, 9000, 12,000, 18,000, 24,000, 30,000, 34,000 and 39,000 ft. Those are the altitudes of the
  winds aloft forecasts that pilots get. When you set two next to each other, it changes evenly from the one to the other.
- **None at all** (`wind none`). Then one thing that you set is that one, and the rest stays calm. A wind on the ground reaches up to the
  circuit then, and is gone 2000 ft above the ground.
- **`real` gives it back**: `wind fl300 real` at that altitude, `wind EIDW real` at that airport, `wind real` everywhere.

What it does to aircraft:

- **On a heading they drift.** An aircraft flies the heading that you give, and the wind takes it to the side of it. So a vector in a strong
  wind needs a few degrees into the wind, as on the job. Orbits drift too. The parts of a departure that are published as a heading are
  flown as one.
- **On a route they do not.** To a fix, along an airway, a departure, an arrival, an arc or a final approach the aircraft points its
  nose into the wind as far as it takes to stay on the line. The nose is lined up with the runway just before the touchdown.
- **Holds** come out right: outbound the aircraft corrects for the wind and flies as long as it takes for an inbound leg of one minute, or a minute
  and a half above 14,000 ft. A parallel or teardrop entry is one minute out in any wind.
- **The circuit keeps its shape** on the ground. A fast aircraft with a strong wind behind it turns a little wider.
- **Speed over the ground, times and descents** go by the wind: with the wind behind it an aircraft begins its descent farther out, and
  behind another one it keeps the distance over the ground.
- **Take-off and landing** are shorter into the wind and longer with it.
- **Too much wind for the runway**, and the pilot goes around below 300 ft and says why: `EIN123: Going around, too much wind.` That
  happens once to each aircraft. The next time it lands, whatever the wind is. These are the limits, with half of the gusts counted in:

  | Aircraft | From the side | From behind |
  |---|---|---|
  | small, such as a C172, a BE58 or a C25A | 15 kt | 15 kt |
  | medium business jets and small airliners with propellers, such as a C56X or a B190 | 25 kt | 15 kt |
  | all larger ones, such as a DH8D, a B738 or a B77W | 35 kt | 15 kt |
  | helicopters | any wind | any wind |

- **Gusts** shake the speed a little and no more than that.

Which runway is in use follows the wind, unless you set it: [the active runway](#the-active-runway). `wind EIDW` says which one suits the wind there best.

`back` brings back the wind of that time too, and a saved session keeps what you set in it. One from before openfsd had wind gets the real one.
A session that was paused or put away for more than an hour goes on with the weather of now: the wind changes to it within five
minutes. What you set yourself stays.

The winds aloft come from the National Oceanic and Atmospheric Administration (NOAA) of the United States, which gives them
away for any use. openfsd makes them coarser; NOAA has nothing to do with openfsd. Where they come from, how often, and how
to turn it off: [Winds aloft](operations.md#winds-aloft).

## The active runway

Every airport of a session has an active runway: the one for take-offs and landings now. It stands on the button at the top of
[the window](client.md#the-sweatbox-window), before the wind: `28L · 270/15G25`.

**It follows the wind** at first:

- **5 kt of wind or more:** the runway with the most wind from ahead. A long one comes before a short one. When the wind turns, the active runway
  changes only when another one is clearly better, and the session is told.
- **Less wind:** the one where most aircraft take off and land.
- **No wind and no traffic:** it stays as it was. At first it is the longest one.

**To set it yourself**, click the wind at the top of the window and choose the runway. It stays, also when the wind turns, until
you press *Automatic*. The command is `active 28l`, and `active auto` lets it follow the wind again. `active` alone says which one it is, and why.
Every airport has its own, a saved session keeps it, and `back` brings back the one of that time.

**What goes by it:**

- **What a runway is called.** A runway has two names, one for each direction. An aircraft that has to cross it holds short of the one that is
  in use: *Holding short of 17*, not of 35, and the button says *Cross 17*. The other runways go with the active one: they are used in the
  direction nearest to it, or, when they cross it, in the one that the wind is for. You can always write either name: `cross 35` is the same runway.
- **Commands without a runway.** `eld`, `loc`, `visual`, `app` and `return` mean the active runway, unless the aircraft expects another one.
- **Clicks on a runway.** A taxi route that ends on a runway is for a take-off in the direction in use, wherever on it you click. For the
  other direction, click its other end, or its name.
- **What the window fills in** for new aircraft, for flight plans and for the traffic circuit.

An aircraft that has its clearance keeps it. When the active runway changes, tell those that are on their way: `rwy 10r`.

## Files

Airports, scenarios, saved sessions and [navigation data](#navigation-data) are kept in the server's database. Everybody who may
use the sweatbox can use all of them. Whoever stored a file, or an administrator, can replace or delete it. The navigation data of the
world can be replaced by every instructor who has a newer cycle.

- Files may be openfsd's own (`NAME.airport.json`, `NAME.scenario.json`) or TWRTrainer's (`.apt`, `.air`). The server tells
  them apart by what is in them, checks them, and keeps openfsd's format. The answer says what a file was read as and what
  is doubtful in it. [Sweatbox files](sweatbox-files.md) describes the formats, and how to make an airport from X-Plane's
  data.
- The name is the file's name without the extension, up to 48 letters.
- A **scenario** is a list of aircraft, some of which may come later. `scenario NAME` adds them and pauses. It brings the
  airports that it needs. The aircraft of one that cannot be had are left out, and the answer says why. Commands that its aircraft begin with follow at once, also while it is paused. If some are
  refused, you get a notice, and one line for all others of the same kind (`The same for 39 more (EIN1, EIN2, EIN3, ...): ...`).
  An `.air` file does not say which airport it is for: the server takes the one its name begins with (`EIDW morning`), that
  of your session, or the one most of its flights go from or to.
- A **saved session** is everything as it was: positions, clearances, the pattern of each aircraft, its flight plan with every leg, and all
  airports. When their layouts are too large for one file, it has the first one and says which files on this server the others are. If one of those is gone or
  another one by now, the session goes on without it, and a notice says so.
- Sending files needs a window or the terminal. Everything else works as text.

### Navigation data

Navigation data is the waypoints, airways, departures, arrivals and approaches of the whole world. openfsd has none of its own and
never downloads any: one instructor imports it from files that they have, once, and it is on the server for all. The
[sweatbox window](client.md#navigation-data) does that in one step, and so does `put` in [the terminal](client.md#the-sweatbox-in-a-terminal).
[Sweatbox files](sweatbox-files.md#navigation-data) says what is in it.

- **It is for every instructor and every airport.** Who may use the sweatbox on this server uses it, in all sessions, at any airport,
  also in those that others open. Nobody has to upload it again, and it stays when the server restarts.
- **Sessions get it by themselves.** Loading an airport takes it, and the answer names it. A session that had none when somebody
  uploaded it gets it at once. `navdata` shows what the session uses, and `navdata off` goes on without, until you
  give `navdata AIRAC 2601`.
- **It stays until somebody uploads another one**, which takes its place. Navigation data is published every four weeks. When its dates
  are over, lists and answers say so, and you can use it all the same. An open session keeps the one it has: *Use* on the
  page *Navigation data* or `navdata AIRAC 2602` gives it the new one, and so does a restart of the server.
- **An older cycle does not replace a newer one** by mistake: only an administrator, or whoever uploaded the newer one, can do that.
- **Saved sessions** have only the name of the navigation data. Whoever resumes one gets what the server has by then.

**The licence is your responsibility.** What you upload is there for everybody who may use the sweatbox on this server, and their windows get
a copy of it. Read the licence of your data before that. Navigraph's does not allow passing the data on to people who have no
subscription. That of the FAA's data for the United States allows it.

**Files for one airport** are from clients of an older release. The server still takes them, and a session uses one for its airport when
its cycle is later than that of the world. An older client says that the server needs an update, or the client does, when it gets or sends
the world's: update it.

## What students see

Aircraft like all others. They have a callsign, a type, a flight plan and a transponder. They move smoothly, with lights, gear and
flaps, on every client.

- **Assigning a squawk** changes nothing by itself, as with a real pilot who has not been told yet. The operators get a
  notice, and one of them sets it: `EIN123, sq 3401`. The code, a temporary altitude and a cruising level that a student assigns are also what the
  [form for the IFR clearance](client.md#the-ifr-clearance) begins with. With several servers in one network this works for students on the server that has the session.
- **Changing the flight plan** changes it, and the operators get a notice.
- **A private message to an aircraft** reaches the operators as a notice, with the student's callsign. The aircraft itself does not answer:
  that is for the instructor, with `say`.
- **Handoffs and point-outs** are between controllers, as always.
- **Commands** of a student are refused, and the commands of instructors are not shown to students, unless they are tuned to
  the session's frequency.

The aircraft are also on the website's map and in the lists of who is online, under the name *Sweatbox*.

## Limits and settings

| Flag | Environment | Default | |
|---|---|---|---|
| `--sweatbox on\|off\|auto` | `OPENFSD_SWEATBOX` | `auto` | `auto`: as an administrator switched it, off at first |
| `--sweatbox-min-rating N` | `OPENFSD_SWEATBOX_MIN_RATING` | as set with `sweatbox rating`, 8 at first | the account rating it takes to steer aircraft, 1–12 |
| `--sweatbox-sessions N` | `OPENFSD_SWEATBOX_SESSIONS` | `16` | sessions at once, 1–64 |
| `--sweatbox-aircraft N` | `OPENFSD_SWEATBOX_AIRCRAFT` | `200` | aircraft in one session, 1–500 |
| `--sweatbox-total N` | `OPENFSD_SWEATBOX_TOTAL` | `500` | aircraft in all sessions, 1–2000 |
| `--sweatbox-library-mb N` | `OPENFSD_SWEATBOX_LIBRARY_MB` | `64` | size of all files together, 1–1024 |
| `--winds-url URL` | `OPENFSD_WINDS_URL` | NOAA's GFS forecast | where the [winds aloft](operations.md#winds-aloft) come from; `off`: no real [wind](#wind) |
| `--airports SETTING` | `OPENFSD_AIRPORTS` | `ask` | the [airports of the whole world](operations.md#airports-for-the-sweatbox), from X-Plane: once an administrator has accepted their licence. Also `--airports-file` and `--airports-url` |

A file may be 1 MB, and navigation data 32 MB: that of the whole world has 20. An account may use an eighth of the library, and a
quarter of its 1000 places; an administrator's may use all of it. The navigation data of the world counts for no account. It takes a
third more in the database than its size, so a library of less than 28 MB has no room for it. Files with
navigation data for one airport have 200 places of their own. An account may store 8 MB at once and 64 KB a second after that, where the
navigation data of the world counts as 2 MB, and send 120
commands at once and 30 a second after that. This is for all its clients together. The other limits are in [abuse limits](abuse-limits.md#sweatbox).

`sudo openfsdctl` has these settings under **Configuration**.

## For administrators

- At startup the log says `sweatbox: on, for accounts rated 8 and up` or `sweatbox: off`. It also names whoever
  opens and closes sessions, and stores and deletes files.
- `/readyz` has a `sweatbox` object, and `/metrics` has [`openfsd_sweatbox_*`](operations.md#metrics). Training
  aircraft are not in `openfsd_v2_sessions` and do not count against the limits of sessions and logins.
- The simulations run on the server's event loop, in steps of 200 ms, for at most 12 ms of each tick. When the server is
  too busy to keep up, the simulated time falls behind and `openfsd_sweatbox_dropped_seconds_total` counts it: the network
  comes first. The same holds while a session has many commands to carry out at once, such as the first ones of a large
  scenario: its time stands still until they are done, and the other sessions go on. 200 flying aircraft took 0.3 % of one
  core of an Apple M4 Pro, with an instructor and a student watching.
- Files are rows of the settings table, and so are the sessions kept over a restart. So backups, copies to another database
  and [clusters](clustering.md) have them, navigation data included.
  A file with navigation data is stored in parts of 6000 bytes, and on a cluster each part is a write of its own: that of the world is
  about 4500. When the server stops during that, it gives the file up and keeps the sessions first. What is there of the file
  is deleted at the next start of the same server, also after a crash. On a cluster the servers share the files, and each
  runs and keeps its own sessions.
- Kicking a training aircraft deletes it. Kicking `SWEATBOX` makes the desk leave for a minute.
  Nobody else can take that name: the server refuses it at every login, also while the sweatbox is off.
