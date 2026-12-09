"""CLI fixtures for persisted evidence and analysis results."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "pie_analyze.py"


class AnalyzerTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.frames = self.root / "frames.jsonl"
        self.rows = []
        for index, error in enumerate((0, 5, 3, 0, 0)):
            client = {
                "identity": {"target_id": "client", "local_role": 2},
                "world_time": 1 + index * .125,
                "phase": "idle" if index == 0 else "active",
                "probe": {"healthy": True, "vertical": error},
                "rig": [{"name": "bone_a", "position": [3, 4, 528 + error]},
                        {"name": "bone_b", "position": {"x": 0, "y": 0, "z": 528}}],
            }
            server = dict(client, identity={"target_id": "server", "local_role": 3},
                          probe={"healthy": False, "vertical": 500})
            self.rows.append({"kind": "frame", "sequence": index + 2, "session_id": "session",
                              "engine_frame": str(20 + index), "endpoints": [client, server],
                              "owned_key_states": {"W": True}})
        self.jsonl(self.frames, self.rows)

    @staticmethod
    def jsonl(path, rows):
        path.write_text("".join(json.dumps(row, ensure_ascii=False) + "\n" for row in rows), encoding="utf-8")

    def command(self, *args, code=0):
        run = subprocess.run([sys.executable, "-B", str(SCRIPT), *map(str, args)],
                             capture_output=True, text=True, encoding="utf-8", timeout=10)
        self.assertEqual(run.returncode, code, run.stdout + run.stderr)
        return run

    def test_audit_replays_post_sample_receipts_and_preserves_missing_disk_receipts(self):
        terminal = {"session_id": "session", "status": "complete", "writer_dropped_records": 1,
                    "writer_error": "", "writer_finished": False}
        events = [{"kind": "input", "key": "W", "event": 0, "sequence": 1},
                  {"kind": "input", "key": "W", "event": 1, "sequence": 7, "dispatch_phase": "cleanup"},
                  {"kind": "boundary", "event": "provider_binding_unhealthy", "sequence": 8},
                  {"kind": "size_limit_marker", "sequence": 9},
                  {"kind": "lifecycle", "sequence": 10, **terminal}]
        self.jsonl(self.root / "events.jsonl", events)
        (self.root / "summary.json").write_text(json.dumps(terminal), encoding="utf-8")
        managed = self.root / "managed_test.jsonl"
        self.jsonl(managed, [
            {"action": "poll_session", "result": {**terminal, "ring_gap": True, "records": self.rows}},
            {"action": "poll_session", "result": {**terminal, "ring_gap": False, "writer_finished": True,
                                                 "records": [self.rows[-1], *events[1:]]}},
            {"action": "close_session", "result": {"session_id": "session", "closed": True}},
        ])
        before = (self.frames.read_bytes(), managed.read_bytes())
        disk, client = json.loads(self.command("audit", self.root, managed).stdout)
        self.assertEqual(disk["last_sample_owned_keys"], {"W": True})
        self.assertEqual(disk["post_cleanup_owned_keys"], [])
        self.assertEqual(disk["max_frame_bytes"], max(map(len, before[0].splitlines())))
        self.assertIsNone(disk["closed"])
        self.assertIsNone(disk["ring_gap"])
        self.assertFalse(disk["writer_finished"])
        self.assertTrue(client["writer_finished"])
        self.assertTrue(client["closed"])
        self.assertTrue(client["ring_gap"])
        self.assertEqual(client["post_cleanup_owned_keys"], [])
        self.assertEqual(client["size_limit_marker"], 1)
        self.assertEqual(client["provider_stale_boundary_events"], 1)
        self.assertEqual(client["writer_dropped_records"], 1)
        self.assertEqual((self.frames.read_bytes(), managed.read_bytes()), before)
        self.assertIn("| session_id |", self.command("audit", managed, "--markdown").stdout)

    def test_audit_does_not_guess_cleanup_after_missing_tail(self):
        managed = self.root / "managed_gap.jsonl"
        self.jsonl(managed, [{"action": "poll_session", "result": {
            "status": "failed", "writer_finished": True, "latest_sequence": 99,
            "ring_gap": True, "records": self.rows}}])
        report, = json.loads(self.command("audit", managed).stdout)
        self.assertIsNone(report["post_cleanup_owned_keys"])
        self.assertEqual(report["last_sample_owned_keys"], {"W": True})

    def test_metric_filters_3d_axis_and_signed_plane(self):
        a, b = "rig.bone_a.position", "rig.1.position"
        report = json.loads(self.command("metric", self.frames, "bone-to-bone", "--a", a, "--b", b,
                                         "--role", "AutonomousProxy", "--where", 'phase==active').stdout)
        self.assertEqual((report["count"], report["min"], report["peak_frame"]["engine_frame"]), (4, 5, "21"))
        self.assertAlmostEqual(report["max"], 50 ** .5)
        self.assertTrue(5 < report["mean"] < report["max"])
        plane = json.loads(self.command("metric", self.frames, "bone-to-plane", "--a", a,
                                        "--plane=-z=528", "--target-id", "server").stdout)
        self.assertEqual((plane["min"], plane["max"]), (-5, 0))
        axis = json.loads(self.command("metric", self.frames, "bone-to-bone", "--a", a, "--b", b,
                                       "--axis", "y", "--endpoint-index", "0").stdout)
        self.assertEqual(axis["mean"], 4)

    def test_assert_spec_and_failed_exit_receipt(self):
        spec = self.root / "spec.json"
        spec.write_text(json.dumps({
            "select": {"target_id": "client", "where": ["frame.sequence>=2"]},
            "checks": [{"path": "probe.healthy", "op": "equals", "value": True},
                       {"path": "probe.vertical", "op": "range", "min": 0, "max": 5},
                       {"path": "probe.vertical", "op": "abs_delta_lt", "limit": 6}],
        }), encoding="utf-8")
        report = json.loads(self.command("assert", self.frames, "--spec", spec).stdout)
        self.assertTrue(report["passed"])
        self.assertEqual([row["count_bad"] for row in report["checks"]], [0, 0, 0])
        fail = json.loads(self.command("assert", self.frames, "--target-id", "server",
                                       "--path", "probe.healthy", "--equals", "true", code=1).stdout)
        self.assertFalse(fail["passed"])
        self.assertEqual(fail["checks"][0]["count_bad"], 5)
        self.assertEqual(fail["checks"][0]["first_fail"]["engine_frame"], "20")
        self.command("assert", self.frames, "--path", "probe.healthy", "--equals", "true",
                     "--target-id", "absent", code=1)

    def test_window_recovery_and_csv_does_not_overwrite(self):
        output = self.root / "window.csv"
        args = ("window", self.frames, "--on-change", "phase", "--from", "idle", "--to", "active",
                "--before", 1, "--after", 3, "--value-path", "probe.vertical", "--target", 0,
                "--threshold", 1, "--csv", output)
        report = json.loads(self.command(*args).stdout)
        event, = report["windows"]
        self.assertEqual((event["peak_abs_error"], event["over_threshold_frames"],
                          event["recovery_game_seconds"]), (5, 2, .25))
        with output.open(newline="", encoding="utf-8") as stream:
            self.assertEqual([int(row["offset"]) for row in csv.DictReader(stream)], [-1, 0, 1, 2, 3])
        self.command(*args, code=2)


if __name__ == "__main__":
    unittest.main()
