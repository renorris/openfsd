# The airport and scenario editors

[The sweatbox](sweatbox.md) needs two things: an airport with its runways, taxiways and stands, and a scenario, the list of
aircraft an exercise starts with. The openfsd client has an editor for each, in its
[sweatbox window](client.md#the-sweatbox-window): press **Session**, then **Edit a scenario** or **Edit an airport**. **Control** at the top left goes
back to the session, and the button at the top right to the other editor. What you have open stays open.

You rarely need the one for airports: those of X-Plane 12 come into a session [by themselves](client.md#the-airports-of-a-session).

They work without a network too: `openfsd-client --sweatbox` opens the window with them alone. If you have never used the sweatbox,
begin with [the manual](sweatbox-manual.md).

- [What both have in common](#what-both-have-in-common)
- [Your work is safe](#your-work-is-safe)
- [An airport](#an-airport): [from nothing](#from-nothing), [from X-Plane's data](#from-x-planes-data),
  [from an .apt file](#from-an-apt-file), [the tools](#the-tools)
- [A scenario](#a-scenario): [step by step](#step-by-step), [the table](#the-table), [places](#places),
  [many aircraft at once](#many-aircraft-at-once), [the time line](#the-time-line)
- [Into the session](#into-the-session)
- [For TWRTrainer](#for-twrtrainer)
- [Keys](#keys)

## What both have in common

- **File** at the top left has *New*, *Open*, *Save on the server*, *Save as a file*, and what goes into the session. You can also drop a
  file on the window. It opens openfsd's own files and TWRTrainer's, and sees by itself what a file is.
- **Undo** and **Redo** take back every change, one step at a time. Dragging something is one step, however long it takes, and so is
  what you type in a field.
- **Problems**, the last tab at the right, lists what is wrong while you work: red for what aircraft cannot use, amber for
  what looks doubtful. A click on a line shows the place. Many have a button that puts it right, and *Fix all* does all of those at once.
- A button that is grey says why when the pointer rests on it, or when you click it.
- What you type is taken when you leave the field. If it cannot be right, it stays in the field, red, and the reason
  stands beside it. Nothing else changes until you put it right or press Esc.
- On a Mac it is Cmd wherever this page says Ctrl.

## Your work is safe

- **Save** puts your work on the server, in its library, where every session finds it. That goes for a new airport or scenario, for one from the
  server, and for a file that you opened from this computer: the file stays as it is. The name there is in the panel *Airport* or
  *Scenario*, under *On the server*. Before it replaces another file of yours, you are asked.
- **An airport that the session has** is not changed by saving. The window asks whether to use the new one now. That is refused while
  aircraft are at the airport.
- **File > Delete on the server** deletes the file there, if it is yours. What is open stays.
- **File > Save as a file** (Ctrl+Shift+S) writes a file on this computer, in openfsd's own format: `NAME.airport.json` or `NAME.scenario.json`.
- **Without a connection** to a server, *Save* writes the file on this computer too. If you opened a TWRTrainer file, the new file goes
  beside it, and the `.apt` or `.air` stays as it is.
- Before you close the window or open another file, you are asked about unsaved changes.
- While there are any, the window keeps a copy in the folder of its settings, a few seconds behind you at most. After a crash or a power cut,
  the editor offers it at the next start: *Restore* or *Delete work*. What was typed in a field and not taken yet is in it, too.
- If a file has something that openfsd cannot read or has to read differently, the bar says so beside the name, for example
  *2 parts not read*. A click on that lists them, with the lines. Saving a file without these parts asks first.

## An airport

### From nothing

1. In the airport editor, under *Draw it yourself*, type the airport's code and where it is, such as `EIDW` and
   `53.42 -6.27`, and press *Begin*. The map opens there. It shows the coast, to find the place.
2. **Runways.** The tool *Runway* is on. Click one end, then the other. The number comes from the course and the
   magnetic variation. A click on a runway with the tool *Select* shows what is known about it: names, width, how far in the
   thresholds are, and the side aircraft leave it to.
3. **Taxiways.** Press T. Click point after point, and Enter or a double-click at the end. *Next name* is what it will be called.
   When the line comes near another, the pointer catches it, so that both meet.
4. **Look for the green dots.** Aircraft can turn from one line to another where there is one. That is wherever lines cross, or pass
   within 100 feet of each other. *Connect* in the panel makes the points that are missing, and so does the button in *Problems*.
5. **Stands.** Press P and click where aircraft stand. The numbers go on by themselves: after 101 comes 102. Aircraft stand
   with the nose away from the taxiway. Drag the handle of a stand to turn it, and the next ones point the same way.
6. **Holding points**, if you need them: press H and click on the taxiway. The nearest runway is the one it is for. Without
   any, aircraft stop at the usual distance.
7. **The rest** is in the panel *Airport*: name, elevation, airlines, the traffic pattern and the magnetic variation.
   *Use ... (model)* sets the variation from the World Magnetic Model. `W` means that the compass needle points west of true
   north there: headings on the compass are then larger than true ones.
8. **Try a route.** Press W, click a stand, then click taxiways and a runway in the order to take them, or type the way: `F B4 28L`. The
   map shows how an aircraft would go, or the card says why it cannot. A light line shows what a click where the mouse is would make of
   it. On a taxiway the route ends where you clicked, until you click the next one.
9. *Save*.

### From X-Plane's data

If you have X-Plane 11 or 12, you have a file with nearly every airport of the world, `apt.dat`. openfsd reads it and makes an
airport from it that you can use at once or go on editing.

1. Press *Find an airport* in the empty editor, or choose **File > From X-Plane's data**.
2. If there is an X-Plane in one of the usual places, its file is used. Otherwise press *Choose the file*. In X-Plane 12 it is in
   `Global Scenery/Global Airports/Earth nav data`. Any other `apt.dat` works, also one with a single airport.
3. The airports are listed once for a file, which takes a moment. You can stop it, and you can go on
   working meanwhile. The next time the list is there at once.
4. Type a code or a part of the name. Up and Down go through the list.
5. The airport is shown as it would be. Above the map stands what the file has and what comes of it. Below, on the left, choose what to take: gates,
   hangars, other stands, holding points, pavement, routes without a name, and how closely lines follow the curves. On the right is what
   was left out, renamed or guessed.
6. *Use this airport* opens it as a new airport that is not saved yet. If another one is open with unsaved changes, you
   are asked first.

The signs of the airport stay on the map behind your drawing, and so do stands and pavement you did not take. They are there to compare
and to trace over, and do not go into the file. **Show** on the map, *X-Plane's data*, hides them.

*Trace over it* puts what the file has behind the airport that is open, and changes nothing in that. Use it to correct an airport of your own, or
to draw one that has no usable taxi routes in the data.

**The licence.** The openfsd client comes with none of this data: it reads your own copy. X-Plane's airports are under the GNU General Public License,
version 2 or later, and an airport made from them is too. A line in the airport's notes says where it is from. Leave it there
when you pass the airport on. What is in the data and what is made up is in
[Sweatbox files](sweatbox-files.md#airports-from-x-planes-data).

### From an .apt file

Open it like any other file. Then look at *Problems*: files made by hand often have taxiways that end just short of a runway, or a
variation with the wrong sign, and most of that is put right with one click. *Save* puts it on the server as `EIDW`, or, without a server, writes
`EIDW.airport.json` beside `EIDW.apt`.

### The tools

| Tool | |
|---|---|
| **Select** | Click something to choose it, and drag what is chosen, a point or the whole. Shift adds to the choice, and dragging with Shift draws a box. A double-click on a line makes a new point |
| **Taxiway** | Click point after point. With Shift it turns in steps of 15° |
| **Runway** | Click both ends |
| **Stand** | One with each click |
| **Holding point** | Click on a taxiway |
| **Try a route** | Click or type the way |

The right button opens a menu for the thing under the pointer: go on at an end, draw a branch, split, join, turn around, connect, delete.
The panel *List* has everything by name, with a field to search it.

Pavement is only a picture. Aircraft follow the lines.

An airport can have 2000 runways, taxiways, stands and hold points together, and 10000 points in its runways and taxiways. The largest real
ones are far below that. What would be more, or would lay many lines on each other, is not done, and the reason is shown.

## A scenario

### Step by step

1. In the scenario editor, type the code of the airport, and press *Create*. It looks for that airport in the airport
   editor, beside the scenario's file, where it was the last time, in the session and in the server's library. If it finds none, choose
   one in the panel *Scenario*, *Taken from*, *Other*.
2. **The first aircraft.** Type a callsign in the empty row, `EIN101`, and Tab; a type, `A320`, and Tab; a stand, `101`, and Enter. The rest is
   filled in, and can be changed.
3. **More like it.** Press Insert: the next aircraft stands on the next free stand. Or double-click a free stand on the map.
4. **An arrival.** For its place type `final 28L 8`, and it is 8 nautical miles out on the final for runway 28L.
5. **Later ones.** Type `5:00` under *After*, and the aircraft joins five minutes after the start.
6. **First commands** are done as soon as the aircraft is there, such as `taxi F B4 28L`. They are the
   [commands](sweatbox-commands.md) of the sweatbox, with `;` between several, and are completed while you type.
7. *Save*, or *Load into session*.

### The table

It works like a spreadsheet. The arrows move, typing replaces a cell, and Enter goes down.

- **Choose rows** at their number, with Shift for several. With rows chosen, Ctrl+Enter writes what you type in all of
  them. *Fill down* copies the first one's cell to the others.
- **The panel** at the right has everything about the aircraft you are on. With several chosen, what you change there is changed in all of them.
- **Copy and paste** works between files and with other programs. Rows are copied as lines of an `.air` file; those lines
  can also be pasted, and so can cells from a spreadsheet.
- **Sorting** by a column's head only changes the view. The file keeps its order. *Back to the order of the file* brings it back, and *Move up* and
  *Move down* change that order.
- **Words between aircraft**, such as *Arrivals*, are headings for those who read the scenario. Comments in an `.air` file become such rows.
- A column's menu also hides it. A few are hidden at first; what they have is in the panel.

### Places

| Write | |
|---|---|
| `101` | on this stand |
| `final 28L 8` | 8 nautical miles out on the final for 28L |
| `radial 200 6 1500` | on the bearing 200° from the airport, 6 nautical miles out, at 1500 feet |
| `fix DUB-20` | on the route in its flight plan, 20 nautical miles before DUB. `fix DUB` is over it, `fix DUB+5` 5 miles after it. In place of a fix, the name of an arrival or the destination can stand there |
| `route 40%` | on that route, with 40 percent of the way behind it |
| `53.42 -6.27` | there. A point goes in the numbers, and no comma |

Or drag the aircraft on the map: stands and finals catch it, unless you hold Ctrl. The handle at its nose turns it.
A place by name stays right when the airport is corrected later. *Use stand names*, in the panel *Scenario*, finds the names for
aircraft that have only coordinates, as in every `.air` file.

**In the middle of a flight.** *Route* in the panel is for aircraft of a center or approach session. Enter the route in the flight plan, and in
*Begins* where the aircraft is at the start: `DUB-20`. Leave the altitude and the speed empty, and it has those that its flight plan gives it
there. When several aircraft are selected, *Spacing* puts each so far behind the one before. *Duplicate* puts the copy behind the last one on the same
route. The session needs navigation data for this. The map of this editor shows these aircraft in the middle of the airport, because
only the session knows where the fixes are.

### Many aircraft at once

*Add many* makes departures on free stands, a stream of arrivals, or light aircraft in the circuit. Say how many, for which runway, which airlines
and types, and how far apart. They are shown on the map and in a list before anything is changed. *Try others* makes others, and *Add these* puts
them at the end of the table. One Undo takes all of them away again.

### The time line

*Time line*, beside *Table*, shows when aircraft join. Drag one to another time, or move those chosen with Left and Right: half a minute at a time, with Shift five.

## Into the session

- *Load into session* does what *Save* does and starts the scenario, in one step. The session is **paused** then: look
  at it, and press *Continue*.
- If the server has no airport of that code, the one you see goes along with the scenario. If it has one, the session takes that. So when you
  have changed the airport, press *Use in the session*, in the File menu of its editor, before the scenario: that saves it on the server, too. Or
  tick *Keep the airport in the file* in the panel *Scenario*: then the scenario always has its own.
- *Copy the session's aircraft* makes a new scenario of what flies in the session now. Aircraft that have not joined yet are not in it.
- A file may be 1 MB. That is far more than a session holds. If a scenario is larger, saving says so, and you make two of it.

## For TWRTrainer

**File > Export for TWRTrainer** writes an `.apt` or `.air`. Do that only to use it in TWRTrainer. openfsd's own format holds more, and is the
one to keep.

Before anything is written, you see what these formats cannot hold. For an airport that is, among other things, which runway a hold
is for, the heading, size and airlines of a stand, and pavement. In a scenario stands and finals become coordinates, and when an
aircraft joins and its first commands are written so that only openfsd understands them.
[All of it](sweatbox-files.md#what-an-export-cannot-hold) is with the formats. Your own file stays as it is.

## Keys

F1 shows the keys of the editor you are in.

| Both | |
|---|---|
| Ctrl+N, Ctrl+O | new, open |
| Ctrl+S, Ctrl+Shift+S | save on the server, save as a file on this computer |
| Ctrl+Z, Ctrl+Shift+Z | undo, redo |
| Esc | close what is open, stop what is going on |

| Airport | |
|---|---|
| V, T, R, P, H, W | select, taxiway, runway, stand, holding point, try a route |
| Enter | end the line being drawn |
| F2 | rename what is chosen |
| Del, Ctrl+D | delete, duplicate |
| Ctrl+A | choose everything |
| Arrows | move what is chosen by a foot, with Shift by ten |
| F, 0 | see what is chosen close up, or all of the airport |
| +, - | closer, farther |

| Scenario | |
|---|---|
| just type | change the cell, or begin a new aircraft in the last row |
| Enter, Tab | change the cell or go down, go to the right |
| Shift+Down | choose several rows |
| Ctrl+Enter | what is typed, for all chosen rows |
| Ctrl+D | fill down, or duplicate one aircraft |
| Insert | a new aircraft like this one |
| Ctrl+C, Ctrl+X, Ctrl+V | copy, cut and paste rows |
| Del | empty the cell, or delete the chosen rows |
| Ctrl+F | find |
| Double-click, Ctrl+drag | on the map: a new aircraft there, put it anywhere |
