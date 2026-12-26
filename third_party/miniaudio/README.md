# miniaudio

Version 0.11.26 (tag `0.11.26`, commit `877ea4a7c2601c7b0f2a44e83dfac42e6470fea6`), the single header from
<https://raw.githubusercontent.com/mackron/miniaudio/0.11.26/miniaudio.h>.

- SHA-256 of `miniaudio.h`: `6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e`. Upstream
  publishes no checksums or signatures.

Kept, byte-identical to the tag: `miniaudio.h` and `LICENSE`.

Licence: public domain (Unlicense) or MIT No Attribution, at our choice (see `LICENSE`). We use it under MIT-0.

For the adapter library, the GUI client and the unit tests only, never the server. Its configuration (the
`MA_*` switches) is in `src/audio/ma.h`, which every user includes instead of `miniaudio.h`, because the sizes
of its structs depend on it: devices, sample conversion and ring buffers, without decoders, encoders,
generators, node graph, engine and resource manager. The implementation is compiled once, in
`src/audio/ma_impl.c`, with the vendored libraries' flags (no warnings, no `-Werror`, symbols hidden).

It opens the system's sound libraries when a context is made (WASAPI, Core Audio, PulseAudio or ALSA) and links
none of them, so the programs start on a computer that has none, and no sound library's headers are needed to
build on Linux. On macOS it needs Core Audio's declarations: `make client-macos` has our own
(`tools/macos/include/openfsd_apple.h`), which `make macos-check` compares with Apple's.

To upgrade: download `miniaudio.h` and `LICENSE` at the new tag, update the version, commit and hash here and
the version in `tests/unit/test_codec.c`, run `make test asan windows adapter-windows client-windows`, and
`make macos-check` on a Mac.
