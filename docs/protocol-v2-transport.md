# v2 transport

This page specifies the v2 transport: how a client and an openfsd server exchange encrypted,
authenticated packets over UDP, open and close connections, keep them alive, move them between
addresses, and carry two kinds of application data: an ordered reliable message stream and
unreliable datagrams. What the messages and datagrams contain is the application's business and is
specified elsewhere; the transport treats them as opaque bytes.

The key words MUST, MUST NOT, SHOULD and MAY are used as in RFC 2119. The reference implementation is
`src/v2/packet.c` (wire format) and `src/transport/` (connections); every byte example below is
copied from the golden fixtures in `tests/fixtures/v2/transport.tsv`, which an independent encoder
produced. Cryptographic primitives and the Noise handshake are described in [crypto.md](crypto.md).

Status: implemented and tested on a simulated network and over loopback. The v2 server and client
that use it come later.

## Overview

- Every packet is one UDP datagram of at most **1200 bytes** of payload. Nothing is fragmented.
- A server answers only whoever has its public key: the first packet carries a [knock](#the-knock).
- A connection starts with a **stateless cookie exchange** (INITIAL, RETRY), then a **Noise IK**
  handshake (`Noise_IK_25519_ChaChaPoly_BLAKE2b`) in one round trip. Each Noise message carries an
  opaque application payload: the client's hello and the server's reply.
- After the handshake every packet is a **short-header packet** protected with ChaCha20-Poly1305,
  one key per direction, the packet number as the nonce.
- Packet payloads are sequences of **frames**: acknowledgments, reliable stream data, datagrams, time
  requests and responses, path validation, resume tokens, close.
- Connections are named by **connection IDs**, not addresses, so a client may change address or
  port (NAT rebinding, Wi-Fi to cellular) without reconnecting. The server validates the new path.
- Sending is governed by **delay-based congestion control** (BBR-like), **pacing**, and a **hard
  per-connection byte budget**. Datagrams that cannot be sent in time are dropped, least important
  first, never queued without bound.

## Conventions

Integers in headers are big-endian. Fields marked *varint* use the QUIC variable-length encoding
(RFC 9000 section 16): the two high bits of the first byte give the length (1, 2, 4 or 8 bytes) and
the remaining bits hold the value, big-endian, up to 2^62 - 1. A receiver MUST accept non-minimal
encodings; a sender SHOULD use the shortest.

| Value | Encoding |
|---|---|
| 37 | `25` |
| 15293 | `7b bd` |
| 494878333 | `9d 7f 3e 7d` |
| 151288809941952652 | `c2 19 7c 5e ff 14 e8 8c` |

Times on the wire are microseconds. A connection ID (CID) is 8 bytes, chosen at random by the side
that will receive packets carrying it; 0 is never a valid CID.

## Packets

The two high bits of the first byte give the form: `10` long header, `01` short header, `11` the
[UNKNOWN](#unknown) packet. Anything else is not a v2 packet and is dropped.

### Long header

Used only before a connection is established.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `0x80 | type` (type in the low 2 bits; bits 2–5 MUST be zero) |
| 1 | 4 | version (`00000001` for this specification; `00000000` in VERSION) |
| 5 | 8 | destination CID |
| 13 | 8 | source CID |
| 21 | | type-specific body |

| Type | Name | Direction | Body |
|---|---|---|---|
| 0 | INITIAL | client → server | `token_len` (1) · token · `msg1_len` (2) · Noise message 1 · zero padding |
| 1 | RETRY | server → client | `token_len` (1) · token |
| 2 | HANDSHAKE | server → client | `msg2_len` (2) · Noise message 2 |
| 3 | VERSION | either | `count` (1) · `count` × version (4 each) |

**INITIAL.** The datagram MUST be exactly 1200 bytes; the padding after message 1 MUST be zero, and a
server MUST drop an INITIAL that is shorter or has non-zero padding. The destination CID is 0 (the
client does not know the server's yet); the source CID is the CID the client wants packets sent to.
The first INITIAL a client sends to a server carries a [knock](#the-knock) as its token and no Noise
message (`msg1_len` = 0). Fixture `initial-knock` (first 48 of 1200 bytes; the server's public key is
`20`…`3f`):

```
80 00 00 00 01 00 00 00 00 00 00 00 00 01 02 03 04 05 06 07 08 11 01 b0 fe 7b c1 27 75 9f 39 74
1e 8b 71 70 26 b3 12 00 00 00 00 00 00 00 00 00 ...
```

Clients of releases up to v2.0.0-rc.1 send neither (`token_len` = 0). Fixture `initial-no-token`:

```
80 00 00 00 01 00 00 00 00 00 00 00 00 01 02 03 04 05 06 07 08 00 00 00 00 00 00 00 00 00 00 00 ...
```

After a RETRY, the client sends INITIALs with the token and Noise message 1. Fixture `initial-token`
(a 21-byte token `a0`…`b4`, then `msg1_len` = 0x69 = 105; first 48 bytes):

```
80 00 00 00 01 00 00 00 00 00 00 00 00 01 02 03 04 05 06 07 08 15 a0 a1 a2 a3 a4 a5 a6 a7 a8 a9
aa ab ac ad ae af b0 b1 b2 b3 b4 00 69 cc cc cc ...
```

**RETRY.** Destination CID = the INITIAL's source CID; source CID 0. The token is at most 64 bytes.
Fixture `retry`:

```
81 00 00 00 01 01 02 03 04 05 06 07 08 00 00 00 00 00 00 00 00 15 a0 a1 a2 a3 a4 a5 a6 a7 a8 a9
aa ab ac ad ae af b0 b1 b2 b3 b4
```

**HANDSHAKE.** Destination CID = the client's CID; source CID = the server's CID for this connection.
Fixture `handshake` (56 bytes of message 2, `bb`):

```
82 00 00 00 01 01 02 03 04 05 06 07 08 55 55 55 55 55 55 55 55 00 38 bb bb bb ... (79 bytes)
```

**VERSION.** Version field 0; destination CID = the source CID of the packet it answers, source CID =
that packet's destination CID; then up to 16 supported versions. Fixture `version`:

```
83 00 00 00 00 11 11 11 11 11 11 11 11 22 22 22 22 22 22 22 22 02 00 00 00 01 0a 0a 0a 0a
```

### Short header

Used for everything after the handshake.

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `0x40 | (pn_len - 1)`; bits 2–5 MUST be zero |
| 1 | 8 | destination CID |
| 9 | 1–4 | packet number, truncated to `pn_len` bytes |
| | | ciphertext of the frames |
| | 16 | AEAD tag |

The header (bytes 0 through the packet number) is the AEAD associated data. A packet MUST have at
least one byte of ciphertext. Fixture `short-header` (CID `0a0b0c0d0e0f1011`, packet number 0x1234 in
two bytes) and `short-header-pn1` (packet number 7 in one byte):

```
41 0a 0b 0c 0d 0e 0f 10 11 12 34
40 0a 0b 0c 0d 0e 0f 10 11 07
```

### UNKNOWN

A server's answer to a short-header packet whose destination CID it does not have, but gave out: it was
restarted, or gave the client up while that was away. For a CID that it never gave out a hidden server
says nothing ([The knock](#the-knock)).

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `0xc0` |
| 1 | 8 | the destination CID of the packet it answers |

It is exactly 9 bytes, so always shorter than what it answers. Fixture `unknown`:

```
c0 0a 0b 0c 0d 0e 0f 10 11
```

It is not protected: the server has no key for it, and anybody who saw one packet of the connection can
make it. So it proves nothing, and a client MUST NOT end a connection because of it. It only makes the
client look ([Silence](#liveness)).

A server MUST NOT answer an UNKNOWN packet, and SHOULD limit how many it sends (openfsd: 20,000 a
second, and none while it is overloaded). Only servers send it: a client drops packets of connections it
does not have without a word. An older endpoint that does not know this packet drops it, and notices a
restart by the silence.

### Packet numbers

**Packet numbers.** Each direction numbers its packets 0, 1, 2, … and never reuses a number under a
key. The sender truncates the number to the fewest bytes that represent at least twice the distance
to the largest number the peer has acknowledged (RFC 9000 section 17.1); the receiver recovers the
full number as the value closest to one more than the largest it has received (RFC 9000 appendix
A.3). Gaps are allowed.

### Packet protection

ChaCha20-Poly1305 (RFC 8439) with the Noise nonce layout: 4 zero bytes followed by the full 64-bit
packet number, little-endian. Keys come from the Noise split: each side's send key encrypts what it
sends. A packet that fails authentication MUST be dropped silently; it changes no state.

**Replay window.** The receiver keeps the set of packet numbers it has accepted (as ranges) and a
floor below which everything is considered seen. A packet whose number is below the floor or already
in the set MUST be dropped before decryption. When the set is full, the oldest range is folded into
the floor; an attacker can therefore only make old packets unacceptable, never acceptable twice.

## Handshake

```
client                                        server
INITIAL(token=knock, msg1=∅)      ──────────▶  check knock (no state; reply is smaller)
                                  ◀──────────  RETRY(token = cookie)
INITIAL(token, msg1(hello))       ──────────▶  check cookie, then Noise; half-open state
                                  ◀──────────  HANDSHAKE(msg2(reply))
short packets                     ──────────▶  connection established (key confirmation)
```

### The knock

A server that is hidden (openfsd: [`--v2-hidden`](v2-server.md#a-port-that-nobody-sees)) sends nothing to
anybody who has not shown that they have its static public key. To a scanner the port looks like one
whose packets a firewall drops. The token of a client's first INITIAL shows it:

| Size | Field |
|---|---|
| 1 | kind, `01` |
| 16 | MAC |
| 0–47 | reserved: a client sends nothing here; a server includes it in the MAC and otherwise ignores it |

```
key = BLAKE2b-256("openfsd-v2 knock" (16 bytes) · server's static public key (32))
MAC = BLAKE2b-128 keyed with key, over: the 21 bytes of the long header · kind · reserved bytes
```

The header holds the version and the client's CID, so a knock is good for one CID. A client MUST send it
in every INITIAL that has no cookie. It costs no round trip: it is in the packet that was sent before too.
Its place and format are the same in every version of the protocol, because the VERSION answer depends on
it as well.

A hidden server answers a packet of nobody it has a connection with in these cases only:

| Packet | Condition | Answer |
|---|---|---|
| INITIAL, another version | a valid knock | VERSION |
| INITIAL without a valid cookie | a valid knock, or a cookie that this server made and that is too old, or from another address, or from before a restart | RETRY |
| short header, a CID it does not have | the CID is one that this server gave out | UNKNOWN |

To know its own cookies and CIDs after a restart, openfsd puts a mark into them: a keyed BLAKE2b under a
key made from its static private key. A cookie ends with 8 bytes of it. A server's CID is 3 random bytes
and 5 bytes of mark, so a guessed CID is answered once in 2^40 tries. For clients both are opaque.

What the knock is not:

- Not a secret per user. Whoever has the join link has the key. The login decides who may come in.
- Not fresh. Somebody who can read a client's packets on their way can send one again and gets a RETRY. They
  see the server's traffic anyway.
- No help against an address that is simply flooded.

A server that is not hidden answers an INITIAL without a knock with RETRY, and every CID it does not have
with UNKNOWN. It treats a knock like any token that is not a valid cookie, so a client that
knocks can connect to every server, also to those of older releases.

**Cookie.** Until a client returns a valid cookie the server keeps no state for it and every
response is smaller than the datagram it answers (a RETRY or VERSION answers a 1200-byte INITIAL with
at most 96 bytes), so the server cannot be used to amplify traffic towards a spoofed address. The
openfsd cookie is 29 bytes: key id (1), seconds since the server started (4, big-endian), a
16-byte `cookie_mac` (keyed BLAKE2b) over the client's address family, 16-byte address, port, key id
and timestamp, and the server's mark (8, [above](#the-knock)). The server rotates its secret every 60 s and accepts cookies made with the current or
previous secret, at most 120 s old. The cookie format is private to the server; clients treat it as
opaque. A client follows at most 8 RETRYs per server.

**Noise.** `Noise_IK_25519_ChaChaPoly_BLAKE2b`; the client knows the server's static public key in
advance (join link or server list). The prologue is

```
"openfsd-v2" (10 bytes) · version (4, big-endian) · token_len (1) · token
```

with the token the INITIAL carries. Binding the cookie into the prologue means a captured message 1
authenticates only together with its own cookie: it cannot be replayed from another address, or once
the cookie has expired. A client MUST write a fresh message 1 (new ephemeral key) for each new token.

**Payloads.** Message 1's payload is

| Size | Field |
|---|---|
| 8 | the client's CID (MUST equal the INITIAL's source CID) |
| 1 | resume token length (0–128) |
| n | resume token (opaque; see [Failover](#failover-and-resume-tokens)) |
| ≤ 600 | application hello |

and message 2's is the server's CID (8 bytes) followed by up to 600 bytes of application reply.

**Server processing of an INITIAL**, in this order:

1. Unknown version: answer with VERSION (only for full-size INITIALs, and from a hidden server only to a
   valid knock).
2. No token, or a token that is not a valid cookie for the source address: answer with RETRY. A hidden
   server does so only for a valid knock or a cookie of its own; otherwise it drops the packet.
3. A message 1 whose ephemeral key belongs to a live connection: if that connection is still waiting
   for the client's first short packet and the address matches, resend the HANDSHAKE; otherwise
   drop it (replay). A message 1 whose ephemeral belongs to a recently ended connection is dropped.
4. The limit of connections, of handshakes per address or of handshakes in all exceeded, or the application's
   cheap check of the (now validated) source address refuses it (openfsd: twice the sessions per
   address already there): drop it (the client will time out and try its next server). With too many
   half-open connections the oldest of them is ended instead. Which addresses come first when there
   are too many handshakes in all: [abuse limits](abuse-limits.md#who-comes-first-in-a-flood).
5. Noise processing; if it fails, drop it.
6. The application decides from the client's static key, address and hello whether to accept, and
   writes its reply. It MUST NOT act on the hello yet (for example log a user in): the client has not
   yet proved it holds the session keys.
7. Send HANDSHAKE. The connection is half-open: the server sends nothing else on it, and forgets it
   after 5 s.

The client, on a valid HANDSHAKE, is established. It MUST then send a short packet promptly (it sends
a PING and a TIME_REQUEST). The server becomes established on the first short packet that
authenticates (key confirmation); only then does the application see the connection.

**Retransmission.** The client resends its INITIAL until it gets a HANDSHAKE, first after 300 ms,
then doubling the delay up to 2 s, each delay randomized by ±25%. The delay keeps growing across
failovers and starts over at 300 ms once a handshake completes, so a crowd of clients reconnecting
together cannot flood a busy server. The server resends the HANDSHAKE whenever the same INITIAL
arrives again.

## Frames

A short packet's plaintext is a sequence of frames, each starting with a one-byte type. A receiver
MUST close the connection with PROTOCOL (code 2) on an unknown type or a malformed frame, and MUST
validate every frame in a packet before acting on any of them. *Eliciting* frames oblige the
receiver to acknowledge the packet.

| Type | Name | Eliciting | Body |
|---|---|---|---|
| 0x00 | PADDING | no | (each zero byte is one frame) |
| 0x01 | PING | yes | — |
| 0x02 | ACK | no | largest *varint* · delay *varint* · range count *varint* · first range *varint* · (gap *varint* · range *varint*) × count |
| 0x03 | STREAM | yes | offset *varint* · length *varint* · data |
| 0x04 | DATAGRAM | yes | app type (1) · length *varint* · body |
| 0x05 | TIME_REQUEST | yes | t1 *varint* |
| 0x06 | TIME_RESPONSE | no | t1 *varint* · t2 *varint* · t3 *varint* |
| 0x07 | CLOSE | no | code *varint* · length *varint* · reason (≤ 256 bytes, UTF-8) |
| 0x08 | RESUME_TOKEN | yes | length *varint* (1–128) · token |
| 0x09 | PATH_CHALLENGE | yes | 8 random bytes |
| 0x0a | PATH_RESPONSE | yes | the 8 bytes of the challenge |
| 0x0b | ACK_FREQUENCY | yes | sequence *varint* · threshold *varint* (1–64) |
| 0x0c | VOICE | no | app type (1) · length *varint* · body. Only between peers that both announced it ([below](#voice-voice)) |

Fixtures:

```
frame-ping            01
frame-datagram        04 07 03 70 6f 73                      type 7, body "pos"
frame-stream          03 00 05 05 68 65 6c 6c                offset 0, 5 bytes
frame-stream-offset   03 80 01 11 70 03 61 62 63             offset 70000, "abc"
frame-time-request    05 bb 9a ca 7b                         t1 = 1000000123
frame-close           07 41 00 03 62 79 65                   code 0x100, "bye"
frame-resume-token    08 03 74 6f 6b                         "tok"
frame-path-challenge  09 01 02 03 04 05 06 07 08
frame-ack-frequency   0b 41 2c 10                            sequence 300, threshold 16
frame-voice           0c 03 04 6f 70 75 73                   type 3, body "opus"
```

### ACK

Ranges of received packet numbers, newest first, as in QUIC: `largest` is the highest number
acknowledged; `first range` is how many numbers below it are also acknowledged; each further range is
preceded by a gap (`gap + 2` below the smallest number of the previous range is the largest of the
next one). At most 32 ranges per frame. `delay` is the time between receiving the largest packet and
sending the ACK, in microseconds shifted right by 3. Acknowledging a packet number that was never
sent is a protocol violation.

```
frame-ack          02 40 64 40 64 00 05                  largest 100, delay 800 µs: 95–100
frame-ack-ranges   02 43 f2 4c 35 02 0a 03 05 41 e8 00   largest 1010, delay 25000 µs:
                                                         1000–1010, 990–995, 500
```

A receiver acknowledges an eliciting packet within 25 ms (max ACK delay), and at once when
`threshold` eliciting packets are unacknowledged (2 unless the peer asked otherwise, below) or when a
packet arrives out of order: below the largest received, or with a gap before it. ACKs are never
acknowledged themselves. Any packet a side sends carries an ACK when one is owed, so traffic in both
directions needs no ACK-only packets. (A packet with a VOICE frame carries it if there is room and no
TIME_RESPONSE waits to go with it.)

### ACK_FREQUENCY

A sender may ask its peer to acknowledge less often: `ACK_FREQUENCY(sequence, threshold)` sets the
number of unacknowledged eliciting packets at which the peer acknowledges at once. The receiver
applies a request whose sequence number is at least one more than the last one it applied (the
first may have any number) and ignores older ones, so a reordered request never undoes a newer one.
A threshold of 0 or above 64 is malformed (PROTOCOL). The frame changes nothing else: the 25 ms max
ACK delay, the immediate ACK on reordering or a gap, and loss detection stay as they are, so a lost
packet is still reported about one round trip after the next one arrives, whatever the threshold.

openfsd asks for about four ACKs per congestion window: the threshold is the congestion window
divided by four times the average size of its recent eliciting packets, rounded down to a power of
two, at least 2 and at most 16 (`max_ack_threshold`; 2 or less never sends the frame). It sends
the frame in the next packet that goes out anyway, keeps at most one request in flight, and sends
the current value again if the packet carrying it is lost. So a connection sending fewer than 40
packets per second is unaffected (the 25 ms timer acknowledges each packet first), and a busy one
gets an ACK every few packets or every 25 ms, whichever comes first. Measured on the simulated
network at 1,000 datagrams per second, 20 ms each way and 3% loss: 0.08 ACK packets per packet
instead of 0.50, losses reported 45 ms after sending on average (43 ms without the frame), and every
report within RTT + max ACK delay.

### Loss detection

As RFC 9002: a packet is lost when a packet sent at least 3 later is acknowledged, or when a later
packet is acknowledged and it was sent more than 9/8 × max(smoothed RTT, latest RTT) ago. A probe
timeout (smoothed RTT + max(4 × RTT variance, 10 ms) + max ACK delay, doubling on each expiry) sends an
eliciting packet when acknowledgments stop. The 10 ms floor (RFC 9002 has 1 ms) leaves room for a peer
whose timers run a few ms late: on a short path a probe that fires just before the ACK it waits for
costs a packet each way for nothing (measured on loopback: one spurious probe for every second
snapshot packet with 1 ms). RTT samples come from the newest acknowledged eliciting
packet, minus the peer's reported delay; packets with a [VOICE](#voice-voice) frame have rules of their own.

### Reliable stream (STREAM)

Each direction has one ordered byte stream. Messages are written to it as *varint* length followed
by that many bytes (1–16384); the receiver delivers each message once, whole and in order. STREAM
frames carry a byte range of the stream; the receiver acknowledges the packet, and the sender
retransmits any range whose packet was lost (in new packets, with new numbers). Duplicate or
overlapping data is ignored.

Flow control is a fixed window: a sender MUST NOT send stream bytes at or beyond the lowest
unacknowledged offset plus 32768; a receiver closes the connection with PROTOCOL if it receives such
data. openfsd buffers up to 256 KiB of unacknowledged stream data per connection and refuses more
(the application decides whether to wait or close).

### Datagrams

A DATAGRAM frame carries one application datagram: an 8-bit application type and up to 1167 bytes
of body (what fits in one packet). The transport never retransmits a datagram. Instead, for every
datagram the application queues, exactly one of these follows:

- **acked**, with the packet number that carried it, when that packet is acknowledged;
- **lost**, with the packet number, when that packet is declared lost or the connection ends;
- **lost** with no packet number, when the datagram was dropped before it was sent.

The application can therefore implement latest-state reliability: resend the newest state for
whatever was lost, never the stale datagram.

Datagrams wait in a small per-connection queue (64 entries, 8 KiB) for at most 100 ms. Each carries a
priority from the application (0 is the most important). When the queue is full, the least important
(then the oldest) datagram is dropped; datagrams older than 100 ms are dropped; and congestion
control never makes the queue grow. Packets carry queued datagrams most important first. The
application may also add datagrams to a packet while it is being built ("pull" mode), so that a
snapshot can be made at the last moment with exactly the room that is left.

### Voice (VOICE)

A VOICE frame has the layout of DATAGRAM and is meant for sound, which is worth nothing when it is
late: many small frames, 25 to 50 a second for each voice, that are sent now or not at all and are
never sent again. What the body holds is in [voice](protocol-v2-voice.md).

**Capability.** Releases before voice do not know the frame and close the connection on it
(PROTOCOL). A peer MUST NOT send it before it has announced capability `VOICE` (bit 12 of
`SERVER_INFO.caps` and `CLIENT_INFO.caps`, [capabilities](protocol-v2.md#versioning-and-extensions)) on this
connection and has the other's announcement of it. The version of the transport is the same with and
without. After a failover the capabilities count anew. The first frame may overtake the message with
the sender's capabilities, so a peer that announced VOICE accepts the frame at any time.

**Not eliciting.** A listener would otherwise answer every sender's frame within 25 ms: 25 packets a
second up for 50 down. Instead the sender adds a PING to the next voice packet when nothing it sent
for about half a second was eliciting. openfsd takes 436 to 563 ms, a fixed value for each
connection by its CID, so that the ACKs of thousands of listeners to one voice do not all come back
together. A listener thus sends about two ACKs a second (measured on the simulated network: 125
packets a minute, with DATAGRAM frames in their place 1499). The ranges of these ACKs tell the
sender what became of every voice packet, and they give it an RTT sample:

- A voice packet is lost when a packet at least 3 numbers higher is acknowledged and it is not. This
  is only counted: there is no timer for it, no retransmission and no report to the application.
  What lies below the lowest range of an ACK stays unknown.
- When the largest number an ACK acknowledges is that of a voice packet, the time since it was sent
  is a sample if the ACK newly acknowledges something eliciting, as in RFC 9002, 5.1.
- A lost PING calls for no probe (PTO): the next comes with the voice.

**Sent at once.** A voice packet has one VOICE frame, at most 1024 bytes of body, and besides it at
most an ACK and the PING. It does not wait for the congestion window, pacing, queued datagrams or
the reliable stream, which would hold it for a round trip or more. Two limits remain, and a frame
that they do not allow now is dropped and counted, never queued:

- the per-connection [budget](#congestion-control). Voice may use it to the end; on a connection
  with voice everything else stops two packets short of that, so a transfer at the edge of the
  budget does not silence it. If there is more voice than the budget holds, those two packets are
  never free; then waiting data still gets a packet 50 ms after the last one (or 8 full packets'
  worth of the budget after it, if that is longer, below 192 kB/s), and voice pays for it. With twice
  as much voice as the default budget holds, that is at least 15 snapshots or 20 packets of the
  reliable stream a second, for under 5 % of the voice frames;
- on an address that is not validated yet, 3 × the bytes received from it, less 128 bytes that stay
  for the PATH_CHALLENGE and ACKs.

**Outside of congestion control.** Voice packets do not count as bytes in flight, and neither their
acknowledgment nor their loss reaches the bandwidth model. They come at the pace of speech whatever
the window says, so their delivery rate says nothing about the path. As samples they would do harm:
each ACK would begin a round, and after ten of them, five seconds, the model would have forgotten
the bandwidth it measured and be at the minimum window.

**Liveness.** A client's keepalive and its probes of a silent server go by its other packets, as if
it did not talk: talking brings no answer from a server that has nothing to say. A server's voice
packet with a PING is its keepalive. Received voice packets are packets like any other: whoever
hears them knows that the peer is there.

```
frame-voice-long   0c 03 40 50 00 01 02 …                   type 3, 80 bytes 00…4f: a two-byte length
```

### Network time (TIME_REQUEST, TIME_RESPONSE)

The client sends `TIME_REQUEST(t1)` with its clock; the server answers `TIME_RESPONSE(t1, t2, t3)`
with t2 = when the request arrived and t3 = when the response was sent, both on the server's clock.
The server's clock for this purpose is its network time. An openfsd server that runs the control
plane (every `openfsd serve`) sets it to Unix time, to the microsecond, when it starts, so that the
edges of a group agree ([deployment](deployment.md)) and a restarted server goes on with the time it
had. They agree only as well as their system clocks do. Earlier builds took whole seconds, so their
time moves by up to a second with every restart.
On receipt at t4 the client has a sample:

    offset = ((t2 - t1) + (t3 - t4)) / 2        rtt = (t4 - t1) - (t3 - t2)

`TIME_RESPONSE` is not eliciting, and a server MUST answer every request (it may combine the answer
with an ACK). openfsd sends it with the ACK of the request, within the max ACK delay; t3 accounts for
the wait. The client keeps the last 32 samples and uses the offset of the one with the smallest
RTT: on a path with symmetric delays the sample least disturbed by queueing is the most accurate.
openfsd clients send a burst of 8 requests 250 ms apart after the handshake, then one about every
4 s in the next packet that goes out anyway (an ACK or data; the keepalive always carries one), never
in a packet of its own. On a simulated path with 40 ms delay and 0–30 ms jitter each way the
estimate is within 5 ms of the truth.

**How wrong an estimate can be.** The two ways of a round trip need not take equally long, so a sample
is wrong by up to `rtt / 2`, and an estimate that ages by its drift on top (openfsd counts 200 ppm).
An estimate is therefore an interval, not a number.

**A new connection** (a failover, or a reconnect with a resume token) may lead to a server whose network
time differs. The client settles its time once, before it uses it:

1. It keeps the estimate it has. Its own clock is not a fallback, because it can be days from network time.
2. Until the first sample it SHOULD send no `STATE`, and SHOULD hold back those that arrive: their
   times are the new server's, and the old estimate may not fit them.
3. A first sample with an `rtt` over 100 ms may be far off (a server that starts up reads its socket
   late). The client asks again at once and takes the better of the two.
4. If the old estimate is the narrower interval and the two overlap, it stays. Otherwise the new one
   counts, and the client adds the difference to every network time it keeps from before (`t0` of the
   motion states it shows, the start of a blend). The aircraft then stay where they are. Without this
   step they jump: at 250 kt, 0.78 s of difference are 100 m.

**On the same connection** the server's time is one and the same, so a better sample only corrects the
estimate. The client eases the correction in: network time runs at most 5 % faster or slower meanwhile
and never backwards. The time it stamps its own states with follows the same way, but stays within
half of what the server's [validator](protocol-v2-motion.md#server-validation) accepts (50 ms ahead, 1 s behind),
because a state beyond that would be refused.

A motion state stamped with the client's own clock looks days old. Every model then runs it to its
5-minute horizon ([motion](protocol-v2-motion.md#time)).

```
frame-time-response   06 bb 9a ca 7b c0 00 00 01 2a 05 f2 00 c0 00 00 01 2a 05 f2 96
                      t1 = 1000000123, t2 = 5000000000, t3 = 5000000150
```

### Resume tokens (RESUME_TOKEN)

The server may give the client an opaque token (up to 128 bytes); it is sent until acknowledged.
Only servers send it: a server that receives RESUME_TOKEN MUST close the connection with PROTOCOL.
The client keeps the newest token and presents it in message 1 when it fails over (see below). What the token means is up to the
application (typically: which session to resume on another server).

### Close (CLOSE)

`CLOSE(code, reason)` ends the connection immediately. The closing side sends it, then for 3 × PTO
answers any further packets from the peer with CLOSE again (at most 3 times) and sends nothing else.
The receiving side stops sending at once and drains (drops everything) for 3 × PTO. Codes:

| Code | Name | Meaning |
|---|---|---|
| 0 | NORMAL | the application closed |
| 1 | INTERNAL | the sender failed (out of memory, etc.) |
| 2 | PROTOCOL | malformed frame or protocol violation |
| 4 | STREAM_LIMIT | the reliable send buffer overflowed |
| 5 | BUSY | the server is full |
| ≥ 0x100 | — | application-defined |

Codes 3 (idle), 6 (no common version) and 7 (handshake timeout) are reported locally to the
application and never sent.

## Liveness

- **Keepalive.** The client sends a packet at least once per second (`keepalive`): when it has sent
  nothing else for that long, a `TIME_REQUEST` (eliciting). The server answers it with `TIME_RESPONSE`
  and `ACK` (not eliciting), and that answer is the server's keepalive: the server sends one of its
  own (a `PING`) only after 1.25 × `keepalive` without sending anything (voice packets without a PING
  do not count), that is when the client's keepalive went missing. So an idle connection costs exactly one small packet per second in each
  direction (measured: 60 packets per minute each way, 31 bytes average from the client and 44 from
  the server, also on a 0.3 ms path with 3 ms of jitter, where equal timers on both sides raced and
  cost 1.3 packets per second from the client and 1.7 from the server). A busy connection needs no
  keepalives: its data and ACKs are the packets.
- **Silence.** A client that has heard nothing for more than 1 s probes every 200 ms; after **3 s**
  of silence it fails over (below). A server closes a connection after 10 s of silence (IDLE,
  reported locally, nothing sent).
- **UNKNOWN.** When a client receives an [UNKNOWN](#unknown) packet from its server's address with the
  server's CID of an established connection, it sends a `PING` at once. If a second one comes, and
  nothing that authenticates arrives until two PTOs after the first (at least 100 ms), the server really
  does not know the connection: the client connects anew, as in a failover, but to the same server
  first, which is there. Anything that authenticates in between makes it forget the UNKNOWN packets. So
  a server that was restarted has its clients back in a few round trips, not after 3 s. Forged packets
  cost a connection a `PING` now and then. Somebody who sees its packets and can forge the server's
  address can also make a client that loses everything for two PTOs connect again sooner than it would
  have by itself; it keeps its session.
- **Absence.** Silence counts only if somebody was there to hear it. When an endpoint's clock goes on
  by more than 1.5 s at once (the thread waited for a slow disk, the process was stopped, the
  computer slept), what the peer sent meanwhile is unread or never arrived. openfsd then gives nobody
  up for another second, neither for silence nor in a handshake. In that second a client probes five
  times, so a session survives an absence as long as the other side still has it (a server: 10 s). A
  peer that did go is noticed at the end of it.

## Connection IDs and migration

Packets are routed by destination CID only. If an authenticated packet that is the highest-numbered
so far arrives from a new address, the server:

1. switches to sending to the new address and sends a `PATH_CHALLENGE` there (repeated each PTO);
2. until the challenge is answered, sends at most 3 × the bytes it has received from that address;
3. on a matching `PATH_RESPONSE`, reports the new address to the application;
4. if no response arrives within max(3 × PTO, 1 s), or a packet arrives again from the old address,
   returns to the old address.

While the challenge is unanswered, the allowance also decides what a packet can hold. openfsd sends
nothing with less than 64 bytes of it left, and otherwise:

- An ACK leaves room for a `PATH_CHALLENGE` or `PATH_RESPONSE` that waits: with fewer ranges, only
  its newest or, in the smallest packets, in the packet after them. So the challenge goes out with
  the first packet the allowance permits.
- A `RESUME_TOKEN`, `ACK_FREQUENCY` and datagrams that are too large for the allowance wait until
  the address is validated.
- A CLOSE whose reason does not fit goes without the reason.

The client answers every `PATH_CHALLENGE` with a `PATH_RESPONSE` carrying the same 8 bytes. Clients
do not migrate servers (they fail over instead). Reordered or replayed packets from an old address
never move the path, because only the highest-numbered packet counts and replays are dropped before
decryption.

## Failover and resume tokens

A client is configured with an ordered list of servers (address and static key). After 3 s of
silence (or [sooner](#liveness), when the server says that it does not know the connection), or when a handshake cannot complete, it moves to the next server in the list (wrapping
around), with a new CID and a full handshake, and presents its newest resume token in message 1. The
reliable stream starts over and every outstanding datagram is reported lost; the application decides
what to send again.

## Congestion control

openfsd uses a compact BBR (version 1 style) model, which is delay-based: it estimates the bottleneck
bandwidth (maximum delivery rate over 10 round trips) and the minimum RTT (10 s window), paces at a
gain times that bandwidth and keeps at most twice the bandwidth-delay product in flight (2.89 times
during startup), so the
bottleneck queue stays small whatever its size. Loss alone does not shrink the window.

- STARTUP (gain 2.89) until bandwidth stops growing by 25% for three rounds, then DRAIN, then
  PROBE_BW cycling gains 1.25, 0.75, 1, 1, 1, 1, 1, 1 one minimum RTT each; PROBE_RTT (4 packets for
  200 ms) when the minimum RTT has not been refreshed for 10 s.
- Initial window 10 packets; minimum 4 packets (1200 bytes each).
- **Pacing**: a token bucket at the pacing rate with a burst of 1 ms or two packets.
- **Budget**: a hard per-connection cap (openfsd default 512 KiB/s), as a token bucket with a burst
  of 100 ms or two packets, applied after congestion control. The server sets it; the transport
  never exceeds it whatever the network allows. The links between the servers of a network carry many
  people's traffic and have 16 MiB/s each (`tp_conn_set_budget`).

Measured on the simulated network: on a 250 KB/s bottleneck with a 40 ms RTT a bulk sender reaches
96% of the bottleneck with about 16 ms of queueing and no loss; with a 60 KB/s budget on a fast path
it sends 58 KB/s.

Acknowledgments, path validation and CLOSE are not subject to congestion control (they are small
and bounded by what the peer sends). Neither is voice, for the reasons given [there](#voice-voice),
but it is subject to the budget.

## Versions

Long headers carry the version. A server that receives a full-size INITIAL with a version it does
not support answers with VERSION listing what it supports (and keeps no state); a hidden server needs a
[knock](#the-knock) for it, which is the same in every version. A client that
receives a VERSION packet for its CID that does not list its own version stops (no common version);
it MUST ignore a VERSION packet that lists its version (a forgery or a stale answer). Version
`0x00000000` is reserved for VERSION packets. The version is also in the Noise prologue, so a
handshake cannot be downgraded.

## Limits

| What | Limit |
|---|---|
| UDP payload | 1200 bytes; INITIAL exactly 1200 |
| Token | 64 bytes (openfsd cookies are 29, a knock is 17) |
| Hello / reply payload | 600 bytes each |
| Resume token | 128 bytes |
| Reliable message | 16384 bytes |
| Stream window | 32768 bytes beyond the lowest unacknowledged offset |
| Datagram body | 1167 bytes |
| Voice body | 1024 bytes |
| ACK ranges | 32 per frame |
| ACK_FREQUENCY threshold | 1–64 |
| CLOSE reason | 256 bytes |
| Server defaults | 4096 connections, 1024 half-open, 10 new handshakes per second per address (burst 20; IPv6 per /64, and 16 times as many per /48). openfsd's server sets others: [abuse limits](abuse-limits.md#v2-transport-udp-default-port-6810) |
