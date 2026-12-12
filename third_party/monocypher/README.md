# Monocypher

Version 4.0.3 (released 2026-06-15), from <https://monocypher.org/download/monocypher-4.0.3.tar.gz>
(also attached to the GitHub release <https://github.com/LoupVaillant/Monocypher/releases/tag/4.0.3>;
the two downloads are byte-identical).

- SHA-256 of the tarball: `8cc9bc341a66249016db9bd70e9142d8d0aef9945973744b1ac05dbc55d8ee66`
- SHA-512 of the tarball: `40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d540251ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965`,
  matching `monocypher-4.0.3.tar.gz.sha512` as published on monocypher.org. Upstream publishes
  checksums (SHA-512 and BLAKE2b) but no signature.

Kept, byte-identical to the tarball:

| File here | File in the tarball |
|---|---|
| `monocypher.c`, `monocypher.h` | `src/` |
| `optional/monocypher-ed25519.c`, `optional/monocypher-ed25519.h` | `src/optional/` (SHA-512 and RFC 8032 Ed25519) |
| `LICENCE.md` | `LICENCE.md` |

Licence: dual BSD-2-Clause or CC0-1.0, at our choice (see `LICENCE.md`). We use it under BSD-2-Clause.

openfsd code never includes these headers outside `src/crypto/aead.c`; everything else goes through
`src/crypto/aead.h` and `src/crypto/noise.h`. Compile flags are in the Makefile (`MONO_FLAGS`): like
SQLite, it is built with its own flags, without our warnings or `-Werror`.

To upgrade: download the new release and its `.sha512` from monocypher.org, check the hash, compare
with the GitHub release asset, replace the files above, update this README, and run `make test asan`
(the RFC, Wycheproof and Noise vectors in `tests/unit/test_aead.c` and `tests/unit/test_noise.c`
must still pass).
