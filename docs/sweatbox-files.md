# Sweatbox files

[The sweatbox](sweatbox.md) flies aircraft at an airport, and both come from files: the airport with its runways,
taxiways and stands, and the scenario with its aircraft. This page describes them, for those who write such files by
hand, with a program, or want to know what a window does with them.

| File | Holds | |
|---|---|---|
| `NAME.airport.json` | an airport | openfsd's own format, the one to use |
| `NAME.scenario.json` | the aircraft of a session | the same |
| `NAME.apt`, `NAME.air` | an airport, its aircraft | [TWRTrainer's files](#twrtrainers-files), read and written as well |
| `apt.dat` | every airport of X-Plane | [airports can be made from it](#airports-from-x-planes-data) |
| `NAME.navdata` | fixes, navaids, airways and procedures around one airport | [openfsd's own binary format](#navigation-data) |

What a file is, openfsd sees by what is in it, not by its name. It may be 1 MB, and navigation data 4 MB.

- [Airports](#airports)
- [Where taxiways meet](#where-taxiways-meet)
- [Scenarios](#scenarios)
- [Schemas](#schemas)
- [What is checked](#what-is-checked)
- [TWRTrainer's files](#twrtrainers-files)
- [Airports from X-Plane's data](#airports-from-x-planes-data)
- [Navigation data](#navigation-data)

## Airports

`NAME.airport.json` is JSON in UTF-8. This one is made up, like Dublin but not a chart of it:

```json
{
  "format": "openfsd airport",
  "version": 1,
  "icao": "EIDW",
  "name": "Dublin",
  "elevation": 242,
  "variation": "1.5W",
  "pattern": {"altitude": 1200, "size": 1},
  "climb": {"props": 3000, "jets": 4000},
  "callsigns": {"jets": ["EIN", "RYR", "BAW", "DLH", "FDX"], "turboprops": ["EAI", "EUK"], "registration": "EI"},
```

It goes on with the ground:

```json
    {
      "ends": [
        {"name": "10R", "at": [53.42242, -6.29004], "exit": "left"},
        {"name": "28L", "at": [53.42024, -6.24986], "displaced": 330}
      ],
      "width": 148
    },
```

```json
    {"name": "B4", "lines": [[[53.42289, -6.26859], [53.4215, -6.27176], [53.42147, -6.27251]]], "width": 75},
```

```json
    {"name": "HA", "at": [53.42325, -6.28998], "runway": "10R"},
```

```json
    {"name": "101", "at": [53.42759, -6.26784], "heading": 176, "size": "C", "use": "airline", "airlines": ["RYR"]},
```

Units are the same everywhere in the file:

- Places are `[latitude, longitude]` in degrees, north and east positive. Seven decimals are kept.
- Altitudes are feet above sea level, runways and widths are in feet, the size of the pattern is in nautical miles.
- Headings of stands are **true**. (Those in a scenario are magnetic.)

Only `format` and `version` have to be there. The rest can be left out, and this is what it then stands for:

| Member | | When it is missing |
|---|---|---|
| `format` | always `openfsd airport` | it is not an airport |
| `version` | always `1`. An openfsd that is older than the version refuses the file | read as 1, with a warning |
| `icao` | the airport's code, as in flight plans | `DFLT`, with a warning |
| `name` | for people | none |
| `elevation` | of the field | 0, with a warning |
| `variation` | magnetic variation, degrees and side: `1.5W`, `13.2E` | what the World Magnetic Model says for the place |
| `pattern.altitude` | of the traffic pattern | 1000 ft above the field |
| `pattern.size` | from the runway to the downwind leg | 1 |
| `climb.props`, `climb.jets` | what departures climb to until they are told another altitude | 3000, 5000 |
| `callsigns.jets`, `callsigns.turboprops` | airlines that fly here, up to 128, for aircraft that the sweatbox makes up | a list of airlines from all over the world |
| `callsigns.registration` | what the registrations of light aircraft begin with | `N` |
| `frequencies` | up to 24 of `{"name": "Tower", "mhz": "118.600"}`, for information. `mhz` is text, so that no zero is lost | none |
| `runways`, `taxiways`, `holds`, `stands` | the ground, below | none |
| `pavement` | outlines for the map, each with its `holes`. Nothing taxies by them | none |
| `notes` | for people: text, or a list of lines | none |
| `credits` | who made the airport's data: `source`, `license` and `authors`, each a text. Keep them when you pass the airport on: its licence may ask for it | none |

**Runways** (`runways`):

| Member | | When it is missing |
|---|---|---|
| `ends` | both ends. Each has a `name` (`28L`), and `at`, the end of the pavement | the runway is left out |
| `ends[].displaced` | how far in the landing threshold is | 0 |
| `ends[].exit` | `left` or `right`: the side to leave the runway to after landing from this end. One end is enough, it is the other side for the other end | the nearest exit |
| `via` | points between the ends, the first end's first | it is straight |
| `width`, `notes` | for the map and for people | a usual width, none |

**Taxiways** (`taxiways`):

| Member | | When it is missing |
|---|---|---|
| `name` | as in a taxi instruction | the taxiway is left out |
| `lines` | the middle of the taxiway: one line of two or more points, or several for one that forks or has a gap | the taxiway is left out |
| `width`, `notes` | as for runways | the same |

**Holds** (`holds`) are places to hold short at. They are optional: without one, aircraft stop at the usual distance
from the runway.

| Member | | When it is missing |
|---|---|---|
| `name` | as in `hs HA` | the hold is left out |
| `at` | on a taxiway | the hold is left out |
| `runway` | the runway it protects, by either end. Who holds short of that runway on this taxiway stops here | it is a place like any other |
| `kind` | `runway`, `ils` (used only where there is no other line for that runway) or `intermediate` | `runway` if it has a `runway` |
| `notes` | for people | none |

**Stands** (`stands`) are parking spaces:

| Member | | When it is missing |
|---|---|---|
| `name` | as in `@101` | the stand is left out |
| `at` | where aircraft stand | the stand is left out |
| `heading` | where the nose points, true | away from the nearest taxiway |
| `size` | the largest aircraft that fits, by ICAO's code letter, `A` to `F` | any |
| `use` | `airline`, `cargo`, `general aviation`, `military` or `helicopter` | anybody's |
| `airlines` | who parks here, up to 16 | anybody |
| `notes` | for people | none |

`size`, `use` and `airlines` decide where [`departures`](sweatbox-commands.md#adding-aircraft) puts aircraft. An
instructor may put any aircraft on any stand.

**Names** are up to 15 letters, digits, `-` and `_`, and capital and small letters are the same. A taxiway or a hold
is not called like a runway, because `taxi b 28l` must leave no doubt. That rules out `9`, `09` and `27R`, and also
`HS`, the word for "hold short".

An airport has at most 2000 runways, lines of taxiways, holds and stands together, and a line at most 2000 points.
Runways and taxiways have at most 10000 points together, with those where they meet: a file with more is not taken.
The largest airports in X-Plane's data need about 1400. If yours is refused, leave out points where a taxiway is straight,
and draw each taxiway once.

## Where taxiways meet

An aircraft can turn from one line to another where they meet. That is worked out, and you do not have to do anything
for it:

- Two lines meet where they **cross**, and where one passes **within 100 feet** of the other. So a taxiway that ends
  at the edge of a runway, and not in its middle, still leads onto it.
- Lines need no point in common. openfsd puts one into both of them when it reads the file, and leaves it out again
  when it writes one: what can be worked out is not in the file.
- All lines of a taxiway are one name. `taxi f 16` finds the branch of F that leads there.
- A gap of more than 100 feet is a gap. The [checks](#what-is-checked) name taxiways that end just short of another
  one.

## Scenarios

`NAME.scenario.json` is the list of aircraft of a session:

```json
{
  "format": "openfsd scenario",
  "version": 1,
  "title": "Morning departures",
  "airport": "EIDW",
  "briefing": ["Runway 28L for departures, 16 for traffic in the pattern.", "RYR45P asks for the full length."],
  "aircraft": [
    {"notes": "First wave"},
    {
      "callsign": "EIN123",
      "type": "A320",
      "at": {"stand": "200"},
      "plan": {"rules": "IFR", "from": "EIDW", "to": "EGLL", "altitude": 24000, "route": "NUGRA1A NUGRA L10 HON", "remarks": "/V/"},
      "squawk": "2000"
    },
```

One that comes five minutes later, and gets its first commands by itself:

```json
    {
      "callsign": "EIABC",
      "type": "C172",
      "at": {"radial": 340, "distance": 6.5, "altitude": 1500},
      "plan": {"rules": "VFR", "from": "EIWT", "to": "EIDW", "altitude": 1500, "remarks": "/T/ student"},
      "squawk": "7000",
      "after": 300,
      "do": ["ef 16", "tg"]
    },
```

Altitudes are feet above sea level, speeds knots, distances nautical miles. Headings and bearings are **magnetic**, as
they are spoken.

| Member | | When it is missing |
|---|---|---|
| `format` | `openfsd scenario` | as for airports |
| `version` | `1`, or `2` with [several airports](#several-airports). An openfsd that is older than the version refuses the file | read as 1, with a warning |
| `title` | for people, up to 255 characters | none |
| `airport` | the airport it is for: its code, or a whole airport (`{"format": "openfsd airport", ...}`), so that one file is enough | the airport that is loaded |
| `airports` | what there is to say about [other airports](#several-airports), up to 15 | nothing |
| `briefing` | for the instructor: text, or a list of lines | none |
| `top_altitudes` | how high aircraft climb on the departures of the airport, as [`topalt`](sweatbox-commands.md#simulation) says it: `{"LUMI": 14000}`, up to 64, each 100 to 60000. The name of a departure without its number, or with it: all its versions have the same | as the navigation data has it |
| `aircraft` | up to 4000, in the order they are listed. An entry with `notes`, and nothing that belongs to an aircraft, is a heading | none |

An aircraft:

| Member | | When it is missing |
|---|---|---|
| `callsign` | 2 to 10 letters, digits, `-` and `_`, but not `SERVER`, `CLIENT` or `FP` | the aircraft is left out |
| `at` | [where it is](#places) | the aircraft is left out |
| `type` | ICAO's code | `C172`, with a warning |
| `engine` | `piston`, `turboprop`, `jet` or `helicopter` | as the type has it. Needed only for a type openfsd does not know |
| `plan` | the flight plan: `rules`, `from`, `to`, `altitude`, `route`, `remarks` | VFR, and nothing else filed |
| `plan.rules` | `VFR`, `IFR`, `DVFR` or `SVFR` | `VFR` |
| `plan.altitude` | the cruise altitude | none filed |
| `squawk` | four digits, in quotes | `1200` |
| `transponder` | `normal` or `standby` | `standby` on a stand and at a position without an altitude, `normal` everywhere else |
| `after` | seconds after the scenario was added until it appears. While the session is paused they do not pass | 0: it is there at once |
| `do` | up to 16 [commands](sweatbox-commands.md) that it gets as soon as it is there, as an instructor would type them, also while the session is paused. If one is refused, the instructors get a notice | none |
| `notes` | for the instructor, one line of up to 511 characters | none |

### Places

`at` is one of these six:

| `at` | Where that is |
|---|---|
| `{"stand": "101"}` | on that stand |
| `{"final": "28L", "distance": 8}` | on the final of that runway, so far from the landing threshold. It lands by itself |
| `{"radial": 340, "distance": 6.5}` | so far from the middle of the field, on that magnetic bearing, flying towards it |
| `{"position": [53.42606, -6.25883]}` | at these coordinates |
| `{"fix": "LUMIX", "distance": 5}` | at that fix of the [navigation data](sweatbox-commands.md#navigation), or so far before it on the way that the route in its plan leads there. With `beyond` in place of `distance` it is so far behind the fix. With neither it is over the fix |
| `{"route": 40}` | on the route in its plan, with 40 percent of the way behind it |

An aircraft at a `fix` or on its `route` needs navigation data in the session. Without it, the aircraft is not added, and
the instructors get a notice.

**In the middle of a flight.** With an IFR route in its plan, an aircraft begins at a `fix` or on its `route` as if it had
flown there: it is on the heading of the route, what is behind it has been passed, and it follows its plan at once. Here
`fix` can also be the name of an arrival or departure, which is where that begins, or the airport at either end:
`{"fix": "KDEN", "distance": 60}` is 60 miles before the destination, along the route. Where another aircraft is in the
way, it begins further back on its route, and the instructors get a notice.

Because all but `position` name a place, a scenario still fits when the airport was corrected.

Each may have an `altitude`, a `speed` and a `heading` where the table has something for it. Without them it is this:

| | `altitude` | `speed` | `heading` |
|---|---|---|---|
| `stand` | the field's | 0 | as aircraft park there; may be given |
| `final` | on a glide path of 3 degrees, at most 10000 ft above the field for jets and turboprops, 3000 ft for others | by engine and distance, below | the runway's |
| `radial` | that of the traffic pattern | by engine, below | towards the field |
| `position` | on the ground | by engine if `altitude` is more than 100 ft above the field, else 0 | 360 |
| `fix`, `route` | the one that it has there by its plan: on its climb, at `plan.altitude`, or on its descent with the limits of the arrival. It goes on by its plan. With an `altitude` it keeps that one until it is told. Without a route: what fits its distance from the field | by type and altitude, with the limits of its route | along its route |

| Engine | On final, up to 4 miles | On final, from 12 miles on | `radial`, or `position` in the air |
|---|---|---|---|
| jet | 140 | 210 | 220 |
| turboprop | 115 | 170 | 180 |
| piston | 70 | 100 | 100 |
| helicopter | 60 | 90 | 90 |

Between 4 and 12 miles the speed goes up evenly.

### Several airports

A scenario can have aircraft at up to 16 airports. In `at`, `airport` says at which one: the names of stands and runways are of
that airport then, and distances are from its field. Without `airport` it is the scenario's own.

```json
{
  "format": "openfsd scenario",
  "version": 2,
  "airport": "ZZZA",
  "airports": [
    {"icao": "ZZZB", "run": "by itself", "top_altitudes": {"LUMI": 7000}}
  ],
  "aircraft": [
    {"callsign": "EIN1", "type": "A320", "at": {"stand": "101"}},
    {"callsign": "EIN2", "type": "A320", "at": {"airport": "ZZZB", "stand": "7"}},
    {"callsign": "EIN3", "type": "A320", "at": {"airport": "ZZZC", "final": "28L", "distance": 8}}
  ]
}
```

An airport needs no entry in `airports` to have aircraft. An entry is for one about which there is more to say. It is only the
code (`"ZZZB"`), or this:

| Member | | When it is missing |
|---|---|---|
| `icao` | its code, up to 7 letters and digits | the entry is left out |
| `run` | `by itself`: nobody works there, and aircraft land, taxi and leave without a clearance | instructors work there |
| `top_altitudes` | as above, for this airport | as the navigation data has it |
| `layout` | the whole airport (`{"format": "openfsd airport", ...}`), for one that a server may not have | the server's airport of that code |

If an airport is not there, its aircraft are left out, and the answer says so for each.

`version` is 2 when `airports` is there or an aircraft has `airport` in its `at`. openfsd writes 1 for all other scenarios, so that
an older one can read them.

## Schemas

Both formats have a JSON Schema (2020-12), with everything this page says about members and what a missing one stands
for:

- [`airport.schema.json`](https://github.com/renorris/openfsd/blob/beta/docs/schemas/airport.schema.json)
- [`scenario.schema.json`](https://github.com/renorris/openfsd/blob/beta/docs/schemas/scenario.schema.json)

An editor that knows schemas completes and checks such a file while you write. Many look for this member:

```
"$schema": "https://raw.githubusercontent.com/renorris/openfsd/beta/docs/schemas/airport.schema.json"
```

**Members openfsd does not know are kept** when it writes a file, that one too. So a program may add its own, and an
older openfsd loses nothing of what a newer one wrote. `version` goes up only when an older openfsd would get a file
wrong.

**openfsd always writes a file in the same way**, with a stand or a hold on one line, in the order they were in. A
small change to an airport is a small diff, which makes these files good to keep under version control. What was left
out stays out: openfsd works out an altitude or a heading that a file does not have, but never writes it as if somebody
had said it. What says nothing is not written either: a displacement of 0, or squawk 1200. Only when a file would be
larger than 1 MB like that, it gets one aircraft, stand or taxiway to a line, and no blanks between the values.

## What is checked

Reading is lenient. An entry that cannot be used is left out, a text that is too long is cut, and the answer says so,
with the line. Then the whole is checked, and what is doubtful is a warning: the file is used as it is.

- **Airports**: names that are there twice or cannot be said in a command; taxiways and runways that meet nothing, or
  end just short of another; a runway whose number does not fit its direction, or whose ends are not opposite; a
  magnetic variation far from the real one; holds for a runway that is not there, or on no taxiway; points far from
  the field.
- **Scenarios**: a callsign that is there twice, a stand or runway the airport does not have, two aircraft on one
  spot, one on the ground but not on any surface, speeds and altitudes that cannot be, commands that do not exist. Of
  aircraft at other airports than the scenario's own, only what needs no airport is checked.

## TWRTrainer's files

openfsd reads TWRTrainer's airports (`.apt`) and aircraft files (`.air`), and writes them for those who train with
both. What was read from one can be written back without loss, comments included. The server keeps everything in
[openfsd's format](sweatbox.md#files).

### Airport files (.apt)

```ini
icao=EIDW
magnetic variation=1.5
field elevation=242
pattern elevation=1200
pattern size=1
initial climb props=3000
initial climb jets=4000
jet airlines=EIN,RYR,BAW,DLH,FDX
turboprop airlines=EAI,EUK
registration=E
```

```ini
[RUNWAY 10R/28L]
displaced threshold=0/330
turnoff=left
53.42242 -6.29004
```

After the header come sections: `[RUNWAY 10R/28L]`, `[TAXIWAY B4]`, `[HOLD HA]` and `[PARKING 101]`, each with its
points, one on a line. `displaced threshold` has a value for each end, `turnoff` is `left` or `right` as seen from the
first end. Lines that begin with `;` are comments.

**The sign of the variation**: `magnetic variation` is positive to the **west**, so 1.5 is 1.5° W, and 13.2° E is
`-13.2`. Many files that are in use have it the wrong way round, and all headings at such an airport are off by twice
the variation. openfsd takes the number as it is, but compares it with the real variation and says when the other sign
would fit. Its own format has the letter, `1.5W`, and leaves no doubt.

**Intersections**: TWRTrainer needs a point in both lines where a taxiway meets another or a runway. openfsd does not,
and puts these points in when it writes an `.apt`.

openfsd is not strict about what it reads: capital and small letters, leading zeros of runways, tabs and blanks do
not matter. What it writes keeps to TWRTrainer's rules for names and numbers.

### Aircraft files (.air)

One aircraft is one line of sixteen fields with colons between them:

```
EIN123:A320:J:I:EIDW:EGLL:24000:NUGRA1A NUGRA L10 HON:/V/:2000:S:53.42552:-6.26762:242:0:357
```

| Fields | |
|---|---|
| 1–4 | callsign, type, engine (`P` piston, `T` turboprop, `J` jet, `H` helicopter), rules (`V`, `I`, `D`, `S`) |
| 5–9 | from, to, cruise altitude, route, remarks |
| 10, 11 | squawk, transponder (`N` normal, `S` standby) |
| 12–16 | latitude, longitude, altitude, speed, **magnetic** heading |

Lines that begin with `;` are comments, and openfsd shows them as headings between the aircraft. Text after the
heading (` ; pushed back`) is the note of that aircraft.

**Two additions of openfsd** are comments to TWRTrainer, so a file with them still loads there. They are about the
next aircraft in the file:

```
;@ delay=300
;@ do=ef 16
;@ do=tg
```

| Line | Same as | |
|---|---|---|
| `;@ delay=300` | `"after": 300` | it appears after so many seconds |
| `;@ do=tg` | `"do": ["tg"]` | a command it gets as soon as it is there. Up to 16 lines, done in order |

### What an export cannot hold

When openfsd writes one of TWRTrainer's files, it says what did not fit. Aircraft taxi the same way on the result.

| In openfsd's format | In an `.apt` or `.air` |
|---|---|
| A taxiway of several lines | each line is a taxiway of its own: `F`, `F1`, ... |
| Names of taxiways and holds | letters, then digits: `A-1` and `1A` become `A1`. In names of stands `-` becomes `_` |
| Lines that meet without a common point | the points are added |
| The ICAO code | four characters: a shorter one gets `X` in front |
| `callsigns.registration` | its first letter |
| `name`, `frequencies`, `pavement`, `width` | left out |
| `heading`, `size`, `use`, `airlines` of stands | left out |
| `runway` and `kind` of holds | left out: name the hold in the taxi command to have aircraft stop there |
| `title`, `briefing` | comments at the top |
| `top_altitudes`, `airports` | left out |
| A place by name | coordinates, altitude, speed and heading |
| `after`, `do` | the two additions, which only openfsd understands |
| An aircraft whose altitude was left out | the field's altitude, or 0 if its airport is not there |
| Colons in routes and remarks | blanks |
| Members openfsd does not know | left out |

TWRTrainer itself leaves out aircraft with a callsign that is not 4 to 7 characters long, with a departure or
destination that is not 3 to 5 characters long, or below sea level. openfsd writes them and says so.

The other way round, an `.air` has coordinates only. When its airport is there, openfsd finds the stands and
finals they are at, and names them.

## Airports from X-Plane's data

X-Plane comes with a file of all its airports, `apt.dat`, with runways, taxi routes, hold lines and stands of about
32,000 airports. openfsd can make an airport from it. It knows the versions 1000 to 1200 of the format, and also takes
a file with a single airport.

**The programs of openfsd contain none of this data.** You need a copy of your own. One airport made from it is in the
documentation, [Dublin](examples/sweatbox/README.md), with its licence beside it. X-Plane's airports are free software
under the GNU General Public License, version 2 or later. Treat an airport made from them the same
way. A line in its `notes` says where it comes from, and its `credits` name who made it: keep both when you pass the airport on.

What you get:

- **Runways** with their displaced thresholds and widths, and **taxiways** by their names in the data. A name that
  cannot be said in a command is changed: `Delta` becomes `D`, `TWY C 1` becomes `C1`, and a taxiway called `09`
  becomes `T09`.
- **Taxi routes without a name** that lead somewhere are called `EXIT1` at a runway and `LINK1` between taxiways.
  Short ways into a stand, or to nowhere, are left out. Where no taxiway has a name, all of them get letters.
- **Holds** where the hold lines are painted. Where none are, at the edge of the area that the data says belongs to
  the runway.
- **Stands** from the gates, tie-downs and hangars, with heading, size, use and airlines. Names are made short and
  different, but so that you know them.
- **Pavement** for the map, and the frequencies.

What is not in the data, and made up. Look at it before you use the airport:

| | |
|---|---|
| `pattern.altitude` | 1000 ft above the field, 1500 ft where a runway has 8000 ft or more, in full hundreds |
| `climb` | 2500 ft above the field for propellers and 4500 ft for jets, rounded up to full thousands |
| `variation` | from the World Magnetic Model |
| `exit` | the side of the runway where the stands are |
| `callsigns` | airlines that have stands there, and the country's letters for registrations |

The client's [airport editor](sweatbox-editors.md#from-x-planes-data) does this with a preview. `make build/aptdat-check`
builds a program that does it without a window, and also checks the result:

```bash
build/aptdat-check -v -o . apt.dat EIDW
```

It writes `EIDW.airport.json` to the folder given with `-o`. Without an airport it goes through all of the file.

A server can have the same data for all its instructors: see [Airports for the
sweatbox](operations.md#airports-for-the-sweatbox).

## Navigation data

Navigation data is made by importing it from files that you have. openfsd has none of its own, and never downloads any.
What is kept is not the world, but what is needed around one airport:

- the points and airways within 600 NM of it,
- the departures, arrivals and approaches of the airports within 600 NM of it, so that a flight has its arrival and approach where it goes,
- every point that one of those needs, even when it is farther away.

A file may be 4 MB. When that is not enough, both distances are made smaller until it fits, and the import says so.

A procedure that uses a point the data does not have is left out, and the import names it. When only the navaid that a
leg recommends is missing, and the leg can be flown without it, the procedure stays.

### What can be imported

| Data | Where people have it from |
|---|---|
| Navigation data for X-Plane 11 or 12 | Navigraph's downloads for its subscribers, "X-Plane 11" or "X-Plane 12" (native). Navigraph's own program puts the same files into the folder `Custom Data` of X-Plane |
| The data that X-Plane comes with | the folder `Resources/default data` of X-Plane 11 or 12. It is older, and complete enough for training |
| ARINC 424 records, 132 characters a line | the FAA's [Coded Instrument Flight Procedures](https://www.faa.gov/air_traffic/flight_info/aeronav/digital_products/cifp/download/): free of charge, new every 28 days, for the United States. The file is called `FAACIFP18` |

The data belongs to whoever publishes it, and is licensed to you, the person who has it. An imported file holds a part of
it. Read the licence before you give the data or an imported file to anybody. openfsd comes with none of it.
An imported file says where it is from: `X-Plane 12`, `ARINC 424`, or with the name of a provider that the files mention, such as
`Navigraph (X-Plane 12)`. Only `ARINC 424` alone [can be shared](sweatbox.md#navigation-data) with the instructors of a server.

Choose any of these:

- the folder with `earth_fix.dat`, the folder above it, or X-Plane's own folder. If X-Plane has data in `Custom Data`,
  that is used, and otherwise its default data. An X-Plane that is installed is found without choosing,
- the zip file as it was downloaded, without unpacking it,
- the file with ARINC 424 records, its folder, or its zip file.

Data for X-Plane 10 and older, databases for Little Navmap (`.sqlite`), and the data made for other simulators and
aircraft cannot be imported.

What is read of X-Plane's files:

| File | Gives |
|---|---|
| `earth_fix.dat`, `earth_nav.dat` | fixes; VORs, NDBs, DMEs, localizers with their glide slopes, GLS. Without these two nothing is imported |
| `earth_awy.dat`, `earth_hold.dat` | airways with their lowest and highest altitudes and directions; published holds |
| `earth_mora.dat` | minimum altitudes by square degree |
| `earth_aptmeta.dat` | where airports are, their elevation, transition altitude and transition level (X-Plane 12 only) |
| `CIFP/ICAO.dat` | the runways and procedures of one airport. Only the files of the airports within 600 NM are read |
| `airspaces/airspace.txt` | airspaces of class A to D and control zones, for [the speed limits](sweatbox.md#speed-limits) that depend on them: only those that a limit of their country asks about, up to 10,000 ft |
| `cycle_info.txt`, `cycle.json` | the cycle, when no other file has it |

Points that you made yourself in X-Plane (`user_fix.dat`, `user_nav.dat`) are not read.

What is left out of either kind of data:

- departures with an engine out, and procedures for helicopters: those in sections of their own (`HSID`, `HSTAR`,
  `HAPPCH`), and approaches that aeroplanes have by the same name,
- communication frequencies, airspaces (but for the ones above, which ARINC 424 records do not give here), minimum sector altitudes, marker beacons and parking positions,
- whatever ARINC 424 puts into continuation records.

Some data has runways without coordinates. Their places are taken from the approach paths in `earth_nav.dat`, or from
the airport that is open in the window. When neither has them, the procedures that need the runway are left out.

### The format

The file is binary. A program that reads it has to know this:

| Bytes | Holds |
|---|---|
| 8 | `8F 4F 46 4E 56 0D 0A 1A` |
| 4 | the version, 1 |
| 4 | the length of the whole file |
| | sections: the name (4 letters), the length of what follows (4 bytes), and that |
| 4 | the CRC-32 (as in PNG and zip) of everything before it |

A number of 4 bytes has its lowest byte first. Every other number is a *varint*: seven bits in a byte, the lowest first,
and the top bit is set when another byte follows. A *signed* one is a varint of `2n` for `n` from 0 up, and of `-2n - 1`
for a negative `n`. A *text* is its length in one byte, and its bytes. Numbers with a fraction are signed ones, in
hundredths unless it says otherwise.

| Section | Holds |
|---|---|
| `ABOU` | texts: the airport, the cycle, its first and its last day, the source; then the two distances in NM, and how many points, airways, routes, legs, holds and airports with procedures there are |
| `CODE` | how many, then as many texts: the codes of regions and airports, sorted. Elsewhere one is its number here, from 1; 0 is none |
| `POIN` | how many, then the points |
| `AIRW` | how many airways, how many points all of them have, then the airways |
| `ROUT` | how many routes, how many legs all of them have, then the routes |
| `HOLD` | how many, then the published holds |
| `MORA` | minimum altitudes by square degree: the south-west corner's latitude and longitude (signed), rows, columns, then hundreds of feet, row by row from the south. This section may be missing |
| `AIRS` | how many airspaces, how many corners all of them have, then the airspaces. This section is missing when the source had none, and in files from before December 2026: limits that depend on airspaces do not hold then |

Points, airways, routes and holds are sorted, and nothing is there twice. A point is named by its place in the list,
from 0. What each record has, bit by bit, is in `src/sweatbox/navfile.c`.

A reader skips a section whose name it does not know, and whatever follows in `ABOU` behind the fields above. The
version goes up only when an older reader would get a file wrong.

openfsd uses nothing of a file before it is checked: the length, the checksum, every count, every number and every
reference to a point. A file with one mistake is refused as a whole, with the reason.
