# Sweatbox commands

Every command of [the sweatbox](sweatbox.md), by group. Read [there](sweatbox.md#commands) how to give one: in a window,
as a private message, or on the session's frequency.

- In what follows, `RUNWAY` is one end of a runway (`28l`), `@STAND` a parking space (`@101`), `[...]` can be left out,
  and `A|B` is one or the other. Capital and small letters are the same.
- Headings are magnetic, altitudes feet above sea level, speeds knots, distances nautical miles. Only `fp` and `vp` take
  flight levels.
- The commands marked *new* are openfsd's own. All others are those of TWRTrainer, with the same names, and mean the
  same.
- `help` and a command's name show the short version anywhere.

A command that cannot be done is refused with the reason, and the aircraft goes on as before.

## Adding aircraft

- **`add v|i s|m|l|h p|t|j|h RUNWAY MILES|@STAND|-BEARING MILES ALTITUDE [TYPE]`**: adds one aircraft. First come its
  rules, VFR or IFR. Then its weight: small (up to 12,500 lb), small+ (up to 41,000 lb), large (up to 300,000 lb) or
  heavy. Then its engine: piston, turboprop, jet or helicopter. Last comes where it is: so many miles out on the final
  of a runway, on a stand, or on a bearing from the airport (`-270 10 2500` is 10 miles west at 2500 feet). Without
  `TYPE` it gets a common type of that kind, and one of the airport's airlines that flies it. Light aircraft, business
  jets and everything VFR go by a registration. One on final lands by itself. One on a bearing flies towards the airport
  and waits to be told more. Example: `add i l j 28r 12`.
- **`arrivals RUNWAY COUNT [MILES] [MIX]`** (*new*): adds a stream of up to 50 arrivals, 2 to 50 miles apart, or 5 if you
  do not say. It begins behind those who are on their way to that runway already. Slow ones get more room, so that nobody
  catches up.
  `MIX` is what they are drawn from: `jjt` gives two jets for each turboprop. Without it the length of the runway
  decides. Example: `arrivals 28r 6 5 jjt`.
- **`departures COUNT [MIX]`** (*new*): puts up to 50 aircraft on free stands, where they fit and where their airline
  parks, ready to taxi. `MIX` is the same as in `arrivals`. Example: `departures 8 jjjt`.

## On the ground

- **`taxi PATH [hs POINTS]`**: taxi along these taxiways and runways, one after the other. At the end there may be a
  departure runway, a stand with `@`, or nothing: then it stops where the last one ends. After `hs` come runways,
  taxiways and hold points to stop at on the way. Parked at a stand, it is deleted ([`autodel`](#simulation)). Given on
  the landing roll or while it leaves the runway, it stops clear of the runway first and goes on after `res`. With
  `nostop` it does not stop there. Example: `taxi k c d 27 hs 33l`.
  - **What you leave out, it finds.** `taxi 27` is enough, and so is `taxi @101`. When two names do not meet, it looks for
    a way between them, and the answer says which one it took. It does not mention `LINK5` and `EXIT2`: these are taxiways
    without a name in [an airport from X-Plane's data](sweatbox-files.md#airports-from-x-planes-data).
  - **Runways.** Before the departure runway it always stops. On the taxiways you named it crosses other runways without
    stopping, unless they are after `hs`. On a way it found by itself it holds short of every runway.
  - **Points.** `53.42134/-6.27011`, latitude and longitude, is a point to taxi to, on a taxiway or not. Up to there it goes
    in a straight line. Points and names can be mixed: `taxi 53.42134/-6.27011 k 27`. It is for an aircraft that is stuck,
    and easiest with the mouse ([the window](client.md#control)).
- **`push [TAXIWAY] [HEADING]`**, also `pushback` (*new*): a tug pushes the aircraft back, tail first, and then it stands on
  the taxiway, ready for `taxi`. Without `TAXIWAY` that is the nearest one. With `HEADING` its nose points about that
  way, along the taxiway. An aircraft that already stands on a taxiway goes straight back with `push` alone. `hold` stops
  the tug, and `res` lets it go on. Without `push`, `taxi` begins with it where a stand has no other way out.
  Example: `push f 280`.
- **`hold`**, also `stop`: stop taxiing, right here. Example: `hold`.
- **`res`**: go on after `hold`, or cross what it holds short of. For the departure runway use `pos` or `cto`.
  Example: `res`.
- **`cross RUNWAY|TAXIWAY|HOLD`**: cross what it holds short of: a runway, a taxiway or a hold point of the airport file.
  Given before it is there, it does not stop at all.
  Example: `cross 27`.
- **`nostop`**, also `nohold`: after landing, do not stop clear of the runway, but taxi on. It needs taxi instructions
  by then. Example: `nostop`.
- **`pass`** (*new*): taxi on past the aircraft in the way, as if it were not there. Aircraft wait behind others by
  themselves ([`spacing`](#simulation)). Two that meet nose to nose say so, and one of them needs this or another way.
  Example: `pass`.

## Taking off

These work at any time from taxiing on. The aircraft remembers them.

- **`pos`**, also `ph`: line up on the runway and wait. It also takes a takeoff clearance back. Example: `pos`.
- **`hs`**: takes `pos` or `cto` back, and it holds short after all. Refused when it is past the line. Example: `hs`.
- **`cto [HEADING]`**: cleared for takeoff. It climbs to the airport's initial climb altitude, on the runway's heading,
  or turns to this one from 400 feet above the ground. `cm`, `spd` and `fh` can come during the takeoff roll.
  Example: `cto 140`.
- **`ctomlt`**: cleared for takeoff, then left closed traffic. It makes a full stop after one time round, unless told
  `tg`, `sg` or `la`. Example: `ctomlt`.
- **`ctomrt`**: the same with right closed traffic. Example: `ctomrt`.
- **`ctopp [HEADING]`**: a helicopter takes off from where it is, then flies this heading, or the way it stands.
  Example: `ctopp 250`.
- **`ctoc`**, also `cancel`, `can`: cancels the takeoff clearance. On the takeoff roll it stops on the runway, unless it
  is too fast already. Example: `ctoc`.

## In the air

- **`fh HEADING`**: fly this heading, turning the shorter way. Except for `cm`, `spd` and `orbit`, the commands of this
  group take an aircraft out of the pattern or off its final. Example: `fh 120`.
- **`tl HEADING`**: turn left to it, however far that is. Example: `tl 060`.
- **`tr HEADING`**: turn right to it, however far that is. Example: `tr 060`.
- **`fph`**, also `fch`: fly the present heading. It stops a turn. Example: `fph`.
- **`cm ALTITUDE`**, also `dm`: climb or descend, and stay there. To climb, an aircraft on final leaves it, on the
  runway's heading. Example: `cm 14000`.
- **`spd KNOTS`**, also `ds`, `is`, `slow`, `sl`, `speed`: fly this speed, faster or slower. What the type cannot do is
  answered with the nearest it can. On final a jet keeps it until 5 miles out, others until 2.5. Example: `spd 250`.
- **`dct RUNWAY|@STAND|LAT LON`** (*new*): fly straight to the threshold of a runway, a stand, or coordinates in
  degrees, and on from there on the same heading. Too close beside the point to turn to it, it flies on a little first.
  Example: `dct 53.35 -6.1`.
- **`app RUNWAY`** (*new*): fly this heading until the final, turn onto it, and land, as after radar vectors. It keeps
  the altitude it was told until it is on the glide path. A heading that does not lead to the final is answered with that,
  and it turns there at once.
  Example: `app 28r`.
- **`orbit l|r`** (*new*): circle to the left or right until told something else. Example: `orbit l`.
- **`land [@STAND]`**: a helicopter lands ahead of where it is, or on a stand. From high above, it circles down.
  Example: `land @helipad`.

## Traffic circuit and landing

Downwind is flown one pattern size beside the runway, at the airport's pattern altitude, and the final is that long.
Jets fly wider, because they cannot turn that tightly.

- **`elc RUNWAY`**: enter the left crosswind of this runway. It works from anywhere: it flies there, joins the pattern
  and lands. Example: `elc 28l`.
- **`eld RUNWAY`**: enter the left downwind. Example: `eld 28l`.
- **`elb RUNWAY`**: enter the left base. Example: `elb 28l`.
- **`erc RUNWAY`**: enter the right crosswind. Example: `erc 28r`.
- **`erd RUNWAY`**: enter the right downwind. Example: `erd 28r`.
- **`erb RUNWAY`**: enter the right base. Example: `erb 28r`.
- **`ef RUNWAY`**: enter the final. Example: `ef 28r`.
- **`mlt`**: make left traffic. Given while taxiing, taking off, on the upwind or on final, for what comes after.
  Example: `mlt`.
- **`mrt`**: the same to the right. Example: `mrt`.
- **`fs`**: make a full stop landing. That is what everybody does who was not told otherwise. Example: `fs`.
- **`tg`**: make touch and goes, round after round, until told otherwise. Example: `tg`.
- **`sg [SECONDS]`**: make stop and goes: stop on the runway for this long, at most 3600 seconds, or until `go`. Without
  `SECONDS` it always waits for `go`. Example: `sg 15`.
- **`la`**: make low approaches, 200 feet above the runway. Example: `la`.
- **`go`**: take off again after stopping on the runway. Example: `go`.
- **`ga`**: go around: climb to pattern altitude and fly the pattern back to final. Example: `ga`.
- **`ext`**: extend the upwind, crosswind or downwind until told to turn. Example: `ext`.
- **`tc`**, also `tcn`: turn crosswind now, from the upwind. Example: `tc`.
- **`td`**, also `tdn`: turn downwind now, from the crosswind. Example: `td`.
- **`tb`**, also `tbn`: turn base now, from the downwind. It has to be past the threshold. Example: `tb`.
- **`msa`**: make a short approach, straight for the threshold instead of round the corners. Example: `msa`.
- **`mna`**: make a normal approach after all. Example: `mna`.
- **`ps MILES`**: pattern size for this aircraft, 0.5 to 20. Example: `ps 1.5`.
- **`ml3`**, also `ml360`: make a left 360, then go on as before. Not below 300 feet above the ground. Example: `ml3`.
- **`mr3`**, also `mr360`: the same to the right. Example: `mr3`.
- **`m2`**, also `m270`: turn to the next leg the long way round, by a 270, to make room. Example: `m2`.
- **`no270`**: takes `m2` back. Example: `no270`.
- **`mls [COUNT]`**, also `sturn`, `sturns`: make this many S-turns on final, 1 to 20, the first to the left. Without
  `COUNT` it makes one. Refused when there is not enough of the final left. Example: `mls 3`.
- **`mrs [COUNT]`**: the same, the first to the right. Example: `mrs`.
- **`lahso RUNWAY`**: land and hold short of this crossing runway. Refused when it cannot stop in time. Then `cross` or
  `res`. Example: `lahso 34`.
- **`el`**: leave the runway to the left after landing. Otherwise the airport file says which side. When there is no
  taxiway on that side, it takes the other. Example: `el`.
- **`er`**: leave the runway to the right. Example: `er`.

## Transponder and radio

- **`sq CODE`**: squawk this code. Example: `sq 3401`.
- **`sqi CODE`**: squawk this code and ident. Example: `sqi 4306`.
- **`id`**: squawk ident. Example: `id`.
- **`sn`**: squawk normal (mode C). Example: `sn`.
- **`ss`**: squawk standby. Example: `ss`.
- **`say [FREQUENCY] TEXT`** (*new*): the pilot says this in text. [Without a frequency](sweatbox.md#commands) it goes
  where a controller called last. Everything to the end of the line is text, also a `;`.
  Example: `say 118.600 ready for departure`.

## Flight plan

- **`fp TYPE ALTITUDE ROUTE`**: file an IFR flight plan. The route begins with the airport of departure and ends with
  the destination. An altitude below 1000 is a flight level: `340` is FL340, `8500` is 8500 feet. There is no parameter for
  the speed: controllers see the cruise speed of the type. What the aircraft is doing does not change. If it stands still
  on the ground, it flies like the new type from then on. Otherwise only the type in the plan changes.
  Example: `fp a320 340 eidw nevri ul975 lifff egll`.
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
- **`back SECONDS`** (*new*): go back in time and pause there, at most 15 minutes and in steps of 10 seconds. With
  several hundred aircraft it is less: a session keeps 32 MB of its past. Example: `back 60`.
- **`skip SECONDS`** (*new*): go forward at once, at most 30 minutes. Example: `skip 120`.
- **`spacing [on|off]`** (*new*): on at first: aircraft on the ground wait behind others by themselves. Without `on` or
  `off`, this command and the next two say what is set. Example: `spacing off`.
- **`autodel [on|off]`** (*new*): on at first: arrivals are deleted once they are parked. Example: `autodel off`.
- **`reports [on|off]`** (*new*): on at first: pilots report to the operators: holding short, midfield downwind, clear of
  the runway and so on. They never report to students. Example: `reports off`.
- **`ops`**, also `stats`: arrivals and departures so far, and per minute. Pauses do not count. Example: `ops`.
- **`seed NUMBER`** (*new*): makes what comes at random the same every time: types, callsigns, stands.
  Example: `seed 7`.

## Sessions

More about sessions is in [the guide](sweatbox.md#sessions).

- **`help [COMMAND|GROUP]`** (*new*): what a command does, or the commands of a group. Example: `help taxi`.
- **`list [WORD]`** (*new*): the aircraft and what they do, all of them or those with this word.
  Example: `list holding`.
- **`info`** (*new*): all about one aircraft. Example: `info`.
- **`stands [free]`** (*new*): the stands of the airport and who is on them. With `free` only the free ones.
  Example: `stands free`.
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

- **`files [airports|scenarios|saved]`** (*new*): the files on the server. Example: `files airports`.
- **`airport [NAME]`** (*new*): load an airport, or say which one is loaded and its runways. Example: `airport EIDW`.
- **`scenario NAME`** (*new*): add the aircraft of a scenario, and pause. Example: `scenario morning departures`.
- **`save NAME`** (*new*): save the whole session as it is now. Example: `save exam 3`.
- **`resume NAME`** (*new*): go on with a saved session. It begins paused, and `back` cannot go behind that moment.
  Example: `resume exam 3`.
- **`rm airport|scenario|saved NAME`** (*new*): delete a file on the server. Example: `rm saved exam 3`.

## Debugging

These break the laws of physics. Students see the aircraft jump.

- **`fhn HEADING`**: point this way at once, without a turn. Example: `fhn 120`.
- **`sln KNOTS`**, also `isn`: fly this speed at once. Example: `sln 210`.
- **`getcoords`**: where the aircraft is, in coordinates. Example: `getcoords`.
- **`moveto LAT LON`**: put the aircraft somewhere else. Example: `moveto 53.42 -6.27`.
- **`appmode [approach|tower]`**: taken for old habits: there is no difference here. Example: `appmode tower`.
- **`setairline [AIRLINE]`**: airliners added from now on get this airline. Without one, the airport's airlines again.
  Example: `setairline EIN`.
