# v2 golden fixtures

`messages/<type>-<name>.txt` hold at least one encoded example of every v2 application message
(see `docs/protocol-v2.md`). They are written by `gen.py`, an encoder that shares no code with
`src/v2/`, so the C codec is checked against an independent implementation. `gen.py` also writes
the catalog section of `docs/protocol-v2.md`, so every byte example in the docs is a fixture.

```sh
python3 tests/fixtures/v2/gen.py          # regenerate fixtures and the docs catalog
python3 tests/fixtures/v2/gen.py --check  # fail if anything is stale
```

Each file is a list of records separated by blank lines; lines starting with `#` are comments.

| Key | Meaning |
|---|---|
| `name` | fixture name (unique) |
| `desc` | what it shows |
| `self` | callsign of the FSD client the adapter serves (the resolver's own session), if it matters |
| `di` | the challenge the adapter puts in a `$DI` it renders |
| `dir` | `both`: FSD → v2 must give `hex`, and `hex` → FSD must give `fsd-out` (or `fsd`); `to-fsd`: only `hex` → FSD is checked; `no-fsd`: the message has no FSD form. No `dir`: no FSD side |
| `fsd` | the FSD line, without CRLF; `\xNN` is a raw byte, `\\` a backslash |
| `fsd-out` | what the message renders as, when that differs from `fsd` (normalized types) |
| `hex` | the encoded message; several `hex` lines are concatenated |

`sessions.txt` maps the callsigns the fixtures use to session IDs (16-bit edge number + 48
bits); the unit tests' resolver reads it.

`tests/unit/test_v2_msg.c` decodes every record, re-encodes it byte for byte, checks that every
truncation is rejected and that extension bytes survive. `tests/unit/test_v2_fsdmap.c` checks the
FSD side. `make fuzz` uses the records as seeds for the `v2msg` and `v2fsd` targets.

## Voice (`voice/`)

`voice/bodies.tsv` holds bodies of the `VOICE` datagram in both directions, one recording as `LOOP_PUT` carries it, and
bodies that must be refused (`docs/protocol-v2-voice.md`). `voice/gen.py` writes it, an encoder that shares no code
with `src/v2/voice.c`; `--check` fails if it is stale. `tests/unit/test_v2_voice.c` holds the field values and checks
the C code against the bytes both ways. They are also the seeds of the `v2voice` fuzz target.

## Transport (`transport.tsv`)

One encoding per line, `name<TAB>hex<TAB>description`; `#` lines are comments.
`transport_gen.py` writes the file, a small encoder made from `docs/protocol-v2-transport.md`
independently of the C codec; `--check` fails if it is stale. `tests/unit/test_v2.c` builds each item with `src/v2/packet.c` and
requires identical bytes, then decodes and re-encodes it. The examples in the protocol document are
copied from this file. Encrypted packets are not fixtures: their bytes depend on keys; the codec
fixtures cover everything around the AEAD.
