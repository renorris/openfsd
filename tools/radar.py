#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Build one openfsd weather directory from public radar observations."""

import argparse
import calendar
import datetime
import gzip
import io
import json
import math
import os
from pathlib import Path
import re
import tempfile
import time
from urllib.request import urlopen

import numpy as np
from PIL import Image, PngImagePlugin

MRMS = ("https://mrms.ncep.noaa.gov/2D/MergedReflectivityQCComposite/"
        "MRMS_MergedReflectivityQCComposite.latest.grib2.gz")
IRISH = "https://opendata2.met.ie/radar/latest/"
SOURCES = {
    "us": "NOAA/NWS MRMS composite reflectivity, resampled by openfsd",
    "ie": ("Copyright Met Éireann. Source www.met.ie. Creative Commons Attribution 4.0 International "
           "(https://creativecommons.org/licenses/by/4.0/). Met Éireann accepts no liability for missing or incorrect data, outages, "
           "or losses or damage resulting from use. Dublin and Shannon "
           "reflectivity scans combined and resampled by openfsd. https://opendata2.met.ie/radar/")
}
# Five dBZ bands, beginning at 5. Index zero is transparent.
COLORS = ["000000", "04e9e7", "019ff4", "0300f4", "02fd02", "01c501", "008e00",
          "fdf802", "e5bc00", "fd9500", "fd0000", "d40000", "bc0000", "f800fd",
          "9854c6", "fdfdfd"]


def read_limited(stream, limit):
    data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError("radar input exceeds size limit")
    return data


def fetch(url, limit=16 << 20):
    with urlopen(url, timeout=25) as source:
        return read_limited(source, limit)


def grid(lat, lon, radius):
    # The receiver measures longitude at the bottom edge of the picture.
    top = lat + radius / 60
    scale = 60 * math.cos(math.radians(lat - radius / 60))
    left = lon - radius / scale
    if not (-85 <= lat <= 85 and -180 <= left and lon + radius / scale <= 180):
        raise ValueError("map crosses a pole or the date line")
    axis = np.arange(2 * radius) + 0.5
    return top, left, top - axis[:, None] / 60, left + axis[None, :] / scale


def us_scan(blob, lat, lon):
    import eccodes as grib
    with gzip.GzipFile(fileobj=io.BytesIO(blob)) as stream:
        data = read_limited(stream, 32 << 20)
    g = grib.codes_new_from_message(data)
    try:
        def get(name):
            return grib.codes_get(g, name)
        if (get("gridType"), get("scanningMode"), get("Ni"), get("Nj")) != ("regular_ll", 0, 7000, 3500):
            raise ValueError("unexpected MRMS grid")
        stamp = calendar.timegm(tuple(get(k) for k in ("year", "month", "day", "hour", "minute", "second")))
        y = np.rint((get("latitudeOfFirstGridPointInDegrees") - lat) / get("jDirectionIncrementInDegrees"))
        x = np.rint(((lon % 360) - get("longitudeOfFirstGridPointInDegrees")) / get("iDirectionIncrementInDegrees"))
        valid = (y >= 0) & (y < get("Nj")) & (x >= 0) & (x < get("Ni"))
        if not valid.any():
            raise ValueError("map outside MRMS coverage")
        indices = (y * get("Ni") + x)[valid].astype(np.int32)
        image = np.full(valid.shape, -99.0)
        image[valid] = grib.codes_get_double_elements(g, "values", indices.tolist())
        return stamp, image
    finally:
        grib.codes_release(g)


def irish_scan(blob, lat, lon):
    import h5py
    with h5py.File(io.BytesIO(blob), "r") as f:
        scan = f["dataset1"]
        beam = scan["where"].attrs
        what = scan["data1/what"].attrs
        origin = f["where"].attrs
        data = scan["data1/data"]
        if (what["quantity"] != b"DBZH" or beam["elangle"] > 1 or
                data.shape != (360, beam["nbins"]) or not 1 <= beam["nbins"] <= 4096 or
                beam["rscale"] <= 0 or data.dtype != np.uint8):
            raise ValueError("unexpected Irish radar sweep")
        w = scan["what"].attrs
        stamp = datetime.datetime.strptime((w["enddate"] + w["endtime"]).decode(), "%Y%m%d%H%M%S")
        # Great circle distances and initial bearings relative to each radar.
        phi, phi0 = np.radians(lat), math.radians(origin["lat"])
        dl = np.radians(lon - origin["lon"])
        east = np.cos(phi) * np.sin(dl)
        north = np.cos(phi0) * np.sin(phi) - np.sin(phi0) * np.cos(phi) * np.cos(dl)
        dot = np.sin(phi0) * np.sin(phi) + np.cos(phi0) * np.cos(phi) * np.cos(dl)
        distance = 6371000 * np.arctan2(np.hypot(east, north), dot)
        col = np.floor((distance - 1000 * beam["rstart"]) / beam["rscale"]).astype(int)
        angles = scan["how"].attrs["startazA"] % 360
        order = np.argsort(angles)
        az = np.degrees(np.arctan2(east, north)) % 360
        row = order[np.searchsorted(angles[order], az, side="right") - 1]
        valid = (col >= 0) & (col < data.shape[1])
        if not valid.any():
            raise ValueError("map outside Irish radar coverage")
        values = data[()][row, col.clip(0, data.shape[1] - 1)]
        valid &= (values != what["nodata"]) & (values != what["undetect"])
        image = np.where(valid, values * what["gain"] + what["offset"], -99.0)
        return calendar.timegm(stamp.timetuple()), image


