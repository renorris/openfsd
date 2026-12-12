# Nuklear

Version 4.13.4 (tag `v4.13.4`, commit `f101764f7a2ec99e0db7895d148069eda96cce2b`), the single
header from <https://raw.githubusercontent.com/Immediate-Mode-UI/Nuklear/v4.13.4/nuklear.h>.

- SHA-256 of `nuklear.h`: `96f1383bebb3c0a7eb167a79d3b614c1550dc280f6ba810d3a99f6f9f87409c1`

Kept:

| File here | Source |
|---|---|
| `nuklear.h` | `nuklear.h` at the tag, byte-identical |
| `LICENSE` | the licence text at the end of `nuklear.h`, copied out |

Licence: dual MIT or public domain (Unlicense), at our choice (see `LICENSE`). We use it under MIT.
It embeds stb_truetype, stb_rect_pack and stb_textedit (public domain) and the ProggyClean font
(MIT, Tristan Grimmer).

Only the GUI client (`make client`; `docs/client.md`) uses it. Its configuration (the `NK_INCLUDE_*`
switches) is in `src/gui/nk.h`, which every user includes instead of `nuklear.h`; the
implementation is compiled once, in `src/gui/nk_impl.c`, with the vendored libraries' flags
(no warnings, no `-Werror`). Project code includes the header through `-isystem`, so its
declarations do not trip our warnings.

To upgrade: download `nuklear.h` at the new tag, check that it builds with the configuration in
`src/gui/nk.h`, update this README (version, commit, hash) and `LICENSE` if the text changed, and
run `make client client-windows`.
