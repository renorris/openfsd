# Cryptography

This page covers the primitives and the handshake behind the v2 transport: what openfsd uses, where it
comes from, the key file and join-link formats, and notes for anyone reviewing it. The FSD (v1)
protocol is unchanged and uses none of this. How passwords are checked, for every kind of login, is
under [Passwords](#passwords).

Status: the code is in `src/crypto/` and `src/app/keys.c`, with tests. Nothing on the network uses it
yet; the UDP transport and the v2 server come later.

## Primitives

| Primitive | Standard | Implementation | openfsd API |
|---|---|---|---|
| ChaCha20-Poly1305 AEAD | RFC 8439 | Monocypher `crypto_aead_init_ietf` + `crypto_aead_write`/`read`, one message per context | `aead_seal`, `aead_open` (Noise nonce), `aead_seal_ietf`, `aead_open_ietf` (any 12-byte nonce) |
| ChaCha20-Poly1305, many messages at once | RFC 8439 | ours (`src/crypto/aead_many.c`) with AVX2 or NEON; elsewhere a loop over the row above | `aead_seal_many`, `aead_open_many` (Noise nonce) |
| X25519 | RFC 7748 | Monocypher `crypto_x25519`, `crypto_x25519_public_key` | `x25519_public`, `x25519_shared` (fails on an all-zero result) |
| Ed25519 (pure, SHA-512) | RFC 8032 | Monocypher `optional/monocypher-ed25519` | `ed25519_keypair`, `ed25519_sign`, `ed25519_verify` |
| BLAKE2b | RFC 7693 | Monocypher `crypto_blake2b*` | `blake2b`, `blake2b_cat` |
| HMAC-BLAKE2b | RFC 2104, block 128 | ours, over Monocypher's BLAKE2b | `hmac_blake2b`, `hmac_blake2b_cat` |
| Noise HKDF | Noise rev. 34 section 4.3 | ours | `noise_hkdf` |
| MAC of cookies, knocks and marks | keyed BLAKE2b, 16-byte output | Monocypher | `cookie_mac` |
| Randomness | OS CSPRNG | `crypto_random` (`/dev/urandom` or `BCryptGenRandom`), unchanged | `noise_keypair_generate` |

Monocypher 4.0.3 is vendored in `third_party/monocypher/` (version, source, checksums and licence in its
README). It is the only third-party crypto code, and only `src/crypto/aead.c` includes it. Version 4.0.3
fixes a timing leak in EdDSA signing; do not go back to an older release.

The AEAD nonce for `aead_seal`/`aead_open` is Noise's: 4 zero bytes followed by the 64-bit counter
`n`, little-endian. RFC 8439's test vector in appendix A.5 uses exactly that layout and is one of the
unit tests.

## Many messages at once

`aead_seal_many` and `aead_open_many` do what `aead_seal` and `aead_open` do, for a batch of messages that
each have their own key, packet number and length. They exist for voice: one frame of 60 to 120 bytes goes to
every listener, sealed for each. Their results are byte for byte those of the single calls. The single calls
stay on Monocypher, which is also what the batch code is tested against.

A packet that short is two or three ChaCha20 blocks and six to ten Poly1305 blocks, too little to be parallel
in itself, so the work is parallel across messages (`src/crypto/aead_many.c`):

- **ChaCha20:** every vector lane computes another block, of any message, including the block 0 that gives a
  message its Poly1305 key. The lanes are filled from all messages in turn, so messages of unequal length
  waste next to nothing. AVX2 has 8 lanes. NEON has 4, and two vectors of 4 are interleaved.
- **Poly1305:** four messages in step; when one ends, the next takes its place. On AVX2 that is a message per
  vector lane with 26-bit limbs. On AArch64 it is 64-bit limbs with 128-bit products in ordinary registers,
  which took half the time of NEON code on an Apple M4.
- **Opening** computes the tags of a chunk of messages first and decrypts only those that match, as the single
  call does. The output of a forged message is wiped, and the others are not affected.

`src/core/cpu.h` says when vector code is used: AVX2 if the processor has it, NEON on every AArch64 processor.
Other processors, 32-bit builds, other compilers and Windows builds made with GCC run a loop over the single
calls, and so does a message longer than 11,200 bytes. `-DOPENFSD_NO_SIMD` builds only that loop.

`tests/bench/bench_seal.c` measures it; the command is at the top of the file. On an Apple M4 Pro, in
nanoseconds per packet, with 13 bytes of associated data:

| Data | `aead_seal` | 1 job | 8 jobs | 200 jobs |
|---|---|---|---|---|
| 60 bytes | 310 | 215 | 66 | 61 |
| 90 bytes | 386 | 219 | 94 | 89 |
| 120 bytes | 399 | 230 | 99 | 94 |
| 1,100 bytes | 1,770 | 856 | 561 | 580 |

## Noise handshake

Protocol name: **`Noise_IK_25519_ChaChaPoly_BLAKE2b`** (Noise specification revision 34).

```
IK:
  <- s
  ...
  -> e, es, s, ss
  <- e, ee, se
```

- **BLAKE2b, not BLAKE2s.** Earlier plans named BLAKE2s. Monocypher provides BLAKE2b only, and Noise
  defines both, so the protocol uses BLAKE2b (HASHLEN 64). Cipher keys are the first 32 bytes of each
  HKDF output, as the specification says for 64-byte hashes. The name is 33 bytes, so `h` starts as
  the name zero-padded to 64 bytes.
- **Message sizes.** Message 1 is the payload plus 96 bytes (ephemeral 32, encrypted static 32+16,
  payload tag 16). Message 2 is the payload plus 48 bytes. No message exceeds 65535 bytes. v2 packets
  are at most 1200 bytes, so in practice the payload limit comes from the transport.
- **Prologue.** Both sides must pass the same prologue. The transport should put its version and
  anything else both sides already know (such as the connection IDs) there, so a mismatch fails the
  handshake.
- **All-zero DH results are fatal.** `x25519_shared` returns an error when the peer's key is a
  low-order point, and the handshake fails. Noise allows this check; it rejects keys that would
  otherwise contribute nothing to the session key.
- **Errors.** A call rejected for its arguments (wrong role or step, a buffer too small, a message of
  impossible length) leaves the handshake as it was. Any other failure (a tag mismatch, an all-zero DH
  result, no randomness) wipes the handshake, which then fails every call. A failed read never leaves
  plaintext in the caller's payload buffer.
- **Split.** `noise_ik_split` gives each side a send and a receive key and wipes the handshake. Read
  the handshake hash (`noise_ik_handshake_hash`) before splitting if you need it for channel binding.
  Transport messages start at nonce 0 in each direction; the v2 transport uses the packet number as the
  nonce, which must never repeat under one key.
- **What IK gives.** The client must know the server's static key before it connects (from a join link
  or a signed server list). Message 1 authenticates the client to the server and encrypts the client's
  static key; message 2 authenticates the server. Payloads in message 1 have forward secrecy only
  against the client's key being compromised later, not the server's (Noise section 7.7), so message 1
  payloads should carry only what the handshake needs.
