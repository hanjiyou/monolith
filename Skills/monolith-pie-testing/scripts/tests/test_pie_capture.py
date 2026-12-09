"""Mock Monolith HTTP, Client selection and screenshot verification offline."""
import ast
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import struct
import sys
import tempfile
import threading
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from pie_capture import CAPABILITY, MARKER, capture, png_hash
from pie_client import Client


def png(width, height):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress((b"\x00" * (width * 3 + 1)) * height)) + chunk(b"IEND", b""))


class CaptureTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.project = self.root / "Fixture.uproject"
        self.client_target = {"target_id": "client", "process_id": 456, "world_path": "/Game/Client.World",
                              "controller_path": "/Game/Client.World:Level.PC",
                              "pawn_path": "/Game/Client.World:Level.Pawn", "net_mode": 3, "local_role": 2,
                              "locally_controlled": True, "local_input_eligible": True,
                              "client_capture_viewport_matches": True}
        self.authority = dict(self.client_target, target_id="authority", local_role=3, net_mode=2)
        self.targets = [self.authority, self.client_target]
        self.original = {"pitch": 8.5, "yaw": -110, "roll": 2}
        self.operations = []
        self.failure = None
        self.invalid_png = False
        self.lose_viewport = False
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *unused):
                pass

            def do_POST(self):
                message = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if message["method"] == "notifications/initialized":
                    self.send_response(202)
                    self.end_headers()
                    return
                if message["method"] == "initialize":
                    result = {}
                else:
                    call = message["params"]
                    result = {"structuredContent": fixture.reply(call["name"], call["arguments"])}
                content = json.dumps({"jsonrpc": "2.0", "id": message["id"], "result": result}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(content)))
                self.end_headers()
                self.wfile.write(content)

        server = HTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.client = Client(f"http://127.0.0.1:{server.server_port}/mcp")
        self.client.initialize()

    def reply(self, tool, arguments):
        if tool == "monolith_discover":
            return {}
        if tool == "pie_query":
            if arguments["action"] == "capabilities":
                return {"schema": "monolith.pie.capabilities.v1", "available": [CAPABILITY],
                        "project_file": str(self.project), "process_id": 456, "input_lease_active": False}
            return {"schema": "monolith.pie.targets.v1", "targets": self.targets, "truncated": False}
        assert tool == "editor_query" and arguments["action"] == "run_python"
        tree = ast.parse(arguments["params"]["command"])
        assignment = next(node for node in tree.body if isinstance(node, ast.Assign)
                          and isinstance(node.targets[0], ast.Name) and node.targets[0].id == "request")
        request = json.loads(ast.literal_eval(assignment.value.args[0]))
        self.operations.append(request)
        operation = request["operation"]
        if operation == self.failure:
            return {"success": False, "message": "fixture injected failure"}
        if operation == "screenshot":
            view = request["view"]
            Path(view["output_path"]).write_bytes(b"truncated" if self.invalid_png
                                                  else png(view["res_x"], view["res_y"]))
            if self.lose_viewport:
                self.client_target["client_capture_viewport_matches"] = False
        value = self.original if operation == "rotation" else True
        return {"success": True, "output": [{"type": "info", "output": MARKER + json.dumps(value)}]}

    def view(self, name="front"):
        return {"name": name, "pitch": -10.5, "yaw": 87, "roll": 0, "res_x": 4, "res_y": 2,
                "output_path": str(self.root / (name + ".png")), "settle_seconds": 0}

    def test_hashes_every_png_client_only_and_restores_rotation(self):
        specs = [self.view(), self.view("side")]
        report = capture(self.client, self.project, specs, timeout=.1)
        self.assertEqual(report["target"]["target_id"], "client")
        self.assertEqual([row["operation"] for row in self.operations],
                         ["rotation", "set", "screenshot", "set", "screenshot", "restore"])
        self.assertTrue(all(row["target"]["world_path"] == self.client_target["world_path"] for row in self.operations))
        self.assertEqual(self.operations[-1]["rotation"], self.original)
        self.assertTrue(report["restored"])
        for view in report["views"]:
            self.assertEqual(hashlib.sha256(Path(view["output_path"]).read_bytes()).hexdigest(), view["sha256"])

    def test_requested_authority_is_rejected_with_no_camera_calls(self):
        with self.assertRaisesRegex(RuntimeError, "Authority"):
            capture(self.client, self.project, [self.view()], target_id="authority")
        self.assertEqual(self.operations, [])

    def test_project_mismatch_and_wrong_viewport_are_rejected(self):
        with self.assertRaisesRegex(RuntimeError, "identity mismatch"):
            capture(self.client, self.root / "Other.uproject", [self.view()])
        self.client_target["client_capture_viewport_matches"] = False
        with self.assertRaisesRegex(RuntimeError, "active single-player"):
            capture(self.client, self.project, [self.view()])
        self.assertEqual(self.operations, [])

    def test_set_rpc_failure_still_restores_original_rotation(self):
        self.failure = "set"
        with self.assertRaisesRegex(RuntimeError, "fixture injected failure"):
            capture(self.client, self.project, [self.view()], timeout=.1)
        self.assertEqual([row["operation"] for row in self.operations], ["rotation", "set", "restore"])
        self.assertEqual(self.operations[-1]["rotation"], self.original)

    def test_bad_file_restores_original_rotation(self):
        self.invalid_png = True
        with self.assertRaisesRegex(RuntimeError, "PNG verification failed"):
            capture(self.client, self.project, [self.view()], timeout=.001)
        self.assertEqual(self.operations[-1]["operation"], "restore")
        self.assertEqual(self.operations[-1]["rotation"], self.original)

    def test_focus_change_rejects_capture_and_still_restores_client(self):
        self.lose_viewport = True
        with self.assertRaisesRegex(RuntimeError, "active single-player"):
            capture(self.client, self.project, [self.view()], timeout=.1)
        self.assertEqual(self.operations[-1]["operation"], "restore")

    def test_png_dimensions_and_earlier_evidence(self):
        path = Path(self.view()["output_path"])
        path.write_bytes(png(1, 1))
        with self.assertRaisesRegex(ValueError, "dimensions"):
            png_hash(path, 4, 2)
        with self.assertRaisesRegex(ValueError, "fresh"):
            capture(self.client, self.project, [self.view()])
        self.assertEqual(self.operations, [])


if __name__ == "__main__":
    unittest.main()
