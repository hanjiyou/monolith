#!/usr/bin/env python3
"""Capture an authorized local Client PIE viewport and restore its controller."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys
import time
import zlib

from pie_client import Client

CAPABILITY = "client_capture_viewport_guard"
IDENTITY = ("target_id", "process_id", "world_path", "controller_path", "pawn_path")
PNG = b"\x89PNG\r\n\x1a\n"
MARKER = "MONOLITH_PIE_CAPTURE "

# A fixed command with JSON data only. The Client world/controller are resolved
# by exact object paths on every call, including the restoration attempt.
COMMAND = '''
import json
import os
import unreal

request = json.loads({request!r})
target = request["target"]
world = unreal.find_object(None, target["world_path"])
pc = unreal.find_object(None, target["controller_path"])
if not isinstance(world, unreal.World) or not isinstance(pc, unreal.PlayerController):
    raise RuntimeError("Client world or controller no longer exists")
pawn = pc.get_controlled_pawn()
if (world.get_path_name() != target["world_path"] or
        pc.get_path_name() != target["controller_path"] or pc.get_outer().get_outer() != world or
        not pc.is_local_controller() or pawn is None or
        pawn.get_path_name() != target["pawn_path"] or not pawn.is_locally_controlled() or
        pawn.get_local_role() == unreal.NetRole.ROLE_AUTHORITY):
    raise RuntimeError("Client target was replaced or is no longer local")
operation = request["operation"]
if operation == "rotation":
    rot = pc.get_control_rotation()
    result = dict(pitch=rot.pitch, yaw=rot.yaw, roll=rot.roll)
elif operation in ("set", "restore"):
    pc.set_control_rotation(unreal.Rotator(**request["rotation"]))
    result = True
elif operation == "screenshot":
    view = request["view"]
    if os.path.lexists(view["output_path"]):
        raise FileExistsError(view["output_path"])
    unreal.AutomationLibrary.take_high_res_screenshot(
        view["res_x"], view["res_y"], view["output_path"], force_game_view=False)
    result = True
print("MONOLITH_PIE_CAPTURE " + json.dumps(result))
'''


def finite(value):
    return type(value) in (float, int) and math.isfinite(value)


def prepare_views(spec):
    views = spec.get("views") if isinstance(spec, dict) else spec
    if not isinstance(views, list) or not views:
        raise ValueError("spec requires one or more named views")
    fields = {"name", "pitch", "yaw", "roll", "output_path", "res_x", "res_y", "settle_seconds"}
    output_paths, names = set(), set()
    result = []
    for view in views:
        if not isinstance(view, dict) or set(view) != fields:
            raise ValueError("each view requires name, pitch/yaw/roll, output_path, res_x/res_y and settle_seconds")
        name = view["name"]
        if not isinstance(name, str) or not name.strip() or name in names:
            raise ValueError("view names must be nonempty and unique")
        if not all(finite(view[key]) for key in ("pitch", "yaw", "roll", "settle_seconds")) or view["settle_seconds"] < 0:
            raise ValueError(f"{name}: invalid rotation or settle_seconds")
        if not all(type(view[key]) is int and 1 <= view[key] <= 16384 for key in ("res_x", "res_y")):
            raise ValueError(f"{name}: dimensions must be integers in [1,16384]")
        requested = Path(view["output_path"]).absolute()
        if requested.exists() or requested.is_symlink() or requested.suffix.casefold() != ".png":
            raise ValueError(f"{name}: output must be a fresh .png path: {requested}")
        path = requested.resolve()
        key = str(path).casefold()
        if key in output_paths:
            raise ValueError(f"{name}: duplicate output path: {path}")
        output_paths.add(key)
        names.add(name)
        result.append({**view, "output_path": path.as_posix()})
    return result


def client_target(discovery, requested=None, viewport=True):
    if discovery.get("schema") != "monolith.pie.targets.v1" or discovery.get("truncated") is not False:
        raise RuntimeError("Client discovery is unsupported or truncated")
    candidates = [target for target in discovery["targets"]
                  if requested is None or target.get("target_id") == requested]
    clients = [target for target in candidates if target.get("net_mode") == 3 and target.get("local_role") in (1, 2)
               and target.get("local_input_eligible") is True and target.get("locally_controlled") is True]
    if not clients:
        raise RuntimeError("No eligible local Client target; Authority and standalone cannot be captured")
    if viewport:
        clients = [target for target in clients if target.get("client_capture_viewport_matches") is True]
    if len(clients) != 1:
        raise RuntimeError("Capture requires a unique Client on the active single-player Level Editor PIE viewport")
    target = clients[0]
    if any(not target.get(key) for key in IDENTITY):
        raise RuntimeError("Client identity is incomplete")
    return target


def editor(client, target, operation, **data):
    request = json.dumps({"operation": operation, "target": target, **data}, allow_nan=False)
    result = client.call("editor_query", {"action": "run_python", "params": {
        "command": COMMAND.format(request=request), "mode": "execute_file", "unattended": True}})
    if result.get("success") is not True:
        raise RuntimeError(f"{operation}: {result.get('message') or result.get('result') or 'Editor Python failed'}")
    replies = [line[len(MARKER):] for event in result.get("output", [])
               for line in event.get("output", "").splitlines() if line.startswith(MARKER)]
    if len(replies) != 1:
        raise RuntimeError(f"{operation}: missing or ambiguous Editor receipt")
    return json.loads(replies[0])


def png_hash(path, width, height):
    with path.open("rb") as image:
        signature = image.read(8)
        if signature != PNG:
            raise ValueError("Invalid PNG signature")
        digest = hashlib.sha256(signature)
        has_header = has_image = False
        while True:
            header = image.read(8)
            if len(header) != 8:
                raise ValueError("Incomplete PNG chunk")
            size, kind = struct.unpack(">I4s", header)
            digest.update(header)
            if not has_header:
                if kind != b"IHDR" or size != 13:
                    raise ValueError("Invalid PNG header")
                pixels = image.read(size)
                if len(pixels) != size:
                    raise ValueError("Incomplete PNG dimensions")
                if struct.unpack(">II", pixels[:8]) != (width, height):
                    raise ValueError("Unexpected PNG dimensions")
                digest.update(pixels)
                checksum = zlib.crc32(pixels, zlib.crc32(kind))
                has_header = True
            else:
                checksum = zlib.crc32(kind)
                remaining = size
                while remaining:
                    block = image.read(min(remaining, 65536))
                    if not block:
                        raise ValueError("Incomplete PNG chunk payload")
                    remaining -= len(block)
                    checksum = zlib.crc32(block, checksum)
                    digest.update(block)
            stored = image.read(4)
            if len(stored) != 4 or struct.unpack(">I", stored)[0] != checksum:
                raise ValueError("Incomplete or invalid PNG CRC")
            digest.update(stored)
            has_image |= kind == b"IDAT" and size > 0
            if kind == b"IEND":
                if size or not has_image or image.read(1):
                    raise ValueError("Invalid PNG end")
                return digest.hexdigest()


def wait_png(view, timeout):
    path = Path(view["output_path"])
    deadline = time.monotonic() + timeout
    while True:
        try:
            return png_hash(path, view["res_x"], view["res_y"])
        except (OSError, ValueError) as error:
            if time.monotonic() >= deadline:
                raise RuntimeError(f"PNG verification failed for {path}: {error}") from error
            time.sleep(0.05)


def capture(client, expected_project, views, target_id=None, timeout=30):
    views = prepare_views(views)
    client.call("monolith_discover", {"namespace": "pie", "detail": True})
    client.call("monolith_discover", {"namespace": "editor", "detail": True})

    def check_capabilities():
        caps = client.pie("capabilities")
        if caps.get("schema") != "monolith.pie.capabilities.v1":
            raise RuntimeError("Unsupported loaded PIE capability schema")
        actual = caps.get("project_file")
        if not actual or str(Path(actual).resolve()).casefold() != str(Path(expected_project).resolve()).casefold():
            raise RuntimeError("Endpoint project identity mismatch")
        if CAPABILITY not in caps.get("available", []):
            raise RuntimeError("Loaded PIE module has no Client screenshot viewport guard")
        return caps

    capabilities = check_capabilities()
    if capabilities.get("input_lease_active") is not False:
        raise RuntimeError("Capture requires the existing managed input lease to be idle")
    target = client_target(client.pie("list_targets"), target_id)
    if target["process_id"] != capabilities.get("process_id"):
        raise RuntimeError("Discovery and capabilities disagree on the Editor process")

    def current(viewport=True):
        caps = check_capabilities()
        if viewport and caps.get("input_lease_active") is not False:
            raise RuntimeError("Managed input lease became active during capture")
        live = client_target(client.pie("list_targets"), target["target_id"], viewport)
        if caps.get("process_id") != target["process_id"] or any(live[key] != target[key] for key in IDENTITY):
            raise RuntimeError("Client identity changed during capture")
        return live

    original = editor(client, target, "rotation")
    if not isinstance(original, dict) or set(original) != {"pitch", "yaw", "roll"} or not all(map(finite, original.values())):
        raise RuntimeError("Invalid original Client ControlRotation receipt")
    captured = []
    try:
        for view in views:
            Path(view["output_path"]).parent.mkdir(parents=True, exist_ok=True)
            rotation = {axis: view[axis] for axis in ("pitch", "yaw", "roll")}
            editor(client, current(), "set", rotation=rotation)
            time.sleep(view["settle_seconds"])
            editor(client, current(), "screenshot", view=view)
            identity = wait_png(view, timeout)
            current()
            captured.append({**view, "sha256": identity})
    finally:
        # Restore the same still-live handle even when its viewport is no longer active.
        editor(client, current(viewport=False), "restore", rotation=original)
    return {"target": {key: target[key] for key in IDENTITY}, "restored": True, "views": captured}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True, help="Explicit authorized Monolith /mcp endpoint")
    parser.add_argument("--expected-project", type=Path, required=True, help="Exact intended .uproject path")
    parser.add_argument("--target", help="Optional exact current Client target handle")
    parser.add_argument("--spec", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=30, help="Wall seconds allowed for each PNG")
    args = parser.parse_args(argv)
    if not finite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    client = Client(args.url)
    try:
        client.initialize()
        views = json.loads(args.spec.read_text(encoding="utf-8"))
        result = capture(client, args.expected_project, views, args.target, args.timeout)
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return 0
    except (RuntimeError, ValueError, OSError, KeyError, TypeError, OverflowError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