- **Replay.** Message 1 has no freshness of its own: replayed to the server, it is accepted again. The
  server answers with a new ephemeral key, so the replayed session shares no keys with the original and
  the attacker can do nothing with it, but the server must not act on a message 1 payload (such as a
  login) until the session has proved it is live. The v2 transport puts the server's address-bound,
  expiring cookie in the prologue, so a message 1 is valid only with its own cookie, remembers recent
  ephemerals, and reports a connection to the application only after key confirmation (see
  [protocol-v2-transport.md](protocol-v2-transport.md)); the unit tests pin this behaviour.

The unit tests run both official vectors for this protocol name, from cacophony and snow (handshake
and transport messages, plus the handshake hash in cacophony's).

## Stateless cookies

`cookie_mac(out16, key32, data, len)` is BLAKE2b keyed with a 32-byte server secret, with a 16-byte
output. The transport will MAC the client's address and a coarse timestamp so it can check a returned
cookie without keeping state. Compare cookies with `crypto_ct_equal`, and rotate the secret
periodically.

The same function makes two more things of the v2 transport ([the knock](protocol-v2-transport.md#the-knock)),
each with a key of its own:

- **knocks**, by which a client shows that it has the server's public key: the key is
  BLAKE2b-256 of the label `openfsd-v2 knock` and the public key;
- **marks**, by which a server knows its own cookies and connection IDs after a restart: the key is BLAKE2b-256
  of the label `openfsd-v2 marks`, keyed with the static private key. A mark is the MAC cut to 8 or 5 bytes, over a
  byte that says what it is for, and the data.

## Key files

Long-lived private keys live in small text files, created on first use by
`keys_load_or_create_static` (the server's X25519 Noise key) and `keys_load_or_create_identity` (an
Ed25519 device key):

```
# openfsd x25519 key. Keep this file secret.
# public: <43-character public key>
openfsd-x25519-v1 <43-character private key>
```

The Ed25519 form is the same with `ed25519`, and stores the 32-byte seed. Keys are written as
unpadded base64url. Comment and blank lines are ignored; the `# public:` line is for people and is
never trusted (the public key is always derived from the private one).

- A new key is written to a file of its own (`<path>.<random>.new`), flushed to disk, then hard-linked
  into place, which fails if the file already exists. A crash never leaves a half-written key, and two
  processes creating the same key at once end up using one key. On filesystems without hard links it falls back to a rename.
- On POSIX the file is created mode 0600, and a key file that group or others can read is refused,
  as ssh does (`chmod 600` it). Container secret mounts must use mode 0400 or 0600.
- On Windows the file inherits its directory's ACL: keep the data directory private. Moving keys to
  DPAPI or the OS keychain is left for later.
- A file that is malformed or holds the wrong kind of key is an error and is never overwritten.

## Public key text and join links

A public key in text is 43 characters of unpadded base64url (RFC 4648 section 5), in canonical form:
`+`, `/`, `=` and non-zero spare bits in the last character are rejected, so each key has exactly one
text form.

A join link names a server and pins its Noise static key:

```
openfsd://<host>:<port>#<server public key>
openfsd://<host>#<server public key>
```

- `host` is a DNS name, an IPv4 address, or an IPv6 address in brackets (`[2001:db8::1]`).
- `port` is 1-65535, without leading zeros. Without one, the SRV records of the host say where the server is, and
  without those it is port 6810 ([v2-server.md](v2-server.md#a-join-link-without-a-port)). `openfsd://host#key` and
  `openfsd://host:6810#key` count as links to the same server.
- One `/` may come before the `#`; the scheme is case-insensitive. User info, paths, queries and
  anything after the key are rejected.

Example (the key is the bytes 0x00 to 0x1f):

```
openfsd://fsd.example.org:6809#AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8
```

Since the key sits in the fragment, browsers and proxies never send it to a server. A client that
follows a link should refuse a server that proves a different key; it should not fall back to
trusting the first key it sees.

## Passwords

The store has a bcrypt hash of each password (cost 10, a random salt), and nothing else of it. bcrypt takes 40
to 60 ms of CPU for each check, on purpose: whoever gets a copy of the store has to spend that on every guess.

**Remembered passwords** (`src/app/pwmem.c`). When bcrypt has found a password right, the server keeps a
fingerprint of it in memory: HMAC-SHA256 with a key of 32 random bytes made when the server starts, over the CID,
the stored hash and the password, each with its length. The next check of that account against the same stored
hash compares fingerprints (`crypto_ct_equal`) and does not run bcrypt, whether they are equal or not.

- The answer is always bcrypt's. bcrypt takes the password and a NUL, repeated until there are 72 bytes, so
  several strings are one password to it. The fingerprint is over those 72 bytes (`bcrypt_key`), which are also
  all that our bcrypt computes a hash from.
- A new password means a new stored hash, which fits no fingerprint. The account is read from the store at every
  check, so nothing else about it is remembered.
- An entry ends 24 hours after bcrypt last ran for it, however often it was used, and when 16,384 other accounts
  have logged in since. Entries are wiped when they go, and all of them when the server stops. Nothing of them is
  written to the store, the log or an answer.

What this costs: **somebody who can read the memory of the running process** gets the key and the fingerprints, and
can try passwords against them far faster than against bcrypt. The same person sees every password as it arrives, and
the key that signs login tokens. A swap file or a core dump can hold that memory too (see "Limits of wiping" below).
**A copy of the store alone is worth exactly what it was before.**

**A refusal takes as long as a check** (`src/app/pwpace.c`). An account that does not exist needs no bcrypt, and neither does
a wrong password for one that is remembered. If that showed, anybody could find out which accounts there are. So every
refused password takes one place among the checks, on a thread of its own and for the time of a check, whatever the reason.
Either bcrypt runs, or the thread sleeps for as long as bcrypt would have taken: one of the last eight times that were
measured, a little longer or shorter. When the last bcrypt was 10 seconds ago or more, nobody knows how long one takes now. Then
the refusal runs one for nothing, and that is measured. So however many passwords somebody tries for accounts that do not
exist, they cost about one bcrypt in 10 seconds. When the machine gets more to do, or less, the times from before say
nothing any more: as soon as one bcrypt takes about twice as long as all those that are known, or half as long, or two in a
row are a tenth beyond them, those are forgotten, and the next refusals run a bcrypt each until four times are known again.

**What needs no check does not wait for one** (`src/net/gate.c`). Every login first looks at the account, in a job of its own in
front of the checks. That look answers a right password that is remembered, a login token or device key, good or bad, and
"the store does not answer". It takes as long for an account that does not exist, but for some microseconds. So whoever
has logged in within 24 hours is let in at once, also while others guess passwords. All the rest waits for the
checks. Who comes first, and who is refused as busy when too many wait, depends on the address they come from
([abuse limits](abuse-limits.md#who-waits-for-a-check)), and is decided before anything about the account shows.

This holds for plaintext FSD, v2, logins that edges forward to a core, and the website and API. A suspended account is
told so only with the right password. The website's login does not say it at all.

Guesses go at bcrypt's pace, for every account and for all addresses together: about 20 a second for each thread that does checks
([how many there are](operations.md#threads)). The limit for each address comes first ([abuse limits](abuse-limits.md)).

What it does not hide:

- **The time of one answer**, on a server without other load, says next to nothing: 840 refusals of each kind, one after the
  other, took the same to 0.2 ms. Somebody who makes checks of their own all the time and knows the last eight times to 0.05 ms could guess right
  in about 58 to 63 of 100 cases, and in 52 to 55 with 1 ms of noise from the network. Many attempts for one account make that
  surer, but how many there can be is limited ([password attempts](abuse-limits.md#password-attempts)).
- **A sleeping thread leaves the CPU free.** On a server with one CPU, somebody can keep it busy with other requests and try a password
  at the same moment. In a test the server answered a third fewer of those requests while a bcrypt ran than while a thread
  slept, so a few attempts tell whether an account exists. With four CPUs there was no difference.
- **Load that comes in pulses** shorter than 10 seconds. A refusal without a bcrypt takes the time of the last bcrypts, not of one that
  would run now. Whoever can make the server busy from outside for a second can find out with one or two attempts whether an
  account exists. In tests with one CPU a bcrypt then took 65 to 110 ms and a sleep 55 ms, with four CPUs 67 and 55 ms. Load that
  lasts longer is measured: the first bcrypt under it, 10 seconds after the last one or sooner, ends this.
- **A stored hash with a higher cost than 10**, from an imported database, takes longer than any refusal without a bcrypt. That
  shows that the account exists. It ends when the account gets a new password.
- Who is online is public anyway, with the CID.

**Guessing** (`src/net/pwguard.c`). How many wrong passwords may be tried from an address and for an account:
[password attempts](abuse-limits.md#password-attempts). An attempt beyond that is refused before anybody looks at the
password, in the same words whether it was right, wrong, or there is no such account. Addresses and accounts are kept in
memory only as hashes with a key of 32 random bytes made when the server starts.

**What a neighbour can find out.** An account has more attempts at an address from which it logged in before. So somebody
at the same address can learn, by trying wrong passwords for a CID until they are refused, whether that account logged in
from there in the last 30 days. They learn nothing about other addresses, nor about the password. We accept that: without the
difference, whoever guesses at an account could keep its owner out at home, and who is online is public anyway.

## Constant-time review notes

C promises nothing about timing, so this is a review of the source, not a guarantee. Everything that
handles secrets runs in time that depends only on public lengths, and secret data never selects a
branch, a loop count or a memory address.

**Monocypher** (4.0.3, as used):

- ChaCha20, Poly1305 and BLAKE2b are add-rotate-xor and multiply code with no tables and no
  data-dependent branches. Poly1305 relies on 32x32-to-64-bit multiplies being constant time, which
  holds on x86-64 and AArch64, the platforms openfsd targets.
- X25519 uses a Montgomery ladder with masked conditional swaps (`fe_cswap`).
- Ed25519 signing uses a fixed-base comb whose table lookup reads every entry and selects with masks
  (`lookup_add`, `fe_ccopy`). 4.0.3 makes those masks `volatile` and unrolls the copy because a
  compiler was seen turning the selection into a secret-dependent branch or pointer swap.
- Ed25519 verification (`ge_frombytes_neg_vartime`, the sliding-window double scalar multiply) is
  variable time, which is fine because every input is public.
- The AEAD tag check is `crypto_verify16` (xor-or, then branch-free comparison to zero), and decryption
  only runs after it passes.
- `crypto_wipe` zeroes through a `volatile` pointer.

**Our wrappers** (`src/crypto/aead.c`, `noise.c`, `keytext.c`, `src/app/keys.c`):

- `crypto_ct_equal` ORs the XOR of every byte through `volatile` loads, then turns the result into
  0/1 arithmetically. Its time depends only on `n`.
- `aead_open` branches on whether the tag matched, which is the public result. On failure it wipes
  the output buffer.
- `x25519_shared` checks for an all-zero result with `crypto_ct_equal` and branches on that. Whether
  the result is zero depends only on the peer's public key, so this reveals nothing about the private
  key.
- `noise.c` branches only on role, step, lengths, DH results that are zero (public, as above) and tag
  results (public). It uses no tables. HKDF intermediates, DH outputs, temporary cipher keys and the
  split outputs are wiped after use. The handshake is wiped on failure and on split, and the ephemeral
  private key as soon as both DHs that use it are done.
- `keytext.c` has its own base64url codec for 32-byte keys, because `base64_encode`/`base64_decode` in
  `encode.c` use alphabet tables and branches that are fine for public data but not for private keys.
  The codec uses masks instead of tables and branches only on whether the whole text was valid. The
  unit tests cross-check it against `base64_encode`.
- `keys.c` parses the file by its line structure (the tag, newlines, `#`), which is public. Trimming
  trailing whitespace compares the last key character with whitespace, and that comparison is always
  false for a valid file. The file buffer and the decoded key are wiped once used. File I/O happens once
  at startup, and nothing in it can be timed from the network.
- `noise_keypair` and `noise_handshake` hold secrets inline. Callers own their copies and must wipe
  them (`crypto_wipe_mem`) when done; the handshake wipes its own.

**Batches** (`src/crypto/aead_many.c`):

- ChaCha20 is additions, xors, fixed rotations and shuffles with fixed patterns. Poly1305 is additions,
  shifts, masks and multiplications: 32x32 to 64 bits in AVX2 vectors, 64x64 to 128 bits in ordinary
  registers. Both are constant time on x86-64 and AArch64. The final reduction selects with a mask.
- Branches, loop counts and addresses depend on the number of jobs, their lengths and whether a tag matched.
- **Carries are never taken from a comparison.** Written as `sum < block` on 128-bit integers, a carry became
  a jump on secret data with GCC for x86-64, at the flags we build with. The code takes the upper half of a
  wider sum instead.
- The compiled code was checked for this. `chacha_1`, `chacha_2`, `mac_rows1`, `mac_rows2`, `mac_rows4`,
  `poly4_rows` and `poly_finish`, which hold all arithmetic on secrets except the splitting of keys into
  limbs, are kept out of line so that this is easy: the only conditional jumps in them are those of the loops,
  on the number of blocks. That was so with clang (Apple 17, LLVM 23) and GCC 11, 15 and 16 for AArch64, and
  with clang 17 and GCC 13, 15 and 16 for x86-64, at `-O2`. Look again after a change to these functions or
  with a new compiler.
- Keystream, Poly1305 states and the tags computed when opening are wiped, the keystream once per call. A last
  function call overwrites the part of the stack where the functions above kept keys and cipher states.

**Limits of wiping:** the compiler may leave copies of secrets in registers or spilled to the stack.
Memory is not locked, so secrets can reach swap, and core dumps can contain them. Turn off core dumps
for production servers.

## What an external review should check

1. The constant-time properties above in **compiled code**, not just the source: `fe_cswap`,
   `fe_ccopy`, `lookup_add`, `crypto_verify16`, our `crypto_ct_equal` and the functions of `aead_many.c`
   named above, for the compilers that build releases (clang on macOS, gcc on Linux, mingw-w64 gcc for
   Windows) at the flags in the `Makefile`.
   Monocypher's `tests/ctgrind.c` (in the release tarball) under Valgrind is one way to do it.
2. `noise.c` against the Noise specification, revision 34, sections 5 and 7.5: the token order, which
   DH each side computes for `es`/`se`, MixHash of the prologue and of the pre-message `s`, nonce
   resets in MixKey, and the Split key order.
3. Nonce use in the transport, once it exists: one key per direction, packet numbers never reused,
   the replay window, and what happens when the counter nears 2^64 (rekey or close; never wrap).
4. Replay of message 1 and what the server does before the session is confirmed (see above).
5. Ed25519 policy: Monocypher's check is cofactorless and accepts small-order and mixed-order public
   keys (all 10 such Wycheproof cases in the fixture subset verify). Before device keys are registered
   to accounts, decide whether to reject small-order keys at registration.
6. Key files: creation races, the permission check, behaviour on unusual filesystems, and the Windows
   ACL story.
7. That nothing outside `src/crypto/aead.c` includes Monocypher, and that no code compares secrets
   with `memcmp`.

## Tests

- `tests/unit/test_aead.c`: RFC 8439 2.8.2 and A.5; RFC 7748 5.2 (including 1 and 1000 iterations)
  and 6.1, plus low-order points; RFC 8032 7.1 (TEST 1, 2, 3, 1024, SHA(abc)); RFC 7693 appendix A and
  the appendix E self-test (keyed and unkeyed); the last keyed BLAKE2b KAT entry; HMAC-BLAKE2b and the
  cookie MAC against Python's `hmac` and `hashlib`; every single-bit change to an AEAD ciphertext, tag
  and AD rejected; Wycheproof subsets.
- `tests/unit/test_aead_many.c`: every implementation the processor can run, the vector code and the portable
  loop, against `aead_seal` and `aead_open`: RFC 8439 A.5 in every place of batches of 1 to 21; messages made
  so that Poly1305's final reduction has something to do, which random ones never bring about; random batches
  of 1 to 100 messages of 0 to 1,300 bytes, unaligned, in place and not, with bytes around every output that
  must stay as they are; changed tags, data, associated data, keys and packet numbers, one bad message among
  good ones; every single bit of a message changed. `AEAD_MANY_ROUNDS=N` makes the random part longer. Under
  an emulator that runs AVX2 but does not say so, build with `-DOPENFSD_ASSUME_AVX2`.
- `tests/unit/test_noise.c`: the cacophony and snow vectors; every single-bit change to either
  handshake message rejected with nothing left in the payload buffer; wrong server key, wrong
  prologue, low-order ephemeral; message 1 replay; truncation to every length; the largest payload and
  one byte over; misuse of roles and order; HKDF against its definition.
- `tests/unit/test_pwmem.c`: remembered passwords: random passwords and their neighbours (repeated, cut, longer, with
  NULs) judged as by bcrypt; other hashes and accounts, 24 hours, the size of the table, many threads at once. Whether
  bcrypt ran is counted. With a clock of its own: every kind of refusal is on the thread for the checks once, and as long as a
  bcrypt; one bcrypt in 10 seconds is enough; stopping. What needs a check and what does not, the order of the answers and
  "busy" are in `test_net.c`, `test_fsd_sec.c`, `test_v2srv.c`, `test_roles.c` and `test_web.c`.
- `tests/unit/test_keys.c`: key text and join links, key file format, creation, mode, refusal of
  readable files, wrong kinds.
- `tests/fuzz/fuzz.c`: targets `noise` (both handshake messages), `aead` and `link`. Anything other
  than the original message must be rejected without leaking plaintext.

Fixtures in `tests/fixtures/crypto/` record their source URL (pinned to a commit) and the SHA-256 of
the file they were taken from. `tests/fixtures/crypto/extract.py` regenerates them: the Wycheproof files
keep the first 5 tests for each flag (96-bit nonces only for ChaCha20-Poly1305).
