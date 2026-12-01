#!/usr/bin/env python3
"""MCP transport for managed PIE sessions. Never starts/stops PIE or guesses an endpoint."""
import argparse
import json
from pathlib import Path
import sys
import time
import urllib.request

class Client:
    def __init__(self, url):
        self.url = url
        self.counter = 0
        self.headers = {"Content-Type":"application/json", "Accept":"application/json, text/event-stream"}
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def rpc(self, method, params):
        self.counter += 1
        body = json.dumps({"jsonrpc":"2.0", "id":self.counter, "method":method, "params":params}).encode()
        request = urllib.request.Request(self.url, body, self.headers)
        with self.opener.open(request, timeout=30) as response:
            if response.headers.get("Mcp-Session-Id"):
                self.headers["Mcp-Session-Id"] = response.headers["Mcp-Session-Id"]
            text = response.read().decode("utf-8")
        if text.lstrip().startswith("{"):
            result = json.loads(text)
        else:
            messages = []
            for event in text.replace("\r\n", "\n").split("\n\n"):
                data = "\n".join(line[5:].lstrip() for line in event.splitlines() if line.startswith("data:"))
                if data:
                    messages.append(json.loads(data))
            result = next((message for message in messages if message.get("id") == self.counter), {})
        if "error" in result:
            raise RuntimeError(result["error"].get("message", str(result["error"])))
        if "result" not in result:
            raise RuntimeError("No matching JSON-RPC result")
        return result["result"]

    def call(self, tool, arguments):
        result = self.rpc("tools/call", {"name":tool,"arguments":arguments})
        if result.get("isError"):
            raise RuntimeError(str(result.get("content")))
        if "structuredContent" in result:
            return result["structuredContent"]
        for block in result.get("content", []):
            if block.get("type") == "text":
                try:
                    return json.loads(block["text"])
                except json.JSONDecodeError:
                    continue
        raise RuntimeError("Tool returned no structured JSON")

    def pie(self, action, params=None):
        return self.call("pie_query", {"action":action,"params":params or {}})

    def initialize(self):
        self.rpc("initialize", {"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"monolith-pie-client","version":"0.2.0"}})
        request = urllib.request.Request(self.url, json.dumps({"jsonrpc":"2.0","method":"notifications/initialized"}).encode(), self.headers)
        with self.opener.open(request, timeout=30) as response:
            response.read()

def run(client, args):
    client.call("monolith_discover", {"namespace":"pie","detail":True})
    capabilities = client.pie("capabilities")
    if capabilities.get("schema") != "monolith.pie.capabilities.v1":
        raise RuntimeError("Unsupported loaded PIE capability schema")
    actual = capabilities.get("project_file", "")
    if args.expected_project and str(Path(actual).resolve()).casefold() != str(Path(args.expected_project).resolve()).casefold():
        raise RuntimeError("Endpoint project identity mismatch; no session opened")
    if args.command == "list":
        print(json.dumps({"capabilities":capabilities,"discovery":client.pie("list_targets")},ensure_ascii=False,indent=2))
        return 0
    profile = json.loads(Path(args.profile).read_text(encoding="utf-8")) if args.profile else {"open_session":{},"bindings":{}}
    if profile.get("schema", "monolith.pie.profile.v1") != "monolith.pie.profile.v1":
        raise RuntimeError("Unsupported profile schema")
    scenario = json.loads(Path(args.scenario).read_text(encoding="utf-8"))
    if args.output.exists():
        raise RuntimeError("Output already exists; preserve earlier evidence and select a fresh path")
    args.output.parent.mkdir(parents=True,exist_ok=True)
    owner = None
    closed = False
    with args.output.open("x",encoding="utf-8") as stream:
        def record(action, result):
            clean = {key:value for key,value in result.items() if key != "control_token"}
            stream.write(json.dumps({"action":action,"result":clean},ensure_ascii=False)+"\n")
            stream.flush()
        try:
            # Fresh discovery validates lifetime-bound handles; no first-world or first-local-player fallback.
            targets = client.pie("list_targets")["targets"]
            if not any(target["target_id"] == args.target for target in targets):
                raise RuntimeError("Target handle expired or unknown; rediscover and select explicitly")
            opened = client.pie("open_session", {**profile.get("open_session",{}),"target_id":args.target,"mode":"control","observation_target_ids":args.observe})
            owner = {"session_id":opened["session_id"],"control_token":opened["control_token"]}
            record("open_session",opened)
            bindings = {**profile.get("bindings",{}), **scenario.get("bindings",{})}
            record("run_steps", client.pie("run_steps", {**scenario,"bindings":bindings,**owner}))
            cursor = 0
            deadline = time.monotonic()+args.timeout
            while time.monotonic() < deadline:
                result = client.pie("poll_session", {"session_id":owner["session_id"],"after_sequence":cursor,"limit":32})
                record("poll_session",result)
                cursor = result["next_sequence"]
                terminal = result["status"] not in ("ready","running")
                if terminal and result["writer_finished"] and not result["has_more"]:
                    response = client.pie("close_session",owner)
                    record("close_session",response)
                    closed = response["closed"]
                    print(json.dumps({"status":result["status"],"stop_reason":result["stop_reason"],"writer_error":result["writer_error"],"evidence_directory":result["evidence_directory"],"client_record":str(args.output),"business_result":"observations_only_not_analyzed"},ensure_ascii=False))
                    return 0 if result["status"] == "complete" and not result["writer_error"] else 2
                if not result["has_more"]:
                    time.sleep(0.05)  # Outside the Editor; never a world tick/physics timing contract.
            raise TimeoutError("Client wall timeout")
        finally:
            if owner and not closed:
                try:
                    record("cancel_session",client.pie("cancel_session",owner))
                    for _ in range(100):
                        response=client.pie("close_session",owner)
                        if response["closed"]:
                            record("close_session",response)
                            break
                        time.sleep(0.05)
                except Exception as error:
                    record("cleanup_error",{"error":str(error),"ownership":"only_this_session"})

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command",choices=["list","run"])
    parser.add_argument("--url",required=True,help="Explicit authorized Monolith /mcp endpoint")
    parser.add_argument("--expected-project",required=True,help="Exact intended .uproject path; checked before opening any session")
    parser.add_argument("--target",help="Exact current handle from list")
    parser.add_argument("--observe",action="append",default=[],help="Explicit additional read-only target handle")
    parser.add_argument("--profile",type=Path)
    parser.add_argument("--scenario",type=Path)
    parser.add_argument("--output",type=Path)
    parser.add_argument("--timeout",type=float,default=90)
    args=parser.parse_args()
    if args.command=="run" and not all((args.target,args.scenario,args.output)):
        parser.error("run requires --target, --scenario and a fresh --output")
    if not 0 < args.timeout <= 660:
        parser.error("--timeout must be in (0,660] seconds")
    client=Client(args.url)
    client.initialize()
    return run(client,args)

if __name__=="__main__":
    try: raise SystemExit(main())
    except (RuntimeError,TimeoutError) as error:
        print(str(error),file=sys.stderr)
        raise SystemExit(1)
