# Sweatbox commands

Every command of [the sweatbox](sweatbox.md), by group. Read [there](sweatbox.md#commands) how to give one: in a window,
as a private message, or on the session's frequency.

- In what follows, `RUNWAY` is one end of a runway (`28l`), `@STAND` a parking space (`@101`), `[...]` can be left out,
  and `A|B` is one or the other. Capital and small letters are the same.
- Headings, courses and radials are magnetic, altitudes feet above sea level, speeds knots, distances nautical miles.
- An altitude can be `5000`, `5,000 ft` or a flight level, `fl120`. `120` alone is a flight level where 120 feet would be
  below the airport and the session has [navigation data](#navigation), and the answer says so.
- The commands marked *new* are openfsd's own. All others are those of TWRTrainer, with the same names, and mean the
  same.
- `help` and a command's name show the short version anywhere.

A command that cannot be done is refused with the reason, and the aircraft goes on as before.

## In the words of a controller

You can type what a controller says instead of a command. Capital letters, commas, and words such as "and", "please", "the" and
"your" do not matter, and several instructions can stand in one line:

`turn left heading 200, descend and maintain 4000, reduce speed to 180`

| Said | It is |
|---|---|
| "fly heading 270", "turn left heading 180", "turn 20 degrees right", "fly runway heading", "fly present heading" | `fh`, `tl`, `trd`, `fh rh`, `fph` |
| "cleared direct LUMIX", "proceed direct LUMIX when able" | `dct` |
| "resume own navigation", "proceed on course", "resume the LUMIX2R arrival" | `rejoin` |
| "climb and maintain 5000", "descend and maintain FL240", "maintain 5000", "stop climb at 5000" | `cm` |
| "descend at pilot's discretion, maintain 5000" | `pd` |
| "expedite climb through 6000" | `exp through 6000` |
| "climb via the SID, except maintain 5000", "descend via the LUMIX2R arrival" | `cvia`, `dvia` |
| "cross LUMIX at or above 5000", "cross LUMIX at 250 knots" | `cfix` |
| "maintain 180 knots until 5 mile final", "reduce speed to 180", "reduce speed 20 knots", "do not exceed 210 knots" | `spd` |
| "resume normal speed", "resume published speed", "comply with speed restrictions" | `rns`: published limits count |
| "delete speed restrictions", "speed your discretion" | `xspd`: they do not count |
| "no speed restrictions", "high speed approved" | `spd high`: only [the law](sweatbox.md#speed-limits) counts |
| "reduce to final approach speed", "maintain slowest practical speed", "maintain maximum forward speed" | `fas`, `slowest`, `fastest` |
| "expect ILS runway 28L", "expect vectors ILS 28L", "expect visual approach runway 28R" | `expect` |
| "cleared ILS runway 28L approach", "cleared visual approach runway 28R", "cancel approach clearance" | `app`, `visual`, `capp` |
| "4 miles from GERPA, turn left heading 250, maintain 3000 until established, cleared ILS runway 28L approach" | `ptac l 250 3000 ils 28l` |
| "join the localizer", "hold at LUMIX", "hold north of LUMIX as published" | `loc`, `hfix` |
| "return to the field", "return to the airport", "clear flight plan" | `return` |
| "runway 28L, line up and wait", "runway 28L, cleared for takeoff, turn left heading 180", "cancel takeoff clearance" | `pos`, `cto l 180`, `ctoc` |
| "runway 28L, cleared to land, hold short of runway 34", "go around, fly runway heading, climb and maintain 3000" | `cl 28l` and `lahso 34`, `ga rh 3000` |
| "number two, follow the Cessna on two mile final", "extend downwind, follow the 737", "you're number two behind EIN123", "number 2 following traffic on final" | `follow cessna final`, `follow 737`, `follow ein123`, `follow final` |
| "cleared touch and go", "make full stop", "make left traffic", "enter right downwind runway 28R", "extend your downwind", "turn base" | `tg`, `fs`, `mlt`, `erd 28r`, `ext`, `tb` |
| "runway 28L, taxi via A, B, hold short of runway 34", "cross runway 34", "hold position", "pushback approved, face west" | `taxi a b 28l hs 34`, `cross 34`, `hold`, `push 270` |
| "cross runway 34, hold short of taxiway B", "give way to EIN123", "behind EIN123, taxi via A", "after EIN123 has passed, taxi via A" | `cross 34` and `hs b`, `giveway ein123`, `giveway ein123 taxi a` |
| "squawk 4301 and ident", "contact tower 118.6" | `sqi 4301`, `contact` |

- Numbers can be words: `climb and maintain one zero thousand`, `turn left heading two seven zero`.
- What only tells something, such as `radar contact`, `roger` or "wind 270 at 15", is taken and changes nothing. What follows it is read
  like everything else: `radar contact 5 miles east of LUMIX, climb and maintain 5000`.
- `climb and maintain 350` and `descend and maintain 240` are flight levels. An aircraft that is above the altitude it is told to
  climb to descends to it, and the answer says so. The same goes for `descend`.
- `slow to 180` is a speed. `slow by 20` and `20 knots slower` are differences.
- When it can mean two things, you are asked, and nothing is done: `turn left 20` is a heading or a number of degrees,
  `maintain 250` a speed or a flight level. The same goes for a line with a part that is not clear.
- In front of all this, one instruction can wait: `at lumix, descend and maintain 5000`, `in 30 turn left heading 180`.
- `direct lumix, then direct banor` flies to one after the other. For something else after a fix, say it with `at`:
  `direct lumix; at lumix turn left heading 090`.

## At another airport

*New.* When a session has more than one airport, put the code of the airport in front of a place there, with a slash:
`egll/27r` is a runway, `@egll/a12` a stand, `egll/ils27r` an approach. If the session does not have that airport yet, the command waits until its
layout is there, a minute at most.

`add i l j egll/27r 12`, `add i l j @egll/a12`, `taxi egll/27l`, `cl egll/27r`, `app egll/ils27r`, `arrivals egll/27r 5`

- **Without a code** a place is at the airport that the aircraft belongs to. With `add`, `arrivals` and other commands for no aircraft it
  is at the airport that you are at: the one that you named last with `airport` or `center`.
- **Every aircraft belongs to one airport.** On the ground that is where it stands. In the air it is where the aircraft flies to, from
  40 miles on. All others belong to the airport nearest to them.
- **A code moves an aircraft in the air to that airport at once**: after `app egll/ils27r`, `cl` is a landing at EGLL. An aircraft on the
  ground stays where it is, so a place at another airport is refused.
- **Back to where it came from**: `return` alone is to the airport where the aircraft took off. `return egll` and `return egll/27r` are to EGLL.
- **Where no instructor works**, aircraft land by themselves and are deleted. You work at an airport from the moment you add an aircraft
  there. An aircraft that you clear at any other airport, for an approach or to taxi for example, waits for you there too.
- `ops egll`, `procs egll` and `topalt egll` are about that airport. A space instead of the slash is understood too: `cl egll 27r`.
- The code goes in front of runways, stands, taxiways, approaches and departures. A fix, a route and another aircraft have none.

## Adding aircraft

- **`add v|i s|m|l|h p|t|j|h RUNWAY MILES|@STAND|-BEARING MILES ALTITUDE|STAR|FIX [ALTITUDE] [TYPE] [rte ROUTE]`**: adds one aircraft. First come its
  rules, VFR or IFR. Then its weight: small (up to 12,500 lb), small+ (up to 41,000 lb), large (up to 300,000 lb) or
  heavy. Then its engine: piston, turboprop, jet or helicopter. Last comes where it is: so many miles out on the final
  of a runway, on a stand, or on a bearing from the airport (`-270 10 2500` is 10 miles west at 2500 feet). Without
  `TYPE` it gets a common type of that kind, and one of the airport's airlines that flies it. Light aircraft, business
  jets and everything VFR go by a registration. One on final lands by itself. One on a bearing flies towards the airport
  and waits to be told more. Example: `add i l j 28r 12`.
  - **On an arrival or at a fix**, with [navigation data](#navigation): `add i l j lumix2r.banor` begins at BANOR, where that
    transition of the arrival begins, and flies the arrival. `add i l j dub 9000 b738` begins over DUB at 9000 feet, and
    `add i l j lumix2r fl150 28l b738 via` also says the runway, and with `via` it descends with all the altitudes of the
    arrival. Without an altitude it gets one that fits the arrival.
  - **With a route**: `rte` and a route at the end, for any place. `add i l j @s1 b738 rte lumix1a lumix x7 dub` is a
    departure that has filed this, and `cto` lets it fly it. A route that ends at another airport makes that one its destination:
    `add i l j dub 9000 b738 rte dub x7 banor egll`.
  - **In the middle of a flight**: see [below](#in-the-middle-of-a-flight).
- **`arrivals RUNWAY|STAR|FIX COUNT [MILES] [MIX] [rte ROUTE]`** (*new*): adds a stream of up to 50 arrivals, 2 to 50 miles apart, or 5 if you
  do not say. It begins behind those who are on their way to that runway already. Slow ones get more room, so that nobody
  catches up.
  `MIX` is what they are drawn from: `jjt` gives two jets for each turboprop. Without it the length of the runway
  decides. Example: `arrivals 28r 6 5 jjt`.
  - **Along an arrival**, with [navigation data](#navigation): `arrivals lumix2r.banor 6 8` puts them one behind the other
    before the first fix of the arrival, 8 miles apart. An altitude, a runway and `via` can follow, as in `add`. A fix
    does as well: `arrivals dub 4 10 fl120`.
- **`departures COUNT [MIX]`** (*new*): puts up to 50 aircraft on free stands, where they fit and where their airline
  parks, ready to taxi. `MIX` is the same as in `arrivals`. With [navigation data](#navigation) those that fly IFR have
  one of the airport's departures in their route. Example: `departures 8 jjjt`.

### In the middle of a flight

*New.* For a center or an approach controller, aircraft can begin anywhere on a route. This needs [navigation data](#navigation).

- **The short way** is `add rte ROUTE`: `add rte egll lumix x7 dub lumix2r eidw`. The route is written as it is filed, with the
  airports at both ends, departure (SID), airways and arrival (STAR). The aircraft is there as if it had flown the whole way:
  - It has the altitude, speed and heading that it would have at that place: on its climb, at its cruise altitude, or on its
    descent with the limits of the arrival. It goes on by its flight plan, up and down by itself. What is behind it has been passed.
    On a departure it climbs on to its cruise altitude, as after `asfiled`: the [top altitude](#simulation) of the departure does not stop it.
  - Its cruise altitude and speed are those of the route: `n0450f350` at its beginning, or `lumix/n0450f350`. When a later fix has
    another one, that counts from there on. Without them, a jet cruises at FL340, a turboprop at FL160 and a piston at 6000 feet.
  - Its type, airline and callsign fit the route.
- **Where it begins** can stand in front of `rte`. Without it, an arrival begins 10 miles before the first fix of its STAR, or
  40 miles before its destination when there is no STAR. A departure begins where its SID ends. One that flies through
  begins where it comes within 120 miles of the session's airport.

| In front of `rte` | Where it begins |
|---|---|
| `add dub` | over that fix |
| `add dub-20` | 20 miles before it, along the route |
| `add dub+5` | 5 miles behind it |
| `add lumix2r-15` | 15 miles before the first fix of that arrival |
| `add eidw-60` | 60 miles before its destination, along the route |
| `add egll+40` | 40 miles behind the airport that it took off from |
| `add 40%` | with 40 percent of the way behind it |

- **More words** can follow in any order: an altitude (`fl240`, `9000`), a speed (`250kt`), a type, the landing runway, and `as`
  with a callsign: `add dub-20 fl240 b738 28l as ein123 rte ...`. With an altitude it keeps that one until you say
  otherwise, or goes down with the arrival after `via`. The usual three words for rules, weight and engine can stand in front:
  `add i h j dub-20 rte ...`.
- **Several on one route**, one behind the other: `arrivals [PLACE] COUNT [MILES] rte ROUTE`. `arrivals 4 8 rte ...` is four
  aircraft, 8 miles apart. The first one begins at the place. This is not only for arrivals: they can fly through as
  well. The other words of `add` can follow, and a `MIX`. `as ein123/a320,ryr45p/b738` gives the callsigns and types.
- **Room.** Nobody begins within 3 miles of another aircraft at about the same altitude. Where there is no room, the new one
  begins further back on its route, and the answer says so. A new stream gets in line behind the one that is there.

## On the ground

- **`taxi PATH [hs POINTS]`**: taxi along these taxiways and runways, one after the other. At the end there may be a
  departure runway, a stand with `@`, or nothing: then it stops where the last one ends. After `hs` come runways,
  taxiways and hold points to stop at on the way. Parked at a stand, it stays there, unless [`autodel`](#simulation) is on. Given on
  final, on the landing roll or while it leaves the runway, it taxies on without stopping when it is clear of the runway. Without
  taxi instructions by then, it stops there and waits for them. Example: `taxi k c d 27 hs 33l`.
  - **Before it has landed.** The landing has to be a full stop. A way that begins with a taxiway off the runway says where to
    leave it, as `exit` does, and is refused as that is. After `exit n6` it is the same with N6 at the beginning of the way and
    without it: `taxi n6 m @200t`, `taxi m @200t`. The last taxi instruction counts. It stays through a go-around. With
    another runway, a heading or a touch-and-go the aircraft forgets it, and the answer says so.
  - **The runway first**, as controllers say it: `taxi 28l b`, `runway 28L, taxi via B` and `taxi to runway 28L via B` are all `taxi b 28l`.
    Where the aircraft could just as well taxi along that runway to B, you are asked. `taxi via 28l b` is always along the runway.
  - **What you leave out, it finds.** `taxi 27` is enough, and so is `taxi @101`. When two names do not meet, it looks for
    a way between them, and the answer says which one it took. It does not mention `LINK5` and `EXIT2`: these are taxiways
    without a name in [an airport from X-Plane's data](sweatbox-files.md#airports-from-x-planes-data).
  - **Turning round.** It does that where it stands, off the edge of the taxiway if it has to. A large aircraft needs much room for
    it, and goes a longer way round on the taxiways instead if there is one.
  - **Runways.** It holds short of every runway on its way, each time it comes to one, also on taxiways that you named and on
    a way drawn with points. `cross 16` lets it go on, once. That can come at any time, and in the same line: `taxi m f b b7 28l, cross 16`.
    To cross the same runway twice, say it twice. Before the departure runway it waits for `pos` or `cto`.
  - **Points.** `53.42134/-6.27011`, latitude and longitude, is a point to taxi to, on a taxiway or not. Up to there it goes
    in a straight line. When the point is far behind its stand, it is pushed back a little and turns there. Points and
    names can be mixed: `taxi 53.42134/-6.27011 k 27`. It is for an aircraft that is stuck, and easiest with the mouse
    ([the window](client.md#control)).
- **`push [PATH] [facing DIRECTION] [pull forward PLACE]`**, also `pushback` (*new*): a tug pushes the aircraft back, tail first, and then
  it stands on a taxiway, ready for `taxi`. `push` alone is onto the nearest one that a tug can reach from the stand.
  - **`PATH`** is where the tail goes, as for `taxi`: taxiways one after the other, and points on them as `LAT/LON`. `push b f` goes over B
    onto F. It finds what is missing between two names. It ends soon after it is on the last taxiway, or exactly at the point.
  - **`facing DIRECTION`** says where the nose points at the end: `east`, `nw` or a heading, `095`. `tail west` says the same from the other
    end. The nose is along the taxiway then, whichever of its two ways is nearer.
  - **`pull forward PLACE`**: past that place, and then forward to it: `pull forward abeam 23` is beside stand 23. `PLACE` can be a point
    too, or a taxiway: `push m facing west, pull forward f` puts it on M, and then forward onto F.
  - It is pulled forward without being told, too, where it cannot stand like that otherwise: the tail goes past the place, and the nose
    comes back to it.
  - **As people say it.** These are the same: `push b facing west`, `push onto b, tail east`, `push back onto taxiway b, nose west`, and
    `push b 278`, as it was before.
  - **How a tug drives.** 3 knots backward and 5 forward, in curves that the nose wheel can make, and 5000 ft at most. It never goes onto a runway
    or over one, and never turns round on the way. It stops behind other aircraft, as taxiing ones do. What cannot be is refused, with the reason.
  - An aircraft that already stands on a taxiway goes straight back with `push` alone. `hold` stops the tug, and `res` lets it go on. Without
    `push`, `taxi` begins with it where a stand has no other way out.
  - `taxi` while it is pushed is for afterwards: the route begins where the push ends.
  Example: `push f facing east`.
- **`hold [short POINTS]`**, also `stop`: stop taxiing, right here. Example: `hold`.
  - **`hold short of 16`**, `hold short b`, `hold at e1` or [`hs 16`](#taking-off): it keeps its route, goes on, and stops before that runway,
    taxiway or hold point. `res` or `cross 16` lets it go on. It is refused, and nothing changes, when that is not on its way, when it is past
    it, or when it is too late to stop there.
  - **`hold short` alone**: before the next runway on its way. Without one it stops right here. The answer says which.
  - While it is pushed back or rolls out after its landing, this is about the taxi route that comes after it. `exit c, hold short of 28r`:
    it leaves the runway along C, and goes on along it up to that line.
- **`res`**: go on after `hold`, or cross what it holds short of, a runway too. For the departure runway use `pos` or `cto`.
  Example: `res`.
- **`cross RUNWAY|TAXIWAY|HOLD`**: cross what it holds short of: a runway, a taxiway or a hold point of the airport file.
  Given before it is there, it does not stop at all: while it taxies, while it is pushed back, and on final too, when it has taxi
  instructions for later. It counts for the next time it comes to that runway, and for the route that it has now. With a new
  route it holds short again, unless it is past the line already.
  Example: `cross 27`.
- **`nostop`**, also `nohold`: after landing, do not stop clear of the runway, but taxi on. `taxi` on the landing roll
  does that by itself, so this is needed only for a session saved by an older server. Example: `nostop`.
- **`giveway CALLSIGN [COMMAND]`**, also `gw`, `yield`, `behind` (*new*): keep its route, and let that aircraft go first where their ways
  meet, also when it comes from the side. Then it goes on by itself. Until then it says *Waiting for EIN123*.
  - The callsign can be short: `giveway 123`, if only one aircraft of the session has that in it.
  - **With a taxi route or a push back:** `behind ein123 taxi b 28l`, `give way to EIN123, pushback approved`.
  - It is refused when the two ways do not meet, when the other one is not taxiing, or when it is too late to stop. With a taxi
    route or a push back behind the callsign it does that all the same when the ways do not meet, and says so.
  - Nobody waits for ever. When the other one gets another route, is deleted, or waits for this one itself, it goes on and tells you. When
    the other one stands still, you are told after a minute and a half. `res` ends the waiting, and so does another `taxi`.
  Example: `giveway ein123`.
- **`follow CALLSIGN [COMMAND]`** (*new*): the same, and it stays behind that aircraft for as long as both go the same way.
  In the circuit it is about the landing: [behind another aircraft](#behind-another-aircraft).
  Example: `follow ein123`.
- **`pass`** (*new*): taxi on past the aircraft in the way, as if it were not there. Aircraft wait behind others by
  themselves ([`spacing`](#simulation)). Two that meet nose to nose say so, and one of them needs this or another way.
  Example: `pass`.
- **`tspd [KNOTS|normal]`** (*new*): the aircraft taxies at most that fast, 5 to 40 kt, at once or after it has landed.
  Its own speed counts, also when [`taxispeed`](#simulation) says something else. It still slows down for turns and stands.
  `normal`: as the others. Without a speed it says what is set. Example: `tspd 15`.

## Taking off

These work at any time from taxiing on. The aircraft remembers them.

- **`pos`**, also `ph`, `luaw`: line up on the runway and wait. It also takes a takeoff clearance back. Example: `pos`.
- **`hs [POINTS]`**: takes `pos` or `cto` back, and it holds short after all. Refused when it is past the line. With a runway or taxiway it is
  [`hold short`](#on-the-ground) of that, also of a runway that you let it cross before. Example: `hs 16`.
- **`cto [[l|r] HEADING|rh]`**: cleared for takeoff. It climbs to the airport's initial climb altitude, or to the
  [top altitude](#simulation) of the departure in its route, unless you give it another one: `cvia ALTITUDE`
  before, or `cm` from the takeoff roll on. It flies the runway's heading,
  or turns to this one, the shorter way or to the side that you name. Nobody turns before the far end of the runway, or lower than 400 feet above
  the ground. `cm`, `spd` and `fh` can come during the takeoff roll. With
  [navigation data](#navigation) and a departure in its route, it flies that departure, with the altitudes of it. When the
  departure is not for this runway, it takes the one that is and leads to the same fix, and the answer says so. `rh`
  (runway heading) or a heading means: not the departure.
  Example: `cto 140`.
- **`ctomlt`**: cleared for takeoff, then left closed traffic. It makes a full stop after one time round, unless told
  `tg`, `sg` or `la`. Example: `ctomlt`.
- **`ctomrt`**: the same with right closed traffic. Example: `ctomrt`.
- **`ctopp [HEADING]`**: a helicopter takes off from where it is, then flies this heading, or the way it stands.
  Example: `ctopp 250`.
- **`ctoc`**, also `cancel`, `can`: cancels the takeoff clearance. On the takeoff roll it stops on the runway, unless it
  is too fast already. Example: `ctoc`.

## In the air

- **`fh HEADING`**: fly this heading, turning the shorter way. The commands of this group that give it another
  way, all but `orbit`, take an aircraft out of the pattern or off its final. `fh rh` is the heading of the runway that it has
  taken off from. Example: `fh 120`.
- **`tl HEADING|FIX`**: turn left to it, however far that is. With a fix: turn left, and direct to the fix. Example: `tl 060`.
- **`tr HEADING|FIX`**: turn right to it, however far that is. Example: `tr 060`.
- **`fph`**, also `fch`: fly the present heading. It stops a turn. Example: `fph`.
- **`cm ALTITUDE [by|in|now] [FIX|MILES]`**, also `dm`: climb or descend, and stay there. To climb, an aircraft on final
  leaves it, on the runway's heading. The altitudes of a departure or arrival that are in between do not count any more: for
  those there are `cvia` and `dvia`. `now`, `by` and `in` say how soon: `cm 6000 now` is as fast as it can, `cm 6000 by dub`
  is there when it passes DUB, `cm 6000 in 20` within 20 miles, `cm 6000 in 5 min` in five minutes. Example: `cm 14000`.
- **`spd KNOTS|+20|-20|high [until FIX|MILES]`**, also `ds`, `is`, `slow`, `sl`, `speed`: fly this [indicated airspeed](sweatbox.md#speeds), faster or slower. What the
  type cannot do is answered with the nearest it can. On final a jet keeps it until 5 miles out, others until 2.5.
  `spd 250+` is 250 or more, `spd 210-` 210 or less, and `spd +20` or `spd -20` so much more or less than now. `spd present`
  keeps what it flies. `spd 180 until 5` ends 5 miles before the runway, and `until dub` at that fix. `spd normal` is `rns`.
  Faster than [the law allows](sweatbox.md#speed-limits) it does not fly: it keeps the highest legal speed, the answer says which and why,
  and the speed that you gave counts again where it is legal. `spd high` is "no speed restrictions": the speed that you gave, the published
  limits, the usual 250 knots below 10,000 feet and every limit that a controller may lift do not count any more, until you give another
  speed or `rns`. Where a controller may not lift the limit it is refused, with the reason.
  A speed ends with the clearance for an approach (`app`, `ptac`, `visual`) and with `dvia`, as the FAA has it, and the answer says
  so. It stays when it has an `until`, or when it is given in the same line: `spd 180; app 28l`. In the pattern it slows down for base and final, whatever it was told. Example: `spd 250`.
- **`dct FIX|RUNWAY|@STAND|LAT LON [COURSE|onc|only]`**, also `direct`, `proceed` (*new*): fly straight to a fix, and then on
  along [its flight plan](#follow-the-flight-plan-and-back-onto-it). `dct dub 280` joins the course 280 to DUB, `dct dub lumix`
  names several fixes, one after the other, and with `dct dub only` nothing comes after DUB. The airport of the session is its
  destination then: it flies there and holds over it until you clear it. A runway is its threshold, a
  stand and coordinates are as they are, and from there it flies on, on the same heading: these need no navigation data.
  Too close beside the point to turn to it, it flies on a little first. Example: `dct dub`.
- **`orbit l|r`** (*new*): circle to the left or right until told something else. Example: `orbit l`.
- **`land [@STAND]`**: a helicopter lands ahead of where it is, or on a stand. From high above, it circles down.
  Example: `land @helipad`.
- **`tld DEGREES`** (*new*): turn left by so many degrees. Example: `tld 30`.
- **`trd DEGREES`** (*new*): the same to the right. Example: `trd 20`.
- **`level`** (*new*): stop the climb or descent now, and stay at this altitude. Example: `level`.
- **`exp [through] [ALTITUDE]`**, also `expedite` (*new*): climb or descend as fast as it can. Without `ALTITUDE` to the one it was
  given. `exp through 6000` is fast through 6000, and on to the altitude that it was given. Example: `exp fl120`.
- **`rate FPM|normal|fast`** (*new*): climb or descend with so many feet a minute. Example: `rate 1500`.
- **`pd ALTITUDE`** (*new*): descend at the pilot's discretion: it stays high as long as its way allows. Example: `pd 8000`.
- **`block ALTITUDE ALTITUDE`** (*new*): stay between two altitudes. From outside it goes to the nearer one.
  Example: `block fl180 fl200`.
- **`mach MACH|off`** (*new*): fly this Mach number, `.78`, `0.78` or `78`. Only for jets. Example: `mach .78`.
- **`rns`**, also `norm` (*new*): resume normal speed. Published limits and the usual 250 knots below 10,000 feet count
  again. Example: `rns`.
- **`slowest`**, also `smin` (*new*): as slowly as it can without flaps for landing. Example: `slowest`.
- **`fastest`**, also `smax` (*new*): as fast as it can. Example: `fastest`.
- **`fas`**, also `rfas` (*new*): slow down to the speed it has on final. Example: `fas`.

## Navigation

Aircraft can fly by fixes, airways, departures (SIDs), arrivals (STARs) and approaches, as with a flight management
computer. For that the session needs [navigation data](sweatbox.md#navigation-data), which openfsd does not have and never
fetches: you import it from files of your own. Without it these commands say so, and everything else works as before.

- `FIX` is a fix, a VOR or an NDB: `lumix`, `dub`. It can also be a place from one, by radial and miles (`dub280012` is 12
  miles from DUB on its radial 280), coordinates (`5325n00616w`) or a runway (`28l`). Of several with the same name it is
  the one in its flight plan, or else the nearest.
- `SID` and `STAR` can have a transition: `banor2r.lumix`, `lumix.banor2r` and `banor2r lumix` are the same.
- What an aircraft flies now is in its status, and what comes next beside it. `info` lists the commands that wait.

### Follow the flight plan, and back onto it

An aircraft with a filed route follows it by itself: after a plain `cto`, when it is added with a route or by a scenario, and
when you give it a new one with `fp`. The answer to `fp` says that the new route is taken. It flies the whole plan, also to
another airport: there it lands by itself, is deleted, and a notice says so. At an airport where you work it waits for you to clear
it for an approach.

A heading, the traffic circuit and a hold interrupt the plan, and it keeps it. The status says where it would go back:
`Heading 120, then BANOR when told`. It flies all that is left of its plan, from the first fix
that it has not passed. If that needs a sharp turn, or leads it past a part of the route twice, it goes on at a later fix. It does so
only when that leaves out fewer miles than the way to the first one and back. To begin at another fix, name it: `rejoin banor`.
To send it back:

| Say | It does |
|---|---|
| `on course`, `resume own navigation`, `rejoin` | goes back onto its route, ahead of where it is |
| `rejoin banor` | the same, at BANOR |
| `dct lumix` | LUMIX, and from there on along its route. When LUMIX is not on the route, the answer says where it is back on it: `Then on course again at BANOR.` That fix lies ahead for an aircraft that comes over LUMIX. |
| `proceed dct lumix, proceed on course` | the same, as it is said on the radio. Also `dct lumix on course` and `dct lumix onc` |
| `dct lumix then banor` | LUMIX, BANOR, and on from there |
| `dct lumix sokra banor` | several fixes, then on |
| `dct lumix only` | LUMIX, and then on the same heading until you say more |
| `cleared as filed`, `asfiled` | everything to the pilot: the route it has filed, with all altitudes and speeds |

`resume` alone belongs to [saved sessions](#files). `resume nav` and the like are for an aircraft only when one is selected or
named in front: `EIN123, resume own navigation`.

### The IFR clearance

One command gives the whole clearance, on the stand, while it taxis or later in the air. In the window it is
[a form](client.md#the-ifr-clearance). All parts can be left out, and may stand in any order; what is left out stays as it is filed or
published, or as it was cleared before.

- **`clr [sid SID] [cvia|cm ALTITUDE] [sq CODE] [MORE]`**, also `clearance` (*new*): give the IFR clearance. All of it is checked first:
  when one part cannot be, nothing is changed, and the answer says which part and why. Else it answers with what the pilot reads back.
  Given again, it changes only the parts that it names: `clr cm 5000`. `clr` alone shows the clearance, `clr off` takes it back.
  Example: `clr sid lumix1a cvia 10000 sq 4321`.

| Part | What it is |
|---|---|
| `sid lumix1a`, `sid lumix1a.banor` | the departure, with a transition. It has to be one for the runway that the clearance names, or that the aircraft taxies to. While nobody has named one, it plans to depart from a runway of this SID |
| `vectors`, `rh`, `hdg 270 [left\|right]` | radar vectors, runway heading or a heading, instead of a SID: it flies that until you give it another heading |
| `direct lumix`, `own` | without a SID straight to a fix of its route, or on its own along the route |
| `rwy 28r` | the departure runway |
| `rte lumix x7 banor filed` | another route up to BANOR, then as filed. Without `filed` it is all of the route, and has to be the last part |
| `filed` | the route as filed |
| `cvia` | climb via SID, to its top altitude |
| `cvia 10000` | climb via SID except maintain 10000, or via SID to 10000 |
| `cm 5000` | climb and maintain 5000 |
| `unr 10000` | climb unrestricted to 10000 |
| `xalt [FIX ...]`, `xspd [FIX ...]` | the altitude or the speed restrictions of the SID are cancelled, all of them or at these fixes |
| `expect fl350 10` | expect FL350 ten minutes after departure |
| `sq 4321` | the squawk code, which it sets at once. `4321` alone will do |
| `freq 124.3` | the departure frequency: `contact` without a frequency changes to it |
| `to lumix [efc 1432]` | cleared as far as LUMIX: it holds there, until 1432 UTC when a time is given. `to eidw` or `to off`: to its destination. An aircraft without a destination, such as a departure that you have just added, gets the airport as its destination |

What it does with the altitude, from the take-off on or at once when it is in the air:

| Clearance | Altitude restrictions of the SID | Speed restrictions of the SID | It climbs to |
|---|---|---|---|
| `cvia` | hold | hold | the top altitude of the SID, see `topalt` |
| `cvia 10000`, above the top altitude | hold on the way. The altitude at which the path of the SID ends is its top altitude, and does not | hold | 10000, without a stop at the top altitude |
| `cvia 4000`, below it | hold up to 4000. Those above wait until it is cleared higher | hold | 4000 |
| `cm 5000` | cancelled | hold | 5000, straight |
| `unr 10000` | cancelled | cancelled | 10000, straight |

It follows the track of the SID with all of them. What the law says about speeds holds always. "Expect" changes nothing: it is for a
pilot whose radio fails.

Altitudes are read as people write them everywhere: `5000`, `050`, `A050`, `FL80`, and in metres `900m` or `S0900`, which are flown to the
next hundred feet.

It can also be said as on the radio, in the words and the order of the FAA or of ICAO: `EIN123, cleared to Shannon airport, LUMIX one
alfa departure, flight planned route, climb via SID to flight level eight zero, squawk 4321`. "Climb to 5000" cancels the altitudes of
a SID in the United States, Canada and the United Kingdom, and leaves them elsewhere. A city's name needs "airport" behind it when it could be a fix.
`cm`, `cvia`, `sq`, `sid`, `rte` and `rwy` keep the clearance in step, and `asfiled` on the ground is one, too.

### Commands for the route

- **`rte [ROUTE]`**, also `route`, `reroute` (*new*): fly another route from here on: fixes, airways, a departure and an
  arrival, as in a flight plan. It joins the route ahead of it, and the answer says where when that is not the first fix; to fly to
  the first one: `dct`. What the data does not have is left out, and the answer names it. An airport at its end is the new
  destination, and nothing of the way to the old one stays. The airport alone is enough: `rte eidw`. Without `ROUTE`: show
  the one it has.
  Example: `rte lumix x7 dub`.
- **`then [after FIX] ROUTE`** (*new*): more of the route behind the fix it flies to, or after another one. A second `then`
  goes on behind the first. When its last fix is in the flight plan, what was in between falls away. An airport at the end is its
  new destination, as with `rte`.
  Example: `then x7 banor`.
- **`via AIRWAY FIX`** (*new*): then along an airway to this fix. The last fix before has to be on the airway: `dct dub`,
  then `via x7 banor`. Example: `via x7 banor`.
- **`asfiled`** (*new*): everything to the pilot: the route it has filed, not one that you gave it since, with its altitudes
  and speeds. What you said about heading, altitude and speed is over. On the ground: its departure, and then the level it has
  filed. With this the climb does not end at the top altitude of the departure. Also `as filed`, `cleared as filed`. Example: `asfiled`.
- **`return [RUNWAY|APPROACH] [FIX] [at ALTITUDE]`**, also `rtb` (*new*): give up its route and come back to the airport where it took off,
  wherever it was to go. One that was added in the air comes to the airport it belongs to. It flies to where the approach begins, at an altitude that suits that place, and holds there until `app`. The
  answer says which approach, where it waits and how high. Without `RUNWAY` it is the [active runway](sweatbox.md#the-active-runway),
  or one beside it: the one that others are landing on, or that it has taken off from. Also in words: `return to the field`, `return to the airport`, `clear flight plan`.
  Example: `return 28l`.
  - On its takeoff roll and right after it, it takes off and climbs first, and the answer says so. To stop it on the runway: `ctoc`.
    What you say before it turns back counts: with `cm 5000` it holds at 5000, `app` clears it for that approach, and with a
    heading, a fix or a route it flies that and does not return.
  - VFR aircraft and helicopters go to the downwind and land. With an approach they do as the others: `return ils28l`.
  - In the traffic circuit, on final or cleared for an approach here it comes already, and the answer says that. With another
    runway it changes to that one.
  - Without navigation data it flies back, holds over the airport, and lands with `app 28l`.
- **`rejoin [FIX]`**, also `oncourse`, `onc`, `own`, `ron`, `lnav` (*new*): its own navigation again: back onto its flight plan,
  ahead of where it is, or at `FIX`. Also in words: `on course`, `proceed on course`, `resume own navigation`, `resume nav`,
  `resume flight plan`. An aircraft that never had a plan takes the route it has filed. Example: `rejoin lumix`.
- **`int FIX COURSE [in|out]`**, also `intercept` (*new*): keep this heading until it meets the course 280 to DUB, and then
  follow it: `fh 310`, then `int dub 280`. With `out` it is the course away from the fix. Example: `int dub 280`.
- **`radial FIX RADIAL [in|out]`**, also `jrad` (*new*): the same with a radial, which always counts away from the fix. Without
  `in` or `out` it takes the way that fits its heading, and the answer says which. Example: `radial dub 100 out`.
- **`offset l|r|off [MILES]`** (*new*): fly beside its route, up to 20 miles to the left or right. `offset off` brings it back
  onto it. It ends by itself before an approach. Example: `offset r 5`.
- **`arc FIX MILES l|r [until RADIAL]`** (*new*): fly a DME arc around a fix, turning left or right, until a radial or
  until told otherwise. Example: `arc dub 12 l until 190`.
- **`depart FIX HEADING`** (*new*): fly to the fix, and from there a heading, until told otherwise. Example: `depart dub 280`.
- **`skipfix FIX`** (*new*): leave a fix out of its flight plan, and a hold there with it. Example: `skipfix lumix`.
- **`sid SID [RUNWAY]`** (*new*): fly this departure. On the ground it is the one that `cto` uses.
  Example: `sid lumix1a.tevka 28l`.
- **`star STAR [RUNWAY]`** (*new*): fly this arrival. In the air it goes direct to its first fix, or joins it where it is.
  Example: `star banor2r.lumix 28l`.
- **`rwy RUNWAY [left|right]`** (*new*): another runway for the landing, or for the takeoff while it is on the ground. The part of the
  procedures that is for the runway changes with it. An aircraft in the traffic circuit changes to
  [the circuit of that runway](#another-runway-in-the-circuit). Example: `rwy 28r`.
- **`procs [sid|star|app] [RUNWAY]`**, also `procedures` (*new*): the procedures of the airport, with their transitions.
  This and `chart` answer at once, not with `in` or `at`. Example: `procs star 28l`.
- **`chart SID|STAR|APPROACH`** (*new*): the legs of one of them, with courses, altitudes and speeds. A transition behind the name
  shows that part alone, as `procs` lists them: `chart i28l lumix`. Example: `chart ils28l`.
- **`cvia [ALTITUDE]`** (*new*): climb via its departure, with all the altitudes and speeds of it. `ALTITUDE` is where the
  climb ends. Without it the climb ends at the [top altitude](#simulation) of the departure. If it has none: before
  take-off at the airport's initial climb altitude, in the air at the highest altitude of the departure that is still ahead. The name of its departure can stand in front. With another name it is refused.
  Example: `cvia fl120`.
- **`dvia [ALTITUDE]`** (*new*): descend via its arrival in the same way. With `cm` alone an aircraft goes down to that
  altitude and no lower. Example: `dvia 3000`.
- **`cfix FIX [at|above|below] ALTITUDE [KNOTS]`** (*new*): cross a fix at an altitude, and at a speed. More ways to say it:
  `cfix lumix 5000+` (or above), `cfix lumix 5000-` (or below), `cfix 10nm before lumix 4000`, `cfix lumix 250kt` (only
  the speed), `cfix lumix 14:35z` or `12min` (to be there at that time). `cross` does the same in the air. In the same line as
  `cm` both count: `cross lumix at or above 9000, descend and maintain 5000`.
  Example: `cfix lumix above fl100 250`.
- **`xalt [FIX]`** (*new*): cancel the altitude limits of a fix, or all that are ahead. Example: `xalt lumix`.
- **`xspd [FIX]`** (*new*): cancel the speed limits of a fix. Without `FIX` all that are ahead, and the speed that you gave. The usual
  250 knots below 10,000 feet still count: `spd high` ends them too, where the law allows it. Example: `xspd`.
- **`hfix FIX [published|INBOUND] [l|r] [MINUTES|MILESnm]`** (*new*): hold at a fix. `hfix dub` holds as it is published
  there. Otherwise say the inbound course, the turns, and the length of the legs: `1`, `1.5min` or `5nm`. Also `hfix north of
  dub`, and `hold dub` in the air. It flies the hold as the FAA's rules say (AIM 5-3-8), and finds by itself how to enter it:
  direct, or one minute out for a parallel or teardrop entry. From there it turns back onto the inbound course, or right to the fix
  when there is no room for that, as for a fast aircraft high up. Without `MINUTES` or `MILES` the way in takes one minute, above
  14,000 feet one and a half. Miles count from the fix. When an approach begins with a hold, once round is enough. An aircraft that
  comes back over the fix more than 30 degrees off the course flies one more round and says so (AIM 5-4-9). It holds with 200 knots at
  most up to 6000 feet, 230 up to 14,000 and 265 above, or less if that is published, and slows down three minutes before the fix. Example: `hfix dub 280 l 1`.
- **`hhere [l|r]`**, also `hpp` (*new*): hold where it is now, to the right if you do not say. Example: `hhere r`.
- **`xhold [FIX]`** (*new*): leave the hold: it flies to the fix once more and then on along its route. `dct` and `fh` leave it at
  once. For a hold that is still ahead: do not hold there. It still flies over the fix; `skipfix` leaves out both. Without `FIX` it is
  the hold that comes first. Example: `xhold`.
- **`efc TIME|off`** (*new*): leave the hold by itself, in so many minutes, or at a time in UTC (`1435z`). Example: `efc 10`.
- **`fix FIX`** (*new*): what a fix is, and its bearing and distance from the aircraft or the airport. Example: `fix dub`.
- **`where`** (*new*): where the aircraft is, by miles and radial from the nearest navigation aid, its next fix, and how far it is to its
  [top of descent](sweatbox.md#top-of-descent). This one
  works without navigation data as well. Example: `where`.
- **`at FIX|ALTITUDE|MILESnm|TIME COMMAND`** (*new*): give a command later. `at dub fh 120` when it passes DUB, `at 5000 spd 210`
  when it passes 5000 feet, `at 10nm cm 3000` 10 miles from the airport, `at 10nm from dub cm 3000` from a fix, `at 5min fh 90`
  or `at 1435z fh 90` at a time, `at established spd 160` once it is on final. Up to 20 can wait for one aircraft. All but
  those with fixes work without navigation data. Example: `at dub fh 120`.
- **`atx`** (*new*): forget all commands that wait for this aircraft, also those of `in`. Example: `atx`.
- **`report FIX|ALTITUDE|MILESnm`** (*new*): the pilot reports to you when it passes a fix or an altitude, is so many miles
  away, or is `established`. This comes also with `reports off`. Example: `report dub`.

## Approaches

- An approach is named as on the radio or as on a chart: `ils28l`, `ils 28l`, `28l ils`, `rnav z 28l`, `vor 34`. `28l` alone
  is the best that the runway has: ILS, then RNAV, then the others. The answer says which one it took and where it begins.
- Without [navigation data](#navigation), and for VFR, `app` and `visual` still bring an aircraft to the final of any runway.

- **`app [RUNWAY|APPROACH] [FIX|vectors|straight]`** (*new*): cleared approach, and then it lands. Without a second word it
  begins at the initial fix that fits its way best. `FIX` names another one. `vectors` means from its heading: it keeps the
  heading until it meets the final, as after radar vectors, and its altitude until the glide path. `straight` leaves out a
  turn around on the way. Alone, `app` clears the approach it expects, and without one that of the [active runway](sweatbox.md#the-active-runway). On its departure, or on the way to a fix that leads away,
  it turns to the approach at once. When its heading does not lead to the final with `vectors`, the answer says so. Without navigation data it is always the way with
  `vectors`, and a heading that does not lead to the final is answered with that, and it turns there at once.
  Example: `app 28r`.
- **`expect [visual] RUNWAY|APPROACH [FIX|vectors]`**, also `eapp` (*new*): expect an approach. It flies the way to it, but goes no
  lower than it was told, until `app`. With `vectors` or `visual` it is only news: it stays on its way, and a later `app` or
  `visual` alone is for that one. Before the departure it is an approach at the destination, which has to be in the flight plan. It stays
  when the route, the SID or the arrival changes, until you name another approach, another runway to land on or another destination.
  Example: `expect ils28l`.
- **`ptac HEADING [ALTITUDE] RUNWAY|APPROACH`** (*new*): turn, altitude and approach clearance in one, for the last vector.
  `ptac l 250` turns left. Without `ALTITUDE` it keeps the one it has. Example: `ptac 250 3000 ils28l`.
- **`loc [RUNWAY]`**, also `jloc` (*new*): join the localizer from this heading, and keep the altitude. `app` then clears the
  rest. Without `RUNWAY` it is the one that it expects, else the [active runway](sweatbox.md#the-active-runway). Example: `loc 28l`.
- **`visual [RUNWAY] [behind CALLSIGN]`**, also `cva` (*new*): cleared visual approach, by its own way. Without `RUNWAY` to the one
  it expects, else to the [active runway](sweatbox.md#the-active-runway). With `behind` it waits on its heading until there is room behind that aircraft. Example: `visual 28l behind ein123`.
- **`circle RUNWAY`** (*new*): fly the approach it has, then circle to land on this runway. Example: `circle 34`.
- **`sidestep RUNWAY`** (*new*): change to the runway beside, and land there, also on the final until 1.6 miles before the runway.
  Example: `sidestep 28r`.
- **`capp`** (*new*): cancel the approach clearance. It keeps its way and its altitude. Example: `capp`.
- **`missed`** (*new*): go around, and fly the missed approach as it is published. Example: `missed`.

## Traffic circuit and landing

Downwind is flown one pattern size beside the runway, at the airport's pattern altitude, and the final is that long.
Jets fly wider, because they cannot turn that tightly. Without `RUNWAY` it is the [active runway](sweatbox.md#the-active-runway).

- **`elc [RUNWAY]`**: enter the left crosswind of this runway. It works from anywhere: it flies there, joins the pattern
  and lands. Example: `elc 28l`.
- **`eld [RUNWAY]`**: enter the left downwind. Example: `eld 28l`.
- **`elb [RUNWAY]`**: enter the left base. Example: `elb 28l`.
- **`erc [RUNWAY]`**: enter the right crosswind. Example: `erc 28r`.
- **`erd [RUNWAY]`**: enter the right downwind. Example: `erd 28r`.
- **`erb [RUNWAY]`**: enter the right base. Example: `erb 28r`.
- **`ef [RUNWAY]`**: enter the final. Example: `ef 28r`.
- **`mlt`**: make left traffic. Given while taxiing, taking off, on the upwind or on final, for what comes after.
  Example: `mlt`.
- **`mrt`**: the same to the right. Example: `mrt`.
- **`fs`**: make a full stop landing. That is what everybody does who was not told otherwise. Example: `fs`.
- **`tg`**: make touch and goes, round after round, until told otherwise. Example: `tg`.
- **`sg [SECONDS]`**: make stop and goes: stop on the runway for this long, at most 3600 seconds, or until `go`. Without
  `SECONDS` it always waits for `go`. Example: `sg 15`.
- **`la`**: make low approaches, 200 feet above the runway. Example: `la`.
- **`go`**: take off again after stopping on the runway. Example: `go`.
- **`ga [[l|r] HEADING ALTITUDE]`**: go around: climb to pattern altitude and fly the pattern back to final. On an approach by
  [navigation data](#approaches) it flies the missed approach as published. `ga 180 3000` is a heading and an altitude for
  after that, `ga l 180 3000` turns left to it, and `ga rh 3000` is the runway heading. Example: `ga`.
- **`ext`**: extend the upwind, crosswind or downwind until told to turn. `ext downwind` is refused on another leg. Example: `ext`.
- **`tc`**, also `tcn`: turn crosswind now, from the upwind. Example: `tc`.
- **`td`**, also `tdn`: turn downwind now, from the crosswind. Example: `td`.
- **`tb`**, also `tbn`: turn base now, from the downwind. It has to be past the threshold. Example: `tb`.
- **`msa`**: make a short approach: abeam the threshold it turns in one tight turn to a very short final. Given on any leg before the
  final, also on the way into the circuit, for this round. Example: `msa`.
- **`mna`**: make a normal approach after all. Example: `mna`.
- **`ps MILES`**: pattern size for this aircraft, 0.5 to 20. Example: `ps 1.5`.
- **`ml3`**, also `ml360`: make a left 360, then go on as before. Not below 300 feet above the ground. Example: `ml3`.
- **`mr3`**, also `mr360`: the same to the right. Example: `mr3`.
- **`m2 [l|r]`**, also `m270`: turn to the next leg the long way round, by a 270, to make room. That is a turn away from the
  runway: with the other side it is refused. Example: `m2`.
- **`no270`**: takes `m2` back. Example: `no270`.
- **`mls [COUNT]`**, also `sturn`, `sturns`: make this many S-turns on final, 1 to 20, the first to the left. Without
  `COUNT` it makes one. Refused when there is not enough of the final left. Example: `mls 3`.
- **`mrs [COUNT]`**: the same, the first to the right. Example: `mrs`.
- **`cl [RUNWAY|off]`** (*new*): cleared to land. The list says so until it has landed, goes around or gets another approach. An
  aircraft on final that is not cleared counts as waiting for you, and its status says `not cleared to land`. `tg`, `sg` and `la` on
  final clear it too. Aircraft land without a clearance as well. With a runway that it does not come in to, it is refused.
  `cl off` takes it back. Example: `cl 28l`.
- **`lahso RUNWAY`**: land and hold short of this crossing runway. Refused when it cannot stop in time. Then `cross` or
  `res`. Example: `lahso 34`.
- **`el`**: leave the runway to the left after landing. Otherwise the airport file says which side. When there is no
  taxiway on that side, it takes the other. Example: `el`.
- **`er`**: leave the runway to the right. Example: `er`.
- **`exit TAXIWAY [l|r]`**, also `vacate` (*new*): leave the runway at that taxiway: on final, on the landing roll, or
  where it has stopped on the runway. It brakes harder or rolls on, as needed. `l` or `r` says to which side, for a taxiway
  that crosses the runway. It answers which taxiways it can take if this one does not lead off the runway, or is too close
  to slow down for it. If it cannot make it after all, it takes the next one, and the pilot says so. When that taxiway leads
  over another runway before it is clear of this one, it holds short of that. By itself it takes such a taxiway only when there is no
  other. The landing becomes a full stop. The last one of `el`, `er` and `exit` counts, and a `taxi` that begins with another way off the runway.
  Example: `exit e6`.

### Another runway in the circuit

`rwy 28r` takes an aircraft from the circuit of its runway into that of 28R, on any leg. It keeps on making touch and goes, or whatever it was
told. Controllers say "change to runway 28R, make right traffic", and that is understood, too.

- **The side.** `rwy 28r right` makes right traffic. When you name no side, it is the side away from the runway that it had: from 28L to 28R it
  is the right one, so that the two circuits stay apart. For a runway in another direction it is the shorter way.
- **The way.** From upwind it goes on to the crosswind of the new runway. From crosswind and downwind it goes to the new downwind, over the middle of the
  runway when that is on the other side. On base and final it goes over to the final of a runway beside its own. When there is no
  room left for that, it climbs back to a new downwind.
- **On a low final** it is refused for a runway in another direction: say `ga` first.
- A clearance to land was for the other runway. It is needed again.
- `rwy 28l right`, with the runway that it has, only changes the side.

### Behind another aircraft

`follow ein123` tells an aircraft in the circuit, or on its way into it, to land behind EIN123. It stays in the circuit. On downwind it goes
on until the other one has turned onto its base or final and there is room behind it. Then it turns base by itself. It is slower, too, where that
helps. Its status says *Right downwind 28L, follows EIN123*.

- **Room.** Behind a heavy aircraft it is 4 miles, or 5 for a lighter one. Between two small ones it is 1.5 miles, and 3 otherwise.
- **Whom.** The other one can be on an approach, on its final or base, or ahead in the circuit, for the same runway or for one whose
  final or pavement crosses. It has to be within 15 miles. Only one aircraft can follow another: the third follows the second.
- **Without the callsign** when nobody else can be meant: `follow` alone, by its type or its maker, and by where it is: `follow a320`,
  `follow 737`, `follow cessna`, `follow cessna final`. The answer says whom it follows. When it can be several, you are asked.
- **It is refused,** and you are told why, when the other one does not come in to land, uses a runway that has nothing to do with its own, is
  behind it or is on the ground. On base and final it is taken only if there is enough room already.
- **It ends** when the other one has landed. When that one goes around, is sent elsewhere or is deleted, this one tells you, and
  turns base as soon as it can. `tb`, `ext`, `msa`, `ga`, a heading and a new way into the circuit end it too. `follow` itself ends `ext` and `msa`.
  After "extend downwind, follow the 737, I'll call your base" it only extends, until you say `tb`.
- **Nobody flies away.** 4 miles past its usual turn to base, or 7 for a type that is not small, it tells you that it is far out, and is among those
  that wait for you. When you say nothing, it turns base by itself at three times that distance.
- On final it does not go around by itself when the other one ahead circles or becomes very slow. That is for you to say.

## Transponder and radio

- **`sq CODE`**: squawk this code. Example: `sq 3401`.
- **`sqi CODE`**: squawk this code and ident. Example: `sqi 4306`.
- **`id`**: squawk ident. Example: `id`.
- **`sn`**: squawk normal (mode C). Example: `sn`.
- **`ss`**: squawk standby. Example: `ss`.
- **`contact WHO|FREQUENCY`**, also `monitor` (*new*): who the pilot talks to from now on. It is a note for you, and `say` uses the
  frequency. Example: `contact tower 118.6`.
- **`say [FREQUENCY] TEXT`** (*new*): the pilot says this in text. [Without a frequency](sweatbox.md#commands) it goes
  to the one of `contact`, or where a controller called last. Everything to the end of the line is text, also a `;`. `say altitude`,
  `say heading`, `say airspeed` and `say intentions` are a controller's questions: the pilot answers them.
  Example: `say 118.600 ready for departure`.

## Flight plan

- **`fp TYPE ALTITUDE ROUTE`**: file an IFR flight plan. The route begins with the airport of departure and ends with
  the destination. An altitude below 1000 is a flight level: `340` is FL340, `8500` is 8500 feet. There is no parameter
  for the speed: controllers see the cruise speed of the type. With [navigation data](#navigation) an aircraft that
  follows its flight plan goes on along the new one, and to the same fix as before if nothing new comes in front of it.
  An approach that it expects or is cleared for stays when the airport and the runway are the same. If the route before
  an arrival ends at a fix on its way, the aircraft joins the arrival there. A plan back to the airport, `fp b738 5000
  eidw dct eidw`, brings it back, and it waits over the airport until you clear it (`app 28l`). One that flies as you
  told it does so until `rejoin`. If it stands still on the ground, it flies like the new type from then on. Otherwise
  only the type in the plan changes. Example: `fp a320 340 eidw nevri ul975 lifff egll`.
- **`vp TYPE ALTITUDE ROUTE`**: the same for a VFR flight plan. Example: `vp c172 2500 eidw dct eick`.
- **`remarks TEXT`**: change the remarks of the flight plan. Example: `remarks request closed traffic`.
- **`rename CALLSIGN`** (*new*): give the aircraft another callsign. Example: `rename EIN45P`.

## Simulation

- **`p`**, also `pause`: everything stands still. Example: `p`.
- **`un`**, also `unpause`, `unp`, `u`, `up`: go on after a pause. Example: `un`.
- **`del`**: delete the aircraft. One that flies more than 600 miles away is deleted by itself. Example: `del`.
- **`delall`** (*new*): delete all aircraft, those of a scenario that are still to come too. Example: `delall`.
- **`in SECONDS COMMAND`** (*new*): give a command later, up to a day (86400). It can be for an aircraft or for none.
  If it is refused then, you get a notice. Example: `in 30 cto`.
- **`back SECONDS`** (*new*): go back in time and pause there, at most 15 minutes. It goes to the nearest moment that the
  session has kept, one every 10 seconds and one after each command, and the answer says how far that was. What you told an aircraft before
  that time stays, what you told it later is undone. With several hundred aircraft or many commands it is less than 15 minutes: a session
  keeps 32 MB of its past, and 90 commands. Example: `back 60`.
- **`skip SECONDS`** (*new*): go forward at once, at most 30 minutes. Example: `skip 120`.
- **`wind [AIRPORT|ALTITUDE] [real|none|DIRECTION/KNOTS]`** (*new*): the wind of the session, [real or as you set it](sweatbox.md#wind).
  Directions are magnetic, as a tower says them.
  What you do not set stays real.
  - `wind 270/15g25`: this wind on the ground at all airports, with gusts of 25 kt. Within 2000 ft above the ground it becomes the wind that
    is aloft.
  - `wind fl300 280/90`, `wind 5000 250/30 fl240 270/70`: the wind at an altitude, up to 12 of them. It changes evenly from there to
    the forecast at the next standard altitudes above and below. `wind fl300 real`, also `wind fl300 off`, gives the real one back, and
    `wind fl300 none` makes it calm there.
  - `wind EIDW 270/15`: at this airport alone. `wind EIDW real`, also `wind EIDW off`, gives it its real wind back, `wind EIDW none` makes it
    calm there.
  - `wind real`: the real wind everywhere, and nothing by hand any more. `wind none`, also `wind calm`: no wind at all. What you set after
    that is all there is, and `off` takes it away again.
  - `wind` says what it is now, `wind EIDW` what it is there and which runway suits it best, and `EIN123, wind` what it is where this
    aircraft is.
  - `wind 270 at 15`, or a wind together with a clearance (`wind 270/15, cleared to land 28L`), is what a controller tells a pilot. It
    changes nothing.
  Example: `wind 270/15g25`.
- **`active [RUNWAY|auto]`** (*new*): the [active runway](sweatbox.md#the-active-runway) of an airport. `active 28l` sets it, and it stays,
  whatever the wind does. `auto`, as at first: the one that fits the wind. Alone it says which one it is, and why. With another
  airport: `active eick 16`. Example: `active 28l`.
- **`spacing [on|off]`** (*new*): on at first: aircraft on the ground wait behind others by themselves. Without `on` or
  `off`, this command, `autodel` and `reports` say what is set. Example: `spacing off`.
- **`taxispeed [KNOTS|normal]`** (*new*): how fast aircraft taxi at most, 5 to 40 kt, for all but those with a
  [`tspd`](#on-the-ground) of their own. It applies at once, also to those that taxi already. `normal`, as at first: each
  type its usual speed, 14 to 18 kt, and each pilot a little faster or slower than that. With a speed nobody is faster, but some are a
  little slower. Without a speed it says what is set. Example: `taxispeed 15`.
- **`topalt [SID [ALTITUDE|off]]`** (*new*): the top altitude of a departure of this airport. An aircraft on it climbs to there by itself
  and no higher, also when the departure is over: only an altitude that you give it takes it higher (`cm`, `cvia ALTITUDE`,
  `asfiled`). The altitudes at the fixes on the way count as well. The name goes without its number, or with it: `lumi` is LUMI1A, LUMI2B
  and all others. For a departure without one it is the altitude at which its path in the navigation data ends, if that is "at" or
  "at or below", else the airport's initial climb altitude. Aircraft that climb on it follow a change, but do not descend for it.
  `off`: as at first. Without an altitude it says what counts, and `topalt` alone lists those that are set. Scenarios can
  [set them too](sweatbox-files.md#scenarios). Example: `topalt lumi 14000`.
- **`autodel [on|off]`** (*new*): off at first. On: arrivals are deleted once they are parked, which keeps stands free.
  Example: `autodel on`.
- **`reports [on|off]`** (*new*): on at first: pilots report to the operators: holding short, midfield downwind, clear of
  the runway and so on. They never report to students. Example: `reports off`.
- **`ops`**, also `stats`: arrivals and departures so far, and per minute, at all airports of the session. Pauses do not count.
  `ops egll` is about one of them. Example: `ops`.
- **`seed NUMBER`** (*new*): makes what comes at random the same every time: types, callsigns, stands.
  Example: `seed 7`.

## Sessions

More about sessions is in [the guide](sweatbox.md#sessions).

- **`help [COMMAND|GROUP]`** (*new*): what a command does, or the commands of a group. Example: `help taxi`.
- **`list [WORD]`** (*new*): the aircraft and what they do, all of them or those with this word.
  Example: `list holding`.
- **`info`** (*new*): all about one aircraft. Example: `info`.
- **`stands [AIRPORT] [free]`** (*new*): the stands of the airport and who is on them. With `free` only the free ones.
  Example: `stands free`.
- **`center AIRPORT`**, also `centre` (*new*): look at another airport. Commands that name no airport are then about that one, for you alone. An
  airport that the session does not have is loaded, and runs by itself until somebody works there. Example: `center EIDW`.
- **`airports`** (*new*): the airports of this session, how many aircraft each has, and which run by themselves. Example: `airports`.
- **`sessions`** (*new*): the sessions running on this server. Example: `sessions`.
- **`open [NAME]`** (*new*): open a session of your own. Example: `open tower exam`.
- **`join NUMBER|NAME`** (*new*): join a session. Example: `join 2`.
- **`leave`** (*new*): leave the session. It goes on for the others. Example: `leave`.
- **`close`** (*new*): close the session and delete its aircraft. Example: `close`.
- **`allow CALLSIGN`** (*new*): let another operator steer this session. Example: `allow EIDW_I_GND`.
- **`who`** (*new*): the operators of this session. Example: `who`.
- **`freq [FREQUENCY]`** (*new*): change the frequency on which this session takes commands, or show it.
  Example: `freq 136.975`.
- **`sweatbox [status|on|off|rating NUMBER]`** (*new*): whether the sweatbox is on, and who may use it. Administrators
  change it: `rating` and a number is the lowest rating that may, from 1 (OBS) to 12 (ADM). Example: `sweatbox on`.

## Files

More about files is in [the guide](sweatbox.md#files).

- **`files [airports|scenarios|saved|navdata]`** (*new*): the files on the server. Example: `files airports`.
- **`airport [NAME [off]]`** (*new*): work at an airport: it is loaded into the session if it is not there, and its aircraft wait for your
  clearances. `NAME` is its code, the name of a file on the server, or the airport's own name. `airport EICK off` lets it run by itself. The same
  airport again takes the layout that the server has now, if that is another one and no aircraft is there. Without `NAME`: its runways.
  More in [the guide](sweatbox.md#airports). Example: `airport EIDW`.
- **`scenario NAME`** (*new*): add the aircraft of a scenario, and pause. Example: `scenario morning departures`.
- **`navdata [NAME|off]`** (*new*): show which [navigation data](sweatbox.md#navigation-data) the session flies by, change it, or go on without.
  A session takes the newest on the server by itself, so you need this only after `navdata off`, or when there is a newer one by now. Instead
  of a file's name, `navdata EIDW` takes the newest for that airport. When its dates are over, the answer says so, and it is used all the same.
  Example: `navdata AIRAC 2601`.
- **`save NAME`** (*new*): save the whole session as it is now. Example: `save exam 3`.
- **`resume NAME`** (*new*): go on with a saved session. It begins paused, and `back` cannot go behind that moment.
  Example: `resume exam 3`.
- **`rm airport|scenario|saved|navdata NAME`** (*new*): delete a file on the server. When accounts have navigation data of the same name,
  which older clients made, an administrator adds the number of the account: `rm navdata EIDW 2601 @1000001`. Example: `rm saved exam 3`.

## Debugging

These break the laws of physics. Students see the aircraft jump.

- **`fhn HEADING`**: point this way at once, without a turn. Example: `fhn 120`.
- **`sln KNOTS`**, also `isn`: fly this speed at once. Example: `sln 210`.
- **`getcoords`**: where the aircraft is, in coordinates. Example: `getcoords`.
- **`moveto LAT LON`**: put the aircraft somewhere else. Example: `moveto 53.42 -6.27`.
- **`appmode [approach|tower]`**: taken for old habits: there is no difference here. Example: `appmode tower`.
- **`setairline [AIRLINE]`**: airliners added from now on get this airline. Without one, the airport's airlines again.
  Example: `setairline EIN`.
