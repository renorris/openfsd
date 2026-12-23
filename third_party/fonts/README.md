# Fonts

The GUI client (`make client`; `docs/client.md`) draws its text with these fonts. They are compiled
into the client with `tools/embed.c`, and `src/gui/backend_glfw.c` bakes them with Nuklear's font
baker. The server never uses them.

| File here | Font | Source | SHA-256 |
|---|---|---|---|
| `Inter-Regular.ttf` | Inter 4.1, Regular: the interface | `extras/ttf/Inter-Regular.ttf` of `Inter-4.1.zip`, <https://github.com/rsms/inter/releases/tag/v4.1> | `40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82` |
| `Inter-SemiBold.ttf` | Inter 4.1, SemiBold: titles and emphasis | `extras/ttf/Inter-SemiBold.ttf` of the same zip | `78a843fade9d4612a5567302fb595b56976eb5fcebf4fea5a5912d638bafcde3` |
| `JetBrainsMonoNL-Medium.ttf` | JetBrains Mono 2.304, NL (no ligatures), Medium: the map's data blocks | `fonts/ttf/JetBrainsMonoNL-Medium.ttf` of `JetBrainsMono-2.304.zip`, <https://github.com/JetBrains/JetBrainsMono/releases/tag/v2.304> | `44099e1efefba55637e0abbbf8dd3f526e59523345888a257bb01d39df4af74c` |

The files are as released, unchanged.

Licence: both are under the SIL Open Font License 1.1, with no Reserved Font Name. The licence
texts are `OFL-Inter.txt` (Copyright (c) 2016 The Inter Project Authors) and
`OFL-JetBrainsMono.txt` (Copyright 2020 The JetBrains Mono Project Authors). The OFL lets the fonts
be bundled with software of any licence, as here, provided their copyright notice and licence go
with each copy; it allows that in the font's own metadata. The client embeds each file whole, so its
`name` table (copyright, ID 0; licence, ID 13; licence URL, ID 14) is in every client binary.

To upgrade: download the release zip, copy the file in, and update the version, source and hash
here.
