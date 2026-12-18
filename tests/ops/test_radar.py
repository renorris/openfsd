# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Offline checks for tools/radar.py."""

import gzip
import io
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

import h5py
import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import radar


class RadarTest(unittest.TestCase):
    def test_center(self):
        top, left, lat, lon = radar.grid(32.7336, -117.1897, 150)
        self.assertAlmostEqual(lat.mean(), 32.7336)
        self.assertAlmostEqual(lon.mean(), -117.1897)
        self.assertAlmostEqual(top - lat.mean(), 2.5)
        self.assertAlmostEqual((lon.mean() - left) * np.cos(np.radians(top - 5)), 2.5)
        with self.assertRaises(ValueError):
            radar.grid(50, 179, 300)

    def test_palette(self):
        data = np.array([[-99, 0, 5, 20, 50, 75, 9999]], dtype=float)
        with Image.open(io.BytesIO(radar.png(data, "ie"))) as im:
            self.assertEqual(im.size, (7, 1))
            self.assertIn("Met Éireann", im.info["Source"])
            self.assertEqual(im.info["transparency"], 0)
            self.assertEqual(np.asarray(im).tolist(), [[0, 0, 1, 4, 10, 15, 0]])

    def test_north_south_and_no_data(self):
        blob = io.BytesIO()
        with h5py.File(blob, "w") as f:
            f.create_group("where").attrs.update(lat=53.0, lon=-6.0)
            f.create_group("dataset1/where").attrs.update(elangle=0.5, nbins=2, rscale=1000, rstart=0)
            f.create_group("dataset1/how").attrs["startazA"] = np.arange(360)
            f.create_group("dataset1/what").attrs.update(enddate=np.bytes_("20261201"), endtime=np.bytes_("000000"))
            f.create_group("dataset1/data1/what").attrs.update(
                quantity=np.bytes_("DBZH"), gain=0.5, offset=-32.0, nodata=255, undetect=0)
            values = np.zeros((360, 2), dtype=np.uint8)
            values[0] = [120, 255]
            values[180] = [100, 0]
            f.create_dataset("dataset1/data1/data", data=values)
        y = np.array([[53.013], [53.003], [52.997], [52.987], [52.9]])
        stamp, x = radar.irish_scan(blob.getvalue(), y, np.array([[-6.0]]))
        self.assertEqual(stamp, 1796083200)
        self.assertEqual(x[:, 0].tolist(), [-99, 28, 18, -99, -99])

    def test_composite(self):
        index = b'href="T_PAGZ40_C_EIDB_20261201000000.h5" href="T_PAGZ41_C_EIDB_20261201000000.h5"'
        x = np.array([[20, 30]])
        with patch("radar.fetch", return_value=index), patch("radar.irish_scan") as scan:
            scan.side_effect = [(900, x), (950, x[:, ::-1])]
            stamp, out = radar.observations("ie", None, None)
            self.assertEqual(stamp, 900)
            self.assertEqual(out.tolist(), [[30, 30]])
            scan.side_effect = [(900, x), (1600, x)]
            with self.assertRaises(ValueError):
                radar.observations("ie", None, None)

    def test_mrms(self):
        import eccodes
        fields = dict(gridType="regular_ll", scanningMode=0, Ni=7000, Nj=3500,
                      year=2026, month=12, day=1, hour=0, minute=0, second=0,
                      latitudeOfFirstGridPointInDegrees=54.995, longitudeOfFirstGridPointInDegrees=230.005,
                      iDirectionIncrementInDegrees=0.01, jDirectionIncrementInDegrees=0.01)
        with patch.object(eccodes, "codes_new_from_message", return_value=1), \
                patch.object(eccodes, "codes_get", side_effect=lambda g, k: fields[k]), \
                patch.object(eccodes, "codes_get_double_elements", return_value=[5, 45]) as sample, \
                patch.object(eccodes, "codes_release"):
            stamp, x = radar.us_scan(gzip.compress(b"grid"), np.array([[54.985]]),
                                     np.array([[-130.01, -129.995, -129.985]]))
            sample.assert_called_once_with(1, "values", [7000, 7001])
            self.assertEqual(x.tolist(), [[-99, 5, 45]])
            self.assertEqual(stamp, 1796083200)

    def test_directory(self):
        now = int(time.time())
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for facility in ("ZLA", "EISN", "ZLA"):
                radar.publish(root, facility, 40, -120, now, b"picture")
            manifest = root / "weather.json"
            before = manifest.read_bytes()
            entries = json.loads(before)["facilities"]
            self.assertEqual([f["id"] for f in entries], ["EISN", "ZLA"])
            self.assertEqual(entries[1]["image"], "ZLA-b.png")
            for stamp in (now - 1850, now + 350, now - 1):
                with self.assertRaises(ValueError):
                    radar.publish(root, "ZLA", 40, -120, stamp, b"older")
            self.assertEqual(manifest.read_bytes(), before)
            self.assertEqual((root / entries[1]["image"]).read_bytes(), b"picture")


if __name__ == "__main__":
    unittest.main()
