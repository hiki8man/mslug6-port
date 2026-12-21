"""Run the public diagnostics commands on small synthetic traces."""

from pathlib import Path
import subprocess
import sys
import tempfile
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

if __name__ == "__main__":
    unittest.main()
