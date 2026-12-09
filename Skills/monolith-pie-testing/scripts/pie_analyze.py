#!/usr/bin/env python3
"""Analyze persisted Monolith PIE evidence without contacting an Editor."""
import argparse
import csv
import json
import math
import operator
from pathlib import Path
import re
import statistics
import sys

MISSING = object()
ROLES = {"none": 0, "simulatedproxy": 1, "autonomousproxy": 2, "authority": 3}
OPERATORS = {"==": operator.eq, "!=": operator.ne, ">": operator.gt,
             ">=": operator.ge, "<": operator.lt, "<=": operator.le}


def records(path):
    with path.open("rb") as stream:
        for line_number, line in enumerate(stream, 1):
            if not line.strip():
                continue
            try:
                row = json.loads(line)
                if not isinstance(row, dict):
                    raise ValueError("expected a JSON object")
            except ValueError as error:
                raise ValueError(f"{path}:{line_number}: {error}") from error
            yield row, len(line.rstrip(b"\r\n"))


def number(value):
    return type(value) in (int, float) and math.isfinite(value)


def lookup(item, path):
    for part in path.split("."):
        if isinstance(item, dict):
            item = item.get(part, MISSING)
        elif isinstance(item, list) and part.isdecimal() and int(part) < len(item):
            item = item[int(part)]
        elif isinstance(item, list):
            named = [entry for entry in item if isinstance(entry, dict) and
                     part in (entry.get("name"), entry.get("bone"), entry.get("bone_name"), entry.get("provider"))]
            item = named[0] if len(named) == 1 else MISSING
        else:
            return MISSING
    return item


def value_at(frame, endpoint, path):
    if path.startswith("frame."):
        return lookup(frame, path[6:])
    return lookup(endpoint, path)


def scalar(text):
    try:
        return json.loads(text)
    except json.JSONDecodeError:
        return text


def same(a, b):
    if a is MISSING or b is MISSING:
        return a is b
    return (number(a) and number(b) or type(a) is type(b)) and a == b


def condition(expression):
    match = re.fullmatch(r"(.+?)(==|!=|>=|<=|>|<)(.+)", expression)
    if not match:
        raise ValueError(f"Invalid filter: {expression!r}")
    path, op, text = match.groups()
    expected = scalar(text.strip())

    def matches(frame, endpoint):
        actual = value_at(frame, endpoint, path.strip())
        if actual is MISSING:
            return False
        if op in ("==", "!="):
            return same(actual, expected) == (op == "==")
        return number(actual) and number(expected) and OPERATORS[op](actual, expected)

    return matches


def role(value):
    if isinstance(value, str):
        return ROLES.get(value.casefold().removeprefix("role_").replace("_", ""), scalar(value))
    return value


def frames(path, selection):
    filters = [condition(expr) for expr in selection.get("where", [])]
    for index, (frame, _) in enumerate(records(path)):
        if frame.get("kind", "frame") != "frame":
            continue
        explicit = any(selection.get(key) is not None for key in ("endpoint_index", "role", "target_id"))
        endpoints = frame.get("endpoints")
        if not isinstance(endpoints, list):
            endpoints = [] if explicit else [frame]
        for endpoint_index, endpoint in enumerate(endpoints):
            if not isinstance(endpoint, dict):
                continue
            identity = endpoint.get("identity") or {}
            wanted_index = selection.get("endpoint_index")
            if wanted_index is None and selection.get("role") is None and selection.get("target_id") is None:
                wanted_index = 0
            if wanted_index is not None and endpoint_index != wanted_index:
                continue
            if selection.get("target_id") is not None and identity.get("target_id") != selection["target_id"]:
                continue
            if selection.get("role") is not None and not same(role(endpoint.get("local_role", identity.get("local_role"))),
                                                               role(selection["role"])):
                continue
            if all(test(frame, endpoint) for test in filters):
                yield index, endpoint_index, frame, endpoint


def reference(row):
    index, endpoint_index, frame, _ = row
    return {"index": index, "endpoint_index": endpoint_index,
            "engine_frame": frame.get("engine_frame"), "sequence": frame.get("sequence")}


def point(value):
    if isinstance(value, dict):
        value = [value.get(axis) for axis in "xyz"]
    if isinstance(value, (list, tuple)) and len(value) == 3 and all(number(x) for x in value):
        return value
    return None