def observations(source, lat, lon):
    if source == "us":
        # "latest" can be in the middle of a refresh.
        for attempt in range(2):
            try:
                return us_scan(fetch(MRMS), lat, lon)
            except (EOFError, OSError):
                if attempt:
                    raise
                time.sleep(2)
    index = fetch(IRISH, 2 << 20).decode()
    scans = []
    for site in ("40", "41"):
        files = re.findall(r'href="(T_PAGZ' + site + r'_C_EIDB_[0-9]{14}\.h5)"', index)
        if not files:
            raise ValueError("missing Irish radar feed " + site)
        scans.append(irish_scan(fetch(IRISH + max(files)), lat, lon))
    (a, x), (b, y) = scans
    if abs(a - b) > 600:
        raise ValueError("Irish radar scans more than ten minutes apart")
    return min(a, b), np.maximum(x, y)


def png(dbz, source):
    bands = np.where(np.isfinite(dbz) & (dbz >= 5) & (dbz <= 95), dbz // 5, 0)
    im = Image.fromarray(bands.clip(0, len(COLORS) - 1).astype(np.uint8))
    im.putpalette(bytes.fromhex("".join(COLORS)))
    meta = PngImagePlugin.PngInfo()
    meta.add_itxt("Source", SOURCES[source])
    output = io.BytesIO()
    im.save(output, format="PNG", transparency=0, pnginfo=meta)
    if output.tell() > 512 * 1024:
        raise ValueError("PNG exceeds server limit")
    return output.getvalue()


def replace(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        try:
            tmp.write(data)
            tmp.close()
            os.replace(tmp.name, path)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def publish(directory, facility, top, left, stamp, picture):
    if not -300 <= time.time() - stamp <= 1800:
        raise ValueError("radar observation stale or in the future")
    directory.mkdir(parents=True, exist_ok=True)
    manifest = directory / "weather.json"
    entries = []
    if manifest.exists():
        with manifest.open("rb") as stream:
            entries = json.loads(read_limited(stream, 65536))["facilities"]
    previous = next((f for f in entries if f["id"] == facility), {})
    if previous.get("time", 0) > stamp:
        raise ValueError("newer observation already published")
    entries = [f for f in entries if f["id"] != facility]
    if len(entries) >= 16:
        raise ValueError("weather directory full")
    # Alternate two names. A reader of the previous manifest keeps its image.
    name = facility + "-a.png"
    if previous.get("image") == name:
        name = facility + "-b.png"
    entries.append(dict(id=facility, image=name, top=top, left=left, time=stamp))
    encoded = json.dumps(dict(facilities=entries), allow_nan=False).encode() + b"\n"
    if len(encoded) > 65536:
        raise ValueError("weather manifest too large")
    replace(directory / name, picture)
    replace(manifest, encoded)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--source", choices=SOURCES, default="us")
    parser.add_argument("--facility", default="ZLA")
    parser.add_argument("--center", nargs=2, type=float, default=(32.7336, -117.1897), metavar=("LAT", "LON"))
    parser.add_argument("--radius", type=int, default=150, help="half-width in nautical miles (1-300)")
    args = parser.parse_args()
    if not re.fullmatch("[A-Z0-9]{2,32}", args.facility) or not 1 <= args.radius <= 300:
        parser.error("expected a facility ID and radius 1-300")
    top, left, lat, lon = grid(*args.center, args.radius)
    stamp, dbz = observations(args.source, lat, lon)
    publish(args.directory, args.facility, top, left, stamp, png(dbz, args.source))
    print(args.facility, stamp, SOURCES[args.source])


if __name__ == "__main__":
    main()
