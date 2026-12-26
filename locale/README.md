# The words people read

Every text openfsd shows or sends to a person is in this directory, by key. None is written in the code.
English (`en.toml`) is the language the others are made from, and the one people see where a translation has
nothing.

## The file

```toml
[gui.launcher]

# Button, under the password.
sign_in = "Sign in"

# Under the button when the password was wrong. {name}: the network's name.
refused = "{name} did not accept that CID and password."

# {count}: people online now.
online = { one = "{count:d} person online", other = "{count:d} people online" }

help = """
A long text can go over several lines. A backslash at the end of a line \
joins it to the next one."""
```

It is TOML: comments, `[sections]`, `"texts"`, `"""long texts"""`, and `{ one = …, other = … }` for a text
that changes with a number. Nothing else of TOML is read. The list at the top of the file has its parts: search for a part's
title to get there.

- **Sections** begin with the component: `common`, `server`, `web`, `sweatbox`, `client`, `adapter`, `gui`,
  `adapters` (what the adapters share), one for each adapter (`vpilot`…), and `ctl` (the installer and
  openfsdctl). The rest says where the text is: a screen, a command, a file format.
- **Keys** say what the text is for, not how it is worded: `refused`, not `did_not_accept`. The wording can
  change; the key stays.
- **A comment** above a text tells a translator what they cannot see in it: where it is, what it does, what
  each placeholder stands for. "Open" is a verb on a button and an adjective on a door.
- **`# max 63`** right above a text is the most bytes it may have in any language, without its placeholders.
  Use it where there is a real limit, such as a field of the protocol.
- **Placeholders** have names: `{callsign}`. One that is not a string has a printf conversion: `{count:d}`,
  `{miles:.1f}`, `{size:lld}`. A brace is written twice: `{{`. A `%` is just a `%`.
- **Log lines** are in sections named `log` (`[server.log]`, `[server.v2.log]`). They stay in English in every
  language, so that people can search for them and `openfsdctl` can read them.

## Whole texts

A text is a whole sentence, a whole label, or a whole line. It is never a part that the code joins to others:
languages order words differently, and nobody can translate `" of "`. So:

| Not | But |
|---|---|
| `"Starting "` + name + `"…"` | `starting = "Starting {name}…"` |
| `n == 1 ? "" : "s"` | `{ one = "{n:d} file", other = "{n:d} files" }` |
| `on ? "on" : "off"` in a sentence | two texts, one for each |
| `"the " + kind + " has no name"` | one text for each kind |

Two whole sentences may stand one after the other. Values go into a text as they are: a callsign, a number, a
file's name, never a word that would have to be translated.

## In the code

`tools/text.c` makes the texts into code when openfsd is built. The key `sign_in` under `[gui.launcher]` is

| In | It is | With placeholders |
|---|---|---|
| C, one person's program | `T(gui_launcher_sign_in)` | `text_snprintf(z, sizeof z, T(gui_launcher_refused), name)` |
| C, the server | `TL(s->lang, server_v2_welcome)` | `text_snprintf(z, sizeof z, TL(s->lang, …), …)` |
| C, a number | `TN(gui_launcher_online, n)`, `TNL(lang, …, n)` | the same |
| C, a log line | | `log_info(TE(server_log_listening), addr, port)` |
| C, a table | `TR(gui_launcher_sign_in)`, read by `text_get(lang, ref)` | |
| C# | `Text.LauncherSignIn` (without the component) | `Text.LauncherRefused(name)` |
| bash (`[ctl…]`) | `$T_users_title` (without `ctl`) | `tf T_users_made "$name" "$cid"`; `tn T_servers "$n" "$n"` |
| `live.js` (`[web.live]`) | by its key, from the page | the same |

- The compiler checks the arguments of a format against the English text (`src/core/text.h`).
- The server uses the language of the person it answers, never its own. A text for several people is made once for
  each language.
- Never compare a text, or look for a word in it. Use a code.
- `install.sh` is one file that has to work by itself, so its texts are in it: run `make text` after a change to
  `[ctl…]`.

A test that looks for what a program says takes the text by its key too, not its words: `T(key)` in C, and `text()` and `pattern()` of
`tests/locale/texts.py` in Python and shell scripts.

`make text-check` finds texts nobody uses, keys that are not here, and texts written in the code. A string that
only looks like one goes into `tests/locale/allowed.txt`, with the reason.

`make PSEUDO=1 BUILD=build/pseudo …` builds with a made-up language, `en-XA`: `[Sígñ íñ~~]`. On a screen in that
language, plain English is a text that is not from here, and a missing `]` is one that does not fit.

## Another language

1. Copy `en.toml` to `de.toml`: the file's name is the language's tag (BCP 47: `de`, `pt-BR`).
2. Put its name and its plural rule in `[language]`: `name = "Deutsch"`, `plural = "one_other"`. A language with
   other rules needs a function in `src/core/text.c` (`text_form_…`, after CLDR), and a line in `tools/text.c` for C# and
   one in `tn_` of `install.sh`.
3. Translate. Leave out what you do not translate yet, and all sections named `log`: people see the English text. Keep
   every placeholder; put them in any order.
4. `make text test text-check`. It is offered to everyone from then on: [docs/languages.md](../docs/languages.md) says where people
   choose it.