def metric(rows, rule):
    kind = rule.get("kind")
    if kind not in ("bone-to-bone", "bone-to-plane") or not rule.get("a"):
        raise ValueError("metric requires a supported kind and --a vector path")
    axis = rule.get("axis")
    if axis not in (None, "x", "y", "z"):
        raise ValueError("axis must be x, y or z")
    if kind == "bone-to-plane":
        plane = re.fullmatch(r"([+-]?)([xyz])=(.+)", rule.get("plane", ""))
        if not plane or not number(constant := scalar(plane[3])):
            raise ValueError("plane must use [+|-]axis=constant, e.g. -z=528")
        sign, dimension = (-1 if plane[1] == "-" else 1), "xyz".index(plane[2])
    elif not rule.get("b"):
        raise ValueError("bone-to-bone requires --b vector path")
    data = []
    missing = 0
    for row in rows:
        _, _, frame, endpoint = row
        a = point(value_at(frame, endpoint, rule["a"]))
        b = point(value_at(frame, endpoint, rule["b"])) if kind == "bone-to-bone" else None
        if a is None or (kind == "bone-to-bone" and b is None):
            missing += 1
            continue
        if kind == "bone-to-plane":
            measured = sign * (a[dimension] - constant)
        elif axis is not None:
            dimension = "xyz".index(axis)
            measured = abs(a[dimension] - b[dimension])
        else:
            measured = math.dist(a, b)
        if not number(measured):
            missing += 1
            continue
        data.append((measured, reference(row)))
    values = [value for value, _ in data]
    return {"kind": kind, "count": len(data), "missing": missing, "min": min(values, default=None),
            "max": max(values, default=None), "mean": statistics.fmean(values) if values else None,
            "peak_frame": max(data, key=lambda item: item[0])[1] if data else None}


def assertions(rows, rules):
    if not rules:
        raise ValueError("assert requires at least one check")
    results = []
    for rule in rules:
        path, op = rule["path"], rule["op"]
        expected = rule.get("value", MISSING)
        if op == "equals" and expected is MISSING:
            raise ValueError("equals requires value")
        if op == "range" and (not number(rule.get("min")) or not number(rule.get("max")) or rule["min"] > rule["max"]):
            raise ValueError("range requires ordered finite min/max")
        if op == "abs_delta_lt" and (not number(rule.get("limit")) or rule["limit"] <= 0 or
                                    (expected is not MISSING and not number(expected))):
            raise ValueError("abs_delta_lt requires a positive limit and optional numeric value")
        if op not in ("equals", "range", "abs_delta_lt"):
            raise ValueError(f"Unsupported assertion: {op}")
        previous = {}
        bad = checked = 0
        first = None
        for row in rows:
            _, endpoint_index, frame, endpoint = row
            actual = value_at(frame, endpoint, path)
            baseline = expected
            if op == "abs_delta_lt" and expected is MISSING:
                identity = endpoint.get("identity") or {}
                stream = identity.get("target_id") or endpoint_index
                baseline = previous.get(stream, MISSING)
                first_in_stream = stream not in previous
                previous[stream] = actual
                if first_in_stream and number(actual):
                    continue
            if op == "equals":
                good = actual is not MISSING and same(actual, expected)
            elif op == "range":
                good = number(actual) and rule["min"] <= actual <= rule["max"]
            else:
                good = number(actual) and number(baseline) and abs(actual - baseline) < rule["limit"]
            checked += 1
            if not good:
                bad += 1
                if first is None:
                    first = {**reference(row), "actual": None if actual is MISSING else actual,
                             "missing": actual is MISSING}
        results.append({"path": path, "op": op, "checked": checked, "count_bad": bad, "first_fail": first,
                        "passed": checked > 0 and bad == 0})
    return {"passed": all(result["passed"] for result in results), "checks": results}


