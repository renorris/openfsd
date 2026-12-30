# X-Plane's airports

With them, instructors can open every airport of the world in the sweatbox, the training simulator of a server. The data is
the file `apt.dat` of the Global Airports of the flight simulator [X-Plane 12](https://www.x-plane.com/): about 39,000
airports, made by Laminar Research and by the volunteers of the X-Plane Scenery Gateway. Where the author of
an airport is known, its row `1302 gw_credits` has the name.

openfsd does not belong to Laminar Research, and Laminar Research does not support it. X-Plane's name is here only to
say where the data comes from.

No data is kept here, only its licence: [`COPYING`](COPYING), word for word as it lies beside the data. It is built into the
server, which shows it to an administrator before anything is downloaded. Servers fetch the data from the release
`airports-1`, which holds nothing else ([how](../../docs/operations.md#airports-for-the-sweatbox)).

| Release | Data | Date | Airports | `apt.dat` | Pack |
|---|---|---|---|---|---|
| `airports-1` | Global Airports of X-Plane 12.4.4-r2 | 2026-09-02 | 38,886 | 383,351,297 bytes, SHA-256 `337288aeed050a2513ae60ae9db71a8bbb60c8b6ab1da43f0ffde4d284c9b74e` | 101,673,457 bytes, SHA-256 `be4ccd8099e6b6337bae658ee71202d4eea9cf5c92618051420c07efb48024d0` |

## Licence

The GNU General Public License, version 2. The README beside the data says:

> The airport scenery packs in this package (and all airport scenery packs uploaded to the X-Plane Scenery Gateway) are
> licensed under the terms of the GPL 2.0 - see the associated COPYING file for the full licensing terms.

It holds for the data, not for openfsd, which stays under its own licence: the data is a file that the server reads. Who
passes the data on has to keep to the GPL. Two do:

- The release: the pack holds every row of the `apt.dat` as it was, with the authors' names, and the licence's text. So it is
  also the complete source, and `tools/airports.py --unpack` writes the identical `apt.dat` out of it.
- A server, when it sends an airport to an instructor. That is why an administrator accepts the licence before the
  download. The licence is on every server's website, at `/licences/gpl-2.0.txt`.

openfsd takes the data neither from the servers of X-Plane's installer nor from the Scenery Gateway.

## A new version of the data

```bash
python3 -I tools/airports.py --pack "$apt_dat" "$copying" airports-2.bin \
    --title "Global Airports of X-Plane 12.5.0" --date 2027-03-01
python3 -I tools/airports.py --check airports-2.bin "$apt_dat"
```

It takes a minute. The format is in the docstring of `tools/airports.py` and in `src/sweatbox/aptpack.h`.

To publish: put the new file first in `PINS` of `src/app/airports.c`, change `AIRPORTS_MB` in `install.sh` and the table above in
the same commit, and leave the older ones in `PINS`: servers use the one they have until the new one is there. Then
`tools/airports-pack.sh airports-2.bin` puts the release's files together, after checking that it is the pack that servers
expect, and prints the commands. A published release never changes, because servers know the SHA-256 of its file.
