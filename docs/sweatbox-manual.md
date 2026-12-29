# The sweatbox manual

This manual takes you from nothing to your first training session, one step at a time. It needs no experience with
simulators for instructors, and none with openfsd.

**In a sweatbox, the server flies the aircraft.** An instructor tells them what to do, and a student works them as
air traffic control, on the client they always use.

| You are | Read |
|---|---|
| an **instructor** and new here | [What you need](#what-you-need), then [your first lesson](#your-first-lesson): about 15 minutes |
| an instructor who has done that | [Exercises to try](#exercises-to-try), [your own airport](#your-own-airport), [your own scenario](#your-own-scenario), [routes and approaches](#routes-and-approaches) |
| at home in **EuroScope, vatSys or VRC** | [Staying in your controller client](#staying-in-your-controller-client) |
| a **student** | [For students](#for-students): it is short |
| an **administrator** | [Switching it on](#switching-it-on) |
| looking for one thing | [When something does not work](#when-something-does-not-work), [cheat sheet](#cheat-sheet) |

## What you need

- **A server** running openfsd, with the sweatbox [switched on](#switching-it-on).
- **An account** on it with the rating I1 or higher. The administrator can ask for another rating.
- **The openfsd client**, on Windows, macOS or Linux ([getting it](client.md)). The sweatbox is part of it: there is nothing else to
  install.
- **An airport.** The first lesson uses Dublin, from the airport data of X-Plane 12. Later you [make your own](#your-own-airport), or use
  the `.apt` files you have from TWRTrainer.

### Switching it on

*For administrators, once.*

1. Start the openfsd client, sign in with your administrator account, and press **Open sweatbox**.
2. The window says *The sweatbox is off*. Press **Turn on sweatbox**.

It stays on when the server restarts. Who may use it is under **Session > Settings**: type a rating's number, such as 8 for I1, and press
**Set rating**.

## Your first lesson

You will send one aircraft from its stand into the air, and bring another one in.

### 1. Get the practice files

Download these two, and remember where you saved them:

- the airport: [EIDW.airport.json](examples/sweatbox/EIDW.airport.json) ([where it is from, and its licence](examples/sweatbox/README.md))
- the aircraft: [EIDW.scenario.json](examples/sweatbox/EIDW.scenario.json)

On GitHub, open the link and press *Download raw file*, at the top right of the file.

### 2. Open the sweatbox

Start the openfsd client and press **Open sweatbox**. A new window opens. It has three tabs: **Control** is where you
teach, **Scenario** and **Airport** are where you prepare.

### 3. Load both files

1. In the tab **Control**, press **Airports** at the left, then **Add from a file...**, and choose `EIDW.airport.json`.
2. Press **Session** at the top right, **Scenarios**, **Add from a file...**, and choose `EIDW.scenario.json`.

Your aircraft are there, and everything is **paused**: the bar at the top is amber. Nothing moves until you want it to, so take your time
to look around.

![The Control tab: the list of aircraft, the map, and the buttons for the aircraft that is selected](images/sweatbox/control.png)

- **Left:** all aircraft, and what each one is doing.
- **Middle:** the airport. Turn the wheel to zoom, and drag to move.
- **Right:** the aircraft you clicked, with buttons for what it can do now.
- **Bottom:** what was said, and a line to type in. You can leave that line alone for now.

**Amber means "waiting for you".** F2 goes to the next aircraft that waits.

### 4. Push it back

1. Press **Continue** at the top left. The clock runs.
2. Click **EIN123**, on the list or on the map. It is parked at stand 401R, with its nose to the terminal.
3. Turn the wheel over it to see more of the place around it.
4. Press **Push back...**, and click the taxiway behind it, on the left side. That is where its nose will point, towards the runway. A
   dashed line shows where the tug will push it, also before you click.
5. Press **Send**.

![Pushing back: the dashed line goes from the stand to the taxiway behind it](images/sweatbox/push.png)

After about a minute it says *Pushed back, ready to taxi*, and waits.

### 5. Let it taxi

1. Press **Airport**, over the map, to see all of it again.
2. Press **Change taxi route...**, and click the red sign **28L**. openfsd finds the way there and draws it in blue.
3. Press **Send**.

You can also choose the way yourself: click taxiways one after the other, and the runway last. In the picture that was **F1**, **E1**, then
**28L**. openfsd fills in what is between them. A light line shows what the next click will add.

- **Or draw it:** press the button on the aircraft or on a taxiway, and drag along the taxiways.
- **Not what you wanted?** Backspace takes back the last click. You can also drag a point you clicked to another place.
- **Stop somewhere on the way?** The route ends where you clicked last. Send it, and the aircraft waits there.

![Choosing the way to the runway: it is blue, with a bar where the aircraft will stop](images/sweatbox/taxi.png)

EIN123 taxies by itself. **The green line is what it still has before it.** Select any aircraft that taxies to see where it is going. The
bar across the line is where it will stop.

![On its way: the rest of the route is green](images/sweatbox/route.png)

It never enters a departure runway without being told. After a minute and a half it turns amber: *Holding short of 28L*. The
line is also the one of runway 16, which crosses there, so it waits for both.

*Too slow for you?* **+1 min** moves everything a minute on.

### 6. Let it take off

1. Press **Line up and wait**. It rolls onto the runway and waits there. That takes half a minute or so.
2. Press **Take off**.
3. When it is in the air, type `5000` in the field **ALT** and press Enter. It climbs to 5000 feet.

You can also press **Take off** at once: then it lines up and goes without stopping.

### 7. Bring one in

1. Press **Add** at the top.
2. Choose **On final**, then **28R** as the runway. Leave the rest as it is.
3. Press the blue button **Add**.

![Adding aircraft: choose what it is and where it begins](images/sweatbox/add.png)

A new aircraft appears on the approach, behind BAW834, which came with the scenario. Each lands by itself, leaves the runway and
waits, amber, for you to say where to park. Press **Taxi...** and click a stand. If runway 16 is on the way, it stops before that and
turns amber again: press **Cross 16**. Once it has parked it disappears, and its stand is free again.

You can also say all of this before it has stopped. While it is on final, **Exit at...** and a click on a taxiway say where it leaves the
runway, and **Then taxi...** and a click on a stand let it go there without waiting. Both also work while it rolls along the runway.

### 8. Go back in time

Press **-1 min**. Everything is as it was a minute ago, and paused. This is the best thing about a sweatbox: when a student makes a
mistake, go back, talk about it, and let them try again. You can go back up to 15 minutes.

### 9. Save, or end it

- **To go on another day:** press **Session > Saved**, type a name and save. The same page brings it back, exactly as it was.
- **To end it:** press **Session > Sessions**, and **Close**. All its aircraft disappear.

If you just close the window, the session waits for you: it pauses after two minutes, and after an hour it is saved by itself and closed.

That was everything you need to teach. The rest is practice.

## With a student

1. Ask the student to connect as always, for example as `EIDW_GND`. They see your aircraft like any others.
2. Agree on how you talk. Most instructors play the pilots by voice. In text, press **Say...**: the student reads it as if the pilot had written
   it.
3. The student speaks, and you do it: *"Shamrock one two three, taxi F1, E1, holding point runway 28L"* becomes your click on **Taxi...**.
4. If you need a moment, press **Pause**. Ctrl+P does the same (Cmd+P on a Mac).

**Two instructors** can share the work. In **Session > Settings**, type the callsign of the other one and press **Allow**. They then find your session under
**Sessions** and press **Join**. Both see what the other does.

**Several classes** can run at the same time, each in a session of its own.

## Exercises to try

You can click all of this. Typed, it is quicker: the line at the bottom of the window is always ready, and completes what you type
with Tab. Every button also shows the command it stands for, so you learn them as you go.

| To practise | Do this |
|---|---|
| **a busy ground** | `departures 6` puts six aircraft on free stands, ready to push back |
| **pushing back** | select one on a stand: `push`. `push 270` lets its nose point about west. For RYR45P, `push c 100` is onto taxiway C, facing east |
| **a stream of arrivals** | `arrivals 28r 6 5` brings six aircraft for runway 28R, 5 miles apart |
| **the traffic pattern** | `add v s p @GA2 c172` puts a small aircraft on stand GA2. Select it: `taxi 16`, then `ctomlt` (take off, left traffic) and `tg` (touch and go, round after round) |
| **sequencing in the pattern** | select one on downwind and press **Extend downwind**, **Short approach** or **Left 360** |
| **radar vectors** | `add i l j -90 20 5000` puts a jet 20 miles east at 5000 feet. Select it: `cm 3000`, `fh 260`, and when you like where it is heading, `app 28l` |
| **going around** | select one on final and press **Go around** |
| **a runway to cross** | `add i l j @618r` puts a jet on the west side. Select it: `taxi @311l`. It holds short of runway 16 until you say `cross 16` |
| **leaving the runway** | select an arrival on final for 28R: `exit n6`. When it has landed: `taxi @311l`. It taxies on from N6 without stopping. When it is too fast for the taxiway you name, it says which ones it can take |
| **a runway that is taken** | tell one to line up while another is on final, and see whether the student notices |
| **an emergency** | select an aircraft: `sq 7700`, then `say 118.600 mayday, engine failure, request immediate return` |
| **something that happens later** | `in 120 ga`: the selected aircraft goes around in two minutes, if it is on final then |

What the letters after `add` mean: `v` or `i` for VFR or IFR, then small, small+ (a little larger), large or heavy (`s m l h`), then
piston, turboprop, jet or helicopter (`p t j h`), then where. The button **Add** writes this for you.

[All commands](sweatbox-commands.md) have a page of their own, and `help` lists them where you are.

## When an aircraft is stuck

Sooner or later two of them meet nose to nose, or one stands where no taxiway is. You can lead an aircraft by hand to any place you like.

1. Select it, and press **Taxi...** or **Change taxi route...**.
2. Press **Any point**, over the map.
3. Click where it is to go, one point after the other. It goes straight from each to the next, on a taxiway or not. Backspace or a
   right-click takes the last point back.
4. To let it go on along the taxiways, press **Taxiways** and click the runway or a stand.
5. Press **Send**.

![Leading an aircraft by points: three clicks round the grass, and onto the apron](images/sweatbox/points.png)

An aircraft that stands with another one in front of it can also go back: **Push back...** works on taxiways too.

## Your own airport

Open the tab **Airport**. There are three ways to begin:

| You have | Do this |
|---|---|
| **an `.apt` file** from TWRTrainer | drop it on the window |
| **X-Plane** 11 or 12, or its file `apt.dat` | press **Find an airport** and type the code. Nearly every airport in the world is in there |
| **neither** | type the code and position of the airport, press **Begin**, and draw it |

![The airport editor: tools at the left, what is chosen at the right](images/sweatbox/airport.png)

Drawing one goes like this. Every tool has a key.

1. **Runway** (R): click both ends.
2. **Taxiway** (T): click along it, and press Enter at the end. A **green dot** shows that aircraft can turn there.
3. **Stand** (P): click where aircraft park.
4. **Try a route** (W): click a stand and then the way to the runway. Green means it works.
5. Look at **Problems** at the right. Many of them have a button that puts them right.
6. **Save**.

You cannot break anything: **Undo** takes back every step, and the window keeps a copy of your work if the computer crashes.

[The guide to the editors](sweatbox-editors.md) goes through this in more detail.

## Your own scenario

A scenario is the list of aircraft a lesson starts with. Open the tab **Scenario**, type the airport's code and press **Create**.

![The scenario editor: a map, and a table with one row for each aircraft](images/sweatbox/scenario.png)

It works like a spreadsheet, one row for each aircraft.

1. Type a **callsign**, a **type** and a **place** in the empty row, with Tab between them. The rest is filled in for you.
2. The place is a stand (`101`) or a final (`final 28L 8`, for 8 miles out). You can also drag the aircraft on the map.
3. Under **After**, write when it should appear: `5:00` is five minutes into the lesson.
4. In a hurry? **Add many** makes a whole wave of departures or arrivals.
5. **Load into session** starts it, paused.

Your `.air` files from TWRTrainer open here too. Drop one on the window.

## Routes and approaches

Aircraft can fly departures, arrivals, airways and approaches, and go direct to any fix. For that the session needs **navigation data** for its
airport. openfsd has none of its own: it takes what your flight simulator has.

The airport in these pictures is invented, and so are its fixes.

### Import navigation data

1. Load your airport into the session.
2. Press **Session** at the top right, then **Navigation data**. If X-Plane 11 or 12 is on this computer, it is in the list already. If not, press
   **Choose file...**, or drop a folder, a zip or an ARINC 424 file on the window.
3. Press **Import for** and your airport's code.

That is all. When there is a new cycle, or for another airport, press **Import for** again.

**It stays private.** No other account can download the data. Students and other instructors see how the aircraft fly, but not your data
([who can see what](sweatbox.md#navigation-data)).

### See where it flies

Select an aircraft in the air, and press **Flight plan** at the right.

![An arrival: the route on the map, and its legs in the list](images/sweatbox/flightplan.png)

- **The bright line** is what it flies now, the calmer one is what comes. **Dashes** are what it is not cleared for yet.
- **Amber dots** are a gap: the arrival ends there, and it waits for your heading or **Direct to...**.
- **Under a name** are its limits. A line under the number is *at or above*, a line over it is *at or below*.

### Choose an approach

1. Press **No approach**, or the approach that is there.
2. Choose the runway, and rest the pointer on an approach. The map shows in blue what it would add.
3. Click it, and choose where it begins. **Vectors** means that you bring it to the final yourself.
4. **Expect** tells it what is coming. When you want it to fly that, press **Cleared ILS 28L**.

![Choosing an approach: what it adds to the route is blue](images/sweatbox/approach.png)

Arrivals and departures work the same way. **Descend via** lets it descend as the arrival says.

### Send it direct

Drag from the aircraft to a fix. The blue line is what it will fly, and what it leaves out fades. Let go to send it.

![Direct to a fix: the new way is blue, and what it replaces fades](images/sweatbox/direct.png)

- **To see all fixes,** press **Navigation** over the map, and **Fixes**.
- **More for a fix:** right-click it, for example to hold there.
- **After the fix** it goes on along its flight plan, also when the fix is not in it.
- **You gave it a heading?** Then **On course** brings it back to its flight plan. Rest the pointer on it to see where.

## Staying in your controller client

You do not have to use our window.

### The window in EuroScope, vatSys and VRC

Start your client from the openfsd client, as you would to control, and connect to a server with a sweatbox. Then open the window:

| Client | Where |
|---|---|
| EuroScope | the button **SWEATBOX** at the right of the bar at the top |
| vatSys, VRC | **openfsd sweatbox** at the end of the menu bar. If it is not there, make the window wider |

It is a small window beside your scope, with the sessions, the files, the list of aircraft with their buttons, and a line for commands
([more about it](adapters.md#training-aircraft-in-a-controller-client)).

### Text alone

Any controller client can do it all by text. Send a **private message to `SWEATBOX`**:

```text
airport EIDW                    load an airport
scenario EIDW                   load a scenario: it is paused
un                              go on ("p" pauses again)
EIN123, taxi f1 e1 28l          tell an aircraft something: its callsign, a comma, the command
EIN123, cto                     cleared for takeoff
help taxi                       what a command does
```

You can also write to the aircraft itself, and leave out its callsign: a private message `taxi f1 e1 28l` to `EIN123` does the same. Or
tune the session's own frequency, which `sessions` tells you, and write there. In vatSys you cannot tune just any frequency: give the session
one that your profile has, such as `freq 119.550`.

The files have to be on the server for this. Our window, the window in your client, and the [terminal](#the-terminal) can send them.

### The terminal

`openfsd-client --sweatbox-cli` takes the same commands in a terminal, and runs whole lessons from a file
([more](client.md#the-sweatbox-in-a-terminal)):

```text
$ openfsd-client --sweatbox-cli
use EIDW.airport.json
use EIDW.scenario.json
un
EIN123, taxi f1 e1 28l
```

## For students

- **Connect as always**, with your own client and callsign. The training aircraft look and behave like all others.
- **Your instructor is the pilot.** Aircraft do what the instructor tells them. If you write to one, the instructor reads it.
- **Squawk codes and flight plans** work as always. When you assign a code, the "pilot" sets it once the instructor has heard you.
- **Everything stops for a moment, or jumps back?** Your instructor has paused, or gone back to let you try again.

## Coming from TWRTrainer

- **Your files work.** Open `.apt` and `.air` files anywhere a file is asked for. They are never changed: when you save, a new file appears beside them.
- **Your commands work**, with the same names and meanings.
- **What is new:** the server does the flying, so nobody's computer has to; several instructors in one session; going back in
  time; `arrivals` and `departures` for many aircraft at once; saved sessions; and editors for both kinds of files.
- **For friends who still use TWRTrainer**, both editors have **File > Export for TWRTrainer**. They tell you what the old format cannot
  hold.

## When something does not work

| You see | It means | Do this |
|---|---|---|
| *This network has no sweatbox* | the server is too old, or part of a network of several servers | ask the administrator. The tabs Scenario and Airport work all the same |
| *The sweatbox is off* | nobody has switched it on | an administrator [switches it on](#switching-it-on) |
| *Your rating is too low* | the sweatbox takes a higher rating than yours | an administrator changes your rating, or the one it takes |
| nothing moves, and the bar is amber | the session is paused | press **Continue** |
| an aircraft is amber | it waits for you | select it, and choose one of its buttons |
| a button is grey | it cannot be done now | rest the pointer on it: it says why |
| *It has to be on final for this*, *It has to be in the air for this* and the like | this aircraft cannot do that now | look at what it is doing, on the list |
| *FO and K do not meet, so it found a way between them* | you left something out, and it goes on all the same | look at the green line. If you want another way, press **Change taxi route...** |
| *EIN123: not added, because the callsign is taken* | somebody online has this name: often an aircraft of an older session of yours that still runs | **Session > Sessions**, and close the old one |
| two aircraft stand nose to nose | neither can get past the other | [lead one round it](#when-an-aircraft-is-stuck), push one back, or type `pass`: it goes through |
| an aircraft stands in the grass, or between the taxiways | it was put there or stopped there | [lead it out](#when-an-aircraft-is-stuck) |
| *It cannot slow down in time for taxiway N4* | it is too fast, or too close | choose one of the taxiways that the answer names |
| aircraft taxi too fast or too slowly for your lesson | each type has its usual speed | **Session > Settings**, **Set taxi speed**. For one aircraft, use the field **SPD** |
| an arrival disappeared | it reached its stand | that is meant to be. `autodel off` keeps them |
| the connection is gone | the session goes on, on the server | wait: the window comes back by itself |
| *There is no navigation data for this airport* | aircraft can only fly headings and patterns here | [import it](#import-navigation-data) |
| you made a mistake | | **-1 min** |

## Cheat sheet

Select an aircraft and type. For another one, put its callsign and a comma in front: `EIN123, hold`.

| On the ground | |
|---|---|
| `push`, `push 270`, `push c` | push back onto the nearest taxiway, with the nose to the west, onto taxiway C |
| `taxi 28l` | taxi to runway 28L, whichever way is best |
| `taxi f1 e1 28l` | taxi along F1 and E1 to runway 28L |
| `taxi n fo @311l hs 16` | taxi along N and FO to stand 311L, and stop before runway 16 on the way |
| `hold`, `res` | stop, go on |
| `cross 16` | cross runway 16 |
| `tspd 15`, `tspd normal` | taxi at 15 knots at most, at its usual speed |
| `pos` | line up and wait |
| `cto`, `cto 280` | cleared for takeoff, and then heading 280 |
| `ctoc` | cancel that |

| In the air | |
|---|---|
| `fh 280`, `tl 280`, `tr 280` | heading 280: the short way, left, right |
| `cm 5000` | climb or descend to 5000 feet |
| `spd 210` | fly 210 knots |
| `app 28l` | turn onto the final of 28L from this heading, and land |
| `eld 28l`, `erd 28l` | join the left or right downwind |
| `ga` | go around |
| `dct banor` | direct to BANOR, and from there on along its flight plan |
| `rejoin` | back to its flight plan |
| `star lumi2r 28l`, `dvia` | fly this arrival, descend as it says |
| `expect ils 28l`, `app ils 28l` | expect this approach, cleared for it |
| `hfix banor` | hold at BANOR |
| `tg`, `fs` | touch and go, full stop |
| `exit n6`, `el`, `er` | after landing leave the runway at taxiway N6, to the left, to the right |
| `ext`, `tb` | extend this leg, turn base now |

| The lesson | |
|---|---|
| `p`, `un` | pause, go on |
| `back 60`, `skip 60` | a minute back, a minute on |
| `departures 6`, `arrivals 28r 6 5` | many aircraft at once |
| `taxispeed 15`, `taxispeed normal` | all aircraft taxi at 15 knots at most, at their usual speeds |
| `sq 2345`, `id` | squawk, ident |
| `say 118.600 TEXT` | the pilot says this on 118.600 |
| `del`, `delall` | delete this aircraft, or all of them |
| `save NAME`, `resume NAME` | keep the lesson, bring it back |

| Keys | (on a Mac Cmd in place of Ctrl) |
|---|---|
| F1 | all keys |
| F2 | the next aircraft that waits for you |
| Ctrl+P | pause, go on |
| Ctrl+T | taxi |
| Ctrl+N | add aircraft |
| Esc | close, clear, let go |

## More

- [The sweatbox](sweatbox.md): how sessions, files and frequencies work, limits, and settings for the server
- [All commands](sweatbox-commands.md)
- [The airport and scenario editors](sweatbox-editors.md)
- [The window and the terminal](client.md#the-sweatbox-window)
- [The file formats](sweatbox-files.md)
