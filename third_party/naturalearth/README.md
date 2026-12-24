# Natural Earth coastlines and borders

The GUI client's map draws coastlines and land borders from
[Natural Earth](https://www.naturalearthdata.com/), version 5.1.2 (tag `v5.1.2`, commit
`f1890d9f152c896d250a77557a5751a93d494776` of <https://github.com/nvkelso/natural-earth-vector>).

Kept:

| File here | Source |
|---|---|
| `geo.bin` | the six shapefiles below, packed by `tools/naturalearth.py` (format in its docstring) |

| Level | Coastline | Land borders |
|---|---|---|
| 0, 1:110m (whole earth) | `110m_physical/ne_110m_coastline.shp` | `110m_cultural/ne_110m_admin_0_boundary_lines_land.shp` |
| 1, 1:50m (a continent) | `50m_physical/ne_50m_coastline.shp` | `50m_cultural/ne_50m_admin_0_boundary_lines_land.shp` |
| 2, 1:10m (a region) | `10m_physical/ne_10m_coastline.shp` | `10m_cultural/ne_10m_admin_0_boundary_lines_land.shp` |

- SHA-256 of `geo.bin`: `d375c9ae198057a99c5f6732ecb633f73f320272c4298bb66d18010f9ff0166f`
- The SHA-256 of each shapefile is in `tools/naturalearth.py`, which refuses other files.

Points are rounded to 1e-5 degree (about a metre). Segments longer than 0.25 degree are split
along the straight line in latitude and longitude, so the client's chords follow long borders on
the globe. Nothing else is changed.

Licence: public domain. Natural Earth's terms: "All versions of Natural Earth raster + vector map
data found on this website are in the public domain." No attribution is required. The client's
documentation credits it anyway (`docs/client.md`).

Only the GUI client (`make client`; `docs/client.md`) uses it. The build compiles `geo.bin` into
the client with `tools/embed.c`, and `src/gui/geo.c` reads it.

Natural Earth draws borders as the de facto line of control, which some countries dispute.

To regenerate or upgrade: download the six `.shp` files at the tag into a directory, e.g.
`https://raw.githubusercontent.com/nvkelso/natural-earth-vector/v5.1.2/10m_physical/ne_10m_coastline.shp`,
then run `python3 tools/naturalearth.py DIR third_party/naturalearth/geo.bin`. For a new version,
update the hashes in the script and the version, commit and hash here.
