"""Run the public diagnostics commands on small synthetic traces."""

import csv
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest


TOOLS = Path(__file__).resolve().parents[1]
TRACE = "frame,cycles,pc,cpu,irq,ram,vram,aram,arm,pvr,draws,ta,samples,pcm\n"
COVERAGE = "# aw-coverage-v1 demo 0x8C010000 0x100 0x1122334455667788\n"


def row(n, cpu="00ab", ram="22", samples="10", pcm="fe"):
    return f"{n},{n * 100},8c010000,{cpu},4,{ram},3a,4b,5c,6d,1,77,{samples},{pcm}\n"


class Diagnostics(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.a = self.root / "a.log"
        self.b = self.root / "b.log"
        self.out = self.root / "candidates.toml"
        self.report = self.root / "events.csv"

    def command(self, script, *args, status=0):
        result = subprocess.run(
            [sys.executable, "-B", TOOLS / script, *args],
            cwd=self.root, capture_output=True, text=True,
        )
        message = result.stdout + result.stderr
        self.assertEqual(result.returncode, status, message)
        self.assertNotIn("Traceback", message)
        return message

    def compare(self, a, b, *args, status=0):
        self.a.write_text(a)
        self.b.write_text(b)
        return self.command("compare_frames.py", self.a, self.b, *args, status=status)

    def test_first_divergence_and_numeric_formats(self):
        a = TRACE + row(3) + row(4) + row(5)
        b = TRACE + row(3, cpu="AB") + row(4, ram="2a", samples="17") + row(5, pcm="bb")
        message = self.compare(a, b, status=1)
        self.assertIn("First divergence at frame 4", message)
        self.assertIn("ram: 0x22 vs 0x2a", message)
        self.assertIn("samples: 10 vs 17", message)
        self.assertNotIn("pcm:", message)
        self.assertIn("Matched 3 frames", self.compare(a, b, "--columns", "cpu,pc"))

    def test_inclusive_range_with_different_start_and_end_frames(self):
        a = TRACE + row(2) + row(3) + row(4) + row(5)
        b = TRACE + row(3, ram="ff") + row(4, cpu="cd")
        args = "--from-frame", "3", "--to-frame", "4", "--columns", "cpu"
        self.assertIn("frame 4", self.compare(a, b, *args, status=1))
        self.assertIn("Matched 1 frames", self.compare(a, b, "--from-frame", "3",
                      "--to-frame", "3", "--columns", "cpu"))

    def test_frame_gaps_empty_traces_and_misalignment_are_errors(self):
        valid = TRACE + row(3) + row(4)
        for a, b in [
            ("", ""), (TRACE, TRACE), (valid, TRACE + row(4)), (TRACE + row(3), valid),
            (valid, TRACE + row(3) + row(3)), (valid, TRACE + row(3) + row(2)),
            (TRACE + row(3) + row(5), TRACE + row(3) + row(5)),
        ]:
            with self.subTest(a=a, b=b):
                self.compare(a, b, "--columns", "cpu", status=2)
        for args in [("--to-frame", "5"), ("--from-frame", "5"), ("--from-frame", "2"),
                     ("--from-frame", "4", "--to-frame", "3"), ("--columns", "bogus")]:
            with self.subTest(args=args):
                self.compare(valid, valid, *args, status=2)

    def test_selected_columns_still_validate_all_fields(self):
        valid = TRACE + row(1)
        for bad in [TRACE + row(1, ram="0x1"), TRACE + row(1, samples="ff"),
                    TRACE + row(1, pcm=""), TRACE + "1,2\n", valid.replace("irq", "cpu")]:
            with self.subTest(bad=bad):
                self.compare(valid, bad, "--columns", "cpu", status=2)

    def merge(self, *paths, status=0):
        return self.command("merge_coverage.py", *paths, "--out", self.out,
                            "--report", self.report, status=status)

    def test_restarts_and_runs_merge_ranges_and_keep_earliest_frames(self):
        self.a.write_text(COVERAGE + """block 0x8c010000 0x8c010008 12
block 0x8c010004 0x8c01000c 10
seed 0x8c01000a 0x8c010002 12
""" + COVERAGE + """interp 0x8c010008 0x8c010010 5
seed 0x8c01000a 0x8c010002 7
""")
        self.b.write_text(COVERAGE.lower() + """block 0x8c010000 0x8c010008 4
interp 0x8c010010 0x8c010014 8
interp 0x8c010020 0x8c010024 9
seed 0x8c01000a 0x8c010004 3
seed 0x8c010000 0x8c010002 6
""")
        message = self.merge(self.a, self.b)
        table = {r[0]: r[1:] for r in map(str.split, message.splitlines())}
        self.assertEqual(table["block"], ["2", "4", "1", "6"])
        self.assertEqual(table["interp"], ["3", "5", "2", "8"])
        self.assertEqual(table["union"], ["-", "-", "2", "12"])
        text = self.out.read_text()
        self.assertEqual(tomllib.loads(text)["functions"]["extra"], [0x8C010000, 0x8C01000A])
        self.assertIn("0x8C01000A,  # first frame 3", text)
        with self.report.open(newline="") as stream:
            records = list(csv.DictReader(stream))
        self.assertEqual(len(records), 8)
        self.assertEqual(records[0]["first_frame"], "4")
        self.assertIn({"kind": "seed", "address": "0x8C01000A", "end_or_from": "0x8C010002",
                       "first_frame": "7"}, records)
        self.merge(self.b, self.a)
        self.assertEqual(self.out.read_text(), text)

    def test_no_other_transfer_is_a_seed(self):
        kinds = "call jump return rte exception missing resume".split()
        self.a.write_text(COVERAGE + "".join(f"{k} 0x8c010004 0x8c010000 8\n" for k in kinds))
        self.merge(self.a)
        self.assertEqual(tomllib.loads(self.out.read_text())["functions"]["extra"], [])
        self.assertEqual(len(self.report.read_text().splitlines()), 1 + len(kinds))

    def test_mismatched_files_or_restart_headers_never_replace_output(self):
        event = "block 0x8c010000 0x8c010004 0\n"
        self.a.write_text(COVERAGE + event)
        self.out.write_text("unchanged")
        for before, after in [("demo", "other"), ("8C01", "8C02"), ("0x100", "0x200"),
                              ("7788", "7799")]:
            with self.subTest(before=before):
                wrong = COVERAGE.replace(before, after)
                self.b.write_text(wrong + event)
                self.merge(self.a, self.b, status=2)
                self.b.write_text(COVERAGE + event + wrong + event)
                self.merge(self.b, status=2)
                self.assertEqual(self.out.read_text(), "unchanged")
                self.assertFalse(self.report.exists())

    def test_malformed_coverage_and_overlapping_output_paths(self):
        for bad in ["", COVERAGE, "call 0x20 0x40 3\n", COVERAGE + "bad 0x2 0x4 0\n",
                    COVERAGE + "block 0x3 0x6 0\n", COVERAGE + "interp 0x4 0x2 1\n",
                    COVERAGE + "seed 0x0 0x0 0\n", COVERAGE + "seed 0x8c010001 0x0 0\n",
                    COVERAGE + "jump 0x8c010000 20 2\n", COVERAGE + "jump 0x20 0x4 -1\n"]:
            with self.subTest(bad=bad):
                self.a.write_text(bad)
                self.merge(self.a, status=2)
        good = COVERAGE + "jump 0x20 0x4 4\n"
        self.a.write_text(good)
        self.command("merge_coverage.py", self.a, "--out", self.a, status=2)
        self.assertEqual(self.a.read_text(), good)


if __name__ == "__main__":
    unittest.main()
