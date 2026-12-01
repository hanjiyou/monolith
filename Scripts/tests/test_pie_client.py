"""Transport and ownership tests use only a local fixture, never an Unreal endpoint."""
import contextlib
import importlib.util
import io
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import tempfile
import threading
from types import SimpleNamespace
import unittest

MODULE_PATH = Path(__file__).resolve().parents[2] / "Skills/monolith-pie-testing/scripts/pie_client.py"
SPEC = importlib.util.spec_from_file_location("pie_client", MODULE_PATH)
CLIENT = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CLIENT)

class FakeClient:
    def __init__(self, project, fail_run=False):
        self.project, self.fail_run, self.calls = project, fail_run, []

    def call(self, tool, arguments):
        self.calls.append((tool, arguments))
        return {}

    def pie(self, action, params=None):
        self.calls.append((action, params))
        if action == "capabilities":
            return {"schema":"monolith.pie.capabilities.v1", "project_file":str(self.project)}
        if action == "list_targets":
            return {"targets":[{"target_id":"owned-target"}]}
        if action == "open_session":
            return {"session_id":"owned-session", "control_token":"private-owner-token"}
        if action == "run_steps":
            if self.fail_run:
                raise RuntimeError("invalid scenario")
            return {"status":"running"}
        if action == "poll_session":
            return {"next_sequence":2,"status":"complete","writer_finished":True,
                    "has_more":False,"writer_error":"","stop_reason":"completed",
                    "evidence_directory":"fixture-evidence"}
        if action == "close_session":
            return {"closed":True}
        return {"status":"cancelled"}

class ClientTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        scenario = root / "scenario.json"
        scenario.write_text(json.dumps({"schema":"monolith.pie.scenario.v1",
            "bindings":{"forward":"W"},"steps":[{"op":"key_down","binding":"forward"}]}))
        self.args = SimpleNamespace(expected_project=root/"fixture.uproject", command="run",
            target="owned-target", observe=[], profile=None, scenario=scenario,
            output=root/"client.jsonl", timeout=1)

    def execute(self, client):
        with contextlib.redirect_stdout(io.StringIO()):
            return CLIENT.run(client, self.args)

    def test_identity_mismatch_never_opens_session(self):
        client = FakeClient(Path(self.temp.name)/"other.uproject")
        with self.assertRaisesRegex(RuntimeError, "identity mismatch"):
            self.execute(client)
        self.assertFalse(any(action == "open_session" for action, _ in client.calls))
        self.assertFalse(self.args.output.exists())

    def test_failure_cancels_and_closes_only_owned_session(self):
        client = FakeClient(self.args.expected_project, fail_run=True)
        with self.assertRaisesRegex(RuntimeError, "invalid scenario"):
            self.execute(client)
        cleanup = [(action, params) for action, params in client.calls if action in ("cancel_session","close_session")]
        self.assertEqual([action for action, _ in cleanup], ["cancel_session","close_session"])
        self.assertTrue(all(params["session_id"] == "owned-session" for _, params in cleanup))
        self.assertNotIn("private-owner-token", self.args.output.read_text())

    def test_final_writer_receipt_and_scenario_bindings_preserved(self):
        client = FakeClient(self.args.expected_project)
        self.assertEqual(self.execute(client), 0)
        plan = next(params for action, params in client.calls if action == "run_steps")
        self.assertEqual(plan["bindings"], {"forward":"W"})
        records = [json.loads(line) for line in self.args.output.read_text().splitlines()]
        poll = next(row["result"] for row in records if row["action"] == "poll_session")
        self.assertTrue(poll["writer_finished"])
        self.assertTrue(records[-1]["result"]["closed"])
        self.assertNotIn("private-owner-token", self.args.output.read_text())
        self.assertFalse(any(action == "cancel_session" for action, _ in client.calls))

    def test_existing_evidence_is_never_overwritten(self):
        self.args.output.write_text("earlier evidence")
        client = FakeClient(self.args.expected_project)
        with self.assertRaisesRegex(RuntimeError, "Output already exists"):
            self.execute(client)
        self.assertEqual(self.args.output.read_text(), "earlier evidence")
        self.assertFalse(any(action == "open_session" for action, _ in client.calls))

    def test_http_multiline_sse_and_session_header(self):
        received = []
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass
            def do_POST(self):
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                received.append((request, self.headers.get("Mcp-Session-Id")))
                body = ("event: message\ndata: {\"jsonrpc\":\"2.0\",\n"
                        f"data: \"id\":{request['id']},\"result\":{{\"ok\":true}}}}\n\n").encode()
                self.send_response(200)
                self.send_header("Content-Type","text/event-stream")
                self.send_header("Mcp-Session-Id","fixture-session")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
        server = HTTPServer(("127.0.0.1",0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            client = CLIENT.Client(f"http://127.0.0.1:{server.server_port}/mcp")
            self.assertEqual(client.rpc("ping",{}), {"ok":True})
            self.assertEqual(client.rpc("ping",{}), {"ok":True})
            self.assertEqual(received[1][1], "fixture-session")
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

if __name__ == "__main__":
    unittest.main()