def audit(path):
    evidence = []
    frames_bytes = {}
    receipts = []
    closed = ring_gap = None

    def add(row, size=None):
        evidence.append(row)
        if row.get("kind") == "frame":
            if size is None:
                size = len(json.dumps(row, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
            frames_bytes[id(row)] = size

    if path.is_dir():
        for name in ("manifest.json", "summary.json"):
            file = path / name
            if file.is_file():
                receipts.append(json.loads(file.read_text(encoding="utf-8")))
        for name in ("frames.jsonl", "events.jsonl"):
            file = path / name
            if file.is_file():
                for row, size in records(file):
                    add(row, size)
    else:
        for row, _ in records(path):
            result = row.get("result", row)
            if "action" not in row:
                add(result)
                continue
            receipts.append(result)
            if row["action"] == "close_session" and "closed" in result:
                closed = result["closed"]
            if "ring_gap" in result:
                ring_gap = bool(ring_gap or result["ring_gap"])
            for event in result.get("records", []):
                add(event)
    if not evidence and not receipts:
        raise ValueError(f"No persisted PIE evidence: {path}")
    by_sequence = {row["sequence"]: row for row in evidence if isinstance(row.get("sequence"), int)}
    ordered = [row for row in evidence if not isinstance(row.get("sequence"), int)]
    ordered.extend(by_sequence[seq] for seq in sorted(by_sequence))
    session_ids = {row["session_id"] for row in [*ordered, *receipts] if row.get("session_id")}
    if len(session_ids) > 1:
        raise ValueError(f"{path}: mixed session identities")
    sampled = [row for row in ordered if row.get("kind") == "frame"]
    last_frame = sampled[-1] if sampled else {}
    last_keys = last_frame.get("owned_key_states")
    lifecycle = [row for row in ordered if row.get("kind") == "lifecycle"]
    merged = {}
    for row in [*lifecycle, *receipts]:
        merged.update(row)
    terminal = merged.get("status") in ("complete", "failed", "cancelled")
    has_baseline = isinstance(last_keys, dict) and isinstance(last_frame.get("sequence"), int)
    no_record_gaps = bool(by_sequence) and min(by_sequence) == 1 and len(by_sequence) == max(by_sequence)
    suffix_complete = has_baseline and max(by_sequence) - last_frame["sequence"] + 1 == sum(
        seq >= last_frame["sequence"] for seq in by_sequence)
    post = None
    last_sequence = max(by_sequence, default=0)
    final_record = bool(ordered) and ordered[-1].get("kind") == "lifecycle" and ordered[-1].get("status") == merged.get("status")
    tail_confirmed = final_record or (merged.get("writer_finished") is True and
                                      merged.get("latest_sequence") == last_sequence)
    if terminal and tail_confirmed and (no_record_gaps or suffix_complete):
        down = {key for key, pressed in (last_keys or {}).items() if pressed} if has_baseline else set()
        after = last_frame["sequence"] if has_baseline else 0
        for row in ordered:
            if row.get("sequence", 0) <= after or row.get("kind") != "input" or not row.get("key"):
                continue
            if row.get("event") == 0:
                down.add(row["key"])
            elif row.get("event") == 1:
                down.discard(row["key"])
        cleanup = merged.get("cleanup", [])
        if any(item.get("status", "").startswith("target_unavailable_release") for item in cleanup):
            post = None
        else:
            post = sorted(down)
    return {"source": str(path), "session_id": next(iter(session_ids), None), "status": merged.get("status"),
            "writer_finished": merged.get("writer_finished"), "closed": closed, "writer_error": merged.get("writer_error"),
            "writer_dropped_records": merged.get("writer_dropped_records"), "ring_gap": ring_gap,
            "size_limit_marker": sum(row.get("kind") == "size_limit_marker" for row in ordered),
            "provider_stale_boundary_events": sum(row.get("kind") == "boundary" and
                                                  row.get("event") == "provider_binding_unhealthy" for row in ordered),
            "max_frame_bytes": max(frames_bytes.values(), default=None),
            "max_frame_bytes_basis": "raw_jsonl_record" if path.is_dir() else "compact_utf8_reencoded",
            "last_sample_owned_keys": last_keys, "post_cleanup_owned_keys": post}


def window(rows, args):
    streams = {}
    for row in rows:
        _, endpoint_index, _, endpoint = row
        identity = endpoint.get("identity") or {}
        streams.setdefault((endpoint_index, identity.get("target_id")), []).append(row)
    rows_out, summary = [], []
    for stream in streams.values():
        previous = MISSING
        for index, row in enumerate(stream):
            current = value_at(row[2], row[3], args.on_change)
            old, previous = previous, current
            if current is MISSING or old is MISSING or same(current, old):
                continue
            if args.from_value is not MISSING and not same(old, args.from_value):
                continue
            if args.to_value is not MISSING and not same(current, args.to_value):
                continue
            event_id = len(summary)
            start = max(0, index - args.before)
            end = min(len(stream), index + args.after + 1)
            peak = None
            target_time = recovery = None
            total_bad = continuous = 0
            excursion = "waiting"
            for cursor in range(start, end):
                item = stream[cursor]
                sample = value_at(item[2], item[3], args.on_change)
                time = value_at(item[2], item[3], args.time_path)
                actual = value_at(item[2], item[3], args.value_path) if args.value_path else MISSING
                error = abs(actual - args.target) if number(actual) and args.target is not None else None
                past_threshold = error is not None and error > args.threshold
                if error is not None and (peak is None or error > peak[0]):
                    peak = (error, reference(item))
                total_bad += past_threshold
                if cursor >= index:
                    if cursor == index and number(time):
                        target_time = time
                    if excursion == "waiting" and past_threshold:
                        excursion = "outside"
                    if excursion == "outside" and past_threshold:
                        continuous += 1
                    elif excursion == "outside":
                        excursion = "ended"
                        if error is not None and number(time) and number(target_time) and time >= target_time:
                            recovery = time - target_time
                rows_out.append({"window": event_id, "offset": cursor - index, **reference(item),
                                 "state": "" if sample is MISSING else json.dumps(sample, ensure_ascii=False),
                                 "world_time": time if number(time) else None,
                                 "value": None if actual is MISSING else actual, "abs_error": error})
            summary.append({"window": event_id, **reference(row), "from": old, "to": current,
                            "peak_abs_error": peak[0] if peak else None, "peak_frame": peak[1] if peak else None,
                            "over_threshold_frames": total_bad if args.value_path else None,
                            "first_post_change_over_threshold_run_frames": continuous if args.value_path else None,
                            "recovery_game_seconds": recovery})
    fields = "window offset index endpoint_index engine_frame sequence state world_time value abs_error".split()
    with args.csv.open("x", encoding="utf-8", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows_out)
    return {"count": len(summary), "windows": summary, "csv": str(args.csv)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="command", required=True)
    audit_parser = subs.add_parser("audit")
    audit_parser.add_argument("paths", type=Path, nargs="+")
    audit_parser.add_argument("--markdown", action="store_true")
    for command in ("metric", "assert", "window"):
        sub = subs.add_parser(command)
        sub.add_argument("frames", type=Path)
        sub.add_argument("--endpoint-index", type=int)
        sub.add_argument("--role")
        sub.add_argument("--target-id")
        sub.add_argument("--where", action="append", default=[])
        if command != "window":
            sub.add_argument("--spec", type=Path)
        if command == "metric":
            sub.add_argument("kind", nargs="?", choices=("bone-to-bone", "bone-to-plane"))
            sub.add_argument("--a")
            sub.add_argument("--b")
            sub.add_argument("--axis", choices=tuple("xyz"))
            sub.add_argument("--plane")
        elif command == "assert":
            sub.add_argument("--path")
            checks = sub.add_mutually_exclusive_group()
            checks.add_argument("--equals", type=scalar, default=MISSING)
            checks.add_argument("--range", type=float, nargs=2)
            checks.add_argument("--abs-delta-lt", type=float)
            sub.add_argument("--value", type=scalar, default=MISSING)
        else:
            sub.add_argument("--on-change", required=True)
            sub.add_argument("--from", dest="from_value", type=scalar, default=MISSING)
            sub.add_argument("--to", dest="to_value", type=scalar, default=MISSING)
            sub.add_argument("--before", type=int, default=5)
            sub.add_argument("--after", type=int, default=5)
            sub.add_argument("--csv", required=True, type=Path)
            sub.add_argument("--time-path", default="world_time")
            sub.add_argument("--value-path")
            sub.add_argument("--target", type=float)
            sub.add_argument("--threshold", type=float, default=0)
    args = parser.parse_args(argv)
    try:
        if args.command == "audit":
            result = [audit(path) for path in args.paths]
            if args.markdown:
                columns = list(result[0])
                print("| " + " | ".join(columns) + " |\n|" + "---|" * len(columns))
                for row in result:
                    print("| " + " | ".join(json.dumps(row[col], ensure_ascii=False).replace("|", r"\|")
                                             for col in columns) + " |")
                return 0
        else:
            spec_path = getattr(args, "spec", None)
            spec = json.loads(spec_path.read_text(encoding="utf-8")) if spec_path else {}
            selection = dict(spec.get("select", {}))
            selection.update({key: getattr(args, key) for key in ("endpoint_index", "role", "target_id")
                              if getattr(args, key) is not None})
            selection["where"] = [*selection.get("where", []), *args.where]
            rows = list(frames(args.frames, selection))
            if args.command == "metric":
                rule = dict(spec.get("metric", {}))
                rule.update({key: getattr(args, key) for key in ("kind", "a", "b", "axis", "plane")
                             if getattr(args, key) is not None})
                result = metric(rows, rule)
            elif args.command == "assert":
                rules = spec.get("checks", [])
                if args.path:
                    if args.equals is not MISSING:
                        rules = [*rules, {"path": args.path, "op": "equals", "value": args.equals}]
                    elif args.range is not None:
                        rules = [*rules, {"path": args.path, "op": "range", "min": args.range[0], "max": args.range[1]}]
                    elif args.abs_delta_lt is not None:
                        rules = [*rules, {"path": args.path, "op": "abs_delta_lt", "limit": args.abs_delta_lt,
                                           "value": args.value}]
                    else:
                        raise ValueError("--path needs an assertion operator")
                result = assertions(rows, rules)
            else:
                if min(args.before, args.after) < 0 or not number(args.threshold) or args.threshold < 0 or (
                    bool(args.value_path) != number(args.target)
                ):
                    raise ValueError("window needs nonnegative bounds/threshold and paired --value-path/--target")
                result = window(rows, args)
        print(json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False))
        return int(isinstance(result, dict) and not result.get("passed", True))
    except (KeyError, OSError, TypeError, ValueError, OverflowError) as error:
        print(str(error), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
