# GMTED2010 ground heights

The server works out how far a radio reaches over real terrain. The heights come from
[GMTED2010](https://www.usgs.gov/centers/eros/science/usgs-eros-archive-digital-elevation-global-multi-resolution-terrain-elevation),
the Global Multi-resolution Terrain Elevation Data 2010 of the U.S. Geological Survey (USGS) and the
National Geospatial-Intelligence Agency, at 30 arc-seconds (DOI
[10.5066/F7J38R2N](https://doi.org/10.5066/F7J38R2N)).

No data is kept here: the packed grid, `terrain.bin`, is too large for this repository. Servers fetch it from the
release `terrain-1`, which holds nothing else ([how](../../docs/install.md#terrain)).
`tools/terrain.py` makes it from three files (format in its docstring and in `src/radio/terrain.h`):

| Source | Statistic | Covers | Bytes | SHA-256 |
|---|---|---|---|---|
| `mn30_grd.zip` | mean | 84 N to 90 S | 277,229,566 | `dfd0d6c6486f4da22109be6107c93a70ef9917a5b6f954cd82d87cf8b920149d` |
| `sd30_grd.zip` | standard deviation | 84 N to 56 S, without Greenland | 126,192,743 | `953b05060a44a35adc2e7834a2498f5c1283b9243cdbbce6aa5b2e8f20375bd4` |
| `mx30_grd.zip` | maximum | 84 N to 56 S, without Greenland | 248,593,143 | `b38b007f8a547433b65f3a525e19d4dc4130ab056a0e97241f6e7dbc2837d533` |

All are ArcGrid files of 27 December 2011, from
`https://edcintl.cr.usgs.gov/downloads/sciweb1/shared/topo/downloads/GMTED/Grid_ZipFiles/`. The script
refuses other files.

| Output | Cell | Bytes | SHA-256 |
|---|---|---|---|
| `--bits 15` | 1.2 km at the equator | 102,249,504 | `c205e2d83e1fa3aa185e7395cbc6052b738fe6f06b60c2d99ac77f5a7c5c18fc` |

The grid lies in the file as tiles of 256 x 256 cells, each with its heights and their maxima together, so
that a server reads from disk only the places where somebody flies.

What is done to the heights:

- A cell's height is the mean plus one standard deviation of the ground in it, at most its highest
  point. The highest point alone would block many radio paths that are open over real terrain.
- A cell overlaps several cells of the source, which count by their areas in it: the mean is the mean
  of their means, the variance is the mean of their variances plus the variance of their means, and the
  highest point is the highest of their maxima.
- USGS made only a mean (and a sample) for Greenland and Antarctica, at 30 arc-seconds only. There the
  deviation within a source cell counts as 0 and its maximum is its mean; the variance between source
  cells remains. Heights in their mountains are lower than the rule gives elsewhere.
- From 26 to 30 S and 63 to 70 W the maximum lies up to a cell too far west, and so below the mean in
  places. There the higher of a source cell's own maximum and its western neighbour's is used. Anywhere,
  a maximum below the mean is raised to the mean.
- Heights are rounded to the nearest step of their block. Steps are 20 m or less, so the error is 10 m
  at most, and 2.4 m on average on land. Three blocks, in the Himalaya and the Karakoram, have more than
  5,110 m of relief and steps of 21 m.
- The sea is 0, and so is ground below it. North of 84 N there is no data and no land: 0.

Heights are metres above mean sea level (EGM96 for most of the source). The highest source cell is
8,747 m: Everest is about 100 m lower in it than the summit.

Licence: public domain. The USGS page for GMTED2010 (first link above) says "Sources/Usage: Public
Domain", and USGS says of its work: "USGS-authored or produced data and information are considered to
be in the U.S. Public Domain" ([Copyrights and
Credits](https://www.usgs.gov/information-policies-and-instructions/copyrights-and-credits)). Credit is
asked for, not required ("we ask that proper credit be given"):

> Credit: U.S. Geological Survey

The report's suggested citation:

> Danielson, J.J., and Gesch, D.B., 2011, Global multi-resolution terrain elevation data 2010
> (GMTED2010): U.S. Geological Survey Open-File Report 2011–1073, 26 p.
> <https://pubs.usgs.gov/of/2011/1073/>

To regenerate: download the three zip files (no need to unpack them), then run

```bash
uv run --with numpy --with rasterio python -I tools/terrain.py \
    --bits 15 mn30_grd.zip sd30_grd.zip mx30_grd.zip terrain.bin
```

It takes about a minute and 2 GB of memory, and compares every packed height with the source's.
`tools/terrain.py --check terrain.bin` reads a packed file back and checks all of it.
For another version of the data, update the hashes in the script, and the versions and hashes here.

To publish: `tools/terrain-pack.sh terrain.bin` packs the file with 15 bits, after checking that it is the one servers
expect, and prints the commands. A published release never changes, because servers know the SHA-256 of its file:
other data, or another format, gets the next number, with `terrain_pin` in `install.sh` and the hashes here and in
`docs/install.md` changed in the same commit.

The unit tests' small grid, `tests/fixtures/radio/terrain-10.bin`, is made from a formula and holds none
of this data (`tools/terrain.py --fixture tests/fixtures/radio`).
