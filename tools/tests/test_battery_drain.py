# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from battery_drain import Sample, runs, samples, summarize

HEADER = "utc,mv,percent,usb,boot"


class TestBatteryDrain(unittest.TestCase):
    def test_serial_transcript(self):
        rows = list(
            samples(["battery log", HEADER, "60,4100,93,0,1\r\n", "pebble> ", "status"])
        )
        self.assertEqual(rows, [Sample(60, 4100, 93, 0, 1)])

    def test_reject_corruption(self):
        for lines in [
            ["battery status"],
            [HEADER, "60,4100,93,0"],
            [HEADER, "60,4100,101,0,0"],
            [HEADER, "60,4100,93,2,0"],
            [HEADER, HEADER],
        ]:
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                list(samples(lines))

    def test_no_interpolation_across_usb_reboots_gaps_or_clock_changes(self):
        records = [
            Sample(60, 4000, 80, 0, 0),
            Sample(120, 4000, 80, 1, 0),
            Sample(180, 4000, 80, 0, 0),
            Sample(240, 4000, 80, 0, 1),
            Sample(360, 4000, 80, 0, 0),
            Sample(2000, 4000, 80, 0, 0),
            Sample(30, 4000, 80, 0, 0),
            Sample(30, 4000, 80, 0, 0),
        ]
        self.assertEqual(
            [[r.utc for r in run] for run in runs(records)],
            [[60], [180], [240, 360], [2000], [30], [30]],
        )
        self.assertEqual(list(runs([records[1]])), [])

    def test_rate_uses_elapsed_time(self):
        records = [Sample(i * 120, 4100, 100 - i // 4, 0, 0) for i in range(31)]
        self.assertEqual(summarize(records)["points_per_hour"], 7.0)
        self.assertIsNone(summarize(records[:10])["points_per_hour"])
        self.assertIsNone(summarize(records[:1])["points_per_hour"])
        for end in (99, 100):
            records[-1] = records[-1]._replace(percent=end)
            self.assertIsNone(summarize(records)["points_per_hour"])
