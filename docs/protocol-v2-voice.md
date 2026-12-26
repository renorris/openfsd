# Protocol v2: voice

This page is for people who write a client, or a server, that speaks v2 and wants voice. It defines:

- how radios, frequencies, antennas and cross-coupling are described;
- the body of the `VOICE` (`0x03`) datagram from the [datagram type registry](protocol-v2.md#datagram-type-registry), byte by byte;
- what senders and receivers must do, and what they may decide for themselves;
- recordings that the server repeats (an ATIS).

The messages (`0x60` to `0x66`) are in the [catalog](protocol-v2.md#0x60-radio_set). The reference implementation is
`src/v2/voice.c` (bodies) and `src/v2/msg.c` (messages). The key words MUST, SHOULD and MAY are used as in RFC 2119.

## Overview

Voice uses the connection a client already has. There is no second server, port, login or key. Everything needs
capability bit 12, `VOICE`, from both sides ([compatibility](#compatibility)).

```
 client                                   server                                  listeners
   │  SITE_SET, RADIO_SET (reliable)        │                                         │
   ├───────────────────────────────────────▶│                                         │
   │                VOICE_STATE (reliable)  │                                         │
   │◀───────────────────────────────────────┤                                         │
   │  VOICE: radios, seq, Opus              │  VOICE: radio + signal, tx, seq, Opus   │
   ├───────────────────────────────────────▶├────────────────────────────────────────▶│
   │  every 20 ms while the key is down     │  VOICE_TALK: who tx is (reliable)       │
   │                                        ├────────────────────────────────────────▶│
```

- **The client** says what its radios are tuned to. While its user talks, it sends one Opus frame every 20 ms.
- **The server** decides who hears it, from the frequency, the places of both antennas and the terrain. It never decodes,
  mixes or changes the audio: every listener gets the talker's own bytes, with a few bytes in front that say on which
  of the listener's radios, and how good the signal is.
- **The listener** decodes, adds the sound of the radio, and mixes when several people talk.

Audio travels in frames of type `VOICE` ([transport](protocol-v2-transport.md)): unreliable, never sent again, never
queued.

## Channels

Two radios are on the same channel when their frequencies have the same centre. A frequency is always given in kHz, by
the name the user tuned. In the VHF band, from 118 to 137 MHz, some channels have more than one name, so the server folds
names by the last two digits. On every other frequency, HF included, only equal numbers are the same channel:

| Tuned name ends in | is the channel | Example |
|---|---|---|
| `.x05` | `.x00` | 118.005 and 118.000 |
| `.x20`, `.x30` | `.x25` | 118.020, 118.030 and 118.025 |
| `.x55` | `.x50` | 118.055 and 118.050 |
| `.x70`, `.x80` | `.x75` | 118.070, 118.080 and 118.075 |
| anything else | itself | 118.010, 118.015, 118.035 |

(`x` is any digit.) A client sends the name as it was tuned and leaves the folding to the server. `VOICE_TALK` gives
the frequency as the *listener* has it tuned.

There is **no range limit** on any frequency. How far a signal carries depends only on both antennas, the terrain
and, below 30 MHz, the ionosphere.

## Radios and sites

[`RADIO_SET`](protocol-v2.md#0x60-radio_set) lists the radios of the client, at most 32. It is the whole set each
time. Each radio has:

- an `index` from 0 to 31, chosen by the client. Every `VOICE` datagram in both directions names radios by it;
- a frequency, and whether it receives and may transmit. A radio with neither flag is off;
- a cross-coupling group, or 0;
- the antenna sites it uses, or none.

`gen` is a number the client gives to the set. A client MUST take another one (the next, modulo 256) when a radio that
may transmit is added, removed, or changes its frequency, its flags, its group or its sites. For any other change it
MAY keep it. The server drops audio with a `gen` other than that of the last set it got. So nothing said for the old
frequency goes out on the new one, and tuning COM2 does not cut off what the user is saying on COM1. Audio that
overtakes its own `RADIO_SET` is dropped as well: the message is reliable, the audio does not wait for it. `END` is
taken with any `gen`.

**Where a radio is.** A radio without sites is at the client: at the aircraft for a pilot; for a controller or an
observer at its position and [visibility centres](protocol-v2.md#0x31-vis_center), at a height above the ground that
the server chooses. [`SITE_SET`](protocol-v2.md#0x61-site_set) gives controllers and observers up to 64 antennas in
places of their own; the server does not take it from pilots. Send a new site before the `RADIO_SET` that uses it. A radio with several sites
receives with whichever hears best, and transmits from all of them.

**Who may transmit.** Pilots and observers, on any frequency they tune. Controllers, on the frequencies of their
[`ATC_CONFIG`](protocol-v2.md#0x30-atc_config) and on 121.500. Supervisors, anywhere. The server ignores the transmit
flag of other radios. Everybody may listen to anything. [`VOICE_STATE`](protocol-v2.md#0x62-voice_state) says
what holds for this session now:

| `state` | Meaning | What a client does |
|---|---|---|
| 0 | this server has no voice, or it is switched off | shows it; sends no audio |
| 1 | receive only: the server knows no place for the client's radios yet | sends a position (or a `SITE_SET`), then waits for state 2 |
| 2 | ready | |
| 3 | muted by a supervisor, for `seconds` | shows it; sends no audio |
| 4 | the transmission was cut because it took too long | shows it; stops until the user releases the key and presses it again |

State 1 says nothing about the role. It ends when the server knows where the client is.

**Half duplex.** A radio that transmits does not receive. The other radios of the client go on receiving.

### Cross-coupling

Radios of the same group (1 to 32) are cross-coupled: what one of them receives goes out on the others. The server
does it; the client sends nothing for it. A transmission is coupled once, never from one coupled station to the next.
A listener that hears someone only by way of a coupled station gets flag `COUPLED`; the signal is that of both ways
together. If it hears the talker directly as well, it gets the audio once, without the flag.

## The VOICE datagram

Integers of two bytes are little-endian. `varint` is a LEB128 number in its shortest form, as in the
[motion contract](protocol-v2-motion.md). A body is at most 331 bytes from a client and 343 from a server.

**From a client**

| Field | Size | Meaning |
|---|---|---|
| `flags` | u8 | see below |
| `gen` | u8 | of the `RADIO_SET` this is sent under |
| `radios` | varint, 1 to 5 bytes | bit *n* set: on radio *n*. Never 0 |
| `seq` | u16 | number of the first frame, or see `END` |
| `frames` | rest | |

**From a server**

| Field | Size | Meaning |
|---|---|---|
| `flags` | u8 | see below |
| `heard` | 2 bytes × 1 to 8 | the radios of the receiver that hear it: `radio` u8 (0 to 31), `quality` u8 (26 to 255). No radio twice |
| `tx` | u16 | the server's number for the transmission, 1 to 65535 |
| `seq` | u16 | as the talker sent it |
| `frames` | rest | as the talker sent them |

| `flags` | Name | Meaning |
|---|---|---|
| bit 0 | `END` | the transmission is over. There are no frames |
| bit 1 | `TWO` | two frames, `seq` and `seq + 1`. Not together with `END` |
| bits 2 to 4 | | server only: the number of `heard` pairs, less one |
| bit 5 | `COUPLED` | server only: heard through a coupled station |
| bits 6, 7 | | 0 |

`frames` is one of:

| | |
|---|---|
| one frame | the Opus packet; it takes the rest of the body |
| `TWO` | length of the first packet (varint), the first packet, the second packet; the second takes the rest |
| `END` | nothing |

Each packet has 1 to 160 bytes. From `seq` to the end, both directions have the same bytes. A server therefore writes
only a new head for each listener and puts the client's own bytes behind it.

**Strict.** A receiver drops the whole datagram when a bit is set that must be 0, a varint is longer than it needs to
be, a radio is over 31 or named twice, `quality` is below 26, `tx` or `radios` is 0, a packet is empty or over 160
bytes, or bytes are missing or left over. It does not close the connection for that.

### Examples

All of them are in `tests/fixtures/v2/voice/bodies.tsv`. The packets are made up: they are short, and not real speech.

`client-one`: a pilot on COM2 (radio 1), under `RADIO_SET` generation 5, sends frame 1000.

```text
00                                     flags: one frame
   05                                  gen 5
      02                               radios: bit 1
         e8 03                         seq 1000
               78 11 22 33 44 55 66 77 88 99 aa bb    Opus
```

`server-one`: the same frame as a listener gets it, on its radio 0 with 30 dB. The bytes from `seq` on are the client's.

```text
00                                     flags: one frame, one pair
   00 bc                               radio 0, quality 188
         2c 01                         tx 300
               e8 03                   seq 1000
                     78 11 22 33 44 55 66 77 88 99 aa bb
```

`client-copy`: frames 1000 and 1001 in one datagram ([loss](#loss)).

```text
02 05 02 e8 03                         flags: TWO; seq 1000
               0c                      the first packet has 12 bytes
                  78 11 22 33 44 55 66 77 88 99 aa bb    frame 1000
                  78 16 27 38 49 5a 6b 7c 8d             frame 1001
```

`server-two-radios`: heard on radio 2 with 40 dB or better, and on radio 0 with 6 dB.

```text
04 02 ff 00 1a 2c 01 e9 03 78
```

`server-coupled`: heard on radio 3 with 15 dB, through a coupled station.

```text
20 03 57 01 00 e9 03 78
```

`client-end` and `server-end`: the transmission is over. Its last frame was 1003.

```text
01 05 02 ec 03
01 00 bc 2c 01 ec 03
```

## Signal

`quality` is the signal-to-noise ratio of the received audio, in dB. It is linear from 26 (6 dB: the squelch just opens)
to 255 (40 dB or better). Below 26 nothing is sent, so the values 0 to 25 never occur.

```text
dB      = 6 + (quality - 26) × 34 / 229
quality = 26 + (dB - 6) × 229 / 34
```

| `quality` | dB |
|---|---|
| 26 | 6 |
| 53 | 10 |
| 87 | 15 |
| 120 | 20 |
| 154 | 25 |
| 188 | 30 |
| 221 | 35 |
| 255 | 40 or better |

A signal that is already heard may fall to 4 dB before the server lets it go, so that it does not flutter at the edge.
Between 4 and 6 dB the server sends 26.

**What a listener does with it.** Keep the speech at the same level and add noise until the ratio is reached. That is
what a real receiver does: its gain control holds the level, and the noise comes up as the signal gets weaker. A
client with a radio effect of its own MAY map the dB value to that instead. Making speech quieter for a weak signal is
wrong. `quality` can change from one datagram to the next; go over to a new value smoothly.

## Sending

- **While the key is down**, send a frame every 20 ms, silence too. Send each frame as soon as it is encoded.
- **Opus**: 48 kHz, mono, exactly one frame of 20 ms in a packet. The server drops a packet that is not well formed or
  has another duration. openfsd's own clients use 16 kbit/s with variable bit rate, about 38 bytes a frame.
- **`seq`** counts frames of 20 ms. It goes up by 1 with each frame, wraps from 65535 to 0, and goes on over all
  transmissions of the session. A first frame may start anywhere above the last number; keep a jump below 32768.
- **`radios`** stays the same for the whole transmission. To add or remove a radio while talking, end it and begin
  another.
- **At the end**, send `END` three times, 20 ms apart. `seq` is the number of the frame that would have come next, the
  same in all three, and `radios` that of the transmission. The next transmission begins at least one number higher.
- **One at a time.** A session has one transmission at a time, on as many of its radios as it likes.
- If the connection cannot take a datagram now, drop it. Late audio is worth nothing.

### Loss

Do not rely on the error correction built into Opus: at these bit rates the encoder does not switch it on. Instead,
a datagram may carry **the frame sent before, once more, and the new one**: flag `TWO`, with `seq` the number of the
older frame. The datagrams then overlap:

```text
datagram      1        2          3          4
frames      1000   1000,1001  1001,1002  1002,1003
```

Any one of them can get lost and no frame is missing. The copy is the same bytes, not encoded again.

- Every sender MAY do so at any time, and switch between one and two frames within a transmission. When is its own
  choice. Advice: a client begins when more than 1 % of its voice packets got lost in the last few seconds, and stops
  below 0.5 %.
- Copies are for each way separately. A server that gets copies does not have to pass them on. A server MAY add them
  for the listeners that lose packets, from the last frame it keeps of each transmission.
- `TWO` MAY also carry two frames that are both new. That adds 20 ms of delay, so openfsd does not do it.

## Receiving

- **`tx`** tells transmissions apart. Keep a decoder and a jitter buffer for each. Several run at the same time when
  people talk over each other: mix them.
- **Frames** go in order of `seq`. Every frame of a datagram stands for itself: drop those you have, and use the others.
  Compare with serial arithmetic: *a* is newer than *b* if `(int16)(a − b) > 0`. A frame that is older than what was
  already played is late: drop it.
- **A gap** in `seq` says how many frames are missing. Wait for the next datagram, which may bring a copy; then let the
  Opus decoder conceal the gap.
- **`END`** can arrive more than once, and before the last audio. Play what is there up to `seq`, then stop. Its
  `heard` pairs repeat the last ones; their `quality` means nothing.
- **All three `END` can get lost.** When nothing came for a while, the transmission is over (advice: 250 ms). If more
  of the same `tx` comes after that, go on. The server does the same with a client that falls silent (advice: 500 ms)
  and sends `END` to the listeners.
- **`heard`** names the radios to play it on. Send it to the output of each, with its own `quality`. The pairs come best
  first, but do not rely on it. Ignore a radio you do not have; if none is left, ignore the datagram.
- **After retuning** a radio, the server may send the old channel for a moment. For about a second, ignore on that radio
  the `tx` numbers that were playing on it.
- Numbers of transmissions are used again, but not soon. Once a transmission has been over for some seconds, take the
  same `tx` as a new one, with a new decoder.

### Who is talking

`tx` identifies the talker's transmission, and [`VOICE_TALK`](protocol-v2.md#0x63-voice_talk) says whose it is: it
names the session, once when the listener begins to hear it and once when that is over.

**The talker is often someone the client has never heard of.** Radio carries much further than a client's view. The
aircraft or station can be hundreds of miles away: its position updates never come, and there is no
[handle](protocol-v2.md#handles) for it. This is the normal case, not an error:

- `VOICE_TALK` has the session ID, never a handle. The server sends [`SESSION_NAME`](protocol-v2.md#session-names) with
  the callsign right before it, unless the client has a handle for that session or was told its name not long ago.
  A client that sets `VOICE` MUST set `SESSION_NAMES` too.
- A client MUST play the audio and SHOULD show the callsign without knowing a position. It must not wait for a position,
  ask for one, or drop the audio.
- `VOICE_TALK` is reliable, so it can arrive after the first audio. Play at once; the name follows.
- Audio can come without it. A busy server tells names later, and not at all of a transmission that is over by then. It
  tells a client of at most 64 transmissions at a time, and of the others when one of those has ended.
- `on` 1 for a `tx` that is already on means that the client now hears it on that frequency.
- After the last `END`, and after `VOICE_TALK` with `on` 0, nothing more of that `tx` comes.

## Recordings

A controller's client can hand a recording to the server, which then repeats it on a frequency: an ATIS. It may be any
frequency but 121.500, not only those of its `ATC_CONFIG`. A session has up to 4 of them, numbered 0 to 3. The server
answers with `ERROR` when it does not take one: the session is not a controller's, or the server has no room.

A recording is a row of Opus packets of 20 ms, each behind its length (varint, 1 to 160). It has at most 262,144 bytes,
which is about two minutes at 16 kbit/s. The fixture `recording` begins like this:

```text
0c 78 11 22 33 44 55 66 77 88 99 aa bb    12 bytes: the first packet
01 78                                     1 byte: the second
```

[`LOOP_PUT`](protocol-v2.md#0x65-loop_put) carries it in parts of at most 4096 bytes, in order. Every part repeats the
frequency, the sites and the total. The server begins to play it when it has all of it, and until then goes on with
the one before. [`LOOP_DROP`](protocol-v2.md#0x66-loop_drop) stops it, and so does the end of the session. Listeners get a recording
like any other transmission, from the session that sent it.

## Limits

| Limit | openfsd's value | Over it |
|---|---|---|
| radios, sites, recordings of a session | 32, 64, 4 | the message is invalid |
| bytes of an Opus packet | 160 | the datagram is dropped |
| voice datagrams from a client | 60 a second, burst 25: what a stall of half a second holds back | dropped |
| transmissions begun | one per 400 ms, burst 8 | the audio is dropped until there is allowance again |
| `RADIO_SET`, `SITE_SET` | one per 200 ms, burst 20 | the last one counts, a little later; audio with its `gen` is dropped until then |
| length of a transmission | 60 s, controllers 180 s | cut: `VOICE_STATE` 4, until the key is released |
| radios of one listener in a datagram | 8, the best ones | the others are left out |

The server drops what is over a limit without an answer to each datagram, and tells the client once with `VOICE_STATE`.
Limits are server configuration: a client takes `max_radios`, `max_sites` and `seconds` from `VOICE_STATE` and MUST NOT
assume particular values. An overloaded server drops the weakest signals first.

A supervisor can stop an account from transmitting for some minutes with
[`VOICE_MUTE`](protocol-v2.md#0x64-voice_mute). The account goes on hearing the others.

## Compatibility

- **Capability bit 12**, `VOICE`, in `SERVER_INFO.caps` and `CLIENT_INFO.caps`. Unless both sides set it, neither sends
  any message or datagram on this page. This is a MUST: earlier builds close the connection when a frame of a type
  they do not know arrives, and answer an unknown message with `ERROR` 33.
- **Earlier clients** simply have no voice. Everything else works as before.
- **Reconnecting.** The capabilities belong to the connection. After a reconnect or a move to another server, wait for
  the new `SERVER_INFO`, then send `SITE_SET`, `RADIO_SET` and the recordings again.
- **Unknown values.** Drop a datagram with an unknown flag, and ignore a `VOICE_STATE.state` you do not know. A new
  form of the datagram will have a capability of its own.
- **Peer to peer.** Tickets allow `STATE` only. Voice always goes through the server.
- **FSD clients** have no form for any of this.

## Conformance

`tests/fixtures/v2/voice/bodies.tsv` has valid bodies of both directions, and bodies that a receiver must refuse. They
come from `gen.py` next to it, an encoder that shares no code with `src/v2/voice.c`. The messages are in
`tests/fixtures/v2/messages/60-*.txt` to `66-*.txt`. The Wireshark dissector `tools/wireshark/openfsd.lua` decodes both.
