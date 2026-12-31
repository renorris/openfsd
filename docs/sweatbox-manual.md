# The sweatbox manual

This manual takes you from nothing to your first training session, one step at a time. It needs no experience with
simulators for instructors, and none with openfsd.

**In a sweatbox, the server flies the aircraft.** An instructor tells them what to do, and a student works them as
air traffic control, on the client they always use.

| You are | Read |
|---|---|
| an **instructor** and new here | [What you need](#what-you-need), then [your first lesson](#your-first-lesson): about 15 minutes |
| an instructor who has done that | [Exercises to try](#exercises-to-try), [more than one airport](#more-than-one-airport), [your own scenario](#your-own-scenario), [routes and approaches](#routes-and-approaches) |
| at home in **EuroScope, vatSys or VRC** | [Staying in your controller client](#staying-in-your-controller-client) |
| a **student** | [For students](#for-students): it is short |
| an **administrator** | [Switching it on](#switching-it-on) |
| looking for one thing | [When something does not work](#when-something-does-not-work), [cheat sheet](#cheat-sheet) |

## What you need

- **A server** running openfsd, with the sweatbox [switched on](#switching-it-on).
- **An account** on it with the rating I1 or higher. The administrator can ask for another rating.
- **The openfsd client**, on Windows, macOS or Linux ([getting it](client.md)). The sweatbox is part of it: there is nothing else to
  install.
- **An airport.** An administrator can give the server the airports of the world. Then you type the code, and there it is. The first lesson has
  Dublin as a file, so it works without them too. The `.apt` files you have from TWRTrainer [work as well](#coming-from-twrtrainer).

### Switching it on

*For administrators, once.*

1. Start the openfsd client, sign in with your administrator account, and press **Open sweatbox**.
2. The window says *The sweatbox is off*. Press **Turn on sweatbox**.

It stays on when the server restarts. Who may use it is on the page **Settings**, at the left: type the number of a **Rating**, such as 8
for I1, and press **Set**.

## Your first lesson

You will send one aircraft from its stand into the air, and bring another one in.

### 1. Get the practice files

Download these two, and remember where you saved them:

- the airport: [EIDW.airport.json](examples/sweatbox/EIDW.airport.json) ([where it is from, and its licence](examples/sweatbox/README.md))
- the aircraft: [EIDW.scenario.json](examples/sweatbox/EIDW.scenario.json)

On GitHub, open the link and press *Download raw file*, at the top right of the file.

### 2. Open the sweatbox

Start the openfsd client and press **Open sweatbox**. A new window opens, and asks where you want to start.

![The first page: a field for the airport, and below it what is on the server](images/sweatbox/start.png)

Later this is all you do: type the code of an airport and press Enter. For this lesson you have two files.

### 3. Load both files

1. Drop `EIDW.airport.json` on the window. It opens in the editor for airports. Choose **File > Use in the session**. A session starts, and
   you see the airport. A form to add aircraft opens too: you do not need it yet.
2. Press **Session** at the top right, **Scenarios**, **Add from a file...**, and choose `EIDW.scenario.json`.

The next time both are on the server: type `EIDW` for the airport alone, or press **Start** beside the scenario.

Your aircraft are there, and everything is **paused**: the clock is amber, and so is the edge of the map. Nothing moves until you want it
to, so take your time to look around.

At the right of the map is the **briefing**: what the author of the scenario wrote for you. It closes when the lesson begins.

![The window: the list of aircraft, the map, and the buttons for the aircraft that is selected](images/sweatbox/control.png)

- **Left:** all aircraft, and what each one is doing. Those that wait for you are on top.
- **Middle:** the airport. Turn the wheel to zoom, and drag to move.
- **Right:** the aircraft you clicked: what it does, and buttons for what you can say to it now. The blue one is the likeliest.
- **Bottom:** what the pilots report, and a line to type in. You can leave that line alone for now.
- **Top:** pause and the time, the airport that you are looking at, its active runway and the wind, and at the right **Back 30 s**, **Add** and **Session**. Everything that
  you do not need all the time is under **Session**.

**The active runway and the wind** are on one button at the top, such as *28R · 280/12G24*. The wind is the real one at the airport now, and the runway
follows it. For this first lesson, click it, press **No wind**, and close it with Esc. Then it is never too strong for the runways that you use here.

**Amber means "waiting for you"**: for a clearance to taxi, to cross a runway, to take off, to descend or to land. F2 goes to the next aircraft that waits.

### 4. Push it back

1. Press **Continue** at the top left. The clock runs.
2. Click **EIN123**, on the list or on the map. It is parked at stand 401R, with its nose to the terminal.
3. Turn the wheel over it to see more of the place around it.
4. Press **Push back...**. The two thin lines go where the tug pushes it, tail first, and the outline shows how it will stand on the taxiway
   behind it. Its nose has to point the other way, towards the runway: click the taxiway just to the left of the outline.
5. Press **Send**.

![Pushing back: two thin lines from the stand to the taxiway behind it, and the outline of the aircraft at their end](images/sweatbox/push.png)

After about a minute it says *Pushed back, ready to taxi*, and waits.

### 5. Let it taxi

1. Press **Airport**, at the top right of the map, to see all of it again.
2. Press **Taxi...**, and click the sign **28L**. openfsd finds the way there and draws it in blue. The banner at the top of the map says what
   you can do next.
3. Press **Send** in the banner.

You can also choose the way yourself: click taxiways one after the other, and the runway last. In the picture that was **F1**, **E1**, then
**28L**. openfsd fills in what is between them. A light line shows what the next click will add.

- **Or draw it:** hold the mouse button down on the aircraft or on a taxiway, and drag along the taxiways.
- **Not what you wanted?** Backspace takes back the last click. You can also drag a point you clicked to another place. **Cancel** drops
  the whole route.
- **Stop somewhere on the way?** The route ends where you clicked last. Send it, and the aircraft waits there.
- **An amber bar** is where it holds short. There is one before every runway on the way. A right-click on a taxiway adds another.

![Choosing the way to the runway: it is blue, with a bar where the aircraft will stop](images/sweatbox/taxi.png)

EIN123 taxies by itself. **The green line is what it still has before it.** Select any aircraft that taxies to see where it is going. The
bar across the line is where it will stop.

![On its way: the rest of the route is green](images/sweatbox/route.png)

It never enters a runway without being told. After a minute and a half it turns amber: *Holding short of 28L*. The
line is also the one of runway 16, which crosses there, so it waits for both.

*Too slow for you?* Press the arrow beside **Back 30 s** at the top, and choose **1 min** under **Forward**.

### 6. Let it take off

1. Press **Line up and wait**. It rolls onto the runway and waits there. That takes half a minute or so.
2. Press **Cleared for take-off 28L**.
3. When it is in the air, click the number under **ALT**, type `5000` and press Enter. It climbs to 5000 feet.

You can also press **Cleared for take-off 28L** at once: then it lines up and goes without stopping.

### 7. Bring one in

1. Press **Add** at the top.
2. Choose **On final**. The runway is **28R** already, because that is where the others land. Leave the rest as it is.
3. Press the blue button **Add**.

![Adding aircraft: choose what it is and where it begins](images/sweatbox/add.png)

A new aircraft appears on the approach, behind BAW834, which came with the scenario. The form closes, and the new one is selected.

4. Both are amber: *Final 28R, not cleared to land*. Press **Cleared to land 28R** for each of them, at the right or on the list.
5. BAW834 lands, leaves the runway and waits, amber, for you to say where to park. Click it, press **Taxi to a stand...** and click one.
6. If runway 16 is on the way, it stops before that and turns amber again: press **Cross 16**.

Then it parks, and stays on its stand. An aircraft lands without your clearance too: it is amber so that you and your student do not forget it.

You can also say all of this before it has stopped. While it is on final, press **Exit at...**: blue rings show where it can leave the
runway, and you click one. **Then taxi...** and a click on a stand let it go there without waiting. Both also work while it rolls along the
runway.

### 8. Go back in time

Press **Back 30 s**. Everything is as it was half a minute ago, and paused. The arrow beside it goes back further. This is the best thing
about a sweatbox: when a student makes a mistake, go back, talk about it, and let them try again. You can go back up to 15 minutes.

### 9. Save, or end it

- **To go on another day:** press **Session > Saved sessions**, type a name and press **Save**. The same page brings it back, exactly as it was.
- **To end it:** press **Session**, and **Close session...**. All its aircraft disappear.

If you just close the window, the session waits for you: it pauses after two minutes, and after an hour it is saved by itself and closed.

That was everything you need to teach. The rest is practice.

## With a student

1. Ask the student to connect as always, for example as `EIDW_GND`. They see your aircraft like any others.
2. Agree on how you talk. Most instructors play the pilots by voice. In text, press **More...** and choose **Let the pilot say...**: the
   student reads it as if the pilot had written it.
3. The student speaks, and you do it: *"Shamrock one two three, taxi F1, E1, holding point runway 28L"* becomes your click on **Taxi...**.
4. If you need a moment, press **Pause**. Ctrl+P does the same (Cmd+P on a Mac).

**Two instructors** can share the work. In **Session > Settings**, type the callsign of the other one and press **Allow**. They then find your session under
**Sessions** and press **Join**. Both see what the other does.

**Several classes** can run at the same time, each in a session of its own.

## Exercises to try

You can click all of this. Typed, it is quicker: the line at the bottom of the window is always ready, and completes what you type
with Tab. Rest the pointer on a button, and it shows the command that it stands for, so you learn them as you go.

| To practise | Do this |
|---|---|
| **a busy ground** | `departures 6` puts six aircraft on free stands, ready to push back. Or press **Add**, **On a stand**, and choose **How many** |
| **pushing back** | select one on a stand: `push`. `push facing west` turns its nose there. For RYR45P, `push c facing east` is onto taxiway C |
| **a long push** | **Push back...**, and click the taxiways where the tail goes, one after the other. For EIN123, `push f1 e1` is over F1 onto E1. Its nose turns when you drag from the end of the line |
| **a stream of arrivals** | `arrivals 28r 6 5` brings six aircraft for runway 28R, 5 miles apart. **Add**, **On final** does the same |
| **the traffic circuit** | `add v s p @GA2 c172` puts a small aircraft on stand GA2. Select it: `taxi 16`, then `ctomlt` (take off left circuit) and `tg` (touch and go, round after round) |
| **sequencing in the circuit** | select one on downwind and press **Extend downwind**, **Short approach** or **Right 360**, the circle away from the runway |
| **a change of runway** | select one in the circuit, and click another runway under **Traffic circuit**. It flies over into the circuit of that one |
| **radar vectors** | `add i l j -90 20 5000` puts a jet 20 miles east at 5000 feet. Select it, fill in 250 under **HDG** and 3000 under **ALT**, and press Enter. When you like where it is heading, press **Cleared approach 28R**. Typed: `fh 250`, `cm 3000`, `app 28r` |
| **going around** | select one on final and press **Go around** |
| **giving way** | select an aircraft that taxies, press **Give way to...** and click the other one, on the map or in the list. Then press **Send**. It waits where their ways meet |
| **a runway to cross** | `add i l j @618r` puts a jet on the west side. Select it: `taxi @311l`. It holds short of runway 16 until you say `cross 16`. With wind from the west the same runway is called 34: that is the direction in use. Both names work |
| **leaving the runway** | select an arrival on final for 28R: `exit n6`. When it has landed: `taxi @311l`. It taxies on from N6 without stopping. When it is too fast for the taxiway you name, it says which ones it can take |
| **another runway in use** | click the wind at the top, and choose the runway under **Active runway**. **Automatic** lets it follow the wind again |
| **a strong wind** | click the wind at the top. In the row **Ground**, type 280 and 30, and press Enter. The cross beside it brings back the real wind |
| **a runway that is taken** | tell one to line up while another is on final, and see whether the student notices |
| **an emergency** | select an aircraft: `sq 7700`, then `say 118.600 mayday, engine failure, request immediate return`. To bring it back: `return` |
| **something that happens later** | `in 120 ga`: the selected aircraft goes around in two minutes, if it is on final then |

What the letters after `add` mean: `v` or `i` for VFR or IFR, then small, small+ (a little larger), large or heavy (`s m l h`), then
piston, turboprop, jet or helicopter (`p t j h`), then where. The button **Add** writes this for you.

[All commands](sweatbox-commands.md) have a page of their own, and `help` lists them where you are.

## When an aircraft is stuck

Sooner or later two of them meet nose to nose, or one stands where no taxiway is. You can lead an aircraft by hand to any place you like.

1. Select it, and press **Taxi...** or **Change the route...**.
2. Hold Shift, and click where it is to go, one point after the other. It goes straight from each to the next, on a taxiway or not.
   Backspace takes the last point back.
3. To let it go on along the taxiways, let Shift go and click the runway or a stand.
4. Press **Send**.

![Leading an aircraft by points: three clicks round the grass, and onto the apron](images/sweatbox/points.png)

An aircraft that stands with another one in front of it can also go back: **Push back...** works on taxiways too.

### An aircraft that has to come back

An aircraft has taken off for another airport, and you want it back here: it has an emergency, or your lesson goes on without it.
Select it and type `return`. You can also type it as on the radio: `return to the field`.

1. It gives up its route, and this airport is its destination. It flies to where the approach begins and holds there. The answer
   says how high: *It flies to GERPA for ILS 28L and holds there at 4000 ft. To clear it: app*
2. Give it vectors if you like: `fh 100`, `cm 3000`.
3. When it is to land, type `app`.

- For another runway or approach: `return 10r`, `return ils 28r`.
- A VFR aircraft or a helicopter flies the traffic circuit and lands without `app`.
- On its take-off roll it takes off first and then comes back. To stop it on the runway instead: `ctoc`.
- Without navigation data it flies back and circles over the airport. To land it: `app 28l`.

`app 28l` alone also brings it back at once, without waiting. `dct` and the code of the airport takes it overhead, to wait there.

## More than one airport

A session is not tied to one airport. Dublin and Cork can be in the same one, with aircraft that fly from one to the other. You look after as
many of them as you like, and the others run by themselves.

![The list under the airport's button: the airports of this session, with their aircraft](images/sweatbox/airports.png)

The other airports in this picture are invented.

### Go to another airport

1. Press the button with the airport's name, at the top. Ctrl+K does the same (Cmd+K on a Mac).
2. Type its code or a part of its name, and press Enter.

The map goes there. An airport that the session did not have is loaded. One that an aircraft flies to comes by itself.
F3 goes to the next one that you work.

- **To look only,** press Shift+Enter. The airport **runs by itself** then: aircraft that land there taxi in and park without you.
- **To take it over,** press **Work here**, beside the airport's button. From then on its aircraft wait for your clearances.
- **To give it back,** open the list again and press **Let ... run by itself**.
- **To see everything at once,** press **Whole session** in the same list. Each airport is a small ring there. Double-click one to go to it.
- **All other airports of the world** are small circles on the map, if the server has them. Double-click one to go there, or zoom in on it.
  **Layers**, then **Airports**, switches them off.

### Work at several of them

- **The list at the left has all aircraft,** wherever they are. Those that wait for you are on top. The code of the airport is at the right of
  each. Click one, and the map goes there. F2 goes to the next one that waits, at whatever airport.
- **To add aircraft,** press **Add**. **Airport** is the one that you are looking at. Choose another one there, or go there first.
- **For one airport alone,** type its code into the search over the list. The button beside it has the order **By airport**.
- **In a command** the code stands in front of the runway or the stand: `add i l j eick/16 8`, `add i l j @eick/12`.

## Your own airport

You rarely need this: the airports that a server can have are those of X-Plane 12, and good as they are. But sometimes a taxiway is missing, or your airport is in no
simulator.

Press **Session**, then **Edit an airport**. The editor opens with the airport that you were looking at. **Control** at the top left goes back.
To begin with another one, choose **File > New**. There are three ways:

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
6. **Save**. It is on the server then, for every session, and comes before the one of X-Plane. If your session has this airport, the window asks
   whether to use the new one now. Without a server you get a file on this computer.

You cannot break anything: **Undo** takes back every step, and the window keeps a copy of your work if the computer crashes.

[The guide to the editors](sweatbox-editors.md) goes through this in more detail.

## Your own scenario

A scenario is the list of aircraft a lesson starts with. Press **Session**, then **Edit a scenario**, type the airport's code and press
**Create**.

![The scenario editor: a map, and a table with one row for each aircraft](images/sweatbox/scenario.png)

It works like a spreadsheet, one row for each aircraft.

1. Type a **callsign**, a **type** and a **place** in the empty row, with Tab between them. The rest is filled in for you.
2. The place is a stand (`101`) or a final (`final 28L 8`, for 8 miles out). You can also drag the aircraft on the map.
3. Under **After**, write when it should appear: `5:00` is five minutes into the lesson.
4. In a hurry? **Add many** makes a whole wave of departures or arrivals.
5. **Load into session** saves it on the server and starts it, paused. **Save** only saves it.

Your `.air` files from TWRTrainer open here too. Drop one on the window.

## Routes and approaches

Aircraft can fly departures, arrivals, airways and approaches, and go direct to any fix. For that the server needs **navigation data**.
openfsd has none of its own: one of you takes it from Navigraph, or from X-Plane, and all instructors on the server can use it, for every airport.

The airport in these pictures is invented, and so are its fixes.

### Import navigation data

1. Press **Session** at the top right, then **Navigation data**. If your session uses data already, there is nothing to do.
2. **With Navigraph:** press **Choose file...**. The file you need is **`xplane12-native-2613-r1.zip`**, the one for X-Plane 12, with the numbers of the
   current cycle. When it is in your folder *Downloads*, it is at the top, marked *choose this one*: press Enter. You do not need X-Plane, and
   you do not have to unpack it.
3. **With X-Plane 11 or 12 on this computer:** it is in the list already. Press **Import** beside it.

That is all. It is on the server now, for all airports, and nobody has to do this again. When there is a new cycle, one of you downloads the new
file and chooses it in the same way. [More about it](client.md#navigation-data), also about other files.

**All instructors on the server can use what you import.** Check that the licence of your data allows that
([more about it](sweatbox.md#navigation-data)).

### See where it flies

Select an aircraft in the air. Its flight plan is at the right, below the buttons.

![An arrival: the route on the map, and its legs in the list](images/sweatbox/flightplan.png)

- **The bright line** is what it flies now, the calmer green one is what comes. **Dashes** are what it is not cleared for yet.
- **Amber dots** are a gap: the arrival ends there, and it waits for your heading or **Direct to...**.
- **Under a name** are its limits. A line under the number is *at or above*, a line over it is *at or below*.
- **A ring with T/D** is the top of descent: where the aircraft has to leave its cruising altitude. Two minutes before it, an aircraft that nobody has
  told to descend turns amber. Press **Descend via...** or **Descend to...**. Tell it earlier if you like: with **Descend via...** it stays up until the
  ring, and then goes down by itself.

### Give the IFR clearance

When your student clears an aircraft on a stand, you write down what they say, and it flies that.

1. Select the aircraft and press **IFR clearance...**, or Ctrl+L. The departure of its flight plan is filled in, and so is the squawk code when the student has
   assigned one in their client.
2. Write what else you hear: **Tab** goes to the next field. "Climb via SID except maintain 10000" is `10000` under **Altitude**.
3. Read the line **Read back** to your student, or make a mistake in it on purpose.
4. Press Enter. The panel now says **Cleared**, and what for. Click that to change it.

It taxis and takes off without a clearance too. [What each field does](client.md#the-ifr-clearance).

### Change the route

1. Click the text under **Flight plan**, or press Ctrl+E.
2. Change it as you like: add a fix, take one out, or write another airport at the end. The map shows the new route in blue.
3. Press Enter. The aircraft flies it.

Esc drops your changes. This works for every aircraft at any time, also at the stand.

### Choose an approach

1. Press **No approach**, or the approach that is there.
2. Choose the runway, and rest the pointer on an approach. The map shows in blue what it would add.
3. Click it, and choose where it begins. **Vectors** means that you bring it to the final yourself.
   Numbers that you have filled in under **HDG**, **ALT** and **SPD** go along, and stand on the buttons.
4. **Expect** tells it what is coming. When you want it to fly that, press **Cleared ILS 28L**.

![Choosing an approach: what it adds to the route is blue](images/sweatbox/approach.png)

Arrivals and departures work the same way. **Descend via** lets it descend as the arrival says.

### Send it direct

Drag from the aircraft to a fix. The blue line is what it will fly, and what it leaves out fades. Let go to send it.

![Direct to a fix: the new way is blue, and what it replaces fades](images/sweatbox/direct.png)

- **To see all fixes,** press **Layers**, at the top right of the map, and choose **Fixes**.
- **More for a fix:** right-click it, for example to hold there.
- **After the fix** it goes on along its flight plan, also when the fix is not in it.
- **You gave it a heading?** Then **On course** brings it back to its flight plan. Rest the pointer on it to see where.

### A session for center or approach

Your student works a center or approach position? Then the aircraft should be on their way already.

1. Press **Add**, then **On a route**.
2. Paste the route, as it stands in a flight plan. The map shows it, and in blue the aircraft that will come.
3. The aircraft begins at a place that fits: shortly before the arrival, or where it comes into your area. To move it, click the route on the map.
4. For a stream, choose **How many** and **Spacing**.
5. Press **Add**. They fly on by themselves, along the route, up and down as it was filed.

![Three aircraft on an arrival, before they are added](images/sweatbox/onroute.png)

- **The next time** your route is in the list **Used before**.
- **By text** it is `add rte SOKRA UX14 LUMIX LUMI2R XXDB` for one, and `arrivals 4 8 rte ...` for four, 8 miles apart. There are
  [more ways to say where](sweatbox-commands.md#in-the-middle-of-a-flight), such as `add lumix-20 rte ...`.
- **To prepare such a session,** press **Session**, then **Edit a scenario**. Give each aircraft a route, choose **Route** under **Where it is**, and write under
  **Begins** where it is at the start: `LUMIX-20`. With **After** the next ones come later.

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

- **Your files work.** Open `.apt` and `.air` files anywhere a file is asked for. They are never changed: *Save* puts what you made of them on the server, or
  in a new file beside them when there is no server.
- **Your commands work**, with the same names and meanings.
- **What is new:** the server does the flying, so nobody's computer has to; several instructors in one session; going back in
  time; `arrivals` and `departures` for many aircraft at once; saved sessions; and editors for both kinds of files.
- **For friends who still use TWRTrainer**, both editors have **File > Export for TWRTrainer**. They tell you what the old format cannot
  hold.

## When something does not work

| You see | It means | Do this |
|---|---|---|
| *This network has no sweatbox* | the server is too old, or part of a network of several servers | ask the administrator. The two editors, under **Session**, work all the same |
| *No airport has this code or name* | the server has no such airport | type its code with four letters. Or [draw it](#your-own-airport) |
| *This server has only the airports of its library* | nobody has added the airports of the world | an administrator adds them in the server's web settings. Airports on the server, and [your own](#your-own-airport), work without them |
| an airport has no taxiways or stands | the server has no layout of it | [draw it](#your-own-airport) |
| *The sweatbox is off* | nobody has switched it on | an administrator [switches it on](#switching-it-on) |
| *Your rating is too low* | the sweatbox takes a higher rating than yours | an administrator changes your rating, or the one it takes |
| nothing moves, and the clock is amber | the session is paused | press **Continue** |
| an aircraft is amber | it waits for you | select it, and choose one of its buttons |
| a button is grey | it cannot be done now | rest the pointer on it: it says why |
| *It has to be on final for this*, *It has to be in the air for this* and the like | this aircraft cannot do that now | look at what it is doing, on the list |
| *FO and K do not meet, so it found a way between them* | you left something out, and it goes on all the same | look at the green line. If you want another way, press **Change the route...** |
| *EIN123: not added, because the callsign is taken* | somebody online has this name: often an aircraft of an older session of yours that still runs | press **Session**, join the old one and close it |
| *Waiting for RYR45P* | it was told to let that one go first | nothing, it goes on by itself. To end it: `res` |
| two aircraft stand nose to nose | neither can get past the other | [lead one round it](#when-an-aircraft-is-stuck), push one back, or type `pass`: it goes through |
| an aircraft stands in the grass, or between the taxiways | it was put there or stopped there | [lead it out](#when-an-aircraft-is-stuck) |
| *It cannot slow down in time for taxiway N4* | it is too fast, or too close | choose one of the taxiways that the answer names |
| aircraft taxi too fast or too slowly for your lesson | each type has its usual speed | **Session > Settings**, **Taxi speed**. For one aircraft, press **More...**, then **Taxi speed...** |
| an aircraft flies away and does not come back | it follows its flight plan to another airport | [bring it back](#an-aircraft-that-has-to-come-back): `return` |
| an aircraft circles and does not land | it waits for its approach clearance | `app 28l` |
| *its heading does not lead to the final* | cleared with vectors, but it flies past or away from the final | give it a heading that crosses the final, or `app 28l` without `vectors` |
| *Is 20 the heading, or a number of degrees?* and other questions | what you typed can mean two things | type it as the question shows |
| *It is free to choose its speed again* | an approach clearance ends the speed that you gave | give it again, with an end: `spd 180 until 5` |
| an arrival disappeared | it reached its stand, and arrivals are deleted then | `autodel off` keeps them, or **Session > Settings**, **Delete arrivals after they park** |
| arrivals fill all the stands | they stay when they have parked | `autodel on` deletes them, or **Session > Settings**, **Delete arrivals after they park** |
| the connection is gone | the session goes on, on the server | wait: the window comes back by itself |
| *There is no navigation data for this airport* | aircraft can only fly headings and traffic circuits here | [import it](#import-navigation-data) |
| an aircraft on a heading does not fly where its nose points | the [wind](sweatbox.md#wind) carries it along | give it a heading more into the wind, or type `wind none` |
| you made a mistake | | **Back 30 s** |

## Cheat sheet

Select an aircraft and type. For another one, put its callsign and a comma in front: `EIN123, hold`. The words of a controller work
too: `turn left heading 200, descend and maintain 4000`.

| On the ground | |
|---|---|
| `push`, `push facing west`, `push c` | push back onto the nearest taxiway, with the nose to the west, onto taxiway C |
| `push f1 e1 facing east` | push back over F1 onto E1, with the nose to the east |
| `push link1, pull forward abeam 402r` | push back onto LINK1, and then forward to beside stand 402R |
| `taxi 28l` | taxi to runway 28L, whichever way is best |
| `taxi f1 e1 28l` | taxi along F1 and E1 to runway 28L |
| `taxi n fo @311l hs 16` | taxi along N and FO to stand 311L, and stop before runway 16 on the way |
| `hold`, `res` | stop, go on |
| `hs 16`, `hold short` | go on, and stop before runway 16, before the next runway |
| `cross 16` | cross runway 16 |
| `giveway 45p`, `follow 45p` | let RYR45P go first where their ways meet, and stay behind it as well |
| `behind 45p taxi e1 28l` | taxi, but let RYR45P go first |
| `tspd 15`, `tspd normal` | taxi at 15 knots at most, at its usual speed |
| `clr sid lumi1a cvia 10000 sq 4321` | the IFR clearance: this departure, climb via SID except maintain 10000, squawk 4321 |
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
| `return` | give up the route, come back here, and wait for `app` |
| `dct banor` | direct to BANOR, and from there on along its flight plan |
| `rejoin` | back to its flight plan |
| `star lumi2r 28l`, `dvia` | fly this arrival, descend as it says |
| `expect ils 28l`, `app ils 28l` | expect this approach, cleared for it |
| `hfix banor` | hold at BANOR |
| `tg`, `fs` | touch and go, full stop |
| `exit n6`, `el`, `er` | after landing leave the runway at taxiway N6, to the left, to the right |
| `ext`, `tb` | extend this leg, turn base now |
| `follow 45p` | in the circuit: land behind RYR45P, and turn base when there is room |

| The lesson | |
|---|---|
| `airport eick`, `airport eick off` | work at this airport too, let it run by itself |
| `p`, `un` | pause, go on |
| `back 60`, `skip 60` | a minute back, a minute on |
| `departures 6`, `arrivals 28r 6 5` | many aircraft at once |
| `add rte ROUTE`, `arrivals 4 8 rte ROUTE` | on their way along a route: one, or four that are 8 miles apart |
| `taxispeed 15`, `taxispeed normal` | all aircraft taxi at 15 knots at most, at their usual speeds |
| `wind`, `wind 270/15g25`, `wind none` | how the wind is, another one, none |
| `sq 2345`, `id` | squawk, ident |
| `say 118.600 TEXT` | the pilot says this on 118.600 |
| `del`, `delall` | delete this aircraft, or all of them |
| `save NAME`, `resume NAME` | keep the lesson, bring it back |

| Keys | (on a Mac Cmd in place of Ctrl) |
|---|---|
| F1 | all keys |
| F2 | the next aircraft that waits for you |
| F3 | the next airport that you work |
| Ctrl+K | go to an airport |
| Ctrl+P | pause, go on |
| Ctrl+T | taxi |
| Ctrl+L | the IFR clearance |
| Ctrl+E | change the flight plan as text |
| Ctrl+N | add aircraft |
| Esc | close, clear, let go |

## More

- [The sweatbox](sweatbox.md): how sessions, files and frequencies work, limits, and settings for the server
- [All commands](sweatbox-commands.md)
- [The airport and scenario editors](sweatbox-editors.md)
- [The window and the terminal](client.md#the-sweatbox-window)
- [The file formats](sweatbox-files.md)
