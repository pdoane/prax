#!/usr/bin/env python3
"""Tests how compare/speed.py prints the rows of Prax beside other engines'.

Usage: python3 -m compare.test_speed
"""

import io
import unittest
from contextlib import redirect_stdout

from compare import speed
from tools.bench import perf


def counts(instructions, cycles=None):
    return {"instructions": instructions, "cycles": cycles or instructions / 4, "performanceInstructions": instructions,
            "performanceCycles": 0, "energy": 0, "time": 1.0}


def results(rows, engine="prax"):
    return {"meta": {"commit": "0" * 40, "dirty": False, "date": "2026-01-01T00:00:00", "workload": "w"},
            "engines": {engine: rows}}


class SpeedTest(unittest.TestCase):
    def test_another_engines_measures_are_named_by_it(self):
        row = {"name": "tree cold", "time": 1, "boxes": 4, "counts": {"time": counts(30)}}
        run = results([dict(row, shape={"laidOut": 4, "reused": 0, "measured": 0})])
        run["engines"]["yoga"] = [dict(row, counts={"time": counts(60)}, shape={"laidOut": 4})]
        self.assertEqual(set(perf.measures(run)), {"tree cold", "tree cold (yoga)"})
        output = io.StringIO()
        with redirect_stdout(output):
            speed.print_engines(run)
        self.assertRegex(output.getvalue(), r"tree cold\s+prax\s+30\s+8\s+1ms\s+4/0/0\n\s+yoga\s+60\s+15\s+2\.00\s+1ms\s+4/-/-")

    def test_rows_of_bytes_show_their_throughput_and_screens_their_agreement(self):
        row = {"name": "flood", "bytes": 1 << 20, "time": 10, "counts": {"time": dict(counts(100), time=10)}}
        run = results([row])
        run["engines"]["libvterm"] = [dict(row, time=100, counts={"time": dict(counts(700), time=100)}, rows=40,
                                           sameRows=38)]
        output = io.StringIO()
        with redirect_stdout(output):
            speed.print_engines(run)
        self.assertRegex(output.getvalue(), r"flood\s+prax\s+100\s+25\s+10ms\s+100\n\s+libvterm\s+700\s+175\s+7\.00\s+100ms\s+10\s+38/40")
        self.assertNotIn("work", output.getvalue())


    def test_engines_compare_on_the_measure_chosen(self):
        row = {"name": "parse", "time": 1, "counts": {"time": counts(100, cycles=50)}}
        run = results([row])
        run["engines"]["other"] = [dict(row, counts={"time": counts(300, cycles=50)})]
        for measure, multiple in (("cycles", "1.00"), ("instructions", "3.00")):
            output = io.StringIO()
            with redirect_stdout(output):
                speed.print_engines(run, measure)
            self.assertRegex(output.getvalue(), r"\n\s+other\s+300\s+50\s+%s\s" % multiple.replace(".", "\\."))
            self.assertIn("x: the engine's %s" % measure, output.getvalue())

    def test_engines_on_devices_compare_on_time_and_rasterized_rows_count_their_images(self):
        row = {"name": "scene", "time": 4, "rasterized": 0, "counts": {"time": dict(counts(400), time=4.0)}}
        run = results([row])
        run["engines"]["walked"] = [dict(row, rasterized=3, counts={"time": dict(counts(800), time=2.0)})]
        run["engines"]["gpu"] = [dict(row, counts={"time": dict(counts(40), time=1.0, gpu=0.5)})]
        output = io.StringIO()
        with redirect_stdout(output):
            speed.print_engines(run)
        self.assertRegex(output.getvalue(), r"\n\s+walked\s+800\s+200\s+2\.00\s+2ms\s+3\n")
        self.assertRegex(output.getvalue(), r"\n\s+gpu\s+40\s+10\s+0\.25t\s+1ms")
        self.assertIn("raster:", output.getvalue())


if __name__ == "__main__":
    unittest.main()
