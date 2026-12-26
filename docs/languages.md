# Languages

Every user can choose the language of openfsd. The server then writes to them in it, and so do the website, the openfsd
client and the adapters.

**English is the only language there is so far.** A choice is shown only where there are at least two. To add a language,
translate one file: see [`locale/README.md`](https://github.com/renorris/openfsd/blob/main/locale/README.md).

## Where you choose

| Where | How | What it is for |
|---|---|---|
| Website | The menu at the top of every page, or **Language** on your account page | This website. When you are signed in, also what the server sends you |
| openfsd client | **Language**, in the bar on the left | The client, the adapters it starts, and what servers send to them |
| `openfsdctl` | **Language** on the first screen | `openfsdctl` for everyone who uses it on that computer |

You need to choose only once, on the website: a client left on *Automatic* uses the language of your account.

## Which language you get

If you chose more than one, the one nearest to you counts. The first of these that openfsd has:

| | Website | Client, adapters, and what the server sends them | `openfsdctl` |
|---|---|---|---|
| 1 | the one of your account, when you are signed in | the one you chose in the client | `OPENFSDCTL_LANG` |
| 2 | the one you chose in this browser | the one of your account | the one you chose in `openfsdctl` |
| 3 | the languages your browser asks for | the one of your computer | the one of your terminal: `LC_ALL`, `LC_MESSAGES` or `LANG` |
| 4 | English | English | English |

- A change takes effect at once, also for people who are online. Two things take longer: a window that is already open
  in another program changes when you open it again, and in a network of several servers, a change on the website reaches a
  session on another edge server the next time that session logs in.
- A region is not needed: `de-AT` gets `de`, and `pt` gets `pt-BR`.
- The `openfsd` program's own commands (`openfsd backup`, `openfsd cluster`…) use the language of the terminal.

## What stays in English

- **Log lines**, so that people can search for them and help each other.
- **What programs read:** the [HTTP API](api/openapi.yaml)'s errors, `/readyz`, metrics, status files.
- **What is typed:** commands, options, settings, the [sweatbox](sweatbox-commands.md)'s commands.
- **What other people wrote:** messages, names, flight plans, the server's welcome text, scenarios.
- **Clients over [plaintext FSD](v2-server.md#plaintext-fsd-officially-unsupported)** (officially unsupported): they get
  all of the server's messages in English.

## For developers

- The website and the API keep the choice in the account ([storage](storage.md#languages)):
  `GET` and `PUT /api/v1/account/language`.
- A v2 client says which language its user reads, and learns that of the account, with the message
  [`LANGUAGE`](protocol-v2.md#language).
- An adapter gets the user's choice as `--language TAG` ([launch contract](adapters.md#the-launch-contract)) and gives it
  to the [adapter library](adapters.md#the-language).
