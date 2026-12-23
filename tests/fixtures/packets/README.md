# Packet fixtures

`*.tsv` files hold one packet per line: `type`, `field-count`, `source-callsign`, then the raw line
(without CRLF), tab-separated. `#` lines are comments. `tests/unit/test_proto.c` parses every line and
checks all three values.

`docs-examples.tsv` contains every example in `docs/protocol.md` at the time the C rewrite began. The
expected values were produced by a separate Python tokenizer, not by the C code under test. When the docs
are rewritten (phase P7), examples move here first and the docs copy them from these files.
