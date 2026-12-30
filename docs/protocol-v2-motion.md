# Protocol v2: the motion contract

This page is normative. It defines:

- the motion state an aircraft or ATC position publishes;
- the one extrapolation function, `model(now)`, that senders, the server and receivers all evaluate;
- when a sender must send (the sender filter) and how precise it must be (demand and tiers);
- how the server validates and forwards updates;
- the bodies of the `STATE` (`0x01`) and `DEMAND` (`0x02`) datagrams from the
  [datagram type registry](protocol-v2.md#datagram-type-registry).

Message framing, sessions and handles are in [protocol-v2.md](protocol-v2.md). The reference implementation is
`src/v2/motion.c` (state and model), `src/v2/filter.c` (filter, tiers, validator, forwarding),
`src/v2/state.c` (bodies and bookkeeping) and `src/v2/fsdmotion.c` (FSD positions). When this page and the code
disagree, the conformance vectors decide ([Conformance](#conformance)).

## Principles

1. **One model.** Every party extrapolates with the same integer function. A sender knows exactly what each
   receiver shows, so it sends only when that drifts from the truth by more than the receiver's budget.
2. **Bit-identical everywhere.** The model uses integers and a fixed sine table only. There is no floating point
   and no libm, so x86, ARM, Windows and every compiler produce the same bits.
3. **Precision on demand.** Nearby observers get centimetres and 30 Hz. Distant ones get metres and a fraction of
   a hertz. The server tells each sender what its nearest observer needs (`DEMAND`).
4. **Latest state wins.** Old updates are never resent: only the newest state of each aircraft matters.

## Units

Every quantity is an integer.

| Quantity | Unit | Type | Range |
|---|---|---|---|
| time (`t0`, `now`) | ms of network time | uint32, wraps every 49.7 days | compare with `diff(a, b)` = `(int32)(a − b)` only |
| latitude | binary angle from the south pole: `(lat° + 90) · 2³² / 360` | uint32 | 0 (south pole) … 2³¹ (north pole) |
| longitude | binary angle: `lon° · 2³² / 360` mod 2³² | uint32 | any; one unit ≈ 9.3 mm at the equator |
| altitude | cm above mean sea level (pressure altitude and the [ground elevation](protocol-v2.md#ground-elevation) are [sent apart](protocol-v2.md#pressure-altitude)) | int32 (24 bits on the wire) | −150 000 … 8 388 607 |
| heading | 16-bit binary angle, true, clockwise from north | uint16 | wraps |
| pitch, bank | 16-bit binary angle; pitch positive nose up, bank positive right wing down | int16 | wraps |
| velocity `vn ve vu` | cm/s, world frame: north, east, up | int32 | \|vn\|, \|ve\| ≤ 120 000; \|vu\| ≤ 50 000 |
| rates: yaw, roll, pitch | rate units of 2⁻¹⁹ turn/s (⅛ attitude unit per second; 1°/s = 1456.36) | int32 | \|r\| ≤ 2²⁰ (720°/s) |
| accelerations: along-track, vertical | cm/s² | int32 | \|a\| ≤ 10 000 |
| sequence number | per aircraft | uint16 | serial arithmetic: `seqdiff(a, b)` = `(int16)(a − b)` |

The latitude and longitude format is the one the FSD registry already uses. A position therefore moves between the
FSD side and the v2 side without re-quantization. The earth is a sphere with circumference `C` = 4 003 017 359 cm
(2π · 6371 km). Velocities are on that sphere. The speeds a simulator gives are on its own earth and can be up to 0.7 %
more, so a sender corrects them before it uses them (the [adapter library](adapters.md) does).

## Motion state

| Field | Meaning |
|---|---|
| `t0` | network time of the simulator frame sampled |
| `seq` | per-aircraft sequence number. It increases by one for every new state the owner publishes; the server renumbers nothing. A program that crashed and resumes its session in a new run must go on above the numbers of the last run, or its states are `STALE` (openfsd's client core saves the number with each resume token and goes on 16,384 above it) |
| `kind` | the model: `STATIC` 0, `LINEAR` 1, `TURN` 2, `FULL` 3 |
| `flags` | `ON_GROUND` 0x01 (receivers place it on their terrain; vertical terms are zero and ignored), `PAUSED` 0x02 (simulator paused; only with `STATIC`), `TELEPORT` 0x04 (slewed or moved: receivers snap, the validator skips its jump check) |
| `lat lon alt hdg pitch bank` | the pose at `t0` |
| `vn ve vu` | `LINEAR` and up |
| `yaw_rate` | `TURN` and `FULL` |
| `acc_along acc_vert roll_rate pitch_rate` | `FULL` only |
| discrete state | lights, configuration, flaps, engines and transponder; see below |

A state is **canonical** when every term its kind does not use is zero, `vu` and `acc_vert` are zero on the ground,
`PAUSED` appears only with `STATIC`, and every value is in range. Only canonical states go on the wire. A decoder
rejects anything else.

**Discrete state.** A change in any of these fields is a send trigger of its own.

| Field | Bits |
|---|---|
| `lights` | 0x01 nav, 0x02 beacon, 0x04 strobe, 0x08 landing, 0x10 taxi, 0x20 logo, 0x40 wing, 0x80 other |
| `config` | 0x01 gear down, 0x02 spoilers/speed brakes deployed, 0x04 reversers deployed; other bits zero |
| `flaps` | 0–100, percent of full travel |
| `engines` | bit *i*: engine *i*+1 running |
| `xpdr_code` | 0–0o7777, four octal digits |
| `xpdr_mode` | 0 standby/off, 1 mode C, 2 ident |

The pilot rating that FSD's `@` carries is not motion state. The server already knows it from the login.

## Time

Network time is the server's clock as the transport's time sync estimates it
([network time](protocol-v2-transport.md#network-time-time_request-time_response)), in milliseconds:
`floor(server_us / 1000)` mod 2³². A client computes it from its own clock plus the estimated offset. It wraps every 2³² ms, about 49.7 days. Implementations order times only by
`diff(a, b)`, never with `<`, so the wrap is harmless as long as compared times are less than 24.8 days apart.

A client keeps its estimate across a failover, a resume or a reconnect. Once it knows the new connection's
network time, it moves the times it keeps by the difference, so that no aircraft jumps
([network time](protocol-v2-transport.md#network-time-time_request-time_response)). Its own clock is never network time.

Here is what happens when a client falls back to its own clock. A state is then stamped with a time days in the
past. Every receiver runs that state to the horizon, so a moving aircraft shows 5 minutes ahead along its track.
The validator then takes the sender's corrected states for jumps, until enough time has passed to explain the
distance: about a minute.

- `t0` is the time of the simulator frame the state describes. It is not the time the state was sent.
- A receiver evaluates `model(now)` at its own network time `now`. If `now` is before `t0`, it shows the state at
  `t0`.
- The model runs for at most 5 minutes past `t0` (the horizon). After that it holds still: a sender that has stopped
  sending makes nobody extrapolate across the globe.

## The model

`model(m, now)` returns a pose (`lat lon alt hdg pitch bank vn ve vu`). The rules below are complete: an
implementation that follows them exactly reproduces the [conformance vectors](#conformance) bit for bit.

### Arithmetic

- `rdiv(a, b)` divides and rounds half away from zero (`b > 0`; `rdiv_s` allows a negative `b` by negating both).
  Every division below is `rdiv` unless it says otherwise. All intermediates fit in signed 64 bits once the inputs
  are clamped; no step shifts a negative number.
- **Sine table.** `S[i] = round(sin(i · π / 2048) · 2³⁰)` for `i` = 0 … 1024: a quarter turn in Q30. The entries sum
  to 700 507 575 845.
- **`sin(a)`** for a 32-bit binary angle `a`:
  1. Let `q = a >> 30` and `r = a & (2³⁰ − 1)`.
  2. Let `p = r` for even `q`, `2³⁰ − r` for odd `q`.
  3. Let `i = p >> 20` and `f = p & (2²⁰ − 1)`.
  4. The value is `S[1024]` when `i` = 1024. Otherwise it is `S[i] + ((S[i+1] − S[i]) · f + 2¹⁹) >> 20`.
  5. Negate it when `q ≥ 2`.

  `cos(a) = sin(a + 2³⁰)`.
- **Rotation.** `rot(n, e, a)` = (`n·cos a − e·sin a`, `n·sin a + e·cos a`), a Q30 result: clockwise, towards east.

### Inputs

1. Clamp every term to the [ranges](#units) and drop the terms the kind does not use. `PAUSED` evaluates as
   `STATIC`. On the ground, `vu` and `acc_vert` are 0.
2. `STATIC` returns the pose at `t0`, with zero velocity.
3. Otherwise let `dt = clamp(diff(now, t0), 0, 300 000)` ms, and the following:
   - `d1 = min(dt, 1000)` for `FULL`, else 0. This is the window of the higher-order terms: accelerations and roll
     and pitch rates expire after 1 s.
   - `dy = min(dt, 180 000)` for `TURN` and `FULL`, else 0. The yaw rate holds for at most 3 minutes.
   - The velocity in Q8 (1/256 cm/s): `vn8 = 256·vn`, `ve8 = 256·ve`.

### Horizontal motion

Displacements accumulate in Q8 cm (`dn`, `de`), starting at 0. Three segments run in order.

**Turning displacement over `dur` ms at yaw rate `w`** (used by every segment; a straight segment has `w` = 0):

1. Half the turn as a binary angle: `h = rdiv(w · dur · 4096, 1000)`.
2. The chord factor `K`, in µs:
   - If `|h| < 2²⁴`: let `x = rdiv(h · PI_Q20, 2²¹)` with `PI_Q20` = 3 294 199 (round(π·2²⁰)); this is the half
     angle in Q30 radians. Then `K = rdiv(dur · 1000 · (2³⁰ − rdiv(rdiv(x², 2³⁰), 6)), 2³⁰)`.
   - Otherwise: `K = rdiv_s(sin(h) · 512 000 000, PI_Q20 · w)`.
3. `(rn, re) = rot(vn8, ve8, h)`, each divided by 2³⁰.
4. Add the displacement: `dn += rdiv(rn · K, 10⁶)` and `de += rdiv(re · K, 10⁶)`.
5. After the segment, rotate the velocity by the whole turn: `(vn8, ve8) = rot(vn8, ve8, 2h) / 2³⁰`.

This is the exact chord of a constant-rate turn, `2 sin(h) / w` along the mid-turn direction. Small turns use the
series so that straight flight stays exact.

**Segment 1** (`FULL`, `d1 > 0`): turning plus along-track acceleration `a = acc_along`.

1. Fix the direction `u` (Q30) first.
   - If `vn8² + ve8² ≥ (100 · 256)²` (ground speed at least 1 m/s), `u` is the velocity direction:
     `u = rdiv(v8 · 2³⁰, isqrt(vn8² + ve8²))`.
   - Otherwise `u` is the heading: `(cos(hdg << 16), sin(hdg << 16))`.
2. Add the turning displacement for `d1`; call its half angle `h1`.
3. Add `s8 = rdiv(a · d1² · 128, 10⁶)` (½·a·d1² in Q8 cm) along `rot(u, h1)`:
   `dn += rdiv(s8 · rdiv(rot_n, 2³⁰), 2³⁰)`, and the same for east.
4. Add `a·d1` to the velocity along `u`, before its rotation: `vn8 += rdiv(a · d1 · u_n, 1000 · 2²²)`, and the same
   for east.
5. Then rotate the velocity by `2·h1` (step 5 above).

**Segment 2** (`TURN` and `FULL`, `dy > d1`): turning displacement for `dy − d1`.

**Segment 3** (`dt > max(d1, dy)`): straight displacement for `dt − max(d1, dy)`.

### To angles

1. `dlat = rdiv(dn · 2²⁴, C)`; `lat = clamp(lat0 + dlat, 0, 2³¹)`.
2. `mid = clamp(lat0 + rdiv(dlat, 2), 0, 2³¹)`; `c = max(cos(mid − 2³⁰), 2²⁰)`. The floor on `c` keeps the
   longitude finite within 0.06° of a pole.
3. `eq4 = rdiv(rdiv(de, 16) · 2³², C)` (east in 1/16 binary-angle units at the equator);
   `dlon = rdiv(eq4 · 2²⁶, c)`; `lon = lon0 + dlon` mod 2³².
4. Output velocity: `vn = rdiv(vn8, 256)`, `ve = rdiv(ve8, 256)`.

### Vertical and attitude

- In the air: `alt = alt0 + rdiv(2·vu·dt·1000 + acc_vert·(d1² + 2·d1·(dt − d1)), 2 000 000)` and
  `vu_out = vu + rdiv(acc_vert · d1, 1000)`. That is, `vu` acts for the whole of `dt`, and the vertical acceleration
  acts for `d1` and then holds the speed it reached.
- On the ground: the altitude is held and `vu_out` = 0. Receivers place the aircraft on their own terrain.
- `hdg = hdg0 + rdiv(yaw · dy, 8000)` (mod 2¹⁶). `pitch = pitch0 + rdiv(pitch_rate · d1, 8000)` and
  `bank = bank0 + rdiv(roll_rate · d1, 8000)`, both wrapping in int16.

`model_rates(m, now)` gives the rates the model is applying at `now`: the yaw rate while `dt < 180 000`, and the
`FULL` terms while `dt < 1000`. Otherwise they are zero.

### Distances and errors

- **Offset** of `b` from `a`, in cm, on the tangent plane at the mid latitude:
  - `dn = rdiv((lat_b − lat_a) · C, 2³²)`.
  - `de = rdiv(rdiv(lon_diff · C, 2³²) · cos(mid − 2³⁰), 2³⁰)`, where `lon_diff = (int32)(lon_b − lon_a)` and
    `mid = (lat_a + lat_b) / 2`, truncated.
  - `du = alt_b − alt_a`.
  - Each component saturates at ±2³⁰.
- **Distance** is `isqrt(dn² + de² + du²)`, using only the horizontal components on the ground.
- **Attitude error** is the largest wrapped difference of heading, pitch and bank, in 16-bit units. For heading-only
  budgets it is the heading difference alone.

### Receiver convergence

A receiver never jumps an aircraft it is showing, unless the jump is invisible or deliberate. When a new state `m`
arrives at `now`:

1. It computes the offset between what it shows and `model(m, now)`: position in cm (vertical 0 on the ground),
   heading, pitch and bank.
2. It **snaps** (no blend) when:
   - `m` has `TELEPORT`;
   - or the position offset exceeds 50 m;
   - or the offset is within the receiver's own budgets for this aircraft (an unnoticeable correction).
3. Otherwise it **blends**. It shows `model(m, t)` plus the offset scaled by `(dur − (t − now)) / dur`. The offset
   decays linearly over `dur = 100 + 200 · dist / 5000` ms, which is 100–300 ms.

## Sender filter

A sender runs one filter per destination (its edge server, and each peer group when peer-to-peer). Each filter
holds the destination's demand and exactly the state the destination is extrapolating.

The filter is evaluated once per simulator frame, with the frame's **truth**: the measured state at `t0` with every
term filled in. Each evaluation produces a set of reasons.

| Reason | Fires when |
|---|---|
| `FIRST` | nothing sent yet |
| `DISCRETE` | discrete state, `ON_GROUND` or `PAUSED` changed, or the simulator reported a teleport |
| `ONSET` | a true rate differs from the one the model will apply 100 ms from now by more than `onset_rate` (yaw, roll, pitch), or a true acceleration differs by more than `onset_acc`. Vertical is ignored on the ground. Looking 100 ms ahead renews terms before they expire at receivers |
| `DIVERGE` | the position error between `model(now)` and the truth exceeds `pos_cm`, or the attitude error exceeds `att` (× `trigger_pct`/100, default 100) |
| `LOOKAHEAD` | not yet diverged, but the error 100 ms ahead would be over budget. The ahead error is the current error plus its growth since a reference sample at least 100 ms old, scaled to 100 ms |
| `REFRESH` | `refresh_ms` since the last send (`STATIC`: at least 30 s) |
| `STATIC` | entering or leaving `STATIC` |

**Model choice.** The filter sends the simplest model whose terms matter:

- A yaw rate under 0.5°/s (728 units) is dropped.
- Roll and pitch rates under 1°/s, and accelerations under 0.2 m/s², are dropped.
- If any `FULL` term remains, the model is `FULL`; else `TURN` if the yaw rate remains; else `LINEAR`.

**STATIC.**

- Entry: on the ground, ground speed under 15 cm/s (0.3 kt), with every rate under its deadband, held for 1 s.
  Pausing enters at once.
- Exit:
  - ground speed over 26 cm/s (0.5 kt);
  - a rate over its deadband;
  - creep from the frozen point beyond 20 cm, or beyond the position budget if that is smaller;
  - leaving the ground;
  - unpausing.
- While static, every send repeats the frozen pose exactly, so a delta of it is empty.

**Rate ceiling.** Sends draw from a token bucket that refills at `ceiling_mhz` / 1000 tokens per second and holds at
most 1 token. A send needs 0.8 token and costs 1. A reason that finds no token waits and goes out with the next
frame that has one. The 0.8 threshold lets a sender at its ceiling keep the cadence despite frame jitter. The
server's bucket holds 2, so a sender that follows this rule is never dropped for rate.

**Teleport.** From a teleport on, every update carries `TELEPORT` until 2 s after the first one that was sent with it,
and at least the first two do, so losing one packet cannot lose the flag. At a low ceiling that first update may wait
several seconds for its token. If it is lost and nothing newer has replaced it, the flag is owed again. A simulator
does not report every teleport, so the sender also applies the server's `JUMP` rule (below) to what it is about to
send, against its last update and the newest one it knows to have arrived, and sets the flag if the server would refuse
it.

## Demand and tiers

A `DEMAND` tells a sender what it owes one destination.

| Field | Meaning |
|---|---|
| `tier` | A 0, B 1, C 2, D 3, E 4, nobody 5, ATC 6, custom 7 |
| `flags` | 0x01 heading only: the attitude budget applies to heading alone |
| `seq` | demand sequence number; a newer one replaces an older one. On a new connection (resume, failover) the first `DEMAND` replaces the one the sender had, whatever its number |
| `ceiling_mhz` | rate ceiling in 1/1000 Hz, 1–60 000 |
| `pos_cm` | position budget, 1–10 000 000 cm |
| `att` | attitude budget in 16-bit units, 0 (none) – 32 768 |
| `onset_rate` | onset threshold for rates in rate units, 0 (off) – 2²⁰ |
| `onset_acc` | onset threshold for accelerations in cm/s², 0 (off) – 10 000 |
| `refresh_ms` | send at least this often, 1 000–600 000 |

**Default demand per tier.** The tier is set by the 3D distance to the nearest observer.

| Tier | Nearest observer | Ceiling | Position | Attitude | Onset rate / acc | Refresh |
|---|---|---|---|---|---|---|
| A | < 0.5 nm | 30 Hz | 2 mrad of the distance, 15–100 cm | the angle that moves a point 10 m out by the position budget (0.86°–5.7°) | 1°/s, 0.3 m/s² | 15 s |
| B | 0.5–2 nm | 10 Hz | 2 m | same rule: 11.5° | 2°/s, 0.6 m/s² | 15 s |
| C | 2–5 nm | 4 Hz | 8 m | same rule (45.8°) | 4°/s, 1.2 m/s² | 15 s |
| D | 5–15 nm | 1 Hz | 25 m | heading 10° | 8°/s, 2.5 m/s² | 30 s |
| E | 15–50 nm | 0.5 Hz | 100 m | heading 10° | 16°/s, 5 m/s² | 60 s |
| nobody | none within 50 nm | 0.1 Hz | 500 m | none | off | 60 s |
| ATC | a scope, near its centre | the scope's | half its display resolution, at least 10 m | none | off | the scope's sweep |
| ATC | a scope, farther out | the scope's | 50 m | none | off | 60 s |

The attitude rule ties attitude to what an observer can see: at 10 m from the reference point, a wingtip moves by
the position budget. "Nobody" is what the server itself keeps for interest management and the datafeed.

**Tier selection.**

- A closer tier applies at once.
- A farther tier applies only once the distance is at least its boundary plus 10% (hysteresis).
- Traffic closing fast enough to cross into the next closer tier within 10 s is promoted one tier now.
- The server sends a new `DEMAND` when the tier, ceiling, flags, attitude, onset or refresh change, or when the
  position budget moves by more than 20% (tier A's budget follows the distance).

**Scopes.** What a scope needs depends on the facility, and on the distance from its nearest centre (its position or
one of its secondary visibility centres).

| Facility | Ceiling | Near ring: position | Near ring: refresh | Near ring reaches |
|---|---|---|---|---|
| DEL, GND, TWR | 1 Hz | 10 m | 1 s | 50 nm |
| APP | 1 Hz | 50 m | 5 s | 150 nm |
| CTR, FSS | 0.2 Hz | 100 m | 12 s | 400 nm |
| OBS | 0.2 Hz | 100 m | 12 s | 100 nm |

- The near ring is wider than the airspace that the facility works. A scope whose range is no larger has no outer
  ring.
- In the outer ring every facility has the same precision, 50 m and 60 s. The refresh is what saves: an aircraft in
  steady flight is sent once a minute. The budget counts altitude too, and 50 m keeps it as close as in the near ring
  of a centre. For DEL, GND and TWR it is coarser than near them: up to about 200 ft off in a climb.
- The ceiling stays the scope's own in both rings. A lower one would save next to nothing, and a new transponder code
  or a climb would be shown later.
- An aircraft comes into the near ring at its edge and leaves it 10% beyond. Its sender owes the near ring's
  precision within those 10% already, so it is exact before it gets there.
- When scopes see one aircraft from near and from far, the near ones decide its budget and refresh, and the highest
  ceiling counts.
- When a scope is moved or zoomed, whoever comes near it gets a new `DEMAND` at once. A pilot on another server gets it
  within about 3 s, because servers tell each other once a second what they need. After an aircraft has left every
  near ring, its sender owes that precision for 5 s more, so zooming to and fro sends no `DEMAND`s.
- A client that changes its scope by more than one message has to keep what it shows covered after each of them: first
  a larger radius, then the centre, then a smaller radius. The server uses them in that order. It looks at four
  changes in quick succession at once, and after that twice a second at where the scope is by then.

On the wire both rings are tier ATC. A receiver need not know which one an aircraft is in.

**Several destinations.** When one sender feeds several receivers through one stream (peer groups), the demands
merge field by field into the tighter one:

- highest ceiling, smallest budgets and refresh;
- the smaller non-zero onset;
- full attitude wins over heading-only.

## Loss handling

`STATE` datagrams are unreliable. Two rules make loss cheap.

1. **Latest state only.** For each aircraft and destination, the sender tracks the newest state and the newest one
   the destination acknowledged, using the transport's per-packet ack and loss notices.
   - If the packet carrying the newest state is lost, that state is sent again when the sender next looks at that
     aircraft: the server at the next scan of its tier, so at the latest after the time that the tier's ceiling
     allows between two states (1 s for a tower's scope, 5 s for a centre's). If the server has kept a newer state in
     its place by then, that one is sent.
   - A lost older state is forgotten: a newer one has replaced it.
   - Records whose outcome is still unknown sit in a bounded ring; a record pushed out of a full ring counts as
     lost. (`v2_lsr` in `src/v2/state.c`.)
   - The identifier `v2_lsr` keys on only has to rise with every datagram. The transport reports exactly one
     acked or lost per queued datagram ([datagrams](protocol-v2-transport.md#datagrams)), so the datagram's cookie
     serves, assigned in increasing order. A datagram dropped before it was sent counts as lost.
2. **Deltas only against acknowledged states.** A delta record names its baseline by `seq` (1–255 back) and is coded
   against `model(baseline, t0)`.
   - A sender deltas only against an acknowledged state that is still in its last 8.
   - A receiver keeps the last 8 states it received, so it always holds the baseline.
   - With no acknowledged baseline, the record is sent full, with its discrete block.

The receiver applies a record only if its `seq` is newer than what it shows, and drops stale ones silently.

## Server validation

The server checks every update from a sender, in this order. The first failure decides.

| Check | Result |
|---|---|
| values in range and canonical | `RANGE` |
| `t0` at most 100 ms ahead of the server's network time and at most 2 s behind | `TIME` |
| `seq` and `t0` newer than the last accepted update (serial order) | `STALE`: dropped silently |
| token bucket at the sender's ceiling, burst 2, clocked by `t0` | `RATE` |
| no further from the last accepted model than physics allows: 200 m + ½ · 30 m/s² · Δt², capped at 50 km; skipped with `TELEPORT` | `JUMP` |

The bucket is clocked by `t0`, the clock the sender paces itself by, so network jitter never costs an honest sender
an update. Since `t0` cannot go backwards and must stay inside the time window, a cheat gains at most one window's
worth of tokens once.

- A lowered ceiling takes effect after 2 s of grace, which covers the `DEMAND` in flight.
- When a session resumes on a new connection, the server sends its `DEMAND` again: the sender may be a new run of the
  program, which knows no demand.
- Every rejection except `STALE` adds a strike. Strikes decay by one per second, and a sender with more than 20 net
  strikes is disconnected.

**Forwarding.** The server keeps, for each tier of interested receivers, the state that tier is extrapolating. It
forwards an accepted update to a tier when any of these holds:

- the discrete state, flags or `STATIC`-ness differ;
- the tier's refresh has passed, or all but a twentieth of it: a sender's refresh that takes a little less time on the
  way than the one before is not left for the next one;
- the tier's view and the new update predict positions or attitudes more than the tier's budgets apart, at
  `t0 + 0, 1, 2, 4, …` s up to the tier's refresh interval. This sends a turn that has just begun before it shows.

## STATE body

All multi-byte integers are little-endian.

- A **varint** is unsigned LEB128, at most 5 bytes, value < 2³². It must be minimal: the last byte is never 0
  unless it is the only byte.
- A **zz** is a varint of a zigzag-coded int32 (`(v << 1) ^ (v >> 31)`).
- A decoder rejects non-minimal varints, so every value has exactly one encoding.

```text
body    = tref:u32  count:u8 (1..255)  record × count
record  = handle:varint  hdr:u8  seq:u16  [back:u8 if DELTA]  t0:zz  (full | delta)  [discrete if DISCRETE]
```

| Field | Meaning |
|---|---|
| `tref` | reference time; each record's `t0 = tref + t0_offset`, wrapping (the sender's current network time is a good choice) |
| `handle` | the aircraft. In server → client bodies it is the handle bound by [`HANDLE_BIND`](protocol-v2.md) (1 … 2²¹ − 1, at most 3 bytes). In a sender's own STATE (client → edge, peer → peer) it is 0, meaning "my aircraft or position" |
| `hdr` | bits 0–1 kind, bit 2 `DELTA`, bit 3 `DISCRETE`, bit 4 `ON_GROUND`, bit 5 `PAUSED`, bit 6 `TELEPORT`, bit 7 must be 0 |
| `seq` | the state's sequence number |
| `back` | delta only: the baseline is `seq − back` (1–255) |

**Full record.** Fields in order, present only when the kind and flags use them:

| Field | Encoding | Present |
|---|---|---|
| `lat` | u32 | always |
| `lon` | u32 | always |
| `alt` | i24 (two's complement, 3 bytes) | always |
| `hdg` | u16 | always |
| `pitch`, `bank` | zz | always |
| `vn`, `ve` | zz | `LINEAR` and up |
| `vu` | zz | `LINEAR` and up, not on the ground |
| `yaw_rate` | zz | `TURN`, `FULL` |
| `acc_along` | zz | `FULL` |
| `acc_vert` | zz | `FULL`, not on the ground |
| `roll_rate`, `pitch_rate` | zz | `FULL` |

**Delta record.** `mask:varint`, then one zz residual for each set bit, in bit order:

| Bit | Field | Residual against |
|---|---|---|
| 0–2 | `lat lon alt` | `model(baseline, t0)`. `lon` is the wrapped int32 difference |
| 3–5 | `hdg pitch bank` | `model(baseline, t0)`, the wrapped int16 difference (a decoder rejects residuals outside int16) |
| 6–8 | `vn ve vu` | the model's velocity at `t0` |
| 9 | `yaw_rate` | the baseline's own term (0 if its kind lacks it) |
| 10–13 | `acc_along acc_vert roll_rate pitch_rate` | the baseline's own term |

- A residual of 0 is never coded, and a decoder rejects one.
- Bits for terms the new kind or the ground flag do not use are rejected; those terms are 0.
- The discrete block is included when the discrete state differs from the baseline's. Without it, the baseline's
  discrete state applies.

**Discrete block** (6 bytes): `lights:u8 config:u8 flaps:u8 engines:u8 xpdr:u16`.

- `xpdr`: bits 0–11 are the code (four octal digits, 3 bits each) and bits 12–13 the mode; bits 14–15 must be 0.
- `config` bits beyond 0x07, flaps over 100 and mode 3 are rejected.
- A full record without the block leaves the receiver's last discrete state for that aircraft as it was. A sender
  includes the block in every full record unless it knows the receiver holds the current discrete state.

The longest possible record is 90 bytes. A body fits in one datagram (at most 1167 bytes), so a sender packs as
many records as fit and starts another datagram for the rest.

### Examples

Copied from `tests/fixtures/v2/state/bodies.tsv`. Every body starts with `tref` = 1 000 000 (`40420f00`).

**Parked, full, 20-byte record** (`parked-full`): handle 1, `STATIC`, on the ground, seq 1, `t0` = tref − 20, lat 0x5d3ad8f0, lon 0xcb85ab35, 12 m, heading 90°.

```text
40420f00 01 | 01 10 0100 27 f0d83a5d 35ab85cb b00400 0040 00 00
```

**The same with its discrete block** (`parked-full-discrete`): nav and beacon lights, gear down, transponder 1200
standby.

```text
40420f00 01 | 01 18 0100 27 f0d83a5d 35ab85cb b00400 0040 00 00 | 03 01 00 00 8002
```

**Parked, repeated as a delta, 7-byte record** (`parked-delta`): seq 2 against seq 1, `t0` = tref, empty mask.

```text
40420f00 01 | 01 14 0200 01 00 00
```

**Cruise, full, 28 bytes** (`cruise-full`): handle 2, `LINEAR`, seq 1000, FL360, heading 247°, vn 150 m/s,
ve −200 m/s.

```text
40420f00 01 | 02 01 e803 63 f0d83a5d 35ab85cb 40be10 c8af 8e07 13 b0ea01 bfb802 00
```

**Cruise correction, delta, 11 bytes** (`cruise-delta`): seq 1003 against 1000 (back 3), at the baseline's `t0`.
Mask 0x4b: lat +7, lon −3, hdg +12, vn −40.

```text
40420f00 01 | 02 05 eb03 03 63 4b 0e 05 18 4f
```

**Maneuvering, full, 40 bytes** (`maneuver-full`): handle 3, `FULL`, seq 65535, 1500 m, bank −22°, climbing at
5 m/s, yaw −2500, acc 1.5 / −0.8 m/s², roll −10°/s, pitch rate 2000.

```text
40420f00 01 | 03 03 ffff c701 f0d83a5d 35ab85cb f04902 e02e b817 bf3e 807d e05d e807 8727 ac02 9f01 c5e301 a01f
```

**Maneuver update, delta, 13 bytes** (`maneuver-delta`): seq 2 against 65535 (back 3, across the wrap). Mask 0x1020:
bank +900, roll rate +7281.

```text
40420f00 01 | 03 07 0200 03 c701 a020 880e e271
```

Also in the fixture file: `taxi-full` (two-byte handle 300, `TURN` on the ground, so no `vu`), `teleport-full`,
`paused-full` (pitch −32768 and bank 32767 at the int16 limits) and `three-records` (one body with `parked-delta`,
`cruise-delta` and `maneuver-full`).

**Sizes.**

| Record | Plan target | Size |
|---|---|---|
| parked, full | ~16 B | 20 B; 26 B with the discrete block |
| straight, full | ~26 B | 28 B |
| maneuvering, full | ~40 B | 40 B |
| deltas | 6–12 B | 7–13 B in the fixtures; 11–21 B in the replay (below) |

## DEMAND body

```text
body   = count:u8 (1..255)  entry × count
entry  = handle:varint  seq:u16  tier:u8  flags:u8  ceiling_mhz:varint  pos_cm:varint  att:varint
         onset_rate:varint  onset_acc:varint  refresh_ms:varint
```

- `handle` is 0 for the receiving sender's own aircraft. Other values are reserved for a client that publishes
  several handles, which none does today.
- A decoder rejects an entry that is not a valid demand (ranges above).

Examples (`demand-tier-a`, `demand-two`).

The first is the tier A default at 200 m: 30 Hz, 40 cm, 417 (2.3°), onset 1456 / 30, refresh 15 s.

```text
01 | 01 0100 00 00 b0ea01 28 a103 b00b 1e 9875
```

The second carries two entries: tier D (heading only) with seq 2, and an ATC scope (1 Hz, 20 m resolution, 5 s
sweep) with handle 300 and seq 9.

```text
02 | 01 0200 03 01 e807 c413 9c0e 835b fa01 b0ea01 | ac02 0900 06 00 e807 e807 00 00 00 8827
```

## FSD positions

The server turns FSD positions, in their neutral `v2_fsd_position` form
([the seam](protocol-v2.md#datagram-type-registry)), into a filter truth with `v2_motion_from_fsd`:

- Latitude and longitude are converted exactly (degrees × 10⁷ → binary angles, rounded). Altitude is feet × 100 →
  cm.
- Attitude: the 10-bit PBH fields become 16-bit angles. FSD stores pitch and bank negated. On-ground is PBH bit 1.
- `^` and `#SL`: the velocities (x east, y up, z north, m/s) are used as sent. The rotation rates (rad/s) are
  [body rates](#body-rates) and are converted to the change of pitch, bank and heading.
- `@`: the ground speed lies along the heading, and the transponder code and mode update the discrete state.
- `#ST`: no velocity and no rates.
- `%`: a `STATIC` position on the ground.
- FSD carries no accelerations, so the filter's divergence and onset triggers cover them.

`v2_fsd_from_motion` renders a received state as `^`, `#SL`, `#ST` or `@` for a legacy client.

The `^` and `#SL` rotation rates have the signs of the PBH field, where pitch and bank are stored negated: on the
wire a positive x rate is nose down, a positive z rate is rolling left, and a positive y rate is nose right. Both
functions negate the x and z rates; the motion model itself is nose up and right wing down.

### Body rates

Simulators measure rotation about the aircraft's own axes, and FSD's fast positions carry it that way: roll `P`
about the longitudinal axis, pitch `Q` about the lateral axis, yaw `R` about the vertical axis. The model's
`roll_rate`, `pitch_rate` and `yaw_rate` are the change of the angles bank, pitch and heading. The two differ as
soon as the aircraft banks. In a level turn of 3°/s at 25° of bank, pitch and bank stand still, yet `Q` is 1.27°/s:
taken for a change of pitch, it would raise the nose until the next update.

`v2_rates_from_body` and `v2_rates_to_body` convert, with `p` the pitch and `b` the bank (`v2_sin`, `v2_cos`, and
`rdiv` for every division):

```
heading' = (Q sin b + R cos b) / cos p     pitch' = Q cos b - R sin b     bank' = P + heading' sin p

P = bank' - heading' sin p     Q = pitch' cos b + heading' sin b cos p     R = heading' cos b cos p - pitch' sin b
```

- Every result is clamped to ±2²⁰ rate units.
- Near the vertical, the heading of an aircraft is undefined and the division has no bound. Where |cos p| is below
  C = cos 80°, `heading' = (Q sin b + R cos b) · cos p / C²`. That joins the formula above at 80° and falls to 0 at
  90°, where all roll counts as a change of bank.

## Conformance

`tests/fixtures/v2/motion/` holds the vectors. `make motion-vectors` writes them; `make test` checks that the
generator still writes exactly these files, and that the implementation reproduces every line bit for bit.

- `model.tsv`: label, a state (18 columns: `t0 seq kind flags lat lon alt hdg pitch bank vn ve vu yaw_rate
  acc_along acc_vert roll_rate pitch_rate`), `now`, and the expected pose (`lat lon alt hdg pitch bank vn ve vu`).
  - It covers every kind at the expiry edges (999, 1000 and 1001 ms; 179 999, 180 000 and 180 001 ms; 299 999,
    300 000 and 300 001 ms), negative `dt`, the 32-bit time wrap, maximal rates, poles and the antimeridian.
  - It also holds 400 random states.
- `filter.tsv`: traces of the synthetic corpus at several tiers, timed across the 32-bit wrap.
  - A `trace-…` line resets a filter (default parameters) with a demand.
  - Each `frame` line holds a truth state, its discrete block, the expected reasons and, when it sends, the expected
    state. A send is committed with seq 1, 2, …

`tests/fixtures/v2/state/bodies.tsv` holds the golden bodies above. They come from an independent encoder written from
this page (`tests/fixtures/v2/state/gen.py`, which also checks the file with `--check`), not from `src/v2/state.c`.

The unit tests also compare the model with a floating-point evaluation of these rules over 60 000 random cases. The
model agrees within 3 cm plus 10⁻⁶ of the displacement, and within one unit of attitude.

## Acceptance and measured results

**Rule.** For every tier, across the corpus at 2% packet loss each way:

- the receiver's error is within the tier's budgets at least 99% of the time;
- it never exceeds 3× the budget.

`make motion-check` asserts this, and `make test` runs the same check (the whole corpus takes about a second) for
seeds 1 and 7.

**Corpus.** No real recordings were available when these defaults were set. The corpus is synthetic.

`tools/motion-replay.c` generates 30 Hz truth from kinematic models driven by scripted controls, with:

- simulator noise (sub-centimetre position jitter, small attitude and rate noise);
- Ornstein–Uhlenbeck turbulence;
- a step-rate roll controller.

It covers 12 flights, 56 minutes in total:

- on the ground: parked, pushback, taxi with turns;
- takeoff roll and rotation, climb, cruise with one turn, a holding pattern, approach, flare and landing;
- a formation pair observed from 20 m;
- aerobatics: rolls, loops and steep turns;
- moderate turbulence.

Each flight runs at every tier. The pipeline is:

1. The sender filter.
2. Real `STATE` encoding: deltas against acknowledged baselines, latest-state resends.
3. A link with 2% loss, 40 ms latency and 0–20 ms jitter.
4. A receiver that decodes, resolves and converges, and is compared with the truth every frame.

The thresholds must be re-checked against real recordings when they exist.

**Results** (seed 1, defaults). "within" is the share of frames within budget. "max" is the worst error / budget,
for position and for attitude. "Saving" compares with sending full records at a fixed rate equal to the tier's
ceiling.

| Tier | Updates/s | Bytes/s | Within | p99 / max position | max attitude | Fixed rate | Saving: updates / bytes |
|---|---|---|---|---|---|---|---|
| A | 2.17 | 44.8 | 99.93% | 0.93 / 1.43 | 0.95 | 30 Hz | 13.8× / 22.8× |
| B | 0.98 | 20.9 | 99.98% | 0.85 / 1.11 | 1.43 | 10 Hz | 10.2× / 14.9× |
| C | 0.43 | 10.0 | 99.99% | 0.90 / 1.06 | 0.71 | 4 Hz | 9.3× / 12.5× |
| D | 0.13 | 3.2 | 99.996% | 0.92 / 1.03 | 0.99 | 1 Hz | 7.9× / 9.7× |
| E | 0.054 | 1.4 | 99.93% | 0.95 / 1.03 | 1.56 | 0.5 Hz | 9.3× / 11.5× |
| nobody | 0.032 | 0.8 | 99.77% | 0.94 / 1.75 | – | 0.1 Hz | 3.2× / 3.7× |
| ATC (tower) | 0.20 | 4.4 | 99.97% | 0.86 / 1.29 | – | 1 Hz | 4.9× / 7.1× |

The rule also holds for seeds 2–10:

- the worst tier is A, at 99.89% within;
- the worst ratio is 2.5× (attitude, aerobatics).

It also holds at 0% and 5% loss.

Most of the corpus sends `FULL` records: maneuvering truth carries rates above the deadbands. Deltas therefore
average 11 B (`STATIC`), 17 B (`LINEAR`), 20 B (`TURN`) and 21 B (`FULL`). This is above the plan's 6–12 B, because
`FULL` deltas change several rates at once. Full records are 0.7% of all records.

**Tuning record.** These choices were needed to pass:

1. The lookahead reference sample is held for at least 100 ms. Using frame-to-frame differences amplified noise and
   made cruise send at the full ceiling.
2. Onset compares with the rates the model applies 100 ms ahead.
3. Tier A–C attitude budgets follow from the position budget at a 10 m lever. A flat 0.5° at tier A was out of reach
   in snap rolls.
4. Receivers take sub-budget corrections without blending. Blending lagged fast roll onsets by up to 3×.
5. Tier E's ceiling is 0.5 Hz rather than 0.2 Hz. At 0.2 Hz aerobatics reached 3.6× its position budget.
6. `STATIC` creep is capped at the position budget. Tier A's 15 cm budget is below the default 20 cm creep, so a
   pushback could sit just over budget for long stretches.

## Rationale

- **Why integers.** Dead reckoning is only useful if both ends agree on the prediction. Floating-point
  transcendental functions differ between libms and compilers, which would make "what the receiver shows" a guess.
  With one table and integer arithmetic, the sender's check is exact. The server can also re-evaluate any client's
  model, which is what validation and per-tier forwarding need.
- **Why the turn chord.** A constant-rate turn is the most common maneuver after straight flight. Extrapolating it
  linearly leaves the aircraft on a tangent, so a circling aircraft would need many updates.
- **Why higher-order terms expire.** Accelerations and roll rates change quickly. Extrapolated for long, they cause
  large errors; held for 1 s, they smooth the onset of a maneuver, and the filter renews them while they last.
- **Why yaw holds for 3 minutes.** That covers a full standard-rate turn, and a stale yaw is bounded.
- **Why latest-state.** Position data expires as soon as a newer state exists. Resending old states would only add
  latency.
