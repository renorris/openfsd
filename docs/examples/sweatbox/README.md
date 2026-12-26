# Dublin for the sweatbox

The files of [the sweatbox manual](../../sweatbox-manual.md):

| File | What it is | Licence |
|---|---|---|
| [EIDW.airport.json](EIDW.airport.json) | Dublin Airport: runways, taxiways, hold lines, stands and pavement | **GNU General Public License**: [COPYING](COPYING) |
| [EIDW.scenario.json](EIDW.scenario.json) | eight aircraft for a first lesson | MIT, as the rest of openfsd ([LICENSE](../../../LICENSE)) |

They are for training on a simulated network, not for real aviation.

## Where the airport comes from

`EIDW.airport.json` is made from X-Plane 12's airport data, from the entry EIDW of the file `apt.dat` of its Global Airports. The
data names as its authors Cormac Shaw, Matthias Gerstberger, ronb62 and sstoeckle, of the
[X-Plane Scenery Gateway](https://gateway.x-plane.com/). Its
operator, Laminar Research, says there:
["Airport data on the Gateway is licensed under the GNU GPL"](https://gateway.x-plane.com/api). It names no version of the
licence, and then anyone may choose one: [COPYING](COPYING) is version 2.

openfsd changed it on 26 December 2026: it was converted into
[openfsd's airport format](../../sweatbox-files.md#airports-from-x-planes-data). Taxiways that have no name in the data got one
(`LINK1`, `EXIT1` and so on), names of stands were made short, and what the sweatbox does not use was left out.
To make it again, choose **File > From X-Plane's data** in the tab Airport, or type
`openfsd-client --sweatbox-cli airport EIDW --aptdat apt.dat -o EIDW.airport.json`.

The licence is about this one file. It is not a part of the programs of openfsd, which do not contain or need it. If you pass it on, changed
or not, pass it on under the same licence, with this notice.
