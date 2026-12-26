# Opus

libopus 1.6.1, from <https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz>.

- SHA-256 of the tarball: `6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1`, matching
  `SHA256SUMS.txt` in the same directory of downloads.xiph.org.

Kept, byte-identical to the tarball: what the encoder and decoder need in the floating-point build, 130 C
files and 56 headers, and `COPYING`.

| Files here | In the tarball | Without |
|---|---|---|
| `include/*.h` | `include/` | the multistream and projection headers |
| `celt/*.c`, `celt/*.h` | `CELT_SOURCES` in `celt_sources.mk`, and their headers | custom modes, `tests/`, and the assembly and intrinsics (`arm/`, `mips/`, `x86/`) |
| `silk/*.c`, `silk/float/*.c`, their headers | `SILK_SOURCES`, `SILK_SOURCES_FLOAT` in `silk_sources.mk` | `fixed/`, `tests/`, the intrinsics, `debug.c` |
| `src/*.c`, `src/*.h` | `OPUS_SOURCES`, `OPUS_SOURCES_FLOAT` in `opus_sources.mk` | multistream, projection, `mapping_matrix.c`, the demo programs |

The neural parts (`dnn/`: deep packet loss concealment, DRED, OSCE) are left out: their weights are larger
than all of the rest.

The vector code is left out because it gains little for a voice at 16 kbit/s: at 20 ms a frame and complexity
5, plain C takes about 65 us to encode and 8 us to decode on an Apple M4 Pro (Apple clang 17). NEON took 6 %
off the encoder and nothing off the decoder; SSE2, SSE4.1 and AVX2 took off at most 3 % (x86-64 code under
Rosetta: not measured on an Intel or AMD processor). Opus also chooses its AVX2 code without asking whether
the operating system saves those registers (`XGETBV`); where it does not, the program would crash. Plain C has
nothing a processor may lack.

Licence: BSD-3-Clause (see `COPYING`), with royalty-free patent grants. Its notice has to be with every
program that has Opus inside: the GUI client has it built in (`openfsd-client --licenses`), and the adapters
have it as a file.

For the adapter library, the GUI client and the unit tests only. **Never in the server**, which forwards
voice as it comes. It is built with its own flags (`OPUS_FLAGS` in the Makefile), without our warnings or
`-Werror`:

- `VAR_ARRAYS`: its working memory is on the stack of the thread that calls it.
- `OPUS_EXPORT` is empty and symbols are hidden: with upstream's default our adapter library would export
  Opus' functions as its own.
- `ENABLE_HARDENING` is **not** set. It checks some of Opus' internal state and calls `abort()` when a check
  fails, which in an adapter would end the user's pilot or controller client. Packets are checked before they
  get to the decoder.

What it makes of the same sound differs in the last bits between compilers and processors: never compare
samples in tests.

To upgrade: download the new release, check it against `SHA256SUMS.txt`, replace the files above (compare the
three `.mk` lists with the old ones for new files; a missing header stops the build), put the version here and
in `OPUS_FLAGS` and `tests/unit/test_codec.c`, and run `make test asan windows adapter-windows client-windows`.
