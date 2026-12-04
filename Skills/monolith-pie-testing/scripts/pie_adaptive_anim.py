#!/usr/bin/env python3
"""Monolith PIE helper for adaptive animation observation over Monolith MCP.

Responsibilities:
  1. Pure offline helpers mirroring MonolithAnimation adaptive observation C++ contracts
     (selector disambiguation, GUID->compiled index mapping, StateAlias 1-to-N,
     dual fingerprints, staleness gating, TCHAR budget planner, 4D evidence audit).
  2. Optional MCP CLI client for authorized live Editor/PIE windows:
     - Calls animation_query (adaptive_capabilities / get_abp_compiled_mapping /
       list_pie_anim_instances / build_pie_sampling_plan) and pie_query.
     - Saves static structure manifests separately from per-frame records.
     - Rejects missing/ambiguous/oversized required targets BEFORE opening PIE input.
     - Cancels managed session immediately if live frames report binding_healthy=false
       so MonolithPIE releases owned keys cleanly.
     - Never starts/stops PIE, never mutates assets, never guesses targets.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import time
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Optional

SHARED_PIE_MAX_ROW_CHARS = 65536
SHARED_PIE_MAX_PROVIDER_OPTIONS_CHARS = 16384
DEFAULT_PROVIDER_OUTPUT_BUDGET_CHARS = 48000
MIN_PROVIDER_OUTPUT_BUDGET_CHARS = 1024
MAX_PROVIDER_OUTPUT_BUDGET_CHARS = 56000
PROVIDER_NAME = "adaptive_animation"
PROVIDER_SCHEMA = "monolith.pie.adaptive_animation.v1"
SAMPLING_PLAN_SCHEMA = "monolith.animation.sampling_plan.v1"


def encode_compact_json(obj: Any) -> str:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"), sort_keys=True)


def hash_canonical(text: str) -> str:
    return hashlib.blake2b(text.encode("utf-8"), digest_size=32).hexdigest()


def allocated_index_to_property_array_pos(allocated_index: int, prop_count: int) -> int:
    if allocated_index < 0 or prop_count <= 0:
        return -1
    pos = prop_count - 1 - allocated_index
    return pos if 0 <= pos < prop_count else -1


def property_array_pos_to_allocated_index(array_pos: int, prop_count: int) -> int:
    if array_pos < 0 or array_pos >= prop_count:
        return -1
    return prop_count - 1 - array_pos


def compute_source_fingerprints_from_graphs(
    graphs: Dict[str, Any],
    extra_transition_props: Optional[Dict[str, Any]] = None,
) -> Dict[str, str]:
    """Compute separate topology vs authored-parameter fingerprints from exported graph JSON."""
    topo_lines: List[str] = []
    param_lines: List[str] = []

    for gpath in sorted(graphs.keys()):
        gdata = graphs[gpath]
        if not isinstance(gdata, dict):
            continue
        topo_lines.append(f"G|{gpath}|{gdata.get('graph_type', '')}")
        param_lines.append(f"G|{gpath}")
        nodes = gdata.get("nodes", [])
        sorted_nodes = sorted(
            (n for n in nodes if isinstance(n, dict)),
            key=lambda n: (n.get("node_guid", ""), n.get("id", ""), n.get("class", "")),
        )
        for node in sorted_nodes:
            nid = node.get("node_guid") or node.get("id", "")
            ncls = node.get("class", "")
            topo_lines.append(f" N|{nid}|{ncls}")
            param_lines.append(f" N|{nid}|{ncls}")
            for pin in node.get("pins", []):
                if not isinstance(pin, dict):
                    continue
                pname = pin.get("name", "")
                pdir = pin.get("direction", "")
                links = sorted(str(x) for x in pin.get("connected_to", []))
                topo_lines.append(f"  P|{pname}|{pdir}|{','.join(links)}")
                dv = pin.get("default_value", "")
                do = pin.get("default_object", "")
                if dv or do:
                    param_lines.append(f"  P|{pname}|dv={dv}|do={do}")

    if extra_transition_props:
        for key in sorted(extra_transition_props.keys()):
            param_lines.append(f"X|{key}|{encode_compact_json(extra_transition_props[key])}")

    return {
        "source_topology": hash_canonical("\n".join(topo_lines)),
        "authored_params_and_bindings": hash_canonical("\n".join(param_lines)),
    }


def compute_attachment_signature(component_path: str, inventory: List[Dict[str, Any]]) -> str:
    lines = [f"mesh={component_path}"]
    for item in inventory:
        pl = item.get("parent_link") or {}
        lines.append(
            "role={role}|uid={uid}|inst={inst}|cls={cls}|gen={gen}|layout={layout}|pnode={pnode}|iface={iface}|layer={layer}|ord={ord}".format(
                role=item.get("role", ""),
                uid=item.get("instance_unique_id", 0),
                inst=item.get("instance_path", ""),
                cls=item.get("class_path", ""),
                gen=item.get("compile_generation", 0),
                layout=item.get("compiled_layout_fingerprint", ""),
                pnode=item.get("parent_node_property") or pl.get("parent_node_property", ""),
                iface=item.get("layer_interface") or pl.get("layer_interface", ""),
                layer=item.get("layer_name") or pl.get("layer_name", ""),
                ord=item.get("instance_ordinal_within_class", 0),
            )
        )
    return hash_canonical("\n".join(lines))


def match_instance_selector(
    inventory: List[Dict[str, Any]],
    selector: Dict[str, Any],
) -> Dict[str, Any]:
    filter_keys = (
        "role",
        "class_path",
        "instance_path",
        "parent_node_property",
        "parent_node_guid",
        "layer_interface",
        "layer_name",
        "instance_ordinal_within_class",
    )
    if not any(selector.get(k) not in (None, "") for k in filter_keys):
        return {"status": "invalid_selector", "matched_index": -1, "candidates": []}

    candidates: List[int] = []
    for idx, item in enumerate(inventory):
        pl = item.get("parent_link") or {}
        if selector.get("role") and item.get("role") != selector["role"]:
            continue
        if selector.get("class_path") and item.get("class_path") != selector["class_path"]:
            continue
        if selector.get("instance_path") and item.get("instance_path") != selector["instance_path"]:
            continue
        pnode = item.get("parent_node_property") or pl.get("parent_node_property", "")
        if selector.get("parent_node_property") and pnode != selector["parent_node_property"]:
            continue
        pguid = item.get("parent_node_guid") or pl.get("parent_node_guid", "")
        if selector.get("parent_node_guid") and pguid.casefold() != selector["parent_node_guid"].casefold():
            continue
        iface = item.get("layer_interface") or pl.get("layer_interface", "")
        if selector.get("layer_interface") and iface != selector["layer_interface"]:
            continue
        lname = item.get("layer_name") or pl.get("layer_name", "")
        if selector.get("layer_name") and lname != selector["layer_name"]:
            continue
        if (
            selector.get("instance_ordinal_within_class") is not None
            and item.get("instance_ordinal_within_class") != selector["instance_ordinal_within_class"]
        ):
            continue
        candidates.append(idx)

    if not candidates:
        return {"status": "missing", "matched_index": -1, "candidates": []}
    if len(candidates) == 1:
        return {"status": "unique", "matched_index": candidates[0], "candidates": candidates}
    return {"status": "ambiguous", "matched_index": -1, "candidates": candidates}


def resolve_node_guid_in_mapping(mapping: Dict[str, Any], node_guid: str) -> Dict[str, Any]:
    if mapping.get("debug_mapping_status") == "unavailable":
        return {"status": "unavailable", "bindings": []}
    target = node_guid.casefold()
    matches = []
    for node in mapping.get("nodes", []):
        src = node.get("source") or {}
        if str(src.get("node_guid", "")).casefold() == target:
            matches.append(node)
    if not matches:
        return {"status": "missing", "bindings": []}
    if len(matches) > 1:
        return {"status": "ambiguous", "bindings": matches}
    node = matches[0]
    return {
        "status": node.get("mapping_status", "missing"),
        "bindings": node.get("compiled_bindings", []),
        "source": node.get("source"),
    }


def resolve_transition_guid_in_mapping(mapping: Dict[str, Any], transition_guid: str) -> Dict[str, Any]:
    """Resolve one source transition GUID to 1-or-more baked transitions (preserving StateAlias 1-to-N)."""
    if mapping.get("debug_mapping_status") == "unavailable":
        return {"status": "unavailable", "baked_transitions": [], "delegate_properties": []}
    target = transition_guid.casefold()
    baked: List[Dict[str, Any]] = []
    delegate_props: List[str] = []
    for machine in mapping.get("state_machines", []):
        for trans in machine.get("transitions", []):
            if str(trans.get("transition_guid", "")).casefold() != target:
                continue
            for b in trans.get("baked_transitions", []):
                baked.append(b)
                for rule in b.get("exit_rules", []):
                    prop = rule.get("node_property")
                    if prop and prop not in delegate_props:
                        delegate_props.append(prop)
    if not baked:
        return {"status": "missing", "baked_transitions": [], "delegate_properties": []}
    status = "unique" if len(baked) == 1 else "multiple"
    return {
        "status": status,
        "baked_transitions": baked,
        "delegate_properties": delegate_props,
    }


def evaluate_binding_staleness(
    *,
    compile_in_progress: bool = False,
    expected_attachment_signature: str = "",
    actual_attachment_signature: str = "",
    expected_attachment_epoch: Optional[int] = None,
    actual_attachment_epoch: int = 0,
    expected_class_layout_fingerprint: str = "",
    actual_class_layout_fingerprint: str = "",
    expected_compile_generation: Optional[int] = None,
    actual_compile_generation: int = 0,
) -> Dict[str, Any]:
    reasons: List[str] = []
    if compile_in_progress:
        reasons.append("compile_in_progress")
    if expected_attachment_signature and expected_attachment_signature != actual_attachment_signature:
        reasons.append("attachment_signature_changed")
    if expected_attachment_epoch is not None and expected_attachment_epoch != actual_attachment_epoch:
        reasons.append("attachment_epoch_changed")
    if expected_class_layout_fingerprint and expected_class_layout_fingerprint != actual_class_layout_fingerprint:
        reasons.append("class_layout_fingerprint_changed")
    if expected_compile_generation is not None and expected_compile_generation != actual_compile_generation:
        reasons.append("compile_generation_changed")
    return {
        "stale": bool(reasons),
        "primary_reason": reasons[0] if reasons else "",
        "reasons": reasons,
    }


def estimate_instance_frame_tchars(
    machine_count: int,
    targeted_player_count: int,
    transition_result_count: int,
    variable_count: int,
    include_active_players: bool,
    max_active_players: int,
) -> int:
    est = 420
    est += machine_count * 380
    est += targeted_player_count * 260
    est += transition_result_count * 110
    est += variable_count * 140
    if include_active_players:
        est += max_active_players * 260
    return est


def compile_budgeted_sampling_plan(
    inventory_mesh: Dict[str, Any],
    mappings_by_class: Dict[str, Dict[str, Any]],
    targets: List[Dict[str, Any]],
    *,
    bones: Optional[List[str]] = None,
    sockets: Optional[List[str]] = None,
    max_output_chars: int = DEFAULT_PROVIDER_OUTPUT_BUDGET_CHARS,
    on_stale: str = "mark_stale",
) -> Dict[str, Any]:
    """Offline equivalent of animation.build_pie_sampling_plan with identical budget/rejection rules."""
    if not (MIN_PROVIDER_OUTPUT_BUDGET_CHARS <= max_output_chars <= MAX_PROVIDER_OUTPUT_BUDGET_CHARS):
        raise ValueError("max_output_chars must be in [1024, 56000]")

    instances_inv = inventory_mesh.get("instances", [])
    att_sig = inventory_mesh.get("attachment_signature") or compute_attachment_signature(
        inventory_mesh.get("component_path", ""), instances_inv
    )
    att_epoch = int(inventory_mesh.get("attachment_epoch", 1))

    provider_instances: List[Dict[str, Any]] = []
    rejections: List[Dict[str, Any]] = []
    omissions: List[Dict[str, Any]] = []
    used_manifests: Dict[str, Any] = {}
    est_chars = 640
    admitted = True
    seen_aliases = set()

    for spec in targets:
        alias = spec.get("alias", "")
        required = bool(spec.get("required", True))
        if not alias or "/" in alias or "~" in alias or alias in seen_aliases:
            admitted = False
            rejections.append({"alias": alias, "reason": "invalid_or_duplicate_alias"})
            continue
        seen_aliases.add(alias)

        match = match_instance_selector(instances_inv, spec)
        if match["status"] != "unique":
            entry = {
                "alias": alias,
                "reason": match["status"],
                "candidate_count": len(match["candidates"]),
                "required": required,
            }
            if required:
                admitted = False
                rejections.append(entry)
            else:
                omissions.append(entry)
            continue

        matched = instances_inv[match["matched_index"]]
        cls_path = matched.get("class_path", "")
        mapping = mappings_by_class.get(cls_path)
        if mapping:
            used_manifests[cls_path] = mapping

        resolved_players: List[str] = []
        for guid in spec.get("player_node_guids", []):
            res = resolve_node_guid_in_mapping(mapping or {"debug_mapping_status": "unavailable"}, guid)
            if res["status"] == "unique" and len(res["bindings"]) == 1 and res["bindings"][0].get("node_property"):
                prop = res["bindings"][0]["node_property"]
                if prop not in resolved_players:
                    resolved_players.append(prop)
            else:
                entry = {"alias": alias, "node_guid": guid, "reason": res["status"]}
                if required:
                    admitted = False
                    rejections.append(entry)
                else:
                    omissions.append(entry)

        resolved_trans: List[str] = []
        for tguid in spec.get("transition_node_guids", []):
            res = resolve_transition_guid_in_mapping(mapping or {"debug_mapping_status": "unavailable"}, tguid)
            if res["status"] in ("unique", "multiple") and res["delegate_properties"]:
                for prop in res["delegate_properties"]:
                    if prop not in resolved_trans:
                        resolved_trans.append(prop)
            else:
                entry = {"alias": alias, "transition_guid": tguid, "reason": res["status"]}
                if required:
                    admitted = False
                    rejections.append(entry)
                else:
                    omissions.append(entry)

        machines = list(spec.get("state_machines", []))
        variables = list(spec.get("variables", []))
        include_active = spec.get("include_active_players", len(resolved_players) == 0)
        max_active = int(spec.get("max_active_players", 6 if include_active else 0))

        inst_est = estimate_instance_frame_tchars(
            len(machines) if machines else 4,
            len(resolved_players),
            len(resolved_trans),
            len(variables),
            bool(include_active),
            max_active,
        )
        if est_chars + inst_est > max_output_chars:
            if not required:
                omissions.append(
                    {"alias": alias, "reason": "optional_target_omitted_to_stay_within_budget", "estimated_tchars": inst_est}
                )
                continue
            admitted = False
            rejections.append(
                {
                    "alias": alias,
                    "reason": "required_target_exceeds_frame_tchar_budget",
                    "estimated_tchars": inst_est,
                    "remaining_budget_tchars": max_output_chars - est_chars,
                }
            )

        est_chars += inst_est
        pl = matched.get("parent_link") or {}
        pnode = matched.get("parent_node_property") or pl.get("parent_node_property", "")
        p_inst: Dict[str, Any] = {
            "alias": alias,
            "role": matched.get("role", ""),
            "class_path": cls_path,
            "expected_class_layout_fingerprint": matched.get("compiled_layout_fingerprint", ""),
            "expected_compile_generation": int(matched.get("compile_generation", 1)),
            "required": required,
            "include_active_players": bool(include_active),
            "max_active_players": max_active,
        }
        if pnode:
            p_inst["parent_node_property"] = pnode
        else:
            p_inst["instance_ordinal_within_class"] = int(matched.get("instance_ordinal_within_class", 0))
        if machines:
            p_inst["state_machines"] = machines
        if resolved_players:
            p_inst["player_properties"] = resolved_players
        if resolved_trans:
            p_inst["transition_result_properties"] = resolved_trans
        if variables:
            p_inst["variables"] = variables
        provider_instances.append(p_inst)

    manifest_id = hash_canonical(
        f"{inventory_mesh.get('component_path', '')}|{att_sig}|{att_epoch}|{encode_compact_json(used_manifests)}"
    )
    provider_opts: Dict[str, Any] = {
        "component_name": inventory_mesh.get("component_name", ""),
        "manifest_id": manifest_id,
        "expected_attachment_signature": att_sig,
        "expected_attachment_epoch": att_epoch,
        "on_stale": on_stale,
        "max_output_chars": max_output_chars,
        "instances": provider_instances,
    }
    if bones:
        provider_opts["bones"] = list(bones)
        est_chars += len(bones) * 240
    if sockets:
        provider_opts["sockets"] = list(sockets)
        est_chars += len(sockets) * 240

    opts_chars = len(encode_compact_json(provider_opts))
    if not provider_instances:
        admitted = False
        rejections.append({"reason": "no_selected_instances"})
    if opts_chars > SHARED_PIE_MAX_PROVIDER_OPTIONS_CHARS:
        admitted = False
        rejections.append(
            {
                "reason": "provider_options_exceeds_shared_pie_16384_limit",
                "measured_tchars": opts_chars,
                "limit_tchars": SHARED_PIE_MAX_PROVIDER_OPTIONS_CHARS,
            }
        )
    if est_chars > max_output_chars:
        admitted = False

    return {
        "schema": SAMPLING_PLAN_SCHEMA,
        "admitted": admitted,
        "manifest_id": manifest_id,
        "attachment_signature": att_sig,
        "attachment_epoch": att_epoch,
        "budget_report": {
            "provider_options_tchars": opts_chars,
            "provider_options_limit_tchars": SHARED_PIE_MAX_PROVIDER_OPTIONS_CHARS,
            "estimated_frame_provider_tchars": est_chars,
            "provider_output_budget_tchars": max_output_chars,
            "shared_pie_max_row_tchars": SHARED_PIE_MAX_ROW_CHARS,
        },
        "structure_manifests_by_class": used_manifests,
        "pie_open_session_fragment": {
            "providers": [PROVIDER_NAME],
            "provider_options": {PROVIDER_NAME: provider_opts},
        },
        "rejections": rejections,
        "omissions": omissions,
    }


def audit_session_frames_4d(
    frames: List[Dict[str, Any]],
    *,
    session_status: str,
    stop_reason: str,
    events: Optional[List[Dict[str, Any]]] = None,
    writer_dropped: int = 0,
    writer_error: str = "",
    writer_finished: Optional[bool] = None,
    ring_gap_seen: bool = False,
    closed: Optional[bool] = None,
    client_wall_timeout: bool = False,
    cleanup_error: str = "",
    cleanup_entries: Optional[List[Dict[str, Any]]] = None,
) -> Dict[str, Any]:
    """Produce honest 4D summary separating execution, evidence, business, and cleanup."""
    stale_frames: List[int] = []
    boundary_events: List[Dict[str, Any]] = []
    size_limit_markers: List[Dict[str, Any]] = []
    budget_truncated_frames = 0
    parallel_skip_frames = 0
    max_frame_chars = 0

    for idx, frame in enumerate(frames):
        raw_len = len(encode_compact_json(frame))
        if raw_len > max_frame_chars:
            max_frame_chars = raw_len
        frame_stale = False
        frame_budget_trunc = False
        for ep in frame.get("endpoints", []):
            for pr in ep.get("providers", []):
                if pr.get("provider") != PROVIDER_NAME:
                    continue
                data = pr.get("data") or {}
                if data.get("binding_healthy") is False:
                    frame_stale = True
                if data.get("budget_truncated"):
                    frame_budget_trunc = True
                for ev in data.get("boundary_events", []):
                    boundary_events.append({"frame_index": idx, **ev})
                for inst in (data.get("instances") or {}).values():
                    if isinstance(inst, dict) and inst.get("status") == "parallel_read_skipped":
                        parallel_skip_frames += 1
        if frame_stale:
            stale_frames.append(idx)
        if frame_budget_trunc:
            budget_truncated_frames += 1

    for ev in events or []:
        kind = ev.get("kind")
        if kind == "size_limit_marker":
            size_limit_markers.append(ev)
        elif kind == "boundary":
            boundary_events.append({"source": "events_jsonl", **ev})

    evidence_issues: List[str] = []
    if writer_dropped > 0:
        evidence_issues.append(f"writer_dropped_records={writer_dropped}")
    if writer_error:
        evidence_issues.append(f"writer_error={writer_error}")
    if writer_finished is False:
        evidence_issues.append("writer_not_finished")
    if ring_gap_seen:
        evidence_issues.append("poll_ring_gap_observed")
    if client_wall_timeout:
        evidence_issues.append("client_wall_timeout")
    if stale_frames:
        evidence_issues.append(f"stale_binding_frames={len(stale_frames)}")
    if budget_truncated_frames > 0:
        evidence_issues.append(f"budget_truncated_frames={budget_truncated_frames}")
    if size_limit_markers:
        evidence_issues.append(f"size_limit_markers={len(size_limit_markers)}")

    evidence_status = "complete" if not evidence_issues else "incomplete_or_stale"

    if cleanup_error or writer_error or closed is False:
        cleanup_status = "unconfirmed_or_error"
    elif closed is True:
        cleanup_status = "confirmed_closed"
    else:
        cleanup_status = "unknown_close_unverified"

    return {
        "execution_status": {
            "status": session_status,
            "stop_reason": stop_reason,
            "client_wall_timeout": client_wall_timeout,
        },
        "evidence_status": {
            "status": evidence_status,
            "frame_count": len(frames),
            "max_frame_tchars": max_frame_chars,
            "writer_finished": writer_finished,
            "writer_dropped_records": writer_dropped,
            "writer_error": writer_error,
            "ring_gap_seen": ring_gap_seen,
            "stale_frame_indices": stale_frames,
            "budget_truncated_frames": budget_truncated_frames,
            "parallel_skip_frames": parallel_skip_frames,
            "size_limit_markers": size_limit_markers,
            "boundary_events": boundary_events,
            "issues": evidence_issues,
        },
        "business_verdict": {
            "status": "NOT_EVALUATED",
            "note": "Business expectations must be evaluated by use-case-specific assertions.",
        },
        "cleanup_status": {
            "status": cleanup_status,
            "closed": closed,
            "writer_finished": writer_finished,
            "cleanup_error": cleanup_error,
            "cleanup_entries": cleanup_entries or [],
        },
    }


class MonolithMcpClient:
    """Minimal stdlib JSON-RPC client for Monolith /mcp endpoint."""

    def __init__(self, url: str, timeout: float = 30.0):
        self.url = url
        self.timeout = timeout
        self.counter = 0
        self.headers = {
            "Content-Type": "application/json",
            "Accept": "application/json, text/event-stream",
        }
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def rpc(self, method: str, params: Dict[str, Any]) -> Dict[str, Any]:
        self.counter += 1
        body = json.dumps({"jsonrpc": "2.0", "id": self.counter, "method": method, "params": params}).encode("utf-8")
        req = urllib.request.Request(self.url, body, self.headers)
        with self.opener.open(req, timeout=self.timeout) as resp:
            if resp.headers.get("Mcp-Session-Id"):
                self.headers["Mcp-Session-Id"] = resp.headers["Mcp-Session-Id"]
            text = resp.read().decode("utf-8")
        if text.lstrip().startswith("{"):
            msg = json.loads(text)
        else:
            messages = []
            for block in text.replace("\r\n", "\n").split("\n\n"):
                data = "\n".join(line[5:].lstrip() for line in block.splitlines() if line.startswith("data:"))
                if data:
                    messages.append(json.loads(data))
            msg = next((m for m in messages if m.get("id") == self.counter), {})
        if "error" in msg:
            raise RuntimeError(msg["error"].get("message", str(msg["error"])))
        if "result" not in msg:
            raise RuntimeError("Missing JSON-RPC result")
        return msg["result"]

    def initialize(self) -> None:
        self.rpc(
            "initialize",
            {
                "protocolVersion": "2025-03-26",
                "capabilities": {},
                "clientInfo": {"name": "monolith-pie-adaptive-anim", "version": "0.1.0"},
            },
        )
        req = urllib.request.Request(
            self.url,
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}).encode("utf-8"),
            self.headers,
        )
        with self.opener.open(req, timeout=self.timeout) as resp:
            resp.read()

    def call(self, tool: str, arguments: Dict[str, Any]) -> Dict[str, Any]:
        result = self.rpc("tools/call", {"name": tool, "arguments": arguments})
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
        raise RuntimeError(f"Tool {tool} returned no structured JSON")

    def pie(self, action: str, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        return self.call("pie_query", {"action": action, "params": params or {}})

    def animation(self, action: str, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        return self.call("animation_query", {"action": action, "params": params or {}})


def _frame_has_unhealthy_binding(rec: Dict[str, Any]) -> bool:
    for ep in rec.get("endpoints", []):
        for pr in ep.get("providers", []):
            if pr.get("provider") == PROVIDER_NAME and (pr.get("data") or {}).get("binding_healthy") is False:
                return True
    return False


def run_adaptive_managed_session(
    client: MonolithMcpClient,
    *,
    expected_project: str,
    target_id: str,
    component_name: str,
    plan_request: Dict[str, Any],
    scenario: Optional[Dict[str, Any]],
    output_dir: Path,
    mode: str = "observe",
    observe_target_ids: Optional[List[str]] = None,
    profile_open_session: Optional[Dict[str, Any]] = None,
    observe_game_seconds: Optional[float] = None,
    sample_interval_seconds: Optional[float] = None,
    wall_timeout_seconds: Optional[float] = None,
    cancel_on_stale: bool = True,
    timeout_seconds: float = 90.0,
    cleanup_timeout_seconds: float = 10.0,
    poll_sleep_seconds: float = 0.05,
) -> Dict[str, Any]:
    """Execute pre-flight mapping/plan -> separate static manifest -> bounded PIE session -> 4D summary.

    Contract guarantees:
      - output_dir MUST NOT already exist (preserves earlier runs and rejected plans).
      - Additional observation_target_ids are rejected before open_session because MonolithPIE
        applies one provider_options['adaptive_animation'] blob across all endpoints while
        build_pie_sampling_plan binds attachment identity to one exact Pawn.
      - owner control_token stays strictly in memory (stripped from all logs and returns).
      - cancel_session is sent at most once per session even if multiple endpoints report stale.
      - closed=False retries via poll+close instead of breaking; timeouts/exceptions always run
        cancel -> final poll drain (writer_finished/error/drop/cleanup) -> bounded close retries.
    """
    if mode not in ("observe", "control"):
        raise ValueError(f"Unsupported mode: {mode!r}; expected 'observe' or 'control'")
    if mode == "control" and not scenario:
        raise ValueError("control mode requires a scenario")
    if output_dir.exists():
        raise FileExistsError(f"output_dir already exists; preserve earlier evidence and choose a fresh path: {output_dir}")

    base_open = dict(profile_open_session or {})
    if "mode" in base_open and base_open["mode"] != mode:
        raise ValueError(
            f"Mode conflict: profile open_session.mode={base_open['mode']!r} vs requested mode={mode!r}"
        )

    extra_observers: List[str] = list(base_open.get("observation_target_ids") or [])
    if observe_target_ids is not None:
        for oid in observe_target_ids:
            if oid not in extra_observers:
                extra_observers.append(oid)
    if extra_observers:
        raise ValueError(
            f"Additional observation_target_ids are not supported with {PROVIDER_NAME}: "
            f"MonolithPIE sends one provider_options['{PROVIDER_NAME}'] to every endpoint "
            "while build_pie_sampling_plan binds expected_attachment_signature/epoch to one exact Pawn, "
            "which would cause false-positive stale failures on extra endpoints. "
            f"Rejected extra targets: {extra_observers}"
        )

    pie_caps = client.pie("capabilities")
    actual_project = pie_caps.get("project_file", "")
    if str(Path(actual_project).resolve()).casefold() != str(Path(expected_project).resolve()).casefold():
        raise RuntimeError(f"Project mismatch: expected={expected_project} actual={actual_project}")

    provider_names = {p.get("name") for p in pie_caps.get("providers", [])}
    if PROVIDER_NAME not in provider_names:
        raise RuntimeError(f"Loaded Editor does not expose provider '{PROVIDER_NAME}'")

    targets = client.pie("list_targets").get("targets", [])
    primary = next((t for t in targets if t.get("target_id") == target_id), None)
    if not primary:
        raise RuntimeError("target_id not found in fresh pie.list_targets")

    plan = client.animation(
        "build_pie_sampling_plan",
        {
            **plan_request,
            "world_path": primary["world_path"],
            "actor": primary["pawn_path"],
            "component_name": component_name,
        },
    )

    output_dir.mkdir(parents=True, exist_ok=False)
    manifest_path = output_dir / "structure_manifest.json"
    with manifest_path.open("x", encoding="utf-8") as mstream:
        mstream.write(
            json.dumps(
                {
                    "manifest_id": plan.get("manifest_id"),
                    "attachment_signature": plan.get("attachment_signature"),
                    "attachment_epoch": plan.get("attachment_epoch"),
                    "budget_report": plan.get("budget_report"),
                    "structure_manifests_by_class": plan.get("structure_manifests_by_class"),
                    "rejections": plan.get("rejections"),
                    "omissions": plan.get("omissions"),
                },
                ensure_ascii=False,
                indent=2,
            )
        )

    if not plan.get("admitted"):
        rejected = {
            "admitted": False,
            "manifest_path": str(manifest_path),
            "rejections": plan.get("rejections", []),
            "budget_report": plan.get("budget_report"),
        }
        with (output_dir / "plan_rejected.json").open("x", encoding="utf-8") as rstream:
            rstream.write(json.dumps(rejected, ensure_ascii=False, indent=2))
        return rejected

    frag = plan["pie_open_session_fragment"]
    providers = list(base_open.get("providers", []))
    for p in frag["providers"]:
        if p not in providers:
            providers.append(p)
    provider_options = dict(base_open.get("provider_options", {}))
    provider_options.update(frag["provider_options"])

    open_params: Dict[str, Any] = {
        **base_open,
        "target_id": target_id,
        "mode": mode,
        "observation_target_ids": [],
        "providers": providers,
        "provider_options": provider_options,
    }
    if observe_game_seconds is not None:
        open_params["observe_game_seconds"] = observe_game_seconds
    if sample_interval_seconds is not None:
        open_params["sample_interval_seconds"] = sample_interval_seconds
    if wall_timeout_seconds is not None:
        open_params["wall_timeout_seconds"] = wall_timeout_seconds

    owner: Optional[Dict[str, str]] = None  # Kept strictly in memory; never written to disk.
    closed = False
    cancel_sent = False
    stale_cancelled = False
    client_wall_timeout = False
    ring_gap_seen = False
    cleanup_error = ""
    cursor = 0
    collected_frames: List[Dict[str, Any]] = []
    collected_events: List[Dict[str, Any]] = []
    final_poll: Dict[str, Any] = {}

    log_path = output_dir / "client_session.jsonl"
    with log_path.open("x", encoding="utf-8") as stream:
        def write_log(action: str, res: Dict[str, Any]) -> None:
            clean = {k: v for k, v in res.items() if k != "control_token"}
            stream.write(json.dumps({"action": action, "result": clean}, ensure_ascii=False) + "\n")
            stream.flush()

        def send_cancel_once(action_label: str) -> None:
            nonlocal cancel_sent
            if owner and not cancel_sent:
                cancel_sent = True
                write_log(action_label, client.pie("cancel_session", owner))

        def consume_poll(poll: Dict[str, Any], *, allow_stale_cancel: bool) -> bool:
            nonlocal cursor, final_poll, ring_gap_seen, stale_cancelled
            write_log("poll_session", poll)
            final_poll = poll
            cursor = poll["next_sequence"]
            if poll.get("ring_gap"):
                ring_gap_seen = True
            for rec in poll.get("records", []):
                kind = rec.get("kind")
                if kind == "frame":
                    collected_frames.append(rec)
                    if allow_stale_cancel and cancel_on_stale and not cancel_sent and _frame_has_unhealthy_binding(rec):
                        stale_cancelled = True
                        send_cancel_once("cancel_session_on_stale")
                elif kind in ("boundary", "size_limit_marker"):
                    collected_events.append(rec)
            return poll.get("status") not in ("ready", "running")

        def try_close() -> bool:
            nonlocal closed
            if not owner:
                return False
            close_res = client.pie("close_session", owner)
            write_log("close_session", close_res)
            if close_res.get("closed"):
                closed = True
                return True
            return False

        def drain_and_close(cleanup_deadline: float) -> None:
            while time.monotonic() < cleanup_deadline:
                poll = client.pie("poll_session", {"session_id": owner["session_id"], "after_sequence": cursor, "limit": 32})
                terminal = consume_poll(poll, allow_stale_cancel=False)
                if terminal and poll.get("writer_finished") and not poll.get("has_more"):
                    if try_close():
                        return
                if not poll.get("has_more") and poll_sleep_seconds > 0:
                    time.sleep(poll_sleep_seconds)
            if owner and not closed:
                poll = client.pie("poll_session", {"session_id": owner["session_id"], "after_sequence": cursor, "limit": 32})
                terminal = consume_poll(poll, allow_stale_cancel=False)
                if terminal and poll.get("writer_finished") and not poll.get("has_more"):
                    try_close()

        try:
            opened = client.pie("open_session", open_params)
            owner = {"session_id": opened["session_id"], "control_token": opened["control_token"]}
            write_log("open_session", opened)
            if mode == "control":
                write_log("run_steps", client.pie("run_steps", {**scenario, **owner}))

            deadline = time.monotonic() + timeout_seconds
            while time.monotonic() < deadline:
                poll = client.pie("poll_session", {"session_id": owner["session_id"], "after_sequence": cursor, "limit": 32})
                terminal = consume_poll(poll, allow_stale_cancel=True)
                if terminal and poll.get("writer_finished") and not poll.get("has_more"):
                    if try_close():
                        break
                    if poll_sleep_seconds > 0:
                        time.sleep(poll_sleep_seconds)
                    continue
                if not poll.get("has_more") and poll_sleep_seconds > 0:
                    time.sleep(poll_sleep_seconds)

            if not closed:
                client_wall_timeout = True
                write_log("client_wall_timeout", {"timeout_seconds": timeout_seconds})
        finally:
            if owner and not closed:
                try:
                    if final_poll.get("status") in (None, "", "ready", "running"):
                        send_cancel_once("cancel_session")
                    drain_and_close(time.monotonic() + cleanup_timeout_seconds)
                except Exception as exc:
                    cleanup_error = str(exc)
                    write_log("cleanup_error", {"error": cleanup_error, "ownership": "only_this_session"})

    summary_4d = audit_session_frames_4d(
        collected_frames,
        events=collected_events,
        session_status=final_poll.get("status", "unknown"),
        stop_reason=final_poll.get("stop_reason", "stale_cancelled" if stale_cancelled else ""),
        writer_dropped=int(final_poll.get("writer_dropped_records", 0)),
        writer_error=str(final_poll.get("writer_error", "")),
        writer_finished=final_poll.get("writer_finished") if "writer_finished" in final_poll else None,
        ring_gap_seen=ring_gap_seen,
        closed=closed,
        client_wall_timeout=client_wall_timeout,
        cleanup_error=cleanup_error,
        cleanup_entries=final_poll.get("cleanup", []),
    )
    summary_4d["admitted"] = True
    summary_4d["manifest_path"] = str(manifest_path)
    summary_4d["client_record"] = str(log_path)
    summary_4d["stale_triggered_cancel"] = stale_cancelled
    with (output_dir / "summary_4d.json").open("x", encoding="utf-8") as sstream:
        sstream.write(json.dumps(summary_4d, ensure_ascii=False, indent=2))
    return summary_4d


def audit_saved_files(
    frames_path: Path,
    summary_path: Optional[Path] = None,
    client_record_path: Optional[Path] = None,
    events_path: Optional[Path] = None,
) -> Dict[str, Any]:
    """Offline 4D audit of saved frames/summary (+ optional events.jsonl and client_session.jsonl)."""
    frames = [json.loads(line) for line in frames_path.read_text(encoding="utf-8").splitlines() if line.strip()]
    summ = json.loads(summary_path.read_text(encoding="utf-8")) if summary_path else {}
    events = (
        [json.loads(line) for line in events_path.read_text(encoding="utf-8").splitlines() if line.strip()]
        if events_path and events_path.exists()
        else []
    )

    closed: Optional[bool] = None
    ring_gap_seen = False
    cleanup_error = ""
    if client_record_path:
        for line in client_record_path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            entry = json.loads(line)
            act = entry.get("action")
            res = entry.get("result") or {}
            if act == "poll_session" and res.get("ring_gap"):
                ring_gap_seen = True
            elif act == "close_session" and "closed" in res:
                closed = bool(res["closed"])
            elif act == "cleanup_error":
                cleanup_error = str(res.get("error", "cleanup_error"))

    writer_finished: Optional[bool] = summ.get("writer_finished") if "writer_finished" in summ else None
    return audit_session_frames_4d(
        frames,
        events=events,
        session_status=summ.get("status", "unknown"),
        stop_reason=summ.get("stop_reason", ""),
        writer_dropped=int(summ.get("writer_dropped_records", 0)),
        writer_error=str(summ.get("writer_error", "")),
        writer_finished=writer_finished,
        ring_gap_seen=ring_gap_seen,
        closed=closed,
        cleanup_error=cleanup_error,
        cleanup_entries=summ.get("cleanup", []),
    )


def build_cli_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)

    for name in ("discover", "map", "plan"):
        p = sub.add_parser(name)
        p.add_argument("--url", required=True)
        if name == "map":
            p.add_argument("--asset-path", required=True)
        if name == "plan":
            p.add_argument("--plan-request", type=Path, required=True)

    p_run = sub.add_parser("run", help="Thin managed session runner wrapping run_adaptive_managed_session.")
    p_run.add_argument("--url", required=True, help="Explicit authorized Monolith /mcp endpoint.")
    p_run.add_argument("--expected-project", required=True, help="Exact intended .uproject path.")
    p_run.add_argument("--target", required=True, help="Exact target_id from pie.list_targets.")
    p_run.add_argument("--component", required=True, help="Exact SkeletalMeshComponent name (e.g. CharacterMesh0).")
    p_run.add_argument("--plan-request", type=Path, required=True, help="JSON file with targets[] (no world/actor needed).")
    p_run.add_argument("--output-dir", type=Path, required=True, help="Fresh non-existing directory for manifest + logs + 4D summary.")
    p_run.add_argument("--mode", choices=["observe", "control"], default="observe")
    p_run.add_argument("--observe-seconds", type=float, default=None, help="Observe-mode game duration in (0,120].")
    p_run.add_argument("--sample-interval", type=float, default=None, help="Game-time sampling interval in [0,10].")
    p_run.add_argument("--wall-timeout", type=float, default=None, help="Server session wall timeout in [1,600].")
    p_run.add_argument("--profile", type=Path, default=None, help="Optional monolith.pie.profile.v1 JSON.")
    p_run.add_argument("--scenario", type=Path, default=None, help="Required monolith.pie.scenario.v1 JSON when --mode control.")
    p_run.add_argument("--observe", action="append", default=None, help="Extra target_id (rejected pre-flight with adaptive_animation).")
    p_run.add_argument("--no-cancel-on-stale", action="store_true", help="Do not cancel session automatically when binding_healthy=false.")
    p_run.add_argument("--timeout", type=float, default=90.0, help="Client wall timeout in (0,660] seconds.")
    p_run.add_argument("--cleanup-timeout", type=float, default=10.0, help="Bounded drain+close timeout in (0,60] seconds.")

    p_audit = sub.add_parser("audit-saved")
    p_audit.add_argument("--frames", type=Path, required=True)
    p_audit.add_argument("--summary", type=Path, default=None)
    p_audit.add_argument("--events", type=Path, default=None, help="Optional events.jsonl for size_limit_marker and boundary events.")
    p_audit.add_argument("--client-record", type=Path, default=None, help="Optional client_session.jsonl for close_session and ring_gap proof.")
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_cli_parser()
    args = parser.parse_args(argv)

    if args.cmd == "audit-saved":
        report = audit_saved_files(args.frames, args.summary, args.client_record, args.events)
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return 0

    if args.cmd == "run":
        if not 0 < args.timeout <= 660:
            parser.error("--timeout must be in (0,660] seconds")
        if not 0 < args.cleanup_timeout <= 60:
            parser.error("--cleanup-timeout must be in (0,60] seconds")
        if args.observe_seconds is not None and not 0 < args.observe_seconds <= 120:
            parser.error("--observe-seconds must be in (0,120] seconds")
        if args.sample_interval is not None and not 0 <= args.sample_interval <= 10:
            parser.error("--sample-interval must be in [0,10] seconds")
        if args.wall_timeout is not None and not 1 <= args.wall_timeout <= 600:
            parser.error("--wall-timeout must be in [1,600] seconds")
        if args.mode == "control" and not args.scenario:
            parser.error("--mode control requires --scenario")
        if args.mode == "observe" and args.scenario:
            parser.error("--scenario is not allowed with --mode observe")

        profile = json.loads(args.profile.read_text(encoding="utf-8")) if args.profile else {"open_session": {}, "bindings": {}}
        if profile.get("schema", "monolith.pie.profile.v1") != "monolith.pie.profile.v1":
            raise RuntimeError("Unsupported profile schema")
        plan_req = json.loads(args.plan_request.read_text(encoding="utf-8"))
        scenario_data: Optional[Dict[str, Any]] = None
        if args.scenario:
            raw_scenario = json.loads(args.scenario.read_text(encoding="utf-8"))
            merged_bindings = {**profile.get("bindings", {}), **raw_scenario.get("bindings", {})}
            scenario_data = {**raw_scenario, "bindings": merged_bindings} if merged_bindings else raw_scenario

        client = MonolithMcpClient(args.url)
        client.initialize()
        result = run_adaptive_managed_session(
            client,
            expected_project=args.expected_project,
            target_id=args.target,
            component_name=args.component,
            plan_request=plan_req,
            scenario=scenario_data,
            output_dir=args.output_dir,
            mode=args.mode,
            observe_target_ids=args.observe,
            profile_open_session=profile.get("open_session", {}),
            observe_game_seconds=args.observe_seconds,
            sample_interval_seconds=args.sample_interval,
            wall_timeout_seconds=args.wall_timeout,
            cancel_on_stale=not args.no_cancel_on_stale,
            timeout_seconds=args.timeout,
            cleanup_timeout_seconds=args.cleanup_timeout,
        )
        print(json.dumps(result, ensure_ascii=False, indent=2))
        if not result.get("admitted"):
            return 2
        ok = (
            result["execution_status"]["status"] == "complete"
            and result["evidence_status"]["status"] == "complete"
            and result["cleanup_status"]["status"] == "confirmed_closed"
        )
        return 0 if ok else 2

    client = MonolithMcpClient(args.url)
    client.initialize()
    if args.cmd == "discover":
        print(
            json.dumps(
                {
                    "capabilities": client.animation("adaptive_capabilities"),
                    "pie_targets": client.pie("list_targets"),
                    "anim_instances": client.animation("list_pie_anim_instances"),
                },
                ensure_ascii=False,
                indent=2,
            )
        )
        return 0
    if args.cmd == "map":
        print(json.dumps(client.animation("get_abp_compiled_mapping", {"asset_path": args.asset_path}), ensure_ascii=False, indent=2))
        return 0
    if args.cmd == "plan":
        req = json.loads(args.plan_request.read_text(encoding="utf-8"))
        print(json.dumps(client.animation("build_pie_sampling_plan", req), ensure_ascii=False, indent=2))
        return 0
    return 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, ValueError, FileExistsError, TimeoutError) as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
